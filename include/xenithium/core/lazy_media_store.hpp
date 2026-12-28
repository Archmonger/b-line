// B-Line · image embeddings loaded when prompt processing reaches them.
//
// A chat resends every image of the conversation on every turn, but the prefix cache already holds nearly all of them as
// KV: only the images in the part of the prompt that still has to be processed need their embeddings. So an image's
// virtual token ids are only names ([base, base + n) from a large id range, not places in a pool), and the number of images
// one request can carry is not limited by the memory for embeddings.
//
//   add()   (request threads) names an image. A new image is encoded here, ahead of its turn, while the rows held that way
//           fit `ahead_rows`; past that, and for an image whose rows a prompt already used, nothing is encoded.
//           What the encode is made from stays in RAM while a request names the image: `source_cap` bytes at most, counted
//           once per image however many requests name it.
//   view()  (engine thread) returns the rows of an id: held, cached, or encoded now from the image's source.
//
// view() returns a hold: the rows stay valid while the caller keeps it, whatever the cache drops meanwhile.
//
// Copyright 2026 nxtlvltech. Apache-2.0 (see LICENSE, NOTICE).
#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "xenithium/core/media_span.hpp"
#include "xenithium/util/media_rows_error.hpp"

namespace xenithium::core {

class LazyMediaStore {
 public:
  struct Emb {
    std::vector<uint16_t> rows;  // [n][width]
    int n = 0;
  };
  using EmbPtr = std::shared_ptr<const Emb>;
  // Encodes the image from what the request sent; throws on failure. Called by one thread at a time.
  using Encode = std::function<EmbPtr()>;

  enum class Added { Cached, Encoded, Deferred };
  struct AddResult {
    std::shared_ptr<void> lease;  // the ids are valid while it lives; it may outlive the store
    int64_t base = 0;
    Added how = Added::Deferred;
    bool sources_full = false;  // add() returned false because of source_cap
  };
  struct View {
    const uint16_t *data = nullptr;
    int len = 0;  // consecutive rows at data
    std::shared_ptr<const void> hold;
    bool encoded_now = false;
  };
  struct Stats {
    int64_t ahead_rows = 0;  // rows held for prompts that have not reached them
    size_t images = 0;       // distinct images named by live requests
    size_t spans = 0;
    int64_t source_bytes = 0;   // kept to encode those images from
    uint64_t late_encodes = 0;  // encoded by view()
  };

  LazyMediaStore(int width, int64_t ahead_rows, int64_t id_space, size_t cache_bytes = media_emb_cache_default_bytes(),
                 int64_t source_cap = INT64_MAX)
      : width_(width), st_(std::make_shared<State>(ahead_rows, id_space, cache_bytes, source_cap)) {}

  int64_t id_space() const { return st_->id_space; }
  int64_t ahead_rows() const { return st_->ahead_cap; }

  // Whether a live request already names this image. Lets a caller skip building the source (a copy of the pixels, say)
  // for an image the store would drop the source of anyway (#166-D).
  bool has_hash(MediaHash128 hash) const {
    std::lock_guard<std::mutex> lk(st_->mu);
    return st_->items.count(hash) != 0;
  }

