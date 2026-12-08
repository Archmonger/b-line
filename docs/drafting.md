# Drafting: the DFlash 2 drafter for Qwen4-35B-A3B

<sub>Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).</sub>

**Credit:** the DFlash 2 drafter for Qwen4-35B-A3B is RadixArk's model. This repository has our engine changes around
it: the loader, the feature tap and the serving settings. The drafter's weights and config are **not** included here.
Xenithium is Niluthon's engine (Apache-2.0); its DFlash 2 drafting loop and kernels are upstream's. Qwen4-35B-A3B is
Qwen's model.

| | |
|---|---|
| Model | Qwen4-35B-A3B-Dflash2: a DFlash 2 block drafter, 5 layers, about 395M parameters, BF16 |
| Authors | RadixArk |
| Link | <https://huggingface.co/RadixArk/Qwen4-35B-A3B-Dflash2> |
| Revision we measured | `cb9d9b21871526620506c9a6fb4d3f5ffff1bdc7` |
| Files in that repository | `README.md`, `config.json`, `model.safetensors` (790,326,352 bytes) |
| Licence | **Apache-2.0**, as the model page lists it on 8 Dec 2026 (on 4 Dec 2026 it published none). Keep its licence and notices with any copy you share; the terms are RadixArk's, so read the page itself. |
| In this repository | No weights, no config, no file from that repository. `tests/data/qwen4/dflash2/config.json` is a synthetic fixture we wrote (below). |

## Get it

```bash
pipx install huggingface_hub     # the `hf` command, if you do not have it
hf download RadixArk/Qwen4-35B-A3B-Dflash2 --revision cb9d9b21871526620506c9a6fb4d3f5ffff1bdc7 \
  --local-dir ~/models-src/Qwen4-35B-A3B-Dflash2
sha256sum ~/models-src/Qwen4-35B-A3B-Dflash2/model.safetensors
# 50dd263ecee4e8e8ec26c1a7c3d3b9630450305483c35cad2f4b60cb7ad3dc9d  (the revision above)
```

Then pass the folder to the server as `XEN_DRAFTER_MODEL` (the serve scripts take it as `DRAFTER=`; see
[b70-cookbook.md](b70-cookbook.md), step 6). A later revision may work, but we have only measured this one.

## What we changed around it

DFlash 2 itself was already in upstream Xenithium, which runs z-lab's DFlash 2 drafters for Qwen3.8. RadixArk's Qwen4
drafter differs from those in a few ways, and Qwen4's layers differ from Qwen3.8's. These are our changes:

1. **Loader** (`DFlashConfig::load`, `src/arch/common/dflash.cpp`).
   - `"is_causal": true` now loads. In this drafter, row j of an 8-row block reads rows 0..j; z-lab's drafters read the
     whole block. Upstream refused this config before.
   - `"num_target_layers": null` now loads. The target layer ids (19, 23, 27, 31, 35) are still checked against the
     target model.
   - RadixArk's config adds some keys (`attention_sink_bias`, `use_gemma_norm`, `attention_mode`, `projector_type`,
     `attention_value_scale`, `output_multiplier`, `final_logit_softcapping`). The loader accepts them only at their
     neutral values and refuses anything else, so a future config cannot quietly change the maths.
2. **Attention at the drafter's shape.** 16 query heads over 2 key/value heads is 8 query heads per kv head, which the
   other drafters never ran. Two cards get one kv head each. Causal and non-causal blocks are both covered. The GPU
   gate `xenithium-test-dflash` compares these against a host reference.
3. **The feature tap** (`--drafter-feat-tap 0|1`, `src/arch/qwen38/model.cpp`). The drafter reads features from five
   layers of the big model. Qwen4's layers carry 4 parallel residual streams (hyper-connections), so "the output of
   layer L" can be read in more than one way:
   - `0`: the mean of the 4 streams after layer L. This is what we read from SGLang's public capture code.
   - `1`: the input the next layer's attention reads, which is the learned mix of the 4 streams going into layer L+1.

   We serve with `1` (the numbers are below). `--drafter-feat-shift` moves the tap by layers; we did not need it.
   RadixArk's model card says serving needs their own SGLang build, which captures these features. We did not run that
   build, so we can't say whether it already reads the same tensor.
4. **Serving settings** (in `scripts/b70/serve-1card.sh` and `serve-2card.sh`):
   - `XEN_DRAFTER_MODEL=<folder>` loads the drafter.
   - `XEN_DRAFTER_CUT=0` checks every draft token. This was faster here than skipping low-confidence ones (411 vs 386
     tok/s, 2 cards, 1 user).
   - `--drafter-feat-tap 1`: the tap above.
   - `--step-rows 32`: with 8-16 users, each user verifies 2-3 drafts per step instead of about 1.
   - `XEN_QWEN38_MROPE=1`: with image input, the drafter's prompt read uses the same M-RoPE positions as the model.
   - The drafter costs about 1 GiB of VRAM per card. On 2 cards that leaves room for 15 chats of 262K at once instead
     of 16.

