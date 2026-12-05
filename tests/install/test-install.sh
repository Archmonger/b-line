#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
# Tests for scripts/install.sh on fake machines (fake PCI tree, fake docker / hf / build / bake / serve; no GPU, no
# downloads, no sudo). Host only.   tests/install/test-install.sh WORKDIR
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd); REPO=$(cd "$HERE/../.." && pwd)
W=$(realpath -m "${1:?WORKDIR}"); mkdir -p "$W"
PASS=0 FAIL=0
chk() { local n=$1; shift; if "$@" >/dev/null 2>&1; then PASS=$((PASS+1)); echo "PASS  $n"; else FAIL=$((FAIL+1)); echo "FAIL  $n"; fi; }
has() { grep -qF -- "$1" <<<"$OUT"; }           # OUT contains
hasnt() { ! grep -qF -- "$1" <<<"$OUT"; }
machine() {  # machine NAME N [RAM]  -> sets D
  D=$("$HERE/make-fake-machine.sh" "$W/$1" "$2" "${3:-256}")
  # sha manifests that match what the fake hf writes
  ( cd "$D/data" && mkdir t && cd t
    for i in 1 2; do head -c 4096 /dev/zero | tr '\0' "$i" > "model-0000$i-of-00002.safetensors"; done
    sha256sum model-0000*.safetensors > ../qwen4-35b-a3b.sha256; head -c 20000000 /dev/zero > model.safetensors
    sha256sum model.safetensors > ../qwen4-35b-a3b-dflash2.sha256; cd .. && rm -rf t )
}
inst() {  # inst ARGS...   (runs install.sh on machine $D; output in OUT, status in RC)
  OUT=$(env HOME="$D/home" BLINE_HOME="$D/home/.bline" BLINE_SYSFS="$D/sys" BLINE_OS_RELEASE="$D/os-release" BLINE_MEMINFO="$D/meminfo" \
    BLINE_KERNEL="${KERNEL:-7.0.0-44-generic}" BLINE_SCRIPTS="$D/scripts" BLINE_DATA="$D/data" PATH="$D/bin:$PATH" ONEAPI_ROOT="${ONEAPI:-$D/oneapi}" \
    XEN_ONEAPI=/nonexistent FAKE_CALLS="$D/calls.log" BUILD="$D/build" BLINE_FAKE_LIBS="${LIBS-libze_loader.so.1}" BLINE_FAKE_DISK_GB="${DISK:-500}" \
    BLINE_STAGGER=0 BLINE_TICK=1 BLINE_WAIT=60 FAKE_FAIL_BUILD="${FAILB:-}" BLINE_PROBE_CMD="${BLINE_PROBE_CMD:-}" "$REPO/scripts/install.sh" "$@" 2>&1 </dev/null); RC=$?
}
calls() { grep -c "^$1" "$D/calls.log" 2>/dev/null || true; }
BP=${BLINE_TEST_PORT:-28300}

echo "== syntax"
for f in scripts/install.sh scripts/bline-ctl.sh tests/install/make-fake-machine.sh tests/install/test-install.sh; do chk "bash -n $f" bash -n "$REPO/$f"; done
chk "py_compile router" python3 -I -c "import ast,sys; ast.parse(open('$REPO/scripts/bline-router.py').read())"

echo "== dry-run plans (nothing may be written)"
for n in 1 2 3 5 8; do
  machine "dry$n" "$n"; inst --dry-run --port $BP
  chk "dry-run $n cards: exit 0" test $RC = 0
  chk "dry-run $n cards: $n card(s) listed" has "cards: $n found"
  chk "dry-run $n cards: writes nothing" test -z "$(find "$D/home" -mindepth 1 2>/dev/null)"
  echo "$OUT" > "$W/plan-$n.txt"
