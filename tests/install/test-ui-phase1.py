#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Focused unit & contract tests for Phase 1 of the B-Line Ops Console Web UI."""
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

results = []


def check(name, ok, detail=None):
    results.append((name, bool(ok)))
    mark = "PASS" if ok else "FAIL"
    print(f"{mark}  {name}" + ("" if ok or detail is None else f"  ({detail})"))


HARNESS_JS = r"""
"use strict";
const fs = require("fs");
const vm = require("vm");
const assert = require("assert");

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
    checked: false,
    children: [],
    parentNode: null,
    style: {},
    clientWidth: 480,
    offsetWidth: 160,
    setAttribute(k, v) {
      attrs[k] = String(v);
      if (k === "class") {
        classes.clear();
        String(v).split(/\s+/).filter(Boolean).forEach(c => classes.add(c));
      }
      if (k === "id") { node.id = String(v); }
    },
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k) ? attrs[k] : null; },
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k); },
    removeAttribute(k) { delete attrs[k]; },
    appendChild(ch) {
      if (!ch) return ch;
      if (ch.isFragment) {
        ch.children.slice().forEach(c => node.appendChild(c));
        ch.children.length = 0;
        return ch;
      }
      ch.parentNode = node;
      node.children.push(ch);
      return ch;
    },
    removeChild(ch) {
      const idx = node.children.indexOf(ch);
      if (idx >= 0) { node.children.splice(idx, 1); ch.parentNode = null; }
      return ch;
    },
    insertBefore(ch, ref) {
      const idx = node.children.indexOf(ref);
      if (idx >= 0) { node.children.splice(idx, 0, ch); } else { node.children.push(ch); }
      ch.parentNode = node;
      return ch;
    },
    addEventListener(ev, fn) { (listeners[ev] = listeners[ev] || []).push(fn); },
    dispatch(ev, arg) { (listeners[ev] || []).forEach(fn => fn(arg || { target: node, currentTarget: node, preventDefault(){} })); },
    focus() {},
    select() {},
    click() { node.dispatch("click"); },
    getBoundingClientRect() { return { left: 0, top: 0, width: 480, height: 180 }; },
    classList: {
      add(c) { classes.add(c); node.className = Array.from(classes).join(" "); },
      remove(c) { classes.delete(c); node.className = Array.from(classes).join(" "); },
      contains(c) { return classes.has(c); }
    },
    get firstChild() { return node.children[0] || null; },
    get nextSibling() {
      if (!node.parentNode) return null;
      const i = node.parentNode.children.indexOf(node);
      return i >= 0 ? (node.parentNode.children[i + 1] || null) : null;
    }
  };
  Object.defineProperty(node, "className", {
    get() { return Array.from(classes).join(" "); },
    set(v) {
      classes.clear();
      String(v || "").split(/\s+/).filter(Boolean).forEach(c => classes.add(c));
      attrs.class = Array.from(classes).join(" ");
    }
  });
  Object.defineProperty(node, "allText", {
    get() { return node.textContent + node.children.map(c => c.allText || c.textContent || "").join(" "); }
  });
  return node;
}

const byId = {};
const IDS = [
  "health-wrap", "health-dot", "health-text", "hdr-model-pill", "hdr-model-name", "hdr-speed-val",
  "hdr-ops-group", "hdr-stop-btn", "hdr-free-btn", "density-clean", "density-pro",
  "pref-density-clean", "pref-density-pro", "pref-theme-toggle", "theme-toggle", "lock-btn",
  "auth-gate", "key-input", "connect-btn", "gate-msg", "copy-key-cmd", "app",
  "tab-chat", "tab-models", "tab-monitor", "tab-bench", "tab-setup", "tab-status", "tab-metrics",
  "panel-chat", "panel-models", "panel-monitor", "panel-bench", "panel-setup", "panel-status", "panel-metrics",
  "chat-shell", "chat-inspector", "inspector-toggle-btn", "inspector-close-btn",
  "insp-model", "insp-context", "insp-vision", "insp-decode-tps", "insp-last-tps", "insp-last-ttft", "insp-last-tokens",
  "insp-rename-btn", "insp-open-monitor-btn", "chat-settings-panel", "chat-settings-btn", "insp-settings-toggle", "insp-settings-hint",
  "summary-cards", "copy-cards", "fleet-table-wrap", "gpu-cards", "status-msg",
  "spark-tps-val", "spark-tps-host", "spark-tps-meta", "spark-kv-val", "spark-kv-host", "spark-kv-meta",
  "setup-meta", "setup-snippets", "hw-banner", "model-pills", "model-grid", "models-msg", "models-stamp",
  "model-list-wrap", "models-refresh", "bench-start", "bench-stop", "bench-refresh", "bench-msg", "bench-log",
  "bench-results", "mx-tiles", "mx-charts", "mx-cards", "mx-msg", "mx-view-live", "mx-view-hour",
  "mx-dl-csv", "mx-dl-json", "model-select", "effort-select", "chat-log", "chat-composer", "prompt-input",
  "send-btn", "stop-btn", "chat-msg"
];
IDS.forEach(id => { byId[id] = makeNode("div", id); });
["panel-models", "panel-monitor", "panel-bench", "panel-setup", "panel-metrics", "chat-inspector", "app", "lock-btn"].forEach(id => {
  byId[id].setAttribute("hidden", "");
});

const docEl = makeNode("html", "");
docEl.setAttribute("data-theme", "dark");
docEl.setAttribute("data-density", "clean");
const lsStore = {};
const ssStore = {};
const docListeners = {};
const winListeners = {};
let lastHash = "";

const sandbox = {
  console,
  setTimeout: () => 1,
  clearTimeout: () => {},
  setInterval: () => 1,
  clearInterval: () => {},
  fetch: () => Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve({}) }),
  performance: { now: () => 1000 },
  navigator: {},
  URL: { createObjectURL: () => "blob:mock", revokeObjectURL: () => {} },
  Blob: function(parts, opts) { this.parts = parts; this.opts = opts; },
  document: {
    readyState: "complete",
    hidden: false,
    documentElement: docEl,
    body: makeNode("body", ""),
    getElementById: (id) => byId[id] || null,
    createElement: (tag) => makeNode(tag, ""),
    createElementNS: (ns, tag) => { const n = makeNode(tag, ""); n.ns = ns; return n; },
    createTextNode: (t) => ({ nodeType: 3, textContent: String(t), allText: String(t), children: [] }),
    createDocumentFragment: () => ({ isFragment: true, children: [], appendChild(c) { this.children.push(c); } }),
    addEventListener: (ev, fn) => { (docListeners[ev] = docListeners[ev] || []).push(fn); }
  },
  localStorage: {
    getItem: (k) => Object.prototype.hasOwnProperty.call(lsStore, k) ? lsStore[k] : null,
    setItem: (k, v) => { lsStore[k] = String(v); },
    removeItem: (k) => { delete lsStore[k]; }
  },
  sessionStorage: {
    getItem: (k) => Object.prototype.hasOwnProperty.call(ssStore, k) ? ssStore[k] : null,
    setItem: (k, v) => { ssStore[k] = String(v); },
    removeItem: (k) => { delete ssStore[k]; }
  },
  history: {
    replaceState: (_s, _t, url) => { lastHash = String(url || ""); }
  },
  location: {
    get hash() { return lastHash; },
    set hash(v) { lastHash = String(v || ""); }
  },
  addEventListener: (ev, fn) => { (winListeners[ev] = winListeners[ev] || []).push(fn); },
  matchMedia: () => ({ matches: false })
};
sandbox.window = sandbox;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(appPath, "utf8"), sandbox, { filename: "app.js" });
vm.runInContext(fs.readFileSync(chatPath, "utf8"), sandbox, { filename: "chat.js" });

const B = sandbox.BLine;
const out = {};

// 1. Alias mapping
out.aliases = {
  monitor: B.resolveTabAlias("#monitor"),
  fleet: B.resolveTabAlias("fleet"),
  copies: B.resolveTabAlias("#COPIES"),
  status: B.resolveTabAlias("#status"),
  metrics: B.resolveTabAlias("#metrics"),
  telemetry: B.resolveTabAlias("telemetry"),
  charts: B.resolveTabAlias("#charts"),
  connect: B.resolveTabAlias("#connect"),
  setup: B.resolveTabAlias("setup"),
  settings: B.resolveTabAlias("#settings"),
  benchmark: B.resolveTabAlias("#benchmark"),
  bench: B.resolveTabAlias("bench"),
  models: B.resolveTabAlias("#models"),
  chat: B.resolveTabAlias("#chat"),
  bad: B.resolveTabAlias("#unknown-tab")
};

// 2. Monitor unified tab selection & hash sync
B.selectTab("monitor");
out.monitor_visible = !byId["panel-monitor"].hasAttribute("hidden") &&
  !byId["panel-status"].hasAttribute("hidden") &&
  byId["panel-metrics"].hasAttribute("hidden") &&
  byId["tab-monitor"].getAttribute("aria-selected") === "true" &&
  lastHash === "#monitor";

B.selectTab("metrics");
out.metrics_visible = !byId["panel-monitor"].hasAttribute("hidden") &&
  !byId["panel-metrics"].hasAttribute("hidden") &&
  byId["panel-status"].hasAttribute("hidden") &&
  byId["tab-monitor"].getAttribute("aria-selected") === "true" &&
  lastHash === "#metrics";

B.selectTab("connect");
out.connect_visible = !byId["panel-setup"].hasAttribute("hidden") &&
  byId["panel-monitor"].hasAttribute("hidden") &&
  lastHash === "#connect";

B.selectTab("chat");

// 3. Health evaluation states
out.health = {
  empty: B.evaluateStatusHealth({ copies: [] }),
  down: B.evaluateStatusHealth({ copies: [{ name: "c1", up: false }] }),
  healthy: B.evaluateStatusHealth({ waiting: 0, copies: [{ name: "c1", up: true, metrics_ok: true, kv_used_perc: 0.42 }] }),
  degraded: B.evaluateStatusHealth({ waiting: 0, copies: [{ name: "c1", up: true, metrics_ok: true }, { name: "c2", up: false }] }),
  kv_pressure: B.evaluateStatusHealth({ waiting: 0, copies: [{ name: "c1", up: true, metrics_ok: true, kv_used_perc: 0.91 }] }),
  queue_pressure: B.evaluateStatusHealth({ waiting: 2, copies: [{ name: "c1", up: true, metrics_ok: true, kv_used_perc: 0.2 }] }),
  metrics_missing: B.evaluateStatusHealth({ waiting: 0, copies: [{ name: "c1", up: true, metrics_ok: false }] })
};

// 4. Density & Inspector behavior + single source of truth for settings panel + zero extra localStorage keys
byId["chat-settings-panel"].setAttribute("hidden", "");
byId["chat-settings-btn"] = makeNode("button", "chat-settings-btn");
byId["insp-settings-toggle"] = makeNode("button", "insp-settings-toggle");
byId["insp-settings-hint"] = makeNode("p", "insp-settings-hint");
out.default_density = docEl.getAttribute("data-density");
out.default_inspector_closed = byId["chat-inspector"].hasAttribute("hidden");
B.setDensity("pro");
out.pro_density = docEl.getAttribute("data-density");
out.pro_auto_opens_inspector = !byId["chat-inspector"].hasAttribute("hidden");
out.ls_keys = Object.keys(lsStore);
B.setInspectorOpen(false);
out.inspector_recloses = byId["chat-inspector"].hasAttribute("hidden");
out.settings_reset_on_close = byId["chat-settings-panel"].hasAttribute("hidden");
B.setInspectorOpen(true);
out.settings_stays_consistent_on_reopen = byId["chat-settings-panel"].hasAttribute("hidden");
B.setInspectorOpen(false);
B.setDensity("clean");

// 5. Data-driven Monitor rendering + XSS escaping + zero NaN/undefined
B.renderStatus({
  mode: "router",
  waiting: null,
  total_decode_tps: 142.5,
  copies: [
    {
      name: "copy1",
      up: true,
      metrics_ok: true,
      model: "model-<script>alert(1)</script>",
      decode_tps: 142.5,
      prefill_tps: 3200,
      running: 2,
      slots: 8,
      inflight: 2,
      waiting: 0,
      kv_used_perc: 0.35,
      kv_used_tokens: 14000,
      kv_pool_tokens: 40000,
      prefix_hit_rate: 0.725,
      rss_gib: 18.4,
      vram_used_gib: 14.2,
      tok_per_step: 2.85,
      spec_accept_pct: 64.2,
      expert_cache_hit_pct: 88.1,
      p2p_status: "ok",
      never_oom_status: "armed"
    },
    {
      name: "copy2",
      up: true,
      metrics_ok: true,
      decode_tps: null,
      running: null,
      slots: null,
      kv_used_perc: NaN,
      rss_gib: undefined
    }
  ],
  gpus: [{ card: 0, bdf: "0000:03:00.0", temp_pkg_c: 62.5, temp_vram_c: 68.0, power_w: 145.0, cap_w: 190, fan_rpm: 1500 }]
});
const copyText = byId["copy-cards"].allText;
const sumText = byId["summary-cards"].allText;
const fleetText = byId["fleet-table-wrap"].allText;
out.monitor_no_nan_undef = !/\b(NaN|undefined)\b/.test(copyText + sumText + fleetText);
out.monitor_shows_real_fields = copyText.includes("142.5") && copyText.includes("3200") &&
  copyText.includes("2.85") && copyText.includes("64.2%") && copyText.includes("88.1%") &&
  copyText.includes("P2P: ok") && copyText.includes("OOM guard: armed") && copyText.includes("\u2014");
out.monitor_xss_literal_only = copyText.includes("model-<script>alert(1)</script>") &&
  byId["copy-cards"].children.every(c => c.tagName !== "SCRIPT");

// 6. Sparklines (0, 1, many points, nulls)
const s0 = B.drawSparklineSvg(byId["spark-tps-host"], []);
const s1 = B.drawSparklineSvg(byId["spark-tps-host"], [null, 42.0, NaN]);
const sN = B.drawSparklineSvg(byId["spark-tps-host"], [10, 25, 40, 35, 60]);
out.spark = { s0, s1, sN, children: byId["spark-tps-host"].children.length };

// 7. Inspector stats formatting (null -> em-dash, real -> formatted)
B.updateLastTurnStats(null);
out.insp_empty = byId["insp-last-tps"].textContent === "\u2014" && byId["insp-last-ttft"].textContent === "\u2014";
B.updateLastTurnStats({ tps: 55.4, ttft: 0.42, prompt: 120, completion: 240 });
out.insp_real = byId["insp-last-tps"].textContent === "55.4 tok/s" &&
  byId["insp-last-ttft"].textContent === "0.42 s" &&
  byId["insp-last-tokens"].textContent === "120 / 240";

// 8. splitThinkTags XSS-safe parser
const t1 = B.splitThinkTags("<think>step 1\nstep 2</think>\nFinal answer.");
const t2 = B.splitThinkTags("<think>streaming thought...");
const t3 = B.splitThinkTags("Here is code:\n```html\n<think>keep me</think>\n```\nDone.");
const t4 = B.splitThinkTags("<think><img src=x onerror=alert(1)></think>Safe <b>text</b>");
out.think = { t1, t2, t3, t4 };

console.log(JSON.stringify(out));
"""


