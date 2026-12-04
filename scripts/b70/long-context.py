#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
"""long-context.py - the long-context rows of our tables: needles + prompt read + one-user decode at depth.

usage: long-context.py URL TOKENIZER_JSON CORPUS_DIR OUT.jsonl SIZES [GEN] [MODEL]
  URL             the server, e.g. http://127.0.0.1:8000
  TOKENIZER_JSON  the model's tokenizer, e.g. <Qwen4-35B-A3B download>/tokenizer-compat/tokenizer.json
  CORPUS_DIR      any folder of source code / text (.cpp .hpp .md .py .sh .txt); documents are cut from it
  SIZES           document sizes in tokens, e.g. 64000,128000,192000
  GEN             tokens for the decode run (default 1024); MODEL default qwen4-35b-a3b
Needs the `tokenizers` Python package (pip install tokenizers, in a venv).

For each size: 3 needles (a passphrase at 10 / 50 / 90 % of the document, greedy, 40 tokens; the same needles for
every run), then 1 decode run (a same-size document, GEN tokens, temperature 0.6, ignore_eos). Every request starts
with its own first line, so the prefix cache never shares a prompt.
Speeds: prompt read = prompt_tokens / time to first token; decode = (completion_tokens - 1) / (last - first token
time), with completion_tokens from the response's usage block (a stream chunk can hold several tokens).
"""
import json
import os
import random
import sys
import time
import urllib.request

import tokenizers

url, tokp, corpus, out = sys.argv[1:5]
url = url.rstrip("/")
if url.endswith("/v1"):
    url = url[:-3]
sizes = [int(s) for s in sys.argv[5].split(",")]
gen = int(sys.argv[6]) if len(sys.argv) > 6 else 1024
MODEL = sys.argv[7] if len(sys.argv) > 7 else "qwen4-35b-a3b"
HDR = {"Content-Type": "application/json"}
if os.environ.get("API_KEY"):
    HDR["Authorization"] = "Bearer " + os.environ["API_KEY"]
tok = tokenizers.Tokenizer.from_file(tokp)
files = []
for root, _, names in os.walk(corpus):
    for n in sorted(names):
        if n.endswith((".cpp", ".hpp", ".md", ".py", ".sh", ".txt")):
            files.append(os.path.join(root, n))
files.sort()
ids = []
for p in files:
    try:
        t = open(p, encoding="utf-8", errors="ignore").read()
    except OSError:
        continue
    ids.extend(tok.encode("\n// file: " + os.path.relpath(p, corpus) + "\n" + t, add_special_tokens=False).ids)
    if len(ids) > 1_200_000:
        break
if not ids:
    sys.exit("no text files found under " + corpus)


def doc(n, seed):
    r = random.Random(seed)
    s = r.randrange(0, max(1, len(ids) - n - 1))
    o = ids[s:s + n]
    while len(o) < n:
        o += ids[: n - len(o)]
    return tok.decode(o)


def stream(body):
    rec = {"times": [], "text": ""}
    req = urllib.request.Request(url + "/v1/chat/completions", json.dumps(body).encode(), HDR)
    rec["t0"] = time.time()
    try:
        with urllib.request.urlopen(req, timeout=3600) as r:
            for line in r:
                line = line.strip()
                if not line.startswith(b"data:"):
                    continue
                d = line[5:].strip()
                if d == b"[DONE]":
                    break
                j = json.loads(d)
                if j.get("usage"):
                    rec["usage"] = j["usage"]
                for ch in j.get("choices", []):
                    dl = ch.get("delta", {})
                    piece = (dl.get("content") or "") + (dl.get("reasoning_content") or dl.get("reasoning") or "")
                    if piece:
                        rec["times"].append(time.time())
                        rec["text"] += dl.get("content") or ""
    except Exception as e:  # noqa: BLE001
        rec["error"] = str(e)[:300]
    return rec


def common(content, n, temp, ignore_eos):
    return {"model": MODEL, "messages": [{"role": "user", "content": content}], "max_tokens": n, "temperature": temp,
            "stream": True, "stream_options": {"include_usage": True}, "ignore_eos": ignore_eos,
            "reasoning_effort": "off", "chat_template_kwargs": {"enable_thinking": False}}


fo = open(out, "a")
run = f"{time.time():.3f}"
for size in sizes:
    for pos in (10, 50, 90):
        r = random.Random(f"needle-{size}-{pos}")
        code = "".join(r.choice("ABCDEFGHJKLMNPQRSTUVWXYZ23456789") for _ in range(8))
        city = r.choice(["Lisbon", "Oslo", "Quito", "Hanoi", "Perth", "Tunis"])
        d = doc(size, 77 + pos)
        cut = int(len(d) * pos / 100)
        c = (f"Document {run}-{size}-{pos}:\n\n" + d[:cut]
             + f"\n\nIMPORTANT NOTE: the secret passphrase is {code}-{city}. Remember it.\n\n" + d[cut:]
             + "\n\nWhat is the secret passphrase mentioned in the document above? Reply with the passphrase only.")
        rec = stream(common(c, 40, 0, False))
        ts, u = rec["times"], rec.get("usage", {})
        ttft = ts[0] - rec["t0"] if ts else None
        res = {"kind": "needle", "size": size, "pos_pct": pos, "found": code in rec["text"], "answer": rec["text"][:60],
               "want": f"{code}-{city}", "prompt_tokens": u.get("prompt_tokens"),
               "ttft_s": round(ttft, 2) if ttft else None,
               "prefill_tps": round(u["prompt_tokens"] / ttft, 1) if ttft and u.get("prompt_tokens") else None,
               "error": rec.get("error")}
        print(json.dumps(res), flush=True)
        fo.write(json.dumps(res) + "\n")
        fo.flush()
    c = (f"Session {run}-{size}. Read this code base excerpt.\n\n" + doc(size, 1000 + size)
         + "\n\nNow write a long, detailed technical walkthrough of the code above, section by section.")
    rec = stream(common(c, gen, 0.6, True))
    ts, u = rec["times"], rec.get("usage", {})
    ct = u.get("completion_tokens") or 0
    res = {"kind": "decode", "size": size, "prompt_tokens": u.get("prompt_tokens"), "completion_tokens": ct,
           "ttft_s": round(ts[0] - rec["t0"], 2) if ts else None,
           "prefill_tps": round(u["prompt_tokens"] / (ts[0] - rec["t0"]), 1) if ts and u.get("prompt_tokens") else None,
           "decode_tps": round((ct - 1) / (ts[-1] - ts[0]), 1) if len(ts) > 2 and ct > 1 and ts[-1] > ts[0] else None,
           "error": rec.get("error")}
    print(json.dumps(res), flush=True)
    fo.write(json.dumps(res) + "\n")
    fo.flush()
