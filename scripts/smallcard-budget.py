#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""VRAM budget and PCIe-speed estimate of Qwen4-35B-A3B int4 on one 10-16 GB card (docs/SMALLCARD.md).

Host only, no GPU, no model files. It restates, for one card (TP1), the arithmetic of src/arch/qwen38/arch.cpp (the dense
rows, the int4 expert blob) and of Plan in src/arch/qwen38/serve.cpp (kRuntimeGiB, the reserve), with Qwen4-35B-A3B's
config numbers. An ESTIMATE until a capped B70 run measures it (docs/SMALLCARD.md, "Proving the fit").

  scripts/smallcard-budget.py                      the tables for 12 and 16 GB
  scripts/smallcard-budget.py --card 11.8 --context 65536 --reserve 0.75 --json
"""
import argparse, json, sys

GIB = 2**30
DRAFT = True  # the presets run the DFlash 2 drafter (scripts/smallcard-budget.py table() with DRAFT = False)
# Qwen4-35B-A3B (config.json): hidden 2048, 40 layers (every 4th full attention), 16 q / 2 kv heads of 256, 256 experts,
# top 8, expert width 512, 4 hyper-connection streams, vocab 248,320
H, L, FULL, V = 2048, 40, 10, 248320
HC = 4 * H
LIN = L - FULL


def dense(r, c):  # int8 matrix + one fp32 scale per output row
    return r * c + r * 4


def bf16(r, c):
    return r * c * 2


def dense_gib(embed_on_host=True):
    qd, kd = 16 * 256, 2 * 256
    attn = FULL * (dense(2 * qd, H) + 2 * dense(kd, H) + dense(H, qd) + bf16(5 * 128, H))
    gdn = LIN * (dense(8192, H) + dense(4096, H) + bf16(64, H) + dense(H, 4096) + bf16(8192, 4))
    mix, inj = dense(256, HC) + dense(HC, 256), dense(4, HC)
    hyper = 2 * L * (mix + inj) + mix
    router = bf16(256, H) * L
    shared = (dense(512, H) * 2 + dense(H, 512) + bf16(1, H)) * L
    ple = dense(HC, 2048) + dense(H, 2048) + bf16(HC, 4)
    lm = dense(V, H)
    emb = 0 if embed_on_host else bf16(V, H)
    return (attn + gdn + hyper + router + shared + ple + lm + emb) / GIB


EXPERT_BYTES = 3 * (2048 * 512 // 2 + 2048 * 512 // 128 * 2)  # int4 codes + fp16 g128 scales, gate / up / down
ALL_EXPERTS = L * 256
KV_BYTES_PER_TOKEN = FULL * ((1.5 * 2 * 256 + (4 + 2 * 8) * 2) + 128 * 2 / 4)  # int8-v4 KV + indexer keys, per token


def runtime_gib(slots, chunk, step_rows64=False):  # qwen38/serve.cpp kRuntimeGiB (fitted to loads)
    return 1.153 + 0.0525 * slots + 0.000533 * max(0, chunk - 512) + (0.42 if step_rows64 else 0.0)


DRAFTER_GIB = 0.37 + 0.15  # DFlash 2 weights (serve.cpp kDFlashGiB) + its graphs and block scratch (an estimate)


def budget(card_gib, context, slots=1, reserve=0.75, chunk=1024, spare=32, cold_stage=128, drafter=False):
    d = dense_gib()
    rt = runtime_gib(slots, chunk)
    kv = KV_BYTES_PER_TOKEN * context * slots / GIB
    exch = spare * EXPERT_BYTES / GIB  # the live exchange's spare blobs
    stage = cold_stage * EXPERT_BYTES / GIB  # the prompt reads' cold-expert stage
    room = card_gib - d - rt - reserve - kv - exch - stage - (DRAFTER_GIB if drafter else 0.0)
    hot = max(0, min(ALL_EXPERTS, int(room * GIB / EXPERT_BYTES)))
    return dict(card=card_gib, drafter=DRAFTER_GIB if drafter else 0.0, dense=d, runtime=rt, reserve=reserve, kv=kv, kv_tokens=context * slots, exchange=exch, stage=stage,
                room_for_hot=room, hot=hot, hot_share=hot / ALL_EXPERTS, cold_gib=(ALL_EXPERTS - hot) * EXPERT_BYTES / GIB)


def speed(b, card_bw_gbs, pcie_gbs, hit):
    """Plain decode (no drafter), 1 user. Compute part: the B70's measured 141 tok/s with all experts resident (7.1 ms/token),
    scaled by memory bandwidth (604 GB/s read floor). Miss part: 40 layers x 8 experts x (1 - hit) cold experts, each
    EXPERT_BYTES over PCIe, not overlapped (a worst case: the exchange and the CPU path take some of it)."""
    base_ms = 1000 / 141 * 604 / card_bw_gbs
    miss_bytes = L * 8 * (1 - hit) * EXPERT_BYTES
    miss_ms = miss_bytes / (pcie_gbs * 1e9) * 1e3
    return dict(base_ms=base_ms, miss_mb=miss_bytes / 1e6, miss_ms=miss_ms, tok_s=1000 / (base_ms + miss_ms))


# Drafted decode, calibrated on the one measured capped run (c321: 1 B70 capped to 16 GiB, 7,170 hot of 10,240 = 70 %, the CPU path
# on): plain 112 tok/s = 7.1 ms of compute + ~1.8 ms of cold-expert time per token; the full card drafted 329 tok/s at 3.59
# accepted per step = 10.9 ms per step. A drafted step verifies a block of 8 rows, so the cold experts it needs are the UNION of the
# rows' experts (the drafts are close in topic, so less than 8x: 8 * rows^0.7 per layer, our assumption), not 8.
MEAS_COLD_MS, MEAS_HOT = 1.8, 7170 / 10240
STEP_MS, ACCEPT, UNION = 10.9, 3.3, 8 * 8 ** 0.7  # accepted per step: 3.59 measured on the full card, less for the cold path


def speed_drafted(b, card_bw_gbs, pcie_gbs, accept=ACCEPT, union=UNION):
    """tok/s with the DFlash 2 drafter from the measured calibration above (scaled by bandwidth and link, 604 GB/s / 12 GB/s)."""
    miss = (1 - b["hot_share"]) / (1 - MEAS_HOT)
    plain_cold = MEAS_COLD_MS * miss * 12.0 / pcie_gbs
    step = STEP_MS * 604 / card_bw_gbs + plain_cold * union / 8
    plain = 1000 / (1000 / 141 * 604 / card_bw_gbs + plain_cold)
    return dict(step_ms=step, plain=plain, tok_s=accept * 1000 / step, lo=(accept - 0.5) * 1000 / (STEP_MS * 604 / card_bw_gbs + plain_cold * 1.0 * 1.0 * 45 / 8),
                hi=(accept + 0.29) * 1000 / (STEP_MS * 604 / card_bw_gbs + plain_cold * 26 / 8))


def table():
    out = []
    for name, cap, ctx, bw, pcie in (("12 GB (B580)", 11.8, 65536, 453, 10.0), ("16 GB (Pro B50)", 15.8, 131072, 222, 12.0)):
        b = budget(cap, ctx, drafter=DRAFT)
        out.append((name, b, [(h, speed(b, bw, pcie, h)) for h in (0.80, 0.90, 0.95, 0.97)], speed_drafted(b, bw, pcie)))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--card", type=float, help="usable GiB (sysman size) of the card; default: both table rows")
    ap.add_argument("--context", type=int, default=65536)
    ap.add_argument("--slots", type=int, default=1)
    ap.add_argument("--reserve", type=float, default=0.75)
    ap.add_argument("--chunk", type=int, default=1024)
    ap.add_argument("--drafter", action="store_true", help="budget the DFlash 2 drafter (the presets have it on)")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    if a.card:
        b = budget(a.card, a.context, a.slots, a.reserve, a.chunk, drafter=a.drafter)
        print(json.dumps(b, indent=1) if a.json else "\n".join(f"{k:14s}{v:10.3f}" if isinstance(v, float) else f"{k:14s}{v:10d}" for k, v in b.items()))
        return 0
    for name, b, rows, dr in table():
        print(f"\n{name}: card {b['card']} GiB, context {b['kv_tokens']:,}")
        for k in ("dense", "runtime", "reserve", "kv", "exchange", "stage", "room_for_hot"):
            print(f"  {k:14s}{b[k]:7.2f} GiB")
        print(f"  hot experts   {b['hot']:7,d} of {ALL_EXPERTS:,} ({b['hot_share']*100:.0f} %), cold in host RAM {b['cold_gib']:.1f} GiB")
        for h, s in rows:
            print(f"  hit {h:.2f}: {s['miss_mb']:6.1f} MB/token over PCIe -> {s['tok_s']:5.1f} tok/s")
        print(f"  drafted ({b['drafter']:.2f} GiB drafter, hot share above): plain {dr['plain']:.0f} -> {dr['tok_s']:.0f} tok/s ({dr['lo']:.0f}-{dr['hi']:.0f}), {dr['step_ms']:.1f} ms a step")
    return 0


if __name__ == "__main__":
    sys.exit(main())
