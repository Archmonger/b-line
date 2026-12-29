// Xenithium · the "never-OOM" tiered dynamic memory governor (see include/xenithium/util/memory_governor.hpp).
// Host-only: no SYCL, no Level Zero, no GPU call of any kind.
#include "xenithium/util/memory_governor.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>

namespace xenithium::util {

namespace {

int64_t monotonic_ms() {
  using clock = std::chrono::steady_clock;
  static const clock::time_point t0 = clock::now();
  return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - t0).count();
}

// A positive integer from a string, or 0 when the text is not one (empty, negative, trailing junk, overflow).
uint64_t parse_positive_u64(const char *s) {
  if (s == nullptr || *s == '\0') return 0;
  for (const char *p = s; *p; ++p)
    if (*p < '0' || *p > '9') return 0;
  errno = 0;
  char *end = nullptr;
  const unsigned long long v = std::strtoull(s, &end, 10);
  if (errno != 0 || end == s || *end != '\0' || v == 0) return 0;
  return static_cast<uint64_t>(v);
}

}  // namespace

// ---- thresholds ------------------------------------------------------------------------------------------------

GovernorThresholds default_thresholds_for_vram(double card_vram_gib) {
  GovernorThresholds t;
  if (card_vram_gib > 0.0 && card_vram_gib <= kSmallCardGovernorMaxGib) {
    t.yellow_vram_bytes = 640ull * kMiB;
    t.orange_vram_bytes = 384ull * kMiB;
    t.red_vram_bytes = 192ull * kMiB;
    t.hysteresis_vram_bytes = 128ull * kMiB;
  }
  return t;
}

bool sanitize_thresholds(GovernorThresholds &t) {
  const GovernorThresholds in = t;
  // Every threshold at least 1 byte, and red <= orange <= yellow on each axis: a set that is not monotonic would
  // make the level decision depend on the order the comparisons happen to run in.
  auto fix = [](uint64_t &red, uint64_t &orange, uint64_t &yellow) {
    if (red == 0) red = 1;
    if (orange < red) orange = red;
    if (yellow < orange) yellow = orange;
  };
  fix(t.red_vram_bytes, t.orange_vram_bytes, t.yellow_vram_bytes);
  fix(t.red_ram_bytes, t.orange_ram_bytes, t.yellow_ram_bytes);
  if (t.poll_interval_ms > 60000) t.poll_interval_ms = 60000;
  if (t.log_interval_ms > 600000) t.log_interval_ms = 600000;
  return t.red_vram_bytes == in.red_vram_bytes && t.orange_vram_bytes == in.orange_vram_bytes &&
         t.yellow_vram_bytes == in.yellow_vram_bytes && t.red_ram_bytes == in.red_ram_bytes &&
         t.orange_ram_bytes == in.orange_ram_bytes && t.yellow_ram_bytes == in.yellow_ram_bytes &&
         t.poll_interval_ms == in.poll_interval_ms && t.log_interval_ms == in.log_interval_ms;
}

// ---- /proc/meminfo ---------------------------------------------------------------------------------------------

uint64_t parse_meminfo_available_bytes(const std::string &meminfo_text) {
  size_t pos = 0;
  while (pos <= meminfo_text.size()) {
    const size_t nl = meminfo_text.find('\n', pos);
    const std::string line = meminfo_text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
    if (line.rfind("MemAvailable:", 0) == 0) {
      // "MemAvailable:   12345678 kB" (the unit is always kB; a line without it is malformed)
      const char *p = line.c_str() + std::strlen("MemAvailable:");
      while (*p == ' ' || *p == '\t') ++p;
      if (*p < '0' || *p > '9') return 0;
      errno = 0;
      char *end = nullptr;
      const unsigned long long kib = std::strtoull(p, &end, 10);
      if (errno != 0 || end == p) return 0;
      while (*end == ' ' || *end == '\t') ++end;
      if (std::strncmp(end, "kB", 2) != 0) return 0;
      if (kib > static_cast<unsigned long long>(UINT64_MAX / 1024ull)) return 0;  // a value that would overflow bytes
      return static_cast<uint64_t>(kib) * 1024ull;
    }
    if (nl == std::string::npos) break;
    pos = nl + 1;
  }
  return 0;
}

uint64_t read_meminfo_available_bytes() {
  std::FILE *f = std::fopen("/proc/meminfo", "r");
  if (f == nullptr) return 0;
  std::string text;
  char buf[4096];
  size_t n = 0;
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
  std::fclose(f);
  return parse_meminfo_available_bytes(text);
}

// ---- the plan --------------------------------------------------------------------------------------------------