done
machine dry1 1; inst --dry-run --port $BP
chk "1 card: one copy on card 0, port $BP, no router" bash -c "grep -q 'copy1: card(s) 0  port $BP' <<<\"\$1\" && ! grep -q 'router: port' <<<\"\$1\"" _ "$OUT"
chk "1 card: serve-1card plan" has "serve-1card.sh --api-key-file KEY"
chk "1 card: measured speed shown (334)" has "1 user 334 tok/s"
machine dry2 2; inst --dry-run --port $BP
chk "2 cards: one 2-card copy 0,1, no router" bash -c "grep -q 'copy1: card(s) 0,1  port $BP' <<<\"\$1\" && ! grep -q 'router: port' <<<\"\$1\"" _ "$OUT"
chk "2 cards: serve-2card plan" has "serve-2card.sh --api-key-file KEY"
machine dry3 3; inst --dry-run --port $BP
chk "3 cards: copy1 0,1 + copy2 card 2, router on $BP" bash -c "grep -q 'copy1: card(s) 0,1  port $((BP+1))' <<<\"\$1\" && grep -q 'copy2: card(s) 2  port $((BP+2))' <<<\"\$1\" && grep -q 'router: port $BP' <<<\"\$1\"" _ "$OUT"
chk "3 cards: each copy has its own log and KV spill folder" bash -c "grep -q 'copy1: .*logs/copy1.log  KV spill .*spill/copy1' <<<\"\$1\" && grep -q 'copy2: .*logs/copy2.log  KV spill .*spill/copy2' <<<\"\$1\"" _ "$OUT"
chk "3 cards: estimate marked unmeasured" has "ESTIMATE ONLY, not measured"
chk "3 cards: router command lists both copies" has "--backend http://127.0.0.1:$((BP+1)) --backend http://127.0.0.1:$((BP+2))"
machine dry5 5; inst --dry-run --port $BP
chk "5 cards: 2+2+1 copies" bash -c "for l in 'copy1: card(s) 0,1' 'copy2: card(s) 2,3' 'copy3: card(s) 4  '; do grep -q \"\$l\" <<<\"\$1\" || exit 1; done" _ "$OUT"
machine dry8 8; inst --dry-run --port $BP
chk "8 cards: four 2-card copies" bash -c "for l in 'copy1: card(s) 0,1' 'copy2: card(s) 2,3' 'copy3: card(s) 4,5' 'copy4: card(s) 6,7'; do grep -q \"\$l\" <<<\"\$1\" || exit 1; done; ! grep -q 'copy5' <<<\"\$1\"" _ "$OUT"
chk "8 cards: 4 x 2 estimate about 4,488" has "about 4488 tok/s"
inst --dry-run --port $BP --copies-of 1
singles() { local i; for i in 0 1 2 3 4 5 6 7; do grep -q "copy$((i+1)): card(s) $i  port $((BP+i+1))" <<<"$OUT" || return 1; done; }
chk "8 cards --copies-of 1: eight 1-card copies" singles
chk "8 cards --copies-of 1: estimate about 6,184" has "about 6184 tok/s"
machine dry3 3; inst --dry-run --port $BP --copies-of 1
chk "3 cards --copies-of 1: three 1-card copies" bash -c "grep -q 'copy3: card(s) 2  port $((BP+3))' <<<\"\$1\"" _ "$OUT"
machine dry8 8; inst --dry-run --port $BP --cards 4
chk "--cards 4 of 8: two copies" bash -c "grep -q 'copy2: card(s) 2,3' <<<\"\$1\" && ! grep -q 'copy3' <<<\"\$1\"" _ "$OUT"
machine dry12 12; inst --dry-run --port $BP
chk "12 cards: default uses the first 8, says so" bash -c "grep -q 'using the first 8' <<<\"\$1\" && grep -q 'copy4: card(s) 6,7' <<<\"\$1\" && ! grep -q 'copy5' <<<\"\$1\"" _ "$OUT"
inst --dry-run --port $BP --cards 12
chk "12 cards with --cards 12: six 2-card copies" bash -c "grep -q 'copy6: card(s) 10,11' <<<\"\$1\"" _ "$OUT"
machine dry8ram 8 70; inst --dry-run --port $BP
chk "8 cards, 70 GiB RAM: only 2 copies fit (21 GB table each), warned" bash -c "grep -q 'room for 2 server copies' <<<\"\$1\" && grep -q 'RAM allows only 2 copies' <<<\"\$1\"" _ "$OUT"
chk "dry-run explains the downloads (model, drafter licence note)" bash -c "grep -q 'publishes no licence' <<<\"\$1\" && grep -q '849378c8db0d' <<<\"\$1\" && grep -q 'cb9d9b218715' <<<\"\$1\"" _ "$OUT"

