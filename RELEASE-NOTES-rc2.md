# B-Line Qwen4, release candidate 2 (rc2)

Plain-English notes. Branch `bline-rc2`. Not yet released: the card test is not fully green yet (see "Card test status" at the end).

## What you get

**Faster when several people use it.** Measured on two Arc Pro B70 cards, rc2 against the current release, same machine, same hour (gate run `/home/nxtlvl/claude-jobs/c272-bline-gate/run-20261208T181648Z`, 8 Dec 2026, `VERDICT.txt`; build `a016af89`):

| Users at once | Total tok/s now | rc2 | Change |
|---:|---:|---:|---:|
| 1 | 352 | 402 | +14 % |
| 4 | 589 | 736 | +25 % |
| 16 | 605 | 1,029 | +70 % |

The 1-user figure is the speed of one answer being written; 4 and 16 users are all answers together. Answer quality is the same within noise: the quality set scored 86 of 105 against 87 for the current release, and the coding set 30 of 36 against 31 (the gate allows one point). An earlier run the same day (`run-20261208T170856Z`) gave 366 vs 362, 717 vs 587 and 1,017 vs 712 for the same three rows: the rc2 numbers repeat within a few percent, the "current release" baseline moves more (605 to 712 at 16 users), so the gain at 16 users is between +43 % and +70 %.

**One card works well too.** One B70 gives 300 tok/s for one user (same run), and a needle hidden in a 132,095-token prompt (about 128K) was found.

**Fixes for what testers reported**

- **Issue #5 (crash on one card):** the server no longer reads memory that was already freed while it copies prompt-cache snapshots, and it says "not ready" (HTTP 503) until start-up is really finished. The big model table is pinned in RAM so it cannot be swapped out. New in rc2 on top: the snapshot copy steps now run in strict order (`XEN_SNAP_NOSYNC=1` turns that off). On our cards we could not reproduce the #9 prompt-cache wrong answer with or without it; it stays as a safety fix.
- **Issue #6 (Arc Pro B60, 24 GB):** `scripts/install.sh` accepts B60 cards (also with `--pci`), shows a warning that it is less tried than the B70, and writes a smaller 24 GB setting once into `~/.bline/copies.env`: `XEN_CONTEXT=131072 XEN_SLOTS=4 XEN_KV_POOL_TOKENS=262144 XEN_RESERVE=1.6 XEN_VISION=0`. Edit that file to change it; it is never overwritten.
- **Issue #9 (security notes):**
  - The server now listens on this machine only (127.0.0.1) by default. A bind to any other address is refused unless an API key file is set, or you say `--allow-insecure-bind` (`XEN_ALLOW_INSECURE_BIND=1`).
  - Video input: ffmpeg now runs with a fixed input format and a protocol whitelist, so a crafted video cannot make it read local files or other URLs.
  - Media URL fetching (point 2): the server now resolves the host first and refuses loopback, private (RFC1918), link-local, CGNAT, unique-local, multicast, reserved and cloud-metadata addresses (169.254.169.254 among them), for IPv4, IPv6 and the IPv4 hidden inside an IPv6 address (mapped, compatible, NAT64, 6to4, Teredo, and numeric spellings such as `http://2130706433/`). It connects to the address it checked (no second lookup) and runs the same check on every redirect. `--media-domains` still limits it to a list of hosts; `XEN_MEDIA_URLS=0` still switches fetching off.
  - Docker (point 4): `compose.yaml` no longer has the docker socket, the host's process table, the host network or your home folder. The API is published on `127.0.0.1` only behind an API key (`scripts/docker.sh` makes `./api-key`), checkpoint folders are mounted read-only. The old everything-shared file is `compose.dev.yaml`, with a warning, for development and the launcher TUI (`XEN_COMPOSE_DEV=1 scripts/docker.sh ...`).
  - Not in this candidate: the failing `bench` and `launch` ctest checks from #9.
