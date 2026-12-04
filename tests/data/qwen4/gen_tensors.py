#!/usr/bin/env python3
# Copyright 2026 nxtlvltech. Added for an unofficial Qwen4-35B-A3B / Arc Pro B70 port of Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""tests/data/qwen4/tensors.json: every tensor of the official BF16 checkpoint Qwen/Qwen4-35B-A3B (sha c06f0c1) as
[name, dtype, shape], for tests/test_qwen4_host.cpp (which writes sparse safetensors files from it: headers only, no
data). Names come from model.safetensors.index.json (1,466 tensors); dtypes and shapes from the JSON headers of five of
its 33 shards (range reads, no tensor data); a tensor of another shard takes the header entry of the same name with a
layer index of the same layer kind (layer_types) and expert / shard index replaced, which the arch's layout makes
identical; the fused experts no fetched header holds are [E, 2I, H] / [E, H, I] BF16 from config.json. Usage: gen_tensors.py INDEX.json HDR_DIR CONFIG.json > tensors.json"""
import json, re, sys

index, hdr_dir, cfg_path = sys.argv[1:4]
wm = json.load(open(index))["weight_map"]
cfg = json.load(open(cfg_path))["text_config"]
kinds = cfg["layer_types"]
known = {}
import glob, os
for f in glob.glob(os.path.join(hdr_dir, "*.hdr.json")):
    h = json.load(open(f))
    for k, v in h.items():
        if k != "__metadata__":
            known[k] = (v["dtype"], v["shape"])

def key(name):
    # a layer-independent pattern: layer kind + suffix; shard_N of the PLE table -> shard_*
    m = re.match(r"(model\.language_model\.layers\.)(\d+)\.(.*)$", name)
    if m:
        return ("L", kinds[int(m.group(2))], re.sub(r"shard_\d+", "shard_*", m.group(3)))
    return ("X", re.sub(r"\.\d+\.", ".*.", name))

by_key = {}
for k, v in known.items():
    by_key.setdefault(key(k), v)
# the fused routed experts no fetched header holds: [E, 2I, H] / [E, H, I] BF16 (transformers' Qwen4Exp experts)
E, I, Hd = cfg["num_experts"], cfg["moe_intermediate_size"], cfg["hidden_size"]
fused = {"mlp.experts.gate_up_proj": ("BF16", [E, 2 * I, Hd]), "mlp.experts.down_proj": ("BF16", [E, Hd, I])}
out, missing = [], []
for name in sorted(wm):
    v = known.get(name) or by_key.get(key(name)) or next((fv for suf, fv in fused.items() if name.endswith(suf)), None)
    if v is None:
        missing.append(name)
        continue
    out.append([name, v[0], v[1]])
if missing:
    sys.exit("no shape for: " + ", ".join(missing[:10]))
json.dump({"source": "Qwen/Qwen4-35B-A3B BF16 (model.safetensors.index.json + 5 shard headers)", "tensors": out}, sys.stdout, separators=(",", ":"))
print()
