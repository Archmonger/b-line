#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
"""Unit & contract tests for Phase 3 (Final Ops Console Polish)."""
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
      if (k === "class") { classes.clear(); String(v).split(/\s+/).filter(Boolean).forEach(c => classes.add(c)); }
    },
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k) ? attrs[k] : null; },
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(attrs, k); },
    removeAttribute(k) { delete attrs[k]; },
    appendChild(ch) {
      if (!ch) return ch;
      if (ch.isFragment) { ch.children.slice().forEach(c => node.appendChild(c)); ch.children.length = 0; return ch; }
      ch.parentNode = node; node.children.push(ch); return ch;
    },
    removeChild(ch) { const i = node.children.indexOf(ch); if (i >= 0) { node.children.splice(i, 1); ch.parentNode = null; } return ch; },
    addEventListener(ev, fn) { (listeners[ev] = listeners[ev] || []).push(fn); },
    dispatch(ev, arg) { (listeners[ev] || []).forEach(fn => fn(arg || { target: node, currentTarget: node, preventDefault(){}, stopPropagation(){} })); },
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
  "chat-shell", "chat-sidebar", "sidebar-toggle-btn", "chat-inspector", "inspector-toggle-btn", "inspector-close-btn",
  "insp-model", "insp-context", "insp-vision", "insp-decode-tps", "insp-last-tps", "insp-last-ttft", "insp-last-tokens",
  "insp-msg-count", "insp-effort", "insp-rename-btn", "insp-open-monitor-btn",
  "chat-preview-pane", "preview-head", "preview-toggle-btn", "preview-mode-preview", "preview-mode-code", "preview-min-btn", "preview-rail-btn", "preview-close-btn",
  "live-preview-frame", "live-preview-code",
  "summary-cards", "arc-telemetry-strip", "arc-secondary-bar", "arc-history-toggle", "arc-history-drawer",
  "ah-tps-val", "ah-tps-host", "ah-tps-meta", "ah-exp-val", "ah-exp-host", "ah-exp-meta",
  "ah-pfx-val", "ah-pfx-host", "ah-pfx-meta", "ah-spl-val", "ah-spl-host", "ah-spl-meta",
  "copy-cards", "fleet-table-wrap", "fleet-summary-line", "fleet-filter-pills", "fleet-sort-select",
  "fleet-view-cards", "fleet-view-table", "gpu-cards", "status-msg",
  "spark-tps-val", "spark-tps-host", "spark-tps-meta", "spark-kv-val", "spark-kv-host", "spark-kv-meta",
  "client-card-grid", "copy-client-card-btn", "setup-meta", "setup-snippets",
  "hw-banner", "model-pills", "model-grid", "models-msg", "models-stamp", "model-list-wrap", "models-refresh",
  "bench-start", "bench-stop", "bench-refresh", "bench-copy-x", "bench-history-bar", "bench-charts", "bench-msg", "bench-log", "bench-results",
  "mx-tiles", "mx-charts", "mx-cards", "mx-msg", "mx-view-live", "mx-view-hour", "mx-dl-csv", "mx-dl-json",
  "model-select", "effort-select", "chat-log", "chat-composer", "prompt-input", "send-btn", "stop-btn", "chat-msg",
  "chat-settings-panel", "chat-settings-btn", "insp-settings-toggle", "insp-settings-hint"
].forEach(id => { byId[id] = makeNode("div", id); });
["arc-history-drawer", "chat-preview-pane", "preview-toggle-btn", "live-preview-code", "fleet-table-wrap", "chat-inspector"].forEach(id => {
  byId[id].setAttribute("hidden", "");
});
byId["live-preview-frame"].setAttribute("sandbox", "");
byId["live-preview-frame"].setAttribute("referrerpolicy", "no-referrer");

const docEl = makeNode("html", "");
docEl.setAttribute("data-theme", "dark");
docEl.setAttribute("data-density", "clean");

