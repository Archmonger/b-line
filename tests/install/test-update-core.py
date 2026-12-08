#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
# Tests for the update primitives in scripts/bline_update_lib.py. Host only: no GPU, no network, no sudo.
#   PYTHONDONTWRITEBYTECODE=1 python3 -I tests/install/test-update-core.py [WORKDIR]
# Section 1: version, repo-clean, disk preflight, lock, snapshot. Section 2: git/tarball/rollback.
# Section 3: engine staging, smoke test primitives.
import hashlib, importlib.util, json, os, shutil, subprocess, sys, tarfile, tempfile, time

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
spec = importlib.util.spec_from_file_location("bline_update_lib", os.path.join(REPO, "scripts", "bline_update_lib.py"))
LIB = importlib.util.module_from_spec(spec)
spec.loader.exec_module(LIB)

WORK = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp(prefix="ux4-core-"))
os.makedirs(WORK, exist_ok=True)
PASS = FAIL = 0


def check(name, cond):
    global PASS, FAIL
    if cond:
        PASS += 1
        print("PASS  %s" % name)
    else:
        FAIL += 1
        print("FAIL  %s" % name)


def sh(*args, **kw):
    return subprocess.run(args, capture_output=True, text=True, **kw)


def mkgit(path, files):
    """A git repository at path with the given {relpath: content} committed."""
    os.makedirs(path, exist_ok=True)
    for rel, content in files.items():
        fp = os.path.join(path, rel)
        os.makedirs(os.path.dirname(fp), exist_ok=True)
        with open(fp, "w") as f:
            f.write(content)
    sh("git", "-C", path, "init", "-q")
    sh("git", "-C", path, "config", "user.email", "t@t")
    sh("git", "-C", path, "config", "user.name", "t")
    sh("git", "-C", path, "add", "-A")
    sh("git", "-C", path, "commit", "-qm", "seed")
    return path


def sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


print("== section 1: version, repo-clean, disk preflight, lock, snapshot")

# current_version: git HEAD, else VERSION file, else BLINE_BAKED_REV
g1 = mkgit(os.path.join(WORK, "g1"), {"a.txt": "x"})
head = sh("git", "-C", g1, "rev-parse", "HEAD").stdout.strip()
check("current_version: git HEAD sha when .git exists", LIB.current_version(g1) == head)
n1 = os.path.join(WORK, "nogit")
os.makedirs(n1)
open(os.path.join(n1, "VERSION"), "w").write("v9.9.9-bline\n")
check("current_version: VERSION file without .git", LIB.current_version(n1) == "v9.9.9-bline")
os.makedirs(os.path.join(WORK, "empty-nogit"), exist_ok=True)
os.environ["BLINE_BAKED_REV"] = "deadbeef"
check("current_version: BLINE_BAKED_REV fallback without .git or VERSION", LIB.current_version(os.path.join(WORK, "empty-nogit")) == "deadbeef")

# check_repo_clean: clean passes, a dirty tracked file is refused with the exact message
clean, msg = LIB.check_repo_clean(g1)
check("check_repo_clean: clean repo passes", clean and msg == "")
with open(os.path.join(g1, "a.txt"), "w") as f:
    f.write("changed")
clean, msg = LIB.check_repo_clean(g1)
check("check_repo_clean: dirty tracked file refused with the exact message",
      not clean and msg == "uncommitted changes in %s; commit or stash them before updating" % g1)
sh("git", "-C", g1, "checkout", "-q", "--", "a.txt")

# check_free_disk: names every number; BLINE_FAKE_DISK_GB is the test hook
os.environ["BLINE_FAKE_DISK_GB"] = "3"
check("free_gib: BLINE_FAKE_DISK_GB hook", LIB.free_gib(WORK) == 3.0)
ok, msg = LIB.check_free_disk(WORK, 10, "snapshot ~1 GiB + staged engine ~7 GiB")
check("check_free_disk: refuses with the numbers named",
      not ok and "3.0 GiB free" in msg and "10.0 GiB" in msg and "2 GiB spare" in msg)
ok, _ = LIB.check_free_disk(WORK, 2, "x")
check("check_free_disk: enough room passes", ok)
del os.environ["BLINE_FAKE_DISK_GB"]

# lock: contention exits 2 naming the holder; a leftover lock file is reclaimed
home = os.path.join(WORK, "home1")
fd = LIB.acquire_update_lock(home)
try:
    LIB.acquire_update_lock(home)
    check("lock: second holder refused", False)
except LIB.UpdateError as e:
    check("lock: second holder refused with exit code 2 and the holder PID",
          e.code == LIB.EXIT_PREFLIGHT and str(os.getpid()) in str(e))
