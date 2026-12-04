#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# reproduce.sh - single-user decode speed of any OpenAI-compatible chat server, measured from the client side.
#
# A quick one-user check from any machine (not the bench behind the docs/b70-cookbook.md tables: that is bench.sh). It sends six
# fixed cases (four prompts, greedy and temperature 0.6), streams each answer, and prints tokens per second two ways:
#   decode tok/s = usage.completion_tokens / (time of the last content chunk - time of the first content chunk)
#   end-to-end   = usage.completion_tokens / (time of the last content chunk - time the request was sent)
# It does not use the server's own speed numbers: the token count is the server's usage block, the time is this
# machine's clock.
#
# Needs: bash, python3 (standard library only). No other downloads.
#
# Usage:
#   BASE_URL=http://127.0.0.1:8000/v1 MODEL=qwen4-35b-a3b ./reproduce.sh
# Optional settings (environment):
#   API_KEY=...        sent as "Authorization: Bearer ..." if set (never printed or saved)
#   REPEATS=3          runs per case
#   MAX_TOKENS=512     answer length cap (the prompts ask for longer answers, so every run should stop at the cap)
#   CASES=all          or a comma list of: chat-t06,chat-greedy,code-t06,code-greedy,maths-t06,story-t06
#   WARMUP=1           one short untimed request first
#   NEEDLE=0           1 = also run one ~128K-token needle-in-a-haystack check (needs a context of 130K+ tokens)
#   OUT_DIR=           a folder: saves every run (request body, timestamped SSE stream, answer, numbers) as files
#   LABEL=run          a name stored with the saved runs
#   THINKING=off       off = send chat_template_kwargs.enable_thinking=false (Qwen-style "no thinking" answers);
#                      any other value sends nothing (thinking tokens, if the server sends them, are counted as output)
#
# Recompute any saved run by hand: every line of a *.sse.log file is
#   <wall clock, UTC, microseconds> TAB <milliseconds since the request was sent> TAB <raw SSE line>
# take the first and last lines whose JSON has non-empty delta content, and usage.completion_tokens from the last
# data line before [DONE].
set -euo pipefail
export BASE_URL="${BASE_URL:-http://127.0.0.1:8000/v1}" MODEL="${MODEL:-qwen4-35b-a3b}" REPEATS="${REPEATS:-3}"
export MAX_TOKENS="${MAX_TOKENS:-512}" CASES="${CASES:-all}" WARMUP="${WARMUP:-1}" NEEDLE="${NEEDLE:-0}"
export OUT_DIR="${OUT_DIR:-}" LABEL="${LABEL:-run}" THINKING="${THINKING:-off}"
exec python3 -I - "$@" <<'PY'
import datetime, http.client, json, os, random, statistics, sys, time, urllib.parse

BASE = os.environ["BASE_URL"].rstrip("/")
if not BASE.endswith("/v1"):
    BASE += "/v1"
MODEL = os.environ["MODEL"]
REPEATS = int(os.environ["REPEATS"])
MAX_TOKENS = int(os.environ["MAX_TOKENS"])
OUT = os.environ["OUT_DIR"]
LABEL = os.environ["LABEL"]
KEY = os.environ.get("API_KEY", "")
THINK_OFF = os.environ["THINKING"] == "off"

PROMPTS = {
    "chat": (
        "I live in a cold climate (winters often reach -25 C) and I am thinking about replacing my gas furnace with a "
        "heat pump. Explain in detail how a heat pump works, what COP means and how it changes with the outdoor "
        "temperature, how defrost cycles work, how to size one for a house, what backup heat is for, and how the "
        "running costs compare with gas. Be thorough: write at least 800 words."
    ),
    "code": (
        "Write a complete, production-quality Python module ttl_cache.py that implements a thread-safe LRU cache with "
        "per-entry time-to-live expiry. Include: a TTLCache class (get, set, delete, clear, __len__, __contains__, "
        "stats), a cached(maxsize, ttl) decorator for functions, type hints and docstrings everywhere, and then a full "
        "pytest test file covering expiry, eviction order, thread safety and the decorator. Output only code."
    ),
    "maths": (
        "Solve each problem step by step, showing all working.\n"
        "1. What is the probability that at least two of 23 people share a birthday (365 equally likely days)? Give "
        "the exact expression and a decimal to 4 places.\n"
        "2. Find the sum of all integers from 1 to 1000 that are divisible by 3 or 5.\n"
        "3. Solve the system: 3x + 2y - z = 1, 2x - 2y + 4z = -2, -x + y/2 - z = 0.\n"
        "4. Pipe A fills a tank in 6 hours, pipe B fills it in 9 hours and pipe C drains it in 12 hours. With all "
        "three open, how long does it take to fill the empty tank?\n"
        "5. Differentiate f(x) = x^2 e^x sin x, then find the integral of x^2 e^x dx.\n"
        "Check every answer at the end."
    ),
    "story": (
        "Write an original short story of about 1,200 words: a lighthouse keeper on a remote northern island finds a "
        "message in a bottle written in her own handwriting, dated thirty years in the future. Literary prose with "
        "vivid sensory detail and natural dialogue. No title, no headings, no lists."
    ),
}
GREEDY = {"temperature": 0.0}
T06 = {"temperature": 0.6, "top_p": 0.95, "top_k": 20}
ALL_CASES = [
    ("chat-t06", "chat", T06), ("chat-greedy", "chat", GREEDY),
    ("code-t06", "code", T06), ("code-greedy", "code", GREEDY),
    ("maths-t06", "maths", T06), ("story-t06", "story", T06),
]
want = os.environ["CASES"]
CASES = ALL_CASES if want == "all" else [c for c in ALL_CASES if c[0] in want.split(",")]