const sandbox = {
  console,
  setTimeout: () => 1, clearTimeout: () => {}, setInterval: () => 1, clearInterval: () => {},
  performance: { now: () => 1000 }, navigator: {},
  URL: { createObjectURL: () => "blob:mock", revokeObjectURL: () => {} },
  Blob: function(p, o) { this.p = p; this.o = o; },
  fetch: () => Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve({}) }),
  document: {
    readyState: "complete", hidden: false, documentElement: docEl, body: makeNode("body", ""),
    getElementById: id => byId[id] || null,
    createElement: tag => makeNode(tag, ""),
    createElementNS: (ns, tag) => { const n = makeNode(tag, ""); n.ns = ns; return n; },
    createTextNode: t => ({ nodeType: 3, textContent: String(t), allText: String(t), children: [] }),
    createDocumentFragment: () => ({ isFragment: true, children: [], appendChild(c) { this.children.push(c); } }),
    addEventListener: () => {}
  },
  localStorage: { getItem: () => null, setItem: () => {}, removeItem: () => {} },
  sessionStorage: { getItem: () => null, setItem: () => {}, removeItem: () => {} },
  history: { replaceState: () => {} }, location: { hash: "" },
  addEventListener: () => {}, matchMedia: () => ({ matches: false })
};
sandbox.window = sandbox;
vm.createContext(sandbox);
vm.runInContext(fs.readFileSync(appPath, "utf8"), sandbox, { filename: "app.js" });
vm.runInContext(fs.readFileSync(chatPath, "utf8"), sandbox, { filename: "chat.js" });

const B = sandbox.BLine;
const out = {};

// 1. 6-copy mixed fleet: auto-table (>4), summary counts, left-edge classes, filter/sort, expand row
const sixCopies = [
  { name: "copy1", up: true, metrics_ok: true, model: "m1", decode_tps: 210, running: 2, slots: 8, waiting: 0, kv_used_perc: 0.42, expert_cache_hit_pct: 91.2, tok_per_step: 3.1, spec_accept_pct: 72, spill_ram_gib: 1.0, spill_nvme_gib: 0.0, drafter_name: "DBlaze" },
  { name: "copy2", up: true, metrics_ok: true, model: "m1", decode_tps: 204, running: 3, slots: 8, waiting: 0, kv_used_perc: 0.51, expert_cache_hit_pct: 89.5, tok_per_step: 2.9, spec_accept_pct: 68, spill_ram_gib: 0.5, spill_nvme_gib: 0.0, drafter_name: "DFly" },
  { name: "copy3", up: true, metrics_ok: true, model: "m1", decode_tps: 198, running: 1, slots: 8, waiting: 0, kv_used_perc: 0.33, expert_cache_hit_pct: 92.1 },
  { name: "copy4", up: true, metrics_ok: true, model: "m1", decode_tps: 202, running: 2, slots: 8, waiting: 0, kv_used_perc: 0.48, expert_cache_hit_pct: 90.0 },
  { name: "copy5", up: true, metrics_ok: true, model: "m1", decode_tps: 165, running: 8, slots: 8, waiting: 3, kv_used_perc: 0.91, expert_cache_hit_pct: 84.0 },
  { name: "copy6", up: false, metrics_ok: false, model: "m1", slots: 8, last_error: "connection refused" }
];
B.state.status = { mode: "router", total_decode_tps: 979, copies: sixCopies, gpus: [] };
B.renderStatus(B.state.status);
out.auto_table_over_4 = byId["copy-cards"].hasAttribute("hidden") && !byId["fleet-table-wrap"].hasAttribute("hidden");
out.summary_line = byId["fleet-summary-line"].textContent;
out.hero_tiles_count = byId["arc-telemetry-strip"].children.length;
out.secondary_bar_text = byId["arc-secondary-bar"].allText;

// Filter & sort
B.setFleetFilter("pressure");
out.filter_pressure_count = B.filterAndSortCopies(sixCopies).map(c => c.name);
B.setFleetFilter("down");
out.filter_down_count = B.filterAndSortCopies(sixCopies).map(c => c.name);
B.setFleetFilter("all");
B.setFleetSort("queue");
out.sort_queue_first = B.filterAndSortCopies(sixCopies)[0].name;
B.setFleetSort("decode");
out.sort_decode_first = B.filterAndSortCopies(sixCopies)[0].name;
B.setFleetSort("name");

// Expand inline table row
B.toggleCopyExpanded("copy5");
const tblTxt = byId["fleet-table-wrap"].allText;
out.row_expanded_has_details = tblTxt.includes("Prefill") && tblTxt.includes("Spill (RAM/NVMe)") && tblTxt.includes("Open in Chat")
  && !tblTxt.includes("[object ");

// Expand Live History drawer (4 sparklines)
B.toggleArcHistory(true);
out.arc_history_open = !byId["arc-history-drawer"].hasAttribute("hidden") && byId["arc-history-toggle"].getAttribute("aria-expanded") === "true";

// User manual override respected (>4 copies)
B.setFleetView("cards", true);
B.renderStatus(B.state.status);
out.manual_cards_override = !byId["copy-cards"].hasAttribute("hidden") && byId["fleet-table-wrap"].hasAttribute("hidden");

