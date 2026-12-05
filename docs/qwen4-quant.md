# How we quantized Qwen4-35B-A3B for the B70 (and what we tried)

## What the live build uses

| Part | Format | Why |
|---|---|---|
| Routed experts (40 layers x 256) | int4, group 128, round-to-nearest (`bake.sh rtn`, ~1 min on CPU) | the bulk of the bytes; this engine's fastest expert path |
| Dense trunk (attention / QSA, Gated DeltaNet in/out projections, shared expert, hyper-connection mixers) | BF16 on disk, converted to int8 per row when the server loads it | half the bytes of BF16 for a small quality cost (below) |
| Engram / per-layer embedding table (20.5B params) | int8 per row with an fp32 scale (rel. error 0.65 %), kept in host RAM | 16 rows read per token, so RAM is fine |
| lm_head | int8 per row | runs at ~92 % of the card's bandwidth |
| Router, shared-expert gate, indexer, conv, norms | BF16 | tiny and sensitive |

## Quality on real Qwen4 chat text

Measured against the BF16 model on 8 held-out chat windows (5,464 Qwen4 tokens, BF16 perplexity 4.30), full model,
CPU harness. Lower KL is closer to BF16; "same top token" is how often the quantized model picks the BF16 model's
next token.

| Version | Experts | KL mean | Same top token |
|---|---|---:|---:|
| **Live (this cookbook)** | int4 g128 round-to-nearest | 0.061 | 91.6 % |
| Ours, Hadamard-rotated group-16 GPTQ, generic calibration | int4 g16 | 0.040 | 92.7 % |
| Ours, rotated group-16, best | int4 g16 | 0.043 | 92.5 % |
| Sergio's XeBit4, complete model ([SergiioB](https://huggingface.co/SergiioB/Qwen4-35B-A3B-XeBit4)), HC + lm_head int8 | int4 g16 + 4-bit trunk | 0.056 | 91.4 % |
| Sergio's XeBit4, experts only (rest as live) | int4 g16 | 0.039 | 93.1 % |

![Same top token as BF16 for five 4-bit versions of Qwen4-35B-A3B: SergiioB XeBit4 experts only 93.1 % (KL 0.039), ours rotated group-16 generic calibration 92.7 % (KL 0.040), ours rotated group-16 best 92.5 % (KL 0.043), live build int4 group 128 91.6 % (KL 0.061), SergiioB XeBit4 complete model 91.4 % (KL 0.056)](images/quant-quality.png)

What we learned:

- **The experts decide most of the error.** Keeping the hyper-connection mixers or the whole trunk in BF16 instead
  of int8 moved KL by about 5 %, inside the noise, and would cost about 10 % speed. Once the experts are 4-bit, the
  int8 trunk adds only ~11 % on top.
- **Group-16 rotated experts are closer to BF16** (KL 0.040 vs 0.061), but they did not answer better on real work:
  on our question bank (315) and coding set (108) the group-16 version scored 255 / 86 against live's 261 / 89,
  inside run-to-run noise, and it ran **14 % slower** (382 vs 443 tok/s on 2 cards) because the group-16 kernels read
  more scale bytes. So the live build keeps round-to-nearest group 128.
- **Sergio's XeBit4** has the best experts we measured, but its 4-bit trunk takes back most of the gain, and our
  engine cannot load his format at full speed yet. Credit and thanks to SergiioB for publishing it.
- **Chat-calibrated, rotated group-128 experts (redone with Qwen4's own tokenizer):** on held-out chat text its
  error is 37 % lower than live (KL 0.033 vs 0.052 on assistant tokens, same top token 92.3 % vs 89.9 %), but on the
  two cards it answered no better (question bank 253 vs 254 of 315, code 91 vs 88 of 108) and ran 4-15 % slower
  (426 vs 443 tok/s for one user, 966 vs 1,133 total at 16). So the live build keeps round-to-nearest group 128.
  Details in [UPDATES.md](../UPDATES.md).

## The official FP8 checkpoint, for comparison

Qwen's own FP8 release keeps 809 modules in BF16 (430 of them DeltaNet / hyper-connection parts) and puts only the
routed experts (128x128 blocks) and the engram table (one per-tensor scale) in FP8. On our harness its engram
format has about 4x the weight error of our int8 rows, but with 4-bit experts in place the difference disappears.

## Q8 experts option

**Status: built, not yet measured on cards.** The quality numbers below are CPU measurements against the BF16 model;
the speed and memory numbers are estimates from bytes per step and the measured int4 loads. A card window will measure
them (plan below).

An optional second expert format for people who want answers closer to the BF16 model, at some speed and KV room:

| Part | Live build | Q8 experts option |
|---|---|---|
| Routed experts | int4, group 128, round-to-nearest | **int8, one scale per output row, round-to-nearest** (W8A16: bf16 activations) |
| Everything else (trunk, engram table, lm_head, KV) | as above | the same |

The int8 rule is the one the server already uses for the trunk at load (`quantize_i8_rows`): per output row, scale =
largest |weight| / 127 (fp32), codes rounded to nearest, clamped to +-127. The kernels widen each code to bf16 exactly and
sum in one fp32 chain per k part, then apply the row scale once: the trunk's own int8 GEMM arithmetic.

### Quality (CPU, BF16 reference, experts only)

Same harness and windows as the table above (8 held-out chat windows, 5,464 positions; 4 windows of public plain text,
2,732 positions); only the routed experts differ from BF16. The int4 row reproduces the live number above.

| Experts | KL, chats | Same top token, chats | KL, plain text | Same top token, plain text |
|---|---:|---:|---:|---:|
| int4 g128 (live) | 0.0615 | 91.56 % | 0.0334 | 95.28 % |
| **int8 per row (this option)** | **0.0158** | **95.97 %** | **0.0061** | **97.99 %** |
| int8 per group of 128 | 0.0145 | 95.83 % | 0.0057 | 98.06 % |
| int16 per row (a control, not an option) | 0.0029 | 98.70 % | 0.0017 | 99.09 % |

- int8 cuts the experts' KL by about 4x (chats) to 5.5x (plain text). Per-group int8 has better weights but is no
  better at the model level (inside the spread of 8 windows), so the option uses the simpler per-row format.
- The int16 control shows the model's own floor: even tiny expert changes grow through the layers (most likely near-tied
  expert picks flipping), so no expert format gets much below KL 0.003 here.
