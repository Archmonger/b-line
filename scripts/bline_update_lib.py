#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# bline_update_lib.py - the transactional update engine behind "scripts/bline-ctl.sh update"
# (docs/install.md, "Updating B-Line"). Imported by scripts/bline-update.py; standard library only.
# The API key is read from the key file into memory only and never printed, logged or snapshotted.
import fcntl, fnmatch, hashlib, json, os, re, shutil, subprocess, sys, tarfile, time, urllib.error, urllib.request

EXIT_OK, EXIT_FAILED, EXIT_PREFLIGHT, EXIT_UNHEALTHY, EXIT_ROLLBACK_ERROR = 0, 1, 2, 3, 4
GIB = 1024 ** 3
UPDATE_DIRS = ("update-", "settings-")          # both backup families prune_backups covers
ENGINE_NAMES = ("xenithium-server", "xenithium-probe", "libxenithium_kernels_xl.so", ".bline-prebuilt.json")


class UpdateError(Exception):
    """A failure with a plain-English message; code is the exit code cmd_update returns."""

    def __init__(self, msg, code=EXIT_FAILED):
        super().__init__(msg)
        self.code = code


def emit(kind, msg):
    print("%-5s %s" % (kind, msg), flush=True)


def git(repo, *args):
    """git -C repo ... : (rc, stdout-stripped). A git failure is returned, never raised."""
    rc, out, _err = git_full(repo, *args)
    return rc, out


def git_full(repo, *args):
    p = subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True)
    return p.returncode, (p.stdout or "").strip(), (p.stderr or "").strip()


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def is_git_repo(repo):
    return os.path.isdir(os.path.join(repo, ".git"))


def read_layout(path):
    """$BLINE_HOME/layout -> {"copies": [[name, cards, port, nodes]], "router_port": str|None, key=value...}"""
    lay = {"copies": [], "router_port": None}
    try:
        with open(path) as f:
            for line in f:
                line = line.rstrip("\n")
                parts = line.split()
                if len(parts) >= 2 and parts[0] == "copy":
                    lay["copies"].append(parts[1:])
                elif len(parts) >= 2 and parts[0] == "router":
                    lay["router_port"] = parts[1]
                elif "=" in line:
                    k, v = line.split("=", 1)
                    lay[k] = v
    except OSError:
        pass
    return lay


def current_version(repo):
    """The version of this checkout: git HEAD sha, else the repo's VERSION file, else $BLINE_BAKED_REV."""
    rc, sha = git(repo, "rev-parse", "HEAD")
    if rc == 0 and re.fullmatch(r"[0-9a-f]{7,40}", sha):
        return sha
    try:
        with open(os.path.join(repo, "VERSION")) as f:
            v = f.read().strip()
        if v:
            return v
    except OSError:
        pass
    return os.environ.get("BLINE_BAKED_REV", "")


def check_repo_clean(repo):
    """(clean, message): clean is False only for modified tracked files, with the exact refusal message."""
    rc, out = git(repo, "status", "--porcelain", "--untracked-files=no")
    if rc != 0:
        return False, "git status failed in %s (is it a git repository?)" % repo
    if out:
        return False, "uncommitted changes in %s; commit or stash them before updating" % repo
    return True, ""


def free_gib(path):
    """GiB free at path. BLINE_FAKE_DISK_GB (test hook, as in install.sh) overrides the real number."""
    fake = os.environ.get("BLINE_FAKE_DISK_GB")
    if fake:
        try:
            return float(fake)
        except ValueError:
            pass
    return shutil.disk_usage(path).free / GIB


def dir_bytes(path):
    """Bytes in the regular files under path (0 when it does not exist or is a file's parent)."""
    total = 0
    if os.path.isdir(path):
        for root, _dirs, files in os.walk(path):
            for name in files:
                try:
                    total += os.lstat(os.path.join(root, name)).st_blocks * 512
                except OSError:
                    pass
    elif os.path.isfile(path):
        try:
            total = os.lstat(path).st_blocks * 512
        except OSError:
            pass
    return total


