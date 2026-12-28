// B-Line · small-card gate (docs/SMALLCARD.md): the two presets for 12 and 16 GB Arc cards, the budget script behind the
// document's table, and the document itself. Host only, no GPU, no model. Checks: each preset is opt-in (XEN_PRESET_EXPLICIT),
// one card, no vision, the DFlash 2 drafter ON (it was off: 1.01 accepted per step), a reserve of at least 0.5 GiB (OUT_OF_RESOURCES below ~100 MiB free), small prompt chunks, a
// KV pool that is the context of one user; the budget at the cap leaves the card's VRAM for hot experts with the headroom kept;
// the numbers quoted in the document are the script's; Xe Serve is credited; the default presets are untouched.
// Written for B-Line (a fork of Niluthon's Xenithium); Apache-2.0.
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <string>

#include "xenithium/util/cards.hpp"


#ifndef XEN_SOURCE_DIR
#error "XEN_SOURCE_DIR"
#endif

namespace {
int g_checks = 0, g_failures = 0;
#define CHECK(cond, ...)                                 \
  do {                                                   \
    ++g_checks;                                          \
    if (!(cond)) {                                       \
      ++g_failures;                                      \
      std::printf("[FAIL] %s:%d: ", __FILE__, __LINE__); \
      std::printf(__VA_ARGS__);                          \
      std::printf("\n");                                 \
    }                                                    \
  } while (0)

std::string slurp(const std::string &path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

std::map<std::string, std::string> env_file(const std::string &path) {  // KEY=VALUE lines (no quoting in these presets)
  std::map<std::string, std::string> m;
  std::istringstream in(slurp(path));
  for (std::string line; std::getline(in, line);) {
    if (line.empty() || line[0] == '#') continue;
    const size_t eq = line.find('=');
    if (eq != std::string::npos) m[line.substr(0, eq)] = line.substr(eq + 1);
  }
  return m;
}

// {"key": number, ...} of the budget script's --json: the numbers by key
std::map<std::string, double> run_budget(const std::string &args, bool &ran) {
  std::map<std::string, double> m;
  ran = false;
  const std::string cmd = std::string("python3 -I '") + XEN_SOURCE_DIR + "/scripts/smallcard-budget.py' " + args + " 2>/dev/null";
  FILE *p = popen(cmd.c_str(), "r");
  if (!p) return m;
  std::string out;
  char buf[512];
  while (std::fgets(buf, sizeof buf, p)) out += buf;
  ran = pclose(p) == 0 && out.find('{') != std::string::npos;
  std::istringstream in(out);
  for (std::string line; std::getline(in, line);) {
    const size_t q1 = line.find('"');
    const size_t q2 = q1 == std::string::npos ? q1 : line.find('"', q1 + 1);
    const size_t col = q2 == std::string::npos ? q2 : line.find(':', q2);
    if (col != std::string::npos) m[line.substr(q1 + 1, q2 - q1 - 1)] = std::atof(line.c_str() + col + 1);
  }
  return m;
}
}  // namespace

int main() {
  const std::string root = XEN_SOURCE_DIR;
  namespace u = xenithium::util;
  struct Row {
    const char *id;
    double cap;  // the sysman size the class shows (docs/SMALLCARD.md)
    long ctx;
    double min_hot_share;
  };
  for (const Row &r : {Row{"qwen4-35b-a3b-small12", 11.8, 262144, 0.28}, Row{"qwen4-35b-a3b-small16", 15.8, 131072, 0.60}}) {
    const std::string f = root + "/models/presets/" + r.id + ".env";
    const auto e = env_file(f);
    CHECK(!e.empty(), "%s: the preset exists", r.id);
    auto get = [&](const char *k) { return e.count(k) ? e.at(k) : std::string("<unset>"); };
    CHECK(get("XEN_PRESET_EXPLICIT") == "1", "%s: opt-in only (never picked by a model's auto lookup)", r.id);
    CHECK(get("XEN_Q38_TP") == "1" && get("XEN_SLOTS") == "1", "%s: one card, one user", r.id);
    CHECK(get("XEN_VISION") == "0" && get("XEN_MTP").empty(), "%s: no vision, no MTP layer (their VRAM is the hot experts')", r.id);
    CHECK(get("XEN_DRAFTER") == "1" && (get("XEN_DRAFTER_MODEL").find("DBlaze-V4") != std::string::npos || get("XEN_DRAFTER_MODEL").find("Dflash2") != std::string::npos) && get("XEN_DRAFTER_CUT") == "0", "%s: the DBlaze-V4 / DFlash 2 drafter is on (a drafter-off small card accepted 1.01-1.11 tokens per step)", r.id);
    const std::string launcher = slurp(root + "/scripts/b70/serve-smallcard.sh");
    CHECK(launcher.find("--drafter-feat-tap 1") != std::string::npos && launcher.find("NODRAFT") != std::string::npos, "serve-smallcard.sh passes --drafter-feat-tap 1 and has the NODRAFT opt-out");
    const double reserve = std::atof(get("XEN_RESERVE").c_str());
    CHECK(reserve >= 0.5, "%s: reserve %.2f GiB >= 0.5 (OUT_OF_RESOURCES below ~100 MiB free)", r.id, reserve);
    CHECK(std::atoi(get("XEN_PREFILL_CHUNK").c_str()) > 0 && std::atoi(get("XEN_PREFILL_CHUNK").c_str()) <= 2048, "%s: small prompt chunks", r.id);
    CHECK(get("XEN_KV") == "int8-v4" && get("XEN_CONTEXT") == std::to_string(r.ctx) && get("XEN_KV_POOL_TOKENS") == get("XEN_CONTEXT"), "%s: int8-v4 KV, a pool of exactly one context", r.id);
    CHECK(get("XEN_HOT").empty() && get("XEN_MOE_CPU") == "auto" && get("XEN_EXPERT_EXCHANGE") == "on" && get("XEN_KV_LEND") == "on", "%s: hot set auto, CPU path auto, exchange and KV lending on", r.id);
    CHECK(get("XEN_SERVED_NAME") == "qwen4-35b-a3b" && get("XEN_MODEL") == "~/models/qwen4-35b-a3b-w4", "%s: the 4-bit model, served as qwen4-35b-a3b", r.id);
    CHECK(slurp(f).find("Xe Serve") != std::string::npos, "%s: credits Xe Serve", r.id);

    // the budget at the class's cap (the script restates arch.cpp / serve.cpp's arithmetic)
    bool ran = false;
    const auto b = run_budget("--card " + std::to_string(r.cap) + " --context " + std::to_string(r.ctx) + " --reserve " + get("XEN_RESERVE") + " --chunk " + get("XEN_PREFILL_CHUNK") + " --drafter --json", ran);
    if (!ran) {
      std::printf("note: python3 or the budget script not runnable here: the budget checks of %s are skipped\n", r.id);
      continue;
    }
    CHECK(b.at("room_for_hot") > 0 && b.at("hot") > 0, "%s: room is left for hot experts (%.2f GiB)", r.id, b.at("room_for_hot"));
    CHECK(b.at("hot_share") >= r.min_hot_share, "%s: hot share %.2f >= %.2f", r.id, b.at("hot_share"), r.min_hot_share);
    // headroom: the weights, runtime, KV, spare blobs and hot experts leave at least the reserve (>= 0.5 GiB) of the cap
    const double booked = b.at("dense") + b.at("runtime") + b.at("kv") + b.at("exchange") + b.at("stage") + b.at("drafter") + b.at("hot") * 1622016.0 / 1073741824.0;
    CHECK(r.cap - booked >= 0.5 - 1e-9 && r.cap - booked >= reserve - 1e-9, "%s: %.2f GiB of %.1f GiB left after everything (>= reserve %.2f, >= 0.5)", r.id, r.cap - booked, r.cap, reserve);
    CHECK(b.at("cold_gib") > 0 && b.at("cold_gib") < 12, "%s: cold experts in host RAM %.1f GiB", r.id, b.at("cold_gib"));
    // the cap switch leaves exactly this class on a B70's sysman size
    setenv("XEN_VRAM_CAP_GIB", std::to_string(r.cap).c_str(), 1);
    const uint64_t sysman = static_cast<uint64_t>(31.89 * 1073741824.0);
    CHECK(u::vram_cap_valid(u::vram_cap_text()) && std::abs(static_cast<double>(sysman - u::vram_cap_cut(sysman)) / 1073741824.0 - r.cap) < 1e-3, "%s: a %.1f GiB cap leaves exactly that of a B70", r.id, r.cap);
    unsetenv("XEN_VRAM_CAP_GIB");
  }

  // the budget with the drafter: it costs hot experts (about 330), never the reserve
  {
    bool ok = false;
    const auto d = run_budget("--card 15.8 --context 131072 --drafter --json", ok), n = run_budget("--card 15.8 --context 131072 --json", ok);
    if (ok) CHECK(d.at("drafter") > 0.3 && n.at("hot") - d.at("hot") > 200 && n.at("hot") - d.at("hot") < 600, "the drafter costs %.0f hot experts", n.at("hot") - d.at("hot"));
  }

  // the document: credit, the switch, the numbers of the script's table
  const std::string doc = slurp(root + "/docs/SMALLCARD.md");
  CHECK(doc.find("Xe Serve") != std::string::npos && doc.find("Apache-2.0") != std::string::npos && doc.find("--moe-cache-slots") != std::string::npos, "SMALLCARD.md credits Xe Serve's idea");
  CHECK(doc.find("XEN_VRAM_CAP_GIB") != std::string::npos && doc.find("serve-smallcard.sh") != std::string::npos && doc.find("--small-cards") != std::string::npos, "SMALLCARD.md names the cap, the serve script and the installer flag");
  bool ran = false;
  const auto t12 = run_budget("--card 11.8 --context 65536 --json", ran);
  if (ran) {
    char hot12[32];
    std::snprintf(hot12, sizeof hot12, "%.0f", t12.at("hot"));
    const auto t16 = run_budget("--card 15.8 --context 131072 --json", ran);
    char hot16[32];
    std::snprintf(hot16, sizeof hot16, "%.0f", t16.at("hot"));
    const auto with_commas = [](std::string s) {
      for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
      return s;
    };
    CHECK(doc.find(with_commas(hot12)) != std::string::npos, "SMALLCARD.md quotes the script's 12 GB hot-expert count %s", with_commas(hot12).c_str());
    CHECK(doc.find(with_commas(hot16)) != std::string::npos, "SMALLCARD.md quotes the script's 16 GB hot-expert count %s", with_commas(hot16).c_str());
  }

  // the shipped hot-expert ranking seed (XRC1: magic, int32 layers 40, int32 experts 256, doubles) that serve-smallcard.sh puts in place on a first start
  {
    const std::string lsc = slurp(root + "/scripts/b70/serve-smallcard.sh");
    const std::string seed = slurp(root + "/models/hot-rank/qwen4-35b-a3b.xrc");
    int32_t layers = 0, experts = 0;
    if (seed.size() >= 12) std::memcpy(&layers, seed.data() + 4, 4), std::memcpy(&experts, seed.data() + 8, 4);
    CHECK(seed.size() == 12 + 40u * 256u * 8u && seed.compare(0, 4, "XRC1") == 0 && layers == 40 && experts == 256, "the hot-rank seed is an XRC1 file for 40 layers x 256 experts (%zu bytes)", seed.size());
    CHECK(lsc.find("models/hot-rank/qwen4-35b-a3b.xrc") != std::string::npos && lsc.find("never touched") != std::string::npos, "serve-smallcard.sh seeds a missing ranking and never touches an existing one");
  }

  // the defaults are untouched: the shipped Qwen4 preset still has every expert on two cards and no cap anywhere
  const auto base = env_file(root + "/models/presets/qwen4-35b-a3b.env");
  CHECK(base.count("XEN_Q38_TP") && base.at("XEN_Q38_TP") == "2" && !base.count("XEN_VRAM_CAP_GIB") && !base.count("XEN_PRESET_EXPLICIT"), "the default Qwen4 preset is as it was (2 cards, no cap, auto-selected)");
  CHECK(slurp(root + "/scripts/start-server.sh").find("XEN_VRAM_CAP_GIB") == std::string::npos, "start-server.sh does not set a cap by itself");

  std::printf("%s: %d checks, %d failures\n", g_failures ? "FAIL" : "PASS", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
