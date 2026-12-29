// Host unit tests for the "never-OOM" tiered dynamic memory governor (xenithium/util/memory_governor.hpp).
// CPU-only: no SYCL, no Level Zero, no GPU call. The probe is injected, so the whole decision table is exercised
// against scripted snapshots.
#include "xenithium/util/memory_governor.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace xenithium::util;

namespace {

int g_fail = 0;
void check(bool ok, const char *what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) ++g_fail;
}

MemorySnapshot vram_only(uint64_t free_bytes) {
  MemorySnapshot s;
  s.vram_free_bytes = free_bytes;
  s.vram_available = true;
  s.ram_available_bytes = 64ull * kGiB;  // plenty: only the VRAM axis votes
  s.ram_available = true;
  return s;
}

MemorySnapshot ram_only(uint64_t free_bytes) {
  MemorySnapshot s;
  s.vram_available = false;  // the platform cannot report free VRAM (WSL2 / no sysman)
  s.ram_available_bytes = free_bytes;
  s.ram_available = true;
  return s;
}

MemorySnapshot both(uint64_t vram, uint64_t ram) {
  MemorySnapshot s;
  s.vram_free_bytes = vram;
  s.vram_available = true;
  s.ram_available_bytes = ram;
  s.ram_available = true;
  return s;
}

}  // namespace

