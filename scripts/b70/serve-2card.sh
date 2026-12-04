#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# serve-2card.sh - Qwen4-35B-A3B on TWO Arc Pro B70 (tensor parallel, TP2) with the DFlash2 drafter. These are the
# settings our 2-card numbers were measured with (see the results tables in docs/b70-cookbook.md). Runs in the foreground: use a second
# terminal for requests and the bench.
#
# Usage (from the port's repo root):
#   CARDS=0,1 MODEL=$HOME/models/qwen4-35b-a3b-w4 DRAFTER=$HOME/models-src/Qwen4-35B-A3B-Dflash2 \
#     scripts/b70/serve-2card.sh [extra server flags, e.g. --api-key-file FILE]
#   CARDS      the two Level Zero device indices (check with xenithium-probe devices, docs/b70-cookbook.md step 6)  default 0,1
#   PORT       default 8000; HOST default 127.0.0.1
#   Any XEN_* setting below can be overridden from the environment, e.g. XEN_VISION=0 or XEN_EFFORT_RAISE=1.
# Ready when it logs "serving on" (about 20-30 s with the native packs from bake.sh).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
CARDS=${CARDS:-0,1}
MODEL=$(realpath -m "${MODEL:-$HOME/models/qwen4-35b-a3b-w4}")
DRAFTER=$(realpath -m "${DRAFTER:?DRAFTER = the downloaded RadixArk/Qwen4-35B-A3B-Dflash2 folder}")
[ -x build/xenithium-server ] || { echo "run from the port's repo root after build.sh" >&2; exit 1; }
[ -f "$MODEL/config.json" ] || { echo "no baked model at $MODEL (bake.sh, or set MODEL)" >&2; exit 1; }
[ -f "$DRAFTER/config.json" ] || { echo "no drafter at $DRAFTER" >&2; exit 1; }

# oneAPI runtime libraries, then the runtime the build was compiled for (never run this build on an older system runtime)
# shellcheck disable=SC1091
source scripts/oneapi-env.sh
# shellcheck disable=SC1091
source "$HERE/env-neo.sh"
export LD_LIBRARY_PATH=$PWD/build:$LD_LIBRARY_PATH

# The shipped preset (models/presets/qwen4-35b-a3b.env) names $HOME/models/qwen4-35b-a3b-w4. Write our own copy of it
# that names MODEL (start-server.sh prefers models/<id>.env over the preset of the same name; git ignores it).
{ grep -v '^XEN_MODEL=' models/presets/qwen4-35b-a3b.env; printf 'XEN_MODEL=%q\n' "$MODEL"; } > models/qwen4-35b-a3b.env

export ZE_AFFINITY_MASK=$CARDS ZE_FLAT_DEVICE_HIERARCHY=FLAT XEN_Q38_TP=2
export XEN_MODEL_ENV=qwen4-35b-a3b XEN_HOST=${HOST:-127.0.0.1} XEN_PORT=${PORT:-8000}
export XEN_KV=${XEN_KV:-int8-v4} XEN_VISION=${XEN_VISION:-1} XEN_KV_POOL_TOKENS=${XEN_KV_POOL_TOKENS:-auto} XEN_SLOTS=${XEN_SLOTS:-16}
export XEN_DRAFTER_MODEL=$DRAFTER XEN_DRAFTER_CUT=${XEN_DRAFTER_CUT:-0} XEN_QWEN38_MROPE=${XEN_QWEN38_MROPE:-1}
export XEN_EFFORT_RAISE=${XEN_EFFORT_RAISE:-0}
# XEN_OTHER_SERVER_OK=1   only if another xenithium-server already runs on OTHER cards of this machine

# --drafter-feat-tap 1 : feed the drafter the input the next layer's attention reads (docs/drafting.md)
# --step-rows 32       : with 8-16 users each stream verifies 2-3 drafts per step instead of ~1
# --decode-wire bf16   : the two cards exchange decode partial sums in bf16 (half the bytes; KL 0.0445 vs 0.0443)
exec scripts/start-server.sh --drafter-feat-tap 1 --step-rows 32 --decode-wire bf16 "$@"
