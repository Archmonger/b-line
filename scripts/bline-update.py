#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# bline-update.py - the thin CLI behind "scripts/bline-ctl.sh update" (item 4; docs/install.md).
# The work is done by bline_update_lib.py (update engine) and bline_settings.py (saved settings),
# both loaded from this folder with importlib.util (standard library only, no bytecode written).
# The API key is never an argument and never printed: the smoke test reads the key file into memory.
#
#   scripts/bline-update.py update [--check] [--dry-run] [--yes]
#                                  [--from-tarball PATH_OR_URL --tarball-sha256=HEX]
#                                  [--build-from-source] [--no-restart] [--keep-backups N]
#   scripts/bline-update.py check-settings [--quiet-ok] [--json]
#   scripts/bline-update.py reset-settings [--dry-run] [--yes] [--target all|copies|models]
#                                          [--restore BACKUP_DIR]
#   scripts/bline-update.py init-meta
#
# Exit codes: 0 success / up to date / --check / --dry-run / --no-restart / check / dry-run reset;
#             1 failed, rolled back cleanly (old stack healthy or was stopped);
#             2 preflight refusal (nothing changed);
#             3 failed, rolled back, but the old stack did not come back healthy;
#             4 the rollback itself errored (the backup path is printed with manual steps).
import importlib.util, json, os, sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


USAGE = """usage: bline-update.py <command> [options]

commands:
  update          transactional day-2 upgrade (stages first, smoke-tests, auto-rollback)
  check-settings  warn about saved settings that conflict with this version
  reset-settings  back up and reset copies.env and the preset-backed model settings
  init-meta       write a fresh settings.meta from the current checkout

update options:
  --check                  report what an update would do; change nothing
  --dry-run                plan the whole update; change nothing
  --yes                    do not ask for confirmation (required when stdin is not a terminal)
  --from-tarball PATH      update from a release tarball (a path or an http(s) URL)
  --tarball-sha256=HEX     the pinned checksum (required for URLs; warned for local paths)
  --build-from-source      build the new engine instead of using a prebuilt one
  --no-restart             swap code and binaries but do not stop/start the servers;
                           run 'scripts/bline-ctl.sh restart' to activate
  --keep-backups N         keep the N newest backups (default 3)
  --bline-home DIR         the state folder (default $BLINE_HOME, else ~/.local/share/bline)
  --repo DIR               the repository (default: the layout's repo= line)

check-settings options:  --quiet-ok (say nothing when there is nothing to warn about), --json
reset-settings options:  --dry-run, --yes, --target all|copies|models, --restore BACKUP_DIR,
                         --bline-home DIR, --repo DIR
"""


def _parse_flags(argv, bools, vals):
    """(opts, error): --flag and --flag=value for bools; --flag value and --flag=value for vals."""
    opts, i = {}, 0
    while i < len(argv):
        a = argv[i]
        val = None
        if a.startswith("--") and "=" in a:
            a, val = a.split("=", 1)
        if a in bools:
            opts[a[2:].replace("-", "_")] = True
        elif a in vals:
            if val is not None:                     # --flag=value form: no further argument to take
                opts[a[2:].replace("-", "_")] = val
            else:
                i += 1
                if i >= len(argv):
                    return opts, "%s needs a value" % a
                opts[a[2:].replace("-", "_")] = argv[i]
        else:
            return opts, "unknown option %s (see --help)" % a
        i += 1
    return opts, None


def _bhome_repo(opts):
    """(bline_home, repo): the options, else $BLINE_HOME / ~/.local/share/bline and the layout's repo=."""
    bhome = os.path.realpath(opts.get("bline_home") or os.environ.get("BLINE_HOME")
                             or os.path.join(os.path.expanduser("~"), ".local", "share", "bline"))
    repo_arg = opts.get("repo") or ""
    if not repo_arg:
        try:
            with open(os.path.join(bhome, "layout")) as f:
                for line in f:
                    if line.startswith("repo="):
                        repo_arg = line.rstrip("\n")[5:]
                        break
        except OSError:
            pass
    return bhome, (os.path.realpath(repo_arg) if repo_arg else "")


