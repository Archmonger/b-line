// B-Line · host test for the B580 / B570 / Pro B50 zero-flag auto-defaults (v1.5.13, Track 5).
// No GPU, no SYCL, no Level Zero: only the pure decision helpers in
// include/xenithium/arch/qwen38/smallcard_defaults.hpp.
//   g++ -std=c++20 -Wall -Wextra -Werror -Iinclude tests/test_b580_autodefaults_host.cpp -o /tmp/t && /tmp/t
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "xenithium/arch/qwen38/smallcard_defaults.hpp"

using namespace xenithium::arch::qwen38;

static int g_fail = 0, g_checks = 0;
static void chk(bool ok, const char *what) {
  ++g_checks;
  if (!ok) {
    ++g_fail;
    std::fprintf(stderr, "FAIL: %s\n", what);
  }
}
static void chk_eq(int got, int want, const char *what) {
  ++g_checks;
  if (got != want) {
    ++g_fail;
    std::fprintf(stderr, "FAIL: %s (got %d, want %d)\n", what, got, want);
  }
}

// ---- apply_smallcard_defaults: the VRAM classes -------------------------------------------------------------
static void test_vram_classes() {
  // 10 GB B570 (9.8 GiB visible), 12 GB B580 (11.8), 16 GB Pro B50 (15.8): all get the defaults.
  for (double gib : {9.8, 11.8, 15.8, 16.0}) {
    SmallCardInputs in;
    in.tp = 1;
    in.card_vram_gib = gib;
    in.prefill_chunk = 0;  // the arch's 4,096
    in.kv_lend = false;
    in.expert_exchange = false;
    in.moe_cpu = "off";
    in.copy_lookup = 0;
    const SmallCardDecision d = apply_smallcard_defaults(in);
    chk(d.applies, "small card applies at <= 16 GiB");
    chk_eq(d.prefill_chunk, 1024, "prefill_chunk capped to 1024");
    chk(d.kv_lend, "kv_lend on");
    chk(d.expert_exchange, "expert_exchange on");
    chk(d.moe_cpu == "auto", "moe_cpu auto");
    chk_eq(d.copy_lookup, 1, "copy_lookup 1");
    chk(!d.note.empty(), "a note is produced when something changed");
  }
  // 24 GB B60 (22.3 GiB) and 32 GB B70 (31.3): untouched.
  for (double gib : {22.3, 31.3, 32.0}) {
    SmallCardInputs in;
    in.tp = 1;
    in.card_vram_gib = gib;
    in.prefill_chunk = 0;
    in.kv_lend = false;
    in.expert_exchange = false;
    in.moe_cpu = "off";
    in.copy_lookup = 0;
    const SmallCardDecision d = apply_smallcard_defaults(in);
    chk(!d.applies, "no small-card defaults above 16 GiB");
    chk_eq(d.prefill_chunk, 0, "prefill_chunk left at the arch default");
    chk(!d.kv_lend, "kv_lend left off");
    chk(!d.expert_exchange, "expert_exchange left off");
    chk(d.moe_cpu == "off", "moe_cpu left off");
    chk_eq(d.copy_lookup, 0, "copy_lookup left 0");
    chk(d.note.empty(), "no note when nothing changed");
  }
  // Unknown size (<= 0): untouched.
  {
    SmallCardInputs in;
    in.tp = 1;
    in.card_vram_gib = -1.0;
    in.prefill_chunk = 0;
    const SmallCardDecision d = apply_smallcard_defaults(in);
    chk(!d.applies, "unknown VRAM: no defaults");
    chk_eq(d.prefill_chunk, 0, "unknown VRAM: chunk untouched");
  }
}

