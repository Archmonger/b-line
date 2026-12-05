#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# install.sh - one command from a fresh Ubuntu 26.04 box with Arc Pro B70 / B65 cards to a served Qwen4-35B-A3B.
#
#   scripts/install.sh [--dry-run] [--yes] [--sudo] [--cards N] [--copies-of 1|2] [--model-dir PATH]
#                      [--models-dir PATH] [--port N] [--host ADDR] [--force] [--uninstall [--purge-models]]
#
# Seven steps, each one-line status, idempotent, resumable (a failed step is run again next time; finished ones are
# skipped). It calls the scripts in scripts/b70/ (nothing is duplicated here):
#   1 checks   2 runtime   3 build   4 model   5 bake   6 serve   7 router + smoke test
# See docs/install.md. --help lists every flag.
set -euo pipefail

REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
BLINE_HOME=${BLINE_HOME:-$HOME/.local/share/bline}

# ---- testing hooks (all optional; the defaults are the real machine) ----------------------------------------------
SCRIPTS=${BLINE_SCRIPTS:-$REPO/scripts}              # where b70/{get-neo-26.44,build,bake,serve-*}.sh come from
DATA=${BLINE_DATA:-$REPO/scripts/data}               # the sha256 manifests
SYSFS=${BLINE_SYSFS:-/sys}                           # PCI tree
OS_RELEASE=${BLINE_OS_RELEASE:-/etc/os-release}
MEMINFO=${BLINE_MEMINFO:-/proc/meminfo}

# ---- pinned sources ---------------------------------------------------------------------------------------------
QWEN_REPO=Qwen/Qwen4-35B-A3B
QWEN_REV=849378c8db0d4537b7c6731738147378729d8920
DRAFT_REPO=RadixArk/Qwen4-35B-A3B-Dflash2
DRAFT_REV=cb9d9b21871526620506c9a6fb4d3f5ffff1bdc7
ENGRAM_GIB=21          # the server copies this table into RAM at load, once per copy
RAM_MARGIN_GIB=8       # ... and wants this much more available
SLOTS=16

# ---- flags ----------------------------------------------------------------------------------------------------------
DRY=0 YES=0 SUDO_OK=0 FORCE=0 UNINSTALL=0 PURGE=0
CARDS_WANT= COPIES_OF=2 MODEL_DIR= PORT=8000 HOST=127.0.0.1
SRC_DIR=$HOME/models-src MODEL_OUT=$HOME/models/qwen4-35b-a3b-w4
WAIT_S=${BLINE_WAIT:-900}

usage() { sed -n '5,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; cat <<'EOF'

Flags:
  --dry-run          print every action, change nothing (reads the machine only)
  --yes              answer yes to downloads and disk questions (it never covers sudo; see --sudo)
  --sudo             allow the steps that need root (apt for oneAPI, card clocks) without asking each time
  --cards N          use the first N cards found (default: all, at most 8)
  --copies-of 1|2    with 3 or more cards: copies of 2 cards (default, fastest for one user) or of 1 card
                     (more total throughput). Odd counts add one 1-card copy.
  --model-dir PATH   use model files already on disk: PATH and its sub-folders are searched by content
                     (the BF16 Qwen4-35B-A3B, the baked 4-bit model, the DFlash2 drafter)
  --models-dir PATH  where downloads and the baked model go: PATH/src and PATH/qwen4-35b-a3b-w4
                     (default ~/models-src and ~/models/qwen4-35b-a3b-w4)
  --port N           the one port you use (default 8000); with several copies the copies take N+1, N+2, ...
  --host ADDR        address to listen on (default 127.0.0.1; 0.0.0.0 opens it to the network; the key is required)
  --force            run every step again, also finished ones
  --uninstall        stop the servers and remove only what this installer added; model files stay
  --purge-models     with --uninstall: also delete the model files this installer downloaded or baked
Env: BLINE_HOME (state, key, logs; default ~/.local/share/bline), NEO_DIR, ZE_LOADER_DIR, XEN_ONEAPI (as in the cookbook).
EOF
}

while [ $# -gt 0 ]; do
  case $1 in
    --dry-run) DRY=1 ;; --yes|-y) YES=1 ;; --sudo) SUDO_OK=1 ;; --force) FORCE=1 ;;
    --cards) CARDS_WANT=${2:?--cards N}; shift ;;
    --copies-of) COPIES_OF=${2:?--copies-of 1|2}; shift ;;
    --model-dir) MODEL_DIR=${2:?--model-dir PATH}; shift ;;
    --models-dir) m=${2:?--models-dir PATH}; shift; m=$(realpath -m "$m"); SRC_DIR=$m/src; MODEL_OUT=$m/qwen4-35b-a3b-w4 ;;
    --port) PORT=${2:?--port N}; shift ;;
    --host) HOST=${2:?--host ADDR}; shift ;;
    --uninstall) UNINSTALL=1 ;; --purge-models) PURGE=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "install.sh: unknown flag $1 (see --help)" >&2; exit 2 ;;
  esac
  shift
done
[[ $COPIES_OF =~ ^[12]$ ]] || { echo "install.sh: --copies-of must be 1 or 2" >&2; exit 2; }
[[ $PORT =~ ^[0-9]+$ ]] && [ "$PORT" -ge 1024 ] && [ "$PORT" -le 65000 ] || { echo "install.sh: --port must be 1024-65000" >&2; exit 2; }
[ -z "$CARDS_WANT" ] || { [[ $CARDS_WANT =~ ^[0-9]+$ ]] && [ "$CARDS_WANT" -ge 1 ] || { echo "install.sh: --cards must be a number >= 1" >&2; exit 2; }; }
[ -z "$MODEL_DIR" ] || MODEL_DIR=$(realpath -m "$MODEL_DIR")
SRC_DIR=$(realpath -m "$SRC_DIR"); MODEL_OUT=$(realpath -m "$MODEL_OUT")

export NEO_DIR=$(realpath -m "${NEO_DIR:-$HOME/neo-26.44.40734.8}")
if [ -z "${ZE_LOADER_DIR:-}" ]; then ZE_LOADER_DIR=$HOME/ze-loader-1.34.0; fi
ZE_LOADER_DIR=$(realpath -m "$ZE_LOADER_DIR")

# ---- output helpers -----------------------------------------------------------------------------------------------
if [ -t 1 ]; then B=$'\e[1m'; G=$'\e[32m'; Y=$'\e[33m'; R=$'\e[31m'; Z=$'\e[0m'; else B= G= Y= R= Z=; fi
say()  { printf '%s\n' "$*"; }
ok()   { printf '  %sok%s    %s\n' "$G" "$Z" "$*"; }
warn() { printf '  %swarn%s  %s\n' "$Y" "$Z" "$*"; }
info() { printf '        %s\n' "$*"; }
skip() { printf '  %sskip%s  %s\n' "$G" "$Z" "$*"; }
plan() { printf '  %s+%s %s\n' "$B" "$Z" "$*"; }          # an action (printed in dry-run, announced when run)
STEP=
step() { STEP=$2; printf '\n%s[%s/7] %s%s\n' "$B" "$1" "$2" "$Z"; }
die()  { printf '  %sSTOP%s  %s\n' "$R" "$Z" "$*" >&2; exit 1; }
trap 'rc=$?; if [ $rc -ne 0 ] && [ -n "$STEP" ] && [ $DRY = 0 ] && [ $UNINSTALL = 0 ]; then
  printf "\ninstall.sh stopped in step \"%s\". Fix the line marked STOP, then run the same command again: finished steps are skipped and it resumes here.\n" "$STEP" >&2; fi' EXIT

