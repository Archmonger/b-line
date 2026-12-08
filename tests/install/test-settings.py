#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
# Tests for scripts/bline_settings.py and the check-settings / reset-settings / init-meta commands
# of scripts/bline-update.py. Host only: no GPU, no network, no sudo.
#   PYTHONDONTWRITEBYTECODE=1 python3 -I tests/install/test-settings.py [WORKDIR]
import hashlib, importlib.util, json, os, shutil, stat, subprocess, sys, tempfile

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.abspath(os.path.join(HERE, "..", ".."))
CLI = os.path.join(REPO, "scripts", "bline-update.py")
spec = importlib.util.spec_from_file_location("bline_settings", os.path.join(REPO, "scripts", "bline_settings.py"))
S = importlib.util.module_from_spec(spec)
spec.loader.exec_module(S)

WORK = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else tempfile.mkdtemp(prefix="ux4-settings-"))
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


def cli(*args, stdin_devnull=True):
    return subprocess.run([sys.executable, "-I", CLI] + list(args), capture_output=True, text=True,
                          stdin=subprocess.DEVNULL if stdin_devnull else None,
                          env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"))


def mkgit(path, files):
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


# the fixture repo: start-server.sh + docs/server-env.md name the known keys; two presets exist
srepo = mkgit(os.path.join(WORK, "repo"), {
    "VERSION": "v1\n",
    "scripts/start-server.sh": "#!/bin/sh\nXEN_KNOWN_KEY=1\nXEN_PF_LOG=0\nXEN_TRAINED_QSA_TREE=1\n",
    "docs/server-env.md": "# settings\nXEN_DOC_ONLY documented in the docs only.\n",
    "models/presets/demo.env": "XEN_KNOWN_KEY=1\n",
    "models/presets/demo2.env": "XEN_KNOWN_KEY=2\n",
})
home = os.path.join(WORK, "home")
os.makedirs(home)
open(os.path.join(home, "copies.env"), "w").write("")            # empty at first
os.makedirs(os.path.join(srepo, "models"), exist_ok=True)
shutil.copy2(os.path.join(srepo, "models", "presets", "demo.env"), os.path.join(srepo, "models", "demo.env"))
with open(os.path.join(srepo, "models", "my-custom.env"), "w") as f:
    f.write("XEN_KNOWN_KEY=9\n")
meta = S.write_settings_meta(home, srepo)

print("== stale detection")
res = S.check_stale_settings(home, srepo)
check("fresh meta + empty copies.env: stale false, 0 warnings",
      res["stale"] is False and res["warnings"] == [] and S.current_commit(srepo) == meta["settings_commit"])
with open(os.path.join(home, "copies.env"), "w") as f:
    f.write("XEN_OLD_REMOVED_FLAG=1\nXEN_KNOWN_KEY=2\n")
res = S.check_stale_settings(home, srepo)
check("unknown XEN_OLD_REMOVED_FLAG warns and names key and file",
      any("XEN_OLD_REMOVED_FLAG" in w and "copies.env" in w for w in res["warnings"]) and res["stale"])
os.remove(os.path.join(home, "copies.env"))
open(os.path.join(home, "copies.env"), "w").write("")
# preset drift: the preset changes in a new commit while the override exists
with open(os.path.join(srepo, "models", "presets", "demo.env"), "w") as f:
    f.write("XEN_KNOWN_KEY=1\nXEN_EXTRA=2\n")
sh("git", "-C", srepo, "commit", "-aqm", "preset change")
res = S.check_stale_settings(home, srepo)
check("preset-hash-drifted override warns", any("demo.env" in w and "changed" in w for w in res["warnings"]))
# no recorded hash warns too
meta2 = dict(meta, preset_sha256={})
with open(os.path.join(home, "settings.meta"), "w") as f:
    json.dump(meta2, f)
res = S.check_stale_settings(home, srepo)
check("override with no recorded preset hash warns", any("no recorded hash" in w for w in res["warnings"]))
# commit mismatch only: an info, never a warn (the false-positive regression test)
S.write_settings_meta(home, srepo)
sh("git", "-C", srepo, "commit", "-q", "--allow-empty", "-m", "a commit bump only")
res = S.check_stale_settings(home, srepo)
check("commit mismatch with no drift is an info, not a warn",
      res["stale"] is False and res["warnings"] == []
      and any("saved under" in i and "nothing conflicts" in i for i in res["infos"]))
# no settings.meta at all: rule-3 info only, no alarm
home2 = os.path.join(WORK, "home2")
os.makedirs(home2)
open(os.path.join(home2, "copies.env"), "w").write("XEN_OLD_REMOVED_FLAG=1\n")
res = S.check_stale_settings(home2, srepo)
check("settings.meta absent: no warnings, one info (first run must not alarm)",
      res["stale"] is False and res["warnings"] == [] and len(res["infos"]) == 1)
# unknown keys in a custom models file are warned about too (the file itself is still never touched)
with open(os.path.join(srepo, "models", "my-custom.env"), "w") as f:
    f.write("XEN_NOPE=1\n")
res = S.check_stale_settings(home, srepo)
check("unknown key in models/my-custom.env warns and names key and file",
      any("XEN_NOPE" in w and "my-custom.env" in w for w in res["warnings"]))
with open(os.path.join(srepo, "models", "my-custom.env"), "w") as f:
    f.write("XEN_KNOWN_KEY=9\n")

print("== reset-settings")
before = sha(os.path.join(home, "copies.env"))
rep = S.reset_settings(home, srepo, dry_run=True)
check("--dry-run changes 0 files and records no backup",
      rep["dry_run"] and sha(os.path.join(home, "copies.env")) == before
      and not [d for d in os.listdir(os.path.join(home)) if d == "backups"]
      and os.path.join(srepo, "models", "demo.env") in rep["reset"])
check("--dry-run lists the custom file as kept, never reset",
      any("my-custom.env" in p for p in rep["kept"]) and not any("my-custom" in p for p in rep["reset"]))
p = cli("reset-settings", "--bline-home", home, "--repo", srepo)
check("non-TTY without --yes: exit 2 saying re-run with --yes",
      p.returncode == 2 and "--yes" in p.stdout and not os.path.exists(os.path.join(home, "backups")))
rep = S.reset_settings(home, srepo, assume_yes=True)
bdir = rep["backup"]
check("--yes: backup dir exists before any mutation and is complete (manifest + log ordering)",
      bdir and os.path.isdir(bdir)
      and len(json.load(open(os.path.join(bdir, "manifest.json")))["files"]) == 2
      and [l.split()[0] for l in open(os.path.join(bdir, "reset.log")).read().splitlines()] == ["backup", "backup", "reset", "reset", "updated"])
copied = open(os.path.join(home, "copies.env")).read()
check("--yes: copies.env is the commented template with the version line, mode 0600",
      "bline-settings-version" in copied and S.current_commit(srepo) in copied
      and stat.S_IMODE(os.stat(os.path.join(home, "copies.env")).st_mode) == 0o600)
check("--yes: preset-backed override removed, custom file untouched",
      not os.path.exists(os.path.join(srepo, "models", "demo.env"))
      and os.path.isfile(os.path.join(srepo, "models", "my-custom.env")))
meta3 = S.read_settings_meta(home)
check("--yes: settings.meta updated to the current commit and preset hashes",
      meta3["settings_commit"] == S.current_commit(srepo) and len(meta3["preset_sha256"]) == 2)
# --target copies leaves the model files alone
rep = S.reset_settings(home, srepo, target="copies", assume_yes=True)
check("--target copies resets only copies.env",
      all(p.endswith("copies.env") for p in rep["reset"]) and rep["reset"]
      and os.path.isfile(os.path.join(srepo, "models", "my-custom.env")))
# --restore brings the exact files back and snapshots the current state first
old_backup = bdir
rep2 = S.reset_settings(home, srepo, assume_yes=True)      # reset again so there is something to restore
res_restore = S.restore_settings_backup(home, srepo, old_backup)
check("--restore: copies.env byte-identical to the backup", sha(os.path.join(home, "copies.env")) == before)
check("--restore: the preset-backed override is back", os.path.isfile(os.path.join(srepo, "models", "demo.env")))
check("--restore: snapshots the current state first",
      os.path.isdir(res_restore["snapshot"]) and res_restore["snapshot"] != old_backup)
# a damaged backup is refused
man = json.load(open(os.path.join(old_backup, "manifest.json")))
with open(os.path.join(old_backup, man["files"][0]["backup"]), "w") as f:
    f.write("corrupted\n")
p = cli("reset-settings", "--bline-home", home, "--repo", srepo, "--restore", old_backup)
check("--restore of a damaged backup: refused (exit 1, sha256 mismatch named)",
      p.returncode == 1 and "sha256" in p.stdout)

print("== check-settings / init-meta commands")
p = cli("check-settings", "--bline-home", home, "--repo", srepo, "--json")
try:
    data = json.loads(p.stdout)
    ok_json = p.returncode == 0 and "stale" in data and "warnings" in data
except ValueError:
    ok_json = False
check("check-settings --json prints the structured report", ok_json)
open(os.path.join(home, "copies.env"), "w").write("XEN_OLD_REMOVED_FLAG=1\n")
p = cli("check-settings", "--bline-home", home, "--repo", srepo)
check("check-settings prints the warn lines", p.returncode == 0 and "warn" in p.stdout and "XEN_OLD_REMOVED_FLAG" in p.stdout)
p = cli("check-settings", "--bline-home", home, "--repo", srepo, "--quiet-ok")
check("check-settings --quiet-ok still speaks up when there IS something to warn about",
      p.returncode == 0 and "XEN_OLD_REMOVED_FLAG" in p.stdout)
open(os.path.join(home, "copies.env"), "w").write("")
p = cli("check-settings", "--bline-home", home, "--repo", srepo, "--quiet-ok")
check("check-settings --quiet-ok: silent and exit 0 when clean", p.returncode == 0 and p.stdout.strip() == "")
home3 = os.path.join(WORK, "home3")
p = cli("init-meta", "--bline-home", home3, "--repo", srepo)
meta4 = S.read_settings_meta(home3)
check("init-meta writes a fresh settings.meta from the checkout",
      p.returncode == 0 and meta4 and meta4["installed_commit"] == S.current_commit(srepo)
      and meta4["preset_sha256"].get("demo.env") == S.sha256_file(os.path.join(srepo, "models", "presets", "demo.env")))

print()
print("%d passed, %d failed" % (PASS, FAIL))
sys.exit(1 if FAIL else 0)