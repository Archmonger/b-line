#!/usr/bin/env python3
# Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""tests/data/chat_golden_qwen4.json: Qwen4-35B-A3B's chat format golden for tests/test_chat.cpp.

render[]: each request rendered by Python jinja2 over the official tokenizer-compat/chat_template.jinja the way
transformers' apply_chat_template renders (ImmutableSandboxedEnvironment, trim_blocks + lstrip_blocks, loopcontrols, the
{% generation %} tag as a pass-through, tojson = json.dumps(ensure_ascii=False), raise_exception), with the conversation
in the engine's normalised form (what text::JinjaChat hands the template: content as text parts, tool-call arguments as
objects, reasoning as reasoning_content, tools as {type: function, function: {name, description, parameters}}). The
requests below are written so that normalising them changes nothing else. A request effort outside Qwen4's four is
mapped as the engine maps it (text/chat/template_qwen4.cpp qwen4_effort_alias) before the render. A case whose render
raises records the error instead of a prompt.

parser[]: hand-checked outputs in Qwen4's compact format (reasoning</think>content<tool_call>...), with the expected
non-streaming split (the qwen3 reasoning + qwen3_xml tool parser the engine shares with Qwen3.8; Qwen4's own detector,
qwen4_detector.py, parses the same XML calls).

Usage (jinja2 >= 3.1): python3 -I gen_chat_golden_qwen4.py tokenizer-compat/chat_template.jinja > ../chat_golden_qwen4.json
"""
import json
import sys

import jinja2
from jinja2 import nodes
from jinja2.ext import Extension, loopcontrols
from jinja2.sandbox import ImmutableSandboxedEnvironment


class Generation(Extension):
    tags = {"generation"}

    def parse(self, parser):
        lineno = next(parser.stream).lineno
        body = parser.parse_statements(["name:endgeneration"], drop_needle=True)
        return nodes.CallBlock(self.call_method("_render", []), [], [], body).set_lineno(lineno)

    def _render(self, caller):
        return caller()


def raise_exception(msg):
    raise jinja2.exceptions.TemplateError(msg)


def tojson(x, ensure_ascii=False, indent=None, separators=None, sort_keys=False):
    return json.dumps(x, ensure_ascii=ensure_ascii, indent=indent, separators=separators, sort_keys=sort_keys)


env = ImmutableSandboxedEnvironment(trim_blocks=True, lstrip_blocks=True, extensions=[Generation, loopcontrols])
env.filters["tojson"] = tojson
env.globals["raise_exception"] = raise_exception
template = env.from_string(open(sys.argv[1], encoding="utf-8").read())

ALIAS = {"none": "off", "false": "off", "0": "off", "disabled": "off", "minimal": "low", "medium": "high", "max": "xhigh", "ultra": "xhigh"}


def effort_alias(e):
    if not isinstance(e, str):
        return e
    k = e.strip().lower()
    if k in ("xhigh", "high", "low", "off"):
        return k
    return ALIAS.get(k, e)


def normalise(messages):
    out = []
    for m in messages:
        n = {"role": m["role"]}
        c = m.get("content")
        if c is None:
            parts = []
        elif isinstance(c, str):
            parts = [{"type": "text", "text": c}]
        else:
            parts = [{"type": "text", "text": p["text"]} for p in c]
        if m["role"] == "tool":  # tool results: the text parts joined with "\n", one part
            parts = [{"type": "text", "text": "\n".join(p["text"] for p in parts)}]
        n["content"] = parts
        r = m.get("reasoning", m.get("reasoning_content"))
        if r is not None:
            n["reasoning_content"] = r
        if m.get("tool_calls"):
            n["tool_calls"] = [
                {"id": tc["id"], "type": "function", "function": {"name": tc["function"]["name"], "arguments": json.loads(tc["function"]["arguments"])}}
                for tc in m["tool_calls"]
            ]
        if m.get("tool_call_id") is not None:
            n["tool_call_id"] = m["tool_call_id"]
        out.append(n)
    return out


def tool(name, desc, params):
    return {"type": "function", "function": {"name": name, "description": desc, "parameters": params}}


WEATHER = tool("get_weather", "Current weather for a city.",
               {"type": "object", "properties": {"city": {"type": "string"}, "days": {"type": "integer"}}, "required": ["city"]})
SEARCH = tool("web_search", "Search the web. Returns the top results.",
              {"type": "object", "properties": {"query": {"type": "string", "description": "the query"}, "k": {"type": "integer"}}})


def call(cid, name, args):
    return {"id": cid, "type": "function", "function": {"name": name, "arguments": json.dumps(args, ensure_ascii=False)}}


U = lambda t: {"role": "user", "content": t}
A = lambda t, **kw: dict({"role": "assistant", "content": t}, **kw)

cases = [
    ("plain", [U("Hello")], None, {}),
    ("system", [{"role": "system", "content": "You are terse."}, U("Hi")], None, {}),
    ("developer", [{"role": "developer", "content": "Answer in French."}, U("Hi")], None, {}),
    ("system-later", [U("a"), A("b"), {"role": "system", "content": "Be brief now."}, U("c")], None, {}),
    ("effort-xhigh", [U("Prove it.")], None, {"reasoning_effort": "xhigh"}),
    ("effort-low", [U("Quick one.")], None, {"reasoning_effort": "low"}),
    ("effort-off", [U("No thinking.")], None, {"reasoning_effort": "off"}),
    ("thinking-false", [U("No thinking.")], None, {"enable_thinking": False}),
    ("thinking-true-low", [U("x")], None, {"enable_thinking": True, "reasoning_effort": "low"}),
    ("thinking-false-off", [U("x")], None, {"enable_thinking": False, "reasoning_effort": "off"}),
    ("alias-medium", [U("x")], None, {"reasoning_effort": "medium"}),
    ("alias-none", [U("x")], None, {"reasoning_effort": "none"}),
    ("alias-minimal", [U("x")], None, {"reasoning_effort": "minimal"}),
    ("alias-max", [U("x")], None, {"reasoning_effort": "max"}),
    ("alias-case", [U("x")], None, {"reasoning_effort": " HIGH "}),
    ("tools", [U("Weather in Paris?")], [WEATHER, SEARCH], {}),
    ("tools-off", [U("Weather in Paris?")], [WEATHER], {"reasoning_effort": "off"}),
    # tool_choice "none" renders the request without its tools (issue #10): this is that prompt, from the checkpoint template
    ("tools-omitted", [U("Weather in Paris?")], None, {}),
    ("tools-omitted-off", [U("Weather in Paris?")], None, {"enable_thinking": False}),
    ("history-reasoning", [U("2+2?"), A("4", reasoning="  simple sum \n"), U("3+3?")], None, {}),
    ("history-no-reasoning-off", [U("2+2?"), A("4"), U("3+3?")], None, {"reasoning_effort": "off"}),
    ("preserve-false", [U("q1"), A("a1", reasoning="r1"), U("q2"), A("a2", reasoning="r2")], None, {"preserve_thinking": False}),
    ("preserve-true", [U("q1"), A("a1", reasoning="r1"), U("q2"), A("a2", reasoning="r2")], None, {"preserve_thinking": True}),
    ("trim", [U("  spaced  "), A("\n  answer \n", reasoning="\n think \n"), U("next")], None, {}),
    ("tool-call", [U("Weather in Paris?"),
                   A(None, reasoning="I should call the tool.", tool_calls=[call("call_1", "get_weather", {"city": "Paris", "days": 3})]),
                   {"role": "tool", "tool_call_id": "call_1", "content": "{\"temp\": 18}"}], [WEATHER], {}),
    ("tool-call-content", [U("Weather?"), A("Let me check.", tool_calls=[call("c9", "get_weather", {"city": "Zürich"})]),
                           {"role": "tool", "tool_call_id": "c9", "content": "sunny, 21°C"}, A("It is sunny."), U("Thanks")], [WEATHER], {}),
    ("parallel-reorder", [U("Two cities"), A(None, tool_calls=[call("a", "get_weather", {"city": "Oslo"}), call("b", "get_weather", {"city": "Rome"})]),
                          {"role": "tool", "tool_call_id": "b", "content": "Rome: 25"}, {"role": "tool", "tool_call_id": "a", "content": "Oslo: 5"}],
     [WEATHER], {}),
    ("parallel-unresolved", [U("Two cities"), A(None, tool_calls=[call("a", "get_weather", {"city": "Oslo"}), call("b", "get_weather", {"city": "Rome"})]),
                             {"role": "tool", "tool_call_id": "b", "content": "Rome: 25"}, {"role": "tool", "tool_call_id": "zzz", "content": "?"}],
     [WEATHER], {}),
    ("typed-args", [U("x"), A(None, tool_calls=[call("t1", "web_search", {"query": "qwen4 \"moe\"", "k": 5, "opts": {"safe": True, "lang": ["en", "fr"]}, "f": 0.5, "n": None})])],
     [SEARCH], {"add_generation_prompt": False}),
    ("no-gen-prompt", [U("hi"), A("hello")], None, {"add_generation_prompt": False}),
    ("unicode", [U("日本語で答えて — ok? ✓")], None, {}),
    ("err-effort", [U("x")], None, {"reasoning_effort": "bogus"}),
    ("err-conflict-on", [U("x")], None, {"enable_thinking": True, "reasoning_effort": "off"}),
    ("err-conflict-off", [U("x")], None, {"enable_thinking": False, "reasoning_effort": "low"}),
]

render = []
for name, messages, tools, opts in cases:
    options = dict(opts)
    agp = options.get("add_generation_prompt", True)
    options["add_generation_prompt"] = agp
    request = {"messages": messages}
    if tools:
        request["tools"] = tools
    ctx = {"messages": normalise(messages), "tools": tools, "add_generation_prompt": agp, "eos_token": "<|im_end|>", "pad_token": "<|endoftext|>"}
    for k, v in options.items():
        if k == "add_generation_prompt" or v is None:
            continue
        ctx[k] = effort_alias(v) if k == "reasoning_effort" else v
    entry = {"name": name, "request": request, "options": options}
    try:
        entry["prompt"] = template.render(**ctx)
    except jinja2.exceptions.TemplateError as e:
        entry["error"] = str(e)
        entry["error_exact"] = False
    render.append(entry)

CALL_PARIS = "<tool_call>\n<function=get_weather>\n<parameter=city>\nParis\n</parameter>\n</function>\n</tool_call>"
parser = [
    {"name": "reasoning-content", "output": "Let me think.</think>The answer is 4.", "expected": {"reasoning": "Let me think.", "content": "The answer is 4.", "tool_calls": []}},
    {"name": "thinking-off", "enable_thinking": False, "thinking": False, "output": "Hello there.", "expected": {"reasoning": "", "content": "Hello there.", "tool_calls": []}},
    {"name": "call-after-reasoning", "tools": [WEATHER], "output": "Need the weather.</think>" + CALL_PARIS,
     "expected": {"reasoning": "Need the weather.", "content": "", "tool_calls": [{"name": "get_weather", "arguments": "{\"city\": \"Paris\"}"}]}},
    {"name": "content-then-call", "tools": [WEATHER], "output": "r</think>Checking." + CALL_PARIS.replace("Paris", "Rome"),
     "expected": {"reasoning": "r", "content": "Checking.", "tool_calls": [{"name": "get_weather", "arguments": "{\"city\": \"Rome\"}"}]}},
    {"name": "typed-two-calls", "tools": [WEATHER], "output": "plan</think>" + CALL_PARIS.replace("Paris", "Oslo").replace("</function>", "<parameter=days>\n3\n</parameter>\n</function>") + CALL_PARIS,
     "expected": {"reasoning": "plan", "content": "", "tool_calls": [{"name": "get_weather", "arguments": "{\"city\": \"Oslo\", \"days\": 3}"},
                                                                    {"name": "get_weather", "arguments": "{\"city\": \"Paris\"}"}]}},
    {"name": "implicit-end", "tools": [WEATHER], "output": "plan" + CALL_PARIS,
     "expected": {"reasoning": "plan", "content": "", "tool_calls": [{"name": "get_weather", "arguments": "{\"city\": \"Paris\"}"}]}},
    {"name": "effort-off-content", "enable_thinking": False, "thinking": False, "tools": [WEATHER], "output": CALL_PARIS,
     "expected": {"reasoning": "", "content": "", "tool_calls": [{"name": "get_weather", "arguments": "{\"city\": \"Paris\"}"}]}},
    {"name": "unicode", "output": "思考</think>答案：42 ✓", "expected": {"reasoning": "思考", "content": "答案：42 ✓", "tool_calls": []}},
]
for p in parser:
    p.setdefault("thinking", True)
    p.setdefault("tools", None)
    p.setdefault("reference_tools_called", False)

json.dump({"about": __doc__.strip().split("\n\n")[0] + " See tests/data/qwen4/gen_chat_golden_qwen4.py.", "jinja2": jinja2.__version__,
           "render": render, "parser": parser}, sys.stdout, ensure_ascii=False, indent=1)
print()