act() {  # act "what" cmd...   : dry-run prints, otherwise prints and runs
  local what=$1; shift
  if [ $DRY = 1 ]; then plan "$what"; info "$*"; return 0; fi
  plan "$what"; "$@"
}
confirm() {  # confirm "question"  (downloads, disk, RAM plan). 0 = yes
  if [ $DRY = 1 ]; then info "(would ask) $1"; return 0; fi
  if [ $YES = 1 ]; then info "$1 -> yes (--yes)"; return 0; fi
  if [ -t 0 ]; then local a; read -r -p "        $1 [y/N] " a; [[ $a == [yY]* ]]; return; fi
  info "$1 -> needs a yes: run again with --yes (no terminal here)"; return 1
}
confirm_sudo() {  # confirm_sudo "why" ; 0 = allowed
  if [ $DRY = 1 ]; then info "(would ask before sudo) $1"; return 0; fi
  if [ $SUDO_OK = 1 ]; then info "sudo: $1 (allowed by --sudo)"; return 0; fi
  if [ -t 0 ]; then local a; read -r -p "        needs root (sudo): $1. Run it? [y/N] " a; [[ $a == [yY]* ]]; return; fi
  info "needs root (sudo): $1. No terminal to ask on: run again with --sudo, or do it yourself and run this again."; return 1
}

# ---- state ----------------------------------------------------------------------------------------------------------
STATE=$BLINE_HOME/state ADDED=$BLINE_HOME/added.list CONF=$BLINE_HOME/paths.conf
done_step() { [ $FORCE = 0 ] && [ -f "$STATE" ] && grep -qx "done:$1" "$STATE"; }
mark_done() { [ $DRY = 1 ] && return 0; mkdir -p "$BLINE_HOME"; grep -qx "done:$1" "$STATE" 2>/dev/null || echo "done:$1" >> "$STATE"; }
added() {  # added TYPE PATH   (only things this installer created)
  [ $DRY = 1 ] && return 0; mkdir -p "$BLINE_HOME"
  grep -qxF "$1	$2" "$ADDED" 2>/dev/null || printf '%s\t%s\n' "$1" "$2" >> "$ADDED"
}
conf_set() { [ $DRY = 1 ] && return 0; mkdir -p "$BLINE_HOME"; touch "$CONF"; { grep -v "^$1=" "$CONF" || true; printf '%s=%q\n' "$1" "$2"; } > "$CONF.new"; mv "$CONF.new" "$CONF"; }
BF16_DIR= BAKED_DIR= DRAFTER_DIR=
# shellcheck disable=SC1090
[ -f "$CONF" ] && . "$CONF"

# ---- small readers ------------------------------------------------------------------------------------------------
rd() { local v; v=$(cat "$1" 2>/dev/null) || v=; printf '%s' "${v:-$2}"; }
meminfo_gib() { awk -v k="$1" '$1==k":" {printf "%d", $2/1048576}' "$MEMINFO"; }
free_gib() {  # free GiB on the file system that holds (or would hold) $1
  if [ -n "${BLINE_FAKE_DISK_GB:-}" ]; then echo "$BLINE_FAKE_DISK_GB"; return; fi
  local p=$1; while [ ! -e "$p" ] && [ "$p" != / ]; do p=$(dirname "$p"); done
  df -Pk "$p" | awk 'NR==2 {printf "%d", $4/1048576}'
}
port_busy() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }
sys_has_lib() {
  if [ -n "${BLINE_FAKE_LIBS+x}" ]; then case " $BLINE_FAKE_LIBS " in *" $1 "*) return 0 ;; *) return 1 ;; esac; fi
  ldconfig -p 2>/dev/null | grep -q "$1"
}
hf_tool() { if command -v hf >/dev/null 2>&1; then echo hf; elif command -v huggingface-cli >/dev/null 2>&1; then echo huggingface-cli; fi; }

# ---- what is a model folder? (by content, not by name) ----------------------------------------------------------
classify() {  # prints: bf16 | baked | drafter | partial-<kind> | other-quant | none
  python3 -I - "$1" <<'PY'
import json, os, sys
d = sys.argv[1]
def big(p, n=1000):
    try: return os.path.getsize(p) > n
    except OSError: return False
try: c = json.load(open(os.path.join(d, "config.json")))
except Exception: print("none"); sys.exit()
arch = " ".join(c.get("architectures") or [])
if "DFlash" in arch:
    print("drafter" if big(os.path.join(d, "model.safetensors"), 10_000_000) else "partial-drafter"); sys.exit()
if "Qwen4Moe" not in arch: print("none"); sys.exit()
q = c.get("quantization_config") or (c.get("text_config") or {}).get("quantization_config") or {}
idx = os.path.join(d, "model.safetensors.index.json")
try: files = sorted(set(json.load(open(idx))["weight_map"].values()))
except Exception: files = None
if files is None:
    print("partial-baked" if q else "partial-bf16"); sys.exit()
bad = [f for f in files if not big(os.path.join(d, f))]
if q:
    if q.get("quant_method") != "auto-round": print("other-quant"); sys.exit()
    print("partial-baked" if bad else "baked")
else:
    print("partial-bf16" if bad else "bf16")
PY
}
scan_dir() {  # scan_dir PATH : fills BF16_DIR / BAKED_DIR / DRAFTER_DIR with the first folders of each kind
  [ -d "$1" ] || return 0
  local cfg d k
  while IFS= read -r cfg; do
    d=$(dirname "$cfg"); k=$(classify "$d")
    case $k in
      bf16)    [ -n "$BF16_DIR" ]    || BF16_DIR=$d ;;
      baked)   [ -n "$BAKED_DIR" ]   || BAKED_DIR=$d ;;
      drafter) [ -n "$DRAFTER_DIR" ] || DRAFTER_DIR=$d ;;
      partial-*) info "found $d: looks like a $k, not all files are there; not used" ;;
      other-quant) info "found $d: a quantized Qwen4 that is not this port's baked format; not used" ;;
    esac
  done < <(find "$1" -maxdepth 3 -name config.json 2>/dev/null | sort)
}
valid_kind() { [ -n "$2" ] && [ "$(classify "$2")" = "$1" ]; }

