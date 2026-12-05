// xenithium-probe model --pf-dfctx-gate N (qwen38 with the DFlash 2 drafter, --dflash): the
// DFlash context pass switches (XEN_PF_DFLASH_CTX, arch/qwen38/pf_exact.hpp PfDfCtx) against them off, in one load
// (Model::set_prefill_dfctx switches per run: no buffers at load).
//
// 1. Bits (N > 0: the script N times per mode). Per mode the same script on two slots: fresh prompts of sizes around the
//    ring (2,176 rows) and the chunk (several chunks, a short last chunk, a last chunk longer than the ring, exactly the
//    ring, one row over it, short ones), continuations of a slot's sequence after decode steps (a call that starts at
//    an unaligned position, one of more rows than the ring, one of several chunks), the prompt's last call in parts
//    (prefill_begin / prefill_advance, the other slot's decode step between the parts), and, with a prefix-cache store,
//    a snapshot taken right after a prompt (snap_save must queue the kept pass first) restored on the other slot. After
//    every prompt: the last slice's logits bits (the target: must not change at all), the first token, the first drafts
//    (draft_after_prefill: they read the ring), and the drafter's ring bits on every card, layer, K and V over the
//    positions the ring keeps (the last ring_tokens() positions); then 4 greedy decode tokens. Every record must be the
//    bits of mode off. With `after`, the pass must be kept after the prompt's last call and still kept after the head
//    reads (tokens / logits), and gone after the drafts; with `ring`, calls must have skipped rows.
// 2. Timing (--pf-dfctx-sizes P,P.., --pf-dfctx-reps R): one P-token prompt from position 0 per mode, modes interleaved,
//    median of R runs: first token = prefill + the pick read (tok/s = P / that), then + the first drafts.
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "xenithium/arch/qwen38/model.hpp"
#include "probe.hpp"

namespace q38 = xenithium::arch::qwen38;

