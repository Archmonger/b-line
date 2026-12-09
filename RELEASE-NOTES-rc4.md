# B-Line rc4: tool-call fixes, picks from upstream Xenithium v0.1.0, 12 and 16 GB cards

B-Line is our modified fork of Niluthon's Xenithium. rc4 is a pre-release on top of rc3: same speed on the 4-card Qwen3.8 and the 2-card Qwen4 setups, with fixes for tool calls, 25 commits taken from Niluthon's Xenithium v0.1.0, and an experimental path for 12 GB and 16 GB cards. Upgrade from rc3 if you use tool calls or want the row-reader hardening.

## What is new

- **`tool_choice: "none"` no longer returns an empty reply** (Qwen4 and Qwen3.8). The tools were still shown to the model, it wrote a call, the call was dropped and the client got an empty answer with `finish_reason: stop`. The tools are now left out of the prompt, so the model answers in text. Reported in nxtlvlyt/b-line issue #10.
- **A tool call written inside the thinking block is returned** when the request has tools (Qwen3.8 and Qwen4). Before, the call stayed in the reasoning text and no tool call came back. Upstream Xenithium commit 854dd06 (Wrapzii).
- **Small-card preset with the drafter on.** Qwen4 on one 12 GB or 16 GB Arc card (B580, Pro B50) with most experts in host RAM: `scripts/install.sh --small-cards` or `scripts/b70/serve-smallcard.sh`. Experimental and opt-in; see the numbers below. Needs about 45 GiB of free host RAM. The first start has no hot-expert ranking (the server only uses a recorded one at the next start), so `serve-smallcard.sh` puts in place a ranking recorded on our test runs (route counts only); without it a first 16 GB start read about half the speed.
- **Picks from Niluthon's Xenithium v0.1.0** (cherry-picked, author and message kept; the upstream commit id is in each message):
  - decode kernels and the launch profile: `7bbed59` (Arc Pro B50 card row), `57c7a69` (one launch profile per set of cards), `9e15572` (GDN block by thread slots), `59eb354` (packed W4 decode and hyper-connection up-mix forms), `5dc4621` (up-mix shares the silu operand at 9+ rows). On a B70 these give the same bits and the same speed (we measured within 2 %); they matter on cards with fewer Xe cores.
  - robustness: `2499685` (row reader: no readahead, retried reads, slow-gather logs), `e7e98c5` and `eb54fe3` (`--ple-dir`: read the n-gram table from another folder), `ca048f1` (SSE keep-alive comment lines while a stream is silent, so clients stop timing out and resending the prompt; `--sse-keepalive-ms`, default 5000, `0` = off), `6925105` (deep-lookup crash fix).
  - chat parser: `854dd06`.
  - opt-in, off by default here: decode attention on the fa body for long chains and wide trees (`f5b7491`, `6a6109e`; `XEN_ATTN_DEC_FA=1`), deep lookup for copying requests (`4023042`; `XEN_LOOKUP_DEEP=1`), Qwen4 prefill attention on integer XMX (`5f0152f` ... `422129d`, 11 commits; `XEN_QSA_PF_XMX=1|2|3`). Upstream turns the first two on; we kept them off because they change the order of sums or the step shape and we have not measured a gain on our cards.
  - not taken: the web console and Docker, upstream's own Qwen4 port, 128-row steps, the settings catalog.
