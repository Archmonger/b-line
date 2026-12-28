#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
#
# Offline test suite for the B-Line v1.5.13 web UI polish pass (Appendix C states).
# Stdlib Python + the `node` binary only: zero external dependencies, zero network, zero GPU.
#
#   python3 tests/test_ui_polish.py
#
# Sections:
#   syntax    - `node --check` on all five scripts/ui/*.js files.
#   html      - index.html contracts: toast region (aria-live), wizard stepper
#               (Hardware/Model/Download/Ready + aria-current), skeleton classes +
#               aria-busy, inline validation (aria-invalid / aria-describedby /
#               .field-error), prefers-reduced-motion, 2px focus-visible rules.
#   css       - the polish CSS block: skeleton shimmer, toast transitions, stepper
#               transitions, reduced-motion coverage, <= 640px stepper layout.
#   runtime   - a Node VM + DOM-stub harness that loads the real scripts/ui/app.js
#               and exercises blineToast (info / error / undo / dismiss / cap) and
#               the inline-validation helpers (blur invalid, clear on valid input,
#               focus first invalid, submit blocked).
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
UI = os.path.join(ROOT, "scripts", "ui")
HTML_PATH = os.path.join(UI, "index.html")
JS_FILES = ["app.js", "chat.js", "theme.js", "agent.js", "agent-web.js"]

PASSED = []
FAILED = []


def check(name, ok, detail=""):
    if ok:
        PASSED.append(name)
        print("PASS  %s" % name)
    else:
        FAILED.append((name, detail))
        print("FAIL  %s%s" % (name, ("  -- " + detail) if detail else ""))
    return ok


def read(path):
    with open(path, "r", encoding="utf-8") as fh:
        return fh.read()


def node_bin():
    for cand in ("node", "/usr/bin/node", "/usr/local/bin/node"):
        try:
            subprocess.run([cand, "--version"], capture_output=True, timeout=30)
            return cand
        except (OSError, subprocess.SubprocessError):
            continue
    return None


NODE = node_bin()


# --------------------------------------------------------------------------- syntax
def section_syntax():
    if not check("syntax: node binary is available", NODE is not None):
        return
    for name in JS_FILES:
        path = os.path.join(UI, name)
        if not check("syntax: scripts/ui/%s exists" % name, os.path.isfile(path)):
            continue
        proc = subprocess.run([NODE, "--check", path], capture_output=True, text=True, timeout=120)
        check("syntax: node --check scripts/ui/%s" % name, proc.returncode == 0,
              (proc.stderr or proc.stdout).strip()[:400])


# ----------------------------------------------------------------------------- html
def section_html():
    html = read(HTML_PATH)

    # (2) Toast region
    check("html: toast region element exists", 'id="toast-region"' in html)
    m = re.search(r'<div[^>]*id="toast-region"[^>]*>', html)
    region = m.group(0) if m else ""
    check("html: toast region is aria-live", 'aria-live="polite"' in region, region[:200])
    check("html: toast region has role=status", 'role="status"' in region, region[:200])
    check("html: toast region is aria-atomic=false", 'aria-atomic="false"' in region, region[:200])

    # (4) Wizard stepper
    check("html: wizard stepper nav exists", 'id="wizard-stepper"' in html)
    check("html: wizard stepper list exists", 'id="wizard-stepper-list"' in html)
    for label in ("Hardware", "Model", "Download", "Ready"):
        check("html: stepper step label %r present" % label,
              ('<span class="step-label">%s</span>' % label) in html)
    for step in ("hardware", "model", "download", "ready"):
        check("html: stepper data-step=%r present" % step, ('data-step="%s"' % step) in html)
    check("html: stepper uses aria-current=step", 'aria-current="step"' in html)
    check("html: stepper has an accessible name",
          re.search(r'<nav[^>]*class="wizard-stepper"[^>]*aria-label="Setup progress"', html) is not None)

    # (1) Skeletons
    for cls in (".skeleton {", ".skeleton::after", ".skeleton-line", ".skeleton-card",
                ".skeleton-stat", ".skeleton-grid", ".skeleton-row", ".skeleton-sr"):
        check("html: skeleton CSS %s present" % cls, cls in html)
    check("html: skeleton shimmer keyframes present", "@keyframes bl-skeleton-shimmer" in html)
    check("html: model grid carries aria-busy", 'id="model-grid" aria-busy="false"' in html)

    # (3) Inline validation
    check("html: .field-error CSS present", ".field-error {" in html)
    check("html: aria-invalid styling present", 'input[aria-invalid="true"]' in html)
    check("html: key input error node present", 'id="key-input-error"' in html)
    for fid in ("param-temperature", "param-top-p", "param-max-tokens"):
        check("html: %s error node present" % fid, ('id="%s-error"' % fid) in html)
    check("html: field errors are role=alert",
          html.count('class="field-error"') >= 4 and 'class="field-error" id="key-input-error" role="alert"' in html)

    # motion + focus
    check("html: prefers-reduced-motion block present", "@media (prefers-reduced-motion: reduce)" in html)
    check("html: focus-visible 2px outline rule present",
          re.search(r"outline:\s*2px solid var\(--accent\)", html) is not None)
    check("html: focus-visible offset 2px present", "outline-offset: 2px" in html)
    check("html: mobile stepper breakpoint present", "@media (max-width: 640px)" in html)

    # hygiene: no external runtime deps (outbound <a href> credit links are allowed and expected)
    check("html: no external http(s) script/style/asset URLs",
          re.search(r'<(script|link|img|iframe)[^>]*(src|href)\s*=\s*"https?://', html) is None)
    check("html: no inline on* handlers", re.search(r'\son[a-z]+\s*=\s*"', html) is None)


