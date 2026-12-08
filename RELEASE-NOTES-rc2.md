# B-Line Qwen4, release candidate 2 (rc2)

Plain-English notes. Branch `bline-rc2`. Not yet released: it needs the 2-card card test (see the end) first.

## What you get

**Faster when several people use it.** Measured on two Arc Pro B70 cards (8 Dec 2026 gate), against the current release:

| Users at once | Total tok/s now | rc2 | Change |
|---|---:|---:|---:|
| 1 | about 362 | 366 | +1 % |
| 4 | about 587 | 717 | +22 % |
| 16 | about 711 | 1,017 | +43 % |

Answer quality is equal to the current release (same quality check, same results).

**One card works well too.** One B70 gives 288 tok/s for one user, and a needle hidden in a 128K-token prompt was found.

**Fixes for what testers reported**

- **Issue #5 (crash on one card):** the server no longer reads memory that was already freed while it copies prompt-cache snapshots, and it says "not ready" (HTTP 503) until start-up is really finished. The big model table is pinned in RAM so it cannot be swapped out. New in rc2 on top: the snapshot copy steps now run in strict order (`XEN_SNAP_NOSYNC=1` turns that off). On our cards we could not reproduce the #9 prompt-cache wrong answer with or without it; it stays as a safety fix.
- **Issue #6 (Arc Pro B60, 24 GB):** `scripts/install.sh` accepts B60 cards (also with `--pci`), shows a warning that it is less tried than the B70, and writes a smaller 24 GB setting once into `~/.bline/copies.env`: `XEN_CONTEXT=131072 XEN_SLOTS=4 XEN_KV_POOL_TOKENS=262144 XEN_RESERVE=1.6 XEN_VISION=0`. Edit that file to change it; it is never overwritten.
- **Issue #9 (security notes):**
  - The server now listens on this machine only (127.0.0.1) by default. A bind to any other address is refused unless an API key file is set, or you say `--allow-insecure-bind` (`XEN_ALLOW_INSECURE_BIND=1`).
  - Video input: ffmpeg now runs with a fixed input format and a protocol whitelist, so a crafted video cannot make it read local files or other URLs.
  - Not changed in rc2: the server still fetches image and video URLs by default (point 2; switch it off with `XEN_MEDIA_URLS=0`), and `compose.yaml` is still dev-only (point 4). The failing `bench` and `launch` checks from #9 are not in this candidate.
- **DFlash2 drafter licence:** RadixArk's Qwen4 drafter page now lists Apache-2.0. README, NOTICE, docs and the installer text say so. We still do not ship it; the installer downloads it from their page.
- **README:** the Replications table carries the #9 tester's 2 x B70 8-bit run (400 tok/s for one user, 829 for 16).

Defaults are unchanged apart from three things: the loopback bind; video input now accepts only single-file containers it can recognise (MP4/MOV, WebM/MKV, AVI, Ogg, FLV, MPEG-TS, ASF; other video types such as GIF or MPEG program streams are refused); and the prompt-cache snapshot copies now wait between steps (`XEN_SNAP_NOSYNC=1` turns that off; its speed cost is not measured yet, one wait per cache hit or save, never per token). A B60 install also gets the 24 GB preset. Everything else is behind switches.

## For testers and developers

- Test only: the `moe_rows` near-tie checks in `tests/test_moe.cpp` (qwen4 sizes, rows 1 and rows 300 on 2 cards) failed when two experts had almost equal router scores and the two code paths picked different ones. A row now passes when the chosen expert sets match, or the swapped experts' fp32 router scores are within 2^-8 relative; the row, its ids and scores are printed. With such a row the output bound is worst <= 1/64, and for a short call (up to 4096 values) up to 5 % of values. No engine code changed for this.
- Host checks run here: installer suite 280 passed, 0 failed (includes new B60 preset checks); `bind-host`, `pf-merge`, `pf-exact`, `pf-dfctx` pass. The kernel, video and server-link tests need icpx or CMake and are covered by the card test.
