#!/usr/bin/env bash
# Host test (CPU only, no card): every reasoning_effort word, with and without enable_thinking, through the server's request
# mapping (chat_reasoning_options) and the Qwen4 renderer (xenithium-render-tokens).
# Usage: scripts/test-qwen4-effort.sh [BUILD_DIR] [MODEL_DIR]   (defaults: build, ~/models/qwen4-35b-a3b-w4)
# Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
set -euo pipefail
cd "$(dirname "$0")/.."
B=${1:-build}; M=${2:-$HOME/models/qwen4-35b-a3b-w4}
out=$(mktemp); trap 'rm -f "$out"' EXIT
"$B/xenithium-render-tokens" --model "$M" --template "$M/tokenizer-compat/chat_template.jinja" \
  --cases tests/data/qwen4/effort_cases.json --out "$out" >/dev/null
python3 - "$out" <<'PY'
import json, re, sys
cases = {c["name"]: c for c in json.load(open("tests/data/qwen4/effort_cases.json"))}
bad = 0
for r in json.load(open(sys.argv[1])):
    want = cases[r["name"]]["expect_effort"]
    m = re.search(r"effort is set to (\w+)\.", r.get("text", ""))
    got = "ERROR" if not r["ok"] else (m.group(1) if m else "?")
    if got != want:
        bad += 1; print("FAIL", r["name"], "want", want, "got", got)
print(f"qwen4 effort: {len(cases)} cases, {bad} failed")
sys.exit(1 if bad else 0)
PY
