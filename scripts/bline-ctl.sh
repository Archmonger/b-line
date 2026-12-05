#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# bline-ctl.sh - start, stop and watch the servers install.sh set up.
#
#   scripts/bline-ctl.sh start            start the supervisor: it starts every copy (and the router) and restarts any
#                                         that dies. Safe to run twice.
#   scripts/bline-ctl.sh stop             stop the supervisor, the router and all copies
#   scripts/bline-ctl.sh restart
#   scripts/bline-ctl.sh status           what runs, and whether each answers /health
#   scripts/bline-ctl.sh logs [NAME]      follow a log (NAME: copy1, copy2, ..., router, supervisor; default all)
#   scripts/bline-ctl.sh unit             print a systemd --user unit that runs the supervisor (optional; see docs/install.md)
#   scripts/bline-ctl.sh supervise        the supervisor loop itself (start runs this in the background)
#
# It reads $BLINE_HOME/layout (default ~/.local/share/bline/layout), written by install.sh. Pid files, logs and KV spill
# folders are under $BLINE_HOME too. Everything it starts is yours: no root, no system service.
# Every process it starts carries BLINE_TAG=<BLINE_HOME>:<name> in its environment; a pid file is only acted on when the
# process has that tag (a pid file left from before a reboot can name an unrelated process).
# The copies read $BLINE_HOME/copies.env (empty at first; XEN_* lines there override the cookbook settings for every
# copy) instead of the repo's server.env.
set -euo pipefail
BLINE_HOME=$(realpath -m "${BLINE_HOME:-$HOME/.local/share/bline}")
LAYOUT=$BLINE_HOME/layout
RUN=$BLINE_HOME/run
LOGS=$BLINE_HOME/logs
if [ "$(id -u)" = 0 ] && [ "${BLINE_ALLOW_ROOT:-0}" != 1 ]; then echo "bline-ctl: run it as the user that installed B-Line, not as root" >&2; exit 2; fi
cmd=${1:-status}
# stop works from the pid files alone (also after the layout is gone); everything else needs the layout
[ -f "$LAYOUT" ] || [ "$cmd" = stop ] || { echo "bline-ctl: no $LAYOUT: run scripts/install.sh first" >&2; exit 1; }

# layout: key=value lines (repo, scripts, model, drafter, keyfile, neo_dir, ze_loader, host, copy_host, port, spill_gib)
# and "copy NAME CARDS PORT" / "router PORT" lines
REPO= SCRIPTS= MODEL= DRAFTER= KEYFILE= NEO_DIR_L= ZE_LOADER_L= HOST_L=127.0.0.1 COPY_HOST= PORT_L= SPILL_GIB=
COPIES=()
ROUTER_PORT=
while IFS= read -r line; do
  case $line in
    repo=*) REPO=${line#repo=} ;; scripts=*) SCRIPTS=${line#scripts=} ;; model=*) MODEL=${line#model=} ;;
    drafter=*) DRAFTER=${line#drafter=} ;; keyfile=*) KEYFILE=${line#keyfile=} ;; neo_dir=*) NEO_DIR_L=${line#neo_dir=} ;;
    ze_loader=*) ZE_LOADER_L=${line#ze_loader=} ;; host=*) HOST_L=${line#host=} ;; copy_host=*) COPY_HOST=${line#copy_host=} ;;
    port=*) PORT_L=${line#port=} ;; spill_gib=*) SPILL_GIB=${line#spill_gib=} ;;
    "copy "*) COPIES+=("${line#copy }") ;;
    "router "*) ROUTER_PORT=${line#router } ;;
  esac
done < <(cat "$LAYOUT" 2>/dev/null)
[ -n "$SCRIPTS" ] || SCRIPTS=$REPO/scripts
# behind a router the copies listen on 127.0.0.1 only; a single copy listens on the host you chose
if [ -z "$COPY_HOST" ]; then if [ -n "$ROUTER_PORT" ]; then COPY_HOST=127.0.0.1; else COPY_HOST=$HOST_L; fi; fi
reach() { case $1 in 0.0.0.0|localhost|"") echo 127.0.0.1 ;; *) echo "$1" ;; esac; }
if [ "$cmd" = stop ] && [ ! -d "$RUN" ]; then echo "bline-ctl: nothing runs"; exit 0; fi
mkdir -p "$RUN" "$LOGS"; chmod 700 "$BLINE_HOME"

