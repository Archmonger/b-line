#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Universal Hugging Face / local model auto-detector for B-Line.

Reads only config.json and the weight-file listing/sizes: it never downloads
model weights and never prints HF_TOKEN.  It recognises the model family,
vision tower, speculative drafter, quant format and total shard bytes, then
emits safe JSON launch defaults for Intel Arc B580 / B60 / B65 / B70.

    scripts/hf_autodetect.py --repo org/name [--revision REV]
    scripts/hf_autodetect.py --local /path/to/model_dir
        [--cards b70,b70] [--ram-gib N] [--low-ram auto|on|off] [--indent N]

Exit codes:
  0  model supported and the reported layout fits the cards/RAM given
  2  unknown/unsupported model or quant format, or bad input/metadata
  3  model supported, but the cards/RAM given cannot fit it
"""
import argparse
import json
import os
import re
import sys
import urllib.parse
import urllib.request

SCHEMA_VERSION = 1
LOW_RAM_BELOW_GIB = 40
WEIGHT_EXTS = (".safetensors", ".bin", ".gguf")

SUPPORTED_CARDS = {
    "b70": {"key": "b70", "name": "Intel Arc Pro B70", "vram_gib": 32, "pci_id": "e223", "class": "big"},
    "b65": {"key": "b65", "name": "Intel Arc Pro B65", "vram_gib": 32, "pci_id": "e222", "class": "big"},
    "b60": {"key": "b60", "name": "Intel Arc Pro B60", "vram_gib": 24, "pci_id": "e211", "class": "big"},
    "b580": {"key": "b580", "name": "Intel Arc B580", "vram_gib": 12, "pci_id": "e20b", "class": "small12"},
}
CARD_ALIASES = {
    "b70": "b70", "arc pro b70": "b70", "pro b70": "b70",
    "b65": "b65", "arc pro b65": "b65", "pro b65": "b65",
    "b60": "b60", "arc pro b60": "b60", "pro b60": "b60",
    "b580": "b580", "arc b580": "b580", "arc pro b580": "b580",
    "small12": "b580",
}

REPO_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]*/[A-Za-z0-9][A-Za-z0-9._-]*$")
REV_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$")
REPO_FAMILIES = ("qwen4", "qwen38", "muse")
FAMILY_LABELS = {
    "qwen4": "Qwen4-35B-A3B",
    "qwen38": "Qwen3.8-Flash-Next",
    "muse": "Muse-Glimmer-1.5-30B",
    "qwen35": "Qwen3.8-27B (qwen35)",
    "flint": "Recursive Flint",
    "llama": "Llama-style",
    "deepseek41": "DeepSeek-V4.1-Flash",
    "drafter": "Speculative drafter",
    "unknown": "Unknown",
}
DRafter_REPOS = {
    "qwen4": "RadixArk/Qwen4-35B-A3B-Dflash2",
    "qwen38": "incoai/Qwen3.8-Flash-Next-DFlash2",
    "muse": "nxtlvltech/Muse-Glimmer-1.5-30B-B-Line-DBlaze-P8",
}


class AutodetectError(Exception):
    pass


class _NoAuthElsewhere(urllib.request.HTTPRedirectHandler):
    """Never forward HF_TOKEN to a different host on redirect."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new is not None and urllib.parse.urlparse(newurl).netloc != urllib.parse.urlparse(req.full_url).netloc:
            new.headers.pop("Authorization", None)
            new.unredirected_hdrs.pop("Authorization", None)
        return new


def _default_opener():
    return urllib.request.build_opener(_NoAuthElsewhere())


def _headers():
    hdr = {"User-Agent": "bline-hf-autodetect", "Accept": "application/json"}
    token = os.environ.get("HF_TOKEN")
    if token:
        hdr["Authorization"] = "Bearer " + token
    return hdr


def _http_get(url, timeout=15, opener=None):
    op = opener or _default_opener()
    req = urllib.request.Request(url, headers=_headers())
    with op.open(req, timeout=timeout) as r:
        return r.read()


def _as_int(value):
    if value is None or isinstance(value, bool):
        return None
    try:
        return int(value)
    except (TypeError, ValueError):
        return None


def _to_text(raw):
    if isinstance(raw, bytes):
        return raw.decode("utf-8")
    return raw


def _parse_json(raw):
    try:
        return json.loads(_to_text(raw))
    except (TypeError, ValueError) as exc:
        raise AutodetectError("metadata is not valid JSON: %s" % exc)


def _validate_repo(repo):
    repo = (repo or "").strip().strip("/")
    if not REPO_RE.match(repo) or ".." in repo.split("/"):
        raise AutodetectError("--repo must look like org/name (one slash, no path traversal): %r" % repo)
    return repo


def _validate_revision(revision):
    revision = (revision or "main").strip()
    if not REV_RE.match(revision) or ".." in revision:
        raise AutodetectError("--revision is not a valid Hugging Face revision: %r" % revision)
    return revision


def _endpoint(endpoint=None):
    base = (endpoint or os.environ.get("HF_ENDPOINT") or "https://huggingface.co").strip().rstrip("/")
    parsed = urllib.parse.urlparse(base)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise AutodetectError("HF_ENDPOINT must be an http(s) URL, got %r" % base)
    return base


def _is_weight_file(name):
    return name.lower().endswith(WEIGHT_EXTS)


def _weight_stats_from_siblings(siblings, nested_configs=None):
    files = []
    total = 0
    top_level = 0
    sizes_complete = True
    for s in siblings or []:
        if not isinstance(s, dict):
            continue
        name = str(s.get("rfilename") or "")
        if not _is_weight_file(name):
            continue
        size = s.get("size")
        if size is None:
            lfs = s.get("lfs") if isinstance(s.get("lfs"), dict) else {}
            size = lfs.get("size")
        size = _as_int(size)
        if size is None:
            sizes_complete = False
        else:
            total += size
            if "/" not in name:
                top_level += size
        files.append({"path": name, "size": size})
    return {
        "file_count": len(files),
        "total_bytes": total,
        "total_gib": round(total / float(1024 ** 3), 3) if total else 0.0,
        "top_level_bytes": top_level,
        "top_level_gib": round(top_level / float(1024 ** 3), 3) if top_level else 0.0,
        "sizes_complete": sizes_complete,
        "files": files[:50],
        "nested_configs": list(nested_configs or [])[:40],
    }