# ---- layout ---------------------------------------------------------------------------------------------------------
CARD_ADDR=() CARD_DEV=() CARD_NAME=() CARD_WIDTH=() CARD_DRV=() SMALL_CARDS=0 OTHER_INTEL=0
detect_cards() {
  local d v dev cls name
  for d in "$SYSFS"/bus/pci/devices/*; do
    [ -e "$d/vendor" ] || continue
    v=$(rd "$d/vendor" ""); [ "$v" = 0x8086 ] || continue
    cls=$(rd "$d/class" ""); case $cls in 0x03*) ;; *) continue ;; esac
    dev=$(rd "$d/device" ""); dev=${dev#0x}
    case $dev in
      e223) name="Arc Pro B70 (32 GB)" ;;
      e222) name="Arc Pro B65 (32 GB)" ;;
      e211) SMALL_CARDS=$((SMALL_CARDS+1)); continue ;;
      *) OTHER_INTEL=$((OTHER_INTEL+1)); continue ;;
    esac
    CARD_ADDR+=("$(basename "$d")"); CARD_DEV+=("$dev"); CARD_NAME+=("$name")
    # The slot link is the one at the host's root port. The card itself often reports x1 2.5 GT/s (an internal link
    # behind the card's own PCIe switch), which says nothing about the slot.
    real=$(readlink -f "$d" 2>/dev/null || echo "$d"); rpd=$d
    if [[ $real =~ ^(.*/pci[0-9a-f]{4}:[0-9a-f]{2})/([^/]+) ]]; then rpd=${BASH_REMATCH[1]}/${BASH_REMATCH[2]}; fi
    CARD_WIDTH+=("$(rd "$rpd/current_link_width" ?)/$(rd "$rpd/max_link_width" ?) $(rd "$rpd/current_link_speed" ?)")
    CARD_DRV+=("$( [ -L "$d/driver" ] && basename "$(readlink "$d/driver")" || echo none )")
  done
}

LAY_NAME=() LAY_CARDS=() LAY_PORT=() ROUTER_PORT= USE_CARDS=0
compute_layout() {  # from USE_CARDS, COPIES_OF, PORT, and the RAM limit in MAX_COPIES
  local n=$USE_CARDS i=0 lists=() c
  if [ "$COPIES_OF" = 1 ]; then while [ $i -lt $n ]; do lists+=("$i"); i=$((i+1)); done
  else
    while [ $((i+1)) -lt $n ]; do lists+=("$i,$((i+1))"); i=$((i+2)); done
    [ $i -lt $n ] && lists+=("$i")
  fi
  WANT_COPIES=${#lists[@]}
  if [ -n "${MAX_COPIES:-}" ] && [ "${#lists[@]}" -gt "$MAX_COPIES" ]; then lists=("${lists[@]:0:$MAX_COPIES}"); fi
  LAY_NAME=() LAY_CARDS=() LAY_PORT=() ROUTER_PORT=
  if [ "${#lists[@]}" = 1 ]; then LAY_NAME=(copy1); LAY_CARDS=("${lists[0]}"); LAY_PORT=("$PORT")
  else
    ROUTER_PORT=$PORT i=0
    for c in "${lists[@]}"; do i=$((i+1)); LAY_NAME+=("copy$i"); LAY_CARDS+=("$c"); LAY_PORT+=("$((PORT+i))"); done
  fi
}
layout_summary() {
  local i t2=0 t1=0
  for i in "${!LAY_NAME[@]}"; do
    case ${LAY_CARDS[$i]} in *,*) t2=$((t2+1)) ;; *) t1=$((t1+1)) ;; esac
    info "${LAY_NAME[$i]}: card(s) ${LAY_CARDS[$i]}  port ${LAY_PORT[$i]}  log $BLINE_HOME/logs/${LAY_NAME[$i]}.log  KV spill $BLINE_HOME/spill/${LAY_NAME[$i]}"
  done
  [ -z "$ROUTER_PORT" ] || info "router: port $ROUTER_PORT (the one you use) -> least-busy copy, same conversation to the same copy"
  if [ -z "$ROUTER_PORT" ]; then
    if [ $t2 = 1 ]; then info "speed (measured, 2 cards): 1 user 443 tok/s; 16 users together 1,122 tok/s"
    else info "speed (measured, 1 card): 1 user 334 tok/s; 16 users together 773 tok/s"; fi
  else
    info "speed: one user stays 443 tok/s on a 2-card copy and about 334 on a 1-card copy (measured on single copies)."
    info "all users together, ESTIMATE ONLY, not measured on this layout: about $((t2*1122 + t1*773)) tok/s at 16 users per copy"
    info "(per copy measured: 1,122 for 2 cards, 773 for 1 card; the router and the copies sharing one host are not measured)"
  fi
}