def check_free_disk(path, need_gib, detail=""):
    """(ok, message): ok when free >= need_gib at path; the message names every number."""
    have = free_gib(path)
    if have >= need_gib:
        return True, ""
    return False, ("not enough disk at %s: %.1f GiB free, need %.1f GiB (%s + 2 GiB spare); "
                   "free space or point BLINE_HOME at a bigger disk" % (path, have, need_gib, detail))


def acquire_update_lock(bline_home):
    """Non-blocking flock on $BLINE_HOME/run/update.lock; returns the fd (keep it for the whole run).
    The holder's PID is written into the lock file after acquiring. On contention the holding PID is
    printed and UpdateError(2) is raised. A leftover lock file whose holder died is reclaimed by
    flock semantics: the file stays, the lock is free."""
    run = os.path.join(bline_home, "run")
    os.makedirs(run, exist_ok=True)
    path = os.path.join(run, "update.lock")
    fd = os.open(path, os.O_RDWR | os.O_CREAT, 0o600)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except OSError:
        pid = ""
        try:
            with open(path) as f:
                pid = f.read().strip()
        except OSError:
            pass
        os.close(fd)
        holder = " (pid %s)" % pid if pid else ""
        raise UpdateError("another update is already running%s; wait for it, then run again (lock %s)"
                          % (holder, path), EXIT_PREFLIGHT)
    os.ftruncate(fd, 0)
    os.write(fd, ("%d\n" % os.getpid()).encode())
    os.fsync(fd)
    return fd


def proc_tagged(pidfile, name, bline_home):
    """True when the PID in pidfile is alive and carries BLINE_TAG=<bline_home>:<name> (bline-ctl's rule)."""
    try:
        with open(pidfile) as f:
            pid = int(f.read().strip())
    except (OSError, ValueError):
        return False
    try:
        with open("/proc/%d/environ" % pid, "rb") as f:
            env = f.read().split(b"\0")
    except OSError:
        return False
    want = ("BLINE_TAG=%s:%s" % (bline_home, name)).encode()
    return any(e == want for e in env)


def was_running(bline_home):
    return proc_tagged(os.path.join(bline_home, "run", "supervisor.pid"), "supervisor", bline_home)


def snapshot_engine_files(build_dir):
    """The engine file names a snapshot must keep (what stage/swap can change)."""
    out = []
    if os.path.isdir(build_dir):
        for name in sorted(os.listdir(build_dir)):
            if name in ENGINE_NAMES or fnmatch.fnmatch(name, "xenithium-*") or fnmatch.fnmatch(name, "libxenithium_kernels*.so"):
                src = os.path.join(build_dir, name)
                if os.path.isfile(src):
                    out.append(name)
    return out


def create_snapshot(bline_home, repo, build_dir, layout_path, was_run, stamp=None):
    """Everything an update can change, copied into $BLINE_HOME/backups/update-<stamp>/ BEFORE any
    mutation. Returns (snapshot_dir, meta). meta.json records what ran and what rollback must restore."""
    stamp = stamp or time.strftime("%Y%m%dT%H%M%SZ", time.gmtime())
    snap = os.path.join(bline_home, "backups", "update-" + stamp)
    os.makedirs(snap, exist_ok=True)
    clean, _ = check_repo_clean(repo) if is_git_repo(repo) else (True, "")
    meta = {"stamp": stamp,
            "utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
            "repo": repo, "build_dir": build_dir, "layout": layout_path,
            "was_running": bool(was_run), "git": is_git_repo(repo),
            "commit": current_version(repo), "repo_clean": clean}
    for name in ("layout", "state", "copies.env", "settings.meta", "meta.json"):
        src = os.path.join(bline_home, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(snap, name))
    files = snapshot_engine_files(build_dir)
    meta["build_files"] = files if os.path.isdir(build_dir) else None
    if files:
        dst = os.path.join(snap, "build")
        os.makedirs(dst, exist_ok=True)
        for name in files:
            shutil.copy2(os.path.join(build_dir, name), os.path.join(dst, name))
    if not meta["git"]:
        # a tarball install: the code itself is what the update replaces, so it is snapshotted too
        os.makedirs(os.path.join(snap, "repo"), exist_ok=True)
        for rel in ("scripts", os.path.join("models", "presets")):
            src = os.path.join(repo, *rel.split(os.sep))
            if os.path.isdir(src):
                shutil.copytree(src, os.path.join(snap, "repo", *rel.split(os.sep)))
    with open(os.path.join(snap, "meta.json"), "w") as f:
        json.dump(meta, f, indent=1, sort_keys=True)
    return snap, meta


