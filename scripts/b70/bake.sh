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
set -euo pipefail
SRC=$(realpath -m "${SRC:?SRC = the downloaded Qwen/Qwen4-35B-A3B folder}")
OUT=$(realpath -m "${OUT:-$HOME/models/qwen4-35b-a3b-w4}")
B=${BUILD:-build}/xenithium-bake
I=${BUILD:-build}/xenithium-inspect
[ -x "$B" ] || { echo "no $B: run build.sh first" >&2; exit 1; }
[ -f "$SRC/config.json" ] || { echo "no $SRC/config.json: is SRC the downloaded model folder?" >&2; exit 1; }
# shellcheck disable=SC1091
source scripts/oneapi-env.sh   # the bake tools need oneAPI's libdnnl.so.3

nice -n 19 "$B" ple --src "$SRC" --out "$OUT.work/ple"            # engram table: 128 BF16 shards -> int8 rows (~19.7 GiB)
nice -n 19 "$B" rtn --src "$SRC" --out "$OUT"                     # 40 layers x 256 experts, int4 g128 RTN
nice -n 19 "$B" assemble --src "$SRC" --out "$OUT" --ple "$OUT.work/ple" --act-bits 16 --natives optional
nice -n 19 "$B" pack-native --model "$OUT" --out "$OUT/native"    # two-card expert packs (else the server packs at load)
# validate the layout and print the memory budget for 2 cards at 1M context (no card needed)
"$I" "$OUT" --cards 2 --context 1048576 --kv-bytes 1
echo "baked: $OUT  (the work folder $OUT.work is not needed by the server)"