u = urllib.parse.urlsplit(BASE)
CONN = http.client.HTTPSConnection if u.scheme == "https" else http.client.HTTPConnection
PATH = u.path + "/chat/completions"


def body_for(prompt, sampling, max_tokens, seed=None):
    b = {"model": MODEL, "messages": [{"role": "user", "content": prompt}], "max_tokens": max_tokens,
         "stream": True, "stream_options": {"include_usage": True}}
    b.update(sampling)
    if seed is not None and sampling.get("temperature", 0) > 0:
        b["seed"] = seed
    if THINK_OFF:
        b["chat_template_kwargs"] = {"enable_thinking": False}
    return b


def stream(body, timeout=1800):
    """POST one streaming request; return (events, t0_wall). events = [(wall, ms_since_send, raw_line), ...]."""
    data = json.dumps(body).encode()
    hdr = {"Content-Type": "application/json", "Accept": "text/event-stream"}
    if KEY:
        hdr["Authorization"] = "Bearer " + KEY
    c = CONN(u.hostname, u.port, timeout=timeout)
    t0_wall = time.time(); t0 = time.perf_counter()
    c.request("POST", PATH, body=data, headers=hdr)
    r = c.getresponse()
    if r.status != 200:
        raise SystemExit("HTTP %d: %s" % (r.status, r.read()[:300].decode("utf-8", "replace")))
    ev = []
    while True:
        line = r.readline()
        if not line:
            break
        t = time.perf_counter() - t0
        line = line.decode("utf-8", "replace").rstrip("\r\n")
        if line:
            ev.append((t0_wall + t, t * 1000.0, line))
        if line.strip() == "data: [DONE]":
            break
    c.close()
    return ev, t0_wall


def measure(ev):
    first = last = None; usage = None; text = []; finish = None; n_content = 0
    for wall, ms, line in ev:
        if not line.startswith("data: ") or line.strip() == "data: [DONE]":
            continue
        try:
            j = json.loads(line[6:])
        except ValueError:
            continue
        if j.get("usage"):
            usage = j["usage"]
        for ch in j.get("choices") or []:
            d = ch.get("delta") or {}
            piece = (d.get("content") or "") + (d.get("reasoning_content") or d.get("reasoning") or "")
            if piece:
                n_content += 1
                text.append(d.get("content") or "")
                if first is None:
                    first = ms
                last = ms
            if ch.get("finish_reason"):
                finish = ch["finish_reason"]
    if usage is None or first is None:
        raise SystemExit("no usage block or no content in the stream (does the server support stream_options.include_usage?)")
    toks = usage["completion_tokens"]
    dec_s = (last - first) / 1000.0
    return {
        "completion_tokens": toks, "prompt_tokens": usage.get("prompt_tokens"), "finish_reason": finish,
        "ttft_s": round(first / 1000.0, 4), "decode_s": round(dec_s, 4), "total_s": round(last / 1000.0, 4),
        "decode_tok_s": round(toks / dec_s, 1) if dec_s > 0 else None,
        "decode_tok_s_excl_first": round((toks - 1) / dec_s, 1) if dec_s > 0 else None,
        "end_to_end_tok_s": round(toks / (last / 1000.0), 1),
        "content_chunks": n_content, "answer": "".join(text),
    }