- The served model adds the int8 trunk, int8 lm_head and int8-v4 KV on top. Expected on the cards: KL about 0.012-0.022
  against the live build's 0.0445 (the cookbook's 2,048-token check), same top token about 95 % against 92.0 %.

### Memory

| | int4 (live) | int8 experts |
|---|---:|---:|
| One expert, one card's half (two cards) | 811,008 bytes | 1,583,104 bytes |
| All 10,240 experts, per card on two cards | 7.73 GiB | 15.10 GiB |
| KV pool with `serve-2card.sh` (auto) | 3.41M tokens (measured) | ~1.72M tokens (estimate): 6 chats of 262K, or one 1M chat |
| KV pool, prompt-read switches off | 3.96M tokens (measured) | ~2.27M tokens (estimate) |
| Baked folder on disk | ~57 GiB | ~86 GiB |

**One card does not fit**: the int8 experts alone take 30.1 GiB of the B70's 31.3 GiB. The server refuses an int8
checkpoint on one card (`XEN_W8_ONE_CARD=1` tries anyway: most experts then stay in host RAM and are read over PCIe
every step, an estimated +14 ms per step). Two 24 GB cards (B60) do not fit either.

### Expected speed, two cards (estimate)

Decode reads every expert a step touches once, so int8 reads about twice the expert bytes. From bytes per step and the
measured routing (32.5 different experts per layer in a one-user verify step, 114.6 at 16 users):

| Case | int4 (measured) | int8 (estimate) |
|---|---:|---:|
| 1 user, DFlash 2 drafter | 443 tok/s | 363-391 tok/s (-12 to -18 %) |
| 16 users, total | 1,122 tok/s | 860-950 tok/s (-15 to -23 %) |
| 1 user, no drafter | 186 tok/s | 170-176 tok/s |
| Prompt read | 10,850-11,270 tok/s | about the same (+-10 %) |

### Bake and serve

```bash
BITS=8 SRC=~/models-src/Qwen4-35B-A3B OUT=~/models/qwen4-35b-a3b-w8 scripts/b70/bake.sh   # CPU only
CARDS=0,1 MODEL=~/models/qwen4-35b-a3b-w8 DRAFTER=~/models-src/Qwen4-35B-A3B-Dflash2 scripts/b70/serve-2card.sh
```

`PLE=<an earlier bake's work folder>/ple` reuses its engram table instead of making it again. The bake writes per layer
`experts-LNN.safetensors` (per expert `weight` I8 [n][k] and `weight_scale` F32 [n], metadata `xenithium_expert_format
w8r1`), a `quantization_config` with `bits 8`, `group_size -1`, `packing_format xenithium:w8-row`,
`xenithium_expert_format w8r1`, and two-card packs `native/experts-LNN.w8r1.tp2`. The server reads the format from the
config; `--decode-moe` / `--prefill-moe` `auto`, `w8a16` and `w4a16` (bf16 activations) all run it.

Refused with int8 experts (clear messages at start): one card (above), four cards, `--decode-moe w4a8`,
`--prefill-moe w4a8 | w4a16-fast`, the CPU path for cold experts (`--moe-cpu`), the MTP drafter (DFlash 2 is unaffected),
64-row steps. Older builds refuse the int8 bake (they stop at its `group_size -1`); this build refuses a config that does not match its expert
files, a format version it does not know, expert files of mixed bakes, and `native/` packs of the other format.

### The bake, checked on the CPU

Our bake (64-core EPYC host, `THREADS=16`, the BF16 source in the page cache): 2 minutes, 92.6 GB written (86.2 GiB:
experts 32.3 GB, two-card packs 32.4 GB, engram table 21.1 GB, trunk 6.7 GB). `xenithium-inspect` validates it and
budgets 15.06 GiB of experts per card on two cards (every expert fits) and 6,930 of 10,240 on one card at 1M context
(its budget leaves out vision, the drafter and the graphs, so fewer fit when served).
`xenithium-bake check-layout --bits 8` (layers 0 and 39, 8 experts each): the files' codes and scales equal the bake's
math, 1.3-1.7 % weight error against BF16. The quality harness run on the baked files: every layer's weights equal the
in-memory int8 rule bit for bit, and every number of the run equals the in-memory int8 run's: KL 0.0158 / same top
token 95.97 % on our chats, 0.0061 / 97.99 % on plain text (the int8 row of the table above).

### Plan for the card window (about 4 hours, stop at the first failure)

1. Exactness: the `moe` gate's W8 sections (bit-exact against `dense_gemm`'s int8 path and against exact sums; prefill
   against decode; the row-shape, two-card and run-to-run invariances).
2. Full-model KL on the cards against the BF16 reference. Pass: KL <= 0.022 and same top token >= 94.5 %.
3. Memory: the load log and the KV pool size.
4. Speed: int4 and int8 in one session at 1 / 4 / 8 / 16 users, and long prompts.
5. Answers: the question bank (315) and the coding set (108) on both builds.
6. One card: the plan only (`SERVE_PLAN=1`), no serving.
