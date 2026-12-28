#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# serve-2card.sh - Qwen4-35B-A3B on TWO Arc Pro B70 (tensor parallel, TP2) with the DFlash2 drafter. These are the
# settings our 2-card numbers were measured with (see the results tables in docs/b70-cookbook.md; the prompt-read switches
# below came after the first tables and leave decode unchanged). Runs in the foreground: use a second terminal for
# requests and the bench.
#
# Usage (from the port's repo root):
#   CARDS=0,1 MODEL=$HOME/models/qwen4-35b-a3b-w4 DRAFTER=$HOME/models-src/Qwen4-35B-A3B-Dflash2 \
#     scripts/b70/serve-2card.sh [extra server flags, e.g. --api-key-file FILE]
#   CARDS      the two Level Zero device indices (check with xenithium-probe devices, docs/b70-cookbook.md step 6)  default 0,1
#   PORT       default 8000; HOST default 127.0.0.1
#   PROMPT_SWITCHES  1 (default) = the prompt-read switches below on; 0 = all of them off (4,096-row chunks, as before)
#   MODEL may be the 8-bit-experts bake (bake.sh BITS=8, $HOME/models/qwen4-35b-a3b-w8): the server reads the experts'
#   format from its config.json (W8A16); this script then takes the -w8 preset. About half the KV room of the int4 bake.
#   Any XEN_* setting below can be overridden from the environment, e.g. XEN_VISION=0, XEN_EFFORT_RAISE=0 or XEN_THINKING_BUDGET=0.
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

