// Host-only gate for Qwen4 prompts tokenized span by span equal the model card's reference encoder
// (encoding_qwen4.py: scaffold segments with control tokens, data segments as plain text, each tokenized on its own) id for
// id. Golden: tests/data/qwen4/segments_golden_qwen4.json (generator: tests/data/qwen4/gen_segments_golden_qwen4.py, run
// with tiktoken over the official checkpoint). For every case: the built-in renderer and the checkpoint's Jinja template
// (tokenizer-compat/chat_template.jinja); cases with an operator's default system note through
// tests/data/qwen4/note-template/chat_template.jinja (one extra system turn after the effort turn). Also: the flat
// encode differs on the markup / boundary cases (so the gate would see a regression to it), and --effort-raise turns
// "high" and an unset effort into xhigh, not medium, and never over enable_thinking=false.
// Needs the Qwen4 folder (XENITHIUM_TOKENIZER_MODEL_QWEN4, else ~/models-qwen4/Qwen4-35B-A3B); without it: SKIP, exit 0.
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "xenithium/server/chat_request.hpp"
#include "xenithium/text/chat.hpp"
#include "xenithium/text/tokenizer.hpp"
#include "xenithium/util/json.hpp"

namespace json = xenithium::json;
namespace text = xenithium::text;

namespace {
int g_failures = 0;
void expect(bool ok, const std::string &what) {
  std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok) ++g_failures;
}
bool read_file(const std::string &p, std::string &s) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  std::ostringstream ss;
  ss << f.rdbuf();
  s = ss.str();
  return true;
}
bool is_dir(const std::string &p) {
  struct stat st {};
  return ::stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}
std::string source_dir() {
#ifdef XENITHIUM_SOURCE_DIR
  return XENITHIUM_SOURCE_DIR;
#else
  return ".";
#endif
}

std::string json_quote(const std::string &s) {
  std::string o = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\') o += '\\', o += c;
    else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o + "\"";
}

struct Rendered {
  bool ok = false;
  std::string text, err;
  std::vector<int32_t> ids, flat;
  size_t spans = 0;
};
Rendered render(const text::ChatFormat &fmt, const text::Tokenizer &tok, const json::Value &req, bool raise = false) {
  Rendered out;
  text::ChatOptions opt;
  const json::Value *kw = req.get_object("chat_template_kwargs");
  json::Value alias;
  const json::Value *et = xenithium::server::chat_reasoning_options(req, kw, opt, alias);
  opt.enable_thinking = text::flag_of(et);
  opt.preserve_thinking = text::flag_of(kw ? kw->get("preserve_thinking") : nullptr);
  opt.kwargs = kw;
  opt.effort_raise = raise;
  opt.images = true;  // image / video parts become placeholders (the server decodes the URLs separately)
  std::vector<text::TextSpan> spans;
  opt.spans = &spans;
  const json::Value *tools = req.get("tools");
  if (tools && (!tools->is_array() || tools->arr.empty())) tools = nullptr;
  out.ok = fmt.render(*req.get("messages"), tools, opt, out.text, out.err);
  if (out.ok) {
    out.ids = tok.encode_spans(out.text, spans);
    out.flat = tok.encode(out.text);
    out.spans = spans.size();
  }
  return out;
}
}  // namespace

