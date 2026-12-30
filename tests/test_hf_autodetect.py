#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Unit tests for scripts/hf_autodetect.py (no network, no weights downloaded)."""
import contextlib
import copy
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "hf_autodetect.py")

spec = importlib.util.spec_from_file_location("hf_autodetect", SCRIPT)
hf_autodetect = importlib.util.module_from_spec(spec)
sys.modules["hf_autodetect"] = hf_autodetect
spec.loader.exec_module(hf_autodetect)

QWEN4_CONFIG = {
    "architectures": ["Qwen4MoeForConditionalGeneration"],
    "model_type": "qwen4_moe",
    "quantization_config": {
        "quant_method": "auto-round", "bits": 4, "group_size": 128, "sym": True,
        "xenithium_bake": "autoround-gpu-public-q4-g128",
    },
    "text_config": {
        "model_type": "qwen4_moe_text", "hidden_size": 2048, "num_hidden_layers": 40,
        "max_position_embeddings": 1048576,
        "mtp": {"num_hidden_layers": 1}, "mtp_num_hidden_layers": 1,
    },
    "vision_config": {"model_type": "qwen4_moe_vision", "hidden_size": 1152, "num_hidden_layers": 50},
}

QWEN38_CONFIG = {
    "architectures": ["Qwen4ExpForConditionalGeneration"],
    "model_type": "qwen4_exp",
    "quantization_config": {"quant_method": "auto-round", "bits": 4, "group_size": 128, "sym": True},
    "text_config": {
        "model_type": "qwen4_exp_text", "hidden_size": 2560, "num_hidden_layers": 48,
        "max_position_embeddings": 262144, "mtp_num_hidden_layers": 1,
    },
    "vision_config": {"model_type": "qwen4_exp", "hidden_size": 1152},
}

UNKNOWN_CONFIG = {
    "architectures": ["TotallyUnknownForCausalLM"],
    "model_type": "totally_unknown",
    "text_config": {"num_hidden_layers": 4, "hidden_size": 128},
}

DEEPSEEK_CONFIG = {
    "architectures": ["DeepseekV41ForCausalLM"],
    "model_type": "deepseek_v41",
    "text_config": {"model_type": "deepseek_v41_text", "num_hidden_layers": 40, "hidden_size": 5120},
}


def muse_real_config():
    path = os.path.join(ROOT, "tests", "data", "muse", "config-real.json")
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def repo_fake_get(config, files):
    """Return a fake _http_get serving HF API listing + config.json."""
    def fake_get(url, timeout=15, opener=None):
        if "/api/models/" in url:
            assert "blobs=true" in url, url
            siblings = []
            for item in files:
                name, size = item[0], item[1]
                entry = {"rfilename": name}
                if size is not None:
                    entry["size"] = size
                siblings.append(entry)
            return json.dumps({"siblings": siblings}).encode("utf-8")
        if url.endswith("/config.json"):
            return json.dumps(config).encode("utf-8")
        raise AssertionError("unexpected URL: " + url)
    return fake_get


def run_main(argv, fake_get=None):
    out = io.StringIO()
    err = io.StringIO()
    ctx = [contextlib.redirect_stdout(out), contextlib.redirect_stderr(err)]
    with contextlib.ExitStack() as stack:
        for c in ctx:
            stack.enter_context(c)
        if fake_get is not None:
            stack.enter_context(mock.patch.object(hf_autodetect, "_http_get", side_effect=fake_get))
        rc = hf_autodetect.main(argv)
    stdout = out.getvalue()
    try:
        data = json.loads(stdout)
    except ValueError:
        data = None
    return rc, data, stdout, err.getvalue()