namespace {

uint64_t fnv(uint64_t h, const void *p, size_t n) {
  const auto *b = static_cast<const unsigned char *>(p);
  for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
  return h;
}
constexpr uint64_t kFnv0 = 1469598103934665603ull;

constexpr int kDepth = 7;       // first drafts asked (the 8-row block's)
constexpr int kTailTokens = 4;  // greedy decode tokens after each prompt
constexpr int kPartLayers = 7;  // layers per part of a split call

// One prompt of the script: a fresh sequence (fresh) or a continuation of the slot's sequence; rows (0 = the chunk + the
// ring + 3: two calls, the last longer than the ring); parts: the call in parts (rows <= the chunk); snap: snapshot it
// and restore it on the other slot.
struct Prompt {
  int slot;
  bool fresh;
  int rows;
  bool parts = false;
  bool snap = false;
};

std::vector<Prompt> script(int chunk, int ring) {
  const int over = chunk + ring + 3;  // two calls, the second one longer than the ring
  return {
      {0, true, 2 * chunk + 808},          // three calls, a short last one
      {1, true, 3 * chunk},                // whole chunks only (each one longer than the ring)
      {0, false, 1001},                    // a continuation at an unaligned position
      {1, true, over},                     // two calls, the last one longer than the ring
      {0, false, ring + 324},              // a continuation of one call longer than the ring
      {1, true, ring + 1},                 // one row over the ring
      {0, true, ring, false, true},        // exactly the ring; snapshot -> slot 1
      {0, false, chunk + 904},             // a continuation of two calls
      {1, true, 700},
      {1, false, std::min(chunk, ring + 900), true},  // the last call in parts, longer than the ring
      {0, true, 130},
      {0, false, 64},
      {1, true, 3000, true, true},         // in parts, then a snapshot -> slot 0
  };
}

struct Rec {
  uint64_t logits = 0, ring = 0, ring_src = 0;  // ring_src: the source slot's ring before a snapshot (0: none)
  int32_t first = -1;
  std::vector<int32_t> drafts, tail;
  bool kept_after_call = false, kept_after_reads = false, kept_after_drafts = false;
};

// The drafter's ring bits of the slot over the positions the ring keeps below pos, on every card, layer, K and V.
uint64_t ring_hash(q38::Model &m, int slot, int64_t pos) {
  m.drafter_ctx_flush();
  xenithium::arch::DFlash &d = *m.dflash();
  const int R = d.ring_tokens(), L = d.config().layers;
  uint64_t h = kFnv0;
  for (int c = 0; c < m.cards(); ++c)
    for (int l = 0; l < L; ++l)
      for (int v = 0; v < 2; ++v) {
        const std::vector<uint16_t> r = d.read_ring(c, l, slot, v != 0);
        const size_t per = r.size() / static_cast<size_t>(R);
        for (int64_t p = std::max<int64_t>(0, pos - R); p < pos; ++p) h = fnv(h, r.data() + static_cast<size_t>(p % R) * per, per * 2);
      }
  return h;
}

struct Run {
  std::vector<Rec> recs;
  q38::PfDfCtxStats stats;
  int snaps = 0;
  int64_t ring_rows_expected = 0;  // the rows `ring` must skip over the script's calls (sum of max(0, m - ring) per call)
};

Run run_script(q38::Model &m, const std::vector<int32_t> &tok, int rounds) {
  Run out;
  const q38::PfDfCtxStats s0 = m.prefill_dfctx_stats();
  const int chunk = m.prefill_chunk(), ring = m.dflash()->ring_tokens();
  const auto sc = script(chunk, ring);
  std::vector<float> lg;
  int32_t next[2] = {};
  size_t off = 0;  // the token file's next prompt text
  for (int k = 0; k < rounds; ++k)
    for (const Prompt &p : sc) {
      m.use_slot(p.slot);
      if (p.fresh) m.begin_sequence();
      const int n = p.rows;
      if (off + static_cast<size_t>(n) + 1 >= tok.size()) off = 0;
      const int32_t *t = tok.data() + off;
      off += static_cast<size_t>(n);
      if (m.position() + n + kTailTokens + kDepth + 2 >= m.capacity()) throw std::runtime_error("pf-dfctx-gate: the script outgrew the context the probe set up");
      Rec r;
      for (int r0 = 0; r0 < n; r0 += p.parts ? n : chunk) {  // the script's calls: prefill() cuts a prompt into chunks
        const int mc = p.parts ? n : std::min(chunk, n - r0);
        out.ring_rows_expected += std::max(0, mc - ring);
      }
      if (p.parts) {
        if (n > chunk) throw std::logic_error("pf-dfctx-gate: a call in parts takes at most a chunk");
        m.prefill_begin(t, n);
        const int other = 1 - p.slot;
        while (!m.prefill_advance(kPartLayers)) {
          if (m.position(other) > 0) {  // the other slot's decode step between the parts
            m.use_slot(other);
            m.step(&next[other], 1);
            next[other] = m.tokens(1)[0];
            m.use_slot(p.slot);
          }
        }
      } else {
        m.prefill(t, n);
      }
      r.kept_after_call = m.drafter_ctx_kept();
      const int rows = (n - 1) % 4 + 1;
      m.logits(rows, lg);
      r.logits = fnv(kFnv0, lg.data(), lg.size() * 4);
      r.first = m.tokens(rows)[static_cast<size_t>(rows - 1)];
      r.kept_after_reads = m.drafter_ctx_kept();
      int read_slot = p.slot;
      if (p.snap && m.snap_capacity() > 0) {  // the snapshot queues the kept pass first; forked onto the other slot
        const int id = m.snap_save(p.slot);
        r.ring_src = ring_hash(m, p.slot, m.position(p.slot));  // the source's ring as the pass left it (the snapshot holds it)
        if (id >= 0) {
          const int other = 1 - p.slot;
          const int64_t pos = m.position(p.slot);
          m.use_slot(other);
          m.begin_sequence();
          if (!m.kv_reserve(other, pos)) throw std::runtime_error("pf-dfctx-gate: no KV pages for the fork");
          m.snap_fork(other, p.slot, id);  // the source's KV pages below the snapshot, then its state
          m.snap_free(id);
          read_slot = other;
          ++out.snaps;
        }
      }
      m.use_slot(read_slot);
      r.drafts = m.draft_after_prefill(r.first, kDepth);
      r.kept_after_drafts = m.drafter_ctx_kept();
      r.ring = ring_hash(m, read_slot, m.position(read_slot));
      int32_t nx = r.first;
      for (int i = 0; i < kTailTokens; ++i) {
        r.tail.push_back(nx);
        m.step(&nx, 1);
        nx = m.tokens(1)[0];
      }
      next[read_slot] = nx;
      if (read_slot != p.slot) {  // the source slot continues too (its sequence is the snapshot's)
        m.use_slot(p.slot);
        int32_t ns = r.first;
        m.step(&ns, 1);
        next[p.slot] = m.tokens(1)[0];
      }
      out.recs.push_back(std::move(r));
    }
  const q38::PfDfCtxStats s1 = m.prefill_dfctx_stats();
  out.stats.kept = s1.kept - s0.kept;
  out.stats.flushed = s1.flushed - s0.flushed;
  out.stats.ring_calls = s1.ring_calls - s0.ring_calls;
  out.stats.ring_rows_skipped = s1.ring_rows_skipped - s0.ring_rows_skipped;
  return out;
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v.empty() ? 0 : v[v.size() / 2];
}

struct Mode {
  std::string name;
  q38::PfDfCtx x;
};

std::vector<Mode> modes() {
  return {{"off", {}}, {"after", {.after = true}}, {"ring", {.ring = true}}, {"after+ring", {.after = true, .ring = true}}};
}

}  // namespace