# =====================================================================================================================
uninstall() {
  say "${B}B-Line uninstall$([ $DRY = 1 ] && echo ' (dry run)')${Z}"
  if [ -x "$REPO/scripts/bline-ctl.sh" ] && [ -f "$BLINE_HOME/layout" ]; then
    act "stop the servers" env BLINE_HOME="$BLINE_HOME" "$REPO/scripts/bline-ctl.sh" stop || true
  fi
  if [ ! -f "$ADDED" ]; then info "nothing recorded as added ($ADDED missing)"; fi
  local t p
  if [ -f "$ADDED" ]; then
    while IFS=$'\t' read -r t p; do
      [ -n "$p" ] || continue
      case $p in /|"$HOME"|"$HOME"/|"") info "refusing to remove $p"; continue ;; /*) ;; *) continue ;; esac
      case $t in
        model)
          if [ $PURGE = 1 ]; then
            if [ -e "$p" ]; then act "delete model files $p (--purge-models)" rm -rf -- "$p"; fi
          else info "keep model files $p (add --purge-models to delete)"; fi ;;
        dir|file)
          if [ -e "$p" ] || [ -L "$p" ]; then act "remove $p" rm -rf -- "$p"; fi ;;
        pipx) if command -v pipx >/dev/null 2>&1; then act "remove the hf tool" pipx uninstall huggingface_hub || true; fi ;;
        clocks) ;;
      esac
    done < "$ADDED"
  fi
  if [ -f "$BLINE_HOME/clocks.saved" ]; then
    if confirm_sudo "put the card minimum clocks back to the values saved before"; then
      while read -r f v; do act "restore $f" sudo sh -c "echo $v > $f" || true; done < "$BLINE_HOME/clocks.saved"
    fi
  fi
  local x
  for x in state added.list paths.conf layout api-key run logs spill clocks.saved hdr; do
    [ -e "$BLINE_HOME/$x" ] && act "remove $BLINE_HOME/$x" rm -rf -- "${BLINE_HOME:?}/$x"
  done
  [ $DRY = 1 ] || rmdir "$BLINE_HOME" 2>/dev/null || true
  info "not removed: apt packages (oneAPI, drivers) if you installed them, and your model files unless --purge-models."
  info "to remove the oneAPI packages: sudo apt remove 'intel-oneapi-*' (only if nothing else on this machine uses them)"
  exit 0
}
[ $UNINSTALL = 1 ] && uninstall

say "${B}B-Line install$([ $DRY = 1 ] && echo ' (dry run: nothing is changed)')${Z}   built on Niluthon's Xenithium; drafter by RadixArk"

# ---- 1 checks ---------------------------------------------------------------------------------------------------
MODE=host MAX_COPIES=
step 1 "checks"
# OS
. "$OS_RELEASE" 2>/dev/null || true
if [ "${ID:-}" = ubuntu ] && [ "${VERSION_ID:-}" = 26.04 ]; then ok "OS: Ubuntu 26.04"
else warn "OS: ${PRETTY_NAME:-unknown}. B-Line is built and tested on Ubuntu 26.04; other systems may work but nobody has checked."; fi
for t in curl sha256sum python3 find awk; do command -v "$t" >/dev/null 2>&1 || die "$t is missing: install it (sudo apt install curl coreutils python3 findutils gawk) and run again."; done
# kernel
KERNEL=${BLINE_KERNEL:-$(uname -r)}
kmaj=${KERNEL%%.*}; krest=${KERNEL#*.}; kmin=${krest%%[^0-9]*}
if [ "$kmaj" -ge 7 ] 2>/dev/null; then ok "kernel $KERNEL"
else die "kernel $KERNEL is too old: the B70 needs the xe driver of Linux 7.0 or newer (Ubuntu 26.04 ships 7.0). Update the kernel and run again."; fi
# cards
detect_cards
NC=${#CARD_ADDR[@]}
if [ "$NC" = 0 ]; then
  [ "$SMALL_CARDS" = 0 ] || info "$SMALL_CARDS Arc Pro B60 (24 GB) found: this model needs the 32 GB cards, they are not used."
  die "no Arc Pro B70 / B65 (32 GB) card found. Check that the card is seated and powered, and that the kernel's xe driver is loaded (lspci | grep -i e223)."
fi
ok "cards: $NC found"
for i in "${!CARD_ADDR[@]}"; do
  cw=${CARD_WIDTH[$i]%%/*}; rest=${CARD_WIDTH[$i]#*/}; mw=${rest%% *}; sp=${rest#* }
  info "card $i: ${CARD_NAME[$i]}  at ${CARD_ADDR[$i]}  slot link x$cw (up to x$mw, $sp)  driver ${CARD_DRV[$i]}"
done
[ "$SMALL_CARDS" = 0 ] || info "also found $SMALL_CARDS Arc Pro B60 (24 GB): not used (the model needs 32 GB cards)."
[ "$OTHER_INTEL" = 0 ] || info "also found $OTHER_INTEL other Intel graphics device(s) (for example the CPU's): not used."
for i in "${!CARD_ADDR[@]}"; do
  [ "${CARD_DRV[$i]}" = xe ] || { warn "card $i is not bound to the xe driver (it shows: ${CARD_DRV[$i]}). Without xe the card does not appear as a compute device."; break; }
done
for i in "${!CARD_WIDTH[@]}"; do
  w=${CARD_WIDTH[$i]%%/*}; mw=${CARD_WIDTH[$i]#*/}; mw=${mw%% *}
  if [[ $w =~ ^[0-9]+$ ]] && [ "$w" -lt 8 ]; then
    warn "card $i runs at x$w. Loading the model is slower, and on 2-card copies the card-to-card traffic is too. Another slot may be better."
  elif [[ $w =~ ^[0-9]+$ && $mw =~ ^[0-9]+$ ]] && [ "$w" -lt "$mw" ]; then
    info "card $i: link x$w of x$mw right now (cards lower the link when idle; fine)."
  fi
done
# how many cards to use
USE_CARDS=$NC
if [ -n "$CARDS_WANT" ]; then
  [ "$CARDS_WANT" -le "$NC" ] || die "--cards $CARDS_WANT asked for, only $NC found."
  USE_CARDS=$CARDS_WANT
elif [ "$NC" -gt 8 ]; then
  USE_CARDS=8; warn "$NC cards found; using the first 8 (the layout is only thought through up to 8). Use --cards N to use more; not measured."
fi
[ "$USE_CARDS" -le 16 ] || die "--cards up to 16 only."
# RAM
RAM_TOT=$(meminfo_gib MemTotal); RAM_AV=$(meminfo_gib MemAvailable)
[ -z "${BLINE_FAKE_RAM_GB:-}" ] || { RAM_TOT=$BLINE_FAKE_RAM_GB; RAM_AV=$BLINE_FAKE_RAM_GB; }
if [ -f "$BLINE_HOME/run/supervisor.pid" ] && kill -0 "$(cat "$BLINE_HOME/run/supervisor.pid" 2>/dev/null)" 2>/dev/null; then RAM_AV=$RAM_TOT; fi
MAX_COPIES=$(( (RAM_AV - RAM_MARGIN_GIB) / ENGRAM_GIB ))
if [ "$MAX_COPIES" -lt 1 ]; then
  die "RAM: $RAM_AV GiB available. One server copy copies a ${ENGRAM_GIB} GB table into RAM and wants ${RAM_MARGIN_GIB} GiB more, so it needs at least $((ENGRAM_GIB+RAM_MARGIN_GIB)) GiB free. Close programs or add memory."
fi
ok "RAM: $RAM_TOT GiB ($RAM_AV available): room for $MAX_COPIES server copies (each holds a ${ENGRAM_GIB} GB table in RAM, plus ${RAM_MARGIN_GIB} GiB spare)"
# docker / host
if command -v docker >/dev/null 2>&1 || command -v podman >/dev/null 2>&1; then
  # shellcheck disable=SC1091
  . "$REPO/scripts/container-check.sh"
  hits=$(xen_gpu_containers 2>/dev/null || true)
  if [ -n "$hits" ]; then warn "containers that can reach the cards are running ($hits). The server refuses to start next to them; stop them, or set XEN_OTHER_CONTAINERS_OK=1 if they do not use the cards."; fi
  ok "mode: host (Docker or Podman is here, but this installer builds and serves on the host; for Docker see the README)"
else ok "mode: host (no Docker; the installer builds and serves on the host)"; fi
render_ok() { local f; for f in /dev/dri/renderD*; do [ -r "$f" ] && [ -w "$f" ] && return 0; done; return 1; }
if [ -z "${BLINE_SYSFS:-}" ]; then
  if ! render_ok; then
    warn "you cannot open /dev/dri/renderD*: add yourself to the render group (sudo usermod -aG render,video \$USER), log out and in, then run again."
  fi
fi
# models on disk? (read only), then disk space
scan_dir "${MODEL_DIR:-/nonexistent}"
valid_kind bf16 "$BF16_DIR" || BF16_DIR=; valid_kind baked "$BAKED_DIR" || BAKED_DIR=; valid_kind drafter "$DRAFTER_DIR" || DRAFTER_DIR=
if [ -z "$MODEL_DIR" ]; then scan_dir "$SRC_DIR"; scan_dir "$MODEL_OUT"; fi
[ -z "$BAKED_DIR" ] && [ -f "$MODEL_OUT/.bline-baked" ] && valid_kind baked "$MODEL_OUT" && BAKED_DIR=$MODEL_OUT
fs_of() { local p=$1; while [ ! -e "$p" ] && [ "$p" != / ]; do p=$(dirname "$p"); done; stat -c %d "$p" 2>/dev/null || echo 0; }
d_src=0; [ -n "$BF16_DIR" ] || [ -n "$BAKED_DIR" ] || d_src=108   # the BF16 download goes to SRC_DIR
d_out=0; [ -n "$BAKED_DIR" ] || d_out=80                          # the bake (58 output + 21 work) goes to MODEL_OUT
[ -n "$DRAFTER_DIR" ] || d_src=$((d_src+1))
disk_src=$(free_gib "$SRC_DIR"); disk_out=$(free_gib "$MODEL_OUT")
if [ $((d_src+d_out)) -le 1 ]; then ok "disk: nothing big to download or bake ($disk_out GiB free)"
else
  if [ "$(fs_of "$SRC_DIR")" = "$(fs_of "$MODEL_OUT")" ]; then
    [ "$disk_src" -ge $((d_src+d_out+5)) ] || die "disk: about $((d_src+d_out)) GiB are needed (BF16 source $d_src GiB, baking $d_out GiB) and $disk_src GiB are free at $SRC_DIR. Free space, point --models-dir at a bigger disk, or use --model-dir for files you already have."
  else
    [ "$disk_src" -ge $((d_src+5)) ] || die "disk: $d_src GiB are needed for the download at $SRC_DIR and $disk_src GiB are free. Free space or use --models-dir."
    [ "$disk_out" -ge $((d_out+5)) ] || die "disk: $d_out GiB are needed for the baked model at $MODEL_OUT and $disk_out GiB are free. Free space or use --models-dir."
  fi
  ok "disk: enough room (need about $d_src GiB for downloads and $d_out GiB for baking; $disk_src / $disk_out GiB free)"
fi
if [ -n "$BAKED_DIR" ]; then ok "model: baked 4-bit model found: $BAKED_DIR"
elif [ -n "$BF16_DIR" ]; then ok "model: BF16 source found: $BF16_DIR (will be baked, about 4 minutes)"
else info "model: none on disk: will download $QWEN_REPO (about 106 GB), then bake"; fi
if [ -n "$DRAFTER_DIR" ]; then ok "drafter: found $DRAFTER_DIR"; else info "drafter: not on disk: will download $DRAFT_REPO (about 0.8 GB)"; fi
# the layout
compute_layout
NCOP=${#LAY_NAME[@]}
if [ "$NCOP" -lt "$WANT_COPIES" ]; then
  warn "RAM allows only $MAX_COPIES copies, so the last cards stay unused. More RAM lets them all run."
fi
say "  plan: $USE_CARDS card(s) -> $NCOP cop$([ "$NCOP" = 1 ] && echo y || echo ies)$([ "$NCOP" -gt 1 ] && echo ", plus one router")"
layout_summary
[ "$COPIES_OF" = 1 ] || [ "$USE_CARDS" -lt 3 ] || info "one-card copies instead (--copies-of 1) give more users in total but each user is slower"
if [ "$NCOP" = 1 ]; then port_list=$PORT; else port_list=$PORT..$((PORT+NCOP)); fi
if ! { [ -f "$BLINE_HOME/run/supervisor.pid" ] && kill -0 "$(cat "$BLINE_HOME/run/supervisor.pid" 2>/dev/null)" 2>/dev/null; }; then
  p=$PORT; last=$((PORT+ (NCOP>1 ? NCOP : 0)))
  while [ "$p" -le "$last" ]; do port_busy "$p" && die "port $p is already in use. Pick another with --port."; p=$((p+1)); done
fi
ok "ports free: $port_list"
mark_done checks

# ---- 2 runtime --------------------------------------------------------------------------------------------------
step 2 "runtime (Intel GPU driver 26.44, Level Zero loader, oneAPI 2026.2)"
neo_ok() { [ -e "$NEO_DIR/root/usr/lib/x86_64-linux-gnu/libze_intel_gpu.so.1" ] && [ -x "$NEO_DIR/root/usr/bin/ocloc-26.44.1" ]; }
if neo_ok && ! { [ $FORCE = 1 ] && [ $DRY = 0 ]; }; then skip "driver already unpacked in $NEO_DIR"
else
  info "The cards need Intel's compute-runtime 26.44.40734.8 with IGC 2.43.9 and gmmlib 22.10.2. Ubuntu's own driver gives wrong"
  info "answers on this model. The installer downloads 6 .deb files from Intel's GitHub releases (about 100 MB), checks their sha256"
  info "and unpacks them into $NEO_DIR. Nothing is installed system-wide, no sudo."
  command -v dpkg-deb >/dev/null 2>&1 || { [ $DRY = 1 ] && warn "dpkg-deb is missing (needed to unpack the .deb files; Debian or Ubuntu has it)." || die "dpkg-deb is missing. The driver step unpacks Intel's .deb files with it (Debian or Ubuntu)."; }
  confirm "Download and unpack the Intel driver files?" || die "download not confirmed."
  existed=0; [ -e "$NEO_DIR" ] && existed=1
  act "get the driver" env NEO_DIR="$NEO_DIR" "$SCRIPTS/b70/get-neo-26.44.sh"
  [ $existed = 1 ] || added dir "$NEO_DIR"
fi
if [ -e "$ZE_LOADER_DIR/lib/libze_loader.so.1" ]; then skip "Level Zero loader in $ZE_LOADER_DIR"
elif sys_has_lib libze_loader.so.1; then skip "Level Zero loader: the system one (libze1) is installed. We measured with 1.34.0; a different version is untested."
else
  info "The Level Zero loader (the layer the program talks to the card through) is not installed. The installer builds Intel's v1.34.0"
  info "from source into $ZE_LOADER_DIR (about 2 minutes, no sudo; needs git, cmake, ninja and a C++ compiler)."
  for t in git cmake ninja g++; do
    command -v "$t" >/dev/null 2>&1 || {
      info "$t is missing."
      if confirm_sudo "sudo apt install -y git cmake ninja-build build-essential (compile tools for the loader and the engine)"; then
        act "install build tools" sudo apt-get install -y git cmake ninja-build build-essential
      else die "install git cmake ninja-build build-essential, then run again."; fi
      break
    }
  done
  confirm "Download and build the Level Zero loader?" || die "not confirmed."
  existed=0; [ -e "$ZE_LOADER_DIR" ] && existed=1
  act "build the loader" env ZE_LOADER_DIR="$ZE_LOADER_DIR" "$SCRIPTS/b70/build-ze-loader.sh"
  if [ $existed = 0 ]; then added dir "$ZE_LOADER_DIR"; added dir "$ZE_LOADER_DIR.src"; fi
fi
oneapi_find() { ( set +eu; . "$REPO/scripts/oneapi-env.sh" >/dev/null 2>&1; command -v icpx >/dev/null 2>&1 && icpx --version 2>/dev/null | head -1 ) 2>/dev/null || true; }
ICPX=$(oneapi_find)
if [ -n "$ICPX" ] && [[ $ICPX == *2026.2* ]]; then ok "oneAPI 2026.2 found ($ICPX)"
else
  if [ -n "$ICPX" ]; then warn "found a different oneAPI compiler: $ICPX. B-Line needs 2026.2."; else info "oneAPI 2026.2 (Intel's compiler and oneDNN) was not found."; fi
  info "How to get it (Intel's official apt repository, needs root):"
  info "  1. add Intel's key and source (the key is in docker/keys/oneapi.pub; scripts/install-deps.sh checks its sha256)"
  info "     deb [signed-by=/usr/share/keyrings/oneapi-archive-keyring.gpg] https://apt.repos.intel.com/oneapi all main"
  info "  2. sudo apt install intel-oneapi-compiler-dpcpp-cpp-2026.2 intel-oneapi-dnnl-devel-2026.1"
  info "scripts/install-deps.sh does both (and also installs Intel's 26.35 GPU packages system-wide; we use the unpacked 26.44 ones)."
  info "Already installed elsewhere? export XEN_ONEAPI=<its 2026.2 folder> (or ONEAPI_ROOT) and run again."
  if confirm_sudo "run scripts/install-deps.sh: it adds Intel's apt sources and installs oneAPI 2026.2, build tools and GPU packages"; then
    act "install oneAPI and build tools" sudo "$REPO/scripts/install-deps.sh"
    ICPX=$(oneapi_find)
    [ $DRY = 1 ] || { [[ $ICPX == *2026.2* ]] || die "oneAPI 2026.2 still not found after install-deps.sh."; }
  else die "install oneAPI 2026.2 as described above, then run again."; fi
fi
mark_done runtime

# ---- 3 build ----------------------------------------------------------------------------------------------------
step 3 "build (compile the server, run the host tests)"
export BUILD=${BUILD:-build}
case $BUILD in /*) BD=$BUILD ;; *) BD=$REPO/$BUILD ;; esac
LOADER_ENV=(env); [ ! -e "$ZE_LOADER_DIR/lib/libze_loader.so.1" ] || LOADER_ENV=(env "ZE_LOADER_DIR=$ZE_LOADER_DIR")
if done_step build && [ -x "$BD/xenithium-server" ]; then skip "already built: $BD/xenithium-server"
else
  info "Compiles the server with oneAPI (about 10-20 minutes the first time) and runs the CPU-only tests."
  info "Known: the test thinking-budget-host fails 4 checks (also on the base), launch-host can fail on a fresh tree."
  existed=0; [ -e "$BD" ] && existed=1
  if [ $DRY = 1 ]; then plan "build"; info "(cd $REPO && NEO_DIR=$NEO_DIR ${LOADER_ENV[*]:1} $SCRIPTS/b70/build.sh --test) > $BLINE_HOME/logs/build.log"
  else
    mkdir -p "$BLINE_HOME/logs"; plan "build (log: $BLINE_HOME/logs/build.log)"
    ( cd "$REPO" && "${LOADER_ENV[@]}" "$SCRIPTS/b70/build.sh" --test ) > "$BLINE_HOME/logs/build.log" 2>&1 \
      || { tail -n 25 "$BLINE_HOME/logs/build.log" >&2; die "the build failed (last lines above; full log $BLINE_HOME/logs/build.log)."; }
    [ -x "$BD/xenithium-server" ] || die "the build finished but $BD/xenithium-server is missing."
    grep -E "tests passed|tests failed" "$BLINE_HOME/logs/build.log" | tail -n 1 | sed 's/^/        tests: /' || true
    [ $existed = 1 ] || added dir "$BD"
  fi
fi
mark_done build

# ---- 4 model ----------------------------------------------------------------------------------------------------
step 4 "model and drafter"
verify_sums() {  # verify_sums DIR MANIFEST NAME
  [ -f "$2" ] || { warn "no checksum list $2"; return 0; }
  if [ $DRY = 1 ]; then plan "check sha256 of $3 files against $(basename "$2")"; return 0; fi
  info "checking sha256 of $3 (reads every file once; a few minutes for the 106 GB)"
  ( cd "$1" && sha256sum --quiet -c "$2" ) || return 1
}
if [ -n "$BAKED_DIR" ]; then skip "baked model on disk: $BAKED_DIR (no BF16 source needed)"
elif [ -n "$BF16_DIR" ]; then
  skip "BF16 source on disk: $BF16_DIR"
  if [ -n "$MODEL_DIR" ] && ! verify_sums "$BF16_DIR" "$DATA/qwen4-35b-a3b.sha256" "your Qwen4-35B-A3B files"; then
    warn "these files differ from revision ${QWEN_REV:0:12}, the one we measured. They may be another revision or damaged. Continuing."
  fi
else
  info "Downloads $QWEN_REPO at revision ${QWEN_REV:0:12} (about 106 GB, resumable) to $SRC_DIR/Qwen4-35B-A3B."
  HF=$(hf_tool)
  if [ -z "$HF" ]; then
    info "The Hugging Face command (hf) is not installed. It comes with: pipx install huggingface_hub (no sudo; needs pipx)."
    if command -v pipx >/dev/null 2>&1; then
      confirm "Install the hf tool with pipx?" || die "install hf (pipx install huggingface_hub; pipx ensurepath) and run again."
      act "install hf" pipx install huggingface_hub
      [ $DRY = 1 ] || { added pipx huggingface_hub; export PATH="$HOME/.local/bin:$PATH"; HF=$(hf_tool); [ -n "$HF" ] || die "hf not on PATH after install: run 'pipx ensurepath', open a new shell and run again."; }
      HF=hf
    elif [ $DRY = 1 ]; then info "(would stop here: pipx is missing; sudo apt install pipx, then pipx install huggingface_hub)"
    else die "pipx is missing: sudo apt install pipx, then pipx install huggingface_hub, then run again (or use --model-dir for files you already have)."; fi
  fi
  confirm "Download $QWEN_REPO (about 106 GB)?" || die "download not confirmed."
  existed=0; [ -e "$SRC_DIR/Qwen4-35B-A3B" ] && existed=1
  act "download Qwen4-35B-A3B (resumes where it stopped)" "${HF:-hf}" download "$QWEN_REPO" --revision "$QWEN_REV" --local-dir "$SRC_DIR/Qwen4-35B-A3B"
  [ $existed = 1 ] || added model "$SRC_DIR/Qwen4-35B-A3B"
  verify_sums "$SRC_DIR/Qwen4-35B-A3B" "$DATA/qwen4-35b-a3b.sha256" "Qwen4-35B-A3B" || die "a file does not match its sha256. Delete the named file in $SRC_DIR/Qwen4-35B-A3B and run again: the download resumes and fetches it anew."
  BF16_DIR=$SRC_DIR/Qwen4-35B-A3B
  [ $DRY = 1 ] || { valid_kind bf16 "$BF16_DIR" || die "the download is not a complete Qwen4 folder (config.json and every shard of the index)."; }
fi
if [ -n "$DRAFTER_DIR" ]; then skip "drafter on disk: $DRAFTER_DIR"
else
  info "The DFlash2 drafter ($DRAFT_REPO, revision ${DRAFT_REV:0:12}, 0.8 GB) belongs to RadixArk. Its page publishes no licence;"
  info "it is downloaded from their page to your disk, not re-hosted by us. Read docs/drafting.md before sharing it."
  HF=$(hf_tool)
  [ -n "$HF" ] || [ $DRY = 1 ] || die "hf is missing (pipx install huggingface_hub)."
  confirm "Download the drafter (0.8 GB) from huggingface.co/$DRAFT_REPO?" || die "download not confirmed."
  existed=0; [ -e "$SRC_DIR/Qwen4-35B-A3B-Dflash2" ] && existed=1
  act "download the drafter" "${HF:-hf}" download "$DRAFT_REPO" --revision "$DRAFT_REV" --local-dir "$SRC_DIR/Qwen4-35B-A3B-Dflash2"
  [ $existed = 1 ] || added model "$SRC_DIR/Qwen4-35B-A3B-Dflash2"
  verify_sums "$SRC_DIR/Qwen4-35B-A3B-Dflash2" "$DATA/qwen4-35b-a3b-dflash2.sha256" "the drafter" || die "the drafter does not match its sha256: delete $SRC_DIR/Qwen4-35B-A3B-Dflash2/model.safetensors and run again."
  DRAFTER_DIR=$SRC_DIR/Qwen4-35B-A3B-Dflash2
  [ $DRY = 1 ] || { valid_kind drafter "$DRAFTER_DIR" || die "the drafter download is not complete."; }
fi
conf_set BF16_DIR "$BF16_DIR"; conf_set DRAFTER_DIR "$DRAFTER_DIR"
mark_done model

# ---- 5 bake -----------------------------------------------------------------------------------------------------
step 5 "bake (make the 4-bit model, CPU only)"
if [ -n "$BAKED_DIR" ]; then skip "baked model ready: $BAKED_DIR"
else
  info "Turns the BF16 weights into the 4-bit model the server loads (about 4 minutes, CPU only, about 80 GB of disk)."
  existed=0; [ -e "$MODEL_OUT" ] && existed=1; existed_w=0; [ -e "$MODEL_OUT.work" ] && existed_w=1
  if [ $DRY = 1 ]; then plan "bake"; info "(cd $REPO && SRC=${BF16_DIR:-$SRC_DIR/Qwen4-35B-A3B} OUT=$MODEL_OUT $SCRIPTS/b70/bake.sh)"
  else
    mkdir -p "$BLINE_HOME/logs"; plan "bake (log: $BLINE_HOME/logs/bake.log)"
    ( cd "$REPO" && NEO_DIR="$NEO_DIR" SRC="$BF16_DIR" OUT="$MODEL_OUT" "$SCRIPTS/b70/bake.sh" ) > "$BLINE_HOME/logs/bake.log" 2>&1 \
      || { tail -n 20 "$BLINE_HOME/logs/bake.log" >&2; die "baking failed (last lines above; log $BLINE_HOME/logs/bake.log)."; }
    [ $existed = 1 ] || added model "$MODEL_OUT"; [ $existed_w = 1 ] || added model "$MODEL_OUT.work"
    valid_kind baked "$MODEL_OUT" || die "baking ended but $MODEL_OUT is not a complete baked model."
    : > "$MODEL_OUT/.bline-baked"
    info "the work folder $MODEL_OUT.work is not needed by the server; delete it to free about 21 GB."
  fi
  BAKED_DIR=$MODEL_OUT
fi
conf_set BAKED_DIR "$BAKED_DIR"
mark_done bake
# card clocks (cookbook 6b): shown; applied only with consent
info "Optional speed settings (cookbook 6b; every number in our docs used them; not permanent, a reboot resets them):"
info "  card minimum clock = maximum clock, and PCIe power policy 'performance'. They need root."
CLK=$(ls -d "$SYSFS"/class/drm/card*/device/tile*/gt*/freq0 2>/dev/null || true)
if [ -z "$CLK" ]; then info "  no card clock files found under $SYSFS/class/drm (the layout differs between kernels): skipped."
elif [ -f "$BLINE_HOME/clocks.saved" ]; then skip "clocks already set by an earlier run"
elif confirm_sudo "raise each card's minimum clock to its maximum (and set PCIe policy performance)"; then
  if [ $DRY = 1 ]; then plan "set min_freq = rp0_freq on $(echo "$CLK" | wc -l) card(s)"
  else
    mkdir -p "$BLINE_HOME"
    for d in $CLK; do
      [ -r "$d/min_freq" ] && [ -r "$d/rp0_freq" ] || continue
      echo "$d/min_freq $(cat "$d/min_freq")" >> "$BLINE_HOME/clocks.saved"
      plan "$d: min_freq -> $(cat "$d/rp0_freq")"
      sudo sh -c "cat '$d/rp0_freq' > '$d/min_freq'" || warn "could not write $d/min_freq"
    done
    sudo sh -c 'echo performance > /sys/module/pcie_aspm/parameters/policy' 2>/dev/null || warn "could not set the PCIe policy"
  fi
else info "  not applied (you can do it later by hand: docs/b70-cookbook.md step 6b)."; fi

# ---- 6 serve ----------------------------------------------------------------------------------------------------
step 6 "serve ($NCOP cop$([ "$NCOP" = 1 ] && echo y || echo ies))"
KEYFILE=$BLINE_HOME/api-key
if [ -f "$KEYFILE" ]; then skip "API key file exists: $KEYFILE"
else
  if [ $DRY = 1 ]; then plan "create the API key file $KEYFILE (mode 600, random, never printed)"
  else
    mkdir -p "$BLINE_HOME"; ( umask 077; { printf 'bline-'; head -c 24 /dev/urandom | od -An -tx1 | tr -d ' \n'; echo; } > "$KEYFILE" ); chmod 600 "$KEYFILE"
    plan "created the API key file $KEYFILE (mode 600)"
  fi
fi
layout_summary
write_layout() {
  { echo "repo=$REPO"; echo "scripts=$SCRIPTS"; echo "model=$BAKED_DIR"; echo "drafter=$DRAFTER_DIR"; echo "keyfile=$KEYFILE"
    echo "neo_dir=$NEO_DIR"; [ ! -e "$ZE_LOADER_DIR/lib/libze_loader.so.1" ] || echo "ze_loader=$ZE_LOADER_DIR"
    echo "host=$HOST"; echo "port=$PORT"; [ -z "${BLINE_SPILL_GIB:-}" ] || echo "spill_gib=$BLINE_SPILL_GIB"
    for i in "${!LAY_NAME[@]}"; do echo "copy ${LAY_NAME[$i]} ${LAY_CARDS[$i]} ${LAY_PORT[$i]}"; done
    [ -z "$ROUTER_PORT" ] || echo "router $ROUTER_PORT"; } > "$BLINE_HOME/layout.new"
  mv "$BLINE_HOME/layout.new" "$BLINE_HOME/layout"
}
probe_check() {  # do the Level Zero indices 0..N-1 (what CARD / CARDS mean) match the PCI cards we counted?
  local out n
  if [ $DRY = 1 ]; then plan "ask xenithium-probe how many cards Level Zero sees (it must be $USE_CARDS or more; card numbers follow PCI order)"; return 0; fi
  if [ -n "${BLINE_PROBE_CMD:-}" ]; then out=$(eval "$BLINE_PROBE_CMD" 2>&1 || true)
  elif [ -x "$BD/xenithium-probe" ]; then
    out=$( cd "$REPO" && . scripts/oneapi-env.sh && . "$SCRIPTS/b70/env-neo.sh" 2>/dev/null && LD_LIBRARY_PATH=$BD:$LD_LIBRARY_PATH ZE_FLAT_DEVICE_HIERARCHY=FLAT "$BD/xenithium-probe" devices 2>&1 || true )
  else return 0; fi
  n=$(grep -cE '^card [0-9]+:' <<<"$out" || true)
  if [ "$n" -ge "$USE_CARDS" ]; then ok "Level Zero sees $n card(s)"
  else warn "Level Zero shows $n card(s), PCI shows $USE_CARDS. Card numbers in the layout may not match; check with: build/xenithium-probe devices (after sourcing scripts/oneapi-env.sh and scripts/b70/env-neo.sh)."; fi
}
CTL=$REPO/scripts/bline-ctl.sh
envfile=$REPO/models/qwen4-35b-a3b.env; env_existed=0; [ -e "$envfile" ] && env_existed=1
probe_check
if [ $DRY = 1 ]; then
  plan "write $BLINE_HOME/layout and start: $CTL start  (a small supervisor in the background; restarts a copy that dies)"
  for i in "${!LAY_NAME[@]}"; do
    case ${LAY_CARDS[$i]} in
      *,*) info "${LAY_NAME[$i]}: CARDS=${LAY_CARDS[$i]} PORT=${LAY_PORT[$i]} $SCRIPTS/b70/serve-2card.sh --api-key-file KEY --kv-spill-dir $BLINE_HOME/spill/${LAY_NAME[$i]}" ;;
      *)   info "${LAY_NAME[$i]}: CARD=${LAY_CARDS[$i]} PORT=${LAY_PORT[$i]} $SCRIPTS/b70/serve-1card.sh --api-key-file KEY --kv-spill-dir $BLINE_HOME/spill/${LAY_NAME[$i]}" ;;
    esac
  done
  [ -z "$ROUTER_PORT" ] || info "router: python3 -I scripts/bline-router.py --listen $HOST:$ROUTER_PORT --key-file KEY $(for p in "${LAY_PORT[@]}"; do printf -- '--backend http://127.0.0.1:%s ' "$p"; done)"
