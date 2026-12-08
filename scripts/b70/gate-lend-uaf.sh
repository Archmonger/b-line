#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech
#
# gate-lend-uaf.sh - Deterministic 1-card Arc Pro B70 GPU gates for the lend-uaf-fixes branch.
#
# Usage (from the repo root, after scripts/b70/build.sh):
#   CARD=0 MODEL=$HOME/models/qwen4-35b-a3b-w4 DRAFTER=$HOME/models-src/Qwen4-35B-A3B-Dflash2 \
#     scripts/b70/gate-lend-uaf.sh [snap-evict|health-ready|uaf-abort|kv-lend-warmup|kv-lend-exchange|all]
#
# Optional env vars:
#   CARD=0                 Level Zero device index
#   PORT=18080             Loopback port for temporary gate servers
#   OUT_DIR=...            Directory for logs and artifacts (default: /tmp/xen-gate-lend-uaf.<pid>)
#   WARMUP_RUNS=3          Cold starts for kv-lend-warmup
#   ROUNDS=4               Storm rounds for snap-evict / uaf-abort
#   CYCLES=6               Oscillation cycles for kv-lend-exchange
#   MTP_DIR=...            Optional MTP checkpoint dir (default: $MODEL/runtime/mtp-int4-vhead if present)
#   ALLOW_NO_DMESG=0       Set 1 to allow continuing when dmesg/journalctl -k are both unreadable
#
# Requirements: bash, python3 (stdlib only), build/xenithium-server, build/xenithium-test-head.
# No network, no downloads, no sudo.
set -euo pipefail

GATE="${1:-all}"
CARD="${CARD:-0}"
HOST="${HOST:-127.0.0.1}"
PORT="${PORT:-18080}"
MODEL=$(realpath -m "${MODEL:-$HOME/models/qwen4-35b-a3b-w4}")
DRAFTER=$(realpath -m "${DRAFTER:?DRAFTER = downloaded RadixArk/Qwen4-35B-A3B-Dflash2 folder}")
MTP_DIR="${MTP_DIR:-$MODEL/runtime/mtp-int4-vhead}"
OUT_DIR="${OUT_DIR:-/tmp/xen-gate-lend-uaf.$$}"
WARMUP_RUNS="${WARMUP_RUNS:-3}"
ROUNDS="${ROUNDS:-4}"
CYCLES="${CYCLES:-6}"
ALLOW_NO_DMESG="${ALLOW_NO_DMESG:-0}"
SERVED_NAME="qwen4-35b-a3b"

[ -x build/xenithium-server ] || { echo "gate-lend-uaf: run from repo root after build.sh" >&2; exit 1; }
[ -f "$MODEL/config.json" ] || { echo "gate-lend-uaf: missing model at $MODEL" >&2; exit 1; }
[ -f "$DRAFTER/config.json" ] || { echo "gate-lend-uaf: missing drafter at $DRAFTER" >&2; exit 1; }

mkdir -p "$OUT_DIR"
# Empty env file passed via SERVE_ENV so any local ./server.env never overrides gate settings.
EMPTY_ENV="$OUT_DIR/empty.env"
: >"$EMPTY_ENV"

SRV_PID=""
cleanup_server() {
  if [ -n "$SRV_PID" ] && kill -0 "$SRV_PID" 2>/dev/null; then
    kill -TERM "$SRV_PID" 2>/dev/null || true
    for _ in $(seq 1 40); do
      kill -0 "$SRV_PID" 2>/dev/null || break
      sleep 0.25
    done
    kill -KILL "$SRV_PID" 2>/dev/null || true
    wait "$SRV_PID" 2>/dev/null || true
  fi
  SRV_PID=""
}
trap cleanup_server EXIT

DMESG_UNAVAILABLE=0
kernel_fault_snapshot() {
  local out="$1"
  if dmesg -T >"$out" 2>/dev/null; then
    return 0
  fi
  if journalctl -k --no-pager -n 500 >"$out" 2>/dev/null; then
    return 0
  fi
  DMESG_UNAVAILABLE=1
  : >"$out"
}

