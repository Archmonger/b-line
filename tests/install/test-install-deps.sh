#!/usr/bin/env bash
# Host test for scripts/install-deps.sh: no root, no network, no apt. Fake apt-get / dpkg / curl on PATH log their calls.
#   tests/install/test-install-deps.sh
set -u
R=$(cd "$(dirname "$0")/../.." && pwd)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/bin" "$W/etc/apt/sources.list.d"
echo "deb https://apt.repos.intel.com/oneapi all main" > "$W/etc/apt/sources.list.d/a.list"
echo "deb https://ppa.launchpadcontent.net/kobuk-team/intel-graphics/ubuntu x main" >> "$W/etc/apt/sources.list.d/a.list"
cat > "$W/bin/sudo" <<'X'
#!/bin/sh
exec "$@"
X
cat > "$W/bin/apt-get" <<'X'
#!/bin/sh
echo "apt-get $*" >> "$FAKE/calls.log"
X
cat > "$W/bin/apt-cache" <<'X'
#!/bin/sh
# INDEX=1: every locked version is "in the index" (so no .deb fetch is needed)
[ -n "${INDEX:-}" ] && awk -v p="$2" '$1==p{print " "p" | "$2" | x"}' "$FAKE/lock"
exit 0
X
sed 's/^ *//' "$R/docker/deps.lock" > "$W/lock"
cat > "$W/bin/curl" <<'X'
#!/bin/sh
echo "curl $*" >> "$FAKE/calls.log"
exit 22
X
cat > "$W/bin/dpkg" <<'X'
#!/bin/sh
# dpkg --compare-versions A gt B  (sort -V is enough for these versions)
[ "$1" = --compare-versions ] || exit 2
[ "$2" != "$4" ] && [ "$(printf '%s\n%s\n' "$2" "$4" | sort -V | tail -1)" = "$2" ]
X
cat > "$W/bin/dpkg-query" <<'X'
#!/bin/sh
# dpkg-query -W -f=... PKG : "ii VERSION" lines come from $FAKE/installed ("pkg version")
for p in "$@"; do :; done
v=$(awk -v p="$p" '$1==p{print $2}' "$FAKE/installed")
[ -n "$v" ] && printf 'ii %s' "$v"
exit 0
X
chmod +x "$W/bin/"*
fail=0
chk() { local n=$1; shift; if "$@"; then echo "ok    $n"; else echo "FAIL  $n"; fail=1; fi; }
run() {  # run ARGS... ; installed packages in $W/installed; env XEN_* passed through. Output in OUT, status RC.
  : > "$W/calls.log"; rm -f "$W/etc/apt/preferences.d/xenithium-deps.pref"; mkdir -p "$W/etc/apt/preferences.d"
  OUT=$(FAKE=$W PATH="$W/bin:$PATH" XEN_DEPS_ETC=$W/etc XEN_DEPS_RETRY_SLEEP=0 "$R/scripts/install-deps.sh" "$@" 2>&1); RC=$?
}
pins() { cat "$W/etc/apt/preferences.d/xenithium-deps.pref" 2>/dev/null; }

# 1 newer runtime installed (26.44, as on ufaf0052's host): kept, nothing downloaded, nothing downgraded, nothing pinned down
cat > "$W/installed" <<'X'
libze1 1.34.0-1~26.04~ppa1
libze-dev 1.34.0-1~26.04~ppa1
libze-intel-gpu1 26.44.40734.8-0
intel-opencl-icd 26.44.40734.8-0
intel-ocloc 26.44.40734.8-0
libigc2 2.43.9
libigdfcl2 2.43.9
libigdgmm12 22.10.2-1~26.04~ppa1
X
run
chk "newer runtime installed: succeeds" test $RC = 0
chk "newer runtime installed: says it keeps it" grep -q 'libze-intel-gpu1 26.44.40734.8-0 is installed and newer than the lock.s 26.35.39758.17-1~26.04~ppa1: keeping it' <<<"$OUT"
chk "newer runtime installed: no download" bash -c '! grep -q "^curl" "$1/calls.log"' _ "$W"
chk "newer runtime installed: apt never told to downgrade" bash -c '! grep -q -- "--allow-downgrades" "$1/calls.log" && grep -q "^apt-get install.* libze1" "$1/calls.log"' _ "$W"
chk "newer runtime installed: not pinned back to 26.35" bash -c '! grep -q "26.35" "$1" && grep -q . "$1"' _ "$W/etc/apt/preferences.d/xenithium-deps.pref"
chk "newer runtime installed: the rest is still pinned (oneAPI)" bash -c 'grep -q "^Package: intel-oneapi" "$1"' _ "$W/etc/apt/preferences.d/xenithium-deps.pref"

# 2 --allow-downgrade is the explicit way back: the locked build is fetched and apt may downgrade
INDEX=1 run --allow-downgrade; cp "$W/etc/apt/preferences.d/xenithium-deps.pref" "$W/pins.dg" 2>/dev/null
chk "--allow-downgrade: apt is told it may downgrade" grep -q -- "--allow-downgrades" "$W/calls.log"
chk "--allow-downgrade: pinned to the lock again" grep -q 26.35.39758.17 "$W/pins.dg"