else
  [ $env_existed = 1 ] || added file "$envfile"
  mkdir -p "$BLINE_HOME/logs" "$BLINE_HOME/run"
  write_layout
  if [ -f "$BLINE_HOME/run/supervisor.pid" ] && kill -0 "$(cat "$BLINE_HOME/run/supervisor.pid")" 2>/dev/null; then
    plan "restart so the layout takes effect"; BLINE_HOME=$BLINE_HOME "$CTL" stop
  fi
  plan "start the servers"; BLINE_HOME=$BLINE_HOME "$CTL" start
fi
# wait for health
if [ $DRY = 1 ]; then
  plan "wait up to $((WAIT_S/60 + NCOP)) minutes for every copy to answer /health (loading takes about 30 s each, started one after the other)"
else
  deadline=$(( $(date +%s) + WAIT_S + 60*NCOP ))
  for i in "${!LAY_NAME[@]}"; do
    until curl -fsS -m 3 -o /dev/null "http://127.0.0.1:${LAY_PORT[$i]}/health" 2>/dev/null; do
      if [ "$(date +%s)" -ge "$deadline" ]; then
        tail -n 15 "$BLINE_HOME/logs/${LAY_NAME[$i]}.log" 2>/dev/null >&2 || true
        die "${LAY_NAME[$i]} (cards ${LAY_CARDS[$i]}) did not answer in time. Last log lines above; full log: $BLINE_HOME/logs/${LAY_NAME[$i]}.log. After fixing: run again."
      fi
      sleep 2
    done
    ok "${LAY_NAME[$i]} is up (port ${LAY_PORT[$i]})"
  done
