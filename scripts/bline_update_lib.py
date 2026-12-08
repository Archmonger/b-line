#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# bline_update_lib.py - the transactional update engine behind "scripts/bline-ctl.sh update"
# (docs/install.md, "Updating B-Line"). Imported by scripts/bline-update.py; standard library only.
# The API key is read from the key file into memory only and never printed, logged or snapshotted.
import fcntl, fnmatch, hashlib, json, os, re, shutil, subprocess, sys, tarfile, time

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
    p = subprocess.run(["git", "-C", repo, *args], capture_output=True, text=True)
    return p.returncode, (p.stdout or "").strip()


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