## How it works, in one paragraph

Each step the drafter proposes 7 tokens. The big model checks the anchor and the 7 in one 8-row pass and keeps the ones
it agrees with. So the answer is what the big model would have written anyway. We checked this: with greedy decoding,
the drafted and the plain server give the same tokens, one request at a time and 8 at once. On one card, all 18
answers in the proof are character-for-character identical with the drafter on and off. That held for greedy runs and
for temperature 0.6 runs with the same seed.

## Acceptance

![How the drafter is fed: at target layers 19, 23, 27, 31 and 35, tap 0 gives it the mean of the 4 residual streams after layer L, tap 1 gives it the input the next layer's attention reads. With tap 1 the big model keeps 77 / 63 / 58 % of guesses at draft positions 1 / 2 / 3 instead of 66 / 48 / 40 %, and 1 user on 2 cards goes from 305 to 386 tok/s](images/drafter-tap.png)

How often the big model keeps the drafter's guesses (a probe run over one fixed prompt set; the last column is the
served speed on 2 cards):

| Features given to the drafter | Tokens per check | Accepted at draft position 1 / 2 / 3 | Served, 1 user |
|---|---:|---|---:|
| `--drafter-feat-tap 0`: the mean of the 4 streams after layer L | 2.30 | 66 / 48 / 40 % | 305 tok/s |
| **`--drafter-feat-tap 1`: the input the next layer's attention reads** | **2.76** | **77 / 63 / 58 %** | **386 tok/s** |

With the full settings, the server reports these tokens per model step:
- 2 cards, Xenithium's bench: 4.04 for one user and 1.86 per stream at 16 users.
- 1 card, by prompt type: 5.1 for greedy code, 5.0 for maths, 4.6 for sampled code, 2.6-2.7 for chat and 1.8 for free
  prose.

How much the drafter helps depends on what the model writes. Code and maths are easy to guess; free prose is hard.

## Numbers with the drafter on and off

**One card** ([proof/PROOF.md](../proof/PROOF.md); raw stream logs in `proof/RAW/`). One user, 512-token answers,
thinking off, 3 runs per row:

| Prompt | Sampling | Drafter on (median) | Drafter off | Speed-up |
|---|---|---:|---:|---:|
| Chat question | temp 0.6 | 249 | 141 | 1.8x |
| Chat question | greedy | 267 | 143 | 1.9x |
| Code task | temp 0.6 | 377 | 141 | 2.7x |
| Code task | greedy | 426 | 143 | 3.0x |
| Maths / reasoning | temp 0.6 | 419 | 141 | 3.0x |
| Prose story | temp 0.6 | 186 | 141 | 1.3x |
| **All 18 runs** | | **322** | **141** | **2.3x** |

![Drafter on vs off on one Intel Arc Pro B70, temp 0.6 rows, tokens per second: chat 249 vs 141, code 377 vs 141, maths 419 vs 141, story 186 vs 141; median of all 18 runs 322 vs 141, same text either way](images/drafter-on-off.png)

The drafter-off server is the same build with `XEN_DRAFTER=0`, no drafter model, no prompt lookup (`XEN_LOOKUP=0`) and
no tap. Its launcher is `proof/RAW/launch-off.sh`.

**Two cards** (Xenithium's bench, mixed prompts, 600-800-token replies, thinking off, sampled). Each row adds one
change to the row above it:

| Setup | 1 user (tok/s) | 16 users, total (tok/s) |
|---|---:|---:|
| no drafter | 186 | 879 |
| the model's own MTP layer, best depth (2), instead of DFlash 2 | 285 | - |
| DFlash 2, `--drafter-feat-tap 0` | 305 | - |
| DFlash 2, `--drafter-feat-tap 1` | 386 | 929 |
| + check every draft token (`XEN_DRAFTER_CUT=0`) | 411-414 | 931-946 |
| + 32-row steps + bf16 partial sums between the cards | 439-443 | 1,122 |

The raw logs for the two-card rows are not in this repository; the one-card rows are.

## Test

`tests/data/qwen4/dflash2/config.json` is **not** RadixArk's file. It is a synthetic fixture we wrote. It holds only
the keys the loader reads, set to this drafter's sizes, plus the drafter config's neutral extra keys. The `dflash` gate
loads it first. To check your own download as well:

```bash
XENITHIUM_QWEN4_DFLASH2_DIR=~/models-src/Qwen4-35B-A3B-Dflash2 build/xenithium-test-dflash
```

The config check runs on the CPU. The rest of that gate needs a card.

## Known limits

- One or two cards only. Four cards would need the drafter's 2 kv heads replicated (see
  [qwen4-35b-a3b.md](qwen4-35b-a3b.md), known gaps).
- Measured with the revision above only.
- Licence: Apache-2.0 per RadixArk's page since 8 Dec 2026 (see the table at the top).