check_new_kernel_faults() {
  local before="$1" after="$2" label="$3"
  kernel_fault_snapshot "$after"
  if [ "$DMESG_UNAVAILABLE" -ne 0 ]; then
    if [ "$ALLOW_NO_DMESG" -eq 1 ]; then
      echo "[WARN] $label: dmesg and journalctl -k are unreadable; skipping kernel fault check (ALLOW_NO_DMESG=1)" >&2
      return 0
    fi
    echo "[FAIL] $label: neither dmesg -T nor journalctl -k is readable (cannot verify 0 kernel faults; set ALLOW_NO_DMESG=1 to override)" >&2
    return 1
  fi
  local diff_file="$OUT_DIR/${label}.dmesg.diff"
  if ! comm -13 <(sort "$before") <(sort "$after") >"$diff_file" 2>/dev/null; then
    diff -u "$before" "$after" | grep -E '^\+[^+]' >"$diff_file" || true
  fi
  if grep -Eiq "timed-?out job|CAT error|GuC.*reset|EPERM|ENOENT|xe.*fault|DEVICE_LOST" "$diff_file"; then
    echo "[FAIL] $label: new kernel/xe faults detected (see $diff_file):" >&2
    grep -Ei "timed-?out job|CAT error|GuC.*reset|EPERM|ENOENT|xe.*fault|DEVICE_LOST" "$diff_file" | head -n 20 >&2
    return 1
  fi
  return 0
}

check_server_log_clean() {
  local log="$1" label="$2"
  if grep -Eiq "DEVICE_LOST|UR_RESULT_ERROR_|crashed on SIG|timed out waiting for the step's PLE rows" "$log"; then
    echo "[FAIL] $label: fatal error in server log $log:" >&2
    grep -Ei "DEVICE_LOST|UR_RESULT_ERROR_|crashed on SIG|timed out waiting for the step's PLE rows" "$log" | head -n 20 >&2
    return 1
  fi
  return 0
}

start_gate_server() {
  local log="$1"
  shift
  cleanup_server
  # Launch serve-1card.sh (execs start-server.sh -> xenithium-server so $SRV_PID is the server PID).
  SERVE_ENV="$EMPTY_ENV" CARD="$CARD" HOST="$HOST" PORT="$PORT" MODEL="$MODEL" DRAFTER="$DRAFTER" \
    scripts/b70/serve-1card.sh --served-model-name "$SERVED_NAME" "$@" >"$log" 2>&1 &
  SRV_PID=$!
}

wait_health_200() {
  local timeout_s="${1:-300}" log="$2" record_file="${3:-}"
  local rc=0
  python3 - "$HOST" "$PORT" "$timeout_s" "$SRV_PID" "$record_file" <<'PY' || rc=$?
import http.client, os, sys, time

host, port, timeout_s, pid = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), int(sys.argv[4])
rec = sys.argv[5]
t0 = time.monotonic()
saw_503 = 0
while time.monotonic() - t0 < timeout_s:
    try:
        os.kill(pid, 0)
    except OSError:
        sys.exit(2)
    c = None
    try:
        c = http.client.HTTPConnection(host, port, timeout=2.0)
        c.request("GET", "/health")
        r = c.getresponse()
        _ = r.read()
        if r.status == 200:
            if rec:
                with open(rec, "w", encoding="utf-8") as f:
                    f.write(f"saw_503={saw_503}\nelapsed_s={time.monotonic() - t0:.2f}\n")
            sys.exit(0)
        if r.status == 503:
            saw_503 += 1
    except OSError:
        pass
    finally:
        if c is not None:
            c.close()
    time.sleep(0.05)
sys.exit(1)
PY
  if [ "$rc" -eq 2 ]; then
    echo "[FAIL] server exited prematurely (tail of $log):" >&2
    tail -n 40 "$log" >&2
    return 1
  elif [ "$rc" -ne 0 ]; then
    echo "[FAIL] /health did not return 200 within ${timeout_s}s (tail of $log):" >&2
    tail -n 40 "$log" >&2
    return 1
  fi
  return 0
}

run_py_workload() {
  python3 - "$HOST" "$PORT" "$SERVED_NAME" "$@"
}

