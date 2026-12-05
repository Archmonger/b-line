// xenithium-probe model --pf-exact-gate N (qwen38, two cards): the exact prompt-read switches
// (arch/qwen38/pf_exact.hpp) against all of them off, in one load. Load with the env switches whose buffers are set up at
// load (XEN_PF_OWNER_TP2=1 XEN_PF_SEL_OWNER_TP2=1) so every mode can run; Model::set_prefill_exact switches per run.
//
// 1. Bits. Per mode a script of N prompt calls per slot on two slots, the slots' calls alternating, each slot from
//    position 0 again: call sizes on both sides of every lane threshold (under 128 rows: no lanes; 128..639: one lane;
//    640..2,047: two; from 2,048: four) and unaligned sizes (a later call starts between two 64-row lane bounds),
//    positions past 2,048 (the QSA indexer's score + select run), a 1-row decode step after every third call, the last
//    two calls in parts (prefill_begin / prefill_advance, the other slot's decode step between the parts). After every
//    call the last slice's logits must have the bits of mode off; then 8 greedy decode tokens per slot must agree. A
//    mode must have run what it switches (Model::prefill_exact_stats).
// 2. Timing (--pf-exact-sizes P,P..): one P-token prompt from position 0 (the model's chunks) per mode, modes
//    interleaved, median of --pf-exact-reps runs; tok/s = P / wall (the first token's logits read).
// the *-route modes add XEN_PF_ROUTE_OWNER_TP2 (the W4A16 MoE's router + top-k by owner rows; needs no
// buffer at load, only W4A16 prompt experts); they must show route-by-owner calls, every other mode none.
// --pf-exact-modes NAME,NAME runs only those modes (and off, the reference).
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "xenithium/arch/qwen38/model.hpp"
#include "probe.hpp"

namespace q38 = xenithium::arch::qwen38;

namespace {

uint64_t bits_hash(const std::vector<float> &v) {
  uint64_t h = 1469598103934665603ull;
  for (float f : v) {
    uint32_t u = 0;
    std::memcpy(&u, &f, 4);
    for (int i = 0; i < 4; ++i) h = (h ^ ((u >> (8 * i)) & 0xFF)) * 1099511628211ull;
  }
  return h;
}

// Call sizes (rows) per slot, in order; clamped to the model's prefill chunk.
constexpr int kSizes[] = {4096, 700, 130, 2100, 64, 1000, 333, 4096, 129, 2047, 640, 517, 3001, 96, 1500, 4096};
constexpr int kStepEvery = 3;
constexpr int kPartsCalls = 2;   // the slot's last calls in parts
constexpr int kPartLayers = 7;   // layers per part (an odd count: parts end on GDN and on QSA layers)
constexpr int kTailTokens = 8;

struct Mode {
  std::string name;
  q38::PfExact x;
};

struct ScriptResult {
  std::vector<uint64_t> hashes;
  std::vector<int32_t> tail;
  int64_t positions[2] = {};
};

ScriptResult run_script(q38::Model &m, const std::vector<int32_t> &tok, int calls) {
  ScriptResult r;
  std::vector<float> lg;
  constexpr int kSlots = 2;
  for (int s = 0; s < kSlots; ++s) {
    m.use_slot(s);
    m.begin_sequence();
  }
  int next[kSlots] = {};
  const int chunk = m.prefill_chunk();
  for (int i = 0; i < calls; ++i)
    for (int s = 0; s < kSlots; ++s) {
      m.use_slot(s);
      const bool parts = i >= calls - kPartsCalls;
      const int n = std::min(chunk, kSizes[(i + 3 * s) % std::size(kSizes)]);
      const int64_t p = m.position();
      if (p + n + kTailTokens + 1 >= static_cast<int64_t>(tok.size())) throw std::runtime_error("pf-exact-gate: the token file is too short for the script");
      const int32_t *t = tok.data() + p;
      if (parts) {
        m.prefill_begin(t, n);
        while (!m.prefill_advance(kPartLayers)) {
          m.use_slot(1 - s);
          m.step(&next[1 - s], 1);
          next[1 - s] = m.tokens(1)[0];
          m.use_slot(s);
        }
      } else {
        m.prefill(t, n);
      }
      const int rows = (n - 1) % 4 + 1;
      m.logits(rows, lg);
      r.hashes.push_back(bits_hash(lg));
      next[s] = m.tokens(rows)[static_cast<size_t>(rows - 1)];
      if (i % kStepEvery == kStepEvery - 1) {
        m.step(&next[s], 1);
        next[s] = m.tokens(1)[0];
      }
    }
  for (int s = 0; s < kSlots; ++s) {
    m.use_slot(s);
    for (int i = 0; i < kTailTokens; ++i) {
      r.tail.push_back(next[s]);
      m.step(&next[s], 1);
      next[s] = m.tokens(1)[0];
    }
    r.positions[s] = m.position();
  }
  return r;
}

double median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v.empty() ? 0 : v[v.size() / 2];
}