# ------------------------------------------------------------------------------ css
def section_css():
    html = read(HTML_PATH)
    start = html.find("v1.5.13 UI polish")
    check("css: polish block marker present", start >= 0)
    block = html[start:] if start >= 0 else ""

    check("css: toast in/out keyframes present",
          "@keyframes bl-toast-in" in block and "@keyframes bl-toast-out" in block)
    check("css: toast kinds styled",
          ".toast.kind-success" in block and ".toast.kind-error" in block and ".toast.kind-info" in block)
    check("css: toast undo + close buttons styled",
          ".toast-undo" in block and ".toast-close" in block)
    check("css: stepper states styled",
          'li[data-state="done"]' in block and 'li[data-state="current"]' in block)
    check("css: stepper hairline connectors", "li + li::before" in block)
    check("css: stepper transitions declared", "transition: color 160ms" in block)

    rm = block[block.find("@media (prefers-reduced-motion: reduce)"):] if "@media (prefers-reduced-motion: reduce)" in block else ""
    check("css: reduced-motion disables skeleton shimmer", ".skeleton::after { animation: none" in rm)
    check("css: reduced-motion disables toast animation", ".toast, .toast.leaving { animation: none" in rm)
    check("css: reduced-motion disables stepper transitions", ".wizard-stepper li, .wizard-stepper .step-dot { transition: none" in rm)

    mob = block[block.find("@media (max-width: 640px)"):] if "@media (max-width: 640px)" in block else ""
    check("css: mobile stepper wraps", ".wizard-stepper ol { flex-wrap: wrap" in mob)
    check("css: mobile toast region goes full width", ".toast-region { right: 10px; left: 10px" in mob)


