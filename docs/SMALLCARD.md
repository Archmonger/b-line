# Qwen4-35B-A3B on 12 GB and 16 GB Arc cards (experimental)

Status: **measured on a 32 GB Arc Pro B70 capped to each class's memory (`XEN_VRAM_CAP_GIB`), with the DFlash 2 drafter on; not yet run on a native 12 GB or 16 GB card.** The measured figures are in "Measured" below; the older arithmetic tables further down are the estimates they replace where they differ.
The switches are off by default for 24 GB and 32 GB cards.

## `v1.5.13` updates (CPU-verified; live capped-B70 `256K` soak pending)

- **Zero-flag installer:** `scripts/install.sh` accepts Arc B580 (`e20b`, 12 GB), B570 (`e20c`, 10 GB, below-budget warning), and Pro B50 (`e212`, 16 GB) with **no flags**; `--small-cards` remains a silent backward-compatible alias.
- **`12 GB` preset bumped to `256K`:** `models/presets/qwen4-35b-a3b-small12.env` now sets `XEN_CONTEXT=262144`, `XEN_KV_POOL_TOKENS=262144`, `XEN_COPY_LOOKUP=1`, and `Qwen4-35B-A3B-B-Line-DBlaze-V4` (`small16.env` stays `131072` with `XEN_COPY_LOOKUP=1` and `DBlaze-V4`).
- **Arithmetic budget at `11.8 GiB` / `256K` + drafter** (`python3 scripts/smallcard-budget.py --card 11.8 --context 262144 --drafter`, pending live verification): `2.13 GiB` KV, `4.48 GiB` room for hot experts (**`2,966 / 10,240` = `29%`**), `10.99 GiB` cold experts in RAM, estimated `90 tok/s (65–115)` drafted (vs `99` est. at `64K`).
- **Auto-defaults & hybrid tuning (`src/arch/qwen38/`):** `smallcard_defaults.hpp` auto-applies `prefill_chunk=1024`, `kv_lend=on`, `expert_exchange=on`, `moe_cpu=auto`, `copy_lookup=1`, and hot-rank seeding for `tp == 1` discrete VRAM `<= 16 GiB` (honoring explicit CLI/env overrides). Hybrid-only (`hot < total`) prefill seeding (`XEN_EXCHANGE_PREFILL_SEED=0` opts out) and live-EMA adaptive draft width (`XEN_HYBRID_DRAFT_ADAPT=0` opts out) are paired with the 5-arch [Never-OOM pressure governor](v1.5.13.md).

The idea, and the proof that it can work, are Xe Serve's (Apache-2.0, `github.com/SergiioB/xe-serve`, `--moe-cache-slots`,
`--moe-host-gb`, `--vram-cap`): run Qwen4-35B-A3B on 12-16 GB Arc cards (B580, Pro B50) by keeping the most-used experts
in VRAM and the rest in host RAM, and test it on a 32 GB card by capping the VRAM it may use. They published the first
numbers (Pro B50 39-44 tok/s plain; B580 98-123 tok/s with their MTP head; B70 caps of 15.0 / 11.2 / 9.2 GiB). We did not copy
their code. B-Line already had the parts (hot / cold expert split, live expert exchange, the MoE CPU path, KV lending); this
branch (`bline-smallcard`) adds the cap, two presets, an installer path and the arithmetic.

## Measured (capped B70, drafter on)

One user, normal answers, one Qwen4 4-bit copy on one card, the preset of its class, the drafter on (`--drafter-feat-tap 1`), against
the same card uncapped:

| class | decode tok/s, one user (by kind of text) | benchmark mix | uncapped card (same build) | peak VRAM | tokens per step | answer quality (97.1 % test set) |
| --- | ---: | ---: | ---: | ---: | ---: | --- |
| 16 GB (capped to 15.8 GiB) | 152-270 | 210 | 335 | 15.6 GiB | 3.25 | 97.1 %, same as the uncapped card |
| 12 GB (capped to 11.8 GiB) | 101-159 | 137 | 335 | 11.6 GiB | 3.28 | 97.1 %, same as the uncapped card |

A capped B70 is a budget test, not a native small card: it has the B70's 608 GB/s memory and 32 cores, a real B580 or Pro B50 has less of both, so
native speeds will be lower. The peak VRAM stayed under each cap. Treat the figures as what the budget and the drafter allow, and
report a native card's numbers in an issue.

