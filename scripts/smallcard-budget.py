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


def budget(card_gib, context, slots=1, reserve=0.75, chunk=1024, spare=32, cold_stage=128):
    d = dense_gib()
    rt = runtime_gib(slots, chunk)
    kv = KV_BYTES_PER_TOKEN * context * slots / GIB
    exch = spare * EXPERT_BYTES / GIB  # the live exchange's spare blobs
    stage = cold_stage * EXPERT_BYTES / GIB  # the prompt reads' cold-expert stage
    room = card_gib - d - rt - reserve - kv - exch - stage
    hot = max(0, min(ALL_EXPERTS, int(room * GIB / EXPERT_BYTES)))
    return dict(card=card_gib, dense=d, runtime=rt, reserve=reserve, kv=kv, kv_tokens=context * slots, exchange=exch, stage=stage,
                room_for_hot=room, hot=hot, hot_share=hot / ALL_EXPERTS, cold_gib=(ALL_EXPERTS - hot) * EXPERT_BYTES / GIB)


def speed(b, card_bw_gbs, pcie_gbs, hit):
    """Plain decode (no drafter), 1 user. Compute part: the B70's measured 141 tok/s with all experts resident (7.1 ms/token),
    scaled by memory bandwidth (604 GB/s read floor). Miss part: 40 layers x 8 experts x (1 - hit) cold experts, each
    EXPERT_BYTES over PCIe, not overlapped (a worst case: the exchange and the CPU path take some of it)."""
    base_ms = 1000 / 141 * 604 / card_bw_gbs
    miss_bytes = L * 8 * (1 - hit) * EXPERT_BYTES
    miss_ms = miss_bytes / (pcie_gbs * 1e9) * 1e3
    return dict(base_ms=base_ms, miss_mb=miss_bytes / 1e6, miss_ms=miss_ms, tok_s=1000 / (base_ms + miss_ms))


def table():
    out = []
    for name, cap, ctx, bw, pcie in (("12 GB (B580)", 11.8, 65536, 453, 10.0), ("16 GB (Pro B50)", 15.8, 131072, 222, 12.0)):
        b = budget(cap, ctx)
        out.append((name, b, [(h, speed(b, bw, pcie, h)) for h in (0.80, 0.90, 0.95, 0.97)]))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--card", type=float, help="usable GiB (sysman size) of the card; default: both table rows")
    ap.add_argument("--context", type=int, default=65536)
    ap.add_argument("--slots", type=int, default=1)
    ap.add_argument("--reserve", type=float, default=0.75)
    ap.add_argument("--chunk", type=int, default=1024)
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args()
    if a.card:
        b = budget(a.card, a.context, a.slots, a.reserve, a.chunk)
        print(json.dumps(b, indent=1) if a.json else "\n".join(f"{k:14s}{v:10.3f}" if isinstance(v, float) else f"{k:14s}{v:10d}" for k, v in b.items()))
        return 0
    for name, b, rows in table():
        print(f"\n{name}: card {b['card']} GiB, context {b['kv_tokens']:,}")
        for k in ("dense", "runtime", "reserve", "kv", "exchange", "stage", "room_for_hot"):
            print(f"  {k:14s}{b[k]:7.2f} GiB")
        print(f"  hot experts   {b['hot']:7,d} of {ALL_EXPERTS:,} ({b['hot_share']*100:.0f} %), cold in host RAM {b['cold_gib']:.1f} GiB")
        for h, s in rows:
            print(f"  hit {h:.2f}: {s['miss_mb']:6.1f} MB/token over PCIe -> {s['tok_s']:5.1f} tok/s")
    return 0


if __name__ == "__main__":
    sys.exit(main())
