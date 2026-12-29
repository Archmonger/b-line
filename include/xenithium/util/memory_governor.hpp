// Xenithium · the "never-OOM" tiered dynamic memory governor.
//
// Static GPU engines guess their VRAM / host RAM budget once at startup and then die with an out-of-device-memory
// error the moment a desktop compositor's swapchain, a lazy command-graph cache, long-context KV growth or mmap
// page-cache pressure pushes free memory to zero. The governor treats VRAM, host RAM and NVMe as one self-regulating
// elastic pool: it watches free memory and sheds low-priority caches *before* anything reaches zero.
//
// Four pressure levels, worst last:
//
//   GREEN   normal operation. Nothing is asked of the arch.
//   YELLOW  free VRAM < 1.5 GiB or free host RAM < 6.0 GiB: freeze new secondary graph captures, LRU-evict the
//           non-rows==1 command graphs, trim idle prefix-cache snapshots to NVMe.
//   ORANGE  free VRAM < 1.0 GiB or free host RAM < 4.0 GiB: everything in YELLOW, plus shrink the hot-expert VRAM
//           ceiling, spill cold sparse KV blocks, and hot-switch unpinned mmap tables to pread.
//   RED     free VRAM < 0.5 GiB or free host RAM < 2.0 GiB: everything in ORANGE, plus halve the prefill chunk,
//           cap the concurrent active slots and pause admitting new queued requests.
//
// The module is pure policy: it reads a MemorySnapshot from an injectable probe, decides a level, and reports an
// ActionPlan plus optional GovernorHooks callbacks. It links no SYCL and no Level Zero, so the whole decision table
// is unit-testable on a CPU-only host (tests/test_never_oom_host.cpp).
//
// ---- Arch hook pattern (how an arch wires this in) ------------------------------------------------------------
//
//   qwen35 (live):  serve.cpp owns one MemoryGovernor, polls it once per scheduler loop with a probe built from
//                   l0::vram_state (sysman free VRAM, when the platform reports it) + /proc/meminfo MemAvailable,
//                   and applies the actions the runtime already supports: the prefill chunk cap
//                   (Model::set_prefill_options -> prefill_chunk_run), the prefix-cache trim
//                   (BatchEngine::governor_trim_prefix_cache) and the admission gate
//                   (BatchEngine::set_admission_paused).
//   hy41 (ready):   the same governor drives the hybrid command-graph bucket cache: YELLOW evicts the non-rows==1
//                   buckets and locks new captures to rows==1, ORANGE shrinks the W-TinyLFU hot-expert VRAM ceiling
//                   and spills cold sparse KV, RED halves the prefill chunk and pauses admission.
//   muse (ready):   YELLOW trims the prefix-cache snapshots, ORANGE drops the RAM-tier KV cap, RED pauses admission.
//   nemochonk (ready): YELLOW freezes the secondary graph captures, ORANGE spills cold KV, RED caps the active slots.
//
// An arch implements the hooks it actually has and leaves the rest null: a null hook is simply not called, and the
// ActionPlan still reports what the level asked for (so a log line or /metrics can show the gap).
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>