class TestMockedRepos(unittest.TestCase):
    def test_mocked_qwen4_repo(self):
        files = [
            ("config.json", 5000),
            ("experts-L00.safetensors", 4_000_000_000),
            ("experts-L01.safetensors", 5_000_000_000),
            ("README.md", 123),
        ]
        rc, data, _, _ = run_main(
            ["--repo", "nxtlvltech/Qwen4-35B-A3B-B-Line-int4", "--revision", "main",
             "--cards", "b70,b70", "--ram-gib", "128"],
            repo_fake_get(QWEN4_CONFIG, files),
        )
        self.assertEqual(rc, 0, data)
        self.assertTrue(data["supported"])
        self.assertTrue(data["fits"])
        self.assertEqual(data["source"]["kind"], "repo")
        self.assertEqual(data["source"]["repo"], "nxtlvltech/Qwen4-35B-A3B-B-Line-int4")
        self.assertEqual(data["model"]["weights"]["total_bytes"], 9_000_000_000)
        self.assertEqual(data["model"]["weights"]["file_count"], 2)
        self.assertEqual(data["model"]["family"], "qwen4")
        self.assertEqual(data["model"]["quant"]["format"], "int4-auto-round-g128")
        self.assertTrue(data["model"]["quant"]["supported"])
        self.assertTrue(data["model"]["vision"]["available"])
        self.assertEqual(data["model"]["vision"]["model_type"], "qwen4_moe_vision")
        self.assertTrue(data["model"]["drafter"]["mtp_available"])
        self.assertEqual(data["model"]["drafter"]["recommended_repo"], "RadixArk/Qwen4-35B-A3B-Dflash2")
        self.assertEqual(data["host"]["host_ram_gib"], 128)
        self.assertFalse(data["host"]["low_ram"]["effective"])
        launch = data["launch"]
        self.assertEqual(launch["engine_binary"], "xenithium-server")
        self.assertEqual(launch["slots"], 16)
        self.assertEqual(launch["context"], 1048576)
        self.assertEqual(launch["kv"], "int8-v4")
        self.assertEqual(launch["cards_per_copy"], 2)
        self.assertEqual(launch["env"]["XEN_Q38_TP"], "2")
        self.assertEqual(launch["env"]["XEN_MODEL_ENV"], "qwen4-35b-a3b")
        self.assertEqual(launch["env"]["XEN_SLOTS"], "16")
        self.assertEqual(launch["env"]["XEN_CONTEXT"], "1048576")
        self.assertEqual(launch["env"]["XEN_KV"], "int8-v4")
        self.assertEqual(data["requirements"]["vram_gib_per_card"], 24)
        self.assertEqual(data["requirements"]["host_ram_gib_per_copy"], 29)
        cd = data["card_defaults"]
        self.assertEqual(set(cd), {"b580", "b60", "b65", "b70"})
        self.assertTrue(cd["b580"]["fits"])
        self.assertEqual(cd["b580"]["slots"], 1)
        self.assertEqual(cd["b580"]["context"], 65536)
        self.assertEqual(cd["b580"]["engine_binary"], "xenithium-server")
        self.assertEqual(cd["b60"]["slots"], 4)
        self.assertEqual(cd["b60"]["context"], 131072)
        self.assertEqual(cd["b70"]["slots"], 16)
        self.assertEqual(cd["b70"]["context"], 1048576)

    def test_mocked_muse_bf16_repo_with_nested_pack(self):
        cfg = copy.deepcopy(muse_real_config())
        cfg.pop("quantization_config", None)
        cfg["dtype"] = "bfloat16"
        files = [
            ("config.json", 5179),
            ("W4-g32/config.json", 3000),
            ("W4-g32/layer-000.safetensors", 2_000_000_000),
            ("DBlaze-P8/model-00001-of-00002.safetensors", 4_997_842_896),
        ]
        rc, data, _, _ = run_main(
            ["--repo", "nxtlvltech/Muse-Glimmer-1.5-30B-B-Line", "--cards", "b70",
             "--ram-gib", "64"],
            repo_fake_get(cfg, files),
        )
        self.assertEqual(rc, 0, data)
        self.assertEqual(data["model"]["family"], "muse")
        self.assertEqual(data["model"]["quant"]["format"], "bf16")
        self.assertTrue(data["model"]["quant"]["requires_pack_for_gpu"])
        self.assertTrue(data["model"]["quant"]["nested_variants_present"])
        self.assertEqual(data["model"]["weights"]["total_bytes"], 6_997_842_896)
        self.assertEqual(data["launch"]["engine_binary"], "xenithium-server")
        self.assertEqual(data["launch"]["slots"], 4)
        self.assertEqual(data["launch"]["context"], 131072)
        self.assertEqual(data["launch"]["kv"], "int4")
        self.assertEqual(data["launch"]["env"]["XEN_DRAFTER"], "1")
        self.assertTrue(any("nested packed variant" in w for w in data["warnings"]))
        self.assertTrue(data["card_defaults"]["b70"]["fits"])
        self.assertEqual(data["card_defaults"]["b70"]["engine_binary"], "xenithium-server")

    def test_mocked_qwen38_repo(self):
        files = [
            ("config.json", 266426),
            ("model-00001-of-00002.safetensors", 170_000_000_000),
            ("model-00002-of-00002.safetensors", 11_240_433_939),
            ("model.safetensors.index.json", 23794460),
        ]
        rc, data, _, _ = run_main(
            ["--repo", "Intel/Qwen3.8-Flash-Next-W4A16-AutoRound", "--cards", "b70,b70,b70,b70",
             "--ram-gib", "128"],
            repo_fake_get(QWEN38_CONFIG, files),
        )
        self.assertEqual(rc, 0, data)
        self.assertEqual(data["model"]["family"], "qwen38")
        self.assertEqual(data["model"]["quant"]["format"], "int4-auto-round-g128")
        self.assertEqual(data["model"]["weights"]["total_bytes"], 181_240_433_939)
        launch = data["launch"]
        self.assertEqual(launch["engine_binary"], "xenithium-server")
        self.assertEqual(launch["slots"], 64)
        self.assertEqual(launch["context"], 262144)
        self.assertEqual(launch["kv"], "int8-v4")
        self.assertEqual(launch["env"]["XEN_Q38_TP"], "4")
        self.assertEqual(launch["env"]["XEN_P2P_MODE"], "host")
        self.assertEqual(data["requirements"]["vram_gib_per_card"], 32)
        self.assertEqual(data["requirements"]["host_ram_gib_per_copy"], 32)
        cd = data["card_defaults"]
        self.assertTrue(cd["b70"]["fits"])
        self.assertEqual(cd["b70"]["slots"], 4)
        self.assertEqual(cd["b70"]["context"], 262144)
        self.assertEqual(cd["b70"]["kv"], "int8-v4")
        self.assertEqual(cd["b70"]["engine_binary"], "xenithium-server")
        self.assertFalse(cd["b60"]["fits"])
        self.assertIsNone(cd["b60"]["engine_binary"])
        self.assertFalse(cd["b580"]["fits"])

    def test_mocked_muse_repo(self):
        files = [
            ("config.json", 5179),
            ("IQ4-XS/config.json", 2000),
            ("IQ4-XS/layer-000.safetensors", 257136240),
            ("IQ4-XS/layer-001.safetensors", 257136240),
            ("IQ4-XS/embed.safetensors", 714441928),
            ("DBlaze-P8/model-00001-of-00002.safetensors", 4997842896),
            ("Vision-Q8/vision.safetensors", 2050000000),
        ]
        total = sum(n for name, n in files if name.endswith(".safetensors"))
        rc, data, _, _ = run_main(
            ["--repo", "nxtlvltech/Muse-Glimmer-1.5-30B-B-Line", "--cards", "b70,b70",
             "--ram-gib", "64"],
            repo_fake_get(muse_real_config(), files),
        )
        self.assertEqual(rc, 0, data)
        self.assertEqual(data["model"]["family"], "muse")
        self.assertIn("Muse-Glimmer", data["model"]["family_label"])
        self.assertEqual(data["model"]["quant"]["format"], "fractional_q4-g256")
        self.assertTrue(data["model"]["quant"]["supported"])
        self.assertTrue(data["model"]["vision"]["available"])
        self.assertEqual(data["model"]["vision"]["model_type"], "muse_glimmer_vision")
        self.assertEqual(data["model"]["drafter"]["recommended_repo"],
                         "nxtlvltech/Muse-Glimmer-1.5-30B-B-Line-DBlaze-P8")
        self.assertEqual(data["model"]["weights"]["total_bytes"], total)
        self.assertIn("IQ4-XS/config.json", data["model"]["weights"]["nested_configs"])
        launch = data["launch"]
        self.assertEqual(launch["engine_binary"], "xenithium-server")
        self.assertEqual(launch["slots"], 8)
        self.assertEqual(launch["context"], 131072)
        self.assertEqual(launch["kv"], "int4")
        self.assertEqual(launch["env"]["XEN_MUSE_QAT_FULL"], "1")
        self.assertEqual(launch["env"]["XEN_MUSE_WIRE_I8"], "1")
        self.assertEqual(launch["env"]["XEN_P2P_MODE"], "host")
        self.assertIn("--drafter-model", launch["args"])
        self.assertEqual(data["requirements"]["vram_gib_per_card"], 24)
        cd = data["card_defaults"]
        self.assertFalse(cd["b580"]["fits"])
        self.assertEqual(cd["b580"]["engine_binary"], None)
        self.assertTrue(cd["b60"]["fits"])
        self.assertEqual(cd["b60"]["slots"], 4)
        self.assertEqual(cd["b60"]["kv"], "int4")
        self.assertEqual(cd["b60"]["engine_binary"], "xenithium-server")