  // n = the image's row count, known without encoding; source_bytes = what `encode` keeps in RAM. Throws what encode throws;
  // returns false when no ids are free or the sources take too much (out.sources_full). An image a live request already
  // names brings no new source: its `encode` is dropped and costs nothing.
  bool add(MediaHash128 hash, int n, Encode encode, AddResult &out, int64_t source_bytes = 0) {
    std::shared_ptr<Item> it;
    int64_t base = -1;
    bool ahead = false;
    {
      std::lock_guard<std::mutex> lk(st_->mu);
      if (!st_->items.count(hash) && source_bytes > st_->source_cap - st_->sources) {
        out.sources_full = true;
        return false;  // nothing was counted, so a refused image never crowds out another one
      }
      base = st_->alloc_ids(n);
      if (base < 0) return false;
      auto &slot = st_->items[hash];
      if (!slot) {
        slot = std::make_shared<Item>();
        slot->hash = hash;
        slot->n = n;
        slot->encode = std::move(encode);
        slot->source_bytes = source_bytes;
        st_->sources += source_bytes;
      }
      it = slot;
      ++it->refs;
      st_->spans.emplace(base, Span{n, it});
      // #166-A: build the lease BEFORE any fallible operation. find() below takes State::mu and touches the LRU cache
      // (which can allocate); if it throws, the lease must already exist so release(base) rolls back span + sources + refs.
      out.lease = std::shared_ptr<void>(nullptr, [st = st_, base](void *) { st->release(base); });
      out.base = base;
    }
    encode = nullptr;  // (a second copy of a known image's source goes now, not after the wait for its encode)
    EmbPtr emb = find(*it);
    out.how = emb ? Added::Cached : Added::Deferred;
    {
      std::lock_guard<std::mutex> lk(st_->mu);
      if (!it->pin && !it->reserved && !st_->used.count(hash) && st_->held + n <= st_->ahead_cap) {
        st_->held += n;
        it->reserved = ahead = true;
        if (emb) it->pin = emb;
      }
    }
    if (!ahead || emb) return true;
    try {
      bool fresh = false;
      emb = load(*it, /*urgent=*/false, fresh);
      if (fresh) out.how = Added::Encoded;
    } catch (...) {
      std::lock_guard<std::mutex> lk(st_->mu);
      st_->unpin(*it);
      throw;
    }
    std::lock_guard<std::mutex> lk(st_->mu);
    if (it->reserved) it->pin = std::move(emb);  // (else a prompt used it meanwhile)
    return true;
  }

  // Up to `want` rows from id on (at least 1: the rest of that image at most). Throws util::MediaRowsError.
  View view(int64_t id, int want) {
    std::shared_ptr<Item> it;
    int64_t row = 0;
    int64_t n_rows = 0;  // #166-B: snapshot under the lock; Item::n is written under State::mu by add()
    {
      std::lock_guard<std::mutex> lk(st_->mu);
      auto s = st_->spans.upper_bound(id);
      if (s != st_->spans.begin()) {
        --s;
        if (id < s->first + s->second.n) {
          it = s->second.item;
          row = id - s->first;
          n_rows = s->second.n;
        }
      }
    }
    if (!it) throw util::MediaRowsError("image row id " + std::to_string(id) + " belongs to no live image");
    View v;
    EmbPtr emb = find(*it);
    if (!emb) {
      try {
        emb = load(*it, /*urgent=*/true, v.encoded_now);
      } catch (const std::exception &ex) {
        throw util::MediaRowsError(std::string("the image could not be encoded: ") + ex.what());
      }
    }
    v.len = static_cast<int>(std::min<int64_t>(std::max(1, want), n_rows - row));
    v.data = emb->rows.data() + static_cast<size_t>(row) * static_cast<size_t>(width_);
    v.hold = emb;
    std::lock_guard<std::mutex> lk(st_->mu);
    if (v.encoded_now) ++st_->late_encodes;
    if (row + v.len == n_rows) {  // the prompt is past this image: its rows are KV now
      st_->mark_used(it->hash);
      st_->unpin(*it);
    } else if (!it->pin) {  // the next call continues inside this image, whatever the cache does until then
      if (!it->reserved) st_->held += n_rows;
      it->reserved = true;
      it->pin = std::move(emb);
    }
    return v;
  }

  Stats stats() const {
    std::lock_guard<std::mutex> lk(st_->mu);
    return Stats{st_->held, st_->items.size(), st_->spans.size(), st_->sources, st_->late_encodes};
  }

