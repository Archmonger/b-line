# Updates

<sub>Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).</sub>

New results, fixes and re-measurements for this port, newest first. Each entry says what changed, what was measured,
on what, and where the raw logs are. Older numbers stay as they were; an entry that replaces one says so.

Template for a new entry:

```
## YYYY-MM-DD: <one line>

- What changed: <commit or setting>
- Measured on: <cards, runtime, kernel, build>
- Result: <the numbers, with the bench and its settings>
- Raw logs: <path in this repo, or "not published">
- Replaces: <the earlier number, or "nothing">
```

## 2026-12-08 (Eastern): rc4, picks from upstream Xenithium v0.1.0, tool-call fixes, 12/16 GB cards

- What changed: 25 commits from Niluthon's Xenithium v0.1.0 (list in [CHANGES.md](CHANGES.md)); `tool_choice: "none"` leaves the
  tools out of the Qwen4 and Qwen3.8 prompt (reported in nxtlvlyt/b-line issue #10); a tool call written inside the thinking
  block is returned when the request has tools; the 12 GB / 16 GB small-card presets with the DFlash 2 drafter.
- Measured on: 4 x Arc Pro B70 (Qwen3.8) and 2 x B70 (Qwen4), 8 Dec 2026 (Eastern), rc3 and rc4 binaries back to back, one bench binary.
- Result: Qwen3.8 4 cards, rc4 against rc3 within 2 % at 1, 4 and 16 users (normal and pure writing); Qwen4 2 cards, greedy answers
  identical to rc3 on 8 of 8 short and 2 of 2 long prompts; tool calls and the `"none"` check pass on both models; the GPU gates
  (test_gqa 502 checks, test_qsa 157) pass. Small cards, measured on a B70 capped to the class's memory: 16 GB class 152-270 tok/s,
  12 GB class 101-159 tok/s for one user, answer quality 97.1 % (equal to the uncapped card).
- Raw logs: not published.
- Replaces: nothing. The rc3 Qwen3.8 one-user figures (247 / 310 tok/s) are confirmed, not replaced.

## 2026-12-06: rebased onto upstream Xenithium `ab8e45b8` + tester and stability fixes (#4, #5)

- What changed: rebased B-Line's Qwen4-35B-A3B port onto Niluthon's Xenithium upstream `master` (`ab8e45b8`, 3 Dec
  2026; 40 newer upstream commits including PR #36 batched spec-decode accept, PR #33 B60 L0 v2 D2D copy kernels, PR #34
  prefix-cache policy defaults and resident-snapshot fixes, PR #40 Qwen3 tool-call parser recovery, `prefix_live` short
  follow-ups, `qwen38` MTP pinned copy, quoted image placeholders, and upstream's docs refresh). Wired upstream's
  `XEN_ACCEPT_BATCH=1` (off by default) to Qwen4 / `qwen38` draft-tree QSA and PLE accepts (`qsa_kv_move_many`,
  `ple_move_many`) and ported PR #33's small D2D copy-kernel pattern to `qwen38` head/MTP handoffs and
  `DFlash::save_step_features`. Merged the pending tester-feedback and crash fixes (issues #4 and #5, plus community
  feedback): `/health` `503` readiness gating across `snap_prepin` and warm-up, resident PLE `mlock()` with non-fatal
  fallback and raised memlock limits, Docker `ctest` hard gate excluding only the two known host failures, top-level
  `"enable_thinking"` boolean, 24 GB Arc Pro B60 support in `scripts/install.sh`, Ubuntu 24.04 Docker and
  `XEN_SERVED_NAME` docs, prefix-cache snapshot copy-event sync and host/device UAF fixes, `kv-lend` ×
  `expert-exchange` cross-engine sync + warm-up `DEVICE_LOST` mitigations (behind existing flags), startup device USM /
  PLE pre-publish / warm-up priming and split fixes, and `scripts/b70/gate-lend-uaf.sh`. Full list:
  [CHANGES.md](CHANGES.md).
- Measured on: CPU-only host checks so far (pure-host C++20 unit tests, installer/router suites, `bash -n`, `py_compile`,
  and JSON checks); full oneAPI build and 1-card / 2-card Arc Pro B70 GPU gates are pending before push.
- Result: no new GPU speed numbers yet; all defaults when `kv-lend=off` and `XEN_ACCEPT_BATCH` unset are unchanged
  (except upstream's `--pc-mark-last 1` / `--pc-slot-reserve 1` prefix-cache retention defaults).
- Raw logs: not published.
- Replaces: upstream base `8cabdb1e` (2 Dec 2026) -> `ab8e45b8` (3 Dec 2026); earlier card measurements stand until
  re-gated on this branch.

## 2026-12-06: 8-bit experts allowed on one card

- What changed: the 8-bit experts model is a supported option on one Arc Pro B70, no longer a refusal. The engine is
  unchanged (it needs `XEN_W8_ONE_CARD=1`, which `scripts/b70/serve-1card.sh` now sets for a `w8r1` model, with the
  `qwen4-35b-a3b-w8` preset and one plain speed note). `scripts/install.sh --bits 8` now accepts 1 card and
  `--copies-of 1`, an odd last card becomes a 1-card 8-bit copy, one warning prints the speeds below, and the RAM
  check wants the experts that do not fit the card in host RAM (59 GiB free for the first 1-card copy: about 30 GB of
  experts + the 21 GB table + 8 GiB spare). Two cards per copy stay the default and the recommendation.
- Measured on: our box, one Arc Pro B70, 6 Dec 2026 (night), `XEN_Q38_TP=1 XEN_W8_ONE_CARD=1 XEN_RESERVE=1.6
  XEN_PREFILL_CHUNK=4096` with the 8-bit preset, DFlash2 drafter. 4,643 of the 10,240 experts hot on the card plus
  2,780 lent into KV pages; KV pool 1,048,576 tokens. The installer path itself: fake-machine tests only.
- Result: 142 tok/s for 1 user, 183 tok/s together for 4 users; 16 users not measured. For comparison: 8-bit on two
  cards 364 for 1 user; 4-bit on one card 334 (our own 4-bit; other engines' 4-bit on one B70 are below the 8-bit
  number).
- Raw logs: not published.
- Replaces: "8-bit needs 2 cards" (the 6 Dec entry below, and "one card does not fit" in docs/qwen4-quant.md). The speed
  numbers there stand.

## 2026-12-06: 8-bit experts (Q8) measured on cards; pre-baked download and `install.sh --bits 8`

- What changed: the 8-bit experts option from 5 Dec (int8, one fp32 scale per output row, bf16 activations;
  [docs/qwen4-quant.md](docs/qwen4-quant.md), "Q8 experts option") with the kernel fixes from its card runs (see
  CHANGES.md) is on main. Pre-baked files:
  [nxtlvltech/Qwen4-35B-A3B-B-Line-int8](https://huggingface.co/nxtlvltech/Qwen4-35B-A3B-B-Line-int8) (about 60 GB,
  built with `BITS=8 scripts/b70/bake.sh`, round-to-nearest, no calibration data). `scripts/install.sh --bits 8`
  downloads them, checks every file against `scripts/data/qwen4-35b-a3b-bline-int8.sha256` and serves 2-card copies.
  The 4-bit build and the installer's default are unchanged.
- Measured on: our box, 2 x Arc Pro B70, compute-runtime 26.44; int4 and int8 in one session while other servers ran
  on the box's other cards (about 1.3 kW in all); temperature 0.6, effort `xhigh`, thinking budget 6,144. The
  installer's `--bits 8` path: fake-machine tests only, not yet run on real cards.
- Result:
  - Speed, int8 against int4: 1 user 364 against 424 tok/s; 4 users 595 against 675; 16 users 801 against 839 (totals).
  - Against BF16 (2,048 tokens): KL 0.0272 against 0.0445, same top token 94.5-94.8 % against 92.0 %, perplexity 3.81
    against 3.84 (BF16 3.80).
  - Question bank 253 / 315 for both; coding set 86 / 108 against 87; 0 errors.
  - KV pool on 2 cards: 1,853,568 tokens against 3,406,656. One card: 4,643 of the 10,240 experts fit, 1 user 142
    tok/s, so it needs 2 cards (since the entry above, one card is allowed at that speed).
  - Exactness: the GPU kernel gates' 8-bit sections pass 628 / 628; the KL check is bit-identical at 1 and at 4 rows
    per step.
- Raw logs: not published.
- Replaces: nothing (the 5 Dec entry below has the CPU numbers and estimates from before the cards; they stay as they
  were).

## 2026-12-06: installer: the pre-baked 4-bit download's format check

- What changed: `scripts/install.sh` looked for `ple_embedding_dtype` only at the top level of `config.json`. The bake
  writes it into `text_config`, so a real pre-baked 4-bit download would have stopped after the download with "not this
  installer's 4-bit format" (nothing was used). It now reads `text_config` (the top level as a fallback), and the
  tests' fake pre-baked model has the real layout.
- Measured on: the fake-machine tests, and the check itself on the real `config.json` of both pre-baked repos (failed
  before, passes now). The full download has still not been run end to end.
- Result: no speed or quality change.
- Raw logs: not published
- Replaces: nothing

## 2026-12-06: serve scripts think at xhigh with an 8,192-token thinking budget by default

- What changed: `scripts/b70/serve-1card.sh` and `serve-2card.sh` now set `XEN_EFFORT_RAISE=1` (`high` and an unset
  effort think at `xhigh`) and `XEN_THINKING_BUDGET=8192` (a reasoning block that runs past 8,192 tokens is closed so
  the model answers; a request's own `thinking_token_budget` wins). Set either to 0 for the official behaviour. The
  engine is unchanged. Why: a tester saw long reasoning loops at `medium` (which Qwen4's template treats as `high`),
  and this is the setting that scored best in [docs/qwen4-best-answers.md](docs/qwen4-best-answers.md).
- Measured on: 2 x Arc Pro B70, our question bank (315) and coding set (108), temperature 0.6 (the 4 Dec runs in
  qwen4-best-answers.md; not re-measured for this change).
- Result: `xhigh` + budget 8,192 scored 265 / 102 against 261 / 96 for plain `high`. Speed per token is unchanged; hard
  questions take longer because the model writes more reasoning.
- Replaces: the old serve-script defaults (`XEN_EFFORT_RAISE=0`, no thinking budget).

## 2026-12-05: the installer downloads a pre-baked 4-bit model

- What changed: `scripts/install.sh` step 4 now downloads the pre-baked 4-bit model (`nxtlvltech/Qwen4-35B-A3B-B-Line-int4`,
  about 45 GB) at a pinned revision and checks every file against `scripts/data/qwen4-35b-a3b-bline-int4.sha256`; step 5
  (the bake) is skipped. The files were built from Qwen's originals with `scripts/b70/bake.sh` (round-to-nearest, no
  calibration data). To rebuild them yourself and verify, run the installer with `--from-source` (Qwen's BF16 originals,
  about 106 GB, then the bake). The drafter still comes from RadixArk's page. Disk wanted: about 60 GB + 1 GB instead of about 190 GB.
- Measured on: the installer's fake-machine tests only (`tests/install/`); not run against the real repo yet.
- Result: no speed or quality change (the same files). Download and check time on a real connection: not measured.
- Raw logs: not published
- Replaces: nothing

## 2026-12-05: the installer's first run on real cards (two Arc Pro B70, beside other servers)

- What changed: `scripts/install.sh` gained `--pci`, `--share-host`, `--no-serve` and a busy-card check; then fixes from
  this run: the router turns Nagle off towards the client (TCP_NODELAY), and `bline-ctl.sh` waits `BLINE_STAGGER` only
  between copy starts. See CHANGES.md.
- Measured on: our box, 2 x Arc Pro B70 of 12 (the other cards were serving other models), compute-runtime 26.44.40734.8,
  the installer's own build. The copies ran at the lowest CPU priority on 30 host threads. Bench: xenithium-bench,
  concurrency, thinking off, the same bench and settings as our hand-started server on the same two cards.
- Result:
  - Steps 1-5 (`--no-serve`): checks 3 s, driver download and unpack 4 s, build with the host tests 9 min 21 s (16 jobs;
    30 of 31 host tests passed, the known thinking-budget-host failure), model and drafter found and checked in 1 s.
  - One 2-card copy: up 26 s after its start; without the key or with a wrong key, 401. Greedy output identical to our
    hand-started server on 3 prompts. 1 user 438 and 421 tok/s, 4 users 767, 16 users 1,077 total (the hand-started
    server: 443, 786 and 1,122).
  - Two 1-card copies behind the router (`--copies-of 1`): 1 user 296 tok/s through the router before the TCP_NODELAY
    fix and 333 after it (each copy on its own: 333); 16 users 1,217 before and 1,255 after; 32 users 1,570 before and
    1,557 after (the estimate was 1,546). Each conversation stayed on one copy. `kill -9` of one idle copy, requests for
    150 s: 275 of 276 got 200; the one sent into the dying copy got 502. The supervisor started the copy again 60 s
    later (`BLINE_RETRY_MIN=60`).
  - `--uninstall` removed only what the installer had added; both model folders were unchanged.
- Raw logs: not published.
- Replaces: the 2 x 1-card estimate in docs/install.md (about 1,550 at 16 users per copy), now measured.

## 2026-12-05: 8-bit experts option (int8 rows, W8A16): built, not yet measured on cards

- What changed: a second routed-expert format for Qwen4-35B-A3B, int8 with one fp32 scale per output row and bf16
  activations (`scripts/b70/bake.sh` `BITS=8`; the server reads the format from the checkpoint). Bake, loader, decode and
  prompt-read kernels, presets, `serve-2card.sh` support, refusals; see [CHANGES.md](CHANGES.md) and
  [docs/qwen4-quant.md](docs/qwen4-quant.md) ("Q8 experts option"). The int4 build is unchanged.
- Measured on: CPU only (a 64-core EPYC host, 16 threads; no card was used). The host gates (`moe-w8-host`, `qwen4-host`,
  `quant-host`); the bake; the quality harness behind docs/qwen4-quant.md on the baked files.
- Result: the bake took 2 minutes and wrote 92.6 GB (86.2 GiB: experts 32.3 GB, two-card packs 32.4 GB, engram table
  21.1 GB, trunk 6.7 GB); its files are the int8 math bit for bit (every layer's weights equal the in-memory rule;
  `check-layout --bits 8`: about 1.3-1.7 % weight error against BF16, codes and scales equal). Against BF16, experts only:
  KL 0.0158 and same top token 95.97 % on our chats (int4: 0.0615 / 91.56 %), KL 0.0061 / 97.99 % on
  public plain text (int4: 0.0334 / 95.28 %). Speed, memory and the served KL are estimates until a card window: two cards
  only (15.1 GiB of experts per card), about half the int4 KV pool, decode about 12-23 % slower. Host gates: 26 of 27
  pass (`thinking-budget-host` keeps its 4 known failures); the GPU `moe` gate's W8 sections compile and wait for cards.
- Raw logs: not published (CPU logs and reports stay on the test host).
- Replaces: nothing.

## 2026-12-05: one-command install (`scripts/install.sh`) and several copies behind a router

- What changed: new `scripts/install.sh` (checks, Intel 26.44 runtime, build, model + drafter at pinned revisions with
  sha256, bake, serve, smoke test, `--dry-run`, resume, `--uninstall`), `scripts/bline-ctl.sh` (start / stop / status /
  logs, restarts a copy that dies) and `scripts/bline-router.py` (one port and one API key in front of several copies:
  least-busy, same conversation to the same copy, health checks, backpressure). With 3 to 8 cards the default is copies of
  2 cards each (an odd card makes one 1-card copy); `--copies-of 1` makes 1-card copies. README Quick start is now one
  command; the cookbook stays as the manual path. See [docs/install.md](docs/install.md).
- Measured on: nothing on cards. Host tests only: fake machines for 1, 2, 3, 5, 8 and 12 cards (plan printed, resume after a
  failed step, a killed copy restarted, a new layout on a rerun, card numbers matched by PCI address, uninstall), the
  router against fake backends (passthrough, SSE, key check before the body, stickiness, least-busy, dead copy skipped,
  all-busy 429, client gone mid-stream, no bodies in the log), and the card detection run read-only on a 12-card Ubuntu
  26.04 box.
- Result: no speed numbers. The totals for 3-8 cards in docs/install.md (for example 4 cards as 2 x 2 about 2,240; 8 cards
  as 4 x 2 about 4,490, as 8 x 1 about 6,180 tok/s at 16 users per copy) are copies times the measured one-copy total, an
  estimate that has not been measured. One user stays 443 tok/s on a 2-card copy and 334 on a 1-card copy.
- Raw logs: `tests/install/` holds the tests, not run logs.
- Replaces: nothing.

## 2026-12-05: replications on kernel 7.0.0-44 (#1, #2) and the script fixes they led to

- What changed: four script fixes from the testers' snags. (1) `NEO_DIR`: the old hint printed by `get-neo-26.44.sh`
  was a plain `NEO_DIR=...` line, which the scripts started from that shell never saw; it now says `export`, and
  `env-neo.sh` / `build.sh` name `NEO_DIR` when the folder has no driver. (2) `env-neo.sh` finds oneAPI in the umbrella
  folder, the component layout (`compiler/2026.2*`, `compiler/latest`, oneDNN in `dnnl/...`) or beside `icpx`, takes the
  first with `libsycl.so*`, and names `ONEAPI_LIB` when none; `scripts/oneapi-env.sh` has the same component fallback.
  (3) `start-server.sh` and `make-hot-rank.sh` refuse only containers that can reach the cards (privileged, `/dev/dri`
  device or bind, a device rule for the cards, an Intel CDI device; Docker and Podman), not every container;
  `XEN_OTHER_CONTAINERS_OK=1` skips the check (new `scripts/container-check.sh`).
  (4) `start-server.sh` rejects an `XEN_UNCOMPRESSED` other than `peer`, `all` or `none` with a message naming them.
  The engine is unchanged. Docs: kernel 7.0.0-44 marked as replicated in the cookbook; a Replications table in the README.
- Measured on: the testers' own machines, not ours. [#1](https://github.com/nxtlvlyt/b-line/issues/1): 2 x Arc Pro B70, WRX80 / EPYC workstation,
  kernel 7.0.0-44, runtime 26.44, an earlier build (`6e43f18`). [#2](https://github.com/nxtlvlyt/b-line/issues/2): 2 x Arc Pro B65, EPYC 7302, Ubuntu 26.04.1 stock kernel 7.0.0-44, runtime 26.44.40734.8.
- Result: #1, first run (`6e43f18`): one user 407 tok/s (433 on the bench mix), 16 users 1,223 total, prompt read
  9,123 / 9,240 / 8,792 tok/s at 8K / 32K / 128K, quality 34/34. #1, second run at `e703e6c` (follow-up on r/LocalLLM,
  x16 slots): one user 503 with the new `serve-2card.sh` defaults, 16 users 1,105, prompt read 11,300 / 11,300 / 11,060
  with the switches and 9,240 / 9,250 / 8,760 without (+22 / +22 / +26 %; ours on x8 are within 0.3-1.9 %), KV pool
  3.96M -> 3.41M tokens, quality 34/34; `XEN_UNCOMPRESSED=none` changed nothing on 7.0.0-44 (11,260 / 11,221 / 11,042,
  16 users 1,105 vs 1,107). #2: TP2 328 tok/s for one user and 931 at 16
  (172 for one user with the drafter off), one card 263 (130 with the drafter off), quality 34/34, prompt read
  7.7-8.1K tok/s flat from 2K to 128K.
- Raw logs: in the two issues.
- Replaces: "kernel 7.0 untested" in the cookbook.

## 2026-12-05: chat-calibrated experts measured on the cards; not adopted

- What changed: nothing in the live build. We re-did the chat calibration of the rotated group-128 experts with
  Qwen4's own tokenizer (the first attempt had used another model's token ids) and also fixed a leak where some
  held-out windows overlapped the calibration text.
- Measured on: 2 x Arc Pro B70, the live build and flags, only the expert weights swapped; quality on our question bank
  (105 x 3) and coding set (36 x 3), temperature 0.6, effort high raised to xhigh.
- Result: KL vs BF16 on held-out chat, assistant tokens: 0.052 (live) -> 0.033 (-37 %), same top token 89.9 % ->
  92.3 %. On the cards: bank 254 -> 253 of 315, code 88 -> 91 of 108 (both within run-to-run noise), one user
  443 -> 426 tok/s, 16 users 1,133 -> 966 tok/s total. Lower error did not turn into more right answers, so it is
  not used. The calibrated weights are fitted to private chats and are not published.
- Raw logs: not published.
- Replaces: the "being re-done" note in docs/qwen4-quant.md.

## 2026-12-04: the prompt-read switches are now in this repository

- What changed: the engine code of the two-card prompt-read switches in the two entries below (all off by default in
  the engine), and `scripts/b70/serve-2card.sh` now turns them on together with 8,192-row prompt chunks
  (`PROMPT_SWITCHES=0` starts it without them). The cookbook's step 6a lists each switch, how to turn it off, and the
  numbers. Also in the code, off by default and not used for any number here: decode diagnostics, two decode options
  and an opt-in bf16 wire for the decode MoE sum (CHANGES.md).
- Measured on: nothing new; the numbers are those of the two entries below.
- Result: 2 cards, 8K / 32K / 128K: 8,410 / 8,290 / 7,850 tok/s with the switches off, 11,160 / 11,270 / 10,850 with
  all of them on (two sessions the same day). Decode unchanged. The 2-card KV pool drops from 3.96M to 3.41M tokens.
- Raw logs: not published.
- Replaces: the "not in this repo yet" notes of the two entries below (their numbers stay as measured).

## 2026-12-04: prompt read about 5 % faster again (bigger prompt chunks + two more two-card changes)

- What changed: nothing in this repo's code yet. On our test build of this port, on top of the two-card prompt-read
  switches in the entry below: prompts are read in chunks of 8,192 rows instead of 4,096; each card picks the experts
  (router and top-k) for its own prompt rows and shares the picks; the drafter's context pass for a prompt's last chunk
  runs after the first token is picked, and only over the rows its window keeps. Same output bits as without them on
  every check we ran (greedy and seeded replies, greedy at 32K and 128K, last-token logits bit for bit).
- Measured on: 2 x Arc Pro B70, compute-runtime 26.44.40734.8, DFlash2 drafter on; one session, the previous setup
  measured first with the same prompts.
- Result: prompt tokens / time to the first token, one request at a time, fresh prompts, real source code, median of
  3-4 runs. 8K / 32K / 128K: 10,770 / 10,720 / 10,330 -> 11,160 / 11,270 / 10,850 tok/s (+3.5 / +5.2 / +5.1 %). The
  bigger chunks alone: 11,070 / 11,130 / 10,700. First token for a 128K prompt: 12.7 s -> 12.1 s. A 1M-token prompt:
  3 of 3 needles found, first token 173 s (178 s earlier the same day). Decode unchanged: 1 user 441 -> 442 tok/s,
  16 users 1,133 -> 1,132 tok/s total. Cost: the context pool shared by the 16 slots on the two cards drops from
  3.96M to 3.41M tokens; one request can still be 1M tokens.
- Raw logs: not published.
- Replaces: nothing; the entry below stays as measured.

## 2026-12-04: prompt read measured at 8K to 128K tokens

- What changed: nothing in this repo's code; new measurements (cookbook, Results, "Prompt read by prompt size").
- Measured on: the cookbook setup (2 x Arc Pro B70, and 1 card), the 26.44 runtime, a build of this
  repo's engine code; DFlash2 drafter on.
- Result: prompt tokens / time to the first token, one request at a time, fresh prompts, real source code. 2 cards:
  8,410 / 8,330 / 8,290 / 8,130 / 7,850 tok/s at 8K / 16K / 32K / 64K / 128K; 1 card: 6,530 / 6,450 / 6,370 / 6,210 /
  5,960. The repeated-paragraph prompt of the Radiance R9700 fork's bench reads at the same speed (8,210-8,290 up to
  32K). With two-card prompt-read switches tested the same day (not in this repo yet; same output bits): 10,570 /
  10,660 / 10,620 / 10,420 / 10,240 tok/s, 128K first token 16.7 s -> 12.8 s.
- Raw logs: not published.
- Replaces: nothing. The earlier 2-card 64K / 128K figures (8,120 / 7,880) agree within 0.4 %.

## 2026-12-04: new image set

- What changed: docs only. New phone-readable images in `docs/images/`: `hero.png` (README), `drafter-on-off.png`
  (README, drafting.md), `drafter-tap.png` (drafting.md), `intel-vs-nvidia.png` (cookbook; replaces `ceiling.png`,
  same numbers) and `quant-quality.png` (qwen4-quant.md). Every number in them is already in these docs; no result
  changed.

## 2026-12-04: first public release

- What changed: one commit on top of upstream Xenithium `8cabdb1e` (2 Dec 2026). It holds the Qwen4-35B-A3B port, the
  serving changes for Arc Pro B70, the DFlash2 drafter support (loader, feature tap, serving settings), the cookbook,
  the drafting doc and the one-card proof.
- Measured on: 1 and 2 x Arc Pro B70, compute-runtime 26.44.40734.8, kernel 7.3.7, the engine code in this commit.
- Result, 2 cards: 1 user 439-443 tok/s; 16 users 1,122 tok/s total (80 each while streaming); 1M-token prompt read and
  answered (288 s to the first token).
- Result, 1 card: 1 user 334 tok/s (Xenithium's bench); 16 users 773 tok/s total (56 each); prompts tested to 192K.
  With the drafter off, 141 tok/s; with it on, 322 median over 18 runs (186-426 by prompt type), with the same text.
- Raw logs: `proof/RAW/` (one card, drafter on and off). The two-card bench logs are not published.
- Replaces: nothing.
- Known: `thinking-budget-host` fails 4 checks (as before the port); a structured-output request that hits a thinking
  budget gets the whole close string. See CHANGES.md.

## 4 Dec 2026 - quantization notes
- Added [docs/qwen4-quant.md](docs/qwen4-quant.md): the live formats, KL / top-token on real Qwen4 chat text for live, our group-16 versions and Sergio's XeBit4, and why the live build keeps round-to-nearest group 128 (group-16 was closer to BF16 but not better on our question bank and 14 % slower).
