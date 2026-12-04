#!/usr/bin/env python3
# Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Qwen4-35B-A3B (qwen4_moe) reference check: Xenithium's outputs against Hugging Face transformers, layer-truncated
first (the first N decoder layers + the final mixer + lm_head on both sides), then the whole model.

Subcommands (docs/qwen4-35b-a3b.md "Reference check" has the bring-up order):
  truncate --src DIR --out DIR --layers N
      A view of a checkpoint with only its first N decoder layers: config.json rewritten (num_hidden_layers N,
      layer_types[:N]), every other file and folder symlinked. Works on the official BF16 repo (for transformers) and on
      the RTN bake (for the engine). N >= 2 keeps the PLE block (decoder layer 1); N >= 4 includes the first QSA layer.
  tokens --tokenizer DIR --out tok.bin [--text FILE] [--chunk 512] [--chunks 4]
      Token chunks for `xenithium-probe model --ppl` (int32 chunk count, then per chunk int32 length + int32 ids), encoded
      by HF tokenizers over DIR/tokenizer.json or DIR/tokenizer-compat/tokenizer.json. Without --text a built-in text.
  ref --model DIR --tokens tok.bin --lp ref.xlp [--hidden ref.xmh] [--layer-out ref.npz --layers-out 0,1,3] [--device cpu]
      transformers' Qwen4MoeForConditionalGeneration (BF16), teacher-forced over every chunk: the top-32 log-probs + the
      target's per row as XLP1 (src/eval/logprobs.cpp: `xenithium-probe model --lp-ref` prints the KL table against it),
      the multi-stream residual before the final mixer as XMH1 (`--hidden-out` writes the engine's), and optionally
      chosen decoder layers' outputs ([T, hc x hidden]) as .npz.
  cmp-hidden A.xmh B.xmh
      Per chunk and row: cosine and relative L2 of the two multi-stream states (and per stream), the token / pick ids.

Needs: python3 with torch, safetensors, tokenizers, numpy; for `ref` a transformers that has qwen4_moe (merged in
huggingface/transformers#51678 on 3 Dec 2026, version >= 5.26.0.dev0). Reads model files only: run it with `python3 -I`.
"""
import argparse
import json
import os
import struct
import sys

SAMPLE = """The history of computing is a history of trade-offs between memory, bandwidth and arithmetic. Early machines
stored programs on punched cards and executed a few thousand instructions per second; a modern accelerator moves
terabytes per second between its memory and its compute units, yet many workloads still wait on memory rather than on
arithmetic. Large language models are a clear example. Generating one token with a model of tens of billions of
parameters means reading a large fraction of those parameters from memory, so the speed of decoding is set by how many
bytes must be moved per token. Mixture-of-experts models change this balance: each token activates only a few experts,
and the rest of the weights stay idle. A model with thirty-five billion parameters may read only three billion of them
per token. Linear attention layers keep a fixed-size state instead of a cache that grows with the context, and sparse
attention layers read only the blocks an indexer selects. Together these ideas let a long context fit on a pair of
cards. In the following sections we describe how such a model is served: how its weights are quantized to four bits,
how its key and value caches are stored, how requests share the cards, and how speculative decoding drafts several
tokens at once and verifies them in a single step. We also measure the cost of each part and compare the result with
other engines on the same hardware. Def fib(n): return n if n < 2 else fib(n - 1) + fib(n - 2). 1, 1, 2, 3, 5, 8, 13.
Unicode: café, naïve, Zürich, 東京, Привет, مرحبا, ✓.
"""


def link_tree(src, out):
    for name in os.listdir(src):
        if name == "config.json":
            continue
        dst = os.path.join(out, name)
        if not os.path.lexists(dst):
            os.symlink(os.path.abspath(os.path.join(src, name)), dst)


def cmd_truncate(a):
    if a.layers < 2:
        sys.exit("truncate: --layers >= 2 (the PLE block sits in decoder layer 1)")
    cfg = json.load(open(os.path.join(a.src, "config.json")))
    t = cfg.get("text_config", cfg)
    if a.layers > t["num_hidden_layers"]:
        sys.exit(f"truncate: the model has {t['num_hidden_layers']} layers")
    t["num_hidden_layers"] = a.layers
    t["layer_types"] = t["layer_types"][: a.layers]
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "config.json"), "w") as f:
        json.dump(cfg, f, indent=2)
        f.write("\n")
    link_tree(a.src, a.out)
    print(f"{a.out}: {a.layers} layers ({sum(x == 'full_attention' for x in t['layer_types'])} QSA) of {a.src}")


def tokenizer_of(d):
    import tokenizers

    for p in ("tokenizer.json", "tokenizer-compat/tokenizer.json"):
        if os.path.exists(os.path.join(d, p)):
            return tokenizers.Tokenizer.from_file(os.path.join(d, p))
    sys.exit(f"no tokenizer.json in {d} (nor tokenizer-compat/)")


def write_chunks(path, chunks):
    with open(path, "wb") as f:
        f.write(struct.pack("<i", len(chunks)))
        for c in chunks:
            f.write(struct.pack("<i", len(c)))
            f.write(struct.pack(f"<{len(c)}i", *c))


def read_chunks(path):
    with open(path, "rb") as f:
        n = struct.unpack("<i", f.read(4))[0]
        out = []
        for _ in range(n):
            ln = struct.unpack("<i", f.read(4))[0]
            out.append(list(struct.unpack(f"<{ln}i", f.read(4 * ln))))
    return out


def cmd_tokens(a):
    tok = tokenizer_of(a.tokenizer)
    text = open(a.text, encoding="utf-8").read() if a.text else SAMPLE
    ids = tok.encode(text, add_special_tokens=False).ids
    while len(ids) < a.chunk * a.chunks:  # repeat a short text (the probe scores every row)
        ids = ids + ids
    chunks = [ids[i * a.chunk : (i + 1) * a.chunk] for i in range(a.chunks)]
    write_chunks(a.out, chunks)
    print(f"{a.out}: {a.chunks} chunks x {a.chunk} tokens")


def write_xlp(path, k, rows_per_chunk):
    # XLP1: k, chunks; per chunk: rows; per row: target, target_lp, ids[k], lps[k] (src/eval/logprobs.cpp write_lp)
    with open(path, "wb") as f:
        f.write(b"XLP1" + struct.pack("<ii", k, len(rows_per_chunk)))
        for rows in rows_per_chunk:
            f.write(struct.pack("<i", len(rows)))
            for target, tlp, ids, lps in rows:
                f.write(struct.pack("<if", target, tlp))
                f.write(struct.pack(f"<{k}i", *ids))
                f.write(struct.pack(f"<{k}f", *lps))


def write_xmh(path, width, chunks):
    # XMH1: width, chunks; per chunk: len; per row: token, pick, width bf16 (tools/probe/model.cpp --hidden-out)
    import numpy as np

    with open(path, "wb") as f:
        f.write(struct.pack("<Iii", 0x31484D58, width, len(chunks)))
        for toks, picks, h in chunks:  # h: uint16 [T, width] (bf16 bits)
            f.write(struct.pack("<i", len(toks)))
            for t, p, row in zip(toks, picks, h):
                f.write(struct.pack("<ii", t, p))
                f.write(np.ascontiguousarray(row, dtype=np.uint16).tobytes())


def read_xmh(path):
    import numpy as np

    with open(path, "rb") as f:
        magic, width, n = struct.unpack("<Iii", f.read(12))
        if magic != 0x31484D58:
            sys.exit(f"{path}: not XMH1")
        out = []
        for _ in range(n):
            ln = struct.unpack("<i", f.read(4))[0]
            toks, picks, rows = [], [], []
            for _ in range(ln):
                t, p = struct.unpack("<ii", f.read(8))
                toks.append(t)
                picks.append(p)
                rows.append(np.frombuffer(f.read(2 * width), dtype=np.uint16))
            out.append((toks, picks, np.stack(rows)))
    return width, out


def bf16_to_f32(u16):
    import numpy as np

    return (u16.astype(np.uint32) << 16).view(np.float32)


def cmd_ref(a):
    import numpy as np
    import torch

    try:
        from transformers import Qwen4MoeForConditionalGeneration
    except ImportError:
        sys.exit("ref: this transformers has no Qwen4MoeForConditionalGeneration (needs huggingface/transformers#51678, >= 5.26.0.dev0)")
    torch.set_grad_enabled(False)
    dev = torch.device(a.device)
    model = Qwen4MoeForConditionalGeneration.from_pretrained(a.model, dtype=torch.bfloat16, device_map=None).to(dev).eval()
    cfg = model.config.text_config
    hc, H = cfg.hc_count, cfg.hidden_size
    mixer = next(m for n, m in model.named_modules() if n.endswith("language_model.hyper_connection_mixer"))
    layers = next(m for n, m in model.named_modules() if n.endswith("language_model.layers"))
    want_layers = [int(x) for x in a.layers_out.split(",")] if a.layers_out else []
    cap = {}
    mixer.register_forward_pre_hook(lambda mod, args: cap.__setitem__("pre_mixer", args[0].detach()))
    for li in want_layers:
        layers[li].register_forward_hook(lambda mod, args, out, li=li: cap.__setitem__(f"layer{li}", (out[0] if isinstance(out, tuple) else out).detach()))
    chunks = read_chunks(a.tokens)
    k = 32
    lp_rows, xmh, npz = [], [], {}
    for ci, toks in enumerate(chunks):
        ids = torch.tensor([toks], device=dev)
        logits = model(input_ids=ids).logits[0].float()  # [T, V]
        lps = torch.log_softmax(logits, dim=-1)
        top_v, top_i = torch.topk(lps, k, dim=-1)  # ties: torch's order (the engine's top_logprobs takes the lowest id)
        picks = torch.argmax(logits, dim=-1).tolist()
        rows = []
        for j in range(len(toks)):
            target = toks[j + 1] if j + 1 < len(toks) else picks[j]
            rows.append((target, float(lps[j, target]), top_i[j].tolist(), top_v[j].tolist()))
        lp_rows.append(rows)
        h = cap["pre_mixer"][0]  # [T, hc x H]: the streams side by side (inputs_embeds.repeat(1, 1, hc))
        if h.shape[-1] != hc * H:
            sys.exit(f"ref: the mixer's input is {tuple(h.shape)}, expected [T, {hc * H}]")
        xmh.append((toks, picks, h.to(torch.bfloat16).view(torch.int16).cpu().numpy().view(np.uint16)))
        for li in want_layers:
            npz[f"chunk{ci}_layer{li}"] = cap[f"layer{li}"][0].float().cpu().numpy()
        nll = -sum(r[1] for r in rows[:-1]) / max(1, len(rows) - 1)
        print(f"chunk {ci}: {len(toks)} tokens, ppl {float(np.exp(nll)):.4f}")
    write_xlp(a.lp, k, lp_rows)
    print(f"{a.lp}: top-{k} log-probs")
    if a.hidden:
        write_xmh(a.hidden, hc * H, xmh)
        print(f"{a.hidden}: the multi-stream state before the final mixer")
    if a.layer_out and npz:
        np.savez(a.layer_out, **npz)
        print(f"{a.layer_out}: layers {want_layers}")


def cmd_cmp_hidden(a):
    import numpy as np

    wa, ca = read_xmh(a.a)
    wb, cb = read_xmh(a.b)
    if wa != wb or len(ca) != len(cb):
        sys.exit(f"cmp-hidden: widths {wa} / {wb}, chunks {len(ca)} / {len(cb)}")
    hc = a.streams
    worst_cos, rels = 1.0, []
    for ci, ((ta, pa, ha), (tb, pb, hb)) in enumerate(zip(ca, cb)):
        n = min(len(ta), len(tb))
        if ta[:n] != tb[:n]:
            sys.exit(f"cmp-hidden: chunk {ci}: different tokens")
        x, y = bf16_to_f32(ha[:n]).astype(np.float64), bf16_to_f32(hb[:n]).astype(np.float64)
        cos = (x * y).sum(1) / (np.linalg.norm(x, axis=1) * np.linalg.norm(y, axis=1) + 1e-30)
        rel = np.linalg.norm(x - y, axis=1) / (np.linalg.norm(x, axis=1) + 1e-30)
        per = [float(np.median(np.linalg.norm((x - y).reshape(n, hc, -1)[:, s], axis=1) / (np.linalg.norm(x.reshape(n, hc, -1)[:, s], axis=1) + 1e-30))) for s in range(hc)]
        same = sum(p == q for p, q in zip(pa[:n], pb[:n]))
        print(f"chunk {ci}: {n} rows, cosine min {cos.min():.5f} median {np.median(cos):.5f}, rel L2 median {np.median(rel):.4f} max {rel.max():.4f}, "
              f"per stream {' '.join(f'{p:.4f}' for p in per)}, greedy picks equal {same}/{n}")
        worst_cos = min(worst_cos, float(cos.min()))
        rels.extend(rel.tolist())
    verdict = "OK" if worst_cos > a.min_cos else "CHECK"
    print(f"{verdict}: worst cosine {worst_cos:.5f} (gate {a.min_cos}), rel L2 median {float(np.median(rels)):.4f}")
    return 0 if verdict == "OK" else 1


def main():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = p.add_subparsers(dest="cmd", required=True)
    s = sub.add_parser("truncate")
    s.add_argument("--src", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--layers", type=int, default=4)
    s = sub.add_parser("tokens")
    s.add_argument("--tokenizer", required=True)
    s.add_argument("--out", required=True)
    s.add_argument("--text")
    s.add_argument("--chunk", type=int, default=512)
    s.add_argument("--chunks", type=int, default=4)
    s = sub.add_parser("ref")
    s.add_argument("--model", required=True)
    s.add_argument("--tokens", required=True)
    s.add_argument("--lp", required=True)
    s.add_argument("--hidden")
    s.add_argument("--layer-out")
    s.add_argument("--layers-out", default="")
    s.add_argument("--device", default="cpu")
    s = sub.add_parser("cmp-hidden")
    s.add_argument("a")
    s.add_argument("b")
    s.add_argument("--streams", type=int, default=4)
    s.add_argument("--min-cos", type=float, default=0.99)
    a = p.parse_args()
    return {"truncate": cmd_truncate, "tokens": cmd_tokens, "ref": cmd_ref, "cmp-hidden": cmd_cmp_hidden}[a.cmd](a) or 0


if __name__ == "__main__":
    sys.exit(main())
