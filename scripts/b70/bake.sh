#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# bake.sh - turn the BF16 Qwen4-35B-A3B checkpoint into the 4-bit checkpoint the server loads. CPU only, no card.
# Experts: int4, group 128, round-to-nearest (RTN, no calibration). Dense weights stay 16-bit on disk; the server runs
# them as int8 (one scale per output row). The engram (PLE) table becomes int8 rows.
# Our run (64-core EPYC, NVMe): the steps took ~2.5 minutes, about 4 minutes wall clock in all; output 58 GB
# (41.5 GiB payload + two-card native packs).
#
# Usage (from the port's repo root, after build.sh):
#   SRC=$HOME/models-src/Qwen4-35B-A3B OUT=$HOME/models/qwen4-35b-a3b-w4 scripts/b70/bake.sh
# Disk: the BF16 source is ~106 GB, the work folder ~21 GB, the output ~58 GB.
#
# BITS=8: the 8-bit experts option (docs/qwen4-quant.md "Q8 experts option"): experts int8, one scale per output row
# (W8A16), everything else as above. Default OUT=$HOME/models/qwen4-35b-a3b-w8, output ~92 GB (~86 GiB). Needs two 32 GB
# cards to serve (serve-2card.sh MODEL=<it>). PLE=DIR reuses a finished earlier bake's engram work folder (DIR/ple-int8-*,
# e.g. PLE=$HOME/models/qwen4-35b-a3b-w4.work/ple) instead of making it again; without PLE the table is always made anew.
# THREADS=N caps the CPU threads of each step (default: every core).
set -euo pipefail
SRC=$(realpath -m "${SRC:?SRC = the downloaded Qwen/Qwen4-35B-A3B folder}")
BITS=${BITS:-4}
[ "$BITS" = 4 ] || [ "$BITS" = 8 ] || { echo "BITS=4 (int4 experts) or BITS=8 (int8 experts)" >&2; exit 1; }
if [ "$BITS" = 8 ]; then OUT=$(realpath -m "${OUT:-$HOME/models/qwen4-35b-a3b-w8}"); else OUT=$(realpath -m "${OUT:-$HOME/models/qwen4-35b-a3b-w4}"); fi
if [ -n "${PLE:-}" ]; then PLE_REUSE=1; PLE=$(realpath -m "$PLE"); else PLE_REUSE=0; PLE="$OUT.work/ple"; fi
T=()
if [ -n "${THREADS:-}" ]; then T=(--threads "$THREADS"); fi
B=${BUILD:-build}/xenithium-bake
I=${BUILD:-build}/xenithium-inspect
[ -x "$B" ] || { echo "no $B: run build.sh first" >&2; exit 1; }
[ -f "$SRC/config.json" ] || { echo "no $SRC/config.json: is SRC the downloaded model folder?" >&2; exit 1; }
# shellcheck disable=SC1091
source scripts/oneapi-env.sh   # the bake tools need oneAPI's libdnnl.so.3

if [ "$PLE_REUSE" = 1 ]; then  # (an explicit PLE= only: a folder left by an interrupted run must not be taken by default)
  ls "$PLE"/ple-int8-*.safetensors > /dev/null 2>&1 || { echo "PLE=$PLE holds no ple-int8-*.safetensors" >&2; exit 1; }
else
  nice -n 19 "$B" ple --src "$SRC" --out "$PLE" "${T[@]}"        # engram table: 128 BF16 shards -> int8 rows (~19.7 GiB)
fi
nice -n 19 "$B" rtn --src "$SRC" --out "$OUT" --bits "$BITS" "${T[@]}"  # 40 layers x 256 experts: int4 g128 RTN, or int8 rows
nice -n 19 "$B" assemble --src "$SRC" --out "$OUT" --ple "$PLE" --act-bits 16 --natives optional --expert-bits "$BITS"
nice -n 19 "$B" pack-native --model "$OUT" --out "$OUT/native" "${T[@]}"  # two-card expert packs (else the server packs at load)
# validate the layout and print the memory budget for 2 cards at 1M context (no card needed)
"$I" "$OUT" --cards 2 --context 1048576 --kv-bytes 1 --kv-v4 1
echo "baked: $OUT  (the work folder $OUT.work is not needed by the server)"