def fetch_remote(repo, revision="main", endpoint=None, opener=None, timeout=15):
    repo = _validate_repo(repo)
    revision = _validate_revision(revision)
    base = _endpoint(endpoint)
    q_repo = urllib.parse.quote(repo, safe="/")
    q_rev = urllib.parse.quote(revision, safe="")
    api_url = "%s/api/models/%s/revision/%s?blobs=true" % (base, q_repo, q_rev)
    cfg_url = "%s/%s/resolve/%s/config.json" % (base, q_repo, q_rev)
    info = _parse_json(_http_get(api_url, timeout=timeout, opener=opener))
    config = _parse_json(_http_get(cfg_url, timeout=timeout, opener=opener))
    if not isinstance(info, dict):
        raise AutodetectError("Hugging Face API returned an unexpected model record")
    if not isinstance(config, dict):
        raise AutodetectError("config.json is not a JSON object")
    siblings = info.get("siblings") if isinstance(info.get("siblings"), list) else []
    nested = sorted({str(s.get("rfilename")) for s in siblings
                     if isinstance(s, dict) and str(s.get("rfilename") or "").endswith("/config.json")})
    weights = _weight_stats_from_siblings(siblings, nested)
    return {
        "kind": "repo",
        "repo": repo,
        "revision": revision,
        "endpoint": base,
        "local_path": None,
        "config_file": "config.json",
        "config": config,
        "weights": weights,
    }


def read_local(path):
    local = os.path.abspath(os.path.expanduser(path or ""))
    if not os.path.isdir(local):
        raise AutodetectError("--local path is not a directory: %s" % local)
    cfg_path = os.path.join(local, "config.json")
    try:
        with open(cfg_path, "r", encoding="utf-8") as f:
            config = json.load(f)
    except OSError as exc:
        raise AutodetectError("cannot read %s: %s" % (cfg_path, exc))
    except ValueError as exc:
        raise AutodetectError("%s is not valid JSON: %s" % (cfg_path, exc))
    if not isinstance(config, dict):
        raise AutodetectError("%s is not a JSON object" % cfg_path)
    files = []
    total = 0
    top_level = 0
    for root, dirs, names in os.walk(local):
        dirs[:] = sorted(d for d in dirs if d not in (".git", "__pycache__"))
        for name in sorted(names):
            if not _is_weight_file(name):
                continue
            full = os.path.join(root, name)
            try:
                size = os.path.getsize(full)
            except OSError:
                continue
            rel = os.path.relpath(full, local)
            if rel.startswith(".."):
                continue
            files.append({"path": rel.replace(os.sep, "/"), "size": size})
            total += size
            if os.sep not in rel:
                top_level += size
    nested = sorted({os.path.dirname(f["path"]) for f in files if "/" in f["path"]})
    weights = {
        "file_count": len(files),
        "total_bytes": total,
        "total_gib": round(total / float(1024 ** 3), 3) if total else 0.0,
        "top_level_bytes": top_level,
        "top_level_gib": round(top_level / float(1024 ** 3), 3) if top_level else 0.0,
        "sizes_complete": True,
        "files": files[:50],
        "nested_configs": nested[:40],
    }
    return {
        "kind": "local",
        "repo": None,
        "revision": None,
        "endpoint": None,
        "local_path": local,
        "config_file": cfg_path,
        "config": config,
        "weights": weights,
    }


def _text_config(config):
    tc = config.get("text_config")
    return tc if isinstance(tc, dict) else {}


def _architectures(config):
    tc = _text_config(config)
    out = []
    for key in ("architectures",):
        for src in (config, tc):
            vals = src.get(key)
            if isinstance(vals, list):
                out.extend(str(v) for v in vals)
    return out


def detect_family(config):
    tc = _text_config(config)
    mt = str(config.get("model_type") or "").lower()
    tmt = str(tc.get("model_type") or "").lower()
    archs = _architectures(config)
    if any(("dflash" in a.lower() or "dspine" in a.lower()) for a in archs) or mt in ("dflash", "dflash2", "dspine"):
        return "drafter"
    if mt in ("qwen4_moe", "qwen4_moe_text") or tmt in ("qwen4_moe", "qwen4_moe_text") or any(a.startswith("Qwen4Moe") for a in archs):
        return "qwen4"
    if mt in ("qwen4_exp", "qwen4_exp_text") or tmt in ("qwen4_exp", "qwen4_exp_text") or any(a.startswith("Qwen4Exp") for a in archs):
        return "qwen38"
    if mt in ("muse_glimmer", "muse_glimmer_text") or tmt in ("muse_glimmer", "muse_glimmer_text") or any(a.startswith("MuseGlimmer") for a in archs):
        return "muse"
    if mt in ("qwen3_5", "qwen3_5_text") or tmt in ("qwen3_5", "qwen3_5_text"):
        return "qwen35"
    if mt == "flint" or tmt == "flint":
        return "flint"
    if mt in ("deepseek_v41", "deepseek_v41_text") or tmt in ("deepseek_v41", "deepseek_v41_text"):
        return "deepseek41"
    if mt in ("llama", "mistral", "gemma", "gemma2", "gemma3") or tmt in ("llama", "mistral", "gemma", "gemma2", "gemma3"):
        return "llama"
    return "unknown"