int pf_dfctx_gate(q38::Model &m, const std::vector<int32_t> &tok, int rounds, const std::vector<int> &sizes, int reps) {
  int rc = 0;
  auto check = [&](bool ok, const std::string &what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    rc |= !ok;
  };
  if (!m.has_dflash()) throw std::runtime_error("pf-dfctx-gate: needs the DFlash drafter (--dflash DIR)");
  if (m.slots() < 2) throw std::runtime_error("pf-dfctx-gate: needs two slots");
  const q38::PfDfCtx at_load = m.prefill_dfctx();
  const int ring = m.dflash()->ring_tokens();
  std::printf("pf-dfctx-gate: XEN_PF_DFLASH_CTX at load %d; %d card(s), prefill chunk %d, drafter ring %d positions, snapshot store %d ids\n", at_load.mask(),
              m.cards(), m.prefill_chunk(), ring, m.snap_capacity());
  if (m.prefill_chunk() <= ring) std::printf("pf-dfctx-gate: note: a chunk of %d rows is never longer than the ring: `ring` skips nothing\n", m.prefill_chunk());
  std::vector<Mode> run;
  for (const Mode &md : modes()) {
    if (!(m.set_prefill_dfctx(md.x) == md.x)) {
      std::printf("pf-dfctx-gate: mode %s does not apply on this load: skipped\n", md.name.c_str());
      continue;
    }
    run.push_back(md);
  }
  if (rounds > 0) {
    Run base;
    for (size_t i = 0; i < run.size(); ++i) {
      const Mode &md = run[i];
      m.set_prefill_dfctx(md.x);
      const auto t0 = std::chrono::steady_clock::now();
      Run r = run_script(m, tok, rounds);
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      std::printf("pf-dfctx-gate: mode %s: %zu prompts in %.1f s (%d snapshots restored); kept %lld, flushed %lld, ring calls %lld (%lld rows not run)\n",
                  md.name.c_str(), r.recs.size(), sec, r.snaps, static_cast<long long>(r.stats.kept), static_cast<long long>(r.stats.flushed),
                  static_cast<long long>(r.stats.ring_calls), static_cast<long long>(r.stats.ring_rows_skipped));
      bool kept_ok = true, reads_ok = true, drafts_ok = true;
      for (const Rec &x : r.recs) {
        kept_ok &= x.kept_after_call == md.x.after;
        reads_ok &= x.kept_after_reads == md.x.after;
        drafts_ok &= !x.kept_after_drafts;
      }
      check(kept_ok && reads_ok && drafts_ok, "mode " + md.name + ": the last call's pass " + (md.x.after ? "kept past the call and the head reads, queued by the drafts" : "queued in the call"));
      check(r.stats.kept == r.stats.flushed, "mode " + md.name + ": every kept pass was queued (" + std::to_string(r.stats.flushed) + " / " + std::to_string(r.stats.kept) + ")");
      if (md.x.ring)
        check(r.stats.ring_calls > 0 && r.stats.ring_rows_skipped == r.ring_rows_expected,
              "mode " + md.name + ": calls longer than the ring ran its rows only (" + std::to_string(r.stats.ring_rows_skipped) + " rows skipped, " +
                  std::to_string(r.ring_rows_expected) + " expected)");
      else check(r.stats.ring_calls == 0, "mode " + md.name + ": no call skipped rows");
      if (i == 0) {
        base = std::move(r);
        continue;
      }
      size_t lg = 0, fi = 0, dr = 0, rg = 0, tl = 0;
      for (size_t j = 0; j < base.recs.size() && j < r.recs.size(); ++j) {
        lg += base.recs[j].logits == r.recs[j].logits;
        fi += base.recs[j].first == r.recs[j].first;
        dr += base.recs[j].drafts == r.recs[j].drafts;
        rg += base.recs[j].ring == r.recs[j].ring && base.recs[j].ring_src == r.recs[j].ring_src;
        tl += base.recs[j].tail == r.recs[j].tail;
      }
      const size_t N = base.recs.size();
      const bool same_n = r.recs.size() == N;
      auto frac = [&](size_t k) { return " (" + std::to_string(k) + " / " + std::to_string(N) + ")"; };
      check(same_n && lg == N, "mode " + md.name + ": every prompt's last-slice logits bit for bit as mode off" + frac(lg));
      check(same_n && fi == N, "mode " + md.name + ": the same first tokens" + frac(fi));
      check(same_n && rg == N, "mode " + md.name + ": the drafter's ring bit for bit as mode off before the first drafts" + frac(rg));
      check(same_n && dr == N, "mode " + md.name + ": the same first drafts" + frac(dr));
      check(same_n && tl == N, "mode " + md.name + ": the same greedy decode tokens after each prompt" + frac(tl));
      check(r.snaps == base.snaps, "mode " + md.name + ": the same snapshots restored (" + std::to_string(r.snaps) + ")");
    }
    check(m.wire_errors() == 0, "no mailbox / split-sum timeout");
  }
  // timing: one P-token prompt per mode, modes interleaved (slot 1 emptied: its KV pages back to the pool)
  m.use_slot(1);
  m.begin_sequence();
  m.use_slot(0);
  for (int P : sizes) {
    if (P < 1 || P + 8 > static_cast<int>(tok.size()) || P + kDepth + 2 >= m.capacity()) {
      std::printf("pf-dfctx-gate: timing %d tokens skipped (the token file holds %zu, the context %lld)\n", P, tok.size(), static_cast<long long>(m.capacity()));
      continue;
    }
    std::vector<std::vector<double>> ft(run.size()), fd(run.size());
    for (int k = 0; k < reps + 1; ++k)  // run 0 warms up
      for (size_t i = 0; i < run.size(); ++i) {
        m.set_prefill_dfctx(run[i].x);
        m.begin_sequence();
        const auto t0 = std::chrono::steady_clock::now();
        m.prefill(tok.data(), P);
        const int rows = (P - 1) % 4 + 1;
        const int32_t first = m.tokens(rows)[static_cast<size_t>(rows - 1)];
        const auto t1 = std::chrono::steady_clock::now();
        (void)m.draft_after_prefill(first, kDepth);
        const auto t2 = std::chrono::steady_clock::now();
        if (k > 0) {
          ft[i].push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
          fd[i].push_back(std::chrono::duration<double, std::milli>(t2 - t0).count());
        }
      }
    const double base = median(ft[0]);
    for (size_t i = 0; i < run.size(); ++i) {
      const double t = median(ft[i]), d = median(fd[i]);
      std::printf("pf-dfctx-gate: timing %d tokens, mode %-10s first token %8.1f ms  %7.0f tok/s  %+.2f %% vs off; with the first drafts %8.1f ms (median of %d)\n", P,
                  run[i].name.c_str(), t, P / (t / 1000.0), base > 0 ? (base / t - 1.0) * 100.0 : 0.0, d, reps);
    }
  }
  m.set_prefill_dfctx(at_load);
  return rc;
}