# ---- Gate 1: snap-evict (Fix 1 - prefix-cache snapshot eviction/reuse under load) ----
gate_snap_evict() {
  echo "=== Gate 1: snap-evict (Fix 1: snapshot eviction/reuse under load) ==="
  local before="$OUT_DIR/snap-evict.dmesg.before" after="$OUT_DIR/snap-evict.dmesg.after" log="$OUT_DIR/snap-evict.server.log"
  kernel_fault_snapshot "$before"
  XEN_UNCOMPRESSED=all \
    start_gate_server "$log" \
    --context 262144 --kv-pool-tokens 262144 --kv-lend off --expert-exchange off \
    --prefix-cache 1 --prefix-cache-gib 0.5 --slots 16
  wait_health_200 300 "$log"
  run_py_workload "$ROUNDS" <<'PY'
import concurrent.futures, http.client, json, sys

host, port, model, rounds = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4])

def post_chat(prompt, max_tokens=24, temp=0.0):
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "max_tokens": max_tokens,
        "temperature": temp,
        "ignore_eos": True,
        "chat_template_kwargs": {"enable_thinking": False},
    }).encode()
    c = http.client.HTTPConnection(host, port, timeout=600)
    c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
    r = c.getresponse()
    data = r.read().decode("utf-8", "replace")
    c.close()
    if r.status != 200:
        raise RuntimeError(f"HTTP {r.status}: {data[:200]}")
    return json.loads(data)["choices"][0]["message"]["content"]

def get_prefix_metrics():
    c = http.client.HTTPConnection(host, port, timeout=10)
    c.request("GET", "/metrics")
    r = c.getresponse()
    txt = r.read().decode("utf-8", "replace")
    c.close()
    out = {"snaps": -1, "restores": 0, "forks": 0}
    for line in txt.splitlines():
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) < 2:
            continue
        name, val = parts[0].split("{", 1)[0], parts[-1]  # /metrics lines carry a {model_name="..."} label
        if name == "xenithium:prefix_cache_snapshots":
            out["snaps"] = int(float(val))
        elif name == "xenithium:prefix_cache_restores_total":
            out["restores"] = int(float(val))
        elif name == "xenithium:prefix_cache_forks_total":
            out["forks"] = int(float(val))
    return out

base_unit = "The quick brown fox jumps over the lazy dog near the old river mill. " * 250  # ~3.5K tokens
ref_prompt = "Reference check 42: " + base_unit[:2000] + " Summarize the setting in one short sentence."
ref_out = post_chat(ref_prompt, max_tokens=24, temp=0.0)

max_snaps = 0
min_after_peak = 10**9
last_m = {"snaps": -1, "restores": 0, "forks": 0}
for rd in range(rounds):
    prompts = []
    for k in range(10):
        # Mix shared prefixes and unique tails across 10 concurrent ~14K-token prompts to force cap & eviction
        prefix = f"Session-group-{rd % 2}-{k % 3}: " + (base_unit * 3)
        tail = f" Unique turn {rd}-{k}: list three numbers after {rd * 100 + k}."
        prompts.append(prefix + tail)
    with concurrent.futures.ThreadPoolExecutor(max_workers=10) as ex:
        futs = [ex.submit(post_chat, p, 16, 0.0) for p in prompts]
        for f in concurrent.futures.as_completed(futs):
            _ = f.result()
            last_m = get_prefix_metrics()
            s = last_m["snaps"]
            if s > max_snaps:
                max_snaps = s
            elif max_snaps > 0 and s >= 0:
                min_after_peak = min(min_after_peak, s)

post_out = post_chat(ref_prompt, max_tokens=24, temp=0.0)
if post_out != ref_out:
    raise SystemExit(f"Greedy drift after snapshot eviction storm:\n  before={ref_out!r}\n  after ={post_out!r}")
if max_snaps <= 0:
    raise SystemExit(f"Expected prefix_cache_snapshots > 0 during storm, got {max_snaps}")
if min_after_peak >= max_snaps and (last_m["restores"] + last_m["forks"]) <= 0:
    raise SystemExit(f"Expected snapshot eviction or reuse during storm (max_snaps={max_snaps}, min_after_peak={min_after_peak}, restores={last_m['restores']}, forks={last_m['forks']})")