os.close(fd)
fd2 = LIB.acquire_update_lock(home)
check("lock: released lock can be taken again", fd2 is not None)
os.close(fd2)
with open(os.path.join(home, "run", "update.lock"), "w") as f:
    f.write("999999999\n")   # a dead holder: flock semantics must reclaim it
fd = LIB.acquire_update_lock(home)
check("lock: leftover lock file with a dead PID is reclaimed", fd is not None)
os.close(fd)

# snapshot: engine files byte-identical, strays left out, state copied, meta recorded
repo = mkgit(os.path.join(WORK, "snaprepo"), {"VERSION": "v1\n", "models/presets/demo.env": "XEN_DEMO=1\n"})
bd = os.path.join(WORK, "build")
os.makedirs(bd)
for name, content in (("xenithium-server", "ENGINE-V1"), ("xenithium-probe", "PROBE-V1"),
                      ("libxenithium_kernels_xl.so", "LIB-V1"), (".bline-prebuilt.json", "{}"),
                      ("junk.o", "not an engine file")):
    open(os.path.join(bd, name), "w").write(content)
for name in ("layout", "state", "copies.env", "settings.meta"):
    open(os.path.join(home, name), "w").write("old %s\n" % name)
snap, meta = LIB.create_snapshot(home, repo, bd, os.path.join(home, "layout"), True)
check("snapshot: created under backups/update-<stamp>", os.path.basename(snap).startswith("update-") and os.path.isdir(snap))
check("snapshot: engine files copied byte-identically",
      all(sha(os.path.join(snap, "build", n)) == sha(os.path.join(bd, n))
          for n in ("xenithium-server", "xenithium-probe", "libxenithium_kernels_xl.so", ".bline-prebuilt.json")))
check("snapshot: non-engine files left out", not os.path.exists(os.path.join(snap, "build", "junk.o")))
check("snapshot: state files copied", all(os.path.isfile(os.path.join(snap, n)) for n in ("layout", "state", "copies.env", "settings.meta")))
check("snapshot: meta.json records commit, repo and was_running",
      LIB.load_snapshot(snap)["commit"] == LIB.current_version(repo)
      and LIB.load_snapshot(snap)["was_running"] is True
      and LIB.load_snapshot(snap)["repo"] == repo)
# a tarball install (no .git): the code itself is snapshotted
tg = os.path.join(WORK, "tarball-src")
os.makedirs(tg)
for rel, content in (("scripts/b70/build.sh", "#!/bin/sh\n"), ("models/presets/demo.env", "XEN_DEMO=1\n")):
    fp = os.path.join(tg, rel)
    os.makedirs(os.path.dirname(fp), exist_ok=True)
    open(fp, "w").write(content)
snap2, meta2 = LIB.create_snapshot(home, tg, bd, os.path.join(home, "layout"), False)
check("snapshot: tarball install snapshots scripts/ and models/presets/",
      not meta2["git"] and os.path.isfile(os.path.join(snap2, "repo", "scripts", "b70", "build.sh"))
      and os.path.isfile(os.path.join(snap2, "repo", "models", "presets", "demo.env")))
check("was_running: False without a tagged supervisor pid", LIB.was_running(home) is False)

print("== section 2: git fast-forward, tarball safety, rollback")


def io_bytes(b):
    import io
    return io.BytesIO(b)


def mkremote(name, files):
    """A bare 'origin' plus a working clone of it (real git, local file transport, no network)."""
    seed = mkgit(os.path.join(WORK, name + "-seed"), files)
    bare = os.path.join(WORK, name + ".git")
    sh("git", "clone", "-q", "--bare", seed, bare)
    clone = os.path.join(WORK, name + "-clone")
    sh("git", "clone", "-q", bare, clone)
    sh("git", "-C", clone, "config", "user.email", "t@t")
    sh("git", "-C", clone, "config", "user.name", "t")
    return bare, clone


def head_of(path):
    return sh("git", "-C", path, "rev-parse", "HEAD").stdout.strip()


V1 = {"VERSION": "v1\n", "scripts/b70/build.sh": "#!/bin/sh\necho v1\n", "models/presets/demo.env": "XEN_DEMO=1\n"}
bare, clone = mkremote("ff", V1)
# a second clone that has not seen v2 yet: it must fast-forward once v2 is pushed
clone2 = os.path.join(WORK, "ff-late")
sh("git", "clone", "-q", bare, clone2)
sh("git", "-C", clone2, "config", "user.email", "t@t")
sh("git", "-C", clone2, "config", "user.name", "t")
# push v2 to the bare origin, then fast-forward clone2
with open(os.path.join(clone, "VERSION"), "w") as f:
    f.write("v2\n")