// ---- tp: two cards are never a small card -------------------------------------------------------------------
static void test_tp() {
  SmallCardInputs in;
  in.tp = 2;
  in.card_vram_gib = 11.8;  // two 12 GB cards: not the small-card path
  in.prefill_chunk = 0;
  in.kv_lend = false;
  const SmallCardDecision d = apply_smallcard_defaults(in);
  chk(!d.applies, "tp=2 never gets the small-card defaults");
  chk_eq(d.prefill_chunk, 0, "tp=2 chunk untouched");
  chk(!d.kv_lend, "tp=2 kv_lend untouched");
  // tp=4 too.
  in.tp = 4;
  chk(!apply_smallcard_defaults(in).applies, "tp=4 never gets the small-card defaults");
}

// ---- explicit overrides are always honored ------------------------------------------------------------------
static void test_explicit_overrides() {
  SmallCardInputs in;
  in.tp = 1;
  in.card_vram_gib = 11.8;
  in.prefill_chunk = 4096;
  in.prefill_chunk_explicit = true;  // the user asked for 4,096 rows
  in.kv_lend = false;
  in.kv_lend_explicit = true;        // the user turned lending off
  in.expert_exchange = false;
  in.expert_exchange_explicit = true;
  in.moe_cpu = "off";
  in.moe_cpu_explicit = true;
  in.copy_lookup = 0;
  in.copy_lookup_explicit = true;
  const SmallCardDecision d = apply_smallcard_defaults(in);
  chk(d.applies, "the small card is still detected");
  chk_eq(d.prefill_chunk, 4096, "explicit --prefill-chunk 4096 wins");
  chk(!d.kv_lend, "explicit --kv-lend off wins");
  chk(!d.expert_exchange, "explicit --expert-exchange off wins");
  chk(d.moe_cpu == "off", "explicit --moe-cpu off wins");
  chk_eq(d.copy_lookup, 0, "explicit --copy-lookup 0 wins");
  chk(d.note.empty(), "nothing changed: no note");
  // A user chunk below the cap is kept as well.
  in.prefill_chunk = 512;
  in.prefill_chunk_explicit = false;
  chk_eq(apply_smallcard_defaults(in).prefill_chunk, 512, "a chunk below the cap is kept");
  // A user chunk above the cap, not explicit, is capped.
  in.prefill_chunk = 4096;
  in.prefill_chunk_explicit = false;
  chk_eq(apply_smallcard_defaults(in).prefill_chunk, 1024, "a chunk above the cap is capped");
}

// ---- hot_rank auto-seed -------------------------------------------------------------------------------------
static void test_hot_rank_seed() {
  SmallCardInputs in;
  in.tp = 1;
  in.card_vram_gib = 11.8;
  in.hot_rank_seed = "models/hot-rank/qwen4-35b-a3b.xrc";
  // No ranking passed, seed exists: seeded.
  {
    const SmallCardDecision d = apply_smallcard_defaults(in);
    chk(d.seeded_hot_rank, "hot_rank seeded when none was passed");
    chk(d.hot_rank == "models/hot-rank/qwen4-35b-a3b.xrc", "the seed path is used");
  }
  // The user passed a ranking: never overwritten.
  {
    SmallCardInputs u = in;
    u.hot_rank = "/tmp/mine.xrc";
    u.hot_rank_explicit = true;
    const SmallCardDecision d = apply_smallcard_defaults(u);
    chk(!d.seeded_hot_rank, "an explicit ranking is not seeded over");
    chk(d.hot_rank == "/tmp/mine.xrc", "the user's ranking is kept");
  }
  // The user passed an explicit empty ranking (XEN_HOT_RANK=): no seed.
  {
    SmallCardInputs u = in;
    u.hot_rank_explicit = true;
    const SmallCardDecision d = apply_smallcard_defaults(u);
    chk(!d.seeded_hot_rank, "an explicit empty ranking is not seeded");
    chk(d.hot_rank.empty(), "no ranking is used");
  }
  // No seed file in this checkout: nothing to seed.
  {
    SmallCardInputs u = in;
    u.hot_rank_seed.clear();
    const SmallCardDecision d = apply_smallcard_defaults(u);
    chk(!d.seeded_hot_rank, "no seed file: not seeded");
    chk(d.hot_rank.empty(), "no ranking is used");
  }
  // A 24 GB card is never seeded.
  {
    SmallCardInputs u = in;
    u.card_vram_gib = 22.3;
    const SmallCardDecision d = apply_smallcard_defaults(u);
    chk(!d.seeded_hot_rank, "a 24 GB card is not seeded");
  }
}

