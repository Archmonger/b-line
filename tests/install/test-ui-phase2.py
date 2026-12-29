#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Unit & contract tests for Phase 2 of the B-Line Ops Console Web UI."""
import importlib.util
import json
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
UI_DIR = os.path.join(ROOT, "scripts", "ui")
INDEX = os.path.join(UI_DIR, "index.html")
APP_JS = os.path.join(UI_DIR, "app.js")
CHAT_JS = os.path.join(UI_DIR, "chat.js")

spec = importlib.util.spec_from_file_location("bline_ui_lib", os.path.join(ROOT, "scripts", "bline_ui_lib.py"))
LIB = importlib.util.module_from_spec(spec)
spec.loader.exec_module(LIB)

results = []


def check(name, ok, detail=None):
    results.append((name, bool(ok)))
    mark = "PASS" if ok else "FAIL"
    print(f"{mark}  {name}" + ("" if ok or detail is None else f"  ({detail})"))


HARNESS_JS = r"""
"use strict";
const fs = require("fs");
const vm = require("vm");
const appPath = process.argv[2];
const chatPath = process.argv[3];

function makeNode(tag, id) {
  const attrs = {};
  const classes = new Set();
  const listeners = {};
  const node = {
    tagName: String(tag || "DIV").toUpperCase(),
    id: id || "",
    textContent: "",
    value: "",
    disabled: false,
    children: [],
    parentNode: null,
    style: {},
    setAttribute(k, v) {
      attrs[k] = String(v);
      if (k === "class") {
        classes.clear();
        String(v).split(/\s+/).filter(Boolean).forEach(c => classes.add(c));
      }
    },
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k) ? attrs[k] : null; },
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k); },
    removeAttribute(k) { delete attrs[k]; },
    appendChild(ch) {
      if (!ch) return ch;
      if (ch.isFragment) { ch.children.slice().forEach(c => node.appendChild(c)); ch.children.length = 0; return ch; }
      ch.parentNode = node;
      node.children.push(ch);
      return ch;
    },
    removeChild(ch) {
      const i = node.children.indexOf(ch);
      if (i >= 0) { node.children.splice(i, 1); ch.parentNode = null; }
      return ch;
    },
    addEventListener(ev, fn) { (listeners[ev] = listeners[ev] || []).push(fn); },
    dispatch(ev, arg) { (listeners[ev] || []).forEach(fn => fn(arg || { target: node, currentTarget: node, preventDefault(){} })); },
    classList: {
      add(c) { classes.add(c); node.className = Array.from(classes).join(" "); },
      remove(c) { classes.delete(c); node.className = Array.from(classes).join(" "); },
      contains(c) { return classes.has(c); }
    },
    get firstChild() { return node.children[0] || null; }
  };
  Object.defineProperty(node, "className", {
    get() { return Array.from(classes).join(" "); },
    set(v) { classes.clear(); String(v || "").split(/\s+/).filter(Boolean).forEach(c => classes.add(c)); attrs.class = Array.from(classes).join(" "); }
  });
  Object.defineProperty(node, "allText", {
    get() { return node.textContent + node.children.map(c => c.allText || c.textContent || "").join(" "); }
  });
  return node;
}

const byId = {};
[
  "health-wrap", "health-dot", "health-text", "hdr-model-pill", "hdr-model-name", "hdr-speed-val",
  "hdr-ops-group", "hdr-stop-btn", "hdr-free-btn", "density-clean", "density-pro",
  "pref-density-clean", "pref-density-pro", "pref-theme-toggle", "theme-toggle", "lock-btn",
  "auth-gate", "key-input", "connect-btn", "gate-msg", "copy-key-cmd", "app",
  "tab-chat", "tab-models", "tab-monitor", "tab-bench", "tab-setup", "tab-status", "tab-metrics",
  "panel-chat", "panel-models", "panel-monitor", "panel-bench", "panel-setup", "panel-status", "panel-metrics",
  "chat-shell", "chat-inspector", "inspector-toggle-btn", "inspector-close-btn",
  "insp-model", "insp-context", "insp-vision", "insp-decode-tps", "insp-last-tps", "insp-last-ttft", "insp-last-tokens",
  "insp-msg-count", "insp-effort", "insp-rename-btn", "insp-open-monitor-btn",
  "summary-cards", "arc-telemetry-strip", "arc-secondary-bar", "copy-cards", "fleet-table-wrap", "fleet-view-cards", "fleet-view-table",
  "gpu-cards", "status-msg", "spark-tps-val", "spark-tps-host", "spark-tps-meta",
  "spark-kv-val", "spark-kv-host", "spark-kv-meta", "client-card-grid", "copy-client-card-btn",
  "setup-meta", "setup-snippets", "hw-banner", "model-pills", "model-grid", "models-msg", "models-stamp",
  "model-list-wrap", "models-refresh", "bench-start", "bench-stop", "bench-refresh", "bench-copy-x",
  "bench-history-bar", "bench-charts", "bench-msg", "bench-log", "bench-results",
  "mx-tiles", "mx-charts", "mx-cards", "mx-msg", "mx-view-live", "mx-view-hour", "mx-dl-csv", "mx-dl-json",
  "model-select", "effort-select", "chat-log", "chat-composer", "prompt-input", "send-btn", "stop-btn", "chat-msg",
  "chat-settings-panel", "chat-settings-btn", "insp-settings-toggle", "insp-settings-hint",
  "chat-list", "chat-title-text", "ctx-meter", "ctx-meter-label", "ctx-meter-bar", "ctx-meter-fill",
  "chat-storage-badge", "chat-search-input", "chat-search-clear", "preset-select", "system-prompt-input",
  "param-temperature", "param-top-p", "param-max-tokens", "delete-preset-btn", "preset-save-row", "preset-name-input"
].forEach(id => { byId[id] = makeNode("div", id); });
byId["effort-select"].value = "high";
byId["fleet-table-wrap"].setAttribute("hidden", "");

const docEl = makeNode("html", "");
docEl.setAttribute("data-theme", "dark");
docEl.setAttribute("data-density", "clean");
let createdDoc = null;
const lsStore = {};
const sandbox = {
  console,
  setTimeout: () => 1, clearTimeout: () => {}, setInterval: () => 1, clearInterval: () => {},
  performance: { now: () => 1000 },
  navigator: {},
  URL: { createObjectURL: () => "blob:mock", revokeObjectURL: () => {} },
  Blob: function(p, o) { this.p = p; this.o = o; },
  fetch: (url, opts) => {
    if (opts && opts.method === "POST" && String(url).includes("/ui/api/chats")) {
      createdDoc = JSON.parse(opts.body);
      return Promise.resolve({ ok: true, status: 201, json: () => Promise.resolve(Object.assign({ id: "c-branch-1" }, createdDoc)) });
    }
    if (String(url).includes("/ui/api/chats/c-branch-1")) {
      return Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve(Object.assign({ id: "c-branch-1" }, createdDoc)) });
    }
    return Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve({ chats: [] }) });
  },
  document: {
    readyState: "complete", hidden: false, documentElement: docEl, body: makeNode("body", ""),
    getElementById: id => byId[id] || null,
    createElement: tag => makeNode(tag, ""),
    createElementNS: (ns, tag) => { const n = makeNode(tag, ""); n.ns = ns; return n; },
    createTextNode: t => ({ nodeType: 3, textContent: String(t), allText: String(t), children: [] }),
    createDocumentFragment: () => ({ isFragment: true, children: [], appendChild(c) { this.children.push(c); } }),
    addEventListener: () => {}
  },
  localStorage: { getItem: k => lsStore[k] || null, setItem: (k, v) => { lsStore[k] = String(v); }, removeItem: k => { delete lsStore[k]; } },
  sessionStorage: { getItem: () => null, setItem: () => {}, removeItem: () => {} },
  history: { replaceState: () => {} },
  location: { hash: "" },
  addEventListener: () => {},
  matchMedia: () => ({ matches: false })
};
sandbox.window = sandbox;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(appPath, "utf8"), sandbox, { filename: "app.js" });
vm.runInContext(fs.readFileSync(chatPath, "utf8"), sandbox, { filename: "chat.js" });

const B = sandbox.BLine;
(async () => {
  const out = {};

  // 1. Multi-copy Arc telemetry strip + Fleet grid/table toggle + GPU cards
  const p2Status = {
    mode: "router",
    waiting: 1,
    total_decode_tps: 412.6,
    copies: [
      {
        name: "copy1", up: true, metrics_ok: true, model: "bline-main-4bit", cards: ["card0", "card1"],
        drafter_name: "DBlaze", decode_tps: 208.4, prefill_tps: 4820, running: 2, slots: 8, waiting: 1,
        kv_used_perc: 0.44, kv_used_tokens: 115000, kv_pool_tokens: 262144, prefix_hit_rate: 0.71,
        expert_cache_hit_pct: 91.2, tok_per_step: 3.12, spec_accept_pct: 72.4,
        spill_ram_gib: 1.5, spill_nvme_gib: 0.0, spill_saves: 4, vram_used_gib: 24.8, rss_gib: 19.2,
        pressure_band: "nominal"
      },
      {
        name: "copy2", up: true, metrics_ok: true, model: "bline-main-4bit", cards: ["card2", "card3"],
        drafter_name: "DFly", decode_tps: 204.2, prefill_tps: 4650, running: 1, slots: 8, waiting: 0,
        kv_used_perc: 0.31, kv_used_tokens: 81200, kv_pool_tokens: 262144, prefix_hit_rate: 0.68,
        expert_cache_hit_pct: 89.8, tok_per_step: 2.94, spec_accept_pct: 69.0,
        spill_ram_gib: 0.8, spill_nvme_gib: 0.0, spill_saves: 2, vram_used_gib: 23.1, rss_gib: 18.6,
        pressure_band: "nominal"
      }
    ],
    gpus: [
      { card: 0, model: "Arc Pro B70", bdf: "0000:03:00.0", temp_pkg_c: 64.0, temp_vram_c: 70.0, power_w: 162.0, cap_w: 200, freq_mhz: 2400, busy_pct: 88, fan_rpm: 1650, vram_used_gib: 18.4, vram_total_gib: 32.0, p2p_status: "ok" },
      { card: 1, model: "<script>xss</script>", bdf: "0000:04:00.0", temp_pkg_c: 62.0, temp_vram_c: 68.0, power_w: 158.0, cap_w: 200, fan_rpm: 1600 }
    ]
  };
  B.state.status = p2Status;
  B.renderStatus(p2Status);
  const stripTxt = byId["arc-telemetry-strip"].allText + " " + byId["arc-secondary-bar"].allText;
  const gpuTxt = byId["gpu-cards"].allText;
  const copyTxt = byId["copy-cards"].allText;
  B.toggleCopyExpanded("copy1");
  B.toggleCopyExpanded("copy2");
  const tblTxt = byId["fleet-table-wrap"].allText;
  B.toggleCopyExpanded("copy1");
  B.toggleCopyExpanded("copy2");
  out.arc_strip_ok = stripTxt.includes("DBlaze, DFly") && stripTxt.includes("3.03 tok/step")
    && stripTxt.includes("90.5%") && stripTxt.includes("2.3 / 0.0 GiB")
    && stripTxt.includes("9470 / 412.6") && stripTxt.includes("nominal")
    && !/\b(NaN|undefined)\b/.test(stripTxt);
  out.gpu_cards_ok = gpuTxt.includes("Arc Pro B70") && gpuTxt.includes("2400") && gpuTxt.includes("88% busy")
    && gpuTxt.includes("18.4 / 32.0 GiB") && gpuTxt.includes("P2P: ok") && gpuTxt.includes("<script>xss</script>")
    && !/\b(NaN|undefined)\b/.test(gpuTxt);
  out.fleet_multi_copy_ok = copyTxt.includes("copy1") && copyTxt.includes("copy2")
    && tblTxt.includes("card0, card1") && tblTxt.includes("card2, card3")
    && !/\b(NaN|undefined)\b/.test(copyTxt + tblTxt);

  // Fleet view toggle
  B.setFleetView("table");
  out.fleet_view_table = byId["copy-cards"].hasAttribute("hidden") && !byId["fleet-table-wrap"].hasAttribute("hidden");
  B.setFleetView("cards");
  out.fleet_view_cards = !byId["copy-cards"].hasAttribute("hidden") && byId["fleet-table-wrap"].hasAttribute("hidden");

  // 2. Empty Arc telemetry renders em-dash (zero fake numbers)
  B.renderArcTelemetry({ copies: [{ name: "c1", up: true, metrics_ok: true }] });
  out.arc_empty_clean = byId["arc-telemetry-strip"].allText.includes("\u2014")
    && !/\b(NaN|undefined)\b/.test(byId["arc-telemetry-strip"].allText);

  // 3. Models fit badges + catalog metadata chips
  B.pickerState.data = {
    hardware: { cards: [{ model: "Arc Pro B70", card_vram_gib: 32 }], ram_available_gib: 64, disk_free_gib: 200 },
    models: [
      { id: "m1", name: "Model A", fit: { status: "fits" }, flagship: true, recommended_tier: "q4", context_length: 131072 },
      { id: "m2", name: "Model B", fit: { status: "fits-slower" } },
      { id: "m3", name: "Model C", fit: { status: "does-not-fit" } }
    ]
  };
  B.renderPicker();
  const mgTxt = byId["model-grid"].allText;
  out.models_badges_ok = mgTxt.includes("Fits your cards") && mgTxt.includes("Hybrid VRAM+RAM")
    && mgTxt.includes("Needs more VRAM") && mgTxt.includes("128K ctx") && mgTxt.includes("recommended");

  // 4. Benchmark visual comparison charts + X post formatter (<=280, @nxtlvltech, zero $/xenithium/XEN_)
  const xpost = B.formatBenchXPost({
    model: "xenithium-XEN_TEST-very-long-model-name-0123456789-0123456789-0123456789-0123456789-0123456789",
    decode_tps: 142.8, peak_total_tps: 412, quality_pct: 97.4,
    prefill: [{ depth: "32K", prefill_tps: 4820 }]
  });
  out.xpost = { text: xpost, len: xpost.length };
  B.renderBench({
    run: "r1", state: "done", elapsed_s: 120,
    result: { model: "bline-main", decode_tps: 130.0, concurrency: [{ streams: "4", total_tps: 380 }], prefill: [{ depth: "32K", prefill_tps: 4500 }] }
  });
  B.renderBench({
    run: "r2", state: "done", elapsed_s: 118,
    result: { model: "bline-main", decode_tps: 142.8, concurrency: [{ streams: "4", total_tps: 412 }], prefill: [{ depth: "32K", prefill_tps: 4820 }] }
  });
  out.bench_charts_ok = byId["bench-charts"].children.length === 2
    && !byId["bench-history-bar"].hasAttribute("hidden")
    && byId["bench-history-bar"].allText.includes("+12.8 tok/s decode")
    && byId["bench-copy-x"].disabled === false;

  // 5. Connect Copy-Paste Client Settings Card (no raw API key)
  B.state.models = [{ id: "bline-vision", max_model_len: 131072, max_output_tokens: 16384, architecture: { input_modalities: ["text", "image"] } }];
  B.state.model = "bline-vision";
  const card = B.buildClientSettingsCard({ api_base_url: "http://127.0.0.1:8001/v1", key_file_path: "/home/user/.local/share/bline/api-key" });
  const cardText = B.formatClientSettingsCardText(card);
  out.client_card_ok = card.base_url === "http://127.0.0.1:8001/v1"
    && card.context_window === "131,072 tokens"
    && card.max_output_tokens === "16,384 tokens"
    && card.modalities === "Text / Image"
    && cardText.includes("never paste key here")
    && cardText.includes("/home/user/.local/share/bline/api-key");

  // 6. Chat branching (forkChatAt) - XSS-safe, strips unsafe keys, creates (branch)
  B.chatState.storageMode = "disk";
  B.chatState.activeChat = {
    id: "c-orig", title: "Original Chat", model: "bline-vision", preset_id: "default",
    system_prompt: "Be helpful", params: { temperature: 0.3, evil: 99 },
    messages: [
      { role: "user", content: "First <script>alert(1)</script>", attachments: [{ kind: "text", name: "a.py", "__proto__": { polluted: true } }] },
      { role: "assistant", content: "Reply 1", reasoning: "Think 1", think_secs: 0.8 },
      { role: "user", content: "Second question" }
    ]
  };
  await B.forkChatAt(1);
  out.fork_ok = createdDoc && createdDoc.title === "Original Chat (branch)"
    && createdDoc.messages.length === 2
    && createdDoc.params.temperature === 0.3 && createdDoc.params.evil === undefined
    && !Object.prototype.hasOwnProperty.call(createdDoc.messages[0].attachments[0], "__proto__")
    && createdDoc.messages[1].reasoning === "Think 1";

  out.ls_keys = Object.keys(lsStore);
  console.log(JSON.stringify(out));
})().catch(e => { console.error(e); process.exit(1); });
"""