echo "== checks that stop with a plain message"
machine bad "1"; KERNEL=6.8.0-31-generic inst --dry-run
chk "old kernel stops" bash -c "[ $RC != 0 ] && grep -q 'kernel 6.8.0-31-generic is too old' <<<\"\$1\"" _ "$OUT"
machine bad0 0; inst --dry-run
chk "no card stops, names the PCI id to look for" bash -c "[ $RC != 0 ] && grep -q 'no Arc Pro B70' <<<\"\$1\"" _ "$OUT"
machine badram 2 24; inst --dry-run
chk "too little RAM stops (needs 29 GiB)" bash -c "[ $RC != 0 ] && grep -q 'at least 29 GiB' <<<\"\$1\"" _ "$OUT"
machine baddisk 2; DISK=50 inst --dry-run
chk "too little disk stops with the numbers" bash -c "[ $RC != 0 ] && grep -q 'GiB are needed' <<<\"\$1\"" _ "$OUT"
CUR_W=4 machine badw 2; inst --dry-run
chk "slot x4 is explained" has "runs at x4"
SWITCHED=1 machine sw 2; inst --dry-run --port $BP
chk "card behind its own switch: slot link read at the root port (x8 16 GT/s), no false x1 warning" bash -c "grep -q 'slot link x8 (up to x8, 16.0 GT/s PCIe)' <<<\"\$1\" && ! grep -q 'runs at x1' <<<\"\$1\"" _ "$OUT"
EXTRA_B60=1 machine bad60 1; inst --dry-run --port $BP
chk "a 24 GB Arc Pro B60 is found, named and not used" bash -c "grep -q 'cards: 1 found' <<<\"\$1\" && grep -q 'Arc Pro B60 (24 GB)' <<<\"\$1\"" _ "$OUT"
machine busy 1; ( python3 -I -m http.server $BP --bind 127.0.0.1 >/dev/null 2>&1 & echo $! > "$W/busy.pid" ); sleep 0.7; inst --dry-run --port $BP
chk "busy port stops" bash -c "[ $RC != 0 ] && grep -q \"port $BP is already in use\" <<<\"\$1\"" _ "$OUT"; kill "$(cat "$W/busy.pid")" 2>/dev/null
machine noone 1; ONEAPI=$W/empty-oneapi inst --dry-run --port $BP
chk "oneAPI missing: explains the official apt route and asks before sudo" bash -c "grep -q 'oneAPI 2026.2 (Intel' <<<\"\$1\" && grep -q 'apt.repos.intel.com/oneapi' <<<\"\$1\" && grep -q 'intel-oneapi-compiler-dpcpp-cpp-2026.2' <<<\"\$1\" && grep -q 'would ask before sudo' <<<\"\$1\"" _ "$OUT"
ONEAPI=$W/empty-oneapi inst --yes --port $BP
chk "oneAPI missing, no terminal, no --sudo: stops before any sudo" bash -c "[ $RC != 0 ] && grep -q 'No terminal to ask on' <<<\"\$1\" && grep -q 'resumes here' <<<\"\$1\"" _ "$OUT"
chk "oneAPI missing: the finished runtime steps are remembered" grep -qx 'done:checks' "$D/home/.bline/state"
machine noloader 1; LIBS="" inst --dry-run --port $BP
chk "no Level Zero loader: plans a build from source, no sudo" bash -c "grep -q 'builds Intel' <<<\"\$1\" && grep -q 'build-ze-loader.sh' <<<\"\$1\"" _ "$OUT"