// 2. Models Clean vs Pro card structure
B.pickerState.data = {
  hardware: { cards: [{ model: "Arc Pro B70", card_vram_gib: 32 }], ram_available_gib: 64, disk_free_gib: 200 },
  models: [{ id: "m1", name: "Pack 1", summary: "Fast pack.", fit: { status: "fits", reasons: ["Fits."] }, download_gib: 38, disk_need_gib: 42, cards_supported: [2], cards_recommended: 2, min_vram_per_card_gib: 24, measured_speeds: { decode_tps: "200 tok/s", source: "bench" } }]
};
B.renderPicker();
const cardNode = byId["model-grid"].children[0];
out.model_has_verbose_and_details_btn = cardNode.children.some(c => c.className === "model-verbose")
  && cardNode.allText.includes("Details");

// 3. Sandboxed Live Preview pane (strictly sandbox="", no allow-scripts, no allow-same-origin, script-src 'none')
out.preview_langs = {
  html: B.isPreviewableLang("html"),
  svg: B.isPreviewableLang("SVG"),
  py: B.isPreviewableLang("python")
};
B.openLivePreview("svg", "<svg width='40' height='40'><circle cx='20' cy='20' r='18'/></svg>");
const f = byId["live-preview-frame"];
const srcdoc = f.getAttribute("srcdoc") || "";
out.preview_sandbox_ok = f.getAttribute("sandbox") === ""
  && f.getAttribute("referrerpolicy") === "no-referrer"
  && !byId["chat-preview-pane"].hasAttribute("hidden")
  && srcdoc.includes("script-src 'none'")
  && srcdoc.includes("<svg");
B.setPreviewMode("code");
out.preview_code_mode = f.hasAttribute("hidden") && !byId["live-preview-code"].hasAttribute("hidden");
B.setPreviewMinimized(true);
out.preview_minimized_ok = byId["chat-preview-pane"].classList.contains("minimized")
  && byId["preview-head"].hasAttribute("hidden")
  && !byId["preview-rail-btn"].hasAttribute("hidden")
  && f.hasAttribute("hidden")
  && f.getAttribute("sandbox") === ""
  && (f.getAttribute("srcdoc") || "").includes("<svg");
B.setPreviewMinimized(false);
out.preview_reexpanded_ok = !byId["chat-preview-pane"].classList.contains("minimized")
  && !byId["preview-head"].hasAttribute("hidden")
  && byId["preview-rail-btn"].hasAttribute("hidden")
  && (f.getAttribute("srcdoc") || "").includes("<svg");
// P1-1: toggling Chats sidebar preserves inspector-closed, preview-open, preview-minimized
B.setPreviewMinimized(true);
byId["chat-shell"].classList.add("inspector-closed");
byId["sidebar-toggle-btn"].dispatch("click");
out.sidebar_toggle_preserves_classes = byId["chat-shell"].classList.contains("inspector-closed")
  && byId["chat-shell"].classList.contains("preview-open")
  && byId["chat-shell"].classList.contains("preview-minimized");
// P1-2: two-way Inspector <-> Live Preview mutual exclusion
B.setInspectorOpen(true);
out.inspector_closes_preview = byId["chat-preview-pane"].hasAttribute("hidden")
  && !byId["chat-shell"].classList.contains("preview-open")
  && !byId["chat-inspector"].hasAttribute("hidden")
  && !byId["chat-shell"].classList.contains("inspector-closed");
B.setInspectorOpen(false);
B.openLivePreview("html", "<div>ok</div>");
B.closeLivePreview();
out.preview_close_restores_inspector_closed = byId["chat-shell"].classList.contains("inspector-closed")
  && byId["chat-preview-pane"].hasAttribute("hidden") && !f.hasAttribute("srcdoc");
// P2-1: Lock clears Live Preview state and hides preview toggle button
B.openLivePreview("html", "<div>secret</div>");
B.lockDown();
out.lock_clears_preview = byId["chat-preview-pane"].hasAttribute("hidden")
  && !f.hasAttribute("srcdoc")
  && byId["preview-toggle-btn"].hasAttribute("hidden");
// P2-2: formatBenchXPost strips ALL stray '$' signs
const xpDollar = B.formatBenchXPost({ model: "bline-$foo $ 100 $99", decode_tps: 120.5 });
out.xpost_strips_all_dollars = !xpDollar.includes("$") && !/\s{2,}/.test(xpDollar);
out.preview_closed_clears_srcdoc = byId["chat-preview-pane"].hasAttribute("hidden") && !f.hasAttribute("srcdoc");

