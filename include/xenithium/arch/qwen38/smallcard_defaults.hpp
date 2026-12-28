// B-Line · Qwen4-35B-A3B small-card (<= 16 GiB single card) engine-level auto-defaults.
// Host-only, pure decision logic: no SYCL, no Level Zero, no device. src/arch/qwen38/serve.cpp calls
// apply_smallcard_defaults() once per launch (after the options are parsed, before the model is built) so a
// 12 GB B580 / 10 GB B570 / 16 GB Pro B50 gets the small-card settings even when the server is started
// directly (xenithium-server) instead of through scripts/b70/serve-smallcard.sh.
//
// Rules (docs/SMALLCARD.md):
//   - only when ONE card is used (tp == 1) and its discrete VRAM is <= 16 GiB;
//   - an explicit user flag / env override always wins (the *_explicit bits below);
//   - prefill_chunk is capped to 1024 rows (the 4,096 default costs ~1.6 GiB of prompt scratch that the hot
//     experts need more than the prompt read speed does);
//   - kv_lend on, expert_exchange on, moe_cpu auto, copy_lookup 1;
//   - hot_rank is seeded from models/hot-rank/qwen4-35b-a3b.xrc when no ranking was passed and the file exists.
#pragma once

#include <cstdint>
#include <string>

namespace xenithium::arch::qwen38 {

// The single-card VRAM ceiling (GiB) at or below which the small-card defaults apply. A 16 GB Pro B50 reports
// 15.8 GiB to the engine, a 12 GB B580 11.8, a 10 GB B570 9.8; a 24 GB B60 reports 22.3 and is untouched.
inline constexpr double kSmallCardVramMaxGib = 16.0;
// The prompt chunk the small-card defaults cap to (rows; a multiple of 4, as Model requires).
inline constexpr int kSmallCardPrefillChunk = 1024;

// What the caller knows about the launch. Every `*_explicit` bit is true when the user named the setting on the
// command line or in the environment: an explicit setting is never overwritten.
struct SmallCardInputs {
  int tp = 1;                        // cards the launch uses (only tp == 1 is a small card)
  double card_vram_gib = -1.0;       // the card's discrete VRAM in GiB; <= 0 = unknown (no defaults)
  int prefill_chunk = 0;             // 0 = the arch's default (4,096 for qwen38)
  bool prefill_chunk_explicit = false;
  bool kv_lend = true;               // serve::Options::kv_lend == "on"
  bool kv_lend_explicit = false;
  bool expert_exchange = true;       // serve::Options::expert_exchange == "on"
  bool expert_exchange_explicit = false;
  std::string moe_cpu = "off";       // serve::Options::moe_cpu
  bool moe_cpu_explicit = false;
  int copy_lookup = 0;               // serve::Options::copy_lookup
  bool copy_lookup_explicit = false;
  std::string hot_rank;              // serve::Options::hot_rank (empty = none passed)
  bool hot_rank_explicit = false;    // --hot-rank given (also an explicit empty value)
  std::string hot_rank_seed;         // the repo/install-relative seed file, "" = none found
};

struct SmallCardDecision {
  bool applies = false;              // the small-card defaults are in force
  int prefill_chunk = 0;             // the chunk to use (0 = leave the caller's)
  bool kv_lend = true;
  bool expert_exchange = true;
  std::string moe_cpu;
  int copy_lookup = 0;
  std::string hot_rank;              // the ranking file to use ("" = none)
  bool seeded_hot_rank = false;      // hot_rank came from hot_rank_seed, not from the user
  // One line for the server log; empty when nothing changed.
  std::string note;
};

// The pure decision. Deterministic, no I/O, no globals: every rule is exercised by
// tests/test_b580_autodefaults_host.cpp.
inline SmallCardDecision apply_smallcard_defaults(const SmallCardInputs &in) {
  SmallCardDecision d;
  d.prefill_chunk = in.prefill_chunk;
  d.kv_lend = in.kv_lend;
  d.expert_exchange = in.expert_exchange;
  d.moe_cpu = in.moe_cpu;
  d.copy_lookup = in.copy_lookup;
  d.hot_rank = in.hot_rank;
  // One card, and its VRAM known and at or below the ceiling. Two cards are never a small card (the presets
  // budget one card per copy), and an unknown size leaves everything as the user set it.
  if (in.tp != 1 || !(in.card_vram_gib > 0.0) || in.card_vram_gib > kSmallCardVramMaxGib) return d;
  d.applies = true;
  std::string changed;
  auto add = [&changed](const char *what) {
    if (!changed.empty()) changed += ", ";
    changed += what;
  };
  if (!in.prefill_chunk_explicit && (in.prefill_chunk == 0 || in.prefill_chunk > kSmallCardPrefillChunk)) {
    d.prefill_chunk = kSmallCardPrefillChunk;
    add("prefill_chunk 1024");
  }
  if (!in.kv_lend_explicit && !in.kv_lend) {
    d.kv_lend = true;
    add("kv_lend on");
  }
  if (!in.expert_exchange_explicit && !in.expert_exchange) {
    d.expert_exchange = true;
    add("expert_exchange on");
  }
  if (!in.moe_cpu_explicit && in.moe_cpu == "off") {
    d.moe_cpu = "auto";
    add("moe_cpu auto");
  }
  if (!in.copy_lookup_explicit && in.copy_lookup == 0) {
    d.copy_lookup = 1;
    add("copy_lookup 1");
  }
  // The ranking decides WHICH experts stay on the card: an unranked first start reads 85 / 104 tok/s for
  // chat / code against 152 / 215 once ranked (docs/SMALLCARD.md). Seed it only when the user passed none and
  // the seed file exists; an existing ranking is never touched (the server keeps updating it while serving).
  if (!in.hot_rank_explicit && in.hot_rank.empty() && !in.hot_rank_seed.empty()) {
    d.hot_rank = in.hot_rank_seed;
    d.seeded_hot_rank = true;
    add("hot_rank seeded");
  }
  if (!changed.empty()) d.note = "small-card defaults (one card, " + std::to_string(static_cast<int>(in.card_vram_gib * 10 + 0.5) / 10.0).substr(0, 4) +
                                 " GiB <= 16): " + changed;
  return d;
}

// ---- (a) prefill-route hot-expert pre-warming ---------------------------------------------------------------
// During prompt reading a 1,024-row chunk touches nearly every expert of every layer, so the prompt's own routing
// counts are the best predictor of which experts the first decode steps will want. The engine feeds them into
// the hot-exchange candidate queue (model::Placement::add_counts) before decode token 1, so the hottest experts
// promote into VRAM first. Pure math here: the caller does the device reads.
//
// counts: [layer][expert] prompt routing counts (rows x topk, counted once per row and expert, as Placement::add
// does). out: [layer][expert] the delta to hand to Placement::add_counts. scale: the weight of one prompt read
// against one decode step's read (a prompt read is one row of a chunk, a decode read is one step: the prompt's
// counts are scaled down so a long prompt does not drown the live traffic).
inline void prefill_route_seed(const double *counts, size_t n, double scale, double *out) {
  if (!counts || !out || n == 0) return;
  const double s = scale > 0.0 ? scale : 0.0;
  for (size_t i = 0; i < n; ++i) out[i] = counts[i] > 0.0 ? counts[i] * s : 0.0;
}

// The seed's scale: one prompt row counts as 1 / kPrefillSeedRows of a decode step, so a 1,024-row chunk adds at
// most one decode step's worth of evidence per expert. Clamped to (0, 1].
inline constexpr double kPrefillSeedRows = 1024.0;
inline double prefill_seed_scale(int64_t prompt_rows) {
  if (prompt_rows <= 0) return 0.0;
  const double s = static_cast<double>(prompt_rows) / kPrefillSeedRows;
  return s > 1.0 ? 1.0 : s;
}

// ---- (b) latency-adaptive hybrid draft width ----------------------------------------------------------------
// With cold experts (hot < total) a drafted step verifies a block of rows whose cold experts are the UNION of the
// rows' experts, so a wide block pays several cold-expert PCIe reads per layer. When the observed cold-expert
// miss overhead is a large share of the decode step, a narrower block wins. Pure decision, host-testable.
//
// Pure-VRAM (hot >= total) is never touched: the caller checks hybrid() first and the helper returns max_width
// unchanged there.
inline constexpr int kHybridDraftMinWidth = 1;
inline constexpr int kHybridDraftMaxWidth = 6;

struct HybridDraftInputs {
  int64_t hot = 0, total = 0;      // hot experts in VRAM, experts in all (hot < total = hybrid)
  int max_width = kHybridDraftMaxWidth;  // the width the engine would use with every expert in VRAM
  double step_ms = 0.0;            // the measured decode step time (ms); <= 0 = not measured yet
  double cold_ms = 0.0;            // the measured cold-expert share of that step (ms); <= 0 = none seen
};

// The width to verify at. `hot >= total` (pure VRAM) returns max_width unchanged. In hybrid mode the width is
// capped so the cold-expert overhead stays a minority of the step: the wider the block, the more cold experts it
// needs, so the cap falls as cold_ms / step_ms rises. Always within [1, 6] and never above max_width.
inline int hybrid_draft_width(const HybridDraftInputs &in) {
  const int cap = in.max_width < kHybridDraftMinWidth ? kHybridDraftMinWidth
                  : in.max_width > kHybridDraftMaxWidth ? kHybridDraftMaxWidth
                                                        : in.max_width;
  if (in.total <= 0 || in.hot >= in.total) return cap;  // pure VRAM: untouched
  if (!(in.step_ms > 0.0) || !(in.cold_ms > 0.0)) return cap;  // nothing measured yet: keep the width
  const double share = in.cold_ms / in.step_ms;  // 0..1+ of the step spent on cold experts
  // share <= 0.15: the cold path is cheap, keep the full width. Each further 0.15 of share costs one row, down to
  // kHybridDraftMinWidth. (0.15 -> 6, 0.30 -> 5, 0.45 -> 4, 0.60 -> 3, 0.75 -> 2, >= 0.90 -> 1.)
  int w = cap;
  if (share > 0.15) {
    const int drop = static_cast<int>((share - 0.15) / 0.15);
    w = cap - drop;
  }
  if (w < kHybridDraftMinWidth) w = kHybridDraftMinWidth;
  if (w > cap) w = cap;
  return w;
}

}  // namespace xenithium::arch::qwen38
