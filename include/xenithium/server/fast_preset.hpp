// The opt-in "fast" preset: a request that asks for it (or a server started with XEN_PRESET_DEFAULT=fast) gets
//   * its thinking budget scaled by 0.5, and
//   * the caveman voice (fast_voice.hpp) as a system-prompt prefix.
// Rules (measured in c379 on rc5 with Qwen4 int4, see docs/fast-preset.md):
//   * request field "preset": "fast" turns it on, "off" / "none" / "default" turns it off, absent = the server default
//     (XEN_PRESET_DEFAULT / --preset-default: off, the default, or fast); any other value is an error;
//   * it never applies to a tool-call turn: a request with tools, or whose messages hold a tool result or an assistant
//     tool call, is left as sent, whatever asked for it;
//   * it does not apply when the request has its own system / developer message, unless the request itself sends
//     "preset_with_system": true (then the voice goes in front of that system message; the server default never does);
//   * a request's own thinking_token_budget is not scaled (an explicit number wins, as before); with no budget in force
//     there is nothing to scale and only the voice is added.
// Header-only so the host gate drives the very code the server runs.
// Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#pragma once
#include <algorithm>
#include <cctype>
#include <string>

#include "xenithium/server/fast_voice.hpp"
#include "xenithium/server/thinking_budget.hpp"
#include "xenithium/util/json.hpp"

namespace xenithium::server {

// The server default: "" / off / 0 / none = off, fast / on / 1 = on. false + err otherwise.
inline bool parse_preset_default(const std::string &spec, bool &fast, std::string &err) {
  const std::string s = thinking_lower_trim(spec);
  if (s.empty() || s == "off" || s == "0" || s == "none" || s == "false") { fast = false; return true; }
  if (s == "fast" || s == "on" || s == "1" || s == "true") { fast = true; return true; }
  err = "preset default '" + spec + "' is not off or fast";
  return false;
}

// What the request asks for: 1 = fast, 0 = no preset. false + err on a value that is not a preset name.
// asked = the request itself named the preset (not the server default).
inline bool request_preset(const json::Value &r, bool server_default_fast, bool &fast, bool &asked, std::string &err) {
  fast = server_default_fast;
  asked = false;
  const json::Value *p = r.get("preset");
  if (!p || p->is_null()) return true;
  if (!p->is_string()) { err = "preset must be a string (\"fast\" or \"off\")"; return false; }
  const std::string s = thinking_lower_trim(p->str);
  if (s == "fast") { fast = true; asked = true; return true; }
  if (s == "off" || s == "none" || s == "default" || s.empty()) { fast = false; return true; }
  err = "unknown preset '" + p->str + "' (the known one is \"fast\"; \"off\" turns it off)";
  return false;
}

// The voice as the c379 DK arm sent it: the shipped text with the whitespace at both ends cut (the text file ends in a
// newline; DK read it with .strip()). The chat template does not strip system content, so the newline changes the tokens.
inline std::string fast_preset_voice() {
  std::string v = fast_preset_voice_text();
  size_t a = 0, b = v.size();
  while (a < b && std::isspace(static_cast<unsigned char>(v[a]))) ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(v[b - 1]))) --b;
  return v.substr(a, b - a);
}

// Every shape of a tool turn: tools / functions (non-empty list), any tool_choice / function_call the request sends
// (other than null), a tool or function role message, assistant tool_calls / function_call, a tool_call_id, and
// content parts of a tool type (tool_use, tool_result, ...).
inline bool preset_is_tool_turn(const json::Value &r) {
  for (const char *k : {"tools", "functions"})
    if (const json::Value *t = r.get(k); t && ((t->is_array() && !t->arr.empty()) || t->is_object())) return true;
  for (const char *k : {"tool_choice", "function_call"})
    if (const json::Value *t = r.get(k); t && !t->is_null()) return true;
  if (const json::Value *m = r.get("messages"); m && m->is_array())
    for (const json::Value &msg : m->arr) {
      if (!msg.is_object()) continue;
      if (const std::string *role = msg.get_string("role"); role && (*role == "tool" || *role == "function")) return true;
      if (const json::Value *tc = msg.get("tool_calls"); tc && tc->is_array() && !tc->arr.empty()) return true;
      if (const json::Value *fc = msg.get("function_call"); fc && !fc->is_null()) return true;
      if (const json::Value *id = msg.get("tool_call_id"); id && !id->is_null()) return true;
      if (const json::Value *c = msg.get("content"); c && c->is_array())
        for (const json::Value &part : c->arr)
          if (const std::string *ty = part.is_object() ? part.get_string("type") : nullptr; ty && ty->find("tool") != std::string::npos) return true;
    }
  return false;
}

inline bool preset_has_system(const json::Value &r) {
  if (const json::Value *m = r.get("messages"); m && m->is_array())
    for (const json::Value &msg : m->arr)
      if (const std::string *role = msg.is_object() ? msg.get_string("role") : nullptr; role && (*role == "system" || *role == "developer")) return true;
  return false;
}

// Whether the fast preset applies to this chat request (want = request_preset's answer).
inline bool fast_preset_applies(const json::Value &r, bool want, bool asked) {
  if (!want) return false;
  if (preset_is_tool_turn(r)) return false;
  if (preset_has_system(r)) {
    const json::Value *w = r.get("preset_with_system");
    return asked && w && w->is_bool() && w->b;
  }
  return true;
}

// The messages with the voice in front: a new system message first, or the voice put before the request's own first
// system / developer message (preset_with_system). out = a copy; the request is not touched.
inline bool fast_preset_messages(const json::Value &messages, json::Value &out) {
  if (!messages.is_array()) return false;
  const std::string voice = fast_preset_voice();
  out = json::Value::array();
  bool done = false;
  const bool starts_with_system = !messages.arr.empty() && messages.arr[0].is_object() && messages.arr[0].get_string("role") &&
                                  (*messages.arr[0].get_string("role") == "system" || *messages.arr[0].get_string("role") == "developer");
  if (!starts_with_system) {
    json::Value sys = json::Value::object();
    sys.set("role", json::Value::string("system"));
    sys.set("content", json::Value::string(voice));
    out.push(std::move(sys));
    done = true;
  }
  for (size_t i = 0; i < messages.arr.size(); ++i) {
    json::Value m = messages.arr[i];
    if (!done && i == 0) {
      if (json::Value *c = m.get("content"); c && c->is_string()) {
        c->str = voice + "\n\n" + c->str;
        done = true;
      } else if (c && c->is_array()) {
        json::Value part = json::Value::object();
        part.set("type", json::Value::string("text"));
        part.set("text", json::Value::string(voice + "\n\n"));
        json::Value arr = json::Value::array();
        arr.push(std::move(part));
        for (const json::Value &x : c->arr) arr.push(x);
        *c = std::move(arr);
        done = true;
      } else {
        m.set("content", json::Value::string(voice));  // a system message without content
        done = true;
      }
    }
    out.push(std::move(m));
  }
  return done;
}

// The request's budget under the preset. `budget` = what the request would get (-2 already replaced by the engine-wide
// value), `unchanged` = the value to keep when there is nothing to halve (none, or the engine has the feature off).
// Half the budget (at least 1); no budget stays as it was.
inline int fast_preset_budget(int budget, int unchanged) { return budget <= 0 ? unchanged : std::max(1, budget / 2); }

}  // namespace xenithium::server