# Auto-detect 12 GB (B580/B570: e20b/e20c) or 16 GB (Pro B50: e212) cards when SMALL is not set explicitly.
if [ -z "${SMALL:-}" ]; then
  _sysfs=${BLINE_SYSFS:-/sys} _n12=0 _n16=0 _nbig=0
  for _d in "$_sysfs"/bus/pci/devices/*; do
    [ -e "$_d/vendor" ] || continue
    [ "$(cat "$_d/vendor" 2>/dev/null || true)" = 0x8086 ] || continue
    case "$(cat "$_d/class" 2>/dev/null || true)" in 0x03*) ;; *) continue ;; esac
    case "$(cat "$_d/device" 2>/dev/null || true)" in
      0xe20b|0xe20c) _n12=$((_n12 + 1)) ;;
      0xe212) _n16=$((_n16 + 1)) ;;
      0xe223|0xe222|0xe211) _nbig=$((_nbig + 1)) ;;
    esac
  done
  if [ "$_nbig" -eq 0 ] && [ "$_n12" -ge 2 ] && [ "$_n16" -eq 0 ]; then SMALL=12
  elif [ "$_nbig" -eq 0 ] && [ "$_n16" -ge 2 ] && [ "$_n12" -eq 0 ]; then SMALL=16
  fi
  unset _sysfs _n12 _n16 _nbig _d
fi

# The shipped preset (models/presets/qwen4-35b-a3b.env) names $HOME/models/qwen4-35b-a3b-w4. Write our own copy of it
# that names MODEL (start-server.sh prefers models/<id>.env over the preset of the same name; git ignores it). An
# 8-bit-experts bake (its quantization_config names xenithium_expert_format w8r1) takes qwen4-35b-a3b-w8.env.
ENV_ID=qwen4-35b-a3b
if [ -n "${SMALL:-}" ]; then
  case "$SMALL" in 12|16) ;; *) echo "serve-2card: SMALL=$SMALL: use 12 or 16" >&2; exit 1 ;; esac
  if grep -Eq '"xenithium_expert_format": *"w8r1"' "$MODEL/config.json"; then
    echo "serve-2card: SMALL=$SMALL (2x ${SMALL} GB) needs the 4-bit Qwen4 bake, not 8-bit" >&2; exit 1
  fi
  ENV_ID=qwen4-35b-a3b-small${SMALL}-tp2
  echo "serve-2card: using 2x ${SMALL} GB small-card TP2 preset ($ENV_ID: no vision, 1024-row chunk, auto hot/cold experts)" >&2
  export XEN_VISION=${XEN_VISION:-0}
  export XEN_PREFILL_CHUNK=${XEN_PREFILL_CHUNK:-1024}
  export XEN_RESERVE=${XEN_RESERVE:-0.75}
  export XEN_HOT_RANK=${XEN_HOT_RANK:-auto}
  export XEN_EXPERT_EXCHANGE=${XEN_EXPERT_EXCHANGE:-on}
  export XEN_GRAPH_ROOM_MIB=${XEN_GRAPH_ROOM_MIB:-256}
  if [ "$SMALL" = 12 ]; then
    export XEN_SLOTS=${XEN_SLOTS:-4}
    export XEN_KV_POOL_TOKENS=${XEN_KV_POOL_TOKENS:-131072}
  else
    export XEN_SLOTS=${XEN_SLOTS:-8}
    export XEN_KV_POOL_TOKENS=${XEN_KV_POOL_TOKENS:-262144}
  fi
  PROMPT_SWITCHES=${PROMPT_SWITCHES:-0}
elif grep -Eq '"xenithium_expert_format": *"w8r1"' "$MODEL/config.json"; then
  ENV_ID=qwen4-35b-a3b-w8
  echo "serve-2card: $MODEL has 8-bit experts (int8 rows, W8A16): about half the int4 bake's KV room (docs/qwen4-quant.md)" >&2
fi
[ -f "models/presets/$ENV_ID.env" ] || { echo "serve-2card: no models/presets/$ENV_ID.env in this checkout" >&2; exit 1; }
{ grep -v '^XEN_MODEL=' "models/presets/$ENV_ID.env"; printf 'XEN_MODEL=%q\n' "$MODEL"; } > "models/$ENV_ID.env"

export ZE_AFFINITY_MASK=$CARDS ZE_FLAT_DEVICE_HIERARCHY=FLAT XEN_Q38_TP=2
export XEN_MODEL_ENV=$ENV_ID XEN_HOST=${HOST:-127.0.0.1} XEN_PORT=${PORT:-8000}
export XEN_KV=${XEN_KV:-int8-v4} XEN_VISION=${XEN_VISION:-1} XEN_KV_POOL_TOKENS=${XEN_KV_POOL_TOKENS:-auto} XEN_SLOTS=${XEN_SLOTS:-16}
export XEN_DRAFTER_MODEL=$DRAFTER XEN_DRAFTER_CUT=${XEN_DRAFTER_CUT:-0} XEN_QWEN38_MROPE=${XEN_QWEN38_MROPE:-1}
export XEN_EFFORT_RAISE=${XEN_EFFORT_RAISE:-1}   # high and unset effort think at xhigh (0 = the official template)
export XEN_THINKING_BUDGET=${XEN_THINKING_BUDGET:-8192}   # close a runaway reasoning block after 8,192 tokens (0 = off); a request's own thinking_token_budget wins
# XEN_OTHER_SERVER_OK=1   only if another xenithium-server already runs on OTHER cards of this machine

# Prompt-read switches (docs/b70-cookbook.md, step 6a): two cards read prompts about a third faster, same output bits.
# They are off in the engine itself; this script turns them on. To turn one off, set it in the environment as the
# comment shows, e.g. XEN_PF_DFLASH_CTX=0 scripts/b70/serve-2card.sh. PROMPT_SWITCHES=0 turns them all off.
if [ "${PROMPT_SWITCHES:-1}" != 0 ]; then
  export XEN_PF_OWNER_TP2=${XEN_PF_OWNER_TP2:-1}              # off: =0 (the next three need it: off too)
  export XEN_PF_SEL_OWNER_TP2=${XEN_PF_SEL_OWNER_TP2:-1}      # off: =0
  export XEN_PF_OWNER_TP2_LANES=${XEN_PF_OWNER_TP2_LANES:-2}  # no cap (up to 4 lanes): =0
  export XEN_PF_ROUTE_OWNER_TP2=${XEN_PF_ROUTE_OWNER_TP2:-1}  # off: =0
  export XEN_PF_DFLASH_CTX=${XEN_PF_DFLASH_CTX:-3}            # off: =0 (1 = after the first token, 2 = window rows only)
  export XEN_PREFILL_CHUNK=${XEN_PREFILL_CHUNK:-8192}         # back to 4,096-row chunks: =4096 (a bigger KV pool, step 6a)
  export XEN_RESERVE=${XEN_RESERVE:-0.9}                      # with 4,096-row chunks: =0.25 (the default)
fi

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

# --drafter-feat-tap 1 : feed the drafter the input the next layer's attention reads (docs/drafting.md)
# --step-rows 32       : with 8-16 users each stream verifies 2-3 drafts per step instead of ~1
# --decode-wire bf16   : the two cards exchange decode partial sums in bf16 (half the bytes; KL 0.0445 vs 0.0443)
exec scripts/start-server.sh --drafter-feat-tap 1 --step-rows 32 --decode-wire bf16 "$@"
