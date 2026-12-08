# Reply texts for issues #5, #6, #9 (post only after the push and release)

## Issue #5

Thanks again for the crash report. rc2 (`main`, tag `bline-rc2`) has the fix: the server no longer touches prompt-cache snapshot memory after it was freed, `/health` answers 503 until start-up is really finished, the big table is pinned in RAM, and snapshot copies run in strict order (`XEN_SNAP_NOSYNC=1` turns that last part off). Our check for this crash (`gate-lend-uaf`) passed on our cards. Could you try it on your one-card setup and tell us if the crash is gone? If it still happens, the last 30 lines of the server log and `dmesg | grep -i xe` would help a lot.

## Issue #6

Thanks for the B60 report. Arc Pro B60 is now accepted by `scripts/install.sh` (also with `--pci`) in rc2 (`main`, tag `bline-rc2`). It warns that the B60 is less tried, and writes a smaller 24 GB setting once into `~/.bline/copies.env` (`XEN_CONTEXT=131072 XEN_SLOTS=4 XEN_KV_POOL_TOKENS=262144 XEN_RESERVE=1.6 XEN_VISION=0`), which you can edit. The installer logic is tested with fake machines; the values still need a real B60. Please tell us how it goes: tok/s for one user and for 16, and whether it starts clean.

## Issue #9

Thank you for the careful report, the numbers and the security notes. All four items are fixed in rc2 (`main`, tag `bline-rc2`): (1) the server binds to 127.0.0.1 by default and refuses a non-loopback bind without an API key (`--allow-insecure-bind` to override); (2) media URL fetching resolves the host and refuses loopback, private, link-local, CGNAT, unique-local, multicast, reserved and cloud-metadata addresses (also inside IPv6), connects to the address it checked, and re-checks every redirect; (3) ffmpeg for video has a fixed input format and a protocol whitelist; (4) `compose.yaml` no longer has the docker socket, host pid, host network or your home folder, and publishes the API on 127.0.0.1 behind a key; the old file is `compose.dev.yaml`, development only. The DFlash2 licence wording now says Apache-2.0 and your 2 x B70 8-bit run is in the README Replications table. Still open: the `launch` and `thinking-budget-host` test failures (listed in the release notes). Your 33/34 on the prefix cache did not reproduce on our cards; we added a copy-ordering safety fix anyway. A rerun on the Z6 G4 would be a welcome data point.