# 3 nothing installed, PPA file store down: bounded tries, then stops with the apt route
: > "$W/installed"
start=$SECONDS; run
chk "PPA down: stops with an error" test $RC != 0
chk "PPA down: at most 3 tries per source (PPA store only here)" test "$(grep -c '^curl' "$W/calls.log")" -le 3
chk "PPA down: well inside the 2 minute bound" test $((SECONDS - start)) -lt 20
chk "PPA down: names Intel's apt repository route" bash -c 'grep -q "intel-oneapi-compiler-dpcpp-cpp-2026.2" <<<"$1" && grep -q "stopping here instead of retrying" <<<"$1"' _ "$OUT"
chk "PPA down: apt install never ran" bash -c '! grep -q "^apt-get install.* libze1" "$1/calls.log"' _ "$W"
XEN_DEPS_FETCH_BUDGET=0 run
chk "budget 0: no download is attempted at all" bash -c '[ "$(grep -c "^curl" "$1/calls.log")" = 0 ] && [ "$2" != 0 ]' _ "$W" "$RC"

# 4 stopped mid-run (PPA down, then Ctrl-C): what this run added is removed; what was there before stays
# 4a fresh machine: no sources yet; the run adds the sources, the keyrings and the pin file, then the fetch fails
W2=$W/fresh; mkdir -p "$W2/etc/apt/sources.list.d" "$W2/etc/apt/preferences.d"
: > "$W/installed"
cat > "$W/bin/gpg" <<'X'
#!/bin/sh
cat
X
cat > "$W/bin/tee" <<'X'
#!/bin/sh
# keyrings would land in /usr/share/keyrings: redirect them into the test folder
f=$1; case "$f" in /usr/share/keyrings/*) f=$FAKE/keyrings/$(basename "$f");; esac
mkdir -p "$FAKE/keyrings"; exec /usr/bin/tee "$f"
X
chmod +x "$W/bin/gpg" "$W/bin/tee"
: > "$W/calls.log"
OUT=$(FAKE=$W PATH="$W/bin:$PATH" VERSION_CODENAME=resolute XEN_DEPS_ETC=$W2/etc XEN_DEPS_RETRY_SLEEP=0 XEN_DEPS_FETCH_BUDGET=0 "$R/scripts/install-deps.sh" 2>&1); RC=$?
chk "stopped run (fetch fails): non-zero" test $RC != 0
chk "stopped run: added kobuk PPA source removed" bash -c '! ls "$1"/etc/apt/sources.list.d/*.list >/dev/null 2>&1' _ "$W2"
chk "stopped run: pin file removed" test ! -e "$W2/etc/apt/preferences.d/xenithium-deps.pref"
chk "stopped run: says what it removed" grep -q "removed the apt sources / pin file this run added" <<<"$OUT"
# 4b a pin file that existed before is put back as it was; a source that existed before is not touched
echo "Package: keepme" > "$W2/etc/apt/preferences.d/xenithium-deps.pref"
echo "deb https://ppa.launchpadcontent.net/kobuk-team/intel-graphics/ubuntu x main" > "$W2/etc/apt/sources.list.d/mine.list"
OUT=$(FAKE=$W PATH="$W/bin:$PATH" VERSION_CODENAME=resolute XEN_DEPS_ETC=$W2/etc XEN_DEPS_RETRY_SLEEP=0 XEN_DEPS_FETCH_BUDGET=0 "$R/scripts/install-deps.sh" 2>&1); RC=$?
chk "stopped run: earlier pin file restored" grep -qx "Package: keepme" "$W2/etc/apt/preferences.d/xenithium-deps.pref"
chk "stopped run: a source that was already there stays" test -s "$W2/etc/apt/sources.list.d/mine.list"
chk "stopped run: only the oneAPI source this run added is gone" bash -c '[ "$(ls "$1"/etc/apt/sources.list.d | wc -l)" = 1 ]' _ "$W2"
# 4c SIGTERM mid-run: a slow fake apt-get lets us interrupt after the pins are written
rm -rf "$W2"; mkdir -p "$W2/etc/apt/sources.list.d" "$W2/etc/apt/preferences.d"
cat > "$W/bin/apt-get" <<'X'
#!/bin/sh
echo "apt-get $*" >> "$FAKE/calls.log"
[ -n "${SLOW:-}" ] && case "$*" in install*libze1*) echo started > "$FAKE/slow.started"; sleep 1;; esac
exit 0
X
chmod +x "$W/bin/apt-get"; rm -f "$W/slow.started"
INDEX=1 SLOW=1 FAKE=$W PATH="$W/bin:$PATH" VERSION_CODENAME=resolute XEN_DEPS_ETC=$W2/etc "$R/scripts/install-deps.sh" >"$W/int.out" 2>&1 &
pid=$!
for i in $(seq 1 50); do [ -e "$W/slow.started" ] && break; sleep 0.1; done
chk "interrupt: pins were written before the interrupt" test -s "$W2/etc/apt/preferences.d/xenithium-deps.pref"
kill -TERM $pid 2>/dev/null
wait $pid; irc=$?
chk "interrupt: exits 143 (SIGTERM; a background shell ignores SIGINT, a terminal Ctrl-C runs the same trap)" test $irc = 143
chk "interrupt: pin file gone" test ! -e "$W2/etc/apt/preferences.d/xenithium-deps.pref"
chk "interrupt: sources gone" bash -c '! ls "$1"/etc/apt/sources.list.d/*.list >/dev/null 2>&1' _ "$W2"

echo; [ $fail = 0 ] && echo "install-deps tests: all passed" || echo "install-deps tests: FAILURES"
exit $fail