ActionPlan plan_for(PressureLevel level) {
  ActionPlan p;
  if (level == PressureLevel::green) return p;
  // YELLOW: shed the cheap, reversible caches first.
  p.freeze_secondary_graphs = true;
  p.evict_secondary_graphs = true;
  p.trim_prefix_cache_to_spill = true;
  if (level == PressureLevel::yellow) return p;
  // ORANGE: give VRAM back to the card.
  p.shrink_hot_experts = true;
  p.spill_cold_kv = true;
  p.fallback_mmap_to_pread = true;
  if (level == PressureLevel::orange) return p;
  // RED: trade latency for uptime.
  p.halve_prefill_chunk = true;
  p.cap_active_slots = true;
  p.pause_admission = true;
  p.prefill_chunk_scale = 0.5;
  return p;
}

// ---- the governor ----------------------------------------------------------------------------------------------

MemoryGovernor::MemoryGovernor(ProbeFn probe, GovernorThresholds thresholds, GovernorHooks hooks)
    : probe_(std::move(probe)), th_(thresholds), hooks_(std::move(hooks)) {
  sanitize_thresholds(th_);
  plan_ = plan_for(PressureLevel::green);
}

MemoryGovernor::~MemoryGovernor() = default;

PressureLevel MemoryGovernor::classify(const MemorySnapshot &snap) const {
  // A figure the platform cannot report is not a zero: it simply does not vote.
  const bool vram = snap.vram_available;
  const bool ram = snap.ram_available;
  if (!vram && !ram) return PressureLevel::green;
  if ((vram && snap.vram_free_bytes < th_.red_vram_bytes) || (ram && snap.ram_available_bytes < th_.red_ram_bytes))
    return PressureLevel::red;
  if ((vram && snap.vram_free_bytes < th_.orange_vram_bytes) || (ram && snap.ram_available_bytes < th_.orange_ram_bytes))
    return PressureLevel::orange;
  if ((vram && snap.vram_free_bytes < th_.yellow_vram_bytes) || (ram && snap.ram_available_bytes < th_.yellow_ram_bytes))
    return PressureLevel::yellow;
  return PressureLevel::green;
}

PressureLevel MemoryGovernor::decide(const MemorySnapshot &snap, PressureLevel current) const {
  const PressureLevel raw = classify(snap);
  if (raw >= current) return raw;  // escalating (or holding): no margin needed
  // Recovering: only step down once free memory is clear of the threshold that holds the current level, by the
  // recovery margin. One step per poll, so a fast recovery walks RED -> ORANGE -> YELLOW -> GREEN.
  const bool vram = snap.vram_available;
  const bool ram = snap.ram_available;
  auto clear_of = [&](uint64_t vram_thr, uint64_t ram_thr, uint64_t hyst_vram, uint64_t hyst_ram) {
    const bool v_ok = !vram || snap.vram_free_bytes >= vram_thr + hyst_vram;
    const bool r_ok = !ram || snap.ram_available_bytes >= ram_thr + hyst_ram;
    return v_ok && r_ok;
  };
  PressureLevel next = current;
  while (next > PressureLevel::green) {
    const bool clear = next == PressureLevel::red
                           ? clear_of(th_.red_vram_bytes, th_.red_ram_bytes, th_.hysteresis_vram_bytes, th_.hysteresis_ram_bytes)
                       : next == PressureLevel::orange
                           ? clear_of(th_.orange_vram_bytes, th_.orange_ram_bytes, th_.hysteresis_vram_bytes, th_.hysteresis_ram_bytes)
                           : clear_of(th_.yellow_vram_bytes, th_.yellow_ram_bytes, th_.hysteresis_vram_bytes, th_.hysteresis_ram_bytes);
    if (!clear) break;
    next = static_cast<PressureLevel>(static_cast<uint8_t>(next) - 1);
    break;  // one step per poll
  }
  return next;
}

