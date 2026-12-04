#!/usr/bin/env python3
# Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""tests/data/tokenizer_golden_qwen4.json: Qwen4-35B-A3B's tokenizer golden for tests/test_tokenizer.cpp.

The texts of tests/data/tokenizer_golden.json (the Qwen3.8 corpus) plus Qwen4 cases (combining marks: the split
pattern's [\\p{L}\\p{M}]+, ignore_merges words, the chat markup), encoded by HF `tokenizers` over the official
tokenizer-compat/tokenizer.json (Qwen/Qwen4-35B-A3B sha c06f0c1; sha256 acfb8b5f...262e). dec = decode with every
token; dec_skip = the engine's skip_special rule: special tokens dropped EXCEPT the chat markup the output parsers read
(<think> </think> <tool_call> </tool_call> <tool_response> </tool_response>: special in Qwen4's tokenizer.json, plain
in Qwen3.8's). decode_cases: random id lists over the vocabulary and the special / markup ids.

Usage: python3 -I gen_tokenizer_golden_qwen4.py TOKENIZER_JSON QWEN38_GOLDEN.json > ../tokenizer_golden_qwen4.json
"""
import json
import random
import sys

import tokenizers

tok = tokenizers.Tokenizer.from_file(sys.argv[1])
base = json.load(open(sys.argv[2], encoding="utf-8"))
raw = json.load(open(sys.argv[1], encoding="utf-8"))
MARKUP = {"<think>", "</think>", "<tool_call>", "</tool_call>", "<tool_response>", "</tool_response>"}
special = {a["id"] for a in raw["added_tokens"] if a.get("special")}
markup = {a["id"] for a in raw["added_tokens"] if a["content"] in MARKUP}
dropped = special - markup


def dec(ids):
    return tok.decode(ids, skip_special_tokens=False)


def dec_skip(ids):
    return tok.decode([i for i in ids if i not in dropped], skip_special_tokens=False)


texts = [(c["name"], c["text"]) for c in base["cases"]]
texts += [
    ("q4-marks", "Ñandú café naïve résumé – é à Z̈ क्षत्रिय تُرْجَمَة 한국어"),
    ("q4-chat", "<|im_start|>system\nReasoning effort is set to high.<|im_end|>\n<|im_start|>user\nHi<|im_end|>\n<|im_start|>assistant\n<think>"),
    ("q4-think", "plan</think>answer<tool_call>\n<function=f>\n<parameter=x>\n1\n</parameter>\n</function>\n</tool_call><|im_end|>"),
    ("q4-tool-turn", "<|im_start|>tool\n{\"temp\": 18}\n<|im_end|>\n"),
    ("q4-long-word", "Pneumonoultramicroscopicsilicovolcanoconiosis antidisestablishmentarianism"),
]
cases = []
for name, text in texts:
    ids = tok.encode(text, add_special_tokens=False).ids
    cases.append({"name": name, "text": text, "ids": ids, "dec": dec(ids), "dec_skip": dec_skip(ids)})

rng = random.Random(4)
vocab = tok.get_vocab_size(with_added_tokens=True)
specials = sorted(special | markup)
decode_cases = []
for i in range(300):
    n = rng.randint(1, 12)
    ids = [rng.choice(specials) if rng.random() < 0.25 else rng.randrange(0, 248044) for _ in range(n)]
    decode_cases.append({"ids": ids, "dec": dec(ids), "dec_skip": dec_skip(ids)})

meta = {"tokenizers": tokenizers.__version__, "model": "Qwen/Qwen4-35B-A3B tokenizer-compat/tokenizer.json", "vocab_size": vocab,
        "special_ids": sorted(dropped)[:12], "markup_ids": sorted(markup)}
json.dump({"meta": meta, "cases": cases, "decode_cases": decode_cases}, sys.stdout, ensure_ascii=False, indent=0)
print()