def load_snapshot(snap):
    try:
        with open(os.path.join(snap, "meta.json")) as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


# ---- part 2: apply (git / tarball) and rollback -------------------------------------------------------------------
def git_update_target(repo):
    """(remote, branch) to update from: BLINE_UPDATE_REMOTE (default origin) and BLINE_UPDATE_BRANCH
    (default: the current upstream branch)."""
    remote = os.environ.get("BLINE_UPDATE_REMOTE", "origin")
    branch = os.environ.get("BLINE_UPDATE_BRANCH", "")
    if not branch:
        rc, up = git(repo, "rev-parse", "--abbrev-ref", "--symbolic-full-name", "@{u}")
        if rc == 0 and "/" in up:
            branch = up.split("/", 1)[1]
    if not branch:
        raise UpdateError("no upstream branch for %s: set BLINE_UPDATE_REMOTE and BLINE_UPDATE_BRANCH, "
                          "or give the checkout an upstream" % repo, EXIT_PREFLIGHT)
    return remote, branch


def git_ahead(repo):
    """Commits the fetched remote tip has over HEAD (after a fetch); None when it cannot be determined."""
    rc, out = git(repo, "rev-list", "--count", "HEAD..FETCH_HEAD")
    return int(out) if rc == 0 and out.isdigit() else None


def apply_git_update(repo, remote=None, branch=None):
    """git fetch -> fast-forward check -> merge --ff-only. The tree changes only on a fast-forward;
    a diverged history is a refusal (exit 2), never a merge."""
    remote, branch = git_update_target(repo) if not remote or not branch else (remote, branch)
    rc, _out, err = git_full(repo, "fetch", remote, branch)
    if rc != 0:
        raise UpdateError("git fetch %s %s failed (no network, or the remote moved): %s" % (remote, branch, err),
                          EXIT_FAILED)
    rc, _ = git(repo, "merge-base", "--is-ancestor", "HEAD", "FETCH_HEAD")
    if rc != 0:
        raise UpdateError("the %s/%s history has diverged from the local one; merge or reset it by hand, "
                          "then update again (nothing was changed)" % (remote, branch), EXIT_PREFLIGHT)
    rc, err = git(repo, "merge", "--ff-only", "FETCH_HEAD")
    if rc != 0:
        raise UpdateError("git merge --ff-only failed: %s" % err, EXIT_FAILED)


def safe_extract_tar(tar_path, dest):
    """Extract a release tarball into dest. Refuses members that could escape or carry risk: absolute
    paths, "..", symlinks, hardlinks, device/fifo nodes, NUL bytes. The stdlib "data" filter is a
    second guard behind these checks."""
    with tarfile.open(tar_path) as t:
        for m in t.getmembers():
            name = m.name
            if "\0" in name:
                raise UpdateError("tarball member with a NUL byte in its name refused", EXIT_PREFLIGHT)
            if name.startswith("/") or os.path.isabs(name):
                raise UpdateError("tarball member %r: absolute path refused" % name, EXIT_PREFLIGHT)
            norm = os.path.normpath(name)
            if norm == ".." or norm.startswith("../"):
                raise UpdateError("tarball member %r: path traversal refused" % name, EXIT_PREFLIGHT)
            if m.issym() or m.islnk():
                raise UpdateError("tarball member %r: symlink or hardlink refused" % name, EXIT_PREFLIGHT)
            if m.isdev() or m.isfifo():
                raise UpdateError("tarball member %r: device node refused" % name, EXIT_PREFLIGHT)
        t.extractall(dest, filter="data")


