# B-Line Qwen4, release candidate 2 (rc2)

B-Line is our modified fork of Niluthon's Xenithium. rc2 is a pre-release: the card gate passed, but we want more hardware reports before calling it final.

## Numbers (card gate, 8 Dec 2026, build 1b749a3)

Basis: the int4 rc2 candidate against our live 8-bit Qwen4 server, same box (2 x Arc Pro B70), same day. The live server was serving real traffic during the run, so its numbers are what a working server gives, not an idle best case.

| Users at once | Live 8-bit server (tok/s) | rc2 int4 (tok/s) | Change |
|---:|---:|---:|---:|
| 1 (one answer's speed) | 316.2 | 430.7 | +36 % |
| 4 (all answers together) | 593 | 717 | +21 % |
| 16 (all answers together) | 568 | 1,060 | +86 % |

- Quality is the same within noise: question bank 86/105 against 87 for live; code set 30/36 against 31.
- Greedy answers match the public int4 reference: 8/8 raw prompts, 6/6 chat prompts.
- One card (one B70): 264 tok/s for one user, a needle hidden in a 132,095-token prompt (about 128K) was found, prefill 5,668 tok/s.
- The prompt-cache crash check (`gate-lend-uaf`, issue #5) passed on the cards, and the safety guards all held.

## What is in rc2

- **Issue #9 security items:**
  - The server listens on 127.0.0.1 only by default. Another address is refused unless an API key file is set or you pass `--allow-insecure-bind` (`XEN_ALLOW_INSECURE_BIND=1`).
  - Media URL fetching resolves the host first and refuses loopback, private, link-local, CGNAT, unique-local, multicast, reserved and cloud-metadata addresses (IPv4, IPv6 and IPv4 hidden inside IPv6). It connects to the address it checked and re-checks every redirect. `--media-domains` and `XEN_MEDIA_URLS=0` still work.
  - Video input: ffmpeg runs with a fixed input format and a protocol whitelist.
  - Docker: `compose.yaml` no longer has the docker socket, host process table, host network or your home folder. The API is published on 127.0.0.1 behind an API key (`scripts/docker.sh` makes `./api-key`). The old file is `compose.dev.yaml`, development only.
- **Issue #5 (one-card crash):** no more reads of freed prompt-cache snapshot memory; `/health` answers 503 until start-up is finished; the big model table is pinned in RAM; snapshot copy steps run in strict order (`XEN_SNAP_NOSYNC=1` turns that off).
- **Prefix-cache fix:** the same ordering fix covers the wrong prefix-cache answer reported in #9 (we could not reproduce it on our cards; it stays as a safety fix).
- **Issue #6 (Arc Pro B60, 24 GB):** `scripts/install.sh` accepts B60 cards (also with `--pci`), warns that it is less tried than the B70, and writes a 24 GB preset once into `~/.bline/copies.env` (`XEN_CONTEXT=131072 XEN_SLOTS=4 XEN_KV_POOL_TOKENS=262144 XEN_RESERVE=1.6 XEN_VISION=0`). Edit it freely; it is never overwritten. The preset values still need a real B60 report.
- **Faster downloads:** 16 parallel workers (`BLINE_HF_WORKERS`) and Hugging Face hf_xet high-performance mode; total size and a rough time are shown before a download starts; resume, pinned revisions and sha256 checks are unchanged. The speed-up has not been timed on a real download yet.
- **SECURITY.md:** what the installer does step by step, every download URL with its pinned revision and checksum, no telemetry, local-only defaults, how to report a vulnerability. README has a short "Is this safe?" paragraph.
- **JSON Schema `pattern` in structured output (PR #3, thanks to nicois):** string patterns in a schema are now followed instead of answering 400; `tool_choice` errors name `tool_choice`.
- **Drafter licence wording:** RadixArk's Qwen4 drafter page lists Apache-2.0; README, NOTICE and docs say so. We do not ship or re-host it; the installer downloads it from their page.
- **README:** the Replications table carries the #9 tester's 2 x B70 8-bit run.

Defaults changed: loopback bind; media URLs may not name internal addresses; `compose.yaml` is the safe one; video input accepts only recognisable single-file containers (MP4/MOV, WebM/MKV, AVI, Ogg, FLV, MPEG-TS, ASF); snapshot copies wait between steps (one wait per cache hit or save, never per token; its cost is not measured). A B60 install gets the 24 GB preset.

## Known issues

- Host tests `launch` (3 checks: the "ranking none yet" pair and the `XEN_W8_ONE_CARD` schema row) and `thinking-budget-host` (4 checks) fail the same way as before rc2. They are test-side problems, not found in the card gate.
- The `moe_rows` near-tie checks (two experts with almost equal router scores picking differently) are tolerated: a row passes when the chosen experts match or their fp32 scores are within 2^-8 relative. Test change only; no engine code changed. Same numbers on released main.
- Five kernel tests need icpx and were not built in the gate (kernels, w4kn, gdn, rows16, tqsa-accept).

## Credits

- Niluthon, for Xenithium, which B-Line forks.
- RadixArk, for the Qwen4 DFlash2 drafter (downloaded from their page, never re-hosted).
- Testers: issue #5 (one-card crash report), issue #6 (Arc Pro B60), issue #9 (security notes, benchmark numbers, prefix-cache report, slow-download report), and nicois for PR #3.