int main() {
  // ---- 1. /proc/meminfo parsing --------------------------------------------------------------------------------
  {
    const std::string real =
        "MemTotal:       65865316 kB\n"
        "MemFree:         1234567 kB\n"
        "MemAvailable:   41943040 kB\n"
        "Buffers:          123456 kB\n";
    check(parse_meminfo_available_bytes(real) == 41943040ull * 1024ull, "parse_meminfo_available_bytes reads MemAvailable");
    check(parse_meminfo_available_bytes("MemTotal: 100 kB\nMemFree: 50 kB\n") == 0, "parse_meminfo_available_bytes: missing field -> 0");
    check(parse_meminfo_available_bytes("") == 0, "parse_meminfo_available_bytes: empty text -> 0");
    check(parse_meminfo_available_bytes("MemAvailable: notanumber kB\n") == 0, "parse_meminfo_available_bytes: malformed value -> 0");
    check(parse_meminfo_available_bytes("MemAvailable: 12345\n") == 0, "parse_meminfo_available_bytes: missing kB unit -> 0");
    check(parse_meminfo_available_bytes("MemAvailable: -5 kB\n") == 0, "parse_meminfo_available_bytes: negative -> 0");
    // a value that would overflow bytes (kib * 1024) is refused rather than wrapped
    check(parse_meminfo_available_bytes("MemAvailable: 18446744073709551615 kB\n") == 0,
          "parse_meminfo_available_bytes: huge value -> 0 (no overflow)");
    check(parse_meminfo_available_bytes("MemAvailable: 0 kB\n") == 0, "parse_meminfo_available_bytes: zero -> 0");
    // the real /proc/meminfo on this host (a Linux box always has MemAvailable)
    const uint64_t live = read_meminfo_available_bytes();
    check(live > 0, "read_meminfo_available_bytes reads this host's /proc/meminfo");
  }

  // ---- 2. the plan table ---------------------------------------------------------------------------------------
  {
    const ActionPlan g = plan_for(PressureLevel::green);
    check(!g.freeze_secondary_graphs && !g.evict_secondary_graphs && !g.trim_prefix_cache_to_spill && !g.shrink_hot_experts &&
              !g.spill_cold_kv && !g.fallback_mmap_to_pread && !g.halve_prefill_chunk && !g.cap_active_slots && !g.pause_admission &&
              g.prefill_chunk_scale == 1.0,
          "GREEN plan asks for nothing (scale 1.0, no pause)");
    const ActionPlan y = plan_for(PressureLevel::yellow);
    check(y.freeze_secondary_graphs && y.evict_secondary_graphs && y.trim_prefix_cache_to_spill, "YELLOW: freeze + evict secondary graphs, trim prefix cache");
    check(!y.shrink_hot_experts && !y.spill_cold_kv && !y.pause_admission && y.prefill_chunk_scale == 1.0, "YELLOW: nothing from ORANGE/RED");
    const ActionPlan o = plan_for(PressureLevel::orange);
    check(o.freeze_secondary_graphs && o.evict_secondary_graphs && o.trim_prefix_cache_to_spill, "ORANGE: keeps every YELLOW action");
    check(o.shrink_hot_experts && o.spill_cold_kv && o.fallback_mmap_to_pread, "ORANGE: shrink hot experts, spill cold KV, mmap -> pread");
    check(!o.halve_prefill_chunk && !o.pause_admission && o.prefill_chunk_scale == 1.0, "ORANGE: nothing from RED");
    const ActionPlan r = plan_for(PressureLevel::red);
    check(r.freeze_secondary_graphs && r.shrink_hot_experts && r.spill_cold_kv && r.fallback_mmap_to_pread, "RED: keeps every ORANGE action");
    check(r.halve_prefill_chunk && r.cap_active_slots && r.pause_admission && r.prefill_chunk_scale == 0.5,
          "RED: halve prefill chunk (scale 0.5), cap active slots, pause admission");
    check(std::string(to_string(PressureLevel::green)) == "GREEN" && std::string(to_string(PressureLevel::yellow)) == "YELLOW" &&
              std::string(to_string(PressureLevel::orange)) == "ORANGE" && std::string(to_string(PressureLevel::red)) == "RED",
          "to_string names all four levels");
  }

  // ---- 3. escalation through the VRAM axis ---------------------------------------------------------------------
  {
    MemoryGovernor gov(nullptr, GovernorThresholds{});
    check(gov.level() == PressureLevel::green, "a fresh governor starts GREEN");
    check(gov.observe(vram_only(8ull * kGiB)) == PressureLevel::green, "8 GiB free VRAM -> GREEN");
    check(gov.observe(vram_only(1536ull * kMiB - 1)) == PressureLevel::yellow, "just under 1.5 GiB free VRAM -> YELLOW");
    check(gov.observe(vram_only(1024ull * kMiB - 1)) == PressureLevel::orange, "just under 1.0 GiB free VRAM -> ORANGE");
    check(gov.observe(vram_only(512ull * kMiB - 1)) == PressureLevel::red, "just under 0.5 GiB free VRAM -> RED");
    const GovernorStats st = gov.stats();
    check(st.transitions == 3 && st.escalations == 3 && st.recoveries == 0, "3 escalations, 0 recoveries");
    check(st.peak_level == PressureLevel::red, "peak level RED");
    check(st.plan.pause_admission && st.plan.prefill_chunk_scale == 0.5, "stats carry the RED plan");
    check(st.last.vram_available && st.last.vram_free_bytes == 512ull * kMiB - 1, "stats carry the last snapshot");
  }

  // ---- 4. escalation through the host RAM axis -----------------------------------------------------------------
  {
    MemoryGovernor gov(nullptr, GovernorThresholds{});
    check(gov.observe(ram_only(16ull * kGiB)) == PressureLevel::green, "16 GiB free host RAM -> GREEN");
    check(gov.observe(ram_only(6ull * kGiB - 1)) == PressureLevel::yellow, "just under 6 GiB free host RAM -> YELLOW");
    check(gov.observe(ram_only(4ull * kGiB - 1)) == PressureLevel::orange, "just under 4 GiB free host RAM -> ORANGE");
    check(gov.observe(ram_only(2ull * kGiB - 1)) == PressureLevel::red, "just under 2 GiB free host RAM -> RED");
    check(gov.stats().escalations == 3, "RAM axis escalates through all four levels");
  }

  // ---- 5. the worse of the two axes wins ----------------------------------------------------------------------
  {
    MemoryGovernor gov(nullptr, GovernorThresholds{});
    check(gov.observe(both(8ull * kGiB, 3ull * kGiB)) == PressureLevel::orange, "plenty of VRAM but 3 GiB RAM -> ORANGE");
    check(gov.observe(both(700ull * kMiB, 32ull * kGiB)) == PressureLevel::orange, "700 MiB VRAM but plenty of RAM -> ORANGE");
    check(gov.observe(both(400ull * kMiB, 32ull * kGiB)) == PressureLevel::red, "400 MiB VRAM but plenty of RAM -> RED");
  }

  // ---- 6. hysteresis: no flapping, one step per poll ----------------------------------------------------------
  {
    MemoryGovernor gov(nullptr, GovernorThresholds{});
    check(gov.observe(vram_only(400ull * kMiB)) == PressureLevel::red, "400 MiB VRAM -> RED");
    // 0.5 GiB + 256 MiB margin = 768 MiB: below it RED holds even though the raw level is ORANGE
    check(gov.observe(vram_only(600ull * kMiB)) == PressureLevel::red, "600 MiB VRAM (inside the RED margin) stays RED");
    check(gov.observe(vram_only(768ull * kMiB - 1)) == PressureLevel::red, "767 MiB VRAM (1 byte inside the margin) stays RED");
    check(gov.observe(vram_only(768ull * kMiB)) == PressureLevel::orange, "768 MiB VRAM (clear of the RED margin) steps down to ORANGE");
    // ORANGE holds until 1.0 GiB + 256 MiB = 1280 MiB
    check(gov.observe(vram_only(1100ull * kMiB)) == PressureLevel::orange, "1100 MiB VRAM (inside the ORANGE margin) stays ORANGE");
    check(gov.observe(vram_only(1280ull * kMiB)) == PressureLevel::yellow, "1280 MiB VRAM (clear of the ORANGE margin) steps down to YELLOW");
    // YELLOW holds until 1.5 GiB + 256 MiB = 1792 MiB
    check(gov.observe(vram_only(1700ull * kMiB)) == PressureLevel::yellow, "1700 MiB VRAM (inside the YELLOW margin) stays YELLOW");
    check(gov.observe(vram_only(1792ull * kMiB)) == PressureLevel::green, "1792 MiB VRAM (clear of the YELLOW margin) steps down to GREEN");
    const GovernorStats st = gov.stats();
    check(st.recoveries == 3 && st.escalations == 1, "one escalation, three step-down recoveries");
    check(st.peak_level == PressureLevel::red && st.level == PressureLevel::green, "peak stays RED, level back to GREEN");
  }

  // ---- 7. a missing VRAM figure never votes (WSL2 / no sysman) -------------------------------------------------
  {
    MemoryGovernor gov(nullptr, GovernorThresholds{});
    MemorySnapshot s;
    s.vram_available = false;  // no sysman: the figure is unknown, NOT zero
    s.ram_available_bytes = 32ull * kGiB;
    s.ram_available = true;
    check(gov.observe(s) == PressureLevel::green, "vram_available=false with plenty of RAM stays GREEN (no false RED)");
    s.ram_available_bytes = 1ull * kGiB;
    check(gov.observe(s) == PressureLevel::red, "vram_available=false still escalates on host RAM alone");
    MemorySnapshot none;  // nothing readable at all
    MemoryGovernor gov2(nullptr, GovernorThresholds{});
    check(gov2.observe(none) == PressureLevel::green, "no figure at all -> GREEN (never a false RED)");
  }

  // ---- 8. XEN_NEVER_OOM=0 opt-out ------------------------------------------------------------------------------
  {
    int hook_calls = 0;
    GovernorHooks hooks;
    hooks.on_level_change = [&](PressureLevel, PressureLevel) { ++hook_calls; };
    hooks.on_yellow = [&] { ++hook_calls; };
    hooks.on_orange = [&] { ++hook_calls; };
    hooks.on_red = [&] { ++hook_calls; };
    hooks.on_recover = [&] { ++hook_calls; };
    MemoryGovernor gov(nullptr, GovernorThresholds{}, hooks);
    gov.set_enabled(false);
    check(gov.observe(vram_only(100ull * kMiB)) == PressureLevel::green, "disabled governor stays GREEN under 100 MiB free VRAM");
    check(gov.observe(ram_only(100ull * kMiB)) == PressureLevel::green, "disabled governor stays GREEN under 100 MiB free RAM");
    check(hook_calls == 0, "disabled governor invokes 0 hooks");
    check(gov.stats().transitions == 0 && !gov.stats().enabled, "disabled governor records 0 transitions and reports enabled=false");
    check(gov.plan().prefill_chunk_scale == 1.0 && !gov.plan().pause_admission, "disabled governor keeps the GREEN plan");
    // and the env spelling of the same switch
    const std::map<std::string, std::string> env{{"XEN_NEVER_OOM", "0"}};
    const GovernorEnv e = governor_env_from([&](const char *n) -> const char * {
      const auto it = env.find(n);
      return it == env.end() ? nullptr : it->second.c_str();
    });
    check(!e.enabled, "XEN_NEVER_OOM=0 parses as disabled");
    const std::map<std::string, std::string> env_off{{"XEN_NEVER_OOM", "off"}};
    check(!governor_env_from([&](const char *n) -> const char * {
             const auto it = env_off.find(n);
             return it == env_off.end() ? nullptr : it->second.c_str();
           }).enabled,
          "XEN_NEVER_OOM=off parses as disabled");
    check(governor_env_from([](const char *) -> const char * { return nullptr; }).enabled, "unset XEN_NEVER_OOM defaults to enabled");
  }

  // ---- 9. hooks fire on the transition, and only then ----------------------------------------------------------
  {
    std::vector<std::string> log;
    GovernorHooks hooks;
    hooks.on_level_change = [&](PressureLevel f, PressureLevel t) { log.push_back(std::string(to_string(f)) + "->" + to_string(t)); };
    hooks.on_yellow = [&] { log.push_back("hook:yellow"); };
    hooks.on_orange = [&] { log.push_back("hook:orange"); };
    hooks.on_red = [&] { log.push_back("hook:red"); };
    hooks.on_recover = [&] { log.push_back("hook:recover"); };
    MemoryGovernor gov(nullptr, GovernorThresholds{}, hooks);
    gov.observe(vram_only(8ull * kGiB));   // GREEN -> GREEN: no hook
    gov.observe(vram_only(1200ull * kMiB));  // -> YELLOW
    gov.observe(vram_only(1200ull * kMiB));  // YELLOW -> YELLOW: no hook
    gov.observe(vram_only(900ull * kMiB));   // -> ORANGE
    gov.observe(vram_only(300ull * kMiB));   // -> RED
    gov.observe(vram_only(8ull * kGiB));     // -> ORANGE (one step)
    const std::vector<std::string> want = {"GREEN->YELLOW", "hook:yellow", "YELLOW->ORANGE", "hook:orange",
                                           "ORANGE->RED",   "hook:red",    "RED->ORANGE",    "hook:recover"};
    check(log == want, "hooks fire once per transition, in order (no hook on a hold)");
    const GovernorStats st = gov.stats();
    check(st.hook_calls == 8, "hook_calls counts the level-change and per-level hooks");
    check(st.hook_errors == 0, "no hook errors");
    // a throwing hook is counted and swallowed
    GovernorHooks bad;
    bad.on_red = [] { throw std::runtime_error("boom"); };
    MemoryGovernor gov2(nullptr, GovernorThresholds{}, bad);
    check(gov2.observe(vram_only(100ull * kMiB)) == PressureLevel::red, "a throwing hook does not stop the level change");
    check(gov2.stats().hook_errors == 1, "a throwing hook is counted in hook_errors");
  }

  // ---- 10. threshold sanitization ------------------------------------------------------------------------------
  {
    GovernorThresholds t;
    check(sanitize_thresholds(t), "the default thresholds are already valid");
    GovernorThresholds bad;
    bad.red_vram_bytes = 2ull * kGiB;
    bad.orange_vram_bytes = 1ull * kGiB;
    bad.yellow_vram_bytes = 512ull * kMiB;  // inverted: red > orange > yellow
    check(!sanitize_thresholds(bad), "an inverted set reports that it was changed");
    check(bad.red_vram_bytes <= bad.orange_vram_bytes && bad.orange_vram_bytes <= bad.yellow_vram_bytes,
          "sanitize_thresholds makes red <= orange <= yellow (VRAM)");
    GovernorThresholds zero;
    zero.red_ram_bytes = zero.orange_ram_bytes = zero.yellow_ram_bytes = 0;
    sanitize_thresholds(zero);
    check(zero.red_ram_bytes >= 1 && zero.orange_ram_bytes >= 1 && zero.yellow_ram_bytes >= 1, "sanitize_thresholds floors a 0 threshold at 1 byte");
    // a governor built with an inverted set still behaves monotonically
    GovernorThresholds inv;
    inv.red_vram_bytes = 2ull * kGiB;
    inv.orange_vram_bytes = 1ull * kGiB;
    inv.yellow_vram_bytes = 512ull * kMiB;
    MemoryGovernor gov(nullptr, inv);
    check(gov.thresholds().red_vram_bytes <= gov.thresholds().orange_vram_bytes, "the governor sanitizes its thresholds at construction");
    check(gov.observe(vram_only(3ull * kGiB)) == PressureLevel::green, "a sanitized inverted set still classifies 3 GiB as GREEN");
  }

  // ---- 11. environment overrides -------------------------------------------------------------------------------
  {
    auto env_of = [](const std::map<std::string, std::string> &m) {
      return governor_env_from([&](const char *n) -> const char * {
        const auto it = m.find(n);
        return it == m.end() ? nullptr : it->second.c_str();
      });
    };
    const GovernorEnv good = env_of({{"XEN_NEVER_OOM_YELLOW_VRAM_MIB", "2048"},
                                     {"XEN_NEVER_OOM_ORANGE_VRAM_MIB", "1536"},
                                     {"XEN_NEVER_OOM_RED_VRAM_MIB", "1024"},
                                     {"XEN_NEVER_OOM_YELLOW_RAM_MIB", "8192"},
                                     {"XEN_NEVER_OOM_ORANGE_RAM_MIB", "6144"},
                                     {"XEN_NEVER_OOM_RED_RAM_MIB", "4096"},
                                     {"XEN_NEVER_OOM_POLL_MS", "500"}});
    check(good.thresholds.yellow_vram_bytes == 2048ull * kMiB && good.thresholds.red_vram_bytes == 1024ull * kMiB,
          "XEN_NEVER_OOM_*_VRAM_MIB overrides the VRAM thresholds");
    check(good.thresholds.yellow_ram_bytes == 8192ull * kMiB && good.thresholds.red_ram_bytes == 4096ull * kMiB,
          "XEN_NEVER_OOM_*_RAM_MIB overrides the RAM thresholds");
    check(good.thresholds.poll_interval_ms == 500, "XEN_NEVER_OOM_POLL_MS overrides the poll interval");
    check(!good.warned, "a valid override set warns about nothing");
    // a non-numeric value is rejected and the default kept
    const GovernorEnv junk = env_of({{"XEN_NEVER_OOM_RED_VRAM_MIB", "abc"}});
    check(junk.warned && junk.thresholds.red_vram_bytes == GovernorThresholds{}.red_vram_bytes,
          "a non-numeric override is rejected and the default kept");
    const GovernorEnv neg = env_of({{"XEN_NEVER_OOM_RED_VRAM_MIB", "-5"}});
    check(neg.warned && neg.thresholds.red_vram_bytes == GovernorThresholds{}.red_vram_bytes, "a negative override is rejected");
    // a non-monotonic set is rejected as a whole
    const GovernorEnv nonmono = env_of({{"XEN_NEVER_OOM_RED_VRAM_MIB", "4096"}, {"XEN_NEVER_OOM_YELLOW_VRAM_MIB", "1024"}});
    check(nonmono.warned && nonmono.thresholds.yellow_vram_bytes == GovernorThresholds{}.yellow_vram_bytes &&
              nonmono.thresholds.red_vram_bytes == GovernorThresholds{}.red_vram_bytes,
          "a non-monotonic override set is rejected and the defaults kept");
  }

  // ---- 12. poll_interval_ms throttling -------------------------------------------------------------------------
  {
    std::atomic<int> probes{0};
    GovernorThresholds th;
    th.poll_interval_ms = 60000;  // a minute: the second poll is throttled
    MemoryGovernor gov(
        [&] {
          ++probes;
          return vram_only(8ull * kGiB);
        },
        th);
    check(gov.poll() == PressureLevel::green, "the first poll probes");
    check(probes.load() == 1, "the first poll called the probe once");
    check(gov.poll() == PressureLevel::green, "the second poll is throttled");
    check(probes.load() == 1, "the throttled poll did not call the probe");
    check(gov.stats().throttled == 1 && gov.stats().polls == 1, "stats count the throttled poll");
    check(gov.poll(/*force=*/true) == PressureLevel::green, "force=true skips the throttle");
    check(probes.load() == 2, "force=true called the probe again");
    // poll_interval_ms = 0 probes every time
    GovernorThresholds th0;
    th0.poll_interval_ms = 0;
    std::atomic<int> probes0{0};
    MemoryGovernor gov0(
        [&] {
          ++probes0;
          return vram_only(8ull * kGiB);
        },
        th0);
    gov0.poll();
    gov0.poll();
    check(probes0.load() == 2, "poll_interval_ms=0 probes on every poll");
    // a probe that throws leaves the level alone
    MemoryGovernor gov2([]() -> MemorySnapshot { throw std::runtime_error("probe failed"); }, GovernorThresholds{});
    check(gov2.poll(true) == PressureLevel::green, "a throwing probe keeps the level (no crash)");
  }

  // ---- 13. the system probe ------------------------------------------------------------------------------------
  {
    // a VRAM figure of -1 means "not available": the governor must decide from host RAM alone
    const ProbeFn p = make_system_probe([] { return int64_t{-1}; });
    const MemorySnapshot s = p();
    check(!s.vram_available, "make_system_probe: a negative VRAM figure is reported as unavailable");
    check(s.ram_available && s.ram_available_bytes > 0, "make_system_probe reads this host's MemAvailable");
    const ProbeFn p2 = make_system_probe([] { return int64_t{2} * 1024 * 1024 * 1024; });
    const MemorySnapshot s2 = p2();
    check(s2.vram_available && s2.vram_free_bytes == 2ull * kGiB, "make_system_probe passes a real VRAM figure through");
    const ProbeFn p3 = make_system_probe(nullptr);
    check(!p3().vram_available, "make_system_probe with no VRAM reader reports VRAM unavailable");
  }

  // ---- 14. thread safety smoke ---------------------------------------------------------------------------------
  {
    std::atomic<int> probes{0};
    GovernorThresholds th;
    th.poll_interval_ms = 0;
    MemoryGovernor gov(
        [&] {
          const int n = ++probes;
          return vram_only(n % 2 == 0 ? 8ull * kGiB : 300ull * kMiB);
        },
        th);
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> reads{0};
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i)
      threads.emplace_back([&] {
        while (!stop.load(std::memory_order_relaxed)) {
          gov.poll();
          (void)gov.level();
          (void)gov.plan();
          (void)gov.stats();
          ++reads;
        }
      });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    stop.store(true, std::memory_order_relaxed);
    for (auto &t : threads) t.join();
    const GovernorStats st = gov.stats();
    check(reads.load() > 0 && st.polls > 0, "concurrent poll()/level()/plan()/stats() ran without a crash");
    // the probe alternates 8 GiB and 300 MiB, so the level walks the tiers between them (a hysteresis hold can
    // leave it on YELLOW or ORANGE): it is always a valid tier and the counters stay consistent
    check(static_cast<int>(st.level) < kPressureLevels, "the level after the race is a valid tier");
    check(st.transitions == st.escalations + st.recoveries, "transitions == escalations + recoveries after the race");
    check(st.peak_level == PressureLevel::red, "the race reached RED at least once");
  }

  // ---- 15. five-arch hook contract (qwen35, qwen38, hy41, muse, nemochonk) ------------------------------------
  {
    struct ArchContract {
      const char *name;
      bool has_freeze_evict_graphs;
      bool has_runtime_chunk_cap;
    };
    const ArchContract archs[] = {
        {"qwen35", false, true},
        {"qwen38", true, true},
        {"hy41", false, false},
        {"muse", false, false},
        {"nemochonk", false, false},
    };
    for (const ArchContract &a : archs) {
      bool admission_paused = true;
      bool graphs_frozen = a.has_freeze_evict_graphs;
      int chunk_run = a.has_runtime_chunk_cap ? 512 : 1024;
      const int chunk_max = 1024;
      int trims = 0, evicts = 0;

      GovernorThresholds th;
      th.poll_interval_ms = 0;
      MemoryGovernor gov({}, th);
      auto drive = [&](const MemorySnapshot &snap) {
        const PressureLevel lvl = gov.observe(snap);
        if (lvl == PressureLevel::green) {
          admission_paused = false;
          if (a.has_freeze_evict_graphs) graphs_frozen = false;
          if (a.has_runtime_chunk_cap) chunk_run = chunk_max;
          return lvl;
        }
        const ActionPlan p = gov.plan();
        admission_paused = p.pause_admission;
        if (p.trim_prefix_cache_to_spill) ++trims;
        if (a.has_freeze_evict_graphs) {
          graphs_frozen = p.freeze_secondary_graphs;
          if (p.evict_secondary_graphs) ++evicts;
        }
        if (a.has_runtime_chunk_cap) chunk_run = p.halve_prefill_chunk ? (chunk_max / 2) : chunk_max;
        return lvl;
      };

      const std::string tag = std::string("arch ") + a.name + ": ";
      auto chk = [&](bool ok, const std::string &what) { check(ok, what.c_str()); };
      chk(drive(vram_only(8ull * kGiB)) == PressureLevel::green, tag + "starts GREEN");
      chk(!admission_paused && !graphs_frozen && chunk_run == chunk_max, tag + "GREEN explicitly clears pause/freeze/cap");

      chk(drive(vram_only(1400ull * kMiB)) == PressureLevel::yellow, tag + "escalates to YELLOW");
      chk(!admission_paused && trims == 1, tag + "YELLOW trims prefix cache without pausing admission");
      chk(graphs_frozen == a.has_freeze_evict_graphs && evicts == (a.has_freeze_evict_graphs ? 1 : 0),
          tag + "YELLOW graph freeze/evict matches arch capability");

      chk(drive(vram_only(900ull * kMiB)) == PressureLevel::orange, tag + "escalates to ORANGE");
      chk(!admission_paused && trims == 2, tag + "ORANGE keeps trimming without pausing admission");

      chk(drive(vram_only(400ull * kMiB)) == PressureLevel::red, tag + "escalates to RED");
      chk(admission_paused && trims == 3, tag + "RED pauses admission");
      chk(chunk_run == (a.has_runtime_chunk_cap ? chunk_max / 2 : chunk_max),
          tag + "RED chunk cap matches arch capability");

      // Step recovery RED -> ORANGE -> YELLOW -> GREEN
      chk(drive(vram_only(8ull * kGiB)) == PressureLevel::orange, tag + "recovers RED -> ORANGE");
      chk(!admission_paused && chunk_run == chunk_max, tag + "leaving RED immediately clears pause and chunk cap");
      chk(drive(vram_only(8ull * kGiB)) == PressureLevel::yellow, tag + "recovers ORANGE -> YELLOW");
      chk(drive(vram_only(8ull * kGiB)) == PressureLevel::green, tag + "recovers YELLOW -> GREEN");
      chk(!admission_paused && !graphs_frozen && chunk_run == chunk_max,
          tag + "final GREEN state leaves pause/freeze/cap cleared");

      // Missing VRAM (WSL2 / iGPU) must never false-trigger RED when host RAM is healthy
      MemorySnapshot no_vram;
      no_vram.vram_available = false;
      no_vram.vram_free_bytes = 0;
      no_vram.ram_available = true;
      no_vram.ram_available_bytes = 32ull * kGiB;
      chk(drive(no_vram) == PressureLevel::green && !admission_paused,
          tag + "unavailable VRAM with healthy RAM stays GREEN");
    }
  }

  // ---- 16. deadlock-free admission invariant & <= 16 GiB small-card threshold calibration ----------------------
  {
    // Deadlock-free invariant: running == 0 MUST admit request #1 even when RED sets pause_admission = true;
    // running >= 1 MUST still hold additional queued requests cleanly.
    check(!should_block_admission(/*pause_admission=*/true, /*running_requests=*/0),
          "RED pause_admission with running==0 NEVER blocks admission (deadlock-free)");
    check(should_block_admission(/*pause_admission=*/true, /*running_requests=*/1),
          "RED pause_admission with running==1 throttles additional concurrent requests");
    check(should_block_admission(/*pause_admission=*/true, /*running_requests=*/4),
          "RED pause_admission with running==4 throttles additional concurrent requests");
    check(!should_block_admission(/*pause_admission=*/false, /*running_requests=*/0),
          "unpaused with running==0 admits");
    check(!should_block_admission(/*pause_admission=*/false, /*running_requests=*/2),
          "unpaused with running==2 admits");

    // <= 16 GiB small-card calibration (12 GB B580 / 10 GB B570 / 16 GB B50 / capped-12 GB B70):
    // YELLOW=640 MiB, ORANGE=384 MiB, RED=192 MiB, HYSTERESIS=128 MiB; > 16 GiB keeps 1536/1024/512/256 MiB.
    const GovernorThresholds t12 = default_thresholds_for_vram(11.8);
    const GovernorThresholds t16 = default_thresholds_for_vram(15.8);
    const GovernorThresholds t24 = default_thresholds_for_vram(22.3);
    const GovernorThresholds t32 = default_thresholds_for_vram(31.3);
    const GovernorThresholds t0 = default_thresholds_for_vram(0.0);
    check(t12.yellow_vram_bytes == 640ull * kMiB && t12.orange_vram_bytes == 384ull * kMiB &&
              t12.red_vram_bytes == 192ull * kMiB && t12.hysteresis_vram_bytes == 128ull * kMiB,
          "12 GB small-card default thresholds are 640/384/192 MiB (128 MiB hysteresis)");
    check(t16.red_vram_bytes == 192ull * kMiB && t16.yellow_vram_bytes == 640ull * kMiB,
          "16 GB B50 (15.8 GiB <= 16) uses small-card thresholds");
    check(t24.red_vram_bytes == 512ull * kMiB && t24.yellow_vram_bytes == 1536ull * kMiB,
          "24 GB B60 (22.3 GiB > 16) keeps standard 1536/1024/512 MiB thresholds");
    check(t32.red_vram_bytes == 512ull * kMiB && t0.red_vram_bytes == 512ull * kMiB,
          "32 GB B70 and unknown VRAM keep standard 1536/1024/512 MiB thresholds");

    // Fresh 12 GB small12 budget profile: 0.75 GiB (768 MiB) post-warmup reserve starts cleanly in GREEN;
    // even a 510 MiB observation is YELLOW (NOT RED!), and < 192 MiB escalates to RED.
    const GovernorEnv env12 = governor_env_from_for_vram([](const char *) -> const char * { return nullptr; }, 11.8);
    MemoryGovernor gov12(nullptr, env12.thresholds);
    check(gov12.observe(vram_only(768ull * kMiB)) == PressureLevel::green && !gov12.plan().pause_admission,
          "fresh 12 GB small12 boot (768 MiB free) starts in GREEN");
    check(gov12.observe(vram_only(650ull * kMiB)) == PressureLevel::green,
          "12 GB small12 with 650 MiB free stays GREEN");
    check(gov12.observe(vram_only(510ull * kMiB)) == PressureLevel::yellow && !gov12.plan().pause_admission,
          "12 GB small12 with 510 MiB free is YELLOW (never false-RED)");
    check(gov12.observe(vram_only(180ull * kMiB)) == PressureLevel::red && gov12.plan().pause_admission,
          "12 GB small12 with 180 MiB free still escalates to RED");
    // Explicit env override still wins on small cards
    const std::map<std::string, std::string> ov{{"XEN_NEVER_OOM_RED_VRAM_MIB", "256"}};
    const GovernorEnv env12_ov = governor_env_from_for_vram(
        [&](const char *n) -> const char * {
          const auto it = ov.find(n);
          return it == ov.end() ? nullptr : it->second.c_str();
        },
        11.8);
    check(!env12_ov.warned && env12_ov.thresholds.red_vram_bytes == 256ull * kMiB &&
              env12_ov.thresholds.yellow_vram_bytes == 640ull * kMiB,
          "explicit XEN_NEVER_OOM_RED_VRAM_MIB overrides small-card default cleanly");
  }

  // ---- 17. a server that filled its cards on purpose starts in GREEN -------------------------------------------
  {
    const auto none = [](const char *) -> const char * { return nullptr; };
    // The free VRAM of real servers right after the load: NemoChonk on 2x B70 (1159 MiB), Qwen4 at the graph floor
    // (0.5 GiB with KV lending, 0.125 GiB without). Each is YELLOW or worse against the fixed thresholds.
    for (const uint64_t mib : {1159ull, 512ull, 128ull}) {
      GovernorEnv env = governor_env_from_for_vram(none, 31.9);
      const uint64_t free = mib * kMiB;
      check(MemoryGovernor(nullptr, env.thresholds).classify(vram_only(free)) != PressureLevel::green,
            "fixed thresholds call a freshly loaded, full card pressure");
      check(settle_vram_thresholds(env, static_cast<int64_t>(free)), "thresholds settle on a full card");
      MemoryGovernor gov(nullptr, env.thresholds);
      check(gov.observe(vram_only(free)) == PressureLevel::green, "settled: the loaded server starts in GREEN");
      check(gov.observe(vram_only(free * 3 / 4)) == PressureLevel::green, "settled: a quarter of the room used stays GREEN");
      check(gov.observe(vram_only(free * 2 / 5)) == PressureLevel::yellow, "settled: under half of the room is YELLOW");
      check(gov.observe(vram_only(free / 8)) == PressureLevel::red, "settled: an eighth of the room is RED");
      for (int i = 0; i < 3; ++i) gov.observe(vram_only(free));
      check(gov.level() == PressureLevel::green, "settled: back at the loaded state it recovers to GREEN");
      check(gov.observe(both(free, 3ull * kGiB)) == PressureLevel::orange, "settled: host RAM still votes as before");
    }
    GovernorEnv roomy = governor_env_from_for_vram(none, 31.9);
    check(!settle_vram_thresholds(roomy, 4ll * 1024 * 1024 * 1024) && roomy.thresholds.yellow_vram_bytes == 1536ull * kMiB,
          "a card with 4 GiB free keeps the default thresholds");
    check(!settle_vram_thresholds(roomy, -1) && !settle_vram_thresholds(roomy, 0), "free VRAM not reported: unchanged");
    GovernorEnv set = governor_env_from_for_vram(
        [](const char *n) -> const char * { return std::string(n) == "XEN_NEVER_OOM_YELLOW_VRAM_MIB" ? "1400" : nullptr; }, 31.9);
    check(set.vram_explicit && !settle_vram_thresholds(set, 1159ll * 1024 * 1024) &&
              set.thresholds.yellow_vram_bytes == 1400ull * kMiB,
          "a VRAM threshold set by hand is kept");
  }

  std::printf("\n%s (%d failure%s)\n", g_fail == 0 ? "ALL PASS" : "FAILURES", g_fail, g_fail == 1 ? "" : "s");
  return g_fail == 0 ? 0 : 1;
}