env_tag() {  # env_tag PID : prints the process's BLINE_TAG (empty when it has none or is gone)
  local l; while IFS= read -r -d '' l; do case $l in BLINE_TAG=*) printf '%s' "${l#BLINE_TAG=}"; return 0 ;; esac; done 2>/dev/null < "/proc/$1/environ"
  return 0
}
tagged() {  # tagged PIDFILE NAME : the pid in the file is alive and is ours
  local p; p=$(cat "$1" 2>/dev/null) || return 1; [[ $p =~ ^[0-9]+$ ]] || return 1
  [ "$(env_tag "$p")" = "$BLINE_HOME:$2" ]
}
alive() { tagged "$RUN/$1.pid" "$1"; }
health() { curl -fsS -m 3 -o /dev/null "http://$2:$1/health" 2>/dev/null; }
others_ours() {  # 0 when every running xenithium-server was started from this BLINE_HOME
  local p
  while read -r p; do
    [ -n "$p" ] || continue
    [[ $(env_tag "$p") == "$BLINE_HOME:"* ]] || { echo "$p"; return 1; }
  done < <(pgrep -x xenithium-serve 2>/dev/null || true)
}
log() { echo "$(date '+%F %T') $*" >> "$LOGS/supervisor.log"; }

start_copy() {  # NAME CARDS PORT
  local name=$1 cards=$2 port=$3 spill=$BLINE_HOME/spill/$1 script env=() foreign
  case $cards in *,*) script=$SCRIPTS/b70/serve-2card.sh; env+=("CARDS=$cards") ;;
                 *)   script=$SCRIPTS/b70/serve-1card.sh; env+=("CARD=$cards") ;; esac
  local extra=(--api-key-file "$KEYFILE")
  if [ -n "$SPILL_GIB" ] && [ "$SPILL_GIB" != off ]; then mkdir -p "$spill"; extra+=(--kv-spill-dir "$spill" --kv-spill-gib "$SPILL_GIB"); fi
  # start-server.sh refuses a second xenithium-server; the copies run side by side on different cards (each its own
  # ZE_AFFINITY_MASK, set by the serve scripts from CARD / CARDS), so that check is skipped for them, but only while
  # every running server is one of ours
  if [ "${#COPIES[@]}" -gt 1 ]; then
    if foreign=$(others_ours); then env+=(XEN_OTHER_SERVER_OK=1)
    else log "a xenithium-server that B-Line did not start is running (pid $foreign): $name will not start beside it"; fi
    # the expert ranking each server saves (start-server.sh: .cache/experts/<model>/hot-rank.xrc by default) is one
    # file per copy here, so copies of the same model never write the same file
    mkdir -p "$BLINE_HOME/experts"; env+=("XEN_HOT_RANK=$BLINE_HOME/experts/$name.xrc")
  fi
  [ -f "$BLINE_HOME/copies.env" ] || ( umask 077; : > "$BLINE_HOME/copies.env" )
  ( cd "$REPO"
    [ -z "$NEO_DIR_L" ] || export NEO_DIR=$NEO_DIR_L
    [ -z "$ZE_LOADER_L" ] || export ZE_LOADER_DIR=$ZE_LOADER_L
    export BLINE_TAG="$BLINE_HOME:$name" SERVE_ENV="$BLINE_HOME/copies.env"
    env "${env[@]}" MODEL="$MODEL" DRAFTER="$DRAFTER" PORT="$port" HOST="$COPY_HOST" \
      setsid "$script" "${extra[@]}" >> "$LOGS/$name.log" 2>&1 < /dev/null &
    echo $! > "$RUN/$name.pid" )
  log "started $name (cards $cards, port $port)"
}

start_router() {
  local backends=() c
  for c in "${COPIES[@]}"; do read -r _ _ p <<<"$c"; backends+=(--backend "http://127.0.0.1:$p"); done
  ( cd "$REPO"
    export BLINE_TAG="$BLINE_HOME:router"
    setsid python3 -I "$REPO/scripts/bline-router.py" --listen "$HOST_L:$ROUTER_PORT" --key-file "$KEYFILE" \
      "${backends[@]}" >> "$LOGS/router.log" 2>&1 < /dev/null &
    echo $! > "$RUN/router.pid" )
  log "started router (port $ROUTER_PORT)"
}

supervise() {
  # carry our tag (under systemd the unit starts this without it); exec keeps the pid
  [ "${BLINE_TAG:-}" = "$BLINE_HOME:supervisor" ] || exec env BLINE_TAG="$BLINE_HOME:supervisor" "$0" supervise
  echo $$ > "$RUN/supervisor.pid"
  trap 'exit 0' TERM INT
  local stagger=${BLINE_STAGGER:-8} tick=${BLINE_TICK:-5} quick=${BLINE_QUICK_DEATH:-120} c name cards port now d f
  declare -A started=() fails=() next=()
  log "supervisor up (pid $$)"
  while :; do
    for c in "${COPIES[@]}"; do
      read -r name cards port <<<"$c"
      alive "$name" && continue
      now=$(date +%s)
      if [ -n "${started[$name]:-}" ] && [ -z "${next[$name]:-}" ]; then
        # it died: right after its start counts as a failure in a row, and the next try waits longer (up to 5 min)
        if [ $((now - started[$name])) -lt "$quick" ]; then fails[$name]=$(( ${fails[$name]:-0} + 1 )); else fails[$name]=0; fi
        d=0; f=${fails[$name]}; [ "$f" -le 6 ] || f=6; [ "$f" = 0 ] || { d=$(( 15 << (f - 1) )); [ "$d" -le 300 ] || d=300; }
        next[$name]=$((now + d))
        log "$name is down$([ "$d" = 0 ] || echo " (died within ${quick}s of its start, ${fails[$name]} time(s) in a row; next try in ${d}s; see $LOGS/$name.log)")"
      fi
      [ "${next[$name]:-0}" -le "$now" ] || continue
      next[$name]=
      started[$name]=$now
      start_copy "$name" "$cards" "$port"
      # a pause after each start: the serve scripts all write models/qwen4-35b-a3b.env at their start
      sleep "$stagger"
    done
    if [ -n "$ROUTER_PORT" ] && ! alive router; then start_router; fi
    sleep "$tick"
  done
}