 private:
  struct Item {
    MediaHash128 hash;
    int n = 0;
    Encode encode;
    int64_t source_bytes = 0;  // counted in State::sources from the first add() to the last release()
    std::mutex load_mu;  // one encode per image; taken before the gate, never under State::mu
    // under State::mu:
    int refs = 0;
    bool reserved = false;  // n rows counted in State::held
    EmbPtr pin;
    std::weak_ptr<const Emb> last;
  };
  struct Span {
    int n = 0;
    std::shared_ptr<Item> item;
  };
  struct State {
    static constexpr size_t kUsedMax = 65536;
    State(int64_t ahead, int64_t ids, size_t cache_bytes, int64_t max_sources)
        : cache(cache_bytes), ahead_cap(ahead), id_space(ids), source_cap(max_sources) {
      free_ids.emplace(0, ids);
    }
    std::mutex mu;
    MediaEmbLruCache<Emb> cache;  // its own lock, always inside mu or alone
    const int64_t ahead_cap, id_space, source_cap;
    int64_t held = 0;
    int64_t sources = 0;  // sum of Item::source_bytes over items
    uint64_t late_encodes = 0;
    std::map<int64_t, int64_t> free_ids;  // start -> length, never adjacent
    std::map<int64_t, Span> spans;
    std::unordered_map<MediaHash128, std::shared_ptr<Item>, MediaHash128Hasher> items;
    std::unordered_set<MediaHash128, MediaHash128Hasher> used;  // images a prompt was processed past, oldest dropped
    std::deque<MediaHash128> used_order;
    // the encoder's turn: a waiting engine call goes before every waiting request thread
    std::mutex gate_mu;
    std::condition_variable gate_cv;
    bool encoding = false;
    int urgent = 0;

    int64_t alloc_ids(int64_t n) {
      for (auto f = free_ids.begin(); f != free_ids.end(); ++f) {
        if (f->second < n) continue;
        const int64_t base = f->first, left = f->second - n;
        free_ids.erase(f);
        if (left > 0) free_ids.emplace(base + n, left);
        return base;
      }
      return -1;
    }
    void unpin(Item &it) {
      if (it.reserved) held -= it.n;
      it.reserved = false;
      it.pin.reset();
    }
    void mark_used(MediaHash128 h) {
      if (!used.insert(h).second) return;
      used_order.push_back(h);
      if (used_order.size() > kUsedMax) {
        used.erase(used_order.front());
        used_order.pop_front();
      }
    }
    void release(int64_t base) {
      std::shared_ptr<Item> gone;  // freed after the lock
      std::lock_guard<std::mutex> lk(mu);
      auto s = spans.find(base);
      if (s == spans.end()) return;
      int64_t start = base, len = s->second.n;
      gone = std::move(s->second.item);
      spans.erase(s);
      if (--gone->refs == 0) {
        unpin(*gone);
        sources -= gone->source_bytes;
        items.erase(gone->hash);
      }
      auto next = free_ids.lower_bound(start);
      if (next != free_ids.end() && start + len == next->first) {
        len += next->second;
        next = free_ids.erase(next);
      }
      if (next != free_ids.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == start) {
          prev->second += len;
          return;
        }
      }
      free_ids.emplace(start, len);
    }
  };

  EmbPtr find(Item &it) {
    std::lock_guard<std::mutex> lk(st_->mu);
    if (it.pin) return it.pin;
    if (EmbPtr e = st_->cache.get(it.hash)) return e;  // (first: it keeps the entry recent)
    return it.last.lock();
  }

  EmbPtr load(Item &it, bool urgent, bool &fresh) {
    std::lock_guard<std::mutex> one(it.load_mu);
    if (EmbPtr e = find(it)) return e;  // another thread encoded it meanwhile
    struct Turn {
      State &s;
      Turn(State &st, bool first) : s(st) {
        std::unique_lock<std::mutex> lk(s.gate_mu);
        if (first) ++s.urgent;
        s.gate_cv.wait(lk, [&] { return !s.encoding && (first || s.urgent == 0); });
        if (first) --s.urgent;
        s.encoding = true;
      }
      ~Turn() {
        {
          std::lock_guard<std::mutex> lk(s.gate_mu);
          s.encoding = false;
        }
        s.gate_cv.notify_all();
      }
    } turn(*st_, urgent);
    EmbPtr e = it.encode();
    if (!e || e->n != it.n || e->rows.size() != static_cast<size_t>(it.n) * static_cast<size_t>(width_))
      throw std::runtime_error("the encoder returned " + std::to_string(e ? e->n : 0) + " rows for an image of " + std::to_string(it.n));
    fresh = true;
    std::lock_guard<std::mutex> lk(st_->mu);
    it.last = e;
    st_->cache.put(it.hash, e, e->rows.size() * sizeof(uint16_t));
    return e;
  }

  const int width_;
  std::shared_ptr<State> st_;
};

}  // namespace xenithium::core