fi
mark_done serve

# ---- 7 router + smoke test ----------------------------------------------------------------------------------------
step 7 "router and smoke test"
BASE=http://127.0.0.1:${ROUTER_PORT:-${LAY_PORT[0]}}
if [ -z "$ROUTER_PORT" ]; then skip "one copy: no router needed"
elif [ $DRY = 1 ]; then plan "router on port $ROUTER_PORT: one key, least-busy copy, same conversation to the same copy, dead copy skipped"
else
  for _ in $(seq 1 30); do curl -fsS -m 3 -o /dev/null "$BASE/health" 2>/dev/null && break; sleep 1; done
  curl -fsS -m 3 -o /dev/null "$BASE/health" 2>/dev/null || { tail -n 15 "$BLINE_HOME/logs/router.log" >&2 || true; die "the router does not answer on port $ROUTER_PORT (log: $BLINE_HOME/logs/router.log)."; }
  ok "router is up (port $ROUTER_PORT)"
fi
if [ $DRY = 1 ]; then plan "ask one question: POST $BASE/v1/chat/completions with the key from $KEYFILE (read from a file, not printed)"
else
  mkdir -p "$BLINE_HOME/hdr"; chmod 700 "$BLINE_HOME/hdr"
  ( umask 077; printf 'Authorization: Bearer %s\n' "$(cat "$KEYFILE")" > "$BLINE_HOME/hdr/auth" )
  code=$(curl -s -m 180 -o "$BLINE_HOME/hdr/answer.json" -w '%{http_code}' -H @"$BLINE_HOME/hdr/auth" -H 'Content-Type: application/json' \
    -d '{"model":"qwen4-35b-a3b","messages":[{"role":"user","content":"Say hello in five words."}],"max_tokens":64,"chat_template_kwargs":{"enable_thinking":false}}' \
    "$BASE/v1/chat/completions" || true)
  ans=$(python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); print(d["choices"][0]["message"]["content"].strip()[:120])' "$BLINE_HOME/hdr/answer.json" 2>/dev/null || true)
  rm -f "$BLINE_HOME/hdr/answer.json"
  [ "$code" = 200 ] && [ -n "$ans" ] || die "the test question failed (HTTP $code). Check: $CTL logs"
  ok "smoke test: the model answered: \"$ans\""
  code=$(curl -s -m 10 -o /dev/null -w '%{http_code}' "$BASE/v1/models" || true)
  [ "$code" = 401 ] && ok "no key -> refused (401), as it should" || warn "a request without the key got HTTP $code (expected 401)"
fi
mark_done router

say ""
say "${B}$([ $DRY = 1 ] && echo "Dry run finished: nothing was changed. This is what the real run would end with." || echo Done.)${Z}"
say "  URL        $BASE/v1   (model name: qwen4-35b-a3b; OpenAI API)"
say "  API key    in the file $KEYFILE   (send it as: Authorization: Bearer <the file's content>)"
say "  stop       $CTL stop"
say "  start      $CTL start"
say "  status     $CTL status"
say "  logs       $CTL logs [copy1|router|supervisor]"
[ "$HOST" = 127.0.0.1 ] || say "  note       listening on $HOST: reachable from the network; the key is required for every /v1 call."
say "  uninstall  scripts/install.sh --uninstall   (keeps the model files unless --purge-models)"
say "  B-Line is built on Niluthon's Xenithium; the drafter is RadixArk's."