def iso(t):
    return datetime.datetime.fromtimestamp(t, datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%S.%fZ")


def save(name, body, ev, t0_wall, res, extra=None):
    if not OUT:
        return
    os.makedirs(OUT, exist_ok=True)
    with open(os.path.join(OUT, name + ".sse.log"), "w") as f:
        f.write("# request sent %s; columns: wall clock UTC, ms since send, raw SSE line\n" % iso(t0_wall))
        for wall, ms, line in ev:
            f.write("%s\t%.3f\t%s\n" % (iso(wall), ms, line))
    with open(os.path.join(OUT, name + ".answer.txt"), "w") as f:
        f.write(res["answer"])
    rec = {"label": LABEL, "name": name, "request_sent_utc": iso(t0_wall), "request": body}
    rec.update({k: v for k, v in res.items() if k != "answer"})
    rec.update(extra or {})
    with open(os.path.join(OUT, name + ".json"), "w") as f:
        json.dump(rec, f, indent=1)


def needle_doc(target_tokens, depth=0.5, seed=1234):
    rng = random.Random(seed)
    parts = ["valve", "pump", "relay", "sensor", "bearing", "gasket", "manifold", "rotor", "coupling", "actuator",
             "filter", "breaker", "governor", "damper", "spindle", "injector", "regulator", "flange"]
    verbs = ["is inspected", "is replaced", "is torqued", "is cleaned", "is calibrated", "is lubricated", "is logged"]
    lines = []
    n = int(target_tokens / 40.0)  # ~40 tokens per line (measured with the Qwen4 tokenizer)
    for i in range(n):
        lines.append("Section %d.%d: the %s %s-%d %s every %d days; limit %d.%d units, crew %s-%d."
                     % (i // 40 + 1, i % 40 + 1, rng.choice(parts), rng.choice("ABCDEFGHKLMNPRSTVWXZ"),
                        rng.randint(100, 9999), rng.choice(verbs), rng.randint(2, 90), rng.randint(1, 999),
                        rng.randint(0, 9), rng.choice(["north", "south", "east", "west"]), rng.randint(1, 60)))
    needle = "Note for the auditor: the secret passphrase for this manual is violet-anchor-4127."
    lines.insert(int(len(lines) * depth), needle)
    q = ("\n\nQuestion: what is the secret passphrase mentioned for the auditor in the manual above? "
         "Reply with the passphrase only.")
    return "Maintenance manual, plant 7.\n\n" + "\n".join(lines) + q, "violet-anchor-4127"


def main():
    print("server %s  model %s  label %s  max_tokens %d  repeats %d" % (u.scheme + "://<server>" + u.path, MODEL, LABEL,
                                                                       MAX_TOKENS, REPEATS))
    if os.environ["WARMUP"] == "1":
        ev, _ = stream(body_for("Say hello in five words.", GREEDY, 16))
        print("warm-up done (not counted)")
    summary = {}
    for cid, pkey, sampling in CASES:
        for rep in range(1, REPEATS + 1):
            body = body_for(PROMPTS[pkey], sampling, MAX_TOKENS, seed=rep)
            ev, t0 = stream(body)
            res = measure(ev)
            name = "%s-%s-r%d" % (LABEL, cid, rep)
            save(name, body, ev, t0, res, {"case": cid, "repeat": rep})
            summary.setdefault(cid, []).append(res)
            if res["decode_tok_s"] is None:
                print("%-12s run %d: %d tokens arrived in one chunk: no decode rate (raise MAX_TOKENS)"
                      % (cid, rep, res["completion_tokens"]))
                continue
            print("%-12s run %d: %4d tokens  decode %6.1f tok/s  end-to-end %6.1f tok/s  first token %5.0f ms  (%s)"
                  % (cid, rep, res["completion_tokens"], res["decode_tok_s"], res["end_to_end_tok_s"],
                     res["ttft_s"] * 1000, res["finish_reason"]))
    print("\ncase          decode tok/s: median (min-max)    end-to-end median")
    allv = []
    for cid, runs in summary.items():
        runs = [r for r in runs if r["decode_tok_s"] is not None]
        if not runs:
            continue
        v = [r["decode_tok_s"] for r in runs]; e = [r["end_to_end_tok_s"] for r in runs]; allv += v
        print("%-12s  %6.1f (%.1f-%.1f)             %6.1f" % (cid, statistics.median(v), min(v), max(v), statistics.median(e)))
    if allv:
        print("all runs      %6.1f median of %d runs" % (statistics.median(allv), len(allv)))
    if os.environ["NEEDLE"] == "1":
        doc, ans = needle_doc(128000)
        body = body_for(doc, GREEDY, 32)
        ev, t0 = stream(body)
        res = measure(ev)
        found = ans in res["answer"]
        save("%s-needle-128k" % LABEL, body, ev, t0, res, {"case": "needle-128k", "expected": ans, "found": found})
        pt = res["prompt_tokens"] or 0
        print("\nneedle: %d prompt tokens, first token after %.1f s (%.0f tok/s prompt read), answer %r -> %s"
              % (pt, res["ttft_s"], pt / res["ttft_s"] if res["ttft_s"] else 0, res["answer"].strip()[:60],
                 "FOUND" if found else "NOT FOUND"))


main()
PY