// ---- (a) prefill-route candidate seeding math / bounds / dedup ----------------------------------------------
static void test_prefill_seed() {
  // The scale: a 1,024-row chunk adds at most one decode step's worth of evidence; a 512-row chunk half.
  chk(std::fabs(prefill_seed_scale(1024) - 1.0) < 1e-12, "1024 rows -> scale 1.0");
  chk(std::fabs(prefill_seed_scale(512) - 0.5) < 1e-12, "512 rows -> scale 0.5");
  chk(std::fabs(prefill_seed_scale(4096) - 1.0) < 1e-12, "4096 rows -> clamped to 1.0");
  chk(prefill_seed_scale(0) == 0.0, "0 rows -> scale 0");
  chk(prefill_seed_scale(-5) == 0.0, "negative rows -> scale 0");
  // The delta: counts * scale, negatives and zeros dropped (a count is never negative).
  const double counts[6] = {0.0, 3.0, 7.0, -2.0, 1.0, 0.0};
  double out[6] = {9, 9, 9, 9, 9, 9};
  prefill_route_seed(counts, 6, 0.5, out);
  chk(out[0] == 0.0, "zero count -> zero delta");
  chk(std::fabs(out[1] - 1.5) < 1e-12, "3 counts at scale 0.5 -> 1.5");
  chk(std::fabs(out[2] - 3.5) < 1e-12, "7 counts at scale 0.5 -> 3.5");
  chk(out[3] == 0.0, "a negative count is dropped");
  chk(std::fabs(out[4] - 0.5) < 1e-12, "1 count at scale 0.5 -> 0.5");
  chk(out[5] == 0.0, "zero count -> zero delta (last)");
  // Bounds: a null pointer or an empty range is a no-op (no crash, no write).
  double keep[2] = {42.0, 43.0};
  prefill_route_seed(nullptr, 2, 1.0, keep);
  chk(keep[0] == 42.0 && keep[1] == 43.0, "null counts: no write");
  prefill_route_seed(counts, 0, 1.0, keep);
  chk(keep[0] == 42.0 && keep[1] == 43.0, "empty range: no write");
  prefill_route_seed(counts, 2, 1.0, nullptr);
  chk(true, "null out: no crash");
  // A zero/negative scale zeroes the delta (the seed is off).
  double z[2] = {5.0, 5.0};
  prefill_route_seed(counts, 2, 0.0, z);
  chk(z[0] == 0.0 && z[1] == 0.0, "scale 0 -> zero delta");
  // Dedup is the caller's (Placement::add counts once per row and expert); the helper is a pure scale, so the
  // same count vector always gives the same delta (determinism).
  double a[3] = {}, b[3] = {};
  const double c3[3] = {2.0, 4.0, 6.0};
  prefill_route_seed(c3, 3, 0.25, a);
  prefill_route_seed(c3, 3, 0.25, b);
  chk(a[0] == b[0] && a[1] == b[1] && a[2] == b[2], "the seed is deterministic");
  chk(std::fabs(a[2] - 1.5) < 1e-12, "6 counts at scale 0.25 -> 1.5");
}

