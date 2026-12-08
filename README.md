# B-Line: Qwen4 on Intel Arc Pro, built on Xenithium

> **Unofficial modified copy.** B-Line is Xenithium by Niluthon (upstream commit `8cabdb1e`) with changes for
> Qwen4-35B-A3B and Intel Arc Pro B70 cards, made in 2026 by nxtlvltech. It is not endorsed by Niluthon and
> the changes have not been contributed upstream. What changed: [CHANGES.md](CHANGES.md); the Qwen4 port:
> [docs/qwen4-35b-a3b.md](docs/qwen4-35b-a3b.md); licence and notices: [LICENSE](LICENSE), [NOTICE](NOTICE). The title
> and the section below ("Qwen4-35B-A3B on Intel Arc Pro B70") are ours; the rest of this README is upstream's
> (its heading was "Xenithium"), unchanged.

## Qwen4-35B-A3B on Intel Arc Pro B70 (B-Line)

![Qwen4-35B-A3B on Intel Arc Pro B70: 439 tok/s for 1 user on 2 cards (439-443 over runs), 322 tok/s median for 1 user on 1 card (141 with the drafter off), 1,122 tok/s total for 16 users on 2 cards, and a 1M-token prompt tested on 2 cards](docs/images/hero.png)

**Credit:** Xenithium is Niluthon's engine (Apache-2.0); this repository is our Qwen4 port and patches on it. The
DFlash2 drafter is RadixArk's ([Qwen4-35B-A3B-Dflash2](https://huggingface.co/RadixArk/Qwen4-35B-A3B-Dflash2); not
included here, no licence published yet). Qwen4-35B-A3B is Qwen's (Apache-2.0). No weights are shipped.

| | 2 cards | 1 card |
|---|---:|---:|
| 1 user, decode | 439-443 tok/s | 334 tok/s |
| 16 users at once, total | 1,122 tok/s | 773 tok/s |
| longest prompt tested | 1M tokens | 192K tokens |
| 1 user, drafter off / on (one card, 18 runs, same text) | | 141 / 322 tok/s (median) |

4-bit experts, int8 dense weights, int8 / int4 KV cache, 16 slots, 1M context, vision on, measured 4 Dec 2026 on
2 x Arc Pro B70 with Intel compute-runtime 26.44.

- [docs/install.md](docs/install.md): `scripts/install.sh`, one command from a fresh box to a served model (1-8 cards).
- [docs/b70-cookbook.md](docs/b70-cookbook.md): build, bake, serve on 1 or 2 cards, bench, every result, known limits (the manual path).
- [docs/drafting.md](docs/drafting.md): the DFlash2 drafter, our loader / feature-tap / serving changes around it,
  acceptance, numbers with it on and off, its licence status and download.
- [proof/PROOF.md](proof/PROOF.md): the one-card numbers with raw stream logs and a script to recompute them.
- [scripts/b70/](scripts/b70): the cookbook's scripts. [UPDATES.md](UPDATES.md): later results, newest first.

![Drafter on vs off on one Intel Arc Pro B70, tokens per second: chat 249 vs 141, code 377 vs 141, maths 419 vs 141, story 186 vs 141; median of all 18 runs 322 vs 141, with the same text either way](docs/images/drafter-on-off.png)

The full proof image, with the greedy rows, min-max ranges and the one-card evidence: [proof/proof.png](proof/proof.png).

### 8-bit experts (`--bits 8`)