print(f"[PASS] snap-evict: {rounds} storm rounds ok, max_snaps={max_snaps}, min_after_peak={min_after_peak}, "
      f"restores={last_m['restores']}, forks={last_m['forks']}, greedy bit-identical")
PY
  cleanup_server
  check_server_log_clean "$log" "snap-evict"
  check_new_kernel_faults "$before" "$after" "snap-evict"
  echo "[PASS] Gate 1 (snap-evict) clean"
}

# ---- Gate 2: health-ready (Fix 2 - /health waits for snap_prepin + warm-up) ----
gate_health_ready() {
  echo "=== Gate 2: health-ready (Fix 2: /health waits for snap_prepin and warm-up) ==="
  local before="$OUT_DIR/health-ready.dmesg.before" after="$OUT_DIR/health-ready.dmesg.after"
  kernel_fault_snapshot "$before"

  # 2a: --warmup 0: /health must stay 503 until all snapshot host buffers finish pinning, then survive immediate burst.
  local log_a="$OUT_DIR/health-ready-nowarm.server.log" rec_a="$OUT_DIR/health-ready-nowarm.rec"
  XEN_UNCOMPRESSED=all \
    start_gate_server "$log_a" \
    --context 262144 --kv-pool-tokens 262144 --kv-lend off --expert-exchange off \
    --prefix-cache 1 --prefix-cache-gib 2 --slots 16 --warmup 0
  wait_health_200 300 "$log_a" "$rec_a"
  echo "  health-ready (warmup=0) probe: $(tr '\n' ' ' <"$rec_a")"
  grep -Eq "all [0-9]+ snapshot ids' host buffers pinned ahead of use" "$log_a" || {
    echo "[FAIL] health-ready (warmup=0): /health returned 200 before snap_prepin completion line appeared in $log_a" >&2
    return 1
  }
  grep -Eq "^saw_503=[1-9]" "$rec_a" || {
    echo "[WARN] health-ready (warmup=0): snap_prepin finished before first 50 ms /health poll (saw_503=0 in $rec_a)" >&2
  }
  run_py_workload <<'PY'
import concurrent.futures, http.client, json, sys
host, port, model = sys.argv[1], int(sys.argv[2]), sys.argv[3]
def hit(i):
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": f"Burst prompt {i}: " + ("alpha beta gamma " * 400)}],
        "max_tokens": 12,
        "temperature": 0.0,
        "chat_template_kwargs": {"enable_thinking": False},
    }).encode()
    c = http.client.HTTPConnection(host, port, timeout=300)
    c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
    r = c.getresponse()
    d = r.read().decode("utf-8", "replace")
    c.close()
    if r.status != 200:
        raise RuntimeError(f"req {i} HTTP {r.status}: {d[:200]}")
with concurrent.futures.ThreadPoolExecutor(max_workers=8) as ex:
    for f in concurrent.futures.as_completed([ex.submit(hit, i) for i in range(8)]):
        f.result()
print("[PASS] health-ready (warmup=0): 8-way burst immediately after /health=200 succeeded")
PY
  cleanup_server
  check_server_log_clean "$log_a" "health-ready-nowarm"

  # 2b: --warmup 1: pin + warm-up + bucket-graph recording must all finish before /health=200.
  local log_b="$OUT_DIR/health-ready-warm.server.log" rec_b="$OUT_DIR/health-ready-warm.rec"
  XEN_UNCOMPRESSED=all \
    start_gate_server "$log_b" \
    --context 262144 --kv-pool-tokens 262144 --kv-lend off --expert-exchange off \
    --prefix-cache 1 --prefix-cache-gib 2 --slots 16 --warmup 1
  wait_health_200 300 "$log_b" "$rec_b"
  echo "  health-ready (warmup=1) probe: $(tr '\n' ' ' <"$rec_b")"
  for pat in "all [0-9]+ snapshot ids' host buffers pinned ahead of use" "server: warm-up took" "server: bound-bucket graphs recorded ahead:"; do
    grep -Eq "$pat" "$log_b" || {
      echo "[FAIL] health-ready (warmup=1): /health=200 before '$pat' logged in $log_b" >&2
      return 1
    }
  done
  cleanup_server
  check_server_log_clean "$log_b" "health-ready-warm"
  check_new_kernel_faults "$before" "$after" "health-ready"
  echo "[PASS] Gate 2 (health-ready) clean"
}

