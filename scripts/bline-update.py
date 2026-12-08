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
#                                  [--bline-home DIR] [--repo DIR]
#
# Exit codes: 0 success / up to date / --check / --dry-run / --no-restart;
#             1 failed, rolled back cleanly (old stack healthy or was stopped);
#             2 preflight refusal (nothing changed);
#             3 failed, rolled back, but the old stack did not come back healthy;
#             4 the rollback itself errored (the backup path is printed with manual steps).
import importlib.util, os, sys

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))


def _load(name):
    spec = importlib.util.spec_from_file_location(name, os.path.join(HERE, name + ".py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


USAGE = """usage: bline-update.py update [options]

  transactional day-2 upgrade: stages the new engine before stopping anything,
  swaps it in, runs a live smoke test, and rolls code, binaries, layout and the
  running stack back on any failure.

options:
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
  --repo DIR               the repository to update (default: the layout's repo= line)
"""


def cmd_update(lib, argv):
    """Parse the update options and run the orchestrator; UpdateError becomes its exit code."""
    opts = {"bline_home": os.environ.get("BLINE_HOME", "")}
    i = 0
    while i < len(argv):
        a = argv[i]
        val = None
        if a.startswith("--") and "=" in a:
            a, val = a.split("=", 1)
        if a in ("--check", "--dry-run", "--yes", "--build-from-source", "--no-restart"):
            opts[a[2:].replace("-", "_")] = True
        elif a in ("--from-tarball", "--tarball-sha256", "--keep-backups", "--bline-home", "--repo"):
            i += 1
            if i >= len(argv):
                lib.emit("STOP", "%s needs a value" % a)
                return lib.EXIT_PREFLIGHT
            opts[a[2:].replace("-", "_")] = val if val is not None else argv[i]
        else:
            lib.emit("STOP", "update: unknown option %s (see --help)" % a)
            return lib.EXIT_PREFLIGHT
        i += 1
    if not opts.get("bline_home"):
        opts["bline_home"] = os.path.join(os.path.expanduser("~"), ".local", "share", "bline")
    try:
        return lib.cmd_update(opts)
    except lib.UpdateError as e:
        lib.emit("STOP", str(e))
        return e.code


def main(argv):
    if len(argv) < 2 or argv[1] in ("-h", "--help", "help"):
        sys.stdout.write(USAGE)
        return 0
    lib = _load("bline_update_lib")
    if argv[1] == "update":
        return cmd_update(lib, argv[2:])
    lib.emit("STOP", "unknown command %s (see --help)" % argv[1])
    return lib.EXIT_PREFLIGHT


if __name__ == "__main__":
    sys.exit(main(sys.argv))