echo "== files already on disk (--model-dir, found by content)"
machine md 2
mkdir -p "$D/home/my/files/foo" "$D/home/my/files/bar" "$D/home/my/files/junk" "$D/home/my/files/half"
( cd "$D/home/my/files"
  PATH="$D/bin:$PATH" FAKE_CALLS=/dev/null hf download x/Qwen4-35B-A3B --local-dir foo; PATH="$D/bin:$PATH" FAKE_CALLS=/dev/null hf download x/Qwen4-35B-A3B-Dflash2 --local-dir bar
  echo '{"architectures":["LlamaForCausalLM"]}' > junk/config.json
  PATH="$D/bin:$PATH" FAKE_CALLS=/dev/null hf download x/Qwen4-35B-A3B --local-dir half; rm half/model-00002-of-00002.safetensors )
inst --dry-run --port $BP --model-dir "$D/home/my/files"
chk "finds the BF16 source and the drafter by content, in any folder name" bash -c "grep -q 'BF16 source found: .*/foo' <<<\"\$1\" && grep -q 'drafter: found .*/bar' <<<\"\$1\" && ! grep -q 'will download' <<<\"\$1\"" _ "$OUT"
chk "an incomplete copy is reported and not used" has "half: looks like a partial-bf16"
chk "no download planned when files are given" hasnt "plan: hf"
chk "--model-dir: checksums compared (warns, not stops, on other revisions)" has "sha256"
mkdir -p "$D/home/my/baked"; cp "$D/home/my/files/foo/model.safetensors.index.json" "$D/home/my/baked/"; : > /dev/null
printf '{"architectures":["Qwen4MoeForConditionalGeneration"],"quantization_config":{"quant_method":"auto-round","bits":4}}' > "$D/home/my/baked/config.json"; head -c 4096 /dev/zero > "$D/home/my/baked/model-00001-of-00002.safetensors"; head -c 4096 /dev/zero > "$D/home/my/baked/model-00002-of-00002.safetensors"
inst --dry-run --port $BP --model-dir "$D/home/my/baked"
chk "a baked folder: no download, no bake" bash -c "grep -q 'baked 4-bit model found' <<<\"\$1\" && grep -q 'baked model ready' <<<\"\$1\"" _ "$OUT"