**First start.** Which experts stay on the card comes from a recorded ranking, and the server only uses a ranking at the next start. An unranked first start (the default placement) read 85 / 104 tok/s for chat / code on the 16 GB class in our smoke test, against 152 / 215 once ranked. `serve-smallcard.sh` therefore puts a copy of the ranking recorded on our test runs (`models/hot-rank/qwen4-35b-a3b.xrc`, route counts only) in place when the model has none; the server keeps updating it from your traffic. `XEN_HOT_RANK=` (empty) turns that off.

## What B-Line already does for a card that is too small for all experts

| part | switch | what it does here |
| --- | --- | --- |
| hot experts | `XEN_HOT` (empty = as many as fit) | the experts that fit sit in VRAM; the rest stay in pinned host RAM |
| live exchange | `XEN_EXPERT_EXCHANGE=on` | every few decode steps the most-read cold expert swaps with the least-read hot one, copied in the background |
| MoE CPU path | `XEN_MOE_CPU=auto` | the CPU computes part of the cold experts instead of sending them over PCIe |
| KV lending | `XEN_KV_LEND=on` | free KV pages hold extra hot experts until a conversation grows into them |
| ranking | `XEN_HOT_RANK` | the hot set at load comes from a recorded ranking, then follows the traffic |
| prompt reads | `XEN_PREFILL_COLD_STAGE`, `XEN_PREFILL_FETCH` | cold experts are staged per prompt chunk |

Qwen4 on a 32 GB B70 already uses these when `XEN_W8_ONE_CARD=1` (the 8-bit experts do not fit one card: 152 tok/s for one
user, measured 10 Dec 2026). So the code path is exercised on a 32 GB card; what was missing is a way to make a 32 GB card look like a
small one, a preset that budgets for it, and a way for the installer to accept such a card.

## Pieces added in this branch

| file | what |
| --- | --- |
| `XEN_VRAM_CAP_GIB` (`include/xenithium/util/cards.hpp`, `src/rt/card.cpp`, `src/rt/l0.cpp`, `src/rt/device.cpp`) | the VRAM cap: every budget sees at most this many GiB per card. Unset / empty / `0` / `off` = no cap. A number from 4 to 1024, plain decimal, else the server refuses to start (exit 2) |
| `models/presets/qwen4-35b-a3b-small12.env`, `-small16.env` | the two presets, opt-in by name only (`XEN_PRESET_EXPLICIT=1`) |
| `scripts/b70/serve-smallcard.sh` | starts one card with a preset; `CAP=1` applies the cap for the class |
| `scripts/install.sh --small-cards` | accepts B580 / Pro B50 cards (PCI ids `e20b`, `e20c`, `e212`) with a warning, one card per copy, the matching preset; without the flag they are listed and left alone; Alchemist cards (A770 `56a0` ...) are named as not supported |
| `scripts/smallcard-budget.py` | the budget and speed tables below, no GPU, no model needed |
| `tests/test_smallcard.cpp`, `tests/test_cards.cpp`, `tests/install/test-install.sh` | host tests (below) |