def detect_quant(config, family):
    tc = _text_config(config)
    q = config.get("quantization_config")
    if not isinstance(q, dict):
        q = tc.get("quantization_config")
    if not isinstance(q, dict):
        q = {}
    method = str(q.get("quant_method") or q.get("method") or "").lower() if q else ""
    bits = _as_int(q.get("bits")) if q else None
    group = _as_int(q.get("group_size")) if q else None
    sym = q.get("sym") if q else None
    bake = q.get("xenithium_bake") if q else None
    expert_fmt = str(q.get("xenithium_expert_format") or "") if q else ""
    dtype = str(config.get("dtype") or config.get("torch_dtype") or tc.get("dtype") or "").lower()
    info = {
        "format": None,
        "quant_method": method or None,
        "bits": bits,
        "group_size": group,
        "sym": sym,
        "supported": False,
        "requires_bake": False,
        "requires_pack_for_gpu": False,
        "xenithium_bake": bake,
        "note": None,
    }
    if not q:
        fmt = "bf16"
        if dtype in ("float16", "fp16"):
            fmt = "fp16"
        elif dtype in ("float32", "fp32"):
            fmt = "fp32"
        info.update({
            "format": fmt,
            "bits": 16 if fmt in ("bf16", "fp16") else (32 if fmt == "fp32" else None),
            "supported": family in REPO_FAMILIES,
            "requires_bake": family in ("qwen4", "qwen38"),
            "requires_pack_for_gpu": family == "muse",
            "note": ("Unquantized %s checkpoint: bake locally before serving." % fmt) if family in ("qwen4", "qwen38")
                    else ("Unquantized %s Muse checkpoint: CPU preview reads it; the GPU path expects a packed INT4 checkpoint." % fmt if family == "muse" else None),
        })
        return info

    if family == "qwen4":
        if method in ("auto-round", "autoround", "auto_round", "xenithium"):
            if bits == 4 and group == 128 and sym is True:
                info.update({"format": "int4-auto-round-g128" if method != "xenithium" else "int4-xenithium-g128", "supported": True})
            elif bits == 8 and (method == "xenithium" or expert_fmt == "w8r1" or bool(bake)):
                info.update({"format": "int8-xenithium-w8r1", "supported": True})
            else:
                info["note"] = "Qwen4 needs 4-bit g128 symmetric AutoRound/Xenithium or 8-bit w8r1 experts; got bits=%s group_size=%s sym=%s" % (bits, group, sym)
        else:
            info["note"] = "Qwen4 supports auto-round/xenithium int4 g128 or int8 w8r1; got quant_method=%r" % (method or None)
        return info

    if family == "qwen38":
        if method in ("auto-round", "autoround", "auto_round", "xenithium") and bits == 4 and group == 128 and sym is True:
            info.update({"format": "int4-auto-round-g128" if method != "xenithium" else "int4-xenithium-g128", "supported": True})
        else:
            info["note"] = "Qwen3.8-Flash-Next needs a symmetric int4 g128 AutoRound/Xenithium checkpoint; got quant_method=%r bits=%s group_size=%s sym=%s" % (method or None, bits, group, sym)
        return info

    if family == "muse":
        if method in ("fractional_q4", "fractional-q4") or (q.get("format") == "packed" and bits == 4 and group == 256):
            info.update({"format": "fractional_q4-g256", "supported": True,
                         "requires_pack_for_gpu": True,
                         "note": "Muse trained INT4 grid (CPU preview loads it directly; GPU path uses a packed QAT g256 / W4-g32 overlay)"})
        elif method in ("nvfp4", "fp4"):
            info.update({"format": method, "supported": False,
                         "note": "NVFP4 is NVIDIA-Blackwell-specific and is not read by B-Line (docs/muse-glimmer.md)"})
        else:
            info["note"] = "Muse expects fractional_q4 g256 or BF16; got quant_method=%r bits=%s group_size=%s" % (method or None, bits, group)
        return info

    info["format"] = method or "unknown"
    info["note"] = "quant format detection is not implemented for family %s" % family
    return info


def detect_drafter(config, family):
    tc = _text_config(config)
    mtp = tc.get("mtp")
    mtp_layers = _as_int(tc.get("mtp_num_hidden_layers"))
    if mtp_layers is None and isinstance(mtp, dict):
        mtp_layers = _as_int(mtp.get("num_hidden_layers"))
    mtp_layers = mtp_layers or 0
    rec = DRafter_REPOS.get(family)
    fmt = "DFlash2" if rec else None
    if family == "drafter":
        archs = _architectures(config)
        fmt = "DSpine" if any("dspine" in a.lower() for a in archs) else "DFlash2"
    return {
        "is_drafter": family == "drafter",
        "format": fmt,
        "mtp_available": bool(mtp_layers),
        "mtp_layers": int(mtp_layers),
        "recommended_repo": rec,
        "recommended_enabled": bool(rec) and family in REPO_FAMILIES,
    }


