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
set -euo pipefail
BLINE_HOME=${BLINE_HOME:-$HOME/.local/share/bline}
LAYOUT=$BLINE_HOME/layout
RUN=$BLINE_HOME/run
LOGS=$BLINE_HOME/logs
[ -f "$LAYOUT" ] || { echo "bline-ctl: no $LAYOUT: run scripts/install.sh first" >&2; exit 1; }

# layout: key=value lines (repo, scripts, model, drafter, keyfile, neo_dir, ze_loader, host, port, spill_gib) and
# "copy NAME CARDS PORT" / "router PORT" lines
REPO= SCRIPTS= MODEL= DRAFTER= KEYFILE= NEO_DIR_L= ZE_LOADER_L= HOST_L=127.0.0.1 PORT_L= SPILL_GIB=
COPIES=()
ROUTER_PORT=
while IFS= read -r line; do
  case $line in
    repo=*) REPO=${line#repo=} ;; scripts=*) SCRIPTS=${line#scripts=} ;; model=*) MODEL=${line#model=} ;;
    drafter=*) DRAFTER=${line#drafter=} ;; keyfile=*) KEYFILE=${line#keyfile=} ;; neo_dir=*) NEO_DIR_L=${line#neo_dir=} ;;
    ze_loader=*) ZE_LOADER_L=${line#ze_loader=} ;; host=*) HOST_L=${line#host=} ;; port=*) PORT_L=${line#port=} ;;
    spill_gib=*) SPILL_GIB=${line#spill_gib=} ;;
    "copy "*) COPIES+=("${line#copy }") ;;
    "router "*) ROUTER_PORT=${line#router } ;;
  esac
done < "$LAYOUT"
[ -n "$SCRIPTS" ] || SCRIPTS=$REPO/scripts
mkdir -p "$RUN" "$LOGS"

alive() { [ -f "$1" ] && kill -0 "$(cat "$1" 2>/dev/null)" 2>/dev/null; }
health() { curl -fsS -m 3 -o /dev/null "http://127.0.0.1:$1/health" 2>/dev/null; }

start_copy() {  # NAME CARDS PORT
  local name=$1 cards=$2 port=$3 spill=$BLINE_HOME/spill/$1 script env=()
  mkdir -p "$spill"
  case $cards in *,*) script=$SCRIPTS/b70/serve-2card.sh; env+=("CARDS=$cards") ;;
                 *)   script=$SCRIPTS/b70/serve-1card.sh; env+=("CARD=$cards") ;; esac
  local extra=(--api-key-file "$KEYFILE" --kv-spill-dir "$spill")
  [ -z "$SPILL_GIB" ] || extra+=(--kv-spill-gib "$SPILL_GIB")
  # the serve scripts set ZE_AFFINITY_MASK from CARD / CARDS: this copy sees only its own card(s)
  ( cd "$REPO"
    [ -z "$NEO_DIR_L" ] || export NEO_DIR=$NEO_DIR_L
    [ -z "$ZE_LOADER_L" ] || export ZE_LOADER_DIR=$ZE_LOADER_L
    env "${env[@]}" MODEL="$MODEL" DRAFTER="$DRAFTER" PORT="$port" HOST="$HOST_L" \
      setsid "$script" "${extra[@]}" >> "$LOGS/$name.log" 2>&1 < /dev/null &
    echo $! > "$RUN/$name.pid" )
  echo "$(date '+%F %T') started $name (cards $cards, port $port)" >> "$LOGS/supervisor.log"
}

start_router() {
  local backends=() c
  for c in "${COPIES[@]}"; do read -r _ _ p <<<"$c"; backends+=(--backend "http://127.0.0.1:$p"); done
  ( cd "$REPO"
    setsid python3 -I "$REPO/scripts/bline-router.py" --listen "$HOST_L:$ROUTER_PORT" --key-file "$KEYFILE" \
      "${backends[@]}" >> "$LOGS/router.log" 2>&1 < /dev/null &
    echo $! > "$RUN/router.pid" )
  echo "$(date '+%F %T') started router (port $ROUTER_PORT)" >> "$LOGS/supervisor.log"
}

supervise() {
  echo $$ > "$RUN/supervisor.pid"
  trap 'exit 0' TERM INT
  local stagger=${BLINE_STAGGER:-8} tick=${BLINE_TICK:-5} c name cards port
  echo "$(date '+%F %T') supervisor up (pid $$)" >> "$LOGS/supervisor.log"
  while :; do
    for c in "${COPIES[@]}"; do
      read -r name cards port <<<"$c"
      if ! alive "$RUN/$name.pid"; then
        start_copy "$name" "$cards" "$port"
        # one start per pass and a pause after it: the serve scripts all write models/*.env at their start
        sleep "$stagger"
      fi
    done
    if [ -n "$ROUTER_PORT" ] && ! alive "$RUN/router.pid"; then start_router; fi
    sleep "$tick"
  done
}

stop_pid() {  # pidfile
  local f=$1 p
  alive "$f" || { rm -f "$f"; return 0; }
  p=$(cat "$f"); kill -TERM -- "-$p" 2>/dev/null || kill -TERM "$p" 2>/dev/null || true
  for _ in $(seq 1 ${BLINE_STOP_WAIT:-30}); do kill -0 "$p" 2>/dev/null || break; sleep 1; done
  if kill -0 "$p" 2>/dev/null; then kill -KILL -- "-$p" 2>/dev/null || kill -KILL "$p" 2>/dev/null || true; fi
  rm -f "$f"
}

cmd=${1:-status}
case $cmd in
  supervise) supervise ;;
  start)
    if alive "$RUN/supervisor.pid"; then echo "bline-ctl: already running (supervisor pid $(cat "$RUN/supervisor.pid"))"; exit 0; fi
    nohup setsid "$0" supervise >> "$LOGS/supervisor.log" 2>&1 < /dev/null &
    echo $! > "$RUN/supervisor.pid"
    echo "bline-ctl: started. Copies take about 30 s each to load; check with: scripts/bline-ctl.sh status"
    ;;
  stop)
    stop_pid "$RUN/supervisor.pid"   # first, so nothing is restarted
    if [ -n "$ROUTER_PORT" ]; then stop_pid "$RUN/router.pid"; fi
    for c in "${COPIES[@]}"; do read -r name _ _ <<<"$c"; stop_pid "$RUN/$name.pid"; done
    echo "bline-ctl: stopped"
    ;;
  restart) "$0" stop; "$0" start ;;
  status)
    rc=0
    if alive "$RUN/supervisor.pid"; then echo "supervisor: running (pid $(cat "$RUN/supervisor.pid"))"; else echo "supervisor: not running"; rc=1; fi
    for c in "${COPIES[@]}"; do
      read -r name cards port <<<"$c"
      st=down; alive "$RUN/$name.pid" && st=process-up
      health "$port" && st=healthy
      printf '%-8s cards %-5s port %-5s %s\n' "$name" "$cards" "$port" "$st"
      [ "$st" = healthy ] || rc=1
    done
    if [ -n "$ROUTER_PORT" ]; then
      st=down; alive "$RUN/router.pid" && st=process-up; health "$ROUTER_PORT" && st=healthy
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
Environment=BLINE_HOME=$BLINE_HOME
ExecStart=$REPO/scripts/bline-ctl.sh supervise
ExecStop=$REPO/scripts/bline-ctl.sh stop
Restart=on-failure
KillMode=process

[Install]
WantedBy=default.target
EOF
    ;;
  *) echo "usage: bline-ctl.sh start|stop|restart|status|logs [NAME]|unit" >&2; exit 2 ;;
esac