# ---- Gate 3: uaf-abort (Fix 3a & 3b - prefill_abort/pf_start/mtp_prefill_rows UAF + embed_gather OOB) ----
gate_uaf_abort() {
  echo "=== Gate 3: uaf-abort (Fix 3: prefill_abort/pf_start/mtp_prefill_rows UAF + embed_gather OOB gate) ==="
  local before="$OUT_DIR/uaf-abort.dmesg.before" after="$OUT_DIR/uaf-abort.dmesg.after" log="$OUT_DIR/uaf-abort.server.log"
  kernel_fault_snapshot "$before"

  if [ -x build/xenithium-test-head ]; then
    echo "Running build/xenithium-test-head (verifies embed_gather / embed_gather_ext OOB clamping)..."
    (
      # shellcheck disable=SC1091
      source scripts/oneapi-env.sh
      # shellcheck disable=SC1091
      source scripts/b70/env-neo.sh
      export LD_LIBRARY_PATH="$PWD/build:${LD_LIBRARY_PATH:-}" ZE_AFFINITY_MASK="$CARD" ZE_FLAT_DEVICE_HIERARCHY=FLAT
      build/xenithium-test-head | tee "$OUT_DIR/test-head.log"
    )
  else
    echo "[WARN] build/xenithium-test-head not built; skipping embed_gather OOB unit binary" >&2
  fi

  # MALLOC_PERTURB_ + MALLOC_MMAP_THRESHOLD_=4096 forces glibc munmap on every freed pageable vector > 4 KiB
  # so any pageable host-VA UAF during prefill_abort / pf_start / logprob_stats / mtp_prefill_rows triggers a CAT fault.
  local mtp_flags=()
  if [ -d "$MTP_DIR" ]; then
    echo "Found MTP checkpoint at $MTP_DIR; enabling --mtp so mtp_prefill_rows() is exercised too."
    mtp_flags=(--mtp "$MTP_DIR")
  fi
  MALLOC_PERTURB_=170 MALLOC_MMAP_THRESHOLD_=4096 XEN_UNCOMPRESSED=all \
    start_gate_server "$log" \
    --context 262144 --kv-pool-tokens 262144 --kv-lend off --expert-exchange off \
    --prefix-cache 1 --prefix-cache-gib 2 --slots 16 "${mtp_flags[@]}"
  wait_health_200 300 "$log"

  run_py_workload "$ROUNDS" <<'PY'
import concurrent.futures, http.client, json, random, socket, sys, time

host, port, model, rounds = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4])
rng = random.Random(257)
chunk = "A winding cedar trail climbed beside the glacier stream past granite boulders. " * 300  # ~4K tokens

def run_req(idx, mode):
    prompt = f"Abort-storm-{idx}: " + (chunk * 5) + f" End marker {idx}."
    if mode == "echo_lp":
        # Exercises pf_head_rows() + logprob_stats_rows() + logprob_stats()
        body = json.dumps({
            "model": model,
            "prompt": f"Prompt-logprob-{idx}: " + (chunk * 2),
            "max_tokens": 8,
            "temperature": 0.0,
            "echo": True,
            "logprobs": 2,
        }).encode()
        c = http.client.HTTPConnection(host, port, timeout=600)
        c.request("POST", "/v1/completions", body, {"Content-Type": "application/json"})
        r = c.getresponse()
        raw = r.read()
        c.close()
        if r.status != 200:
            raise RuntimeError(f"echo_lp req {idx} HTTP {r.status}: {raw[:200]!r}")
        return "echo_lp"

    payload = {
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "max_tokens": 16,
        "temperature": 0.0,
        "stream": True,
        "chat_template_kwargs": {"enable_thinking": False},
    }
    if mode == "lp":
        payload["logprobs"] = True
        payload["top_logprobs"] = 2
    body = json.dumps(payload).encode()

    if mode == "abort":
        # Send full HTTP request then drop socket mid-prefill to force prefill_abort() + cancel path
        s = None
        try:
            s = socket.create_connection((host, port), timeout=10)
            req = (f"POST /v1/chat/completions HTTP/1.1\r\nHost: {host}:{port}\r\n"
                   f"Content-Type: application/json\r\nContent-Length: {len(body)}\r\nConnection: close\r\n\r\n").encode() + body
            s.sendall(req)
            time.sleep(0.08 + rng.random() * 0.25)
        except OSError:
            pass
        finally:
            if s is not None:
                s.close()
        return "aborted"

    c = http.client.HTTPConnection(host, port, timeout=600)
    c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
    r = c.getresponse()
    raw = r.read()
    c.close()
    if r.status != 200:
        raise RuntimeError(f"req {idx} HTTP {r.status}: {raw[:200]!r}")
    return "ok"