- **Low-RAM hosts (32 GB system RAM):** a short docs section in `docs/install.md` says to set `XEN_PLE_RESIDENT=0` and `XEN_PREFIX_CACHE_GIB=3` there (reported in nxtlvlyt/b-line issues #11 and #12). Docs only; the installer does not pick these yet.
- Everything from rc3 stays.

## Why upgrade from rc3: a Qwen3.8 boot failure we saw once

In our rc3 against rc4 card test (8 Dec 2026, Eastern), one of the two rc3 Qwen3.8 boots stopped during the run; its server log says `server: qwen38 model: card 0 timed out waiting for the step's PLE rows`. We saw it once in the two rc3 boots; the other rc3 boot and both rc4 boots ran to the end, and we have not established the cause. rc4's row-reader hardening is a possible fix. It is upstream's change upstream's row-reader hardening (a failed or short read is retried up to four times, the table is read without readahead, slow gathers are logged) and targets slow or failing row reads; whether it was the cause here we do not know, so read it as a possible fix, not a shown one. If you see the message on rc4, please open an issue with the server log.

## Numbers (8 Dec 2026, Eastern)

The GPU gates and the card tests below ran on the rc4 build of commit 43fc463. The release tip adds the 12 GB / 16 GB small-card code on top of it; that code has its own card smoke (see Known issues).

Qwen3.8-Flash-Next, 4 x Arc Pro B70 in one PCIe root complex, rc4 against rc3 (same bench, same day, two boots of rc4, one usable boot of rc3 as above), total tok/s:

| users | normal answers rc3 / rc4 | pure writing rc3 / rc4 |
|---:|---:|---:|
| 1 | 242 / 249, 243 | 313 / 317, 313 |
| 4 | 420 / 415, 410 | 547 / 534, 549 |
| 16 | 695 / 690, 710 | 810 / 827, 823 |

All within 2 %: rc4 does not claim a speed gain. Qwen4, 2 cards: greedy answers identical to rc3 on 8 of 8 short prompts and on a 6K and a 32K prompt (rc4 defaults). The GPU gates pass on rc4: test_gqa 502 checks, test_qsa 157 checks (also with `XEN_QSA_PF_XMX=2`).

**Against upstream Xenithium v0.1.0** (same cards, same day, one bench binary, "tied" = inside the larger of 3 % and the run-to-run spread):
- Qwen3.8, 4 cards (rc3 build): normal answers 1.53 times upstream's at 8 users and 1.37 at 16 users; pure writing 1.40 times at 16 users; tied at 1 and 4 users on both workloads; pure writing at 2 users about 6 % behind.
- Qwen4, 2 cards (rc3 build): tied on pure writing at 1 to 16 users; on normal answers tied at 1 and 2 users and 3 to 8 % behind at 4 to 16 users. With upstream's context set to 1M tokens, as ours is, the normal-answers rows read 5.9 % behind at 4 users, tied at 8 and 3.6 % behind at 16. We do not claim to be faster on Qwen4.
- Each side ran its own thinking setting (upstream's default, ours as shipped), so the normal-answers rows are not a like-for-like thinking comparison; the pure-writing rows run with thinking off on both sides.

Tool calls: in a host test of six agent tasks (read a file, search code, run tests, weather, ticket, and one that needs no tool; model outputs reconstructed, not recorded) rc3 fails every tool task when the model writes the call inside its thinking block (20 of 43 checks), rc4 passes 43 of 43. On the cards, rc4 returned the right call on 18 of 18 runs of those tasks on both Qwen3.8 and Qwen4. The `tool_choice: "none"` weather prompt gave a non-empty text answer on rc4 for both models, with thinking on and off; on rc3 Qwen4 it gave an empty reply.

Small cards, measured on a 32 GB Arc Pro B70 capped to the class's memory (**not on a native small card**), one user, drafter on: 16 GB class 152-270 tok/s depending on the text (210 on a mixed benchmark, peak VRAM 15.6 GiB), 12 GB class 101-159 tok/s (137 mixed, peak 11.6 GiB), against 335 tok/s on the uncapped card; answer quality 97.1 % on our test set, equal to the uncapped card. A native B580 or Pro B50 has less memory bandwidth than a B70, so expect lower numbers there.

Qwen4 prefill with `XEN_QSA_PF_XMX=2` (2 cards) read 3-5 % slower than the default at 6K and 32K and its greedy text differs from the default (the kernel is not bit-identical), so it stays off. Prefill speed with the default settings is unchanged (about 9,850 tok/s at 6K, 10,300 at 32K, 2 cards).

## Known issues

- Qwen3.8 with 2 to 4 users at once is slower per user than it should be. The fix is not in rc4.
- Three host tests fail as in rc3: `launch` (3 checks), `thinking-budget-host` (4 checks) and `bench` (does not build without the embedded corpus step); serving is unaffected.
- Against upstream's reference encoder for Qwen4, two edge cases differ: a tool parameter value wrapped in CRLF keeps the CR and LF, and the parts of a multi-part tool result are joined with a newline. Both are rare; the six-task set is unaffected.
- The small-card path has never run on a native 12 GB or 16 GB card, and the small-card code added after the card tests above gets its own card smoke before the release is announced as tested.
- Qwen3.8 with cards split across PCIe root complexes (host-staged transport) is safe but has no measured speed yet.

## Credits

- Niluthon, for Xenithium, which B-Line forks, and for every upstream commit above; Wrapzii for the upstream commits they authored in that list.
- Xe Serve (SergiioB, Apache-2.0) for the idea of running Qwen4-35B-A3B on 12-16 GB cards with experts in host RAM.
- Issue #10 (`tool_choice: "none"` empty reply) was reported in nxtlvlyt/b-line issue #10.
- Qwen, for Qwen3.8-Flash-Next and Qwen4-35B-A3B; Intel, for the public AutoRound int4 checkpoint of Qwen3.8-Flash-Next; RadixArk (Qwen4 drafter) and Inco AI (Qwen3.8 drafter) for the DFlash 2 drafters (downloaded from their own pages, never re-hosted).
- Testers of earlier releases: issues #5, #6, #9 and PR #3.