namespace xenithium::util {

// ---- pressure levels -------------------------------------------------------------------------------------------
enum class PressureLevel : uint8_t { green = 0, yellow = 1, orange = 2, red = 3 };

inline constexpr int kPressureLevels = 4;

inline const char *to_string(PressureLevel l) {
  switch (l) {
    case PressureLevel::green: return "GREEN";
    case PressureLevel::yellow: return "YELLOW";
    case PressureLevel::orange: return "ORANGE";
    case PressureLevel::red: return "RED";
  }
  return "GREEN";
}

inline constexpr uint64_t kMiB = 1024ull * 1024ull;
inline constexpr uint64_t kGiB = 1024ull * kMiB;
// Discrete VRAM ceiling (GiB) at or below which tighter small-card VRAM pressure thresholds apply
// (12 GB B580 / 10 GB B570 / 16 GB B50 / capped-12 GB B70).
inline constexpr double kSmallCardGovernorMaxGib = 16.0;

// Deadlock-free admission invariant: NEVER block admission when the server is idle (running_requests == 0).
// When RED pressure pauses admission and at least one request is already running, hold additional queued requests
// until pressure clears or the active request finishes.
inline bool should_block_admission(bool pause_admission, size_t running_requests) noexcept {
  return pause_admission && running_requests > 0;
}

// ---- thresholds ------------------------------------------------------------------------------------------------
// A level triggers when free VRAM is *below* its VRAM threshold OR free host RAM is *below* its RAM threshold.
// The defaults are the cookbook's: YELLOW 1.5 GiB / 6 GiB, ORANGE 1.0 GiB / 4 GiB, RED 0.5 GiB / 2 GiB.
struct GovernorThresholds {
  uint64_t yellow_vram_bytes = 1536ull * kMiB;  // 1.5 GiB
  uint64_t orange_vram_bytes = 1024ull * kMiB;  // 1.0 GiB
  uint64_t red_vram_bytes = 512ull * kMiB;      // 0.5 GiB
  uint64_t yellow_ram_bytes = 6ull * kGiB;
  uint64_t orange_ram_bytes = 4ull * kGiB;
  uint64_t red_ram_bytes = 2ull * kGiB;
  // Recovery margin: a level is only left once free memory is this far *above* the threshold that triggered it, so a
  // value hovering on a boundary does not flap between two tiers every poll.
  uint64_t hysteresis_vram_bytes = 256ull * kMiB;
  uint64_t hysteresis_ram_bytes = 512ull * kMiB;
  // Minimum time between two probes (ms). 0 = probe on every poll. Steady-state decode overhead is one clock read.
  uint64_t poll_interval_ms = 250;
  // Rate limit for the level-change log lines (ms). 0 = log every change.
  uint64_t log_interval_ms = 2000;
};

// Default thresholds calibrated for the card's visible VRAM budget (GiB; <= 0 or > 16 GiB keeps the standard
// 1536/1024/512 MiB thresholds; <= 16 GiB small cards use 640/384/192 MiB with 128 MiB hysteresis so an idle
// 12 GB / 16 GB server with 0.75 GiB reserve starts cleanly in GREEN instead of false-triggering RED).
GovernorThresholds default_thresholds_for_vram(double card_vram_gib);

// Clamp a threshold set into a monotonic, non-degenerate one: red <= orange <= yellow on both axes, and every
// threshold at least 1 byte. Returns true when the set was already valid (nothing was changed).
bool sanitize_thresholds(GovernorThresholds &t);

// ---- memory snapshot -------------------------------------------------------------------------------------------
// What the probe saw. `vram_available == false` means the platform cannot report free device memory (WSL2, a
// missing sysman, an integrated GPU): the governor then decides from host RAM alone and never treats the missing
// figure as zero free VRAM (which would lock it into RED forever).
struct MemorySnapshot {
  uint64_t vram_free_bytes = 0;
  bool vram_available = false;
  uint64_t ram_available_bytes = 0;
  bool ram_available = false;
};

// The probe the governor calls. A host test injects a lambda over a scripted snapshot; the runtime passes one that
// reads sysman free VRAM (when available) and /proc/meminfo MemAvailable.
using ProbeFn = std::function<MemorySnapshot()>;

// /proc/meminfo's `MemAvailable:` line, in bytes. 0 = the line is missing, malformed or the value overflows.
uint64_t parse_meminfo_available_bytes(const std::string &meminfo_text);
// The same, read from /proc/meminfo. 0 = unreadable.
uint64_t read_meminfo_available_bytes();

// ---- action plan -----------------------------------------------------------------------------------------------
// What a level asks of the arch. Every field is a plain flag so an arch can apply the ones it has and ignore the
// rest; `prefill_chunk_scale` is the one continuous knob (1.0 = unchanged, 0.5 = halve the prefill chunk).
struct ActionPlan {
  bool freeze_secondary_graphs = false;  // stop capturing new secondary (non-rows==1) command graphs
  bool evict_secondary_graphs = false;   // LRU-evict the captured non-rows==1 graphs (keep rows==1)
  bool trim_prefix_cache_to_spill = false;  // trim idle prefix-cache snapshots to NVMe
  bool shrink_hot_experts = false;       // lower the W-TinyLFU hot-expert VRAM ceiling
  bool spill_cold_kv = false;            // spill cold sparse KV blocks to NVMe
  bool fallback_mmap_to_pread = false;   // hot-switch unpinned mmap tables to pread + a bounded row cache
  bool halve_prefill_chunk = false;      // halve the prefill chunk size
  bool cap_active_slots = false;         // cap the concurrent active slots / verify batch width
  bool pause_admission = false;          // stop admitting new queued requests until pressure clears
  double prefill_chunk_scale = 1.0;      // 1.0 = unchanged, 0.5 = half
};

// The plan a level asks for. Pure: no state, no I/O.
ActionPlan plan_for(PressureLevel level);

// ---- hooks -----------------------------------------------------------------------------------------------------
// The arch's reactions. Any of them may be null. `on_level_change` is called on every transition (from -> to);
// the per-level hooks are called on the transition *into* that level, so an arch that only cares about RED can
// implement `on_red` alone.
struct GovernorHooks {
  std::function<void(PressureLevel from, PressureLevel to)> on_level_change;
  std::function<void()> on_yellow;
  std::function<void()> on_orange;
  std::function<void()> on_red;
  std::function<void()> on_recover;  // called when the level steps back down (to < from)
};

// ---- telemetry -------------------------------------------------------------------------------------------------
struct GovernorStats {
  PressureLevel level = PressureLevel::green;
  PressureLevel peak_level = PressureLevel::green;
  uint64_t transitions = 0;  // level changes since start
  uint64_t escalations = 0;  // changes to a worse level
  uint64_t recoveries = 0;   // changes to a better level
  uint64_t polls = 0;        // probes actually taken (after throttling)
  uint64_t throttled = 0;    // poll() calls skipped by poll_interval_ms
  uint64_t hook_calls = 0;   // hook invocations (level-change + per-level)
  uint64_t hook_errors = 0;  // hooks that threw (swallowed: a governor must never take the server down)
  MemorySnapshot last{};
  ActionPlan plan{};
  bool enabled = true;
};

// ---- the governor ----------------------------------------------------------------------------------------------
// Thread-safe: the serving loop polls it while admission and the decode path read level() / plan() concurrently.
class MemoryGovernor {
 public:
  // `probe` may be empty: poll() then leaves the level at GREEN (nothing to decide from).
  MemoryGovernor(ProbeFn probe, GovernorThresholds thresholds, GovernorHooks hooks = {});
  ~MemoryGovernor();