sh("git", "-C", clone, "add", "-A")
sh("git", "-C", clone, "commit", "-qm", "v2")
sh("git", "-C", clone, "push", "-q", "origin", "HEAD")
v2sha = head_of(clone)
LIB.apply_git_update(clone2)
check("apply_git_update: fast-forward pull succeeds and the tree is v2",
      head_of(clone2) == v2sha and open(os.path.join(clone2, "VERSION")).read() == "v2\n")
check("git_ahead: zero when up to date", LIB.git_ahead(clone2) == 0)

# diverged history: a refusal (exit 2), the local tree untouched
bare_d, cloneD = mkremote("div", V1)
with open(os.path.join(cloneD, "VERSION"), "w") as f:
    f.write("remote-v2\n")
sh("git", "-C", cloneD, "commit", "-aqm", "remote v2")
sh("git", "-C", cloneD, "push", "-q", "origin", "HEAD")
cloneB = os.path.join(WORK, "div-cloneB")
sh("git", "clone", "-q", bare_d, cloneB)
sh("git", "-C", cloneB, "config", "user.email", "t@t")
sh("git", "-C", cloneB, "config", "user.name", "t")
with open(os.path.join(cloneB, "VERSION"), "w") as f:
    f.write("local-v2\n")
sh("git", "-C", cloneB, "commit", "-aqm", "local v2")
localb = head_of(cloneB)
try:
    LIB.apply_git_update(cloneB)
    check("apply_git_update: diverged history refused", False)
except LIB.UpdateError as e:
    check("apply_git_update: diverged history refused with exit 2", e.code == LIB.EXIT_PREFLIGHT)
check("apply_git_update: diverged refusal leaves the tree unchanged",
      head_of(cloneB) == localb and open(os.path.join(cloneB, "VERSION")).read() == "local-v2\n")

# an unreachable remote is a plain failure
os.environ["BLINE_UPDATE_REMOTE"] = "no-such-remote"
try:
    LIB.apply_git_update(cloneB)
    check("apply_git_update: bad remote fails with a message", False)
except LIB.UpdateError as e:
    check("apply_git_update: bad remote fails with a message", "git fetch" in str(e))
del os.environ["BLINE_UPDATE_REMOTE"]

# tarball: a good one swaps scripts/ and models/presets/ atomically; the old trees are kept as .old
tar_src = mkgit(os.path.join(WORK, "tar-src"),
                {"VERSION": "v2\n", "scripts/b70/build.sh": "#!/bin/sh\necho v2\n", "models/presets/demo.env": "XEN_DEMO=1-v2\n"})
sh("git", "-C", tar_src, "archive", "--format=tar", "--prefix=bline-2.0/", "HEAD", "-o", os.path.join(WORK, "rel.tar"))
good_sha = sha(os.path.join(WORK, "rel.tar"))
bare_t, clone_t = mkremote("tar", V1)
olds = LIB.apply_tarball_update(os.path.join(WORK, "rel.tar"), clone_t, good_sha)
check("apply_tarball_update: verified tarball swaps scripts/ and models/presets/",
      open(os.path.join(clone_t, "scripts", "b70", "build.sh")).read() == "#!/bin/sh\necho v2\n"
      and open(os.path.join(clone_t, "models", "presets", "demo.env")).read() == "XEN_DEMO=1-v2\n"
      and os.path.isdir(os.path.join(clone_t, "scripts.old")))
# wrong sha, missing sha for a URL, and local-without-sha (warns, then works)
before = open(os.path.join(clone_t, "scripts", "b70", "build.sh")).read()
try:
    LIB.apply_tarball_update(os.path.join(WORK, "rel.tar"), clone_t, "0" * 64)
    check("apply_tarball_update: wrong sha256 refused", False)
except LIB.UpdateError as e:
    check("apply_tarball_update: wrong sha256 refused with exit 2", e.code == LIB.EXIT_PREFLIGHT)
check("apply_tarball_update: refusal changed nothing", open(os.path.join(clone_t, "scripts", "b70", "build.sh")).read() == before)
try:
    LIB.apply_tarball_update("https://example.invalid/rel.tar", clone_t, None)
    check("apply_tarball_update: URL without --tarball-sha256 refused", False)
except LIB.UpdateError as e:
    check("apply_tarball_update: URL without --tarball-sha256 refused with exit 2", e.code == LIB.EXIT_PREFLIGHT)