An optional build with the routed experts in int8 (one scale per output row, bf16 activations) instead of 4-bit:
answers closer to the BF16 model, at some speed and half the KV room. 2 cards per copy are recommended; one card works at about 142 tok/s for one user (183 tok/s together for 4 users; 16 users not measured; 4-bit on one card: 334). The pre-baked files:
[nxtlvltech/Qwen4-35B-A3B-B-Line-int8](https://huggingface.co/nxtlvltech/Qwen4-35B-A3B-B-Line-int8) (about 60 GB).

```bash
scripts/install.sh --bits 8
```

Measured on our box: 2 x Arc Pro B70, 5 Dec 2026, both builds in one session while other servers ran on the box's
other cards (so the 4-bit speeds are below the table above).

| | 4-bit | 8-bit |
|---|---:|---:|
| 1 user | 424 tok/s | 364 tok/s |
| 4 users at once, total | 675 tok/s | 595 tok/s |
| 16 users at once, total | 839 tok/s | 801 tok/s |
| KL to the BF16 model (lower is closer) | 0.0445 | 0.0272 |
| Same top token as the BF16 model | 92.0 % | 94.5-94.8 % |
| Question bank / coding set | 253 / 315, 87 / 108 | 253 / 315, 86 / 108 |
| KV room on 2 cards | 3,406,656 tokens | 1,853,568 tokens |

Details: [docs/qwen4-quant.md](docs/qwen4-quant.md#q8-experts-option) and [docs/install.md](docs/install.md).

### Replications

Testers have re-run this port on their own machines. The numbers are theirs, from their own runs, as posted in
the issues (#1's second run in its follow-up on r/LocalLLM; the single B60 on r/IntelArc, added with the tester's OK; the two single-B70 rows from public Reddit posts).

| Setup | Cards | Kernel | 1 user, tok/s | 16 users, total tok/s | Prompt read, tok/s | Issue |
|---|---|---|---|---|---|---|
| WRX80 / EPYC workstation, x16 slots, runtime 26.44, oneAPI 2026.2 in Docker | 2 x Arc Pro B70 | 7.0.0-44 (Ubuntu stock) | 503 at `e703e6c` with the `serve-2card.sh` defaults (407 on an earlier build, `6e43f18`) | 1,105 at `e703e6c` (1,223 on `6e43f18`) | 11,300 / 11,300 / 11,060 at 8K / 32K / 128K with the prompt-read switches (9,240 / 9,250 / 8,760 without) | [#1](https://github.com/nxtlvlyt/b-line/issues/1) |
| EPYC 7302, runtime 26.44.40734.8, oneAPI component layout, icpx 2026.2.1 | 2 x Arc Pro B65 (32 GB) | 7.0.0-44 (Ubuntu 26.04.1 stock) | 328 (172 with the drafter off); one card 263 (130 with the drafter off) | 931 | 7,700-8,100 flat from 2K to 128K | [#2](https://github.com/nxtlvlyt/b-line/issues/2) |
| Ryzen 7 9700X, X870 board, runtime 26.44.40734.8, oneAPI 2026.2, published int4 model (`52ea655`), prompt-read switches off, one slot at 258K | 2 x Arc Pro B60 (24 GB) | 7.0.0-44 (Ubuntu 24.04.5) | 332 (agent mix 319) | not run (one slot) | 6,000-6,800 from 2K to 128K | [#4](https://github.com/nxtlvlyt/b-line/issues/4) |
| Ryzen 9 9950X3D, Docker image, runtime 26.44.40734.8 | 1 x Arc Pro B60 (24 GB) | 7.0.0-44 (Ubuntu 24.04.5) | 201 | 273 | 3,164 at 64K | r/IntelArc |
| Ryzen 5 5600 desktop, 46 GiB RAM, card also drives the display, built from source, `serve-1card.sh`, 1M pool / 16 slots | 1 x Arc Pro B70 (x16) | 7.0.0-34 (Ubuntu 24.04.5) | 217-370 by task (temperature 0); ~300 in a long agent session at 40-80K context | not run | 5,926 at ~10K, 5,552 at 134K | [#5](https://github.com/nxtlvlyt/b-line/issues/5) |
| HP Z6 G4 workstation, Xeon Gold 6230R, 192 GB DDR4-2933, PCIe 3.0 x16 to each card, runtime 26.44.40734.8 (unpacked), oneAPI 2026.2.1, 8-bit model, `serve-2card.sh` (1M context, 16 slots), thinking off | 2 x Arc Pro B70 | 7.0.0-44 (Ubuntu 26.04) | 400 (175 with the drafter off; `reproduce.sh` median 331 over 18 runs, 217-516) | 829 (554 at 4 users) | 10,300-10,400 from 8K to 64K | [#9](https://github.com/nxtlvlyt/b-line/issues/9) |
| i5-14400, Proxmox VM with GPU passthrough, 256K, one slot | 1 x Arc Pro B70 | Ubuntu 26.04 (VM) | chat 227, code 314, maths 502, agent 269 (136 with the drafter off, flat to 258K) | not run (one slot) | 6,690 at 8K to 5,621 at 258K | Reddit |

Quality checks: 34/34 on #1, #2 and #4, 34/34 in 10 of 10 reruns on #9 (5 with the prefix cache off, 5 with it on and warm; one earlier 33/34 with the cache on is being looked into), 33/34 on the single B60, 107/107 of the Proxmox tester's own checks (99/99 repeat runs byte-identical). On 24 GB cards all experts fit on two cards; one card holds fewer, so speed drops more. #1's prompt-read numbers with the switches are within 0.3-1.9 % of ours on x8
slots, and on kernel 7.0.0-44 `XEN_UNCOMPRESSED=none` changed nothing in #1's control run (no driver compression there).
Their setup snags led to the script fixes in [UPDATES.md](UPDATES.md) (5 Dec).
Tried it on another card or board? Please open an issue with your hardware, kernel, runtime and `xenithium-bench` output.

#### Qwen3.8-Flash-Next on one card (early community result)

B-Line also builds Xenithium's Qwen3.8-Flash-Next path (125B MoE + 51B n-gram table). Full Qwen3.8 docs and a 4-card
preset are coming; this is a tester's own run, added with their OK.

| Setup | Cards | Model | 1 user, tok/s | Context | Source |
|---|---|---|---|---|---|
| Ryzen 9 9950X, 64 GB DDR5, 2 slots, KV pool pinned to 262144, all cold experts on the CPU (`XEN_MOE_CPU=avx512`, 22 threads), fp8 PLE table read from disk, `XEN_HOT_RANK=auto`, `serve-1card.sh --decode-wire bf16 --step-rows 16` with `XEN_SEG_ROWS=8` | 1 x Arc Pro B70 | int4 g128 auto-round (~4.25 bpw) + fp8 PLE, 124.8 GB | 88.4 (an IQ3_S ~3.4 bpw pack on another engine: ~85) | native 262K | Reddit |

Their tips: the KV pool must hold at least one full context (a 131072 pool with a 262144 context exits with code 2);
step-rows 16 with seg-rows 8 was fastest with the DFlash 2 drafter (8+8 and 32 rows were slower); 22 CPU expert
threads beat 32 on a 9950X; `XEN_HOT_RANK=auto` makes the second start faster.

---

**A native C++20 LLM inference engine and OpenAI-compatible server for Intel Arc Pro B-series GPUs (Battlemage / Xe2).**

- **Native all the way down.** Kernels are SYCL + ESIMD, compiled ahead of time for `bmg`. Memory and queues go
  through Level Zero directly, and the tensor-parallel exchange between cards is the engine's own (no oneCCL).
- **No Python at runtime.** Tokenizer, chat-template renderer (an in-engine Jinja interpreter), reasoning and
  tool-call parsers and sampling are all C++.
- **Built for speed.** Speculative decoding with block drafters (DFlash 2, DSpine b16) and MTP, a prefix cache, step
  graphs, and 1-, 2- or 4-card tensor parallelism.
- **Drop-in API.** `/v1/chat/completions`, `/v1/completions` and `/v1/responses`, with streaming, reasoning, tool
  calls and image / video input.

**Contents:** [Performance](#performance) · [Supported models](#supported-models) · [Quick start](#quick-start) ·
[Requirements](#requirements) · [Install](#install-dependencies) · [Build](#build) · [Run on the host](#run-on-the-host) ·
[Run with Docker](#run-with-docker-compose) · [API](#api) · [Documentation](#documentation) ·
[Repository layout](#repository-layout) · [Licence](#licence)

---

## Performance

Measured with the project's own benchmark, `xenithium-bench`, in its **easy mode**: the way the usual public
benchmarks measure (tasks that repeat or reshape their input, replies that end where the model ends them, a code-led
weighted mean). Every row is one standard-suite run against a live server on one machine with 4x Arc Pro B70,
**power-capped to 220 W per card**. The tool has since merged its modes into one method ([docs/bench.md](docs/bench.md#the-method));
these rows predate it and are rerun with it.

> **Looking for the strict numbers?** The [hard-mode results](docs/performance-hard-mode.md) measure the same
> models on this project's own code and documentation, every reply run to its full length. Their decode numbers are
> lower, and they are the numbers to compare builds with.

| Model | Cards | Slots | Drafter | Decode (tok/s) | Throughput at 1 / 4 / 8 / 16 streams (tok/s) | Prefill 8K / 32K / 128K (tok/s) | Decode at 32K / 109K (tok/s) | TTFT 8K | Quality |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| [Qwen3.8-Flash-Next](docs/benchmark/qwen38-flash-next-4-card-easy.html) | 4 | 16 | DFlash 2 | **353** | 319 / 592 / 693 / 757 | 7,736 / 7,922 / 7,744 | 217 / 186 | 1.0 s | 100 % |
| [Qwen3.8-Flash-Next](docs/benchmark/qwen38-flash-next-2-card-easy.html) | 2 | 16 | DFlash 2 | **145** | 120 / 183 / 205 / 214 | 2,676 / 2,717 / 2,577 | 123 / 99 | 2.9 s | 100 % |
| [Qwen3.8-27B AutoRound](docs/benchmark/qwen38-27b-autoround-2-card-easy.html) | 2 | 16 | DSpine b16 | **273** | 224 / 448 / 652 / 783 | 4,557 / 4,119 / 2,793 | 173 / 135 | 1.7 s | 97 % |
| [Qwen3.8-27B AutoRound](docs/benchmark/qwen38-27b-autoround-1-card-easy.html) | 1 | 8 | DSpine b16 | **155** | 132 / 266 / 389 / - | 2,470 / 2,151 / 1,394 | 97 / 71 | 3.1 s | 97 % |
| [Qwen3.8-27B Swift-1.5](docs/benchmark/qwen38-27b-swift15-2-card-easy.html) | 2 | 16 | DSpine b16 | **272** | 227 / 461 / 687 / 769 | 4,542 / 4,081 / 2,775 | 174 / 151 | 1.7 s | 97 % |
| [Qwen3.8-27B Swift-1.5](docs/benchmark/qwen38-27b-swift15-1-card-easy.html) | 1 | 8 | none | **94** | 88 / 250 / 314 / - | 2,518 / 2,216 / 1,406 | 75 / 61 | 3.1 s | 100 % |
| [Recursive Flint INT4](docs/benchmark/flint-int4-2-card-easy.html) | 2 | 8 | DFlash 2 | **502** | 466 / 704 / 829 / - | 13,010 / 11,184 / 6,551 | 361 / 272 | 0.4 s | 100 % |
| [Recursive Flint INT4](docs/benchmark/flint-int4-1-card-easy.html) | 1 | 8 | DFlash 2 | **334** | 312 / 456 / 534 / - | 8,017 / 6,633 / 3,606 | 219 / 168 | 0.7 s | 94 % |

**How to read the table**

| Column | Meaning |
| --- | --- |
| Cards / Slots | The cards the model runs on, and the requests it serves at once (`XEN_SLOTS`). |
| Drafter | The speculative drafter the server ran: DFlash 2 (a block drafter) or DSpine b16 (16-token blocks); `none` = plain decoding. |
| Decode | The headline: single-stream decode tok/s, the benchmark mix of the categories (code 30 %, reasoning 20 %, prose 15 %, JSON 15 %, edits 10 %, summaries 10 %, a weighted mean). |
| Throughput | Tokens per second of all streams together at 1 / 4 / 8 / 16 requests in flight. `-` = more streams than the setup has slots, so not measured. |
| Prefill | Prompt tokens read per second at 8K / 32K / 128K tokens, prefix cache defeated. |
| Decode at depth | Decode tok/s with a 32K / 109K-token document in context. |
| TTFT 8K | Time to the first token of an 8K-token prompt. |
| Quality | Share of 34 checkable questions answered correctly (greedy). |

Each model name links its self-contained HTML report in `docs/benchmark/`;
[docs/benchmark/README.md](docs/benchmark/README.md) names the run and the settings behind every report. To measure
your own cards, start a server and run:

```bash
build/xenithium-bench run                                     # the standard suite
build/xenithium-bench run --set concurrency.levels=1,2,4,8    # a server with 8 slots
```

The [benchmarking guide](docs/bench-guide.md) explains how it measures, suites and scenarios; [docs/bench.md](docs/bench.md) is
the full reference.

## Trained QSA: faster long-context decode

Dense attention reads the whole KV cache for every token. Trained QSA (query-aware sparse attention) scores the cache with a small trained selector and reads only the best 512 four-token blocks, so decode stays fast as the context grows. It is opt-in; with the bank unset, nothing changes.

| | dense | trained QSA |
| --- | --- | --- |
| Reads per decoded token | the whole KV cache | the selected blocks (above 8,192 tokens) |
| 4 users at 200k context (joint tok/s) | 159.76 | 203.01 |
| 5 users at 176k context (joint tok/s) | 164.98 | 192.03 |
| Needs | nothing | a trained bank, `--kv int8-v4` |

These are the benchmark-only numbers from [docs/trained-k8v4-qsa.md](docs/trained-k8v4-qsa.md), which also holds the short-context and stock-scheduler results.

**Get the bank.** The [trained QSA bank v3 on Hugging Face](https://huggingface.co/Wrapzii/xenithium-qsa-v3-qwen3.8-27b) has a bank for Qwen3.8-27B-class models (Swift-1.5 27B), with its sha256 and training recipe. Put `qsa-indexers.safetensors` in a directory and start the server with `XEN_TRAINED_QSA_DELTA_DIR=<that directory>` and `--kv int8-v4`. For the fastest setup, use the preset `XEN_MODEL_ENV=swift15-27b-int4-baked-qsa scripts/start-server.sh`; its switches are in [docs/recommended-settings.md](docs/recommended-settings.md). Do not combine it with `--attn-select`.

## Supported models

| Model | Arch | Cards | Checkpoint (`~/models/...`) | Drafter (`~/models/...`) |
| --- | --- | --- | --- | --- |
| Qwen3.8 Flash-Next | `qwen38` | 4 / 2 / 1 | `qwen38-w4a16`, `qwen38-w4a16-intel` (W4A16): [Intel/Qwen3.8-Flash-Next-W4A16-AutoRound](https://huggingface.co/Intel/Qwen3.8-Flash-Next-W4A16-AutoRound) | `qwen38-flash-next-dflash2`: [incoai/Qwen3.8-Flash-Next-DFlash2](https://huggingface.co/incoai/Qwen3.8-Flash-Next-DFlash2) |
| Qwen3.8-27B (Swift-1.5) | `qwen35` | 2 / 1 | `swift15-w4a16-autoround` (W4A16): [ukisai/Swift-1.5-Qwen3.8-27b-W4A16-AutoRound](https://huggingface.co/ukisai/Swift-1.5-Qwen3.8-27b-W4A16-AutoRound/tree/main) | `qwen38-27b-dspine-b16`: [tencent/Qwen3.8-27B-DSpine-b16](https://huggingface.co/tencent/Qwen3.8-27B-DSpine-b16)<br>`qwen38-27b-dflash2`: [incoai/Qwen3.8-27B-DFlash2](https://huggingface.co/incoai/Qwen3.8-27B-DFlash2)<br>`qwen38-27b-dflash2-int4-gptq` (GPTQ int4): [Launch80/Qwen3.8-27B-DFlash2-Int4-baked-drafter](https://huggingface.co/Launch80/Qwen3.8-27B-DFlash2-Int4-baked-drafter) |
| Qwen3.8-27B (W4A16 AutoRound)<br>LoRA adapter: [muni501/Qwen3.8-27B-hermes-r32-lora](https://huggingface.co/muni501/Qwen3.8-27B-hermes-r32-lora) ([docs/lora.md](docs/lora.md)) | `qwen35` | 2 / 1 | `Qwen3.8-27B-W4A16-AutoRound`: [dbirks/Qwen3.8-27B-W4A16-AutoRound](https://huggingface.co/dbirks/Qwen3.8-27B-W4A16-AutoRound) (a copy of the same export; Intel's repository is no longer public) | the same three as the row above |
| Qwen3.8-27B (Swift-1.5 Uncensored, GPTQ int4 baked) | `qwen35` | 2 / 1| `swift15-27b-int4-baked` (GPTQ int4 g128, int4 head and MTP layer): [Launch80/Swift-1.5-Qwen3.8-27B-Uncensored-Int4-baked](https://huggingface.co/Launch80/Swift-1.5-Qwen3.8-27B-Uncensored-Int4-baked) | `qwen38-27b-dflash2-int4-gptq` or `qwen38-27b-dflash2` (DFlash 2 only: DSpine needs a bf16 head) |
| Nanbeige4.3-33B | `llama` | 2 / 1 | `nanbeige43-33b-int4` (int4 g32 zero-point): [Nanbeige/Nanbeige4.3-33B-INT4](https://huggingface.co/Nanbeige/Nanbeige4.3-33B-INT4) | - |
| Recursive Flint INT4 | `flint` | 2 / 1 | `flint-int4` (MLX affine int4, 8-bit embedding): [RecursiveSI/flint-int4](https://huggingface.co/RecursiveSI/flint-int4) | `flint-dflash2` |

What each model brings:

- **Qwen3.8 Flash-Next** (MoE + Gated DeltaNet hybrid): MTP or DFlash 2 drafter, prefix cache, step graphs, KV
  lending, images.
- **Qwen3.8-27B**, all three checkpoints (dense, Gated DeltaNet hybrid): MTP layer + DSpine / DFlash 2 drafters, W4A8
  prefill, prefix cache, page-selected attention, images. `models/presets/qwen38-27b-intel.env` starts the AutoRound
  checkpoint. The GPTQ int4 baked checkpoint (AutoGPTQ config, int4 `lm_head`) runs with its MTP layer or a DFlash 2
  drafter with `XEN_SEG_ROWS` 8; DSpine b16 is refused at load (it needs a bf16 head). DFlash 2 drafters load as bf16
  or as GPTQ int4 (4 bits, group 128, symmetric, no act order); the GPTQ drafter is a 1.4 GiB download instead of
  3.6 GiB at the same speed.
- **Nanbeige4.3-33B** (dense Llama): many-row prefill, prefix cache; no drafter in the checkpoint.
- **Recursive Flint INT4** (MoE, 256 experts top-6, sliding-window + full attention with sinks): many-row int4
  prefill, prefix cache, DFlash 2 drafter, step graphs, chat, reasoning and tool calls.

The arch is picked from the checkpoint's `config.json` (`model_type`). Every model is checked against stored goldens:
tokenizer and chat-render output (byte-equal) and the KL divergence of the next-token distribution on fixed token
sets. Each preset in `models/presets/` starts its model with the settings it was tuned for
([docs/server-env.md](docs/server-env.md)).

> **Tip: the fastest Qwen3.8-27B setup runs both drafters.** DSpine b16 (or DFlash 2 with `XEN_SEG_ROWS` 8 if you have
> no 16-token drafter) guesses through 8 streams, and the checkpoint's own MTP layer takes over at 9 and up
> (`XEN_DRAFTER_MTP_FROM` 9, the default). The shipped presets do this; a manual start gets it by setting
> `XEN_DRAFTER_MODEL` and leaving those two settings at their defaults.

> **Model licences.** Every checkpoint and drafter above is a third-party download with a licence of its own, shown on
> the page you download it from (and, for a quantised export, on the licence of the base model behind it). None of
> them is distributed with this repository, and Xenithium's own licence covers none of them: read the terms on each
> page before you download, and keep the licence file that comes with the weights (see [Licence](#licence)).

## Quick start

**Qwen4-35B-A3B on Arc Pro B70 / B65 (this port): one command.** On Ubuntu 26.04 with 1 or more 32 GB cards:

```bash
scripts/install.sh --dry-run     # shows every step, changes nothing
scripts/install.sh               # checks, GPU driver, build, download of the pre-baked 4-bit model (~45 GB, sha256 checked), serve;
                                 # asks before downloads and sudo. --from-source: Qwen's BF16 originals + bake.sh instead (~190 GB of disk)
scripts/install.sh --bits 8      # the 8-bit experts instead (2 cards per copy recommended, 1 card works at ~142 tok/s; ~60 GB download, sha256 checked)
```

It serves an OpenAI API with a generated key (file, never printed). With 3 or more cards it runs several copies behind a
small router. Every step, flag and the card layouts (estimates marked as such): [docs/install.md](docs/install.md). The
manual path, step by step: [docs/b70-cookbook.md](docs/b70-cookbook.md). **New:** run end to end once on real cards (two
of our B70s, 5 Dec 2026; results in [docs/install.md](docs/install.md)), otherwise tested with fakes. If a step fails, the
cookbook is the proven route, and an issue with the installer's output helps.

The rest of this section is the upstream route for the other models. On Ubuntu 26.04 with the `xe` kernel driver, from the
repository root:

```bash
scripts/install-deps.sh          # compiler, oneDNN, Level Zero, GPU driver (apt, via sudo)
scripts/build-host.sh            # build everything (Release, icpx, AOT for bmg)
scripts/launch.sh                # the launcher: pick a model, launch it, benchmark it
```

Or with Docker, no oneAPI on the host: `docker compose build && docker compose run --rm launch`. Then send a request:

```bash
curl -s http://localhost:8000/v1/chat/completions -H 'Content-Type: application/json' \
  -d '{"model": "flint", "messages": [{"role": "user", "content": "Hello!"}]}'
```

## Requirements

**Hardware**

- 1, 2 or 4 Intel Arc Pro B-series cards (developed on Arc Pro B70). A two-card setup needs both cards visible; four
  cards serve Qwen3.8 Flash-Next.
- VRAM: weights per card at TP2 are about 6.5 GiB (Qwen3.8-27B), 8.8 GiB (Nanbeige) and 10.5 GiB (Flint); the rest
  goes to the KV pool. Flint fits on one card at its full 262K context with int8 KV.

**Software** (the versions the engine is built and tested with)

| Component | Version |
| --- | --- |
| OS | Linux with the `xe` kernel driver (Ubuntu 26.04, kernel 7.0) |
| GPU compute runtime | `libze-intel-gpu1` / `intel-opencl-icd` 26.35, `libigc2` 2.41; Level Zero loader `libze1` + `libze-dev` 1.32 |
| Compiler | Intel oneAPI 2026.2: the DPC++/C++ compiler (`icpx`, under `/opt/intel/oneapi`) and its SYCL runtime. Other compilers are refused. |
| oneDNN | oneAPI's package (3.13.2): the W4A8 prefill GEMMs and the opt-in oneDNN prefill attention |
| Build tools | CMake >= 3.28, a C++20 standard library, POSIX threads. No other third-party libraries. |

`scripts/oneapi-env.sh` sets up oneAPI and its oneDNN. Check the cards with `xpu-smi discovery` (or `sycl-ls`): the
B70s must show up as Level Zero GPUs.

## Install dependencies

Only needed to build and run on the host; the Docker image brings its own (see
[Run with Docker Compose](#run-with-docker-compose)). On Ubuntu 26.04 with the `xe` kernel driver loaded (the stock
26.04 kernel has it):

```bash
scripts/install-deps.sh          # apt (via sudo): oneAPI 2026.2 DPC++ compiler, oneDNN, Level Zero, the GPU driver
                                 # (Level Zero + OpenCL), cmake, ninja, ffmpeg
sudo usermod -aG render,video "$USER"   # access to /dev/dri/renderD*; log out and in again
```

<details>
<summary>What <code>install-deps.sh</code> sets up</summary>

`install-deps.sh` adds two apt sources when they are not configured yet, with their keys from `docker/keys/` (checked
by sha256): Intel's oneAPI repository (`apt.repos.intel.com/oneapi`) and the `kobuk-team/intel-graphics` PPA (the Level
Zero loader `libze1` / `libze-dev`, the user-mode driver `libze-intel-gpu1` and `intel-opencl-icd`, `intel-ocloc`;
oneDNN builds its GPU kernels through the OpenCL device, so without `intel-opencl-icd` every oneDNN call fails with
"OpenCL device not found"). Every package these two sources provide is installed at the version the engine is tested
with, named in `docker/deps.lock`: the compiler and SYCL runtime `2026.2.0-863`, oneDNN `2026.1.0-617`, the GPU
compute runtime `26.35.39758.17` with `libigc2` `2.41.15`, the Level Zero loader `1.32.0`, and what they depend on.
The script writes them as apt pins (`/etc/apt/preferences.d/xenithium-deps.pref`), so a later `apt upgrade` leaves them
alone; delete that file to let them move again. The PPA's index keeps only its newest driver build, so a locked build
that has left it is fetched from the PPA's file store as `.deb` files, each checked by sha256.
`XEN_DEPS=latest scripts/install-deps.sh` installs the sources' newest versions instead, without pins; the engine is
not tested with those. Packages of Ubuntu's own archive (cmake, ffmpeg, ...) follow the distribution.
`scripts/install-deps.sh --runtime` installs only what running needs (SYCL runtime, oneDNN, Level Zero,
driver, ffmpeg).

`scripts/oneapi-env.sh` (sourced by the build and test scripts) sets up oneAPI from `/opt/intel/oneapi/2026.2` and its
oneDNN; `XEN_ONEAPI=DIR` / `XEN_DNNL_ROOT=DIR` point elsewhere (then delete `build/CMakeCache.txt` and rebuild). To
have `icpx` and the runtime libraries in every shell, add `source ~/xenithium-beta/scripts/oneapi-env.sh` to
`~/.bashrc`.

</details>

## Build

```bash
scripts/build-host.sh                       # configure (Release, icpx, AOT for bmg) + build everything
scripts/build-host.sh xenithium-server      # or one target (also: xenithium-launch, xenithium-probe, ...)
```

`build-host.sh` sources `scripts/oneapi-env.sh` when `icpx` is not on `PATH`. The manual equivalent:

```bash
source scripts/oneapi-env.sh
cmake -S . -B build -DCMAKE_CXX_COMPILER=icpx -DCMAKE_BUILD_TYPE=Release
cmake --build build -j "$(nproc)"
```

**Tests:** `scripts/test.sh` runs ctest: the `host` suites, then the `gpu` gates when the cards are idle
(`BUILD_DIR=DIR` for another build tree; extra arguments go to ctest, e.g. `-R gqa`).

## Run on the host

Build first (above). Three ways, from the simplest:

**1. Launcher (TUI).** Pick a model, edit the settings, start and watch the server, run benchmarks. See
[docs/launcher.md](docs/launcher.md).

```bash
scripts/build-host.sh xenithium-launch
scripts/build-host.sh xenithium-server
scripts/launch.sh                          # --models DIR to scan another folder for one run
```

**2. Start script with a settings file.** `scripts/start-server.sh` reads `KEY=value` lines from `./server.env` (or
`SERVE_ENV=FILE`), fills in the defaults and starts `build/xenithium-server`. Example `server.env` for Flint:

```bash
XEN_MODEL=$HOME/models/flint-int4
XEN_SERVED_NAME=flint
XEN_SLOTS=4            # concurrent sequences
XEN_CONTEXT=32768      # max context: one request's most tokens (up to 1048576; YaRN past the trained length, Flint needs none)
XEN_TP=2               # 2 = both cards, 1 = one card (XEN_CARD picks which)
XEN_KV=int8
XEN_MODELS_DIR=$HOME/models   # launcher only: the folder its m list scans (default: the project's models/)
```

```bash
scripts/start-server.sh                    # SERVE_DRY_RUN=1 prints the command instead
```

**3. Directly.**

```bash
./build/xenithium-server --model ~/models/flint-int4 --host 0.0.0.0 --port 8000 --slots 4 --context 32768 --tp 2
```

The server binds `0.0.0.0:8000` by default; loading takes ~10-15 s plus a few seconds of warm-up, and it prints
`serving on http://...` when ready. Every setting (environment variable, flag, default, which arch reads it, the
measurements behind the default) is in [docs/server-env.md](docs/server-env.md).

**Models folder.** The launcher's `m` list scans a models folder for the checkpoints you can serve: by default the
project's `models/` folder, which also holds the per-model settings files (the shipped presets in `models/presets/`,
your own beside them, git-ignored). To serve checkpoints from your own folder, set `XEN_MODELS_DIR=<folder>` in
`server.env` (e.g. `XEN_MODELS_DIR=$HOME/models`): the launcher scans it for the model list and the DFlash drafter
lists; the server itself never reads it. `--models DIR` to `scripts/launch.sh` overrides the folder for one run.
What a checkpoint folder contains, where it lives and how to download one is in [docs/models.md](docs/models.md).

## Run with Docker Compose

The image (`docker/Dockerfile`) builds the engine with the same toolchain as the host (oneAPI 2026.2 with its oneDNN,
Level Zero and the GPU driver from the same apt sources at the same locked versions, via `scripts/install-deps.sh`),
runs the host test gates during the build, and ships a runtime image without the compiler. The host needs only Docker
with Compose v2, the `xe` kernel driver and `/dev/dri`; no oneAPI.

```bash
mkdir -p .cache build/launch         # folders the containers write to (else Docker creates them owned by root)
docker compose build                 # image xenithium:beta; the first build ~6 min on 32 cores, later ones ~3 min
docker compose up -d server          # start the server with ./server.env (+ the model's settings file), as scripts/start-server.sh
docker compose run --rm launch       # or: the launcher, as on the host (pick a model, launch, stop, relaunch)
docker compose logs -f server        # load progress; "serving on http://..." when ready (healthy once /health answers)
docker compose down                  # stop it and release the cards
```

`scripts/docker.sh` takes the same arguments (`scripts/docker.sh up -d server`, `scripts/docker.sh run --rm launch`)
and fills in what plain `docker compose` takes from defaults: your user and group ids, the groups of `/dev/dri` and of
the Docker socket, and mounts for checkpoint folders outside your home (below). Use it when your ids differ from the
defaults (uid / gid 1000, render 991, video 44, docker 983) or your checkpoints live outside your home.

<details>
<summary>How the containers see the host</summary>

The containers see the host the way the native tools do, so the native and the Docker paths are interchangeable:

- **Settings are the host's files**: `server.env` (or `XEN_SETTINGS=/work/<file>`: `/work` is this folder),
  `models/` (your per-model settings and the presets), `.cache/` (hot-expert rankings) and `build/launch/` (the
  launcher's state). The server container's command is `scripts/start-server.sh`.
- **Folders**: your home folder is mounted at the same path and `HOME` is yours, so every `~/...` path works:
  checkpoints, the launcher's models folder (`XEN_MODELS_DIR`), drafters. `scripts/docker.sh` also mounts the folders
  of `XEN_MODELS_DIR`, `XEN_MODEL` and `XEN_DRAFTER_MODEL` that lie outside your home (read from the settings file and
  the model's settings file; written to `.cache/compose.mounts.yaml`). A models folder outside your home picked
  later in the launcher needs a new `scripts/docker.sh run --rm launch`.
- **Processes** (`pid: host`): the launcher in Docker sees, stops and relaunches any xenithium server, native or in a
  container, and the host's launcher sees the container's; `scripts/start-server.sh` refuses while one runs, as natively.
- **Network**: the host's, so `XEN_HOST` / `XEN_PORT` from `server.env` apply directly (default `0.0.0.0:8000`). Set
  `XEN_PORT` in the shell too when it is not 8000 (the server container's health check reads it).
- **Cards**: `/dev/dri` is passed in; the containers run as your user with the render and video groups. The host's
  Docker socket is mounted (with its group) so the "containers hold the cards" checks see the host's containers; this
  image's own containers are not counted (their servers are seen as processes). `ZE_AFFINITY_MASK` is passed through.
- **Other tools**: `docker compose run --rm tools xenithium-inspect ~/models/flint-int4` (every `xenithium-*` binary
  of the build is on `PATH`; no argument = a shell). The GPU gates: run `scripts/test.sh` on a host build. The
  launcher's Bench tab runs the image's own `xenithium-bench` ([docs/bench.md](docs/bench.md)).
- Plain `docker compose` takes `XEN_UID`, `XEN_GID`, `XEN_RENDER_GID`, `XEN_VIDEO_GID`, `XEN_DOCKER_GID` from the shell
  or a `./.env` file (else the defaults above) and mounts nothing outside your home.

</details>

## API

OpenAI-compatible endpoints:

| Endpoint | What it does |
| --- | --- |
| `/v1/chat/completions` | Chat: streaming, reasoning in `reasoning`, tool calls |
| `/v1/completions` | Plain completions |
| `/v1/responses` | Stateless Responses: `input` text or items, `instructions`, function tools, streaming events (no `previous_response_id` / stored responses) |
| `/v1/models` | The served model |
| `/health`, `/version`, `/metrics` | Health check, build version, live metrics |

With `XEN_VISION=1` (qwen38, the 27B) chat and Responses messages take images (`image_url` / `input_image`: base64
`data:` URLs or `http(s)` URLs the server downloads) and videos (`video_url`, decoded by an ffmpeg subprocess:
`XEN_VISION_FFMPEG`).

```bash
curl -s http://localhost:8000/v1/chat/completions -H 'Content-Type: application/json' -d '{
  "model": "flint",
  "messages": [{"role": "user", "content": "What is the capital of Australia?"}],
  "max_tokens": 400
}'
```

Chat templates: by default the checkpoint's own `chat_template.jinja` is rendered by the in-engine Jinja interpreter
(`--chat-template auto|builtin|jinja|FILE`, `XEN_CHAT_TEMPLATE`).

## Documentation

| Document | What is in it |
| --- | --- |
| [docs/models.md](docs/models.md) | The models folder: what a checkpoint directory contains, where it lives, and how to download a model |
| [docs/server-env.md](docs/server-env.md) | Every server setting: environment variable, flag, default, the measurements behind it |
| [docs/launcher.md](docs/launcher.md) | The launcher TUI: screens, keys, files |
| [docs/lora.md](docs/lora.md) | LoRA adapters on the dense models: what loads, how the deltas are placed, the measured cost |
| [skills/lora-adapter-support/SKILL.md](skills/lora-adapter-support/SKILL.md) | For contributors' coding agents: extending adapter support (a module, an arch, a variant) step by step |
| [docs/recommended-settings.md](docs/recommended-settings.md) | Swift-1.5 27B: the fastest measured settings per use case, and the pull request behind each |
| [docs/bench-guide.md](docs/bench-guide.md) | How to benchmark a server with `xenithium-bench` |
| [docs/bench.md](docs/bench.md) | The benchmark reference: options, scenarios, how each number is computed |
| [docs/performance-hard-mode.md](docs/performance-hard-mode.md) | The hard-mode performance table |
| [docs/benchmark/README.md](docs/benchmark/README.md) | The HTML reports behind both performance tables, with the run and settings of each |

## Repository layout

| Path | Contents |
| --- | --- |
| `src/arch/<arch>/`, `include/xenithium/arch/<arch>/` | everything model-specific: the arch module (`arch.cpp`), the runtime (`model.cpp`), its `core::StepModel` adapter and serving backend (`serve.cpp`); `qwen35`'s runtime also serves `llama` and `flint` |
| `src/kernels/<family>/` | SYCL / ESIMD kernels by family: `gemm`, `attention`, `linear_attention`, `moe`, `residual`, `embed`, `head`, `drafter`, `comm` (+ the `tile` headers) |
| `src/model/`, `src/load/`, `src/rt/` | checkpoint reader, config, placement, the arch registry; the dense-weight loader; Level Zero runtime and the two-card fabric |
| `src/core/`, `src/server/`, `src/serve/` | batching engine and sampler, HTTP server, the serving-backend registry |
| `src/text/` | tokenizer, Unicode tables, Jinja interpreter, chat formats and parsers (`src/text/chat/`) |
| `tools/server/` | `xenithium-server`: options, then the arch's serving backend |
| `tools/launch/` | the launcher TUI |
| `tools/probe/`, `tools/kl/`, `tools/lookahead/`, `tools/bake/`, `tools/quant/` | kernel probes, log-prob dumps and KL compare, bake and quantisation tools |
| `tools/bench/` | `xenithium-bench`: the benchmark suites against any OpenAI-compatible endpoint (`docs/bench.md`) |
| `tests/`, `tests/data/` | gates (ctest labels `host` / `gpu`) and goldens |
| `cmake/Xenithium.cmake` | the target helpers every `CMakeLists.txt` uses |
| `docs/` | settings reference, launcher guide, benchmarking guide and reference, the hard-mode performance table |
| `docs/benchmark/` | the HTML reports behind the performance tables, one run per model and card count |
| `docker/Dockerfile`, `compose.yaml`, `scripts/docker.sh` | the image (build + runtime stages), the Compose services `server`, `launch`, `tools`, and the compose wrapper |
| `scripts/install-deps.sh` | system packages (apt: compiler, oneDNN, Level Zero, GPU driver), for the host and the image |

## Licence

Xenithium is licensed under the Apache License, Version 2.0 (see [LICENSE](LICENSE)); all rights not expressly granted
by that licence are reserved by Niluthon, who develops and owns the engine (see [NOTICE](NOTICE)).

That covers what this repository holds: the engine's code, its documentation, its tests and its benchmark text. The
models it runs are not part of it. Every checkpoint and drafter in the Supported models table is downloaded from its
own source under the terms that source sets — including the licence of the base model a quantised export was made
from — and this project neither grants nor changes those terms. Check the licence on each download page and meet it
before using the weights or passing their output on; [NOTICE](NOTICE) names the third-party parts of the engine itself.