std::string describe(const q38::PfExact &x) {
  char b[192];
  std::snprintf(b, sizeof b, "shared_own %d, owner_tp2 %d, sel_owner_tp2 %d, lanes %d, moe calls %d, route_owner %d", x.shared_own ? 1 : 0, x.owner_tp2,
                x.sel_owner_tp2 ? 1 : 0, x.owner_lanes, x.moe_calls, x.route_owner ? 1 : 0);
  return b;
}

std::vector<Mode> modes() {
  std::vector<Mode> v;
  v.push_back({"off", {}});
  q38::PfExact x;
  x.shared_own = true;
  v.push_back({"shared-own", x});
  x = {};
  x.owner_tp2 = 2;
  v.push_back({"owner2", x});
  x.owner_tp2 = 1;
  v.push_back({"owner1", x});
  x.sel_owner_tp2 = true;
  v.push_back({"owner1-sel", x});
  x.owner_lanes = 2;
  v.push_back({"owner1-sel-l2", x});
  x.owner_lanes = 0;
  x.moe_calls = 1;
  v.push_back({"owner1-sel-moe1", x});
  // the routing by owner on top of owner1-sel-l2 (the switches scripts/b70/serve-2card.sh turns on), at the
  // four-card lane counts, and with the bf16 GDN shares and one MoE call over every lane (a call's routed parts span
  // several lanes' shares)
  x = {};
  x.owner_tp2 = 1, x.sel_owner_tp2 = true, x.owner_lanes = 2, x.route_owner = true;
  v.push_back({"owner1-sel-l2-route", x});
  x.owner_lanes = 0;
  v.push_back({"owner1-sel-route", x});
  x.owner_tp2 = 2, x.owner_lanes = 2, x.moe_calls = 1;
  v.push_back({"owner2-sel-l2-moe1-route", x});
  return v;
}

// --pf-exact-modes: whether mode `name` runs (off always: the reference)
bool mode_wanted(const std::string &name) {
  if (name == "off" || g_pf_exact_modes.empty()) return true;
  std::stringstream ss(g_pf_exact_modes);
  for (std::string t; std::getline(ss, t, ',');)
    if (t == name) return true;
  return false;
}

}  // namespace

