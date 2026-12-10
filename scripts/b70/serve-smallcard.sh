#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# serve-smallcard.sh - Qwen4-35B-A3B (4-bit) on ONE 12 GB or 16 GB Arc card, or on one B70 pretending to be one
# (XEN_VRAM_CAP_GIB). EXPERIMENTAL and opt-in: no native 12 / 16 GB card has run this yet (docs/SMALLCARD.md). The idea of
# running this model on 10-16 GB cards by keeping most experts in host RAM is Xe Serve's (Apache-2.0).
# Runs in the foreground; use a second terminal for requests.
#
# Usage (from the port's repo root):
#   SMALL=12 CARD=0 MODEL=$HOME/models/qwen4-35b-a3b-w4 scripts/b70/serve-smallcard.sh [extra server flags]
#   SMALL      12 (B580 class) or 16 (Pro B50 class): picks the preset models/presets/qwen4-35b-a3b-small<SMALL>.env   [12]
#   CAP        1 = cap the card's VRAM to what the class shows (11.8 / 15.8 GiB): the test on a 32 GB B70            [0]
#              or XEN_VRAM_CAP_GIB=<GiB> yourself (docs/SMALLCARD.md has the stricter 11.2 / 15.0 values)
#   CARD       the Level Zero device index                                                                          [0]
#   MODEL      the baked 4-bit model folder                                                                [~/models/qwen4-35b-a3b-w4]
#   PORT / HOST and any XEN_* override as in serve-1card.sh (XEN_CONTEXT, XEN_RESERVE, XEN_PLE_RESIDENT=0 for a 32 GB host ...)
# Here: the DFlash 2 drafter (XEN_DRAFTER_MODEL; NODRAFT=1 turns it off). Not here: the MTP layer, vision, the 4,096-row prompt chunk.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
SMALL=${SMALL:-12}
case $SMALL in 12) CAPGIB=11.8 ;; 16) CAPGIB=15.8 ;; *) echo "serve-smallcard: SMALL=$SMALL: use 12 or 16" >&2; exit 1 ;; esac
CARD=${CARD:-0}
MODEL=$(realpath -m "${MODEL:-$HOME/models/qwen4-35b-a3b-w4}")
ENV_ID=qwen4-35b-a3b-small$SMALL
[ -x build/xenithium-server ] || { echo "run from the port's repo root after build.sh" >&2; exit 1; }
[ -f "$MODEL/config.json" ] || { echo "no baked model at $MODEL (bake.sh, or set MODEL)" >&2; exit 1; }
[ -f "models/presets/$ENV_ID.env" ] || { echo "serve-smallcard: no models/presets/$ENV_ID.env in this checkout" >&2; exit 1; }
if grep -Eq '"xenithium_expert_format": *"w8r1"' "$MODEL/config.json"; then
  echo "serve-smallcard: $MODEL is the 8-bit-experts bake: twice the expert bytes, the preset budgets the 4-bit one" >&2; exit 1
fi

# the cap (a budget on a bigger card, never on a real small one: a real card already shows its own size)
if [ "${CAP:-0}" = 1 ] && [ -z "${XEN_VRAM_CAP_GIB:-}" ]; then export XEN_VRAM_CAP_GIB=$CAPGIB; fi
if [ -n "${XEN_VRAM_CAP_GIB:-}" ]; then echo "serve-smallcard: VRAM capped to $XEN_VRAM_CAP_GIB GiB (a budget: check the real use, docs/SMALLCARD.md)" >&2
else echo "serve-smallcard: no VRAM cap: this run uses the card's own size ($SMALL GB class expected)" >&2; fi

# shellcheck disable=SC1091
source scripts/oneapi-env.sh
# shellcheck disable=SC1091
source "$HERE/env-neo.sh"
export LD_LIBRARY_PATH=$PWD/build:$LD_LIBRARY_PATH

{ grep -v '^XEN_MODEL=' "models/presets/$ENV_ID.env"; printf 'XEN_MODEL=%q\n' "$MODEL"; } > "models/$ENV_ID.env"