counts = {"ok": 0, "aborted": 0, "echo_lp": 0}
for rd in range(rounds):
    with concurrent.futures.ThreadPoolExecutor(max_workers=12) as ex:
        futs = []
        for k in range(12):
            if k % 3 == 0:
                mode = "abort"
            elif k == 1:
                mode = "echo_lp"
            elif k % 4 == 1:
                mode = "lp"
            else:
                mode = "ok"
            futs.append(ex.submit(run_req, rd * 100 + k, mode))
        for f in concurrent.futures.as_completed(futs):
            res = f.result()
            counts[res] = counts.get(res, 0) + 1

# Post-storm health + greedy sanity check
c = http.client.HTTPConnection(host, port, timeout=120)
body = json.dumps({
    "model": model,
    "messages": [{"role": "user", "content": "What is 17 + 25? Reply with the number only."}],
    "max_tokens": 8,
    "temperature": 0.0,
    "chat_template_kwargs": {"enable_thinking": False},
}).encode()
c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
r = c.getresponse()
ans = json.loads(r.read().decode())["choices"][0]["message"]["content"]
c.close()
if r.status != 200 or "42" not in ans:
    raise SystemExit(f"Post-storm sanity failed: status={r.status} ans={ans!r}")
print(f"[PASS] uaf-abort: ok={counts['ok']} aborted={counts['aborted']} echo_lp={counts['echo_lp']} "
      f"under MALLOC_MMAP_THRESHOLD_=4096, post-storm ans={ans.strip()!r}")
PY
  cleanup_server
  check_server_log_clean "$log" "uaf-abort"
  check_new_kernel_faults "$before" "$after" "uaf-abort"
  echo "[PASS] Gate 3 (uaf-abort) clean"
}

# ---- Gate 4: kv-lend-warmup (Fix 4b - 1M pool + kv-lend + expert-exchange + peer warm-up) ----
gate_kv_lend_warmup() {
  echo "=== Gate 4: kv-lend-warmup (Fix 4b: 1M pool + kv-lend + expert-exchange + peer warm-up) ==="
  local before="$OUT_DIR/kv-lend-warmup.dmesg.before" after="$OUT_DIR/kv-lend-warmup.dmesg.after"
  kernel_fault_snapshot "$before"

  # Baseline greedy reference uses the known-good 256K kv-lend=off config; warm runs test the exact 1M
  # kv-lend=on + expert-exchange=on repro (greedy decoding is numerics-neutral across both configs).
  local base_log="$OUT_DIR/kv-lend-warmup.baseline.log" base_out="$OUT_DIR/kv-lend-warmup.baseline.txt"
  XEN_UNCOMPRESSED=all XEN_PLE_RESIDENT=1 \
    start_gate_server "$base_log" \
    --context 262144 --kv-pool-tokens 262144 --kv-lend off --expert-exchange off
  wait_health_200 300 "$base_log"
  run_py_workload "$base_out" <<'PY'
import http.client, json, sys
host, port, model, outp = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4]
prompt = ("The harbor bell rang three times at dawn while fishing boats left the pier. " * 2200) + " Continue the scene in 60 words."
body = json.dumps({
    "model": model,
    "messages": [{"role": "user", "content": prompt}],
    "max_tokens": 96,
    "temperature": 0.0,
    "ignore_eos": True,
    "chat_template_kwargs": {"enable_thinking": False},
}).encode()
c = http.client.HTTPConnection(host, port, timeout=600)
c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
r = c.getresponse()
d = json.loads(r.read().decode())
c.close()
if r.status != 200:
    raise SystemExit(f"baseline HTTP {r.status}")
