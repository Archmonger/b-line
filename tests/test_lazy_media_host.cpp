// Host-only gate: core::LazyMediaStore, the images of a chat that resends all of them every turn.
//
// From a live failure (2026-12-27): 263 screenshots of ~1,325 rows in one request against a store of 256 * 1,337 rows. The
// store kept every image of a request at once, so image 262 was refused with "retry", for good. Here such a request is taken,
// only the images its prompt processing reaches need rows, and what view() returns stays right whatever the cache drops.
// No GPU, no checkpoint, no network.
// Copyright 2026 nxtlvltech. Apache-2.0 (see LICENSE, NOTICE).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "xenithium/core/lazy_media_store.hpp"

using xenithium::core::LazyMediaStore;
using xenithium::core::MediaHash128;
using xenithium::util::MediaRowsError;

namespace {

int g_failures = 0;
void expect(bool ok, const std::string &what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}

constexpr int kWidth = 4;
constexpr int64_t kIds = int64_t{1} << 30;
std::atomic<int> g_encodes{0};

uint16_t value(uint64_t img, int row) { return static_cast<uint16_t>(img * 31 + static_cast<uint64_t>(row) * 7 + 1); }

LazyMediaStore::Encode encoder(uint64_t img, int n) {
  return [img, n]() -> LazyMediaStore::EmbPtr {
    ++g_encodes;
    auto e = std::make_shared<LazyMediaStore::Emb>();
    e->n = n;
    for (int r = 0; r < n; ++r) e->rows.insert(e->rows.end(), kWidth, value(img, r));
    return e;
  };
}
LazyMediaStore::AddResult add(LazyMediaStore &s, uint64_t img, int n) {
  LazyMediaStore::AddResult r;
  if (!s.add(MediaHash128{img, ~img}, n, encoder(img, n), r)) throw std::runtime_error("no ids");
  return r;
}
bool right(const LazyMediaStore::View &v, uint64_t img, int row) {
  for (int r = 0; r < v.len; ++r)
    for (int c = 0; c < kWidth; ++c)
      if (v.data[r * kWidth + c] != value(img, row + r)) return false;
  return v.len > 0;
}
// Prompt processing over a whole image in calls of `chunk` rows.
bool process(LazyMediaStore &s, int64_t base, uint64_t img, int n, int chunk) {
  for (int row = 0; row < n;) {
    const auto v = s.view(base + row, std::min(chunk, n - row));
    if (!right(v, img, row)) return false;
    row += v.len;
  }
  return true;
}
constexpr size_t bytes_of(int n) { return static_cast<size_t>(n) * kWidth * sizeof(uint16_t); }

void the_screenshot_session() {
  constexpr int kImages = 263, kRows = 1325;
  LazyMediaStore s(kWidth, 256 * 1337, kIds, bytes_of(kRows) * 300);
  for (int turn = 0; turn < 3; ++turn) {
    g_encodes = 0;
    std::vector<LazyMediaStore::AddResult> req;
    for (int k = 0; k < kImages + turn; ++k) req.push_back(add(s, static_cast<uint64_t>(k + 1), kRows));
    expect(s.stats().ahead_rows <= s.ahead_rows(), "turn " + std::to_string(turn) + ": rows held ahead stay within the limit");
    bool ok = true;
    // turn 0 is cold; later the prefix cache holds all but the newest image
    for (int k = turn ? kImages + turn - 1 : 0; k < kImages + turn; ++k)
      ok &= process(s, req[static_cast<size_t>(k)].base, static_cast<uint64_t>(k + 1), kRows, 1024);
    expect(ok, "turn " + std::to_string(turn) + ": every processed row is its image's");
    expect(g_encodes == (turn ? 1 : kImages), "turn " + std::to_string(turn) + ": each new image is encoded once, " + std::to_string(g_encodes));
    if (turn) expect(s.stats().ahead_rows == 0, "turn " + std::to_string(turn) + ": images already in the KV hold no rows");
  }
  const auto st = s.stats();
  expect(st.images == 0 && st.spans == 0 && st.ahead_rows == 0, "nothing is left after the requests");
}

void cached_kv_needs_no_encode() {
  LazyMediaStore s(kWidth, 1000, kIds, bytes_of(10) * 2);  // the cache holds two images
  {
    std::vector<LazyMediaStore::AddResult> req;
    for (uint64_t k = 1; k <= 20; ++k) req.push_back(add(s, k, 10));
    for (uint64_t k = 1; k <= 20; ++k) process(s, req[k - 1].base, k, 10, 4);
  }
  g_encodes = 0;
  std::vector<LazyMediaStore::AddResult> req;
  for (uint64_t k = 1; k <= 20; ++k) req.push_back(add(s, k, 10));
  expect(g_encodes == 0, "images a prompt was processed past are not encoded again when they come back");
  bool ok = true;
  for (uint64_t k = 1; k <= 20; ++k) ok &= process(s, req[k - 1].base, k, 10, 4);  // the KV was lost: all of them again
  expect(ok && g_encodes >= 18 && g_encodes <= 20, "and are encoded once each when their rows are needed after all");
}

void rows_outlive_everything() {
  for (size_t cache : {size_t{0}, bytes_of(8)}) {
    const std::string name = cache ? "one-image cache: " : "no cache: ";
    LazyMediaStore s(kWidth, 0, kIds, cache);  // nothing ahead of time
    g_encodes = 0;
    auto a = add(s, 1, 8), b = add(s, 2, 8), a2 = add(s, 1, 8);
    expect(g_encodes == 0 && a.base != a2.base, name + "nothing is encoded ahead, the same image twice has two id ranges");
    const auto v1 = s.view(a.base, 3);
    expect(process(s, b.base, 2, 8, 8), name + "another image in between");
    const auto v2 = s.view(a.base + 3, 100);
    expect(v2.len == 5 && right(v2, 1, 3) && g_encodes == 2, name + "a call continues inside an image without a second encode");
    a.lease.reset();
    b.lease.reset();
    for (uint64_t k = 50; k < 60; ++k) {
      auto t = add(s, k, 8);
      process(s, t.base, k, 8, 8);
    }
    expect(right(v1, 1, 0) && right(v2, 1, 3), name + "held rows stay valid after the lease and the cache entry are gone");
    expect(process(s, a2.base, 1, 8, 8), name + "the second range of the image still works");
  }
}

void failures() {
  LazyMediaStore s(kWidth, 100, kIds, bytes_of(100));
  LazyMediaStore::AddResult r;
  bool threw = false;
  const auto bad = []() -> LazyMediaStore::EmbPtr { throw std::runtime_error("broken"); };
  try {
    s.add(MediaHash128{9, 9}, 10, bad, r);
  } catch (const std::runtime_error &) {
    threw = true;
  }
  r.lease.reset();
  expect(threw && s.stats().ahead_rows == 0 && s.stats().images == 0, "an encode that fails on arrival throws and leaves nothing");
  auto big = add(s, 1, 100);
  LazyMediaStore::AddResult late;
  expect(s.add(MediaHash128{9, 9}, 10, bad, late), "past the limit the image is only named");
  auto rows_error = [&](int64_t id) {
    try {
      s.view(id, 1);
    } catch (const MediaRowsError &) {
      return true;
    }
    return false;
  };
  expect(rows_error(late.base), "and a failing encode is a MediaRowsError when its rows come up");
  expect(process(s, big.base, 1, 100, 7), "the other image is unharmed");
  const int64_t gone = big.base;
  big.lease.reset();
  expect(rows_error(gone) && rows_error(kIds - 1) && rows_error(-1), "ids of no live image are a MediaRowsError");
  LazyMediaStore::AddResult wrong;
  s.add(MediaHash128{8, 8}, 101, encoder(8, 100), wrong);
  expect(rows_error(wrong.base), "an encoder that returns another row count is refused");

  LazyMediaStore tiny(kWidth, 0, 30, 0);
  auto x = add(tiny, 1, 10), y = add(tiny, 2, 10), z = add(tiny, 3, 10);
  LazyMediaStore::AddResult none;
  expect(!tiny.add(MediaHash128{4, 4}, 1, encoder(4, 1), none), "no free ids: refused");
  x.lease.reset();
  z.lease.reset();
  y.lease.reset();
  expect(tiny.add(MediaHash128{4, 4}, 30, encoder(4, 30), none), "freed ranges join again");
}

void a_lease_outlives_the_store() {
  LazyMediaStore::AddResult r;
  {
    LazyMediaStore s(kWidth, 100, kIds, 0);
    r = add(s, 1, 10);
  }
  r.lease.reset();
  expect(true, "a lease may outlive the store");
}

void the_engine_goes_first() {
  LazyMediaStore s(kWidth, 1 << 20, kIds, 0);
  std::atomic<int> done{0};
  auto slow = [&](uint64_t img) {
    return [img, &done]() {
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      ++done;
      return encoder(img, 4)();
    };
  };
  LazyMediaStore::AddResult mine;
  auto fill = add(s, 999, 1 << 20);  // no room ahead: `mine` is only named
  s.add(MediaHash128{1, 1}, 4, encoder(1, 4), mine);
  fill.lease.reset();
  std::vector<std::thread> t;
  std::vector<LazyMediaStore::AddResult> rs(8);
  for (uint64_t k = 0; k < 8; ++k) t.emplace_back([&, k] { s.add(MediaHash128{100 + k, 0}, 4, slow(100 + k), rs[k]); });
  std::this_thread::sleep_for(std::chrono::milliseconds(90));  // the second of them is encoding, six wait
  const int before = done;
  const bool ok = right(s.view(mine.base, 4), 1, 0);
  const int waited = done - before;
  for (auto &x : t) x.join();
  expect(ok && waited <= 1, "a call that needs an image waits for one encode at most, not for the queue (" + std::to_string(waited) + ")");
}

void many_at_once() {
  LazyMediaStore s(kWidth, 200, kIds, bytes_of(20) * 5);
  std::atomic<int> wrong{0}, errors{0};
  std::vector<std::thread> t;
  for (int w = 0; w < 8; ++w)
    t.emplace_back([&, w] {
      try {
        for (int round = 0; round < 150; ++round) {
          std::vector<LazyMediaStore::AddResult> req;
          std::vector<uint64_t> img;
          for (int k = 0; k < 12; ++k) {
            img.push_back(static_cast<uint64_t>((w * 5 + round * 3 + k * 7) % 40 + 1));
            req.push_back(add(s, img.back(), 20));
          }
          for (size_t k = static_cast<size_t>(round % 12); k < req.size(); ++k)
            if (!process(s, req[k].base, img[k], 20, 1 + (round + w) % 20)) ++wrong;
        }
      } catch (const std::exception &ex) {
        std::printf("%s\n", ex.what());
        ++errors;
      }
    });
  for (auto &x : t) x.join();
  const auto st = s.stats();
  expect(wrong == 0 && errors == 0, "8 threads, 1,200 requests over 40 images: every row right");
  expect(st.ahead_rows == 0 && st.images == 0 && st.spans == 0, "and nothing left over");
}

// What the encodes are made from: counted once per image, from the first request that names it to the last.
void sources_are_counted_once() {
  constexpr int64_t kCap = 10000;
  std::atomic<int64_t> alive{0};  // bytes that really exist
  struct Source {
    std::atomic<int64_t> &alive;
    int64_t n;
    Source(std::atomic<int64_t> &a, int64_t b) : alive(a), n(b) { alive += n; }
    ~Source() { alive -= n; }
  };
  LazyMediaStore s(kWidth, 60, kIds, bytes_of(20) * 2, kCap);  // room for 3 images ahead and 2 cached: most views encode again
  auto take = [&](uint64_t img, int64_t bytes, LazyMediaStore::AddResult &r, bool fail = false) {
    auto e = [src = std::make_shared<Source>(alive, bytes), enc = encoder(img, 20), fail]() -> LazyMediaStore::EmbPtr {
      if (fail) throw std::runtime_error("broken image");
      return enc();
    };
    return s.add(MediaHash128{img, ~img}, 20, std::move(e), r, bytes);
  };
  const auto counted = [&] { return s.stats().source_bytes; };

  bool ok = true;
  for (int turn = 0; turn < 50; ++turn) {
    std::vector<LazyMediaStore::AddResult> req(10);
    for (uint64_t k = 0; k < 10; ++k) ok = take(k + 1, 1000, req[k]) && ok;
    for (int rep = 0; rep < 3; ++rep)
      for (uint64_t k = 0; k < 10; ++k) ok = process(s, req[k].base, k + 1, 20, 7) && counted() == 10000 && alive == 10000 && ok;
  }
  expect(ok && s.stats().late_encodes > 500, "sources: loaded, evicted and loaded again, the count stays what is kept");
  expect(counted() == 0 && alive == 0, "sources: 0 after the last request");

  {
    LazyMediaStore::AddResult a, b, c, d;
    const bool first = take(1, 6000, a), again = take(1, 6000, b);
    expect(first && again && counted() == 6000 && alive == 6000, "sources: an image two requests name is kept and counted once");
    const bool big = take(2, 5000, c);
    expect(!big && c.sources_full && !c.lease && counted() == 6000 && alive == 6000, "sources: past the limit an image is refused, uncounted");
    expect(take(3, 4000, d) && counted() == 10000, "sources: the rest of the limit is still there for a smaller one");
    a.lease.reset();
    expect(counted() == 10000 && process(s, b.base, 1, 20, 20), "sources: the first request leaves, the second still has its image");
    b.lease.reset();
    expect(counted() == 4000 && alive == 4000, "sources: the last one gives them back");
  }
  for (int i = 0; i < 20; ++i) {
    LazyMediaStore::AddResult r;
    try {
      take(50, 1000, r, true);
    } catch (const std::exception &) {
    }
  }
  expect(counted() == 0 && alive == 0, "sources: 0 after failed encodes");

  std::atomic<int> wrong{0}, refused{0};
  std::vector<std::thread> t;
  for (int w = 0; w < 8; ++w)
    t.emplace_back([&, w] {
      for (int round = 0; round < 200; ++round) {
        std::vector<LazyMediaStore::AddResult> req(6);
        for (int k = 0; k < 6; ++k) {
          const auto img = static_cast<uint64_t>((w + round + k) % 14 + 1);  // 14,000 bytes of images against 10,000
          if (!take(img, 1000, req[k])) {
            ++refused;
            if (!req[k].sources_full) ++wrong;
          } else if (!process(s, req[k].base, img, 20, 7)) {
            ++wrong;
          }
          if (counted() > kCap) ++wrong;
        }
      }
    });
  for (auto &x : t) x.join();
  expect(wrong == 0 && counted() == 0 && alive == 0,
         "sources: 8 threads sharing images, never past the limit and 0 at the end (" + std::to_string(refused) + " refused)");
}

}  // namespace

int main() {
  the_screenshot_session();
  cached_kv_needs_no_encode();
  rows_outlive_everything();
  failures();
  a_lease_outlives_the_store();
  the_engine_goes_first();
  many_at_once();
  sources_are_counted_once();
  std::printf("%s\n", g_failures ? "FAILED" : "all passed");
  return g_failures ? 1 : 0;
}