- **Faster model downloads** (a tester said they were very slow): `scripts/install.sh` and `scripts/download-model.sh` now ask `hf` for 16 parallel workers (`--max-workers`, `BLINE_HF_WORKERS` changes it) and switch on Hugging Face's hf_xet high-performance mode (`HF_XET_HIGH_PERFORMANCE=1`). Both names were checked in the source of huggingface_hub 2.5.0 and hf_xet 1.8.0. Before a download starts you see its total size and a rough time (`BLINE_HF_ESTIMATE=0` skips that check). A stopped download still resumes, the revisions stay pinned, and every file is still checked against its sha256 afterwards. We did not time a real download here (no card or network test in this step), so the speed-up is not measured yet.
- **Trust page:** new `SECURITY.md` lists what the installer does step by step, every URL it downloads from with its pinned revision and sha256 check, that there is no telemetry (we also switch off the `hf` tool's own usage ping for our downloads), the local-only defaults, and how to report a vulnerability. The README has a short "Is this safe?" paragraph linking it.
- **JSON Schema `pattern` in structured output (pull request #3, thanks to nicois):** a string `pattern` in a schema, such as the ones agents put in tool parameters, is now followed instead of answering 400. `tool_choice` errors name `tool_choice`. Already on `main` before rc2; rc2 includes it (merged with the rc2 changes; its host test cases pass in the `server` test).
- **DFlash2 drafter licence:** RadixArk's Qwen4 drafter page now lists Apache-2.0. README, NOTICE, docs and the installer text say so. We still do not ship it; the installer downloads it from their page.
- **README:** the Replications table carries the #9 tester's 2 x B70 8-bit run (400 tok/s for one user, 829 for 16).

Defaults are unchanged apart from these: the loopback bind; media URLs may not name internal addresses; `compose.yaml` is the safe one; video input now accepts only single-file containers it can recognise (MP4/MOV, WebM/MKV, AVI, Ogg, FLV, MPEG-TS, ASF; other video types such as GIF or MPEG program streams are refused); and the prompt-cache snapshot copies now wait between steps (`XEN_SNAP_NOSYNC=1` turns that off; its speed cost is not measured yet, one wait per cache hit or save, never per token). A B60 install also gets the 24 GB preset. Everything else is behind switches.

## For testers and developers

- Test only: the `moe_rows` near-tie checks in `tests/test_moe.cpp` (qwen4 sizes, rows 1 and rows 300 on 2 cards) failed when two experts had almost equal router scores and the two code paths picked different ones. A row now passes when the chosen expert sets match, or the swapped experts' fp32 router scores are within 2^-8 relative; the row, its ids and scores are printed. With such a row the output bound is worst <= 1/64, and for a short call (up to 4096 values) up to 5 % of values. No engine code changed for this.
- Host checks run here: installer suite 285 passed, 0 failed (includes the B60 preset checks and the new download checks); `fetch` 110 checks, 0 failures (new: every denied address class, numeric spellings, redirect hops, the loopback test seam); `bind-host`, `pf-merge`, `pf-exact`, `pf-dfctx` pass; `docker compose config` accepts both compose files. The kernel tests need icpx and are covered by the card test. Host tests built with g++ on the merged tree: all pass except `thinking-budget-host` (4 checks, as before rc2), `launch` (3 checks: the 'ranking none yet' pair and the `XEN_W8_ONE_CARD` schema row, as before the merge) and `server` (2 checks: the `http` image URL checks, which fetch from this machine's own loopback address and so meet the media-URL guard; same before the merge).
- Test seam: `FetchOptions::ssrf_test_loopback` lets the fetch tests reach their local server. Nothing in the server, its command line or its environment sets it.

## Card test status (gate run `run-20261208T181648Z`, build `a016af89`, which does not yet contain the SSRF, compose or download changes)

The gate's own verdict for that run is FAIL, and rc2 should not be called released until these are closed:

- Speed and quality rows above passed their bars.
- `gate-lend-uaf.sh` (the issue #5 check) failed 5 of 5 because the servers it started exited at start-up: a local `models/<id>.env` with a 1M context made them refuse the 262,144-token pool. This candidate carries the fix (`cff0215`: the script pins `--context 262144`; the kv-lend-warmup and kv-lend-exchange launches, which use other pool sizes, now pin their own `--context` too). It needs one more card run to count as green.
- The Qwen4 ctest gate showed 6 failing `moe_rows` near-tie lines; this candidate carries the test-only tolerance for them (see above). Five more kernel tests were not built in that run.
- Greedy answers of the candidate matched the current release on 1 of 8 raw prompts and 4 of 6 chat prompts (prompt-text equality passed). This is not explained yet and needs a look before release.