// ---- (b) latency-adaptive hybrid draft width ----------------------------------------------------------------
static void test_hybrid_draft_width() {
  // Pure VRAM (hot >= total): never touched, whatever the timings say.
  for (int w = 1; w <= 6; ++w) {
    HybridDraftInputs in;
    in.hot = 10240;
    in.total = 10240;
    in.max_width = w;
    in.step_ms = 10.0;
    in.cold_ms = 9.0;  // a huge "cold" share that must be ignored on pure VRAM
    chk_eq(hybrid_draft_width(in), w, "pure VRAM: width untouched");
  }
  // Hybrid, nothing measured yet: keep the width.
  {
    HybridDraftInputs in;
    in.hot = 4000;
    in.total = 10240;
    in.max_width = 6;
    in.step_ms = 0.0;
    in.cold_ms = 0.0;
    chk_eq(hybrid_draft_width(in), 6, "hybrid, unmeasured: width kept");
  }
  // Hybrid, low miss overhead (share <= 0.15): full width.
  {
    HybridDraftInputs in;
    in.hot = 4000;
    in.total = 10240;
    in.max_width = 6;
    in.step_ms = 10.0;
    in.cold_ms = 1.0;  // share 0.10
    chk_eq(hybrid_draft_width(in), 6, "low miss overhead: full width");
  }
  // Medium: share 0.30 -> 5, 0.45 -> 4, 0.60 -> 3.
  {
    HybridDraftInputs in;
    in.hot = 4000;
    in.total = 10240;
    in.max_width = 6;
    in.step_ms = 10.0;
    in.cold_ms = 3.0;
    chk_eq(hybrid_draft_width(in), 5, "share 0.30 -> width 5");
    in.cold_ms = 4.5;
    chk_eq(hybrid_draft_width(in), 4, "share 0.45 -> width 4");
    in.cold_ms = 6.0;
    chk_eq(hybrid_draft_width(in), 3, "share 0.60 -> width 3");
  }
  // High: share 0.75 -> 2, 0.90 -> 1, and never below 1.
  {
    HybridDraftInputs in;
    in.hot = 4000;
    in.total = 10240;
    in.max_width = 6;
    in.step_ms = 10.0;
    in.cold_ms = 7.5;
    chk_eq(hybrid_draft_width(in), 2, "share 0.75 -> width 2");
    in.cold_ms = 9.0;
    chk_eq(hybrid_draft_width(in), 1, "share 0.90 -> width 1");
    in.cold_ms = 50.0;  // a pathological reading
    chk_eq(hybrid_draft_width(in), 1, "share > 1 -> clamped to 1");
  }
  // The width is always within [1, 6] and never above max_width, across a sweep of shares and caps.
  for (int cap = 1; cap <= 6; ++cap) {
    for (int i = 0; i <= 20; ++i) {
      HybridDraftInputs in;
      in.hot = 100;
      in.total = 10240;
      in.max_width = cap;
      in.step_ms = 10.0;
      in.cold_ms = 0.05 * i;  // share 0 .. 1.0
      const int w = hybrid_draft_width(in);
      chk(w >= 1 && w <= 6, "width within [1, 6]");
      chk(w <= cap, "width never above max_width");
    }
  }
  // A cap above 6 is clamped to 6; a cap below 1 is clamped to 1.
  {
    HybridDraftInputs in;
    in.hot = 10240;
    in.total = 10240;
    in.max_width = 12;
    chk_eq(hybrid_draft_width(in), 6, "max_width 12 clamps to 6");
    in.max_width = 0;
    chk_eq(hybrid_draft_width(in), 1, "max_width 0 clamps to 1");
  }
  // total == 0 (unknown): treated as pure VRAM, untouched.
  {
    HybridDraftInputs in;
    in.hot = 0;
    in.total = 0;
    in.max_width = 4;
    in.step_ms = 10.0;
    in.cold_ms = 9.0;
    chk_eq(hybrid_draft_width(in), 4, "unknown total: width untouched");
  }
}

int main() {
  test_vram_classes();
  test_tp();
  test_explicit_overrides();
  test_hot_rank_seed();
  test_prefill_seed();
  test_hybrid_draft_width();
  std::printf("test_b580_autodefaults_host: %d checks, %d failures\n", g_checks, g_fail);
  return g_fail == 0 ? 0 : 1;
}