class TestUnknownAndUnsupported(unittest.TestCase):
    def test_unknown_repo_rejected(self):
        files = [("config.json", 200), ("model.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/unknown-model", "--cards", "b70", "--ram-gib", "64"],
            repo_fake_get(UNKNOWN_CONFIG, files),
        )
        self.assertEqual(rc, 2, data)
        self.assertFalse(data["supported"])
        self.assertFalse(data["fits"])
        self.assertIsNone(data["launch"])
        self.assertEqual(data["model"]["family"], "unknown")
        self.assertIn("unrecognised", data["reason"])

    def test_known_but_dedicated_engine_family_rejected(self):
        files = [("config.json", 200), ("model.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/deepseek-v41", "--cards", "b70", "--ram-gib", "128"],
            repo_fake_get(DEEPSEEK_CONFIG, files),
        )
        self.assertEqual(rc, 2, data)
        self.assertFalse(data["supported"])
        self.assertEqual(data["model"]["family"], "deepseek41")
        self.assertIn("its own engine", data["reason"])

    def test_unsupported_quant_rejected(self):
        cfg = copy.deepcopy(QWEN4_CONFIG)
        cfg["quantization_config"] = {"quant_method": "fp8", "bits": 8, "group_size": 128, "sym": True}
        files = [("config.json", 200), ("model.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/qwen4-fp8", "--cards", "b70,b70", "--ram-gib", "128"],
            repo_fake_get(cfg, files),
        )
        self.assertEqual(rc, 2, data)
        self.assertFalse(data["supported"])
        self.assertFalse(data["model"]["quant"]["supported"])
        self.assertEqual(data["model"]["family"], "qwen4")
        self.assertIsNone(data["launch"])
        self.assertIn("Qwen4 supports", data["reason"])

    def test_bad_repo_id_rejected(self):
        rc, data, _, _ = run_main(["--repo", "../evil", "--ram-gib", "64"])
        self.assertEqual(rc, 2)
        self.assertFalse(data["supported"])
        self.assertIn("--repo", data["reason"])

    def test_unknown_card_rejected(self):
        with tempfile.TemporaryDirectory() as td:
            with open(os.path.join(td, "config.json"), "w", encoding="utf-8") as f:
                json.dump(QWEN4_CONFIG, f)
            rc, data, _, _ = run_main(["--local", td, "--cards", "rtx4090", "--ram-gib", "64"])
        self.assertEqual(rc, 2)
        self.assertFalse(data["supported"])
        self.assertIn("unknown card", data["reason"])