def cmd_update(lib, argv):
    """Parse the update options and run the orchestrator; UpdateError becomes its exit code."""
    opts, err = _parse_flags(argv,
                             ("--check", "--dry-run", "--yes", "--build-from-source", "--no-restart"),
                             ("--from-tarball", "--tarball-sha256", "--keep-backups", "--bline-home", "--repo"))
    if err:
        lib.emit("STOP", "update: %s" % err)
        return lib.EXIT_PREFLIGHT
    opts.setdefault("bline_home", os.environ.get("BLINE_HOME", ""))
    try:
        return lib.cmd_update(opts)
    except lib.UpdateError as e:
        lib.emit("STOP", str(e))
        return e.code
    except Exception as e:                          # never leak a traceback mid-update
        lib.emit("STOP", "the update hit an unexpected error: %s" % e)
        return lib.EXIT_FAILED


def cmd_check_settings(argv):
    S = _load("bline_settings")
    opts, err = _parse_flags(argv, ("--quiet-ok", "--json"), ("--bline-home", "--repo"))
    if err:
        print("STOP  check-settings: %s" % err)
        return S.REFUSE
    bhome, repo = _bhome_repo(opts)
    if not repo or not os.path.isdir(repo):
        print("info  no repository found (%s has no repo= and none was given); nothing to check" % bhome)
        return 0
    res = S.check_stale_settings(bhome, repo)
    if opts.get("json"):
        print(json.dumps(res, indent=1, sort_keys=True))
        return 0
    for w in res["warnings"]:
        print("warn  %s" % w)
    if not res["warnings"]:
        if opts.get("quiet_ok"):
            return 0
        for i in res["infos"]:
            print("info  %s" % i)
        if not res["infos"]:
            print("ok    saved settings are current (%s)" % repo)
    return 0


def cmd_reset_settings(argv):
    S = _load("bline_settings")
    opts, err = _parse_flags(argv, ("--dry-run", "--yes"),
                             ("--target", "--restore", "--bline-home", "--repo"))
    if err:
        print("STOP  reset-settings: %s" % err)
        return S.REFUSE
    bhome, repo = _bhome_repo(opts)
    if not repo or not os.path.isdir(repo):
        print("STOP  reset-settings: no repository found (%s has no repo= and none was given)" % bhome)
        return S.REFUSE
    try:
        if opts.get("restore"):
            res = S.restore_settings_backup(bhome, repo, os.path.realpath(opts["restore"]))
            print("ok    restored %d file(s) from %s (the state before the restore is in %s)"
                  % (len(res["restored"]), opts["restore"], res["snapshot"]))
            return 0
        rep = S.reset_settings(bhome, repo, opts.get("target", "all"), opts.get("dry_run", False),
                               opts.get("yes", False))
        if rep["cancelled"]:
            print("info  not reset (you answered no)")
            return 0
        for p in rep["reset"]:
            print("%s  %s %s" % ("plan" if rep["dry_run"] else "ok", "reset" if not rep["dry_run"] else "would reset", p))
        for p in rep["kept"]:
            print("info  kept (a custom file with no preset): %s" % p)
        if rep["dry_run"]:
            print("ok    dry run: nothing was changed")
        elif rep["backup"]:
            print("ok    backup first: %s (reset %d file(s); settings.meta updated)" % (rep["backup"], len(rep["reset"])))
        else:
            print("ok    nothing to reset")
        return 0
    except S.SettingsError as e:
        print("STOP  %s" % e)
        return e.code
    except OSError as e:
        print("STOP  reset-settings failed: %s" % e)
        return S.FAILED


def cmd_init_meta(argv):
    S = _load("bline_settings")
    opts, err = _parse_flags(argv, (), ("--bline-home", "--repo"))
    if err:
        print("STOP  init-meta: %s" % err)
        return S.REFUSE
    bhome, repo = _bhome_repo(opts)
    if not repo or not os.path.isdir(repo):
        print("STOP  init-meta: no repository found (%s has no repo= and none was given)" % bhome)
        return S.REFUSE
    meta = S.write_settings_meta(bhome, repo)
    print("ok    wrote %s (commit %s, %d preset hash(es))"
          % (os.path.join(bhome, "settings.meta"), meta["settings_commit"][:12], len(meta["preset_sha256"])))
    return 0


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help", "help"):
        sys.stdout.write(USAGE)
        return 0
    cmd = argv[1]
    if cmd == "update":
        return cmd_update(_load("bline_update_lib"), argv[2:])
    if cmd == "check-settings":
        return cmd_check_settings(argv[2:])
    if cmd == "reset-settings":
        return cmd_reset_settings(argv[2:])
    if cmd == "init-meta":
        return cmd_init_meta(argv[2:])
    print("STOP  unknown command %s (see --help)" % cmd)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))