LIB.apply_tarball_update(os.path.join(WORK, "rel.tar"), clone_t, None)
check("apply_tarball_update: local tarball without sha warns but proceeds",
      open(os.path.join(clone_t, "scripts", "b70", "build.sh")).read() == "#!/bin/sh\necho v2\n")

# malicious members are refused before anything is extracted
def mk_bad_tar(path, kind):
    with tarfile.open(path, "w") as t:
        if kind == "traversal":
            ti = tarfile.TarInfo("../escape"); ti.size = 2
            t.addfile(ti, io_bytes(b"x\n"))
        elif kind == "symlink":
            ti = tarfile.TarInfo("link"); ti.type = tarfile.SYMTYPE; ti.linkname = "/etc/passwd"
            t.addfile(ti)
        else:
            ti = tarfile.TarInfo("/etc/evil"); ti.size = 1
            t.addfile(ti, io_bytes(b"x"))


for kind in ("traversal", "symlink", "absolute"):
    bad = os.path.join(WORK, "bad-%s.tar" % kind)
    mk_bad_tar(bad, kind)
    try:
        LIB.apply_tarball_update(bad, clone_t, None)
        check("safe_extract_tar: %s member refused" % kind, False)
    except LIB.UpdateError as e:
        check("safe_extract_tar: %s member refused" % kind, e.code == LIB.EXIT_PREFLIGHT)

# rollback on a git repo: HEAD, binaries and state come back byte-identically
rrepo = mkgit(os.path.join(WORK, "rbrepo"), {"VERSION": "v1\n", "scripts/b70/build.sh": "#!/bin/sh\n"})
rhome = os.path.join(WORK, "rbhome")
os.makedirs(os.path.join(rhome, "run"), exist_ok=True)
rbd = os.path.join(WORK, "rbbuild")
os.makedirs(rbd)
open(os.path.join(rbd, "xenithium-server"), "w").write("ENGINE-V1")
open(os.path.join(rhome, "copies.env"), "w").write("XEN_DEMO=1\n")
open(os.path.join(rhome, "layout"), "w").write("repo=%s\n" % rrepo)
snap, _ = LIB.create_snapshot(rhome, rrepo, rbd, os.path.join(rhome, "layout"), False)
bin_sha = sha(os.path.join(rbd, "xenithium-server"))
rrepo_v1 = head_of(rrepo)
# the "update": new commit, new binaries, changed state
with open(os.path.join(rrepo, "VERSION"), "w") as f:
    f.write("v2\n")
sh("git", "-C", rrepo, "commit", "-aqm", "v2")
open(os.path.join(rbd, "xenithium-server"), "w").write("ENGINE-V2")
open(os.path.join(rhome, "copies.env"), "w").write("XEN_NEW=1\n")
res = LIB.rollback(snap, rhome)
check("rollback: ok with nothing running", res["ok"] and res["healthy"] is None and not res["errors"])
check("rollback: HEAD restored to the old commit", head_of(rrepo) == rrepo_v1
      and open(os.path.join(rrepo, "VERSION")).read() == "v1\n")
check("rollback: engine binary restored byte-identically", sha(os.path.join(rbd, "xenithium-server")) == bin_sha
      and open(os.path.join(rbd, "xenithium-server")).read() == "ENGINE-V1")
check("rollback: state files restored", open(os.path.join(rhome, "copies.env")).read() == "XEN_DEMO=1\n")
# rollback of a tarball install (no .git): the code trees are restored from the snapshot
nrepo = os.path.join(WORK, "norepo")
os.makedirs(os.path.join(nrepo, "scripts", "b70"))
os.makedirs(os.path.join(nrepo, "models", "presets"))
open(os.path.join(nrepo, "scripts", "b70", "build.sh"), "w").write("#!/bin/sh\nv1\n")
open(os.path.join(nrepo, "models", "presets", "demo.env"), "w").write("XEN_DEMO=1\n")
nsnap, _ = LIB.create_snapshot(rhome, nrepo, rbd, os.path.join(rhome, "layout"), False)
LIB.apply_tarball_update(os.path.join(WORK, "rel.tar"), nrepo, good_sha)
res = LIB.rollback(nsnap, rhome)
check("rollback: tarball install restores the code trees from the snapshot",
      res["ok"] and open(os.path.join(nrepo, "scripts", "b70", "build.sh")).read() == "#!/bin/sh\nv1\n"
      and not os.path.exists(os.path.join(nrepo, "scripts.old")))

print()
print("%d passed, %d failed" % (PASS, FAIL))
sys.exit(1 if FAIL else 0)