echo "== real run on a fake 3-card machine: resume, restart, stop, uninstall"
machine e2e 3; K=$D/home/.bline/api-key; FAILB=$D/fail-once; touch "$FAILB"
inst --yes --port $((BP+10))
chk "first run fails in the build step and says how to resume" bash -c "[ $RC != 0 ] && grep -q 'the build failed' <<<\"\$1\" && grep -q 'stopped in step' <<<\"\$1\"" _ "$OUT"
chk "driver was fetched once before the failure" test "$(calls get-neo)" = 1
inst --yes --port $((BP+10)); echo "$OUT" > "$W/e2e-run2.txt"
chk "second run completes" test $RC = 0
chk "resume: driver not fetched again" test "$(calls get-neo)" = 1
chk "resume: 'driver already unpacked' shown" has "driver already unpacked"
chk "build ran twice in all (failed once, then ok)" test "$(calls build)" = 2
chk "build was called with --test" grep -q "^build --test" "$D/calls.log"
chk "model downloaded at the pinned revisions (one call each)" bash -c "grep -c '^hf download Qwen/Qwen4-35B-A3B --revision 849378c8db0d' '$D/calls.log' | grep -qx 1 && grep -c '^hf download RadixArk/Qwen4-35B-A3B-Dflash2 --revision cb9d9b21871526620506c9a6fb4d3f5ffff1bdc7' '$D/calls.log' | grep -qx 1"
chk "bake ran once, on the downloaded files" test "$(calls bake)" = 1
chk "copy1 on cards 0,1 (serve-2card) port $((BP+11)), key file and spill dir passed" grep -q "^serve-2card CARDS=0,1 PORT=$((BP+11)) .*--api-key-file $K --kv-spill-dir $D/home/.bline/spill/copy1" "$D/calls.log"
chk "copy2 on card 2 (serve-1card) port $((BP+12))" grep -q "^serve-1card CARD=2 PORT=$((BP+12)) " "$D/calls.log"
chk "the copies got the baked model and the drafter" grep -q "MODEL=$D/home/models/qwen4-35b-a3b-w4 DRAFTER=$D/home/models-src/Qwen4-35B-A3B-Dflash2" "$D/calls.log"
chk "key file is mode 600" test "$(stat -c %a "$K")" = 600
chk "the key is never printed" hasnt "$(cat "$K")"
chk "final text: URL, key path, stop/start" bash -c "grep -q 'http://127.0.0.1:$((BP+10))/v1' <<<\"\$1\" && grep -q 'in the file $K' <<<\"\$1\" && grep -q 'bline-ctl.sh stop' <<<\"\$1\" && grep -q 'bline-ctl.sh start' <<<\"\$1\"" _ "$OUT"
chk "smoke test answered through the router" has "smoke test: the model answered"
chk "no key -> refused at the router" has "no key -> refused (401)"
H=(-H @"$D/home/.bline/hdr/auth")
chk "router serves /v1/models with the key" bash -c "curl -fsS -m 5 -H @'$D/home/.bline/hdr/auth' http://127.0.0.1:$((BP+10))/v1/models | grep -q qwen4-35b-a3b"
CTL="env BLINE_HOME=$D/home/.bline BLINE_TICK=1 BLINE_STAGGER=0 BLINE_STOP_WAIT=3 $REPO/scripts/bline-ctl.sh"
chk "ctl status: all healthy" $CTL status
# kill copy2 hard: the supervisor must bring it back
pid=$(cat "$D/home/.bline/run/copy2.pid"); kill -9 -- "-$pid" 2>/dev/null || kill -9 "$pid"; sleep 0.5
chk "copy2 is down after kill" bash -c "! curl -fsS -m 2 http://127.0.0.1:$((BP+12))/health"
for _ in $(seq 1 15); do curl -fsS -m 2 http://127.0.0.1:$((BP+12))/health >/dev/null 2>&1 && break; sleep 1; done
chk "supervisor restarted copy2" curl -fsS -m 2 http://127.0.0.1:$((BP+12))/health
chk "router still answers after the restart" bash -c "curl -fsS -m 5 -H @'$D/home/.bline/hdr/auth' http://127.0.0.1:$((BP+10))/v1/models"
inst --yes --port $((BP+10))
chk "third run is idempotent: nothing fetched, built, baked again" bash -c "[ $RC = 0 ] && [ '$(calls get-neo)' = 1 ] && [ '$(calls bake)' = 1 ] && [ '$(calls build)' = 2 ] && [ \$(grep -c '^hf ' '$D/calls.log') = 2 ]"
chk "third run: copies kept answering (restarted with the same layout)" curl -fsS -m 2 http://127.0.0.1:$((BP+11))/health
$CTL stop >/dev/null 2>&1
chk "ctl stop: ports closed" bash -c "! curl -fsS -m 2 http://127.0.0.1:$((BP+10))/health && ! curl -fsS -m 2 http://127.0.0.1:$((BP+11))/health && ! curl -fsS -m 2 http://127.0.0.1:$((BP+12))/health"
$CTL start >/dev/null 2>&1; for _ in $(seq 1 20); do $CTL status >/dev/null 2>&1 && break; sleep 1; done
chk "ctl start brings everything back" $CTL status
inst --uninstall --dry-run
chk "uninstall --dry-run lists what goes and keeps the models" bash -c "grep -q 'keep model files' <<<\"\$1\" && grep -q 'remove $D/neo-26.44.40734.8\|remove $D/home/neo-26.44.40734.8' <<<\"\$1\"" _ "$OUT"
chk "uninstall --dry-run changed nothing" bash -c "test -e '$D/home/.bline/layout' && test -e '$D/home/neo-26.44.40734.8'"
inst --uninstall --yes
chk "uninstall: servers stopped" bash -c "! curl -fsS -m 2 http://127.0.0.1:$((BP+10))/health"
chk "uninstall: added driver folder, build dir, state, key removed" bash -c "[ ! -e '$D/home/neo-26.44.40734.8' ] && [ ! -e '$D/build' ] && [ ! -e '$D/home/.bline' ]"
chk "uninstall: model files kept" bash -c "[ -f '$D/home/models/qwen4-35b-a3b-w4/config.json' ] && [ -f '$D/home/models-src/Qwen4-35B-A3B/config.json' ]"