  MemoryGovernor(const MemoryGovernor &) = delete;
  MemoryGovernor &operator=(const MemoryGovernor &) = delete;

  // Probe and re-decide. `force` skips the poll_interval_ms throttle (a caller that knows something changed, and
  // the tests). Returns the level in force after the call.
  PressureLevel poll(bool force = false);

  // Decide from an explicit snapshot (no probe, no throttle). The tests drive the decision table through this.
  PressureLevel observe(const MemorySnapshot &snap);

  PressureLevel level() const;
  ActionPlan plan() const;
  GovernorStats stats() const;
  const GovernorThresholds &thresholds() const { return th_; }

  // XEN_NEVER_OOM=0 (or off/false/no) disables the governor: poll() keeps GREEN and calls no hook.
  bool enabled() const { return enabled_.load(std::memory_order_acquire); }
  void set_enabled(bool on);

  // The level a snapshot maps to, ignoring hysteresis and the current level. Pure; the tests use it directly.
  PressureLevel classify(const MemorySnapshot &snap) const;

 private:
  // The level the snapshot maps to, with the recovery margin applied against `current`.
  PressureLevel decide(const MemorySnapshot &snap, PressureLevel current) const;
  void apply(PressureLevel next, const MemorySnapshot &snap);

  ProbeFn probe_;
  GovernorThresholds th_;
  GovernorHooks hooks_;
  std::atomic<bool> enabled_{true};

  mutable std::mutex mu_;
  PressureLevel level_ = PressureLevel::green;
  PressureLevel peak_ = PressureLevel::green;
  ActionPlan plan_{};
  MemorySnapshot last_{};
  uint64_t transitions_ = 0, escalations_ = 0, recoveries_ = 0, polls_ = 0, throttled_ = 0;
  uint64_t hook_calls_ = 0, hook_errors_ = 0;
  int64_t last_poll_ms_ = -1;  // monotonic ms of the last probe (-1: none yet)
  int64_t last_log_ms_ = -1;   // monotonic ms of the last level-change log line
};

// ---- environment -----------------------------------------------------------------------------------------------
// The governor's settings from the environment:
//   XEN_NEVER_OOM=0|1                      (default 1: enabled; 0 = off, level stays GREEN, no hook runs)
//   XEN_NEVER_OOM_YELLOW_VRAM_MIB / _ORANGE_ / _RED_   free-VRAM thresholds, MiB
//   XEN_NEVER_OOM_YELLOW_RAM_MIB  / _ORANGE_ / _RED_   free-host-RAM thresholds, MiB
//   XEN_NEVER_OOM_HYSTERESIS_VRAM_MIB / _RAM_MIB       recovery margins, MiB
//   XEN_NEVER_OOM_POLL_MS                              probe interval, ms
// A value that is not a positive integer, or a set that is not monotonic (red <= orange <= yellow), is reported on
// stderr and the default is kept for that field: a typo never silently disables the governor.
struct GovernorEnv {
  bool enabled = true;
  GovernorThresholds thresholds{};
  bool warned = false;  // an override was rejected (the caller may log it once)
  bool vram_explicit = false;  // a VRAM threshold came from the environment: settle_vram_thresholds leaves them alone
};

// A server that has loaded its weights and sized its KV pool from the card has filled it on purpose: what is still free
// then is its normal state, not pressure. When that is at or under YELLOW + the recovery margin, the VRAM thresholds
// (and the margin) shrink by one factor so that YELLOW sits at half of it. Call once, after the load and the warm-up.
// free_bytes <= 0 (not reported), a card with room to spare and thresholds set by hand change nothing.
// Returns true when the thresholds changed.
bool settle_vram_thresholds(GovernorEnv &env, int64_t free_bytes);

GovernorEnv governor_env_from_environ(double card_vram_gib = 0.0);
// The same, from an explicit name -> value lookup (the tests pass a map instead of touching the process env).
GovernorEnv governor_env_from(const std::function<const char *(const char *)> &get);
GovernorEnv governor_env_from_for_vram(const std::function<const char *(const char *)> &get, double card_vram_gib);

// A probe over the real machine: sysman free VRAM when the platform reports it, /proc/meminfo MemAvailable.
// `vram_free_bytes` < 0 means "not available" (the governor then decides from host RAM alone).
ProbeFn make_system_probe(std::function<int64_t()> vram_free_bytes);

}  // namespace xenithium::util