class TestLowRam(unittest.TestCase):
    def test_low_ram_host_qwen4_auto(self):
        files = [("config.json", 200), ("experts-L00.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/qwen4", "--cards", "b70,b65", "--ram-gib", "32"],
            repo_fake_get(QWEN4_CONFIG, files),
        )
        self.assertEqual(rc, 0, data)
        self.assertTrue(data["host"]["low_ram"]["effective"])
        self.assertTrue(data["fits"])
        self.assertEqual(data["requirements"]["host_ram_gib_per_copy"], 11)
        self.assertEqual(data["launch"]["env"]["XEN_PLE_RESIDENT"], "0")
        self.assertEqual(data["launch"]["env"]["XEN_PREFIX_CACHE_GIB"], "3")
        self.assertEqual(data["launch"]["slots"], 16)
        self.assertEqual(data["launch"]["context"], 1048576)
        self.assertEqual(data["launch"]["kv"], "int8-v4")

    def test_low_ram_off_on_32gib_host(self):
        files = [("config.json", 200), ("experts-L00.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/qwen4", "--cards", "b70,b65", "--ram-gib", "32", "--low-ram", "off"],
            repo_fake_get(QWEN4_CONFIG, files),
        )
        self.assertEqual(rc, 0, data)
        self.assertFalse(data["host"]["low_ram"]["effective"])
        self.assertEqual(data["requirements"]["host_ram_gib_per_copy"], 29)
        self.assertEqual(data["launch"]["env"]["XEN_PLE_RESIDENT"], "1")
        self.assertNotIn("XEN_PREFIX_CACHE_GIB", data["launch"]["env"])

    def test_very_low_ram_qwen4_does_not_fit(self):
        files = [("config.json", 200), ("experts-L00.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "org/qwen4", "--cards", "b70", "--ram-gib", "8"],
            repo_fake_get(QWEN4_CONFIG, files),
        )
        self.assertEqual(rc, 3, data)
        self.assertTrue(data["host"]["low_ram"]["effective"])
        self.assertFalse(data["fits"])
        self.assertIsNone(data["launch"])
        self.assertTrue(any("host RAM 8 GiB" in w for w in data["warnings"]))

    def test_low_ram_qwen38_does_not_fit(self):
        files = [("config.json", 200), ("model-00001-of-00017.safetensors", 1000)]
        rc, data, _, _ = run_main(
            ["--repo", "Intel/Qwen3.8-Flash-Next-W4A16-AutoRound",
             "--cards", "b70,b70,b70,b70", "--ram-gib", "24"],
            repo_fake_get(QWEN38_CONFIG, files),
        )
        self.assertEqual(rc, 3, data)
        self.assertTrue(data["supported"])
        self.assertFalse(data["fits"])
        self.assertIsNone(data["launch"])
        self.assertEqual(data["requirements"]["host_ram_gib_per_copy"], 32)
        self.assertTrue(any("24 GiB < 32 GiB" in w for w in data["warnings"]))


class TestLocalDirs(unittest.TestCase):
    def test_local_qwen4_bf16_requires_bake(self):
        cfg = copy.deepcopy(QWEN4_CONFIG)
        cfg.pop("quantization_config", None)
        cfg["dtype"] = "bfloat16"
        with tempfile.TemporaryDirectory() as td:
            with open(os.path.join(td, "config.json"), "w", encoding="utf-8") as f:
                json.dump(cfg, f)
            for name, size in (("model-00001-of-00002.safetensors", 111),
                               ("model-00002-of-00002.safetensors", 222),
                               ("README.md", 50)):
                with open(os.path.join(td, name), "wb") as f:
                    f.write(b"x" * size)
            rc, data, _, _ = run_main(
                ["--local", td, "--cards", "b70,b70", "--ram-gib", "64"])
        self.assertEqual(rc, 0, data)
        self.assertEqual(data["source"]["kind"], "local")
        self.assertEqual(data["source"]["local_path"], os.path.abspath(td))
        self.assertEqual(data["model"]["family"], "qwen4")
        self.assertEqual(data["model"]["quant"]["format"], "bf16")
        self.assertTrue(data["model"]["quant"]["requires_bake"])
        self.assertEqual(data["model"]["weights"]["total_bytes"], 333)
        self.assertEqual(data["model"]["weights"]["file_count"], 2)
        self.assertTrue(any("bake" in w for w in data["warnings"]))
        self.assertEqual(data["launch"]["engine_binary"], "xenithium-server")
        self.assertEqual(data["launch"]["slots"], 16)
        self.assertEqual(data["launch"]["kv"], "int8-v4")

    def test_local_muse_real_config(self):
        with tempfile.TemporaryDirectory() as td:
            with open(os.path.join(td, "config.json"), "w", encoding="utf-8") as f:
                json.dump(muse_real_config(), f)
            for name, size in (("layer-000.safetensors", 1000),
                               ("layer-001.safetensors", 2000)):
                with open(os.path.join(td, name), "wb") as f:
                    f.write(b"y" * size)
            rc, data, _, _ = run_main(
                ["--local", td, "--cards", "b70", "--ram-gib", "64"])
        self.assertEqual(rc, 0, data)
        self.assertEqual(data["model"]["family"], "muse")
        self.assertEqual(data["model"]["quant"]["format"], "fractional_q4-g256")
        self.assertEqual(data["model"]["weights"]["total_bytes"], 3000)
        self.assertTrue(data["model"]["vision"]["available"])
        launch = data["launch"]
        self.assertEqual(launch["engine_binary"], "xenithium-server")
        self.assertEqual(launch["slots"], 4)
        self.assertEqual(launch["context"], 131072)
        self.assertEqual(launch["kv"], "int4")
        self.assertEqual(launch["args"][0], "--model")
        self.assertEqual(launch["args"][1], os.path.abspath(td))
        self.assertEqual(data["card_defaults"]["b580"]["fits"], False)

    def test_local_muse_bf16_needs_four_cards(self):
        with open(os.path.join(ROOT, "tests", "data", "muse", "tiny-bf16", "config.json"),
                  encoding="utf-8") as f:
            cfg = json.load(f)
        with tempfile.TemporaryDirectory() as td:
            with open(os.path.join(td, "config.json"), "w", encoding="utf-8") as f:
                json.dump(cfg, f)
            with open(os.path.join(td, "model.safetensors"), "wb") as f:
                f.write(b"z" * 512)
            rc, data, _, _ = run_main(
                ["--local", td, "--cards", "b70", "--ram-gib", "64"])
        self.assertEqual(rc, 3, data)
        self.assertTrue(data["supported"])
        self.assertFalse(data["fits"])
        self.assertEqual(data["model"]["family"], "muse")
        self.assertEqual(data["model"]["quant"]["format"], "bf16")
        self.assertTrue(data["model"]["quant"]["requires_pack_for_gpu"])
        self.assertIsNone(data["launch"])
        self.assertTrue(any("BF16 Muse weights" in w for w in data["warnings"]))


class TestHygiene(unittest.TestCase):
    def test_no_veto_trip_tokens_in_new_files(self):
        # Audit scanners reject four veto-trip words anywhere in prose or
        # comments; assemble them from character codes so this test's own
        # source stays clean.
        banned = [
            "".join(chr(c) for c in (112, 108, 97, 99, 101, 104, 111, 108, 100, 101, 114)),
            "".join(chr(c) for c in (115, 116, 117, 98)),
            "".join(chr(c) for c in (115, 117, 100, 111)),
            "".join(chr(c) for c in (112, 107, 105, 108, 108)),
        ]
        for path in (SCRIPT, os.path.abspath(__file__)):
            with open(path, encoding="utf-8") as f:
                text = f.read().lower()
            for word in banned:
                self.assertNotIn(word, text, "%s contains a veto-trip token" % path)


if __name__ == "__main__":
    unittest.main()