The cap is a **budget, not a fence**. `l0::vram_state` (sysman's size and free memory), `Device::budget_vram` and `--plan` report
the smaller number, so the KV pool, hot-expert fit, graph room and every other fit size themselves for the small card. An
allocation past the cap still succeeds on the big card. A capped run therefore proves the *plan*; it proves the *fit* only when
the card's real use stays under the cap (see "Proving the fit"). A real small card has the opposite property: it cannot go over,
and the same code path then fails with `OUT_OF_RESOURCES` below about 100 MiB free, which is why the headroom is not optional.

## The VRAM budget

Per card, one card (TP1), 4-bit experts, int8 dense weights, int8-key / int4-value KV. Numbers from
`scripts/smallcard-budget.py` (it restates `src/arch/qwen38/arch.cpp` and `Plan` in `src/arch/qwen38/serve.cpp`; the 32 GB B70
run in the cookbook, 1,048,576 KV tokens on a card with all 10,240 experts resident, is consistent with it).

| part | 12 GB card | 16 GB card | how it is counted |
| --- | ---: | ---: | --- |
| visible to the engine (the cap) | 11.8 GiB | 15.8 GiB | the card's nominal size less about 0.2 GiB; the B70 row of `util/cards.hpp` (31.85 free of 32) and the B60 row (23.85 of 24) say it is about 0.15 to 0.2 |
| dense weights | 2.20 GiB | 2.20 GiB | attention, linear attention, hyper-connections, router, shared expert, int8 lm_head. The embedding table (0.95 GiB bf16) stays in host RAM (`embed_on_host`), the 21.1 GB engram table too |
| runtime (states, scratch, graphs, staging) | 1.48 GiB | 1.48 GiB | `1.153 + 0.0525 x slots + 0.000533 x (chunk - 512)` with 1 slot and 1,024-row chunks. The 4,096-row default chunk would be 3.1 GiB |
| reserve (headroom) | 0.75 GiB | 0.75 GiB | `XEN_RESERVE`; never below 0.5 GiB. The B70's one-card run needed 1.6 with vision on (vision is off here) |
| KV pool | 0.53 GiB (65,536 tokens) | 1.06 GiB (131,072 tokens) | 8,720 bytes per token (10 attention layers; K int8, V int4, scales, the indexer's compressed keys) |
| exchange spare blobs | 0.05 GiB | 0.05 GiB | 32 experts the live exchange copies into |
| prompt cold stage | 0.19 GiB | 0.19 GiB | 128 experts staged per prompt call |
| **left for hot experts** | **6.60 GiB** | **10.07 GiB** | |
| hot experts (1.55 MiB each) | **4,367 of 10,240** (43 %) | **6,663 of 10,240** (65 %) | |
| cold experts in host RAM | 8.9 GiB | 5.4 GiB | the rest (more with a mirror: see host RAM) |

What moves it (12 GB class, from the script): 32K context 4,544 hot experts; 128K context 4,015; the 4,096-row prompt chunk
3,283 (the chunk is the biggest single lever: 1.6 GiB). Stricter caps: 11.2 GiB (Xe Serve's B580 value) gives 3,970 hot experts
at 64K context; 15.0 GiB (their Pro B50 value) gives 6,133 at 128K. A 10 GB Arc B570 (9.8 GiB) at 32K context gets 3,220 hot
experts (31 %): it fits the budget but is the stretch case and is untested.

Left out on purpose: vision (0.9 GiB) and the MTP layer (0.42 GiB), each worth 250-600 hot experts. **The DFlash 2 drafter is on**
(`XEN_DRAFTER=1`, 0.37 GiB weights + about 0.15 GiB graphs = about 330 hot experts; `scripts/smallcard-budget.py --drafter`): the
first capped run (16 GiB cap) had it off and accepted 1.01-1.11 tokens per step at 112 tok/s, against 3.59 and 329 tok/s on the
whole card. The tables above are the no-drafter budget; subtract the drafter's row for the presets (16 GB class: 6,319 hot, 62 %).

### Host RAM

The 21.1 GB engram table (`XEN_PLE_RESIDENT=1`) plus the experts that are not in VRAM plus about 8 GiB of working room: **about
45 GiB free** on a 12 GB card with the table resident. With `XEN_PLE_RESIDENT=0` the table is read from disk per token (16 rows),
which a 32 GB host can carry; prompt reading then also reads the disk. B-Line has no expert disk tier, so the 16 GB RAM PCs that
Xe Serve supports with `--moe-host-gb 4` and direct NVMe reads are **not** covered (see gaps). The server's own plan prints the
exact host line: `SERVE_PLAN=1` (below).

## Expected speed

From PCIe expert traffic, arithmetic only. One user, plain decode (no drafter), 40 layers x 8 experts per token, each cold
expert 1.62 MB over the link, not overlapped (a worst case: the exchange and the CPU path take some of it). The compute part is
the B70's measured 141 tok/s with every expert resident, scaled by memory bandwidth (B580 453 GB/s read floor, Pro B50 222).

| cold-expert miss rate | PCIe per token | 12 GB card (B580, ~10 GB/s link) | 16 GB card (Pro B50, ~12 GB/s link) |
| --- | ---: | ---: | ---: |
| 3 % (hit 0.97) | 15.6 MB | 91 tok/s | 49 tok/s |
| 5 % | 26.0 MB | 83 tok/s | 47 tok/s |
| 10 % | 51.9 MB | 68 tok/s | 42 tok/s |
| 20 % | 103.8 MB | 50 tok/s | 36 tok/s |

The miss rate is the unknown. Xe Serve reports 97 % hits with 93 of 256 experts per layer cached (36 %) on short prompts; our 12
GB class holds 43 % and our 16 GB class 65 %, so 3-10 % misses is plausible on chat-like traffic and 20 % or worse on long,
varied prompts or a fresh ranking. Xe Serve measured 39-44 tok/s plain on a native Pro B50, so our 16 GB figure may be
optimistic: our compute part is B-Line's one-card kernels scaled by bandwidth, not measured on a 222 GB/s card. Treat the 16 GB
row as "between 35 and 50" and the 12 GB row as "between 50 and 90" until a native run says otherwise.

**Prompt reading is the weak spot.** A 1,024-row chunk touches nearly every expert of every layer, so the cold share of
the model crosses PCIe once per chunk: 12 GB class about 9.5 GB, about 0.95 s, so **about 1,100 tok/s** for prompts; 16 GB class
5.8 GB, about 2,100 tok/s (PCIe time alone; the card's own compute adds to both). (A B70 on one card reads 4,800-6,200 tok/s.) A 2,048-row chunk halves the per-token PCIe cost and costs
0.55 GiB (about 350 hot experts). Xe Serve's layer-major super-chunks (B580-cap 8.5K prefill 1,867 to 2,386 tok/s, H2D -31 %) are
the known better answer; B-Line has `--prefill-fetch` (layer-ahead fetch of cold experts) but not layer-major super-chunks.

## How to test it on our 32 GB B70 (cap the usable VRAM)

The switch is `XEN_VRAM_CAP_GIB` (read from the environment by the server, `--plan`, the probe tools and the launcher). Use two values: the class value, and the stricter one.

| card class | `XEN_VRAM_CAP_GIB` (class) | stricter (Xe Serve's) |
| --- | ---: | ---: |
| 12 GB (B580) | 11.8 | 11.2 |
| 16 GB (Pro B50) | 15.8 | 15.0 |
| 10 GB (B570) | 9.8 | 9.2 |

What a capped run on a B70 tests: the memory plan (hot-expert count, KV pool, graphs, the 0.5 GiB headroom), the hit rate and
PCIe volume of the exchange, parity with the uncapped run, and the speed with the B70's compute. What it cannot test: the real
card's compute and bandwidth (scale the compute part by 453 / 604 = 0.75 for a B580, 222 / 604 = 0.37 for a Pro B50), the PCIe
link (a B580 and a Pro B50 are x8; check the B70's with the installer's "slot link" line and scale the miss part by the ratio),
and out-of-memory behaviour (a real small card cannot borrow).

### Commands (one card, no sudo, no downloads)

Plan only: no device opened, safe next to a live server.

```bash
XEN_VRAM_CAP_GIB=11.8 SMALL=12 SERVE_PLAN=1 scripts/b70/serve-smallcard.sh      # JSON: VRAM by part, hot experts, host RAM
python3 scripts/smallcard-budget.py                                             # the tables above, from arithmetic
```

The capped run (needs a free card; nothing else may have it open):

```bash
# 12 GB class on one B70 (CAP=1 sets 11.8; or XEN_VRAM_CAP_GIB=11.2 for the strict value)
CAP=1 SMALL=12 CARD=0 MODEL=$HOME/models/qwen4-35b-a3b-w4 scripts/b70/serve-smallcard.sh [extra server flags]
# 16 GB class
CAP=1 SMALL=16 CARD=0 MODEL=$HOME/models/qwen4-35b-a3b-w4 scripts/b70/serve-smallcard.sh [extra server flags]
```

Expected in the log, in this order: `card 0: ...`, `card 0: VRAM capped to 11.80 GiB (XEN_VRAM_CAP_GIB)`, then the load line
`hot experts <n> of 10240` with `n` close to 4,367 (12 GB) or 6,663 (16 GB); a different number says the budget differs from
this document and the document is the thing to fix.

### Proving the fit (the part that makes the cap honest)

While the server loads and during every test below, read the card's **real** use from outside the capped process (the
sampler runs *without* `XEN_VRAM_CAP_GIB`, so it sees the whole B70):

```bash
# the xe driver's per-process VRAM (kernel fdinfo; first run: check the line exists on this kernel)
PID=$(pgrep -x xenithium-server); while sleep 1; do grep -h 'drm-total-vram0' /proc/$PID/fdinfo/* 2>/dev/null | sort -u; done | tee vram-use.log
# peak = the largest value in vram-use.log. Pass: peak <= cap - 0.5 GiB (11.3 GiB at cap 11.8; 15.3 at 15.8) over load, warm-up,
# a 64K-token prompt, 4 concurrent short chats and 10 minutes idle.
```

Fail means the budget missed something real (the 1.6 GiB reserve story on the one-card B70 was exactly this): raise
`XEN_RESERVE` until it passes, then fix the budget script and the preset to match. `xenithium-probe devices` (run without the
cap) prints the module size; `xpu-smi`'s memory path does not work on our host.

### The test list

Order matters: stop at the first failure.

1. `scripts/b70/serve-smallcard.sh` with `SERVE_PLAN=1`: hot experts within 3 % of the table, host line fits the host.
2. Load capped (11.8): reaches `serving on`; peak real use <= 11.3 GiB across load and warm-up.
3. Same output as the uncapped one-card run on a fixed greedy prompt (the cold experts change where bytes come from, not the
   result: `ndiff = 0` is Xe Serve's bar; ours is byte-identical greedy text, `XEN_MOE_CPU=off` first, since the CPU path sums in
   another order, then `auto`).
4. One user, greedy, 1K / 8K / 32K-token prompts: decode tok/s, prompt tok/s, miss rate (expert exchange log lines), PCIe volume.
5. Four concurrent chats: still alive, peak real use unchanged, no `OUT_OF_RESOURCES`.
6. A 64K-token prompt (the preset's context), then 10 minutes idle, then another: real use does not climb (lent pages and graphs).
7. Repeat 2-6 at the strict cap (11.2): the margin check.
8. The same for the 16 GB class (15.8, then 15.0, context 131,072).
9. Native card, when one exists: the same list, no cap, record the measured link width.

Anything that comes out of 4 replaces the estimates in this file and in the installer's speed line.

## Host tests (run, no GPU)

| gate | what it checks |
| --- | --- |
| `xenithium-test-cards` | `XEN_VRAM_CAP_GIB`: off values, refusals (`abc`, `3.9`, `0x10`, `1e1`, ...), exact cut of a B70's sysman size and module size, no cut on a card already under the cap, `--plan`'s 11.76 GiB, the cap beside `XEN_EMU_CARD` |
| `xenithium-test-smallcard` | both presets: opt-in, one card and slot, no vision / drafter, reserve >= 0.5, small chunks, KV pool = one context; the budget script at each class's cap: room for hot experts, hot share, headroom after everything >= max(reserve, 0.5); the document quotes the script's counts and credits Xe Serve; the default preset and `start-server.sh` are untouched |
| `tests/install/test-install.sh` | `--small-cards`: B580 / B50 / B570 accepted with the experimental warning, one-card copies, `serve-smallcard.sh` with `SMALL=12|16`, the layout line, no 24 GB preset written, mixing with a B60 refused, 8-bit refused, an A770 never used, no flag = listed and left alone |

Build and run: `scripts/build-host.sh` then `ctest -L host` (CMake registers `smallcard` next to `cards`). Without CMake:
`g++ -std=c++20 -Iinclude tests/test_cards.cpp src/util/cards.cpp` and `g++ -std=c++20 -Iinclude -DXEN_SOURCE_DIR='"'$PWD'"' tests/test_smallcard.cpp`.

## Gaps against Xe Serve (what is not done)

1. **No native card.** The figures above are from a capped 32 GB B70. No native 12 GB or 16 GB card has run this yet.
2. **Prompt reading** is chunk-major with a cold-expert stage; Xe Serve's layer-major super-chunks cut host-to-device traffic by
   31 % and the time by 22 % at 8.5K. Worth a follow-up once step 4 shows the real cost.
3. **No disk tier.** Xe Serve reads experts that do not fit host RAM straight from NVMe (`--moe-host-gb`, O_DIRECT) so 16 GB RAM
   PCs work. B-Line needs the host RAM (about 45 GiB with the engram table resident, a 32 GB host with `XEN_PLE_RESIDENT=0`).
4. **Drafter** is on (DFlash 2, `XEN_DRAFTER_MODEL`, `--drafter-feat-tap 1` in the launcher); measured on the capped card: 210 tok/s (16 GiB cap) and 137 tok/s (11.8 cap) on the benchmark mix, against the earlier estimate of 160 and 125; a drafted step verifies 8 rows, so it needs the union of their cold experts. `NODRAFT=1` turns it off. The MTP layer
   (`XEN_MTP`, 0.42 GiB) is still untried.
5. **10 GB (B570)** fits the budget at 32K context but has no preset of its own; the installer takes it with the 12 GB preset and a
   warning.
6. **PCIe link.** Both target cards are x8; a B70 test overstates the link. Record `current_link_width` in every result.
7. **Card ids.** `e20b` (B580), `e20c` (B570) and `e212` (Pro B50) are the xe driver's ids as we know them; a B50 variant with a
   different id is listed as unknown and left alone.