void MemoryGovernor::apply(PressureLevel next, const MemorySnapshot &snap) {
  // Called with mu_ held.
  const PressureLevel from = level_;
  last_ = snap;
  if (next == from) return;
  level_ = next;
  plan_ = plan_for(next);
  ++transitions_;
  if (next > from) ++escalations_;
  else ++recoveries_;
  if (next > peak_) peak_ = next;

  // The level-change log line, rate limited (a governor that flaps must not flood stderr).
  const int64_t now = monotonic_ms();
  const bool log_it = th_.log_interval_ms == 0 || last_log_ms_ < 0 ||
                      static_cast<uint64_t>(now - last_log_ms_) >= th_.log_interval_ms;
  if (log_it) {
    last_log_ms_ = now;
    std::fprintf(stderr, "governor: memory pressure %s -> %s (VRAM free %s, host RAM available %s)\n", to_string(from), to_string(next),
                 snap.vram_available ? (std::to_string(snap.vram_free_bytes >> 20) + " MiB").c_str() : "n/a",
                 snap.ram_available ? (std::to_string(snap.ram_available_bytes >> 20) + " MiB").c_str() : "n/a");
  }

  // The hooks. A hook that throws is counted and swallowed: the governor must never take the server down.
  auto call = [&](const std::function<void()> &fn) {
    if (!fn) return;
    ++hook_calls_;
    try {
      fn();
    } catch (const std::exception &e) {
      ++hook_errors_;
      std::fprintf(stderr, "governor: hook threw (%s); ignored\n", e.what());
    } catch (...) {
      ++hook_errors_;
      std::fprintf(stderr, "governor: hook threw; ignored\n");
    }
  };
  if (hooks_.on_level_change) {
    ++hook_calls_;
    try {
      hooks_.on_level_change(from, next);
    } catch (const std::exception &e) {
      ++hook_errors_;
      std::fprintf(stderr, "governor: on_level_change threw (%s); ignored\n", e.what());
    } catch (...) {
      ++hook_errors_;
    }
  }
  if (next > from) {
    if (next == PressureLevel::yellow) call(hooks_.on_yellow);
    else if (next == PressureLevel::orange) call(hooks_.on_orange);
    else if (next == PressureLevel::red) call(hooks_.on_red);
  } else {
    call(hooks_.on_recover);
  }
}

PressureLevel MemoryGovernor::observe(const MemorySnapshot &snap) {
  std::lock_guard<std::mutex> lk(mu_);
  if (!enabled_.load(std::memory_order_acquire)) {
    last_ = snap;
    return level_;
  }
  ++polls_;
  const PressureLevel next = decide(snap, level_);
  apply(next, snap);
  return level_;
}

PressureLevel MemoryGovernor::poll(bool force) {
  if (!enabled_.load(std::memory_order_acquire)) return PressureLevel::green;
  if (!probe_) return level();
  {
    std::lock_guard<std::mutex> lk(mu_);
    const int64_t now = monotonic_ms();
    if (!force && th_.poll_interval_ms > 0 && last_poll_ms_ >= 0 &&
        static_cast<uint64_t>(now - last_poll_ms_) < th_.poll_interval_ms) {
      ++throttled_;
      return level_;
    }
    last_poll_ms_ = now;
  }
  MemorySnapshot snap;
  try {
    snap = probe_();
  } catch (const std::exception &e) {
    std::fprintf(stderr, "governor: probe threw (%s); keeping %s\n", e.what(), to_string(level()));
    return level();
  } catch (...) {
    std::fprintf(stderr, "governor: probe threw; keeping %s\n", to_string(level()));
    return level();
  }
  return observe(snap);
}

PressureLevel MemoryGovernor::level() const {
  std::lock_guard<std::mutex> lk(mu_);
  return level_;
}

ActionPlan MemoryGovernor::plan() const {
  std::lock_guard<std::mutex> lk(mu_);
  return plan_;
}

GovernorStats MemoryGovernor::stats() const {
  std::lock_guard<std::mutex> lk(mu_);
  GovernorStats s;
  s.level = level_;
  s.peak_level = peak_;
  s.transitions = transitions_;
  s.escalations = escalations_;
  s.recoveries = recoveries_;
  s.polls = polls_;
  s.throttled = throttled_;
  s.hook_calls = hook_calls_;
  s.hook_errors = hook_errors_;
  s.last = last_;
  s.plan = plan_;
  s.enabled = enabled_.load(std::memory_order_acquire);
  return s;
}

void MemoryGovernor::set_enabled(bool on) {
  std::lock_guard<std::mutex> lk(mu_);
  enabled_.store(on, std::memory_order_release);
  if (!on) {  // off: back to GREEN, no hook (the caller asked for the governor to be out of the way)
    level_ = PressureLevel::green;
    plan_ = plan_for(PressureLevel::green);
  }
}

// ---- environment -----------------------------------------------------------------------------------------------