machine pr 2; BLINE_PROBE_CMD="printf 'card 0: x\n'" inst --yes --port $((BP+50))
chk "probe sees fewer cards than PCI: warned, still serves" bash -c "grep -q 'Level Zero shows 1 card(s), PCI shows 2' <<<\"\$1\"" _ "$OUT"
BLINE_HOME=$D/home/.bline "$REPO/scripts/bline-ctl.sh" stop >/dev/null 2>&1
echo "== sha mismatch stops; --purge-models; existing files are not removed"
machine sha 1; echo "0000000000000000000000000000000000000000000000000000000000000000  model-00001-of-00002.safetensors" > "$D/data/qwen4-35b-a3b.sha256"
inst --yes --port $((BP+20))
chk "wrong sha256 stops with what to do" bash -c "[ $RC != 0 ] && grep -q 'does not match its sha256\|do(es)\? not match\|a file does not match its sha256' <<<\"\$1\"" _ "$OUT"
machine one 1; inst --yes --port $((BP+30))
chk "1-card real run: single copy, no router, smoke test ok" bash -c "[ $RC = 0 ] && grep -q 'one copy: no router needed' <<<\"\$1\" && grep -q 'smoke test: the model answered' <<<\"\$1\"" _ "$OUT"
chk "1-card run: serve-1card CARD=0 on the port itself" grep -q "^serve-1card CARD=0 PORT=$((BP+30)) " "$D/calls.log"
mkdir -p "$D/home/keepme"; : > "$D/home/keepme/mine"
inst --uninstall --yes --purge-models
chk "purge: downloaded and baked model files removed" bash -c "[ ! -e '$D/home/models-src/Qwen4-35B-A3B' ] && [ ! -e '$D/home/models/qwen4-35b-a3b-w4' ] && [ ! -e '$D/home/models-src/Qwen4-35B-A3B-Dflash2' ]"
chk "purge: nothing else of the user's touched" test -e "$D/home/keepme/mine"
machine own 1; mkdir -p "$D/home/my"; ( cd "$D/home/my"; PATH="$D/bin:$PATH" FAKE_CALLS=/dev/null hf download x/Qwen4-35B-A3B --local-dir bf; PATH="$D/bin:$PATH" FAKE_CALLS=/dev/null hf download x/Qwen4-35B-A3B-Dflash2 --local-dir dr )
inst --yes --port $((BP+40)) --model-dir "$D/home/my"; inst --uninstall --yes --purge-models
chk "files given with --model-dir are never deleted, even with --purge-models" bash -c "[ -f '$D/home/my/bf/config.json' ] && [ -f '$D/home/my/dr/model.safetensors' ]"
chk "own files: the BF16 source was baked, not downloaded" bash -c "[ \$(grep -c '^hf ' '$D/calls.log') = 0 ] && grep -q '^bake SRC=$D/home/my/bf ' '$D/calls.log'"

echo
echo "$PASS passed, $FAIL failed"
pkill -f "$W/.*fake-backend" 2>/dev/null; pkill -f "fake-backend.py --port" 2>/dev/null
[ $FAIL = 0 ]