console.log(JSON.stringify(out));
"""


def main():
    html = open(INDEX, encoding="utf-8").read()
    app_js = open(APP_JS, encoding="utf-8").read()
    chat_js = open(CHAT_JS, encoding="utf-8").read()
    all_ui = html + "\n" + app_js + "\n" + chat_js

    # Static sandbox & hygiene checks
    check("HTML live-preview iframe uses strict sandbox='' and referrerpolicy='no-referrer' (no allow-scripts/allow-same-origin)",
          'id="live-preview-frame" class="preview-frame" sandbox="" referrerpolicy="no-referrer"' in html
          and "allow-scripts" not in all_ui and "allow-same-origin" not in all_ui)
    check("zero XEN_ references across scripts/ui/*", "XEN_" not in all_ui)
    check("HTML has tighter wide-screen .fleet-detail-box max-width and 4-col .fleet-detail-grid + minimize rail button",
          "max-width: 920px" in html and "repeat(4, minmax(110px, 1fr))" in html and 'id="preview-min-btn"' in html and 'id="preview-rail-btn"' in html)
    check("4-column Arc Hero, Expand Live History toggle, and Fleet summary/filter/sort DOM present",
          all(x in html for x in (
              'id="arc-hero-section"', 'id="arc-history-toggle"', 'id="arc-history-drawer"',
              'id="fleet-summary-line"', 'id="fleet-filter-pills"', 'id="fleet-sort-select"',
              'id="chat-preview-pane"', 'id="preview-mode-preview"', 'id="preview-mode-code"'
          )))

    with tempfile.NamedTemporaryFile("w", suffix=".js", delete=False) as tf:
        tf.write(HARNESS_JS)
        hp = tf.name
    try:
        proc = subprocess.run(["node", hp, APP_JS, CHAT_JS], capture_output=True, text=True, timeout=20)
    finally:
        os.unlink(hp)
    check("Phase 3 JS behavioral harness ran cleanly", proc.returncode == 0, proc.stderr[-400:])
    if proc.returncode == 0:
        d = json.loads(proc.stdout)
        check("Arc hero shows 4 columns + secondary Prefill/Decode & Pressure bar + Expand Live History drawer",
              d["hero_tiles_count"] == 4 and "Prefill / Decode" in d["secondary_bar_text"]
              and "Pressure band" in d["secondary_bar_text"] and d["arc_history_open"], d)
        check(">4 copies auto-switch to Table view and respect manual Cards override afterwards",
              d["auto_table_over_4"] and d["manual_cards_override"],
              (d["auto_table_over_4"], d["manual_cards_override"]))
        check("Fleet status summary line computes real healthy / pressure / down / total slots",
              d["summary_line"] == "4 healthy \u00b7 1 under pressure \u00b7 1 down \u00b7 48 slots total",
              d["summary_line"])
        check("Fleet filter pills & sort selector work accurately + inline table row expands full details",
              d["filter_pressure_count"] == ["copy5"] and d["filter_down_count"] == ["copy6"]
              and d["sort_queue_first"] == "copy5" and d["sort_decode_first"] == "copy1"
              and d["row_expanded_has_details"], d)
        check("Models Clean-mode card wraps verbose specs inside .model-verbose with Details toggle",
              d["model_has_verbose_and_details_btn"])
        check("Chat Live Preview strictly sandboxes HTML/SVG (sandbox='', script-src 'none', Code/Preview toggle, minimize-to-strip preserves srcdoc, clears on Close)",
              d["preview_langs"]["html"] and d["preview_langs"]["svg"] and not d["preview_langs"]["py"]
              and d["preview_sandbox_ok"] and d["preview_code_mode"]
              and d["preview_minimized_ok"] and d["preview_reexpanded_ok"]
              and d["preview_closed_clears_srcdoc"], d)
        check("P1-1: toggling Chats sidebar preserves inspector-closed, preview-open, preview-minimized",
              d["sidebar_toggle_preserves_classes"], d["sidebar_toggle_preserves_classes"])
        check("P1-2: two-way Inspector <-> Live Preview mutual exclusion restores inspector-closed",
              d["inspector_closes_preview"] and d["preview_close_restores_inspector_closed"],
              (d["inspector_closes_preview"], d["preview_close_restores_inspector_closed"]))
        check("P2-1: Lock clears Live Preview srcdoc and hides preview toggle",
              d["lock_clears_preview"], d["lock_clears_preview"])
        check("P2-2: formatBenchXPost strips all stray '$' signs and extra whitespace",
              d["xpost_strips_all_dollars"], d["xpost_strips_all_dollars"])

    passed = sum(1 for _, ok in results if ok)
    failed = sum(1 for _, ok in results if not ok)
    print(f"\ntest-ui-phase3: {passed} passed, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