GovernorEnv governor_env_from_for_vram(const std::function<const char *(const char *)> &get, double card_vram_gib) {
  GovernorEnv out;
  const GovernorThresholds base = default_thresholds_for_vram(card_vram_gib);
  out.thresholds = base;
  auto warn = [&](const char *name, const char *why) {
    out.warned = true;
    std::fprintf(stderr, "governor: %s=%s ignored (%s); keeping the default\n", name, get(name) ? get(name) : "", why);
  };
  // XEN_NEVER_OOM: 0 / off / false / no = off; anything else (or unset) = on.
  if (const char *v = get("XEN_NEVER_OOM"); v != nullptr && *v != '\0') {
    if (std::strcmp(v, "0") == 0 || std::strcmp(v, "off") == 0 || std::strcmp(v, "false") == 0 || std::strcmp(v, "no") == 0)
      out.enabled = false;
    else if (std::strcmp(v, "1") == 0 || std::strcmp(v, "on") == 0 || std::strcmp(v, "true") == 0 || std::strcmp(v, "yes") == 0)
      out.enabled = true;
    else
      warn("XEN_NEVER_OOM", "not a boolean");
  }
  struct Field {
    const char *name;
    uint64_t *dst;
    uint64_t scale;  // MiB -> bytes
  };
  const Field fields[] = {
      {"XEN_NEVER_OOM_YELLOW_VRAM_MIB", &out.thresholds.yellow_vram_bytes, kMiB},
      {"XEN_NEVER_OOM_ORANGE_VRAM_MIB", &out.thresholds.orange_vram_bytes, kMiB},
      {"XEN_NEVER_OOM_RED_VRAM_MIB", &out.thresholds.red_vram_bytes, kMiB},
      {"XEN_NEVER_OOM_YELLOW_RAM_MIB", &out.thresholds.yellow_ram_bytes, kMiB},
      {"XEN_NEVER_OOM_ORANGE_RAM_MIB", &out.thresholds.orange_ram_bytes, kMiB},
      {"XEN_NEVER_OOM_RED_RAM_MIB", &out.thresholds.red_ram_bytes, kMiB},
      {"XEN_NEVER_OOM_HYSTERESIS_VRAM_MIB", &out.thresholds.hysteresis_vram_bytes, kMiB},
      {"XEN_NEVER_OOM_HYSTERESIS_RAM_MIB", &out.thresholds.hysteresis_ram_bytes, kMiB},
      {"XEN_NEVER_OOM_POLL_MS", &out.thresholds.poll_interval_ms, 1},
  };
  for (const Field &f : fields) {
    const char *v = get(f.name);
    if (v == nullptr || *v == '\0') continue;
    const uint64_t n = parse_positive_u64(v);
    if (n == 0) {
      warn(f.name, "not a positive integer");
      continue;
    }
    if (n > UINT64_MAX / f.scale) {
      warn(f.name, "out of range");
      continue;
    }
    *f.dst = n * f.scale;
    if (std::strstr(f.name, "VRAM") != nullptr) out.vram_explicit = true;
  }
  // A non-monotonic set (red > orange, or orange > yellow) is rejected as a whole: the defaults stay.
  if (!(out.thresholds.red_vram_bytes <= out.thresholds.orange_vram_bytes &&
        out.thresholds.orange_vram_bytes <= out.thresholds.yellow_vram_bytes &&
        out.thresholds.red_ram_bytes <= out.thresholds.orange_ram_bytes &&
        out.thresholds.orange_ram_bytes <= out.thresholds.yellow_ram_bytes)) {
    out.warned = true;
    std::fprintf(stderr, "governor: the XEN_NEVER_OOM_* thresholds are not monotonic (red <= orange <= yellow); keeping the defaults\n");
    out.thresholds = base;
  }
  sanitize_thresholds(out.thresholds);
  return out;
}

bool settle_vram_thresholds(GovernorEnv &env, int64_t free_bytes) {
  GovernorThresholds &t = env.thresholds;
  if (env.vram_explicit || free_bytes <= 0 || t.yellow_vram_bytes == 0) return false;
  if (static_cast<uint64_t>(free_bytes) > t.yellow_vram_bytes + t.hysteresis_vram_bytes) return false;
  const double k = 0.5 * static_cast<double>(free_bytes) / static_cast<double>(t.yellow_vram_bytes);
  for (uint64_t *v : {&t.yellow_vram_bytes, &t.orange_vram_bytes, &t.red_vram_bytes, &t.hysteresis_vram_bytes})
    *v = static_cast<uint64_t>(static_cast<double>(*v) * k);
  sanitize_thresholds(t);
  return true;
}

GovernorEnv governor_env_from(const std::function<const char *(const char *)> &get) {
  return governor_env_from_for_vram(get, 0.0);
}

GovernorEnv governor_env_from_environ(double card_vram_gib) {
  return governor_env_from_for_vram([](const char *name) { return std::getenv(name); }, card_vram_gib);
}

ProbeFn make_system_probe(std::function<int64_t()> vram_free_bytes) {
  return [vram = std::move(vram_free_bytes)]() {
    MemorySnapshot s;
    if (vram) {
      const int64_t free_bytes = vram();
      if (free_bytes >= 0) {
        s.vram_free_bytes = static_cast<uint64_t>(free_bytes);
        s.vram_available = true;
      }
    }
    const uint64_t ram = read_meminfo_available_bytes();
    if (ram > 0) {
      s.ram_available_bytes = ram;
      s.ram_available = true;
    }
    return s;
  };
}

}  // namespace xenithium::util