def analyze_source(source):
    config = source["config"]
    family = detect_family(config)
    tc = _text_config(config)
    archs = _architectures(config)
    quant = detect_quant(config, family)
    quant["nested_variants_present"] = bool((source.get("weights") or {}).get("nested_configs"))
    vision_cfg = config.get("vision_config") if isinstance(config.get("vision_config"), dict) else {}
    vision_available = bool(vision_cfg) or bool(config.get("image_token_id")) or bool(config.get("video_token_id"))
    vision = {
        "available": vision_available,
        "model_type": vision_cfg.get("model_type"),
        "hidden_size": _as_int(vision_cfg.get("hidden_size")),
        "layers": _as_int(vision_cfg.get("num_hidden_layers")),
        "default_enabled": False,
        "note": None,
    }
    if family == "muse" and vision_available:
        vision["note"] = "B-Line GPU vision pack: Vision-Q8 (separate 1.91 GiB pack); CPU preview ignores vision"
    model = {
        "family": family,
        "family_label": FAMILY_LABELS.get(family, family),
        "architecture": archs[0] if archs else (config.get("model_type") or None),
        "model_type": config.get("model_type") or tc.get("model_type"),
        "text_model_type": tc.get("model_type"),
        "layers": _as_int(tc.get("num_hidden_layers", config.get("num_hidden_layers"))),
        "hidden_size": _as_int(tc.get("hidden_size", config.get("hidden_size"))),
        "max_context_tokens": _as_int(tc.get("max_position_embeddings", config.get("max_position_embeddings"))),
        "vision": vision,
        "drafter": detect_drafter(config, family),
        "quant": quant,
        "weights": source["weights"],
    }
    supported = family in REPO_FAMILIES and quant["supported"]
    reason = None
    if family not in REPO_FAMILIES:
        if family == "drafter":
            reason = "this is a speculative drafter repository, not a base model; pass the base model repo"
        elif family == "deepseek41":
            reason = "DeepSeek-V4.1-Flash uses its own engine (xenithium-ds41-1214-iq / scripts/start-ds41.sh), not the generic launcher"
        elif family in ("qwen35", "flint", "llama"):
            reason = "%s is a named B-Line preset/runtime family (XEN_MODEL_ENV); this auto-detector covers qwen4/qwen38/muse" % family
        else:
            reason = "unrecognised architecture/model_type; this auto-detector covers qwen4, qwen38 and muse"
    elif not quant["supported"]:
        reason = quant.get("note") or "unsupported quant format"
    return model, supported, reason


def _normalize_cards(cards):
    if isinstance(cards, str):
        items = cards.split(",")
    else:
        items = list(cards or [])
    out = []
    for item in items:
        raw = str(item).strip().lower()
        if not raw:
            continue
        key = CARD_ALIASES.get(raw, raw)
        if key not in SUPPORTED_CARDS:
            raise AutodetectError("unknown card %r; supported cards: b580, b60, b65, b70" % item)
        out.append(key)
    if not out:
        raise AutodetectError("at least one card is required (b580, b60, b65, b70)")
    return out


def _card_details(cards):
    return [dict(SUPPORTED_CARDS[c]) for c in cards]