def fetch_tarball(src, tmp_dir):
    """An http(s) URL is downloaded into tmp_dir (with a timeout); a local path is returned as it is."""
    if re.match(r"^https?://", src):
        os.makedirs(tmp_dir, exist_ok=True)
        dest = os.path.join(tmp_dir, "release-tarball")
        try:
            with urllib.request.urlopen(src, timeout=60) as r, open(dest, "wb") as f:
                shutil.copyfileobj(r, f)
        except OSError as e:
            raise UpdateError("downloading %s failed: %s" % (src, e), EXIT_PREFLIGHT)
        return dest
    if not os.path.isfile(src):
        raise UpdateError("tarball %s not found" % src, EXIT_PREFLIGHT)
    return src


def _swap_tree(root, repo, rel):
    """Atomically replace repo/<rel> with root/<rel>; the old tree is kept as <rel>.old (same file system)."""
    src = os.path.join(root, *rel.split(os.sep))
    if not os.path.isdir(src):
        raise UpdateError("the tarball does not contain %s; refusing a partial update" % rel, EXIT_PREFLIGHT)
    dst = os.path.join(repo, *rel.split(os.sep))
    old = dst + ".old"
    if os.path.lexists(old):
        shutil.rmtree(old) if os.path.isdir(old) and not os.path.islink(old) else os.remove(old)
    if os.path.isdir(dst):
        os.rename(dst, old)
    try:
        os.rename(src, dst)
    except OSError:
        if os.path.isdir(old) and not os.path.islink(old):
            os.rename(old, dst)
        raise
    return old


def apply_tarball_update(tar_path, repo, expected_sha=None):
    """Verify the tarball's sha256 (required for URLs, warned for local paths), safe-extract it into a
    staging folder inside the repo, and atomically swap scripts/ and models/presets/. Returns the list
    of the replaced ".old" trees (the caller removes them once the update is verified)."""
    if re.match(r"^https?://", tar_path) and not expected_sha:
        raise UpdateError("--tarball-sha256=HEX is required for a URL tarball (a mirror can be mutable); "
                          "re-run with the pinned checksum", EXIT_PREFLIGHT)
    if not expected_sha:
        emit("warn", "no --tarball-sha256 given for the local tarball: extracting without verification")
    else:
        got = sha256_file(tar_path)
        if got.lower() != expected_sha.lower():
            raise UpdateError("tarball sha256 %s... does not match the expected %s...; refusing to extract"
                              % (got[:12], expected_sha[:12]), EXIT_PREFLIGHT)
    stage = os.path.join(repo, ".bline-update-%d" % os.getpid())
    os.makedirs(stage, exist_ok=True)
    olds = []
    try:
        safe_extract_tar(tar_path, stage)
        entries = [n for n in os.listdir(stage) if not n.startswith(".")]
        root = os.path.join(stage, entries[0]) if len(entries) == 1 and os.path.isdir(os.path.join(stage, entries[0])) else stage
        for rel in ("scripts", os.path.join("models", "presets")):
            olds.append(_swap_tree(root, repo, rel))
    finally:
        shutil.rmtree(stage, ignore_errors=True)
    return olds


def _restore_state(snap, bline_home, errors):
    for name in ("layout", "state", "copies.env", "settings.meta", "meta.json"):
        src = os.path.join(snap, name)
        if os.path.isfile(src):
            try:
                shutil.copy2(src, os.path.join(bline_home, name))
            except OSError as e:
                errors.append("could not restore %s: %s" % (name, e))


def _unsafe_dir(path, *forbidden):
    """True when path is too dangerous to delete (empty, root, or one of the forbidden trees)."""
    p = os.path.abspath(path or "")
    return p in ("", "/") or any(p == os.path.abspath(f) for f in forbidden if f)


