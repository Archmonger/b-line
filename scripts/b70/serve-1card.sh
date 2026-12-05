#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# serve-1card.sh - Qwen4-35B-A3B on ONE Arc Pro B70 (TP1) with the DFlash2 drafter. The settings our 1-card numbers
# were measured with (see the results tables in docs/b70-cookbook.md). Runs in the foreground: use a second terminal for requests.
#
# Usage (from the port's repo root):
#   CARD=0 MODEL=$HOME/models/qwen4-35b-a3b-w4 DRAFTER=$HOME/models-src/Qwen4-35B-A3B-Dflash2 \
#     scripts/b70/serve-1card.sh [extra server flags]
#   CARD       the Level Zero device index (check with xenithium-probe devices, docs/b70-cookbook.md step 6)  default 0
#   PORT / HOST and XEN_* overrides as in serve-2card.sh
#
# XEN_RESERVE=1.6 is REQUIRED on one card with vision on. With the default 0.25 GiB the auto KV pool, the experts and
# all graphs left 0.04 GiB free, and the first 64K-token prompt crashed the server (UR_RESULT_ERROR_OUT_OF_RESOURCES).
# With 1.6 GiB kept free: same speed, stable through the whole bench and three 192K prompts. (Or XEN_VISION=0.)
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
CARD=${CARD:-0}
MODEL=$(realpath -m "${MODEL:-$HOME/models/qwen4-35b-a3b-w4}")
DRAFTER=$(realpath -m "${DRAFTER:?DRAFTER = the downloaded RadixArk/Qwen4-35B-A3B-Dflash2 folder}")
[ -x build/xenithium-server ] || { echo "run from the port's repo root after build.sh" >&2; exit 1; }
[ -f "$MODEL/config.json" ] || { echo "no baked model at $MODEL (bake.sh, or set MODEL)" >&2; exit 1; }
[ -f "$DRAFTER/config.json" ] || { echo "no drafter at $DRAFTER" >&2; exit 1; }
# The 8-bit-experts bake (bake.sh BITS=8) does not fit one card: its experts alone take 30.1 GiB of a 31.3 GiB card
# (docs/qwen4-quant.md "Q8 experts option"). Serve it on two cards (serve-2card.sh), or the int4 bake here.
# XEN_W8_ONE_CARD=1 tries anyway (most experts then stay in host RAM and are read over PCIe every step: slow).
if grep -Eq '"xenithium_expert_format": *"w8r1"' "$MODEL/config.json" && [ "${XEN_W8_ONE_CARD:-0}" != 1 ]; then
  echo "serve-1card: $MODEL has 8-bit experts, which need two 32 GB cards: use scripts/b70/serve-2card.sh (or the int4 bake on one card)" >&2
  exit 1
fi

# shellcheck disable=SC1091
source scripts/oneapi-env.sh
# shellcheck disable=SC1091
source "$HERE/env-neo.sh"
export LD_LIBRARY_PATH=$PWD/build:$LD_LIBRARY_PATH

{ grep -v '^XEN_MODEL=' models/presets/qwen4-35b-a3b.env; printf 'XEN_MODEL=%q\n' "$MODEL"; } > models/qwen4-35b-a3b.env

export ZE_AFFINITY_MASK=$CARD ZE_FLAT_DEVICE_HIERARCHY=FLAT XEN_Q38_TP=1
export XEN_MODEL_ENV=qwen4-35b-a3b XEN_HOST=${HOST:-127.0.0.1} XEN_PORT=${PORT:-8000}
export XEN_KV=${XEN_KV:-int8-v4} XEN_VISION=${XEN_VISION:-1} XEN_KV_POOL_TOKENS=${XEN_KV_POOL_TOKENS:-auto} XEN_SLOTS=${XEN_SLOTS:-16}
export XEN_DRAFTER_MODEL=$DRAFTER XEN_DRAFTER_CUT=${XEN_DRAFTER_CUT:-0} XEN_QWEN38_MROPE=${XEN_QWEN38_MROPE:-1}
export XEN_EFFORT_RAISE=${XEN_EFFORT_RAISE:-1}   # high and unset effort think at xhigh (0 = the official template)
export XEN_THINKING_BUDGET=${XEN_THINKING_BUDGET:-8192}   # close a runaway reasoning block after 8,192 tokens (0 = off); a request's own thinking_token_budget wins
export XEN_RESERVE=${XEN_RESERVE:-1.6}
# there is no 1-card preset file; these two come from the 2-card one
export XEN_PREFILL_CHUNK=${XEN_PREFILL_CHUNK:-4096} XEN_SAMPLE_THREADS=${XEN_SAMPLE_THREADS:-8}

# same extra flags as our 1-card run (--decode-wire only changes anything with two cards)
exec scripts/start-server.sh --drafter-feat-tap 1 --step-rows 32 --decode-wire bf16 "$@"