# -------------------------------------------------------------------------- runtime
HARNESS = r"""
const fs = require("fs");
const vm = require("vm");
const path = require("path");

const UI = process.argv[2];
const appSrc = fs.readFileSync(path.join(UI, "app.js"), "utf8");

/* ---- minimal DOM stub: enough for app.js's helpers ---- */
function makeNode(tag) {
  const node = {
    tagName: String(tag || "div").toUpperCase(),
    children: [],
    parentNode: null,
    attributes: {},
    className: "",
    id: "",
    value: "",
    disabled: false,
    textContent: "",
    __listeners: {},
    setAttribute(k, v) { this.attributes[k] = String(v); if (k === "id") { this.id = String(v); } },
    getAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k) ? this.attributes[k] : null; },
    removeAttribute(k) { delete this.attributes[k]; },
    hasAttribute(k) { return Object.prototype.hasOwnProperty.call(this.attributes, k); },
    appendChild(child) {
      if (child.parentNode && child.parentNode.removeChild) { child.parentNode.removeChild(child); }
      child.parentNode = this;
      this.children.push(child);
      return child;
    },
    removeChild(child) {
      const i = this.children.indexOf(child);
      if (i >= 0) { this.children.splice(i, 1); }
      child.parentNode = null;
      return child;
    },
    addEventListener(type, fn) {
      if (!this.__listeners[type]) { this.__listeners[type] = []; }
      this.__listeners[type].push(fn);
    },
    dispatch(type, ev) {
      const list = this.__listeners[type] || [];
      for (const fn of list) { fn(Object.assign({ type, currentTarget: this, target: this }, ev || {})); }
    },
    focus() { this.__focused = true; global.__lastFocused = this; },
    click() { this.dispatch("click", {}); },
    querySelector() { return null; },
    querySelectorAll() { return []; }
  };
  return node;
}

const byId = {};
function reg(node, id) { node.id = id; node.setAttribute("id", id); byId[id] = node; return node; }

const body = makeNode("body");
const documentElement = makeNode("html");
documentElement.setAttribute("data-theme", "dark");

const document = {
  readyState: "complete",
  hidden: false,
  body,
  documentElement,
  createElement: (t) => makeNode(t),
  createTextNode: (t) => { const n = makeNode("#text"); n.textContent = String(t); return n; },
  getElementById: (id) => byId[id] || null,
  querySelector: () => null,
  querySelectorAll: () => [],
  addEventListener: () => {}
};

/* the toast region + the connect gate + the sampling fields the helpers touch */
reg(makeNode("div"), "toast-region");
const keyInput = reg(makeNode("input"), "key-input");
const keyErr = reg(makeNode("p"), "key-input-error");
keyErr.setAttribute("hidden", "");
const gateMsg = reg(makeNode("p"), "gate-msg");
const connectBtn = reg(makeNode("button"), "connect-btn");
const tempInput = reg(makeNode("input"), "param-temperature");
const tempErr = reg(makeNode("p"), "param-temperature-error");
tempErr.setAttribute("hidden", "");
const topPInput = reg(makeNode("input"), "param-top-p");
const topPErr = reg(makeNode("p"), "param-top-p-error");
topPErr.setAttribute("hidden", "");
const maxTokInput = reg(makeNode("input"), "param-max-tokens");
const maxTokErr = reg(makeNode("p"), "param-max-tokens-error");
maxTokErr.setAttribute("hidden", "");
const modelGrid = reg(makeNode("div"), "model-grid");
const summaryCards = reg(makeNode("div"), "summary-cards");
const copyCards = reg(makeNode("div"), "copy-cards");
const gpuCards = reg(makeNode("div"), "gpu-cards");
const sparkTps = reg(makeNode("div"), "spark-tps-host");
const sparkKv = reg(makeNode("div"), "spark-kv-host");
const modelSelect = reg(makeNode("select"), "model-select");

/* the wizard stepper list */
const stepList = reg(makeNode("ol"), "wizard-stepper-list");
for (const name of ["hardware", "model", "download", "ready"]) {
  const li = makeNode("li");
  li.setAttribute("data-step", name);
  const btn = makeNode("button");
  btn.setAttribute("data-step-btn", name);
  li.appendChild(btn);
  stepList.appendChild(li);
}

const timers = [];
const sandbox = {
  document,
  console,
  navigator: {},
  location: { hash: "" },
  localStorage: { getItem: () => null, setItem: () => {}, removeItem: () => {} },
  sessionStorage: { getItem: () => null, setItem: () => {}, removeItem: () => {} },
  setTimeout: (fn, ms) => { const id = timers.length + 1; timers.push({ id, fn, ms, cleared: false }); return id; },
  clearTimeout: (id) => { const t = timers.find((x) => x.id === id); if (t) { t.cleared = true; } },
  setInterval: () => 0,
  clearInterval: () => {},
  fetch: () => Promise.resolve({ ok: true, status: 200, json: () => Promise.resolve({}) }),
  matchMedia: () => ({ matches: false, addEventListener: () => {} }),
  requestAnimationFrame: (fn) => { fn(0); return 0; },
  addEventListener: () => {},
  removeEventListener: () => {},
  URL: { createObjectURL: () => "", revokeObjectURL: () => {} },
  Blob: function () {},
  Promise, JSON, Math, Date, Number, String, Array, Object, RegExp, Error, isFinite, parseInt, parseFloat
};
sandbox.window = sandbox;
sandbox.globalThis = sandbox;
sandbox.self = sandbox;

vm.createContext(sandbox);
vm.runInContext(appSrc, sandbox, { filename: "app.js" });

const P = sandbox.BLineCore && sandbox.BLineCore.polish;
const out = { ok: true, checks: [] };
function t(name, cond, detail) {
  out.checks.push({ name, ok: !!cond, detail: detail === undefined ? "" : String(detail) });
  if (!cond) { out.ok = false; }
}

t("runtime: BLineCore.polish is exposed", !!P);
t("runtime: window.blineToast is a function", typeof sandbox.blineToast === "function");
if (!P) { console.log(JSON.stringify(out)); process.exit(0); }

/* ---- (2) toasts ---- */
const region = byId["toast-region"];
const info = sandbox.blineToast("Saved.", { kind: "success" });
t("toast: returns a node", !!info);
t("toast: appended to the region", region.children.indexOf(info) >= 0);
t("toast: success uses role=status", info.getAttribute("role") === "status", info.getAttribute("role"));
t("toast: kind class applied", info.className.indexOf("kind-success") >= 0, info.className);
t("toast: body text is the message", info.children[0].textContent === "Saved.", info.children[0].textContent);
t("toast: has a dismiss button", info.children[1].children.length >= 1);
t("toast: auto-dismiss timer armed", timers.some((x) => !x.cleared && x.ms > 0));

const err = sandbox.blineToast("Boom.", { kind: "error" });
t("toast: error uses role=alert", err.getAttribute("role") === "alert", err.getAttribute("role"));
t("toast: error kind class", err.className.indexOf("kind-error") >= 0, err.className);

let undone = 0;
const withUndo = sandbox.blineToast("Theme changed.", { kind: "info", onUndo: () => { undone += 1; } });
const undoBtn = withUndo.children[1].children[0];
t("toast: undo button rendered", undoBtn.className.indexOf("toast-undo") >= 0, undoBtn.className);
undoBtn.click();
t("toast: undo callback ran", undone === 1, undone);
t("toast: undo dismisses the toast", region.children.indexOf(withUndo) < 0);

const before = P.toastCount();
const closeBtn = err.children[1].children[err.children[1].children.length - 1];
closeBtn.click();
t("toast: dismiss button removes the toast", region.children.indexOf(err) < 0);
t("toast: dismiss decrements the live count", P.toastCount() === before - 1, P.toastCount() + " vs " + (before - 1));

/* cap: never more than 4 live toasts */
for (let i = 0; i < 9; i += 1) { sandbox.blineToast("msg " + i, { kind: "info" }); }
t("toast: stack is capped at 4", P.toastCount() <= 4, P.toastCount());
t("toast: region holds at most 4 nodes", region.children.length <= 4, region.children.length);
P.clearToasts();
t("toast: clearToasts empties the region", region.children.length === 0, region.children.length);

/* ---- (3) inline validation ---- */
keyInput.value = "";
keyInput.dispatch("blur");
t("validation: empty key is marked invalid on blur", keyInput.getAttribute("aria-invalid") === "true");
t("validation: error node is revealed", !keyErr.hasAttribute("hidden"));
t("validation: error node has text", keyErr.textContent.length > 0, keyErr.textContent);
t("validation: aria-describedby points at the error node",
  keyInput.getAttribute("aria-describedby") === "key-input-error", keyInput.getAttribute("aria-describedby"));

keyInput.value = "bline-0123456789abcdef";
keyInput.dispatch("input");
t("validation: valid input clears aria-invalid", keyInput.getAttribute("aria-invalid") === null);
t("validation: valid input hides the error node", keyErr.hasAttribute("hidden"));
t("validation: valid input clears the message", keyErr.textContent === "");

keyInput.value = "has space";
keyInput.dispatch("blur");
t("validation: whitespace key is invalid", keyInput.getAttribute("aria-invalid") === "true");

/* submit blocked + focus first invalid */
global.__lastFocused = null;
tempInput.value = "9";
topPInput.value = "0.9";
maxTokInput.value = "512";
const allValid = P.validateSamplingFields();
t("validation: out-of-range temperature blocks submit", allValid === false);
t("validation: first invalid field is focused", global.__lastFocused === tempInput,
  global.__lastFocused && global.__lastFocused.id);
t("validation: temperature marked invalid", tempInput.getAttribute("aria-invalid") === "true");
t("validation: temperature error text mentions the range",
  /between 0 and 2/.test(tempErr.textContent), tempErr.textContent);
t("validation: valid siblings stay clean", topPInput.getAttribute("aria-invalid") === null);

tempInput.value = "0.7";
tempInput.dispatch("input");
t("validation: fixing the value clears the error", tempInput.getAttribute("aria-invalid") === null);
t("validation: all sampling fields valid again", P.validateSamplingFields() === true);

/* ---- (1) skeletons ---- */
P.showSkeleton(modelGrid, "models", 3);
t("skeleton: host is aria-busy while loading", modelGrid.getAttribute("aria-busy") === "true");
t("skeleton: skeleton grid rendered", modelGrid.children.some((c) => c.className.indexOf("skeleton-grid") >= 0));
t("skeleton: screen-reader loading text present",
  modelGrid.children.some((c) => c.className.indexOf("skeleton-sr") >= 0));
P.clearSkeleton(modelGrid);
t("skeleton: aria-busy cleared after render", modelGrid.getAttribute("aria-busy") === "false");

P.showStatusSkeletons();
t("skeleton: summary cards busy", summaryCards.getAttribute("aria-busy") === "true");
t("skeleton: copy cards busy", copyCards.getAttribute("aria-busy") === "true");
t("skeleton: gpu cards busy", gpuCards.getAttribute("aria-busy") === "true");
t("skeleton: sparkline hosts busy",
  sparkTps.getAttribute("aria-busy") === "true" && sparkKv.getAttribute("aria-busy") === "true");
P.clearStatusSkeletons();
t("skeleton: status hosts cleared",
  summaryCards.getAttribute("aria-busy") === "false" && copyCards.getAttribute("aria-busy") === "false" &&
  gpuCards.getAttribute("aria-busy") === "false" && sparkTps.getAttribute("aria-busy") === "false");

P.showModelSelectSkeleton();
t("skeleton: chat model select busy", modelSelect.getAttribute("aria-busy") === "true");
t("skeleton: chat model select shows a loading option",
  modelSelect.children.length === 1 && /Loading models/.test(modelSelect.children[0].textContent),
  modelSelect.children.length ? modelSelect.children[0].textContent : "none");

/* ---- (4) stepper ---- */
P.setWizardStep("model");
const states = stepList.children.map((li) => li.getAttribute("data-state"));
t("stepper: states follow the current step",
  JSON.stringify(states) === JSON.stringify(["done", "current", "upcoming", "upcoming"]), JSON.stringify(states));
t("stepper: exactly one aria-current=step",
  stepList.children.filter((li) => li.getAttribute("aria-current") === "step").length === 1);
t("stepper: current step is the model step",
  stepList.children[1].getAttribute("aria-current") === "step");
t("stepper: upcoming steps are disabled",
  stepList.children[2].children[0].disabled === true && stepList.children[3].children[0].disabled === true);
t("stepper: done steps stay enabled", stepList.children[0].children[0].disabled === false);

P.setWizardStep("ready");
t("stepper: ready marks all earlier steps done",
  stepList.children.map((li) => li.getAttribute("data-state")).join(",") === "done,done,done,current");
t("stepper: wizardStep() reports the current step", P.wizardStep() === "ready", P.wizardStep());

P.setWizardStep("hardware");
t("stepper: going back resets to hardware",
  stepList.children.map((li) => li.getAttribute("data-state")).join(",") === "current,upcoming,upcoming,upcoming");

/* syncWizardFromStatus derives the step from a live payload */
P.syncWizardFromStatus({ gpus: [{ card: 0 }], copies: [] });
t("stepper: gpus present -> model step", P.wizardStep() === "model", P.wizardStep());
P.syncWizardFromStatus({ gpus: [{ card: 0 }], copies: [{ up: true }] });
t("stepper: a healthy copy -> ready step", P.wizardStep() === "ready", P.wizardStep());
P.syncWizardFromStatus({ gpus: [], copies: [] });
t("stepper: empty payload -> hardware step", P.wizardStep() === "hardware", P.wizardStep());

console.log(JSON.stringify(out));
"""


def section_runtime():
    if not check("runtime: node binary is available", NODE is not None):
        return
    with tempfile.TemporaryDirectory() as tmp:
        harness = os.path.join(tmp, "harness.js")
        with open(harness, "w", encoding="utf-8") as fh:
            fh.write(HARNESS)
        proc = subprocess.run([NODE, harness, UI], capture_output=True, text=True, timeout=180)
    if proc.returncode != 0:
        check("runtime: harness ran", False, (proc.stderr or proc.stdout).strip()[:800])
        return
    check("runtime: harness ran", True)
    try:
        data = json.loads(proc.stdout.strip().splitlines()[-1])
    except (ValueError, IndexError) as exc:
        check("runtime: harness produced JSON", False, str(exc) + " :: " + proc.stdout[:400])
        return
    check("runtime: harness produced JSON", True)
    for item in data.get("checks", []):
        check(item["name"], item["ok"], item.get("detail", ""))


def main():
    print("== B-Line v1.5.13 UI polish tests ==")
    section_syntax()
    section_html()
    section_css()
    section_runtime()
    print("")
    print("%d passed, %d failed" % (len(PASSED), len(FAILED)))
    if FAILED:
        for name, detail in FAILED:
            print("  FAILED: %s  %s" % (name, detail))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