stop_pid() {  # PIDFILE NAME : only a process that carries our tag is signalled; a stale file is just removed
  local f=$1 p
  tagged "$f" "$2" || { rm -f "$f"; return 0; }
  p=$(cat "$f"); kill -TERM -- "-$p" 2>/dev/null || kill -TERM "$p" 2>/dev/null || true
  for _ in $(seq 1 "${BLINE_STOP_WAIT:-30}"); do kill -0 "$p" 2>/dev/null || break; sleep 1; done
  if kill -0 "$p" 2>/dev/null; then kill -KILL -- "-$p" 2>/dev/null || kill -KILL "$p" 2>/dev/null || true; fi
  rm -f "$f"
}

# the servers never start without the key: an empty --api-key-file would mean no key check at all
need_key() { [ -n "$KEYFILE" ] && [ -s "$KEYFILE" ] || { echo "bline-ctl: the API key file ${KEYFILE:-(none in $LAYOUT)} is missing or empty; run scripts/install.sh again" >&2; exit 1; }; }
case $cmd in
  supervise) need_key; supervise ;;
  start)
    need_key
    exec 9>"$RUN/start.lock"; flock -n 9 || { echo "bline-ctl: another start is running"; exit 0; }   # two starts at once: one supervisor
    if alive supervisor; then echo "bline-ctl: already running (supervisor pid $(cat "$RUN/supervisor.pid"))"; exit 0; fi
    ( export BLINE_TAG="$BLINE_HOME:supervisor"; nohup setsid "$0" supervise >> "$LOGS/supervisor.log" 2>&1 < /dev/null 9>&- &
      echo $! > "$RUN/supervisor.pid" )
    echo "bline-ctl: started. Copies take about 30 s each to load; check with: scripts/bline-ctl.sh status"
    ;;
  stop)
    stop_pid "$RUN/supervisor.pid" supervisor   # first, so nothing is restarted
    # every pid file, also of copies an older layout had
    for f in "$RUN"/*.pid; do [ -e "$f" ] || continue; n=$(basename "$f" .pid); stop_pid "$f" "$n"; done
    echo "bline-ctl: stopped"
    ;;
  restart) "$0" stop; "$0" start ;;
  status)
    rc=0
    if alive supervisor; then echo "supervisor: running (pid $(cat "$RUN/supervisor.pid"))"; else echo "supervisor: not running"; rc=1; fi
    for c in "${COPIES[@]}"; do
      read -r name cards port <<<"$c"
      st=down; alive "$name" && st=process-up
      health "$port" "$(reach "$COPY_HOST")" && st=healthy
      printf '%-8s cards %-5s port %-5s %s\n' "$name" "$cards" "$port" "$st"
      [ "$st" = healthy ] || rc=1
    done
    if [ -n "$ROUTER_PORT" ]; then
      st=down; alive router && st=process-up; health "$ROUTER_PORT" "$(reach "$HOST_L")" && st=healthy
      printf '%-8s port %-5s %s   <- the one to use\n' router "$ROUTER_PORT" "$st"
      [ "$st" = healthy ] || rc=1
    fi
    exit $rc
    ;;
  logs)
    if [ -n "${2:-}" ]; then
      case $2 in */*|*..*) echo "bline-ctl: bad name" >&2; exit 1 ;; esac
      exec tail -n 50 -F "$LOGS/$2.log"
    fi
    exec tail -n 20 -F "$LOGS"/*.log
    ;;
  unit)
    cat <<EOF
# ~/.config/systemd/user/bline.service  (then: systemctl --user daemon-reload && systemctl --user enable --now bline)
# 'loginctl enable-linger \$USER' (root) keeps it running when you are logged out.
[Unit]
Description=B-Line servers (supervisor)

[Service]
Environment="BLINE_HOME=$BLINE_HOME"
ExecStart="$REPO/scripts/bline-ctl.sh" supervise
ExecStop="$REPO/scripts/bline-ctl.sh" stop
Restart=on-failure
KillMode=process

[Install]
WantedBy=default.target
EOF
    ;;
  *) echo "usage: bline-ctl.sh start|stop|restart|status|logs [NAME]|unit" >&2; exit 2 ;;
esac
