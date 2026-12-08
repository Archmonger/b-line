# Draft replies (not posted). Post only after the card test passes and rc2 is merged and pushed.

## Issue #5

Thanks again for the crash report. rc2 (branch `bline-rc2`) has the fixes: the server no longer touches prompt-cache snapshot memory after it was freed, `/health` answers 503 until start-up has really finished, the big table is pinned in RAM, and the snapshot copies now run in strict order (`XEN_SNAP_NOSYNC=1` turns that last part off). Could you run it on your one-card setup and tell us if the crash is gone? If it still happens, the last 30 lines of the server log and `dmesg | grep -i xe` would help a lot.

## Issue #6

Arc Pro B60 is now accepted by `scripts/install.sh` (also with `--pci`). It prints a warning that the B60 is less tried, and writes a smaller 24 GB setting once into `~/.bline/copies.env` (`XEN_CONTEXT=131072 XEN_SLOTS=4 XEN_KV_POOL_TOKENS=262144 XEN_RESERVE=1.6 XEN_VISION=0`), which you can edit. It is in rc2 (branch `bline-rc2`). Please tell us how it goes on your card: tok/s for one user and for 16, and whether it starts clean.

## Issue #9

Thank you for the careful report, the numbers and the security notes. In rc2: the server now binds to 127.0.0.1 by default and refuses a non-loopback bind without an API key (`--allow-insecure-bind` to override); ffmpeg for video now has a fixed input format and a protocol whitelist; the DFlash2 licence wording now says Apache-2.0; and your 2 x B70 8-bit run is in the README Replications table. Still open: URL fetching for images and video is on by default (`XEN_MEDIA_URLS=0` turns it off), `compose.yaml` stays dev-only, and the `bench` and `launch` ctest failures are not in rc2 yet. Your 33/34 on the prefix cache did not reproduce on our cards; we added a copy-ordering safety fix anyway. If you rerun on the Z6 G4, we would value one more data point.