def main():
    html = open(INDEX, encoding="utf-8").read()
    app_js = open(APP_JS, encoding="utf-8").read()
    chat_js = open(CHAT_JS, encoding="utf-8").read()

    # Static DOM & hygiene checks
    nav_m = re.search(r'<nav class="tabs"[^>]*>(.*?)</nav>', html, re.S)
    nav_tabs = re.findall(r'id="(tab-[^"]+)"', nav_m.group(1)) if nav_m else []
    check("5 primary Ops Console tabs in exact order",
          nav_tabs == ["tab-chat", "tab-models", "tab-monitor", "tab-bench", "tab-setup"], nav_tabs)
    check("Monitor sub-tabs preserve tab-status and tab-metrics inside panel-monitor",
          'id="panel-monitor"' in html and 'id="tab-status"' in html and 'id="tab-metrics"' in html)
    check("Header includes live health pill, model pill, stop/free controls, and density toggle",
          all(x in html for x in ('id="health-wrap"', 'id="hdr-model-pill"', 'id="hdr-stop-btn"',
                                  'id="hdr-free-btn"', 'id="density-toggle"', 'id="chat-inspector"')))

    # Public-clean leak scan across scripts/ui/*
    all_ui = html + "\n" + app_js + "\n" + chat_js
    for fname in ("theme.js", "agent.js", "agent-web.js"):
        all_ui += "\n" + open(os.path.join(UI_DIR, fname), encoding="utf-8").read()
    forbidden = [
        r"\b192\.168\.\d+\.\d+",
        r"\b10\.\d+\.\d+\.\d+",
        r"\b172\.(?:1[6-9]|2\d|3[01])\.\d+\.\d+",
        r"\b169\.254\.\d+\.\d+",
        r"\bsk-[A-Za-z0-9_-]{16,}",
        r"\bghp_[A-Za-z0-9]{16,}",
        r"\bhf_[A-Za-z0-9]{16,}",
        r"\bXEN_[A-Z0-9_]+",
        r"\$\d+(?:\.\d+)?\s*(?:GPU|card|USD)\b",
    ]
    leaks = [pat for pat in forbidden if re.search(pat, all_ui, re.I)]
    check("zero private network IPs / token prefixes / XEN_ flags / GPU prices across scripts/ui/*", not leaks, leaks)

    # Zero forbidden HTML sinks or external CDNs
    check("zero innerHTML / outerHTML / insertAdjacentHTML / document.write in UI JS",
          not re.search(r"\b(innerHTML|outerHTML|insertAdjacentHTML|document\.write)\b",
                        re.sub(r"/\*.*?\*/", " ", app_js + "\n" + chat_js, flags=re.S)))

    # Run Node behavioral harness
    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False) as tf:
        tf.write(HARNESS_JS)
        harness_path = tf.name
    try:
        proc = subprocess.run(["node", harness_path, APP_JS, CHAT_JS],
                              capture_output=True, text=True, timeout=20)
    finally:
        os.unlink(harness_path)

    check("Phase 1 JS behavioral harness ran cleanly", proc.returncode == 0, proc.stderr[-400:])
    if proc.returncode == 0:
        d = json.loads(proc.stdout)
        al = d["aliases"]
        check("route/hash aliases map cleanly (monitor/fleet/copies/status/metrics/connect/setup/settings/bench)",
              al["monitor"] == "status" and al["fleet"] == "status" and al["copies"] == "status"
              and al["status"] == "status" and al["metrics"] == "metrics" and al["telemetry"] == "metrics"
              and al["charts"] == "metrics" and al["connect"] == "setup" and al["setup"] == "setup"
              and al["settings"] == "setup" and al["benchmark"] == "bench" and al["bench"] == "bench"
              and al["models"] == "models" and al["chat"] == "chat" and al["bad"] == "", al)
        check("Monitor tab switches between Fleet/Status and Live Metrics with hash sync",
              d["monitor_visible"] and d["metrics_visible"] and d["connect_visible"],
              (d["monitor_visible"], d["metrics_visible"], d["connect_visible"]))
        h = d["health"]
        check("health pill evaluates ok / warn (degraded, KV>=85%, waiting>0, metrics missing) / bad",
              h["empty"]["level"] == "bad" and h["down"]["level"] == "bad"
              and h["healthy"]["level"] == "ok" and h["degraded"]["level"] == "warn"
              and h["kv_pressure"]["level"] == "warn" and h["queue_pressure"]["level"] == "warn"
              and h["metrics_missing"]["level"] == "warn", h)
        check("Clean default density, Pro auto-opens inspector, settings reset cleanly, zero new localStorage keys",
              d["default_density"] == "clean" and d["default_inspector_closed"]
              and d["pro_density"] == "pro" and d["pro_auto_opens_inspector"]
              and d["inspector_recloses"] and d["settings_reset_on_close"]
              and d["settings_stays_consistent_on_reopen"] and d["ls_keys"] == [], d)
        check("Monitor cards/table are data-driven, XSS-safe, and never emit NaN/undefined",
              d["monitor_no_nan_undef"] and d["monitor_shows_real_fields"] and d["monitor_xss_literal_only"],
              (d["monitor_no_nan_undef"], d["monitor_shows_real_fields"], d["monitor_xss_literal_only"]))
        sp = d["spark"]
        check("pure-SVG sparklines handle empty, single+NaN/null, and multi-point arrays",
              sp["s0"] is None and sp["s1"]["count"] == 1 and sp["s1"]["last"] == 42
              and sp["sN"]["count"] == 5 and sp["sN"]["min"] == 10 and sp["sN"]["max"] == 60
              and sp["children"] == 1, sp)
        check("inspector formats null stats as em-dash and real stats cleanly",
              d["insp_empty"] and d["insp_real"], (d["insp_empty"], d["insp_real"]))
        th = d["think"]
        check("splitThinkTags handles inline, streaming unclosed, fenced code, and raw HTML safely",
              th["t1"]["reasoning"] == "step 1\nstep 2" and th["t1"]["content"] == "Final answer."
              and th["t2"]["openThink"] is True and th["t2"]["reasoning"] == "streaming thought..."
              and "<think>keep me</think>" in th["t3"]["content"] and th["t3"]["reasoning"] == ""
              and th["t4"]["reasoning"] == "<img src=x onerror=alert(1)>" and th["t4"]["content"] == "Safe <b>text</b>", th)

    passed = sum(1 for _, ok in results if ok)
    failed = sum(1 for _, ok in results if not ok)
    print(f"\ntest-ui-phase1: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
