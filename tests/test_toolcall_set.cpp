// Host-only gate: the chat parser on the six agent tasks a tester ran against the Qwen3.8 server (read a file, search code, run
// tests, weather, ticket, and one that needs no tool), each as the model's raw output in the forms it writes it: the call after
// </think>, the call inside <tool_call> after </think>, and the call written INSIDE the thinking block with no </think> (the form
// upstream Xenithium 854dd06 recovers). Each is fed whole and one byte at a time; the result must be the task's call (or none).
// Written for B-Line rc4 (the outputs are reconstructed, not recorded: the tester's transcripts are not available).
#include <cstdio>
#include <string>
#include <vector>

#include "xenithium/text/chat.hpp"
#include "xenithium/text/chat_formats.hpp"
#include "xenithium/util/json.hpp"

namespace json = xenithium::json;
namespace text = xenithium::text;

static int g_checks = 0, g_fail = 0;
static void check(bool ok, const std::string &what) {
  ++g_checks;
  if (!ok) {
    ++g_fail;
    std::printf("[FAIL] %s\n", what.c_str());
  }
}

struct Got {
  std::string reasoning, content;
  std::vector<std::pair<std::string, std::string>> calls;
};

static Got run(const text::ChatFormat &fmt, const json::Value *tools, const std::string &out, bool bytewise) {
  auto p = fmt.parser(true, tools);
  std::vector<text::Delta> d;
  if (bytewise)
    for (char c : out) p->feed(std::string_view(&c, 1), d);
  else
    p->feed(out, d);
  p->finish(d);
  Got g;
  for (const auto &x : d) {
    if (x.kind == text::Delta::reasoning) g.reasoning += x.text;
    else if (x.kind == text::Delta::content) g.content += x.text;
    else if (x.kind == text::Delta::tool_start) g.calls.push_back({x.text, ""});
    else if (x.kind == text::Delta::tool_args && !g.calls.empty()) g.calls.back().second = x.text;
  }
  return g;
}

static std::string call(const std::string &fn, const std::vector<std::pair<std::string, std::string>> &ps, bool tool_tag) {
  std::string s = tool_tag ? "<tool_call>\n" : "";
  s += "<function=" + fn + ">\n";
  for (const auto &p : ps) s += "<parameter=" + p.first + ">\n" + p.second + "\n</parameter>\n";
  s += "</function>";
  if (tool_tag) s += "\n</tool_call>";
  return s;
}

int main() {
  const std::string tools_json =
      "[{\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"parameters\":{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"}}}}},"
      "{\"type\":\"function\",\"function\":{\"name\":\"grep\",\"parameters\":{\"type\":\"object\",\"properties\":{\"pattern\":{\"type\":\"string\"},\"path\":{\"type\":\"string\"}}}}},"
      "{\"type\":\"function\",\"function\":{\"name\":\"run_tests\",\"parameters\":{\"type\":\"object\",\"properties\":{\"command\":{\"type\":\"string\"}}}}},"
      "{\"type\":\"function\",\"function\":{\"name\":\"get_weather\",\"parameters\":{\"type\":\"object\",\"properties\":{\"city\":{\"type\":\"string\"}}}}},"
      "{\"type\":\"function\",\"function\":{\"name\":\"create_ticket\",\"parameters\":{\"type\":\"object\",\"properties\":{\"title\":{\"type\":\"string\"},\"priority\":{\"type\":\"integer\"}}}}}]";
  json::Value tools;
  std::string err;
  if (!json::parse(tools_json, tools, &err)) return std::printf("bad tools json\n"), 2;
  auto fmt = text::open_chat_format("qwen38");
  if (!fmt) return std::printf("no format\n"), 2;

  struct Task {
    const char *name, *think;
    std::string fn;
    std::vector<std::pair<std::string, std::string>> ps;
    std::string want_args;
  };
  const std::vector<Task> tasks = {
      {"read file", "The user wants src/main.c. I should read it.", "read_file", {{"path", "src/main.c"}}, "{\"path\": \"src/main.c\"}"},
      {"search code", "Search the repo for the symbol.", "grep", {{"pattern", "parse_args"}, {"path", "src"}}, "{\"pattern\": \"parse_args\", \"path\": \"src\"}"},
      {"run tests", "Run the unit tests.", "run_tests", {{"command", "make test"}}, "{\"command\": \"make test\"}"},
      {"weather", "Weather in Paris, use get_weather.", "get_weather", {{"city", "Paris"}}, "{\"city\": \"Paris\"}"},
      {"ticket", "Open a ticket with high priority.", "create_ticket", {{"title", "Login fails"}, {"priority", "2"}}, "{\"title\": \"Login fails\", \"priority\": 2}"},
  };
  for (const auto &t : tasks) {
    struct Form {
      const char *name;
      std::string out;
    };
    const std::vector<Form> forms = {
        {"after </think>, bare function", std::string(t.think) + "</think>\n\n" + call(t.fn, t.ps, false)},
        {"after </think>, in <tool_call>", std::string(t.think) + "</think>\n\n" + call(t.fn, t.ps, true)},
        {"inside thinking, bare function, no </think>", std::string(t.think) + "\n" + call(t.fn, t.ps, false)},
        {"inside thinking, no </think>, text after", std::string(t.think) + "\n" + call(t.fn, t.ps, false) + "\n"},
    };
    for (const auto &f : forms)
      for (bool bw : {false, true}) {
        const Got g = run(*fmt, &tools, f.out, bw);
        const bool ok = g.calls.size() == 1 && g.calls[0].first == t.fn && g.calls[0].second == t.want_args;
        check(ok, std::string(t.name) + ": " + f.name + (bw ? " (bytewise)" : "") + (ok ? "" : " -> " + std::to_string(g.calls.size()) + " calls"));
      }
  }
  {  // no tool needed: plain answer, no call, reasoning kept apart
    const Got g = run(*fmt, &tools, "The user greets me.</think>\n\nHello! How can I help?", false);
    check(g.calls.empty() && g.content.find("Hello! How can I help?") != std::string::npos && g.reasoning == "The user greets me.", "no tool: answer in content");
    const Got h = run(*fmt, &tools, "Just chat, nothing to call. Maybe mention <function=nope> text.</think>Sure.", true);
    check(h.calls.empty() && h.content.find("Sure.") != std::string::npos, "no tool: unrelated function text stays text (bytewise)");
    const Got u = run(*fmt, &tools, "Thinking about <function=not_a_tool>\n<parameter=x>\n1\n</parameter>\n</function> but no.</think>No call.", false);
    check(u.calls.empty(), "no tool: a name outside the request's tools is not a call");
  }
  std::printf("toolcall-set: %d checks, %d failed\n", g_checks, g_fail);
  return g_fail ? 1 : 0;
}