def rollback(snap, bline_home, health_timeout=60):
    """Restore everything create_snapshot recorded: code (git reset --hard on repos that were clean,
    file restore from the snapshot otherwise), layout/state/copies.env/settings.meta, and the engine
    binaries in the build dir; restarts the old stack when it was running and verifies /health.
    Never raises past its cleanup; returns {"ok", "healthy" (True/False/None), "errors"}."""
    res = {"ok": True, "healthy": None, "errors": []}
    meta = load_snapshot(snap)
    if meta is None:
        return {"ok": False, "healthy": None, "errors": ["snapshot %s has no readable meta.json" % snap]}
    repo, build_dir = meta.get("repo", ""), meta.get("build_dir", "")
    ctl = os.path.join(repo, "scripts", "bline-ctl.sh") if repo else ""
    env = dict(os.environ, BLINE_HOME=bline_home)

    def run_ctl(word, timeout):
        try:
            p = subprocess.run([ctl, word], env=env, capture_output=True, text=True, timeout=timeout)
            return p.returncode, (p.stdout + p.stderr).strip()
        except (OSError, subprocess.TimeoutExpired) as e:
            return 1, str(e)

    if meta.get("was_running"):
        rc, out = run_ctl("stop", 180)
        if rc != 0:
            res["ok"] = False
            res["errors"].append("stopping the new stack failed: %s" % out)
    # code
    try:
        if meta.get("git") and meta.get("repo_clean", True) and meta.get("commit"):
            rc, out = git(repo, "reset", "--hard", meta["commit"])
            if rc != 0:
                res["ok"] = False
                res["errors"].append("git reset --hard %s failed: %s" % (meta["commit"][:12], out))
        elif os.path.isdir(os.path.join(snap, "repo")):
            for rel in ("scripts", os.path.join("models", "presets")):
                src = os.path.join(snap, "repo", *rel.split(os.sep))
                dst = os.path.join(repo, *rel.split(os.sep))
                if not os.path.isdir(src):
                    continue
                if os.path.isdir(dst):
                    shutil.rmtree(dst)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                shutil.copytree(src, dst)
            for leftover in (os.path.join(repo, "scripts.old"), os.path.join(repo, "models", "presets.old")):
                if os.path.isdir(leftover):
                    shutil.rmtree(leftover)
    except OSError as e:
        res["ok"] = False
        res["errors"].append("restoring the code failed: %s" % e)
    # engine binaries: byte-identical restore of what the snapshot recorded
    try:
        for junk in (build_dir + ".new", build_dir + ".prev"):
            if os.path.isdir(junk):
                shutil.rmtree(junk)
        snap_build = os.path.join(snap, "build")
        if os.path.isdir(snap_build):
            if _unsafe_dir(build_dir, bline_home, repo):
                raise OSError("refusing to restore engine binaries into %s (not a build dir)" % build_dir)
            if os.path.isdir(build_dir):
                shutil.rmtree(build_dir)
            shutil.copytree(snap_build, build_dir)
    except OSError as e:
        res["ok"] = False
        res["errors"].append("restoring the engine binaries failed: %s" % e)
    _restore_state(snap, bline_home, res["errors"])
    if res["errors"]:
        res["ok"] = False
    if meta.get("was_running"):
        rc, out = run_ctl("start", 120)
        if rc != 0:
            res["healthy"] = False
            res["errors"].append("restarting the old stack failed: %s" % out)
        else:
            lay = read_layout(os.path.join(bline_home, "layout"))
            host = lay.get("copy_host") or lay.get("host") or "127.0.0.1"
            host = "127.0.0.1" if host in ("0.0.0.0", "localhost", "") else host
            deadline = time.time() + health_timeout
            up = bool(lay["copies"])
            while time.time() < deadline and up:
                up = all(_health_ok(host, c[2]) for c in lay["copies"])
                if not up:
                    time.sleep(1)
            res["healthy"] = up
            if lay.get("router_port") and up:
                res["healthy"] = _health_ok(lay.get("host", "127.0.0.1"), lay["router_port"])
    return res


def _health_ok(host, port, timeout=3):
    try:
        with urllib.request.urlopen("http://%s:%s/health" % (host, port), timeout=timeout) as r:
            return r.status == 200
    except (OSError, urllib.error.URLError):
        return False