int pf_exact_gate(q38::Model &m, const std::vector<int32_t> &tok, int calls, const std::vector<int> &sizes, int reps) {
  int rc = 0;
  auto check = [&](bool ok, const std::string &what) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    rc |= !ok;
  };
  if (m.cards() != 2) throw std::runtime_error("pf-exact-gate: two cards (--tp 2)");
  // the script's sizes reach every lane count and positions past the indexer's select bound only with whole calls
  if (m.prefill_chunk() < 2048) throw std::runtime_error("pf-exact-gate: a prefill chunk of at least 2,048 rows (--pf-chunk; the server runs 4,096)");
  if (calls > static_cast<int>(std::size(kSizes))) {  // the script's positions stay under the context the probe sets up (32K)
    std::printf("pf-exact-gate: %d calls per slot asked, %zu run\n", calls, std::size(kSizes));
    calls = static_cast<int>(std::size(kSizes));
  }
  const q38::PfExact at_load = m.prefill_exact();
  std::printf("pf-exact-gate: switches at load: %s; prefill chunk %d\n", describe(at_load).c_str(), m.prefill_chunk());
  // the modes this load can run (the others need their buffers: the env switch at load)
  std::vector<Mode> run;
  for (const Mode &md : modes()) {
    if (!mode_wanted(md.name)) continue;
    const q38::PfExact got = m.set_prefill_exact(md.x);
    if (!(got == md.x)) {
      std::printf("pf-exact-gate: mode %s skipped: this load runs it as {%s} (set its env switch at load)\n", md.name.c_str(), describe(got).c_str());
      continue;
    }
    run.push_back(md);
  }
  if (calls > 0) {
    if (m.slots() < 2) throw std::runtime_error("pf-exact-gate: needs two slots");
    ScriptResult base;
    for (size_t i = 0; i < run.size(); ++i) {
      const Mode &md = run[i];
      m.set_prefill_exact(md.x);
      const q38::PfExactStats s0 = m.prefill_exact_stats();
      const auto t0 = std::chrono::steady_clock::now();
      const ScriptResult r = run_script(m, tok, calls);
      const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      const q38::PfExactStats s1 = m.prefill_exact_stats();
      const int64_t own = s1.owner_calls - s0.owner_calls, so = s1.shared_own_calls - s0.shared_own_calls, sel = s1.sel_owner_lanes - s0.sel_owner_lanes;
      const int64_t route = s1.route_owner_calls - s0.route_owner_calls;
      std::printf("pf-exact-gate: mode %s: %zu calls on 2 slots to positions %lld / %lld in %.1f s; by owner %lld calls, shared own %lld calls, select by owner %lld lanes, "
                  "routed by owner %lld calls\n",
                  md.name.c_str(), r.hashes.size(), static_cast<long long>(r.positions[0]), static_cast<long long>(r.positions[1]), sec, static_cast<long long>(own),
                  static_cast<long long>(so), static_cast<long long>(sel), static_cast<long long>(route));
      if (i == 0) {
        base = r;
        check(own == 0 && so == 0 && sel == 0 && route == 0, "mode off: no call by owner, no shared-own call, no select by owner, no routing by owner");
        continue;
      }
      size_t same = 0;
      for (size_t j = 0; j < base.hashes.size() && j < r.hashes.size(); ++j) same += base.hashes[j] == r.hashes[j];
      check(same == base.hashes.size() && r.hashes.size() == base.hashes.size(),
            "mode " + md.name + ": every call's last-slice logits bit for bit as mode off (" + std::to_string(same) + " / " + std::to_string(base.hashes.size()) + ")");
      check(r.tail == base.tail, "mode " + md.name + ": greedy decode after the script, the same " + std::to_string(base.tail.size()) + " tokens");
      if (md.x.owner_tp2 != 0) check(own > 0, "mode " + md.name + ": calls ran by owner");
      if (md.x.shared_own && md.x.owner_tp2 == 0) check(so > 0, "mode " + md.name + ": calls ran the shared expert on the own rows");
      if (md.x.sel_owner_tp2) check(sel > 0, "mode " + md.name + ": lanes selected by owner rows");
      // the routing by owner ran in every call by owner of a route mode, and in no call of another mode
      if (md.x.route_owner) check(route > 0 && route == own, "mode " + md.name + ": every call by owner routed its MoE by owner rows (" + std::to_string(route) + " / " + std::to_string(own) + ")");
      else check(route == 0, "mode " + md.name + ": no routing by owner");
    }
    check(m.wire_errors() == 0, "no mailbox / split-sum timeout");
  }
  // timing: one prompt of P tokens per mode, modes interleaved (slot 1 emptied: its KV pages back to the pool)
  m.use_slot(1);
  m.begin_sequence();
  m.use_slot(0);
  for (int P : sizes) {
    if (P < 1 || P + 8 > static_cast<int>(tok.size())) {
      std::printf("pf-exact-gate: timing %d tokens skipped (the token file holds %zu)\n", P, tok.size());
      continue;
    }
    std::vector<std::vector<double>> ms(run.size());
    for (int k = 0; k < reps + 1; ++k)  // run 0 warms up
      for (size_t i = 0; i < run.size(); ++i) {
        m.set_prefill_exact(run[i].x);
        m.begin_sequence();
        std::vector<float> lg;
        const auto t0 = std::chrono::steady_clock::now();
        m.prefill(tok.data(), P);
        m.logits((P - 1) % 4 + 1, lg);
        const double t = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (k > 0) ms[i].push_back(t);
      }
    const double base = median(ms[0]);
    for (size_t i = 0; i < run.size(); ++i) {
      const double t = median(ms[i]);
      std::printf("pf-exact-gate: timing %d tokens, mode %-16s %8.1f ms  %7.0f tok/s  %+.1f %% vs off (median of %d)\n", P, run[i].name.c_str(), t, P / (t / 1000.0),
                  base > 0 ? (base / t - 1.0) * 100.0 : 0.0, reps);
    }
  }
  m.set_prefill_exact(at_load);
  return rc;
}