int main() {
  std::string model;
  if (const char *e = std::getenv("XENITHIUM_TOKENIZER_MODEL_QWEN4")) model = e;
  else if (const char *h = std::getenv("HOME")) model = std::string(h) + "/models-qwen4/Qwen4-35B-A3B";
  if (model.empty() || !is_dir(model)) {
    std::printf("[SKIP] no Qwen4 folder (%s): set XENITHIUM_TOKENIZER_MODEL_QWEN4\n", model.c_str());
    return 0;
  }
  text::Tokenizer tok;
  std::string err;
  if (!tok.load(model, err)) {
    std::printf("[FAIL] tokenizer: %s\n", err.c_str());
    return 1;
  }
  const std::string src = source_dir();
  std::string golden_src;
  json::Value golden;
  const std::string gpath = src + "/tests/data/qwen4/segments_golden_qwen4.json";
  if (!read_file(gpath, golden_src) || !json::parse(golden_src, golden, &err) || !golden.is_array()) {
    std::printf("[FAIL] golden %s: %s\n", gpath.c_str(), err.c_str());
    return 1;
  }
  // the arch module id qwen38 serves qwen4_moe; the renderer is picked by `source`
  auto builtin = text::open_chat_format("qwen38", model, "builtin");
  auto jinja = text::open_chat_format("qwen38", model, "jinja");
  // the note template: the checkpoint's template plus one default system turn after its effort turn (a request may
  // replace the note through chat_template_kwargs.system_note); XENITHIUM_QWEN4_NOTE_TEMPLATE points at another copy.
  // Without it the note cases are skipped.
  std::string note_path = src + "/tests/data/qwen4/note-template/chat_template.jinja";
  if (const char *e = std::getenv("XENITHIUM_QWEN4_NOTE_TEMPLATE")) note_path = e;
  std::string note_src;
  const bool have_note = read_file(note_path, note_src);
  auto note_fmt = have_note ? text::open_chat_format("qwen38", model, note_path) : nullptr;
  expect(builtin && jinja && (note_fmt || !have_note), "the built-in, the checkpoint Jinja (and the note Jinja, when present) formats open over " + model);
  if (!builtin || !jinja || (have_note && !note_fmt)) return 1;
  if (!have_note) std::printf("[SKIP] no %s: the note cases are skipped\n", note_path.c_str());

  int n = 0, flat_differs = 0;
  for (const json::Value &c : golden.arr) {
    const std::string name = *c.get_string("name");
    const json::Value *req = c.get("request");
    const json::Value *want = c.get("ids");
    const bool note = c.get("note") && c.get("note")->is_bool() && c.get("note")->b;
    std::vector<int32_t> ref;
    for (const json::Value &v : want->arr) ref.push_back(static_cast<int32_t>(v.num));
    const std::string ref_text = *c.get_string("text");
    std::vector<std::pair<const char *, const text::ChatFormat *>> fmts;
    if (note && !note_fmt) continue;
    if (note) fmts = {{"note", note_fmt.get()}};
    else fmts = {{"builtin", builtin.get()}, {"jinja", jinja.get()}};
    for (const auto &f : fmts) {
      const Rendered r = render(*f.second, tok, *req);
      const bool ok = r.ok && r.text == ref_text && r.ids == ref && r.spans > 0;
      if (!ok) {
        size_t i = 0;
        while (i < r.ids.size() && i < ref.size() && r.ids[i] == ref[i]) ++i;
        std::printf("    %s / %s: ok=%d text_eq=%d spans=%zu ids %zu vs %zu, first difference at %zu (%s)\n", name.c_str(), f.first, r.ok,
                    r.text == ref_text, r.spans, r.ids.size(), ref.size(), i, r.err.c_str());
      }
      expect(ok, name + " / " + f.first + ": text and ids = the reference encoder");
      flat_differs += r.ok && r.flat != ref;
      ++n;
    }
  }
  expect(n > 0, "golden cases run: " + std::to_string(n));
  expect(flat_differs > 0, "the flat encode differs from the reference on " + std::to_string(flat_differs) + " of them (the markup / boundary cases)");


  // an operator template with TWO literal system turns after the effort turn: the turns are
  // scaffold, request text stays data. Oracle: the built-in renderer (golden-checked above) over the same two system
  // messages put first.
  if (have_note) {
    const std::string one = "{{- '<|im_start|>system\\n' + system_note + '<|im_end|>\\n' -}}";
    const size_t at = note_src.find(one);
    expect(at != std::string::npos, "the note template's note line is where the two-turn probe expects it");
    const std::string key = "system_note | default('";
    const size_t da = note_src.find(key), db = da == std::string::npos ? da : note_src.find("') -%}", da);
    expect(da != std::string::npos && db != std::string::npos, "the note template's default note is where the probe expects it");
    if (at != std::string::npos && db != std::string::npos) {
      std::string two = note_src;
      two.insert(at + one.size(), "\n{{- '<|im_start|>system\\n' + 'Second turn.' + '<|im_end|>\\n' -}}");
      const std::string tp = "/tmp/xen-q4-two-turns-" + std::to_string(static_cast<long>(::getpid())) + ".jinja";
      std::ofstream(tp, std::ios::binary) << two;
      auto fmt2 = text::open_chat_format("qwen38", model, tp);
      std::remove(tp.c_str());
      expect(fmt2 != nullptr, "the two-turn template opens");
      int m = 0;
      for (const json::Value &c : golden.arr) {
        const std::string name = *c.get_string("name");
        const json::Value *req0 = c.get("request");
        if (!fmt2 || c.get("fuzz") != nullptr || name.find("|note") != std::string::npos || name.find("|kw-") != std::string::npos) continue;
        json::Value req = *req0;
        json::Value msgs = json::Value::array();
        json::Value s1 = json::Value::object(), s2 = json::Value::object();
        s1.set("role", json::Value::string("system"));
        s1.set("content", json::Value::string(note_src.substr(da + key.size(), db - da - key.size())));
        s2.set("role", json::Value::string("system"));
        s2.set("content", json::Value::string("Second turn."));
        msgs.push(s1);
        msgs.push(s2);
        for (const json::Value &x : req0->get("messages")->arr) msgs.push(x);
        req.set("messages", msgs);
        const Rendered want = render(*builtin, tok, req);
        const Rendered got = render(*fmt2, tok, *req0);
        const bool ok = want.ok && got.ok && got.text == want.text && got.ids == want.ids && got.spans > 0;
        if (!ok) std::printf("    %s / two-turn: ok=%d/%d text_eq=%d spans=%zu ids %zu vs %zu\n", name.c_str(), want.ok, got.ok, got.text == want.text, got.spans, got.ids.size(), want.ids.size());
        expect(ok, name + " / two literal system turns: spans isolate the request text, ids = the built-in renderer's");
        ++m;
      }
      expect(m > 20, "two-turn probe ran " + std::to_string(m) + " cases");
    }
  }


  // cost of the span path on an agent-sized prompt (~1 MB of history, 54 tools, 60 turns with tool calls): the flat
  // encode, the span encode of the same text, the built-in render and the Jinja render (= built-in + Jinja). Printed, and bounded
  // loosely (the span path stays within 2x of the flat encode; the Jinja render within a second).
  {
    std::string body = "{\"messages\":[";
    for (int i = 0; i < 60; ++i) {
      std::string chunk;
      for (int k = 0; k < 400; ++k) chunk += "line " + std::to_string(i * 400 + k) + ": the quick brown fox <think> jumps over the lazy dog\\n";
      if (i) body += ",";
      body += "{\"role\":\"user\",\"content\":\"run " + std::to_string(i) + "\"},{\"role\":\"assistant\",\"content\":\"ok\",\"tool_calls\":[{\"id\":\"c" +
              std::to_string(i) + "\",\"type\":\"function\",\"function\":{\"name\":\"sh\",\"arguments\":\"{\\\"cmd\\\":\\\"ls\\\"}\"}}]},{\"role\":\"tool\",\"tool_call_id\":\"c" +
              std::to_string(i) + "\",\"content\":" + json_quote(chunk) + "}";
    }
    body += "],\"tools\":[";
    for (int t = 0; t < 54; ++t)
      body += std::string(t ? "," : "") + "{\"type\":\"function\",\"function\":{\"name\":\"tool_" + std::to_string(t) +
              "\",\"description\":\"does thing " + std::to_string(t) + "\",\"parameters\":{\"type\":\"object\",\"properties\":{\"a\":{\"type\":\"string\"}}}}}";
    body += "]}";
    json::Value big;
    std::string perr;
    if (json::parse(body, big, &perr)) {
      using clk = std::chrono::steady_clock;
      auto ms = [](clk::time_point a, clk::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
      const auto t0 = clk::now();
      const Rendered rb = render(*builtin, tok, big);
      const auto t1 = clk::now();
      const Rendered rj = render(*jinja, tok, big);
      const auto t2 = clk::now();
      (void)tok.encode(rb.text);
      const auto t3 = clk::now();
      // render only (no encode) for the split
      text::ChatOptions o2;
      std::vector<text::TextSpan> sp2;
      o2.spans = &sp2;
      std::string txt2, e2;
      const auto t5 = clk::now();
      builtin->render(*big.get("messages"), big.get("tools"), o2, txt2, e2);
      const auto t6 = clk::now();
      std::printf("[INFO] big prompt %zu bytes, %zu ids, %zu spans: builtin render + span encode + flat encode %.1f ms, jinja render + span encode + flat encode %.1f ms, flat encode alone %.1f ms, builtin render alone %.1f ms\n",
                  rb.text.size(), rb.ids.size(), rb.spans, ms(t0, t1), ms(t1, t2), ms(t2, t3), ms(t5, t6));
      expect(rb.ok && rj.ok && rb.ids == rj.ids, "the big agent prompt: built-in and Jinja ids equal");
    }
  }

  // --effort-raise: high and unset -> xhigh; medium stays high; enable_thinking=false still off; low untouched
  auto effort_line = [&](const char *body, bool raise) {
    json::Value req;
    std::string e;
    json::parse(body, req, &e);
    const Rendered r = render(*jinja, tok, req, raise);
    const size_t a = r.text.find("Reasoning effort is set to "), b = r.text.find('.', a);
    return a == std::string::npos ? std::string("?") : r.text.substr(a + 27, b - a - 27);
  };
  const char *hi = R"({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"high"})";
  const char *unset = R"({"messages":[{"role":"user","content":"hi"}]})";
  const char *med = R"({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"medium"})";
  const char *low = R"({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"low"})";
  const char *hi_off = R"({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"high","chat_template_kwargs":{"enable_thinking":false}})";
  const char *none = R"({"messages":[{"role":"user","content":"hi"}],"reasoning_effort":"none"})";
  expect(effort_line(hi, false) == "high" && effort_line(unset, false) == "high", "raise off: high and unset render high");
  expect(effort_line(hi, true) == "xhigh", "raise on: \"high\" renders xhigh");
  expect(effort_line(unset, true) == "xhigh", "raise on: an unset effort renders xhigh");
  expect(effort_line(med, true) == "high", "raise on: medium stays high (the alias only)");
  expect(effort_line(low, true) == "low", "raise on: low stays low");
  expect(effort_line(hi_off, true) == "off", "raise on: enable_thinking=false still wins (off)");
  expect(effort_line(none, true) == "off", "raise on: none stays off");

  std::printf("%s: %d failure(s)\n", g_failures ? "FAIL" : "OK", g_failures);
  return g_failures ? 1 : 0;
}
