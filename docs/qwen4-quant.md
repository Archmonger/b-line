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