export ZE_AFFINITY_MASK=$CARD ZE_FLAT_DEVICE_HIERARCHY=FLAT XEN_Q38_TP=1
export XEN_MODEL_ENV=$ENV_ID XEN_HOST=${HOST:-127.0.0.1} XEN_PORT=${PORT:-8000} XEN_QWEN38_MROPE=${XEN_QWEN38_MROPE:-1}
export XEN_THINKING_BUDGET=${XEN_THINKING_BUDGET:-8192}
# A graph that does not fit evicts others: keep the room the allocator needs well above its ~100 MiB failure point
export XEN_GRAPH_ROOM_MIB=${XEN_GRAPH_ROOM_MIB:-256}

# Raise memlock limit where permitted so XEN_PLE_RESIDENT=1 can mlock the 21 GB PLE table in RAM.
ulimit -l unlimited 2>/dev/null || ulimit -l "$(ulimit -Hl)" 2>/dev/null || true

# Tier-2 KV spill (--kv-spill-dir among the flags, or XEN_KV_SPILL_DIR): a save to disk goes through the background writer,
# so a long parked session being written does not hold every running request (a synchronous save held the scheduler
# 1.4-2.3 s per 4,096-token slot on a consumer NVMe, issue #6). These are our production values since 10 Dec 2026 (mean
# hold per save 930 -> 170 ms, docs/server-env.md). The engine's own default is still the synchronous save:
# XEN_SPILL_ASYNC=0 goes back to it. The 2 GiB staging is pinned host RAM; when it is full a save waits, it never grows.
_spill_on=0
[ -z "${XEN_KV_SPILL_DIR:-}" ] || _spill_on=1
for _a in "$@"; do case $_a in --kv-spill-dir|--kv-spill-dir=*) _spill_on=1 ;; esac; done
if [ "$_spill_on" = 1 ]; then
  export XEN_SPILL_BATCH=${XEN_SPILL_BATCH:-1} XEN_SPILL_ASYNC=${XEN_SPILL_ASYNC:-1} XEN_SPILL_STAGE_MIB=${XEN_SPILL_STAGE_MIB:-2048}
fi
unset _spill_on _a

# The hot-expert ranking decides WHICH experts stay on the card. A first start has none and places them by default (an unranked
# 16 GB card read 85 / 104 tok/s for chat / code against 152 / 215 once ranked); the server records a ranking while serving, and only the NEXT
# start uses it. So a copy of the ranking recorded on our test runs (route counts only, models/hot-rank/qwen4-35b-a3b.xrc) is put in place
# when this model has none yet. XEN_HOT_RANK=<file> or XEN_HOT_RANK= (empty) skips this; an existing ranking is never touched.
if [ "${XEN_HOT_RANK:-auto}" = auto ]; then
  RANK_DIR=$PWD/.cache/experts/$(basename "${MODEL%/}"); RANK_SEED=$PWD/models/hot-rank/qwen4-35b-a3b.xrc
  if [ ! -f "$RANK_DIR/hot-rank.xrc" ] && [ -f "$RANK_SEED" ]; then
    mkdir -p "$RANK_DIR" && cp "$RANK_SEED" "$RANK_DIR/hot-rank.xrc" && echo "serve-smallcard: no hot-expert ranking for this model yet: seeded $RANK_DIR/hot-rank.xrc from models/hot-rank/ (the server keeps updating it while serving)" >&2
  fi
fi

# The drafter needs the features it was trained on (--drafter-feat-tap 1, as serve-1card.sh): without them it accepts ~nothing.
# The preset's XEN_DRAFTER=1 / XEN_DRAFTER_MODEL load it; NODRAFT=1 is the opt-out.
if [ "${NODRAFT:-0}" = 1 ]; then export XEN_DRAFTER=0 XEN_DRAFTER_MODEL=; exec scripts/start-server.sh "$@"; fi
DM=${XEN_DRAFTER_MODEL:-$HOME/models-qwen4/Qwen4-35B-A3B-Dflash2}
[ -f "${DM/#\~/$HOME}/config.json" ] || { echo "serve-smallcard: no DFlash 2 drafter at $DM (set XEN_DRAFTER_MODEL, or NODRAFT=1)" >&2; exit 1; }
exec scripts/start-server.sh --drafter-feat-tap 1 "$@"