with open(outp, "w", encoding="utf-8") as f:
    f.write(d["choices"][0]["message"]["content"])
PY
  cleanup_server
  check_server_log_clean "$base_log" "kv-lend-warmup-baseline"

  for run in $(seq 1 "$WARMUP_RUNS"); do
    local log="$OUT_DIR/kv-lend-warmup.run${run}.log" got="$OUT_DIR/kv-lend-warmup.run${run}.txt"
    echo "--- kv-lend-warmup cold start ${run}/${WARMUP_RUNS} ---"
    XEN_UNCOMPRESSED=peer XEN_PLE_RESIDENT=1 XEN_GRAPH_LOG=1 \
      start_gate_server "$log" \
      --context 1048576 --kv-pool-tokens 1048576 --kv-lend on --expert-exchange on
    wait_health_200 360 "$log"
    grep -q "server: KV lending on:" "$log" || { echo "[FAIL] kv-lend-warmup run $run: KV lending not active in $log" >&2; return 1; }
    grep -q "server: warm-up took" "$log" || { echo "[FAIL] kv-lend-warmup run $run: warm-up did not complete in $log" >&2; return 1; }
    run_py_workload "$got" "$base_out" "$run" <<'PY'
import http.client, json, sys
host, port, model, outp, basep, run = sys.argv[1], int(sys.argv[2]), sys.argv[3], sys.argv[4], sys.argv[5], sys.argv[6]
prompt = ("The harbor bell rang three times at dawn while fishing boats left the pier. " * 2200) + " Continue the scene in 60 words."
body = json.dumps({
    "model": model,
    "messages": [{"role": "user", "content": prompt}],
    "max_tokens": 96,
    "temperature": 0.0,
    "ignore_eos": True,
    "chat_template_kwargs": {"enable_thinking": False},
}).encode()
c = http.client.HTTPConnection(host, port, timeout=600)
c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
r = c.getresponse()
d = json.loads(r.read().decode())
c.close()
if r.status != 200:
    raise SystemExit(f"run {run} HTTP {r.status}")
text = d["choices"][0]["message"]["content"]
with open(outp, "w", encoding="utf-8") as f:
    f.write(text)
want = open(basep, encoding="utf-8").read()
if text != want:
    raise SystemExit(f"run {run}: greedy output mismatch vs kv-lend=off baseline!\n  want={want[:160]!r}\n  got ={text[:160]!r}")
print(f"[PASS] kv-lend-warmup run {run}: 32K prompt + 96-token greedy bit-exact vs kv-lend=off")
PY
    cleanup_server
    check_server_log_clean "$log" "kv-lend-warmup-run${run}"
  done
  check_new_kernel_faults "$before" "$after" "kv-lend-warmup"
  echo "[PASS] Gate 4 (kv-lend-warmup) clean"
}

# ---- Gate 5: kv-lend-exchange (Fix 4a - lend_raise / lend_idle vs exchange_tick ccs/bcs race) ----
gate_kv_lend_exchange() {
  echo "=== Gate 5: kv-lend-exchange (Fix 4a: lend_raise/lend_idle vs exchange_tick race stress) ==="
  local before="$OUT_DIR/kv-lend-exchange.dmesg.before" after="$OUT_DIR/kv-lend-exchange.dmesg.after" log="$OUT_DIR/kv-lend-exchange.server.log"
  kernel_fault_snapshot "$before"

  # --hot 4096 leaves >5,000 cold experts on 1 card; 512K KV pool gives ~2,600 lend slots so BOTH
  # kv-lend (ccs) AND expert-exchange (bcs) are active simultaneously. 4 x 48K prompts force lend_raise(),
  # and --kv-lend-park-s 1 drops parked sequences during the idle gap to trigger lend_idle() refills.
  XEN_UNCOMPRESSED=peer XEN_PLE_RESIDENT=1 \
    start_gate_server "$log" \
    --hot 4096 --context 524288 --kv-pool-tokens 524288 --kv-lend on --kv-lend-keep 16384 --kv-lend-park-s 1 \
    --expert-exchange on
  wait_health_200 360 "$log"
  grep -q "server: KV lending on:" "$log" || { echo "[FAIL] kv-lend-exchange: KV lending not active in $log" >&2; return 1; }
  grep -q "server: expert exchange on:" "$log" || { echo "[FAIL] kv-lend-exchange: expert exchange not active in $log" >&2; return 1; }

  run_py_workload "$CYCLES" "$log" <<'PY'
import concurrent.futures, http.client, json, sys, time

host, port, model, cycles, log_path = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), sys.argv[5]
unit = "Copper lanterns flickered along the stone archway as merchants tallied crates of spice. " * 3200  # ~48K tokens

