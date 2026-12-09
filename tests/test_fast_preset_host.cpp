// Host-only gate for the opt-in "fast" preset (server/fast_preset.hpp): the request field and the server default, what
// it never applies to (tool turns, the request's own system prompt), the voice prefix, the halved thinking budget, the
// shipped voice text (byte-equal to tests/data/fast_preset_voice.txt, credit kept) and the command line
// (--preset-default / XEN_PRESET_DEFAULT). Every expectation is a rule of server/fast_preset.hpp.
// The voice text is from github.com/JuliusBrussee/caveman (Apache-2.0); see NOTICE.
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "../tools/server/options.hpp"
#include "xenithium/serve/options.hpp"
#include "xenithium/server/fast_preset.hpp"
#include "xenithium/util/json.hpp"

namespace sv = xenithium::server;
namespace json = xenithium::json;
namespace {
int g_failures = 0;
void expect(bool ok, const std::string &what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}
json::Value J(const std::string &body) {
  json::Value v;
  std::string err;
  if (!json::parse(body, v, &err)) { std::printf("bad json in gate: %s\n", err.c_str()); ++g_failures; }
  return v;
}
// what the server does with a request: 0 = untouched, 1 = preset applied; 2 = refused (error)
struct Out { int state; std::string first_role, first_content; size_t n; };
Out run(const std::string &body, bool def_fast = false) {
  json::Value r = J(body);
  bool want = false, asked = false;
  std::string err;
  if (!sv::request_preset(r, def_fast, want, asked, err)) return {2, "", "", 0};
  json::Value out;
  if (sv::fast_preset_applies(r, want, asked) && sv::fast_preset_messages(*r.get("messages"), out)) {
    const json::Value &m0 = out.arr[0];
    const json::Value *c = m0.get("content");
    return {1, *m0.get_string("role"), c && c->is_string() ? c->str : std::string("<parts>"), out.arr.size()};
  }
  return {0, "", "", 0};
}
int parse_line(const std::vector<const char *> &args, xenithium::serve::Options &o) {
  std::vector<char *> argv;
  for (const char *a : args) argv.push_back(const_cast<char *>(a));
  return xenithium::server_cli::parse(static_cast<int>(argv.size()), argv.data(), o);
}
}  // namespace