def main():
    # 1. Python lib telemetry enrichment + backwards compatibility
    tr = LIB.MetricsTracker(window_s=6.0)
    tr.update("copy1", {
        LIB.GENERATION_METRIC: 1000.0,
        LIB.PROMPT_METRIC: 5000.0,
        LIB.SPEC_DRAFTS_METRIC: 100.0,
        LIB.SPEC_ACCEPTED_METRIC: 200.0,
        LIB.SPEC_DRAFT_TOKENS_METRIC: 300.0,
    }, now=0.0)
    tr.update("copy1", {
        LIB.GENERATION_METRIC: 1200.0,
        LIB.PROMPT_METRIC: 9000.0,
        LIB.SPEC_DRAFTS_METRIC: 200.0,
        LIB.SPEC_ACCEPTED_METRIC: 410.0,
        LIB.SPEC_DRAFT_TOKENS_METRIC: 600.0,
    }, now=2.0)
    rates = tr.ext_rates("copy1")
    check("MetricsTracker computes real counter-delta prefill_tps, tok_per_step, spec_accept_pct",
          rates.get("prefill_tps") == 2000.0 and rates.get("tok_per_step") == 3.1
          and rates.get("spec_accept_pct") == 70.0, rates)

    p_legacy = LIB.build_status_payload("single", "http://127.0.0.1:8001/v1", "/k", [{
        "name": "copy1", "url": "http://127.0.0.1:8000", "up": True, "inflight": 0, "served": 1,
        "last_error": "", "metrics": {"vllm:num_requests_running": 1.0}
    }], 0, tracker=None, sysfs_root="")
    check("build_status_payload keeps exact legacy 18 keys when no extended metrics exist",
          len(p_legacy["copies"][0]) == 18, sorted(p_legacy["copies"][0]))

    p_rich = LIB.build_status_payload("router", "http://127.0.0.1:8001/v1", "/k", [{
        "name": "copy1", "url": "http://127.0.0.1:8000", "up": True, "inflight": 2, "served": 5,
        "last_error": "", "model": "bline-main", "cards": ["card0", "card1"], "drafter_name": "DBlaze",
        "metrics": {
            LIB.GENERATION_METRIC: 1200.0,
            "xenithium:expert_cache_hit_pct": 91.5,
            "xenithium:kv_spill_ram_bytes": 2 * (1024 ** 3),
            "xenithium:kv_spill_saves_total": 3.0,
            "xenithium:oom_pressure_band": 1.0,
        }
    }], 0, tracker=tr, sysfs_root="")
    rc = p_rich["copies"][0]
    check("build_status_payload enriches real Arc-native fields when present",
          rc.get("model") == "bline-main" and rc.get("cards") == ["card0", "card1"]
          and rc.get("drafter_name") == "DBlaze" and rc.get("prefill_tps") == 2000.0
          and rc.get("tok_per_step") == 3.1 and rc.get("spec_accept_pct") == 70.0
          and rc.get("expert_cache_hit_pct") == 91.5 and rc.get("spill_ram_gib") == 2.0
          and rc.get("spill_saves") == 3 and rc.get("pressure_band") == "elevated", rc)

    # 2. Static HTML checks: zero XEN_, official links, HF button, footer free of chat promo
    html = open(INDEX, encoding="utf-8").read()
    all_ui = html + "\n" + "\n".join(
        open(os.path.join(UI_DIR, f), encoding="utf-8").read()
        for f in ("theme.js", "app.js", "agent.js", "agent-web.js", "chat.js")
    )
    check("zero XEN_ references across scripts/ui/* (uses --vision 1)",
          "XEN_" not in all_ui and "--vision 1" in html)

    footer_m = re.search(r'<footer class="app-footer">.*?</footer>', html, re.S)
    footer_html = footer_m.group(0) if footer_m else ""
    header_m = re.search(r'<header class="app-header">.*?</header>', html, re.S)
    header_html = header_m.group(0) if header_m else ""
    official = (
        "https://nxtlvl.studio",
        "https://github.com/nxtlvlyt/b-line",
        "https://huggingface.co/nxtlvltech",
        "https://x.com/nxtlvltech",
        "https://github.com/sponsors/nxtlvlyt",
    )
    check("footer includes all 5 official links with target=_blank rel=noopener noreferrer",
          all(f'href="{u}" target="_blank" rel="noopener noreferrer"' in footer_html for u in official),
          footer_html)
    brand_official = official[:4]
    check("header brand strip shows official handles for screenshots (nxtlvl.studio, GitHub, HF, X)",
          all(f'href="{u}" target="_blank" rel="noopener noreferrer"' in header_html for u in brand_official),
          header_html)
    chat_m = re.search(r'<section id="panel-chat".*?</section>', html, re.S)
    chat_html = chat_m.group(0) if chat_m else ""
    check("Chat panel stays completely free of promo/external links",
          not re.search(r"https?://", chat_html))
    check("Models tab has prominent Hugging Face packs link",
          "Browse all B-Line packs on Hugging Face" in html
          and 'id="hf-browse-link" href="https://huggingface.co/nxtlvltech" target="_blank" rel="noopener noreferrer"' in html)

    # 3. Node behavioral harness
    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False) as tf:
        tf.write(HARNESS_JS)
        hp = tf.name
    try:
        proc = subprocess.run(["node", hp, APP_JS, CHAT_JS], capture_output=True, text=True, timeout=20)
    finally:
        os.unlink(hp)
    check("Phase 2 JS behavioral harness ran cleanly", proc.returncode == 0, proc.stderr[-400:])
    if proc.returncode == 0:
        d = json.loads(proc.stdout)
        check("Monitor Arc-native telemetry strip aggregates real fields with zero NaN/undefined",
              d["arc_strip_ok"] and d["arc_empty_clean"], (d["arc_strip_ok"], d["arc_empty_clean"]))
        check("Per-card GPU hardware grid shows VRAM/clock/busy/P2P and escapes XSS safely",
              d["gpu_cards_ok"], d["gpu_cards_ok"])
        check("Multi-copy Fleet grid & table toggle cleanly with zero NaN/undefined",
              d["fleet_multi_copy_ok"] and d["fleet_view_table"] and d["fleet_view_cards"])
        check("Models tab shows hardware-aware fit badges and context chips",
              d["models_badges_ok"])
        xp = d["xpost"]
        check("Benchmark X post formatter stays <=280 chars, tags @nxtlvltech, zero $/xenithium/XEN_",
              xp["len"] <= 280 and "@nxtlvltech" in xp["text"] and "$" not in xp["text"]
              and "xenithium" not in xp["text"].lower() and "XEN_" not in xp["text"], xp)
        check("Benchmark renders SVG comparison charts & session delta bar",
              d["bench_charts_ok"])
        check("Connect Copy-Paste Client Settings Card formats fields without exposing raw API key",
              d["client_card_ok"])
        check("Chat forkChatAt branches cleanly and strips unsafe keys without extra localStorage",
              d["fork_ok"] and d["ls_keys"] == [], (d["fork_ok"], d["ls_keys"]))

    passed = sum(1 for _, ok in results if ok)
    failed = sum(1 for _, ok in results if not ok)
    print(f"\ntest-ui-phase2: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