def _detect_host_ram_gib():
    try:
        with open("/proc/meminfo", "r", encoding="ascii") as f:
            for line in f:
                if line.startswith("MemTotal:"):
                    kb = int(line.split()[1])
                    return int(kb // (1024 * 1024))
    except (OSError, ValueError, IndexError):
        pass
    return None


def _model_path_for(source, model_dir):
    if source.get("kind") == "local":
        return source.get("local_path")
    return model_dir


def _make_launch(family, preset, served_name, tp, slots, context, kv, env, args, card_groups, source, model_dir, drafter=None):
    path = _model_path_for(source, model_dir)
    model_arg = path if path else "<MODEL_DIR>"
    full_args = ["--model", model_arg, "--tp", str(tp), "--slots", str(slots),
                 "--context", str(context), "--kv", kv]
    if served_name:
        full_args += ["--served-model-name", served_name]
    if args:
        full_args += list(args)
    env_out = {"XEN_SLOTS": str(slots), "XEN_CONTEXT": str(context), "XEN_KV": kv}
    if served_name:
        env_out["XEN_SERVED_NAME"] = served_name
    if path:
        env_out["XEN_MODEL"] = path
    for k, v in env.items():
        if v is None:
            continue
        env_out[k] = str(v)
    launch = {
        "engine_binary": "xenithium-server",
        "preset": preset,
        "served_name": served_name,
        "slots": int(slots),
        "context": int(context),
        "kv": kv,
        "cards_per_copy": int(tp),
        "copies": len(card_groups),
        "card_groups": card_groups,
        "model_dir": path,
        "env": env_out,
        "args": full_args,
    }
    if drafter is not None:
        launch["drafter"] = drafter
    return launch


def _card_profile(family, quant, card):
    c = SUPPORTED_CARDS[card]
    base = {"card": card, "name": c["name"], "vram_gib": c["vram_gib"], "pci_id": c["pci_id"]}
    bits = quant.get("bits")
    fmt = quant.get("format") or ""
    is_int8 = fmt.startswith("int8") or bits == 8

    if family == "qwen4":
        if card == "b580":
            if is_int8:
                return dict(base, fits=False, reason="B580 small-card preset supports the 4-bit model only", engine_binary=None)
            return dict(base, fits=True, engine_binary="xenithium-server", preset="qwen4-35b-a3b-small12",
                        cards_per_copy=1, slots=1, context=65536, kv="int8-v4", min_host_ram_gib=45,
                        note="experimental small-card preset (docs/SMALLCARD.md)")
        if is_int8:
            return dict(base, fits=True, engine_binary="xenithium-server", preset="qwen4-35b-a3b-w8",
                        cards_per_copy=1, slots=16, context=1048576, kv="int8-v4", min_host_ram_gib=59,
                        note="8-bit on one card keeps cold experts in host RAM (XEN_W8_ONE_CARD=1)")
        if card == "b60":
            return dict(base, fits=True, engine_binary="xenithium-server", preset="qwen4-35b-a3b-24gb",
                        cards_per_copy=1, slots=4, context=131072, kv="int8-v4", min_host_ram_gib=29)
        return dict(base, fits=True, engine_binary="xenithium-server", preset="qwen4-35b-a3b",
                    cards_per_copy=1, slots=16, context=1048576, kv="int8-v4", min_host_ram_gib=29)

    if family == "qwen38":
        if card in ("b70", "b65"):
            return dict(base, fits=True, engine_binary="xenithium-server", preset="qwen38-w4a16-intel",
                        cards_per_copy=1, slots=4, context=262144, kv="int8-v4", min_host_ram_gib=64)
        return dict(base, fits=False,
                    reason="Qwen3.8-Flash-Next needs 32 GB Arc Pro B70/B65 cards (docs/qwen38.md)",
                    engine_binary=None)

    if family == "muse":
        if card == "b580":
            return dict(base, fits=False,
                        reason="Muse-Glimmer-1.5-30B INT4 needs at least a 24 GB card (Arc Pro B60/B65/B70)",
                        engine_binary=None)
        if (fmt == "bf16" or fmt == "fp16" or fmt == "fp32") and not quant.get("nested_variants_present"):
            return dict(base, fits=False,
                        reason="Muse BF16/FP16 weights (~55.7 GiB) need 4 cards on the GPU path or the CPU preview (xenithium-muse-forward)",
                        engine_binary="xenithium-muse-forward")
        note = None
        if fmt in ("bf16", "fp16", "fp32"):
            note = "root config.json is BF16; GPU launch uses a packed INT4 variant folder in this repo (W4-g32 / QAT-g256 / Mix-*)"
        return dict(base, fits=True, engine_binary="xenithium-server", preset="muse",
                    cards_per_copy=1, slots=4, context=131072, kv="int4", min_host_ram_gib=24,
                    note=note)
    return dict(base, fits=False, reason="unsupported family", engine_binary=None)


def _card_defaults(family, quant):
    return {card: _card_profile(family, quant, card) for card in ("b580", "b60", "b65", "b70")}


def _group_cards(family, quant, cards):
    n = len(cards)
    if family == "qwen4":
        if any(c == "b580" for c in cards):
            if any(c != "b580" for c in cards):
                return [], None, "mixing B580 small cards with 24/32 GB cards is not supported; list one card class"
            if (quant.get("bits") == 8) or (quant.get("format") or "").startswith("int8"):
                return [], None, "the B580 small-card preset supports the 4-bit model only"
            return [[c] for c in cards], 1, None
        groups = []
        if n == 1:
            groups = [[cards[0]]]
        else:
            i = 0
            while i + 1 < n:
                groups.append([cards[i], cards[i + 1]])
                i += 2
            if i < n:
                groups.append([cards[i]])
        return groups, len(groups[0]) if groups else 0, None
    if family == "qwen38":
        cpc = 4 if n >= 4 else (2 if n >= 2 else 1)
        if any(c not in ("b70", "b65") for c in cards):
            return [], cpc, "Qwen3.8-Flash-Next needs 32 GB Arc Pro B70/B65 cards; a 24 GB B60 or 12 GB B580 cannot hold it"
        groups = [cards[i:i + cpc] for i in range(0, n - (n % cpc), cpc)]
        return groups, cpc, None
    if family == "muse":
        if any(c == "b580" for c in cards):
            return [], 0, "Muse-Glimmer-1.5-30B INT4 needs at least a 24 GB card; the 12 GB B580 is too small"
        cpc = 4 if n >= 4 else (2 if n >= 2 else 1)
        groups = [cards[i:i + cpc] for i in range(0, n - (n % cpc), cpc)]
        return groups, cpc, None
    return [], 0, "unsupported family"


def build_plan(family, quant, cards, host_ram_gib, low_ram_mode="auto", source=None, model_dir=None, drafter_info=None, vision_available=True):
    cards = _normalize_cards(cards)
    if low_ram_mode not in ("auto", "on", "off"):
        raise AutodetectError("--low-ram must be auto, on or off")
    source = source or {"kind": "local", "local_path": None}
    warnings = []
    low_eff = False
    if family == "qwen4":
        low_eff = low_ram_mode == "on" or (low_ram_mode == "auto" and host_ram_gib is not None and host_ram_gib < LOW_RAM_BELOW_GIB)
    low_info = {
        "mode": low_ram_mode,
        "effective": bool(low_eff),
        "threshold_gib": LOW_RAM_BELOW_GIB,
    }

    groups, tp, err = _group_cards(family, quant, cards)
    host = {
        "cards": cards,
        "card_details": _card_details(cards),
        "host_ram_gib": host_ram_gib,
        "low_ram": low_info,
    }
    if err:
        return {
            "fits": False,
            "warnings": [err],
            "requirements": {"vram_gib_per_card": None, "host_ram_gib": None,
                             "host_ram_gib_per_copy": None, "cards_per_copy": None},
            "launch": None,
            "card_defaults": _card_defaults(family, quant),
            "host": host,
        }

    # Per-family settings for the primary copy.
    bits = quant.get("bits")
    fmt = quant.get("format") or ""
    is_int8 = fmt.startswith("int8") or bits == 8
    env = {}
    args = []
    preset = None
    served_name = None
    drafter = None
    min_vram = None
    ram_per_copy = None
    planned_groups = groups

    if family == "qwen4":
        primary = groups[0]
        card0 = primary[0]
        is_small = card0 == "b580"
        if is_small:
            preset, served_name = "qwen4-35b-a3b-small12", "qwen4-35b-a3b"
            env.update({
                "XEN_Q38_TP": "1", "XEN_MODEL_ENV": preset,
                "XEN_KV_POOL_TOKENS": "65536", "XEN_VISION": "0",
                "XEN_DRAFTER": "1", "XEN_DRAFTER_CUT": "0", "XEN_KV_LEND": "on",
                "XEN_GRAPH_ROOM_MIB": "256", "XEN_HOT_RANK": "auto",
                "XEN_PLE_RESIDENT": "1",
            })
            slots, context, kv = 1, 65536, "int8-v4"
            min_vram = 12
            ram_per_copy = 24 if low_eff else 45
            if host_ram_gib is not None and host_ram_gib < 45:
                warnings.append("small-card copy wants about 45 GiB free RAM with the 21 GiB table resident; low-RAM settings read it from disk")
        elif is_int8:
            preset, served_name = "qwen4-35b-a3b-w8", "qwen4-35b-a3b-w8"
            slots, context, kv = 16, 1048576, "int8-v4"
            env.update({"XEN_Q38_TP": str(tp), "XEN_MODEL_ENV": preset,
                        "XEN_KV_POOL_TOKENS": "auto", "XEN_VISION": "0",
                        "XEN_PLE_RESIDENT": "1"})
            if tp == 1:
                env["XEN_W8_ONE_CARD"] = "1"
                ram_per_copy = 59
                warnings.append("8-bit on one card keeps about 30 GiB of cold experts in host RAM (XEN_W8_ONE_CARD=1)")
            else:
                ram_per_copy = 11 if low_eff else 29
            min_vram = 32
        else:
            if tp == 1 and card0 == "b60":
                preset, served_name = "qwen4-35b-a3b-24gb", "qwen4-35b-a3b"
                slots, context, kv = 4, 131072, "int8-v4"
                env.update({"XEN_Q38_TP": "1", "XEN_MODEL_ENV": preset,
                            "XEN_KV_POOL_TOKENS": "131072", "XEN_VISION": "0",
                            "XEN_RESERVE": "1.6", "XEN_HOT": "9500", "XEN_HOT_RANK": "auto",
                            "XEN_MOE_CPU": "off", "XEN_EXPERT_EXCHANGE": "on",
                            "XEN_PLE_RESIDENT": "1"})
                ram_per_copy = 11 if low_eff else 29
            elif tp == 1:
                preset, served_name = "qwen4-35b-a3b", "qwen4-35b-a3b"
                slots, context, kv = 16, 1048576, "int8-v4"
                env.update({"XEN_Q38_TP": "1", "XEN_MODEL_ENV": preset,
                            "XEN_KV_POOL_TOKENS": "auto", "XEN_VISION": "1" if vision_available else "0",
                            "XEN_RESERVE": "1.6", "XEN_PREFILL_CHUNK": "4096",
                            "XEN_SAMPLE_THREADS": "8", "XEN_PLE_RESIDENT": "1"})
                ram_per_copy = 11 if low_eff else 29
            else:
                preset, served_name = "qwen4-35b-a3b", "qwen4-35b-a3b"
                slots, context, kv = 16, 1048576, "int8-v4"
                env.update({"XEN_Q38_TP": str(tp), "XEN_MODEL_ENV": preset,
                            "XEN_KV_POOL_TOKENS": "auto", "XEN_VISION": "1" if vision_available else "0",
                            "XEN_RESERVE": "0.9", "XEN_PREFILL_CHUNK": "8192",
                            "XEN_SAMPLE_THREADS": "8", "XEN_PLE_RESIDENT": "1"})
                ram_per_copy = 11 if low_eff else 29
            min_vram = 24
        if low_eff:
            env["XEN_PLE_RESIDENT"] = "0"
            env["XEN_PREFIX_CACHE_GIB"] = "3"
            warnings.append("low-RAM settings applied: XEN_PLE_RESIDENT=0 XEN_PREFIX_CACHE_GIB=3 (host RAM < %d GiB)" % LOW_RAM_BELOW_GIB)
        # Only copies whose per-copy RAM fits are planned; extra copies stay unused.
        if host_ram_gib is not None and ram_per_copy and ram_per_copy > 0:
            fit_copies = max(0, int(host_ram_gib // ram_per_copy))
            if fit_copies < len(planned_groups):
                if fit_copies == 0:
                    warnings.append("host RAM %d GiB < %d GiB needed per copy" % (host_ram_gib, ram_per_copy))
                else:
                    warnings.append("host RAM fits %d of %d planned copies; the rest would stay unused" % (fit_copies, len(planned_groups)))
                planned_groups = planned_groups[:fit_copies]
        elif len(planned_groups) > 1:
            warnings.append("multiple 1-card copies each need their own RAM budget")
        if quant.get("requires_bake"):
            warnings.append("BF16 source checkpoint: bake first with scripts/b70/bake.sh (--from-source); launch binary is xenithium-server after the bake")
        if drafter_info and drafter_info.get("recommended_repo"):
            env.setdefault("XEN_DRAFTER", "1")
            drafter = {"enabled": True, "format": drafter_info.get("format"),
                       "recommended_repo": drafter_info.get("recommended_repo"),
                       "mtp_available": drafter_info.get("mtp_available")}
        if len(planned_groups) > 1:
            warnings.append("each copy is launched separately; use scripts/bline-router.py for multiple copies")

    elif family == "qwen38":
        slots = {4: 64, 2: 16, 1: 4}[tp]
        context = 262144
        kv = "int8-v4"
        served_name = "qwen38-flash-next-w4a16-intel"
        preset = "qwen38-w4a16-intel"
        if tp == 4:
            env.update({"XEN_Q38_TP": "4", "XEN_MODEL_ENV": preset,
                        "XEN_KV_SPLIT": "heads", "XEN_KV_POOL_TOKENS": "auto",
                        "XEN_RESERVE": "1.6", "XEN_PREFILL_CHUNK": "0",
                        "XEN_PREFIX_CACHE_GIB": "24", "XEN_PREFIX_MARK_MIN": "256",
                        "XEN_MOE_CPU": "off", "XEN_VISION": "1" if vision_available else "0"})
        else:
            env.update({"XEN_Q38_TP": str(tp), "XEN_MODEL_ENV": preset,
                        "XEN_KV_SPLIT": "heads", "XEN_KV_POOL_TOKENS": "524288",
                        "XEN_PREFILL_CHUNK": "4096", "XEN_PREFIX_CACHE_GIB": "8",
                        "XEN_RESERVE": "0.25", "XEN_PREFIX_MARK_MIN": "256",
                        "XEN_VISION": "0", "XEN_MOE_CPU": "auto",
                        "XEN_KV_LEND_PRESSURE": "lru", "XEN_KV_LEND_GRACE_S": "300"})
        if tp > 1:
            env["XEN_P2P_MODE"] = "host"
            warnings.append("multi-card Qwen3.8 defaults to safe host-staged XEN_P2P_MODE=host; run scripts/b70/check-pcie-topo.py and use peer only when all cards share one PCIe root complex")
        ram_per_copy = {4: 32, 2: 48, 1: 64}[tp]
        min_vram = 32
        if host_ram_gib is not None:
            fit_copies = max(0, int(host_ram_gib // ram_per_copy))
            if fit_copies < len(planned_groups):
                if fit_copies == 0:
                    warnings.append("host RAM %d GiB < %d GiB needed for a %d-card Qwen3.8 copy" % (host_ram_gib, ram_per_copy, tp))
                else:
                    warnings.append("host RAM fits %d of %d planned Qwen3.8 copies" % (fit_copies, len(planned_groups)))
                planned_groups = planned_groups[:fit_copies]
        if quant.get("requires_bake"):
            warnings.append("BF16 source checkpoint: bake locally before serving")
        if drafter_info and drafter_info.get("recommended_repo"):
            env["XEN_DRAFTER"] = "1"
            drafter = {"enabled": True, "format": drafter_info.get("format"),
                       "recommended_repo": drafter_info.get("recommended_repo"),
                       "mtp_available": drafter_info.get("mtp_available")}
        if n_leftover := len(cards) - len(groups) * tp:
            warnings.append("%d card(s) left unused so copies stay homogeneous" % n_leftover)

    elif family == "muse":
        is_bf16 = fmt in ("bf16", "fp16", "fp32")
        nested_variants = bool(quant.get("nested_variants_present"))
        int4_path = (not is_bf16) or nested_variants
        slots = 4 if tp == 1 else 8
        context = 131072
        kv = "int4"
        served_name = "muse"
        preset = "muse"
        env.update({
            "XEN_Q38_TP": str(tp),
            "XEN_DRAFTER": "1" if int4_path else "0",
            "XEN_MUSE_QAT_FULL": "1", "XEN_MUSE_QAT_HEAD": "1", "XEN_MUSE_QAT_ONEDNN": "1",
            "XEN_DFLASH_TREE_TEMP": "1.4", "XEN_VISION": "0",
            "XEN_PREFIX_CACHE_GIB": "4" if tp == 1 else "8",
            "XEN_KV_SPILL_DIR": "ram",
        })
        if tp > 1:
            env["XEN_MUSE_WIRE_I8"] = "1"
            env["XEN_MUSE_TP2_ROW"] = "0"
            env["XEN_P2P_MODE"] = "host"
            warnings.append("multi-card Muse defaults to safe host-staged XEN_P2P_MODE=host; direct peer needs all cards on one root complex")
        if int4_path:
            ram_per_copy = 24
            min_vram = 24
            if is_bf16:
                warnings.append("root config.json is BF16 and this repo contains nested packed variant folders (%s); GPU launch defaults assume a packed INT4 folder (W4-g32 / QAT-g256 / Mix-*). CPU preview binary xenithium-muse-forward reads BF16 directly" % ", ".join((source.get("weights") or {}).get("nested_configs") or [])[:6])
            elif quant.get("requires_pack_for_gpu"):
                warnings.append("Muse INT4 checkpoint is the trained fractional_q4 grid; GPU serving uses a packed QAT g256 or W4-g32 overlay (docs/muse-gpu-preview.md)")
            args += ["--drafter", "1", "--drafter-model", "<DRAFTER_DIR>", "--drafter-int4", "1", "--draft-vocab", "0",
                     "--drafter-wide", "15", "--drafter-tree", "7",
                     "--drafter-tree-wide", "23" if tp == 1 else "15",
                     "--prefix-cache-gib", "4" if tp == 1 else "8",
                     "--kv-spill-dir", "ram"]
            drafter = {"enabled": True, "format": "DFlash2/DBlaze-P8",
                       "recommended_repo": DRafter_REPOS["muse"],
                       "mtp_available": drafter_info.get("mtp_available") if drafter_info else False,
                       "note": "pass a local DBlaze-P8 folder as --drafter-model"}
            env["XEN_DRAFTER_MODEL"] = "<DRAFTER_DIR>"
        else:
            env["XEN_DRAFTER"] = "0"
            ram_per_copy = 64
            min_vram = 32
            warnings.append("BF16 Muse checkpoint: GPU path needs 4 cards (TP4) and a packed INT4 checkpoint; CPU preview binary xenithium-muse-forward reads BF16 directly")
            if tp < 4:
                warnings.append("BF16 Muse weights (~55.7 GiB) do not fit %d card(s) on the GPU path" % tp)
        if host_ram_gib is not None:
            fit_copies = max(0, int(host_ram_gib // ram_per_copy))
            if fit_copies < len(planned_groups):
                if fit_copies == 0:
                    warnings.append("host RAM %d GiB < %d GiB needed per Muse copy" % (host_ram_gib, ram_per_copy))
                planned_groups = planned_groups[:fit_copies]
        if int4_path and len(planned_groups) > 1:
            warnings.append("each Muse copy is launched separately (use scripts/bline-router.py for multiple copies)")
    else:
        return {
            "fits": False,
            "warnings": ["unsupported family %s" % family],
            "requirements": {"vram_gib_per_card": None, "host_ram_gib": None,
                             "host_ram_gib_per_copy": None, "cards_per_copy": None},
            "launch": None,
            "card_defaults": _card_defaults(family, quant),
            "host": host,
        }

    fits = len(planned_groups) > 0
    # A plain BF16 Muse checkpoint (no packed variant present) needs a 4-card TP4 copy.
    if family == "muse" and fmt in ("bf16", "fp16", "fp32") and not quant.get("nested_variants_present") and tp < 4:
        fits = False
    if not fits and not any("needed" in w or "do not fit" in w or "cannot" in w or "too small" in w or "only" in w for w in warnings):
        warnings.append("the requested cards/RAM do not fit this model")

    launch = None
    if fits:
        if family == "qwen4":
            # Add the drafter model path when the family recommends one.
            if drafter is not None:
                env["XEN_DRAFTER_MODEL"] = "<DRAFTER_DIR>"
            launch = _make_launch(family, preset, served_name, tp, slots, context, kv,
                                  env, args, planned_groups, source, model_dir, drafter)
        elif family == "qwen38":
            if drafter is not None:
                env["XEN_DRAFTER_MODEL"] = "<DRAFTER_DIR>"
            launch = _make_launch(family, preset, served_name, tp, slots, context, kv,
                                  env, args, planned_groups, source, model_dir, drafter)
        elif family == "muse":
            launch = _make_launch(family, preset, served_name, tp, slots, context, kv,
                                  env, args, planned_groups, source, model_dir, drafter)

    requirements = {
        "vram_gib_per_card": min_vram,
        "host_ram_gib_per_copy": ram_per_copy,
        "host_ram_gib": (ram_per_copy * len(planned_groups)) if (ram_per_copy is not None and planned_groups) else ram_per_copy,
        "cards_per_copy": tp,
        "copies_planned": len(planned_groups),
        "cards_planned": sum(len(g) for g in planned_groups),
        "context_tokens": context,
    }
    return {
        "fits": bool(fits),
        "warnings": warnings,
        "requirements": requirements,
        "launch": launch,
        "card_defaults": _card_defaults(family, quant),
        "host": host,
    }


def detect(source, cards=("b70",), host_ram_gib=None, low_ram_mode="auto", model_dir=None):
    model, supported, reason = analyze_source(source)
    cards = _normalize_cards(cards)
    if host_ram_gib is None:
        host_ram_gib = _detect_host_ram_gib()
    if host_ram_gib is not None:
        host_ram_gib = int(host_ram_gib)
    result = {
        "schema_version": SCHEMA_VERSION,
        "tool": "hf_autodetect",
        "source": {
            "kind": source.get("kind"),
            "repo": source.get("repo"),
            "revision": source.get("revision"),
            "local_path": source.get("local_path"),
            "config_file": source.get("config_file"),
            "endpoint": source.get("endpoint"),
        },
        "supported": bool(supported),
        "fits": False,
        "reason": reason,
        "warnings": [],
        "model": model,
        "host": {
            "cards": cards,
            "card_details": _card_details(cards),
            "host_ram_gib": host_ram_gib,
            "low_ram": {"mode": low_ram_mode, "effective": False, "threshold_gib": LOW_RAM_BELOW_GIB},
        },
        "requirements": {"vram_gib_per_card": None, "host_ram_gib_per_copy": None,
                         "host_ram_gib": None, "cards_per_copy": None},
        "launch": None,
        "card_defaults": _card_defaults(model["family"], model["quant"]),
    }
    if not supported:
        result["warnings"].append(reason or "unsupported model")
        return result
    plan = build_plan(model["family"], model["quant"], cards, host_ram_gib, low_ram_mode,
                      source=source, model_dir=model_dir, drafter_info=model["drafter"],
                      vision_available=model["vision"]["available"])
    result["fits"] = bool(plan["fits"])
    result["warnings"] = plan["warnings"]
    result["host"] = plan["host"]
    result["requirements"] = plan["requirements"]
    result["launch"] = plan["launch"]
    result["card_defaults"] = plan["card_defaults"]
    if plan["launch"]:
        result["model"]["vision"]["default_enabled"] = plan["launch"]["env"].get("XEN_VISION") == "1"
    return result


def _build_parser():
    p = argparse.ArgumentParser(
        description="Auto-detect a Hugging Face repo or local model folder for B-Line on Intel Arc B580/B60/B65/B70.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=("Exit codes:\n" + __doc__.split("Exit codes:", 1)[1].strip()) if "Exit codes:" in __doc__ else None,
    )
    src = p.add_mutually_exclusive_group(required=True)
    src.add_argument("--repo", metavar="ORG/NAME", help="Hugging Face model repo id")
    src.add_argument("--local", metavar="PATH", help="local model directory containing config.json")
    p.add_argument("--revision", default="main", help="Hugging Face revision/branch/commit (default: main)")
    p.add_argument("--cards", "--card", dest="cards", default="b70",
                   help="comma-separated card list from b580,b60,b65,b70 (default: b70)")
    p.add_argument("--ram-gib", type=int, default=None,
                   help="available host RAM in GiB (default: read /proc/meminfo MemTotal)")
    p.add_argument("--low-ram", choices=("auto", "on", "off"), default="auto",
                   help="low-RAM settings for Qwen4 (default: auto, on below 40 GiB)")
    p.add_argument("--model-dir", default=None, help="local model directory to put in XEN_MODEL/--model")
    p.add_argument("--indent", type=int, default=2, help="JSON indent (default: 2; 0 = compact)")
    return p


def main(argv=None):
    parser = _build_parser()
    try:
        args = parser.parse_args(argv)
    except SystemExit as exc:
        return int(exc.code or 0)
    try:
        if args.repo:
            source = fetch_remote(args.repo, args.revision)
        else:
            source = read_local(args.local)
        result = detect(source, cards=args.cards, host_ram_gib=args.ram_gib,
                        low_ram_mode=args.low_ram, model_dir=args.model_dir)
    except AutodetectError as exc:
        result = {
            "schema_version": SCHEMA_VERSION,
            "tool": "hf_autodetect",
            "supported": False,
            "fits": False,
            "reason": str(exc),
            "warnings": [str(exc)],
            "launch": None,
        }
        print(json.dumps(result, indent=(args.indent or None)))
        return 2
    except Exception as exc:  # network/HTTP/OS errors: never leak a token
        msg = "metadata fetch failed: %s" % type(exc).__name__
        result = {
            "schema_version": SCHEMA_VERSION,
            "tool": "hf_autodetect",
            "supported": False,
            "fits": False,
            "reason": msg,
            "warnings": [msg],
            "launch": None,
        }
        print(json.dumps(result, indent=(args.indent or None)))
        return 2
    print(json.dumps(result, indent=(args.indent or None)))
    if not result.get("supported"):
        return 2
    return 0 if result.get("fits") else 3


if __name__ == "__main__":
    sys.exit(main())