int main() {
  std::printf("== fast-preset gate ==\n");
  const std::string voice = sv::fast_preset_voice();

  // the shipped text
  expect(voice.find("Respond terse like smart caveman") != std::string::npos, "voice: the caveman text");
  {
    std::ifstream f(std::string(XENITHIUM_SOURCE_DIR) + "/tests/data/fast_preset_voice.txt", std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    expect(f.good() || f.eof(), "voice: tests/data/fast_preset_voice.txt opens");
    expect(ss.str() == sv::fast_preset_voice_text(), "voice: the embedded text equals tests/data/fast_preset_voice.txt byte for byte");
    std::string want = ss.str();  // what the c379 DK arm sent: the file read and .strip()ed
    while (!want.empty() && std::isspace(static_cast<unsigned char>(want.back()))) want.pop_back();
    size_t a = 0;
    while (a < want.size() && std::isspace(static_cast<unsigned char>(want[a]))) ++a;
    expect(!ss.str().empty() && ss.str().back() == '\n' && voice == want.substr(a) && voice.back() != '\n',
           "voice: the system message is the file stripped at both ends (c379 DK's exact text, no trailing newline)");
  }
  {
    std::ifstream n(std::string(XENITHIUM_SOURCE_DIR) + "/NOTICE");
    std::stringstream ss;
    ss << n.rdbuf();
    expect(ss.str().find("JuliusBrussee/caveman") != std::string::npos && ss.str().find("Julius Brussee") != std::string::npos,
           "NOTICE credits the caveman text (Julius Brussee, JuliusBrussee/caveman, Apache-2.0)");
  }

  // off unless asked
  expect(run(R"({"messages":[{"role":"user","content":"hi"}]})").state == 0, "no preset field, default off: untouched");
  expect(run(R"({"preset":null,"messages":[{"role":"user","content":"hi"}]})").state == 0, "preset null: untouched");
  {
    Out o = run(R"({"preset":"fast","messages":[{"role":"user","content":"hi"}]})");
    expect(o.state == 1 && o.first_role == "system" && o.first_content == voice && o.n == 2, "preset fast: the voice is a new first system message");
  }
  expect(run(R"({"preset":"FAST ","messages":[{"role":"user","content":"hi"}]})").state == 1, "preset name: case and spaces ignored");
  expect(run(R"({"preset":"turbo","messages":[{"role":"user","content":"hi"}]})").state == 2, "an unknown preset name is an error");
  expect(run(R"({"preset":5,"messages":[{"role":"user","content":"hi"}]})").state == 2, "a non-string preset is an error");

  // the server default
  expect(run(R"({"messages":[{"role":"user","content":"hi"}]})", true).state == 1, "server default fast: applies");
  expect(run(R"({"preset":"off","messages":[{"role":"user","content":"hi"}]})", true).state == 0, "server default fast, preset off: untouched");
  expect(run(R"({"preset":"none","messages":[{"role":"user","content":"hi"}]})", true).state == 0, "server default fast, preset none: untouched");

  // never on tool turns, whatever asked
  expect(run(R"({"preset":"fast","tools":[{"type":"function","function":{"name":"f"}}],"messages":[{"role":"user","content":"hi"}]})").state == 0, "tools in the request: untouched");
  expect(run(R"({"preset":"fast","preset_with_system":true,"tools":[{"type":"function","function":{"name":"f"}}],"messages":[{"role":"user","content":"hi"}]})").state == 0, "tools + preset_with_system: still untouched");
  expect(run(R"({"preset":"fast","tools":[],"messages":[{"role":"user","content":"hi"}]})").state == 1, "an empty tools list is not a tool turn");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":"x"},{"role":"assistant","content":null,"tool_calls":[{"id":"1","type":"function","function":{"name":"f","arguments":"{}"}}]},{"role":"tool","content":"r"}]})").state == 0,
         "a tool result / assistant tool call in the history: untouched");
  expect(run(R"({"messages":[{"role":"user","content":"x"},{"role":"tool","content":"r"}]})", true).state == 0, "server default fast, tool message: untouched");

  // more tool shapes (c383: the live check saw random tool-call ids and the host gate did not cover every shape)
  const std::string um = R"("messages":[{"role":"user","content":"hi"}])";
  expect(run(R"({"preset":"fast","tool_choice":"auto",)" + um + "}").state == 0, "tool_choice alone: untouched");
  expect(run(R"({"preset":"fast","tool_choice":{"type":"function","function":{"name":"f"}},)" + um + "}").state == 0, "tool_choice object: untouched");
  expect(run(R"({"preset":"fast","functions":[{"name":"f"}],)" + um + "}").state == 0, "legacy functions: untouched");
  expect(run(R"({"preset":"fast","function_call":"auto",)" + um + "}").state == 0, "legacy function_call: untouched");
  expect(run(R"({"preset":"fast","tool_choice":null,)" + um + "}").state == 1, "tool_choice null is not a tool turn");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":"x"},{"role":"function","name":"f","content":"r"}]})").state == 0, "function-role message: untouched");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":"x"},{"role":"assistant","function_call":{"name":"f","arguments":"{}"}}]})").state == 0, "assistant function_call: untouched");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":"x"},{"role":"user","tool_call_id":"c1","content":"r"}]})").state == 0, "tool_call_id: untouched");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":[{"type":"tool_result","content":"r"}]}]})").state == 0, "tool_result content part: untouched");
  expect(run(R"({"preset":"fast","messages":[{"role":"user","content":[{"type":"text","text":"hi"}]}]})").state == 1, "a text content part is not a tool turn");
  expect(run(R"({"messages":[{"role":"user","content":"x"}],"tools":[{"type":"function","function":{"name":"f"}}]})", true).state == 0, "server default fast + tools: untouched");

  // the request's own system prompt
  expect(run(R"({"preset":"fast","messages":[{"role":"system","content":"Be nice."},{"role":"user","content":"hi"}]})").state == 0, "own system prompt: untouched");
  expect(run(R"({"messages":[{"role":"system","content":"Be nice."},{"role":"user","content":"hi"}]})", true).state == 0, "own system prompt + server default fast: untouched");
  expect(run(R"({"preset":"fast","messages":[{"role":"developer","content":"Be nice."},{"role":"user","content":"hi"}]})").state == 0, "own developer prompt: untouched");
  expect(run(R"({"messages":[{"role":"system","content":"Be nice."},{"role":"user","content":"hi"}],"preset_with_system":true})", true).state == 0,
         "preset_with_system without the request naming the preset (server default only): untouched");
  {
    Out o = run(R"({"preset":"fast","preset_with_system":true,"messages":[{"role":"system","content":"Be nice."},{"role":"user","content":"hi"}]})");
    expect(o.state == 1 && o.n == 2 && o.first_role == "system" && o.first_content == voice + "\n\nBe nice.", "preset_with_system: the voice goes in front of the own system prompt");
  }
  {
    json::Value r = J(R"({"preset":"fast","preset_with_system":true,"messages":[{"role":"system","content":[{"type":"text","text":"Be nice."}]},{"role":"user","content":"hi"}]})");
    json::Value out;
    expect(sv::fast_preset_messages(*r.get("messages"), out) && out.arr.size() == 2 && out.arr[0].get("content")->is_array() &&
               out.arr[0].get("content")->arr.size() == 2 && out.arr[0].get("content")->arr[1].get_string("text") &&
               *out.arr[0].get("content")->arr[1].get_string("text") == "Be nice.",
           "preset_with_system: a parts-array system prompt gets the voice as a first text part");
  }
  {  // the request itself is not changed
    json::Value r = J(R"({"preset":"fast","messages":[{"role":"user","content":"hi"}]})");
    json::Value out;
    sv::fast_preset_messages(*r.get("messages"), out);
    expect(r.get("messages")->arr.size() == 1 && out.arr.size() == 2 && out.arr[1].get_string("content") && *out.arr[1].get_string("content") == "hi",
           "the request's own messages are not modified; the user turn follows the voice unchanged");
  }

  // the thinking budget
  expect(sv::fast_preset_budget(8192, 8192) == 4096, "budget 8192 -> 4096");
  expect(sv::fast_preset_budget(2048, 2048) == 1024 && sv::fast_preset_budget(1024, 1024) == 512, "budgets 2048 / 1024 -> 1024 / 512 (the c379 arms)");
  expect(sv::fast_preset_budget(1, 1) == 1 && sv::fast_preset_budget(3, 3) == 1, "never below 1");
  expect(sv::fast_preset_budget(-1, -1) == -1, "no budget (-1) stays none");
  expect(sv::fast_preset_budget(0, -2) == -2, "engine feature off (0): the request's value is kept");

  // the default flag
  {
    bool f = true;
    std::string err;
    expect(sv::parse_preset_default("", f, err) && !f, "default '' = off");
    expect(sv::parse_preset_default("off", f, err) && !f, "default off");
    expect(sv::parse_preset_default("fast", f, err) && f, "default fast");
    expect(!sv::parse_preset_default("turbo", f, err), "default turbo is refused");
  }
  ::unsetenv("XEN_PRESET_DEFAULT");
  xenithium::serve::Options o;
  expect(parse_line({"xenithium-server", "--model", "/tmp"}, o) == -1 && o.preset_default.empty(), "options: default is off");
  xenithium::serve::Options o2;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--preset-default", "fast"}, o2) == -1 && o2.preset_default == "fast", "options: --preset-default fast");
  xenithium::serve::Options o3;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--preset-default", "turbo"}, o3) == 2, "options: a bad --preset-default exits 2");
  ::setenv("XEN_PRESET_DEFAULT", "fast", 1);
  xenithium::serve::Options o4;
  expect(parse_line({"xenithium-server", "--model", "/tmp"}, o4) == -1 && o4.preset_default == "fast", "options: XEN_PRESET_DEFAULT names the same setting");
  xenithium::serve::Options o5;
  expect(parse_line({"xenithium-server", "--model", "/tmp", "--preset-default", "off"}, o5) == -1 && o5.preset_default == "off", "options: the flag wins over the environment");
  ::setenv("XEN_PRESET_DEFAULT", "turbo", 1);
  xenithium::serve::Options o6;
  expect(parse_line({"xenithium-server", "--model", "/tmp"}, o6) == 2, "options: a bad XEN_PRESET_DEFAULT exits 2");
  ::unsetenv("XEN_PRESET_DEFAULT");

  if (g_failures) { std::printf("FAILED: %d failure(s)\n", g_failures); return 1; }
  std::printf("OK: 0 failure(s)\n");
  return 0;
}