def count_log(needle):
    try:
        with open(log_path, encoding="utf-8", errors="replace") as f:
            return f.read().count(needle)
    except OSError:
        return 0

def ask(prompt, max_tokens=48):
    body = json.dumps({
        "model": model,
        "messages": [{"role": "user", "content": prompt}],
        "max_tokens": max_tokens,
        "temperature": 0.0,
        "ignore_eos": True,
        "chat_template_kwargs": {"enable_thinking": False},
    }).encode()
    c = http.client.HTTPConnection(host, port, timeout=600)
    c.request("POST", "/v1/chat/completions", body, {"Content-Type": "application/json"})
    r = c.getresponse()
    d = r.read().decode("utf-8", "replace")
    c.close()
    if r.status != 200:
        raise RuntimeError(f"HTTP {r.status}: {d[:200]}")
    return json.loads(d)["choices"][0]["message"]["content"]

check_prompt = "Determinism probe: name the first five prime numbers separated by commas."
want = ask(check_prompt, max_tokens=20)
for cy in range(cycles):
    before_refills = count_log("experts lent again while idle")
    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as ex:
        futs = [ex.submit(ask, f"Cycle-{cy}-slot-{s}: " + unit + f" End {cy}-{s}.", 48) for s in range(4)]
        for f in concurrent.futures.as_completed(futs):
            _ = f.result()
    # Poll server log until parked sequences drop (> kv-lend-park-s) and lend_idle() refill finishes (up to 15 s).
    deadline = time.monotonic() + 15.0
    while time.monotonic() < deadline:
        if count_log("experts lent again while idle") > before_refills:
            break
        time.sleep(0.25)
got = ask(check_prompt, max_tokens=20)
if got != want:
    raise SystemExit(f"Greedy drift after lend/exchange race cycles: want={want!r}, got={got!r}")
print(f"[PASS] kv-lend-exchange: {cycles} raise/refill/exchange cycles completed, greedy bit-exact")
PY
  cleanup_server
  check_server_log_clean "$log" "kv-lend-exchange"
  grep -q "qwen38: KV lending: KV limit ->" "$log" || {
    echo "[FAIL] kv-lend-exchange: no lend_raise logged in $log (increase prompt size or lower --kv-lend-keep)" >&2
    return 1
  }
  grep -q "experts lent again while idle" "$log" || {
    echo "[FAIL] kv-lend-exchange: no lend_idle refill logged in $log (check --kv-lend-park-s)" >&2
    return 1
  }
  check_new_kernel_faults "$before" "$after" "kv-lend-exchange"
  echo "[PASS] Gate 5 (kv-lend-exchange) clean"
}

case "$GATE" in
  snap-evict)       gate_snap_evict ;;
  health-ready)     gate_health_ready ;;
  uaf-abort)        gate_uaf_abort ;;
  kv-lend-warmup)   gate_kv_lend_warmup ;;
  kv-lend-exchange) gate_kv_lend_exchange ;;
  all)
    gate_health_ready
    gate_snap_evict
    gate_uaf_abort
    gate_kv_lend_warmup
    gate_kv_lend_exchange
    echo "=== ALL 5 GPU GATES PASSED (logs in $OUT_DIR) ==="
    ;;
  *)
    echo "Usage: $0 [snap-evict|health-ready|uaf-abort|kv-lend-warmup|kv-lend-exchange|all]" >&2
    exit 2
    ;;
esac
