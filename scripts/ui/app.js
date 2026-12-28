/* SPDX-License-Identifier: Apache-2.0
 * Copyright 2026 nxtlvltech. B-Line, built on Niluthon's Xenithium; Apache-2.0 (see LICENSE, NOTICE).
 *
 * B-Line core shell UI (served from GET /ui/assets/app.js):
 * auth gate, health monitor, Status, Metrics (21 SVG charts), Setup, Model Picker, Benchmark,
 * tabs, theme toggle, and shared extension hooks (window.BLineCore) for chat.js and agent.js.
 *
 * Security invariants:
 *   * Zero external URLs (the SVG namespace identifier is never fetched), zero eval,
 *     zero document.write, zero HTML sinks (all DOM built with createElement + textContent).
 *   * The API key lives ONLY in sessionStorage("bline_api_key") for this tab.
 *   * localStorage holds ONLY theme ("bline_theme") - never the API key.
 *   * Client Setup snippets carry the key FILE PATH (key_file_path) and never key content.
 */
(function () {
  "use strict";

  /* ------------------------------ endpoints & constants ------------------------------ */
  var END_MODELS = "/v1/models";
  var END_STATUS = "/ui/api/status";
  var END_PICKER = "/ui/api/models";
  var END_HEALTH = "/health";
  var END_BENCH = "/ui/api/bench";
  var END_METRICS = "/ui/api/metrics";
  var BENCH_POLL_MS = 3000;
  var POLL_MS = 2000;
  var PLACEHOLDER_KEY_PATH = "<API_KEY_FROM_FILE>";
  var PLACEHOLDER_BASE = "<API_BASE_URL>";
  var DEFAULT_KEY_CMD = "cat ~/.local/share/bline/api-key";

  /* ------------------------------------ DOM helpers ---------------------------------- */
  function $(id) { return document.getElementById(id); }
  function el(tag, cls, text) {
    var n = document.createElement(tag);
    if (cls) { n.className = cls; }
    if (text !== undefined && text !== null) { n.textContent = String(text); }
    return n;
  }
  function clearNode(node) { while (node && node.firstChild) { node.removeChild(node.firstChild); } }
  function setHidden(node, hidden) {
    if (!node) { return; }
    if (hidden) { node.setAttribute("hidden", ""); } else { node.removeAttribute("hidden"); }
  }
  function setText(node, text) { if (node) { node.textContent = (text === null || text === undefined) ? "" : String(text); } }
  function setMsg(node, text, kind) {
    if (!node) { return; }
    node.textContent = text || "";
    node.className = "msg-line" + (kind ? " " + kind : "");
  }
  function num(v, digits) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "n/a"; }
    return v.toFixed(digits === undefined ? 1 : digits);
  }
  function intStr(v) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "n/a"; }
    return String(Math.round(v));
  }
  function pct(v) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "n/a"; }
    return (v * 100).toFixed(1) + "%";
  }
  function optNum(v, digits) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "\u2014"; }
    return v.toFixed(digits === undefined ? 1 : digits);
  }
  function optInt(v) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "\u2014"; }
    return String(Math.round(v));
  }
  function optPct(v) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "\u2014"; }
    return (v * 100).toFixed(1) + "%";
  }
  function optPctDirect(v) {
    if (v === null || v === undefined || typeof v !== "number" || !isFinite(v)) { return "\u2014"; }
    return v.toFixed(1) + "%";
  }
  function isPresent(v) {
    return v !== null && v !== undefined && v !== "" && (typeof v !== "number" || isFinite(v));
  }
  function normalizeEol(text) {
    return String(text || "").replace(/\r\n/g, "\n").replace(/\r/g, "\n");
  }

  /* Clipboard with a fallback for non-secure contexts (loopback http). */
  function legacyCopy(text) {
    var ta = el("textarea", "copy-helper");
    ta.value = text;
    ta.setAttribute("readonly", "");
    ta.style.position = "fixed";
    ta.style.top = "-1000px";
    ta.style.opacity = "0";
    document.body.appendChild(ta);
    ta.select();
    var ok = false;
    try { ok = document.execCommand("copy"); } catch (err) { ok = false; }
    document.body.removeChild(ta);
    return ok;
  }
  function copyText(text, btn) {
    function feedback(okFlag) {
      if (btn) {
        btn.textContent = okFlag ? "Copied" : "Copy failed";
        setTimeout(function () { btn.textContent = btn.getAttribute("data-label") || "Copy"; }, 1600);
      }
      /* v1.5.13: copy confirmation toast (auto-dismiss, no Undo needed for a clipboard write). */
      if (typeof blineToast === "function") {
        blineToast(okFlag ? "Copied to clipboard." : "Copy failed - select the text and copy it manually.",
          { kind: okFlag ? "success" : "error", durationMs: okFlag ? 2200 : 6000 });
      }
    }
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(text).then(function () { feedback(true); },
        function () { feedback(legacyCopy(text)); });
    } else {
      feedback(legacyCopy(text));
    }
  }
  function copyButton(getText, label) {
    var b = el("button", "tiny ghost", label || "Copy");
    b.type = "button";
    b.setAttribute("data-label", label || "Copy");
    b.addEventListener("click", function () { copyText(String(getText()), b); });
    return b;
  }

  /* ============================ v1.5.13 UI polish helpers ============================
     Appendix C states: toast (auto-dismiss + optional Undo), skeleton (layout-shaped
     loading placeholder, not a spinner), inline validation (check on blur, message
     under the field), progress stepper (Hardware -> Model -> Download -> Ready).
     All DOM is built with createElement + textContent: zero HTML sinks. */

  /* ---- (2) Accessible toasts ---- */
  var TOAST_MAX = 4;
  var toastSeq = 0;
  var toastLive = [];

  function toastRegion() {
    var region = $("toast-region");
    if (region) { return region; }
    region = el("div", "toast-region");
    region.id = "toast-region";
    region.setAttribute("role", "status");
    region.setAttribute("aria-live", "polite");
    region.setAttribute("aria-atomic", "false");
    if (document.body) { document.body.appendChild(region); }
    return region;
  }

  function dismissToast(node) {
    if (!node || node.__blGone) { return; }
    node.__blGone = true;
    if (node.__blTimer) { clearTimeout(node.__blTimer); node.__blTimer = null; }
    var i = toastLive.indexOf(node);
    if (i >= 0) { toastLive.splice(i, 1); }
    node.className = node.className + " leaving";
    var parent = node.parentNode;
    if (parent && typeof parent.removeChild === "function") {
      try { parent.removeChild(node); } catch (err) { /* already detached */ }
    }
  }

  function blineToast(message, opts) {
    var o = (opts && typeof opts === "object") ? opts : {};
    var kind = (o.kind === "success" || o.kind === "error") ? o.kind : "info";
    var region = toastRegion();
    if (!region) { return null; }
    var node = el("div", "toast kind-" + kind);
    node.setAttribute("role", kind === "error" ? "alert" : "status");
    node.setAttribute("aria-atomic", "true");
    node.setAttribute("data-kind", kind);
    node.__blId = ++toastSeq;

    var body = el("div", "toast-body", String(message === null || message === undefined ? "" : message));
    node.appendChild(body);

    var acts = el("div", "toast-actions");
    if (typeof o.onUndo === "function") {
      var undo = el("button", "toast-undo", o.undoLabel || "Undo");
      undo.type = "button";
      undo.addEventListener("click", function () {
        try { o.onUndo(); } catch (err) { /* isolate undo errors */ }
        dismissToast(node);
      });
      acts.appendChild(undo);
    }
    var close = el("button", "toast-close", "\u00d7");
    close.type = "button";
    close.setAttribute("aria-label", "Dismiss notification");
    close.addEventListener("click", function () { dismissToast(node); });
    acts.appendChild(close);
    node.appendChild(acts);

    region.appendChild(node);
    toastLive.push(node);
    while (toastLive.length > TOAST_MAX) { dismissToast(toastLive[0]); }

    var ms = (typeof o.durationMs === "number" && isFinite(o.durationMs)) ? o.durationMs : (kind === "error" ? 8000 : 4500);
    if (ms > 0) {
      node.__blTimer = setTimeout(function () { dismissToast(node); }, ms);
    }
    return node;
  }

  function toastCount() { return toastLive.length; }
  function clearToasts() {
    var copy = toastLive.slice();
    for (var i = 0; i < copy.length; i += 1) { dismissToast(copy[i]); }
  }

  /* ---- (3) Inline validation: check on blur, message under the field ---- */
  function fieldErrorNode(input) {
    if (!input) { return null; }
    var id = input.id ? (input.id + "-error") : "";
    var node = id ? $(id) : null;
    if (node) { return node; }
    var parent = input.parentNode;
    if (!parent) { return null; }
    node = el("p", "field-error");
    node.setAttribute("role", "alert");
    node.setAttribute("hidden", "");
    if (id) { node.id = id; }
    parent.appendChild(node);
    return node;
  }

  function setFieldError(input, message) {
    if (!input) { return false; }
    var node = fieldErrorNode(input);
    var msg = message ? String(message) : "";
    if (msg) {
      input.setAttribute("aria-invalid", "true");
      if (node) {
        node.textContent = msg;
        node.removeAttribute("hidden");
        if (node.id) { input.setAttribute("aria-describedby", node.id); }
      }
      return true;
    }
    input.removeAttribute("aria-invalid");
    if (node) {
      node.textContent = "";
      node.setAttribute("hidden", "");
    }
    return false;
  }

  function isFieldInvalid(input) {
    return !!(input && input.getAttribute && input.getAttribute("aria-invalid") === "true");
  }

  /* Wire one field: validate on blur, re-check on input once it has been marked invalid. */
  function wireFieldValidation(input, validate) {
    if (!input || typeof validate !== "function") { return; }
    input.addEventListener("blur", function () {
      setFieldError(input, validate(input.value));
    });
    input.addEventListener("input", function () {
      if (isFieldInvalid(input)) { setFieldError(input, validate(input.value)); }
    });
  }

  /* Block an invalid submit: mark every field, then move focus to the first invalid one. */
  function validateFields(pairs) {
    var firstBad = null, i, msg;
    for (i = 0; i < pairs.length; i += 1) {
      msg = pairs[i].validate(pairs[i].input ? pairs[i].input.value : "");
      setFieldError(pairs[i].input, msg);
      if (msg && !firstBad) { firstBad = pairs[i].input; }
    }
    if (firstBad && typeof firstBad.focus === "function") {
      try { firstBad.focus(); } catch (err) { /* focus blocked */ }
    }
    return !firstBad;
  }

  /* Validators shared by the Connect gate and the chat sampling fields. */
  function validateApiKey(v) {
    var s = String(v === null || v === undefined ? "" : v).trim();
    if (!s) { return "Paste the API key from ~/.local/share/bline/api-key first."; }
    if (/\s/.test(s)) { return "The key must not contain spaces or line breaks."; }
    if (s.length < 8) { return "That key looks too short - copy the whole file contents."; }
    return "";
  }
  function validateNumberRange(lo, hi, label, isInt) {
    return function (v) {
      var s = String(v === null || v === undefined ? "" : v).trim();
      if (!s) { return ""; }
      var n = Number(s);
      if (!isFinite(n)) { return label + " must be a number."; }
      if (isInt && Math.floor(n) !== n) { return label + " must be a whole number."; }
      if (n < lo || n > hi) { return label + " must be between " + lo + " and " + hi + "."; }
      return "";
    };
  }

  /* The chat sampling fields live in index.html; their validators are shared with chat.js
     through BLineCore.polish so a bad value is caught before a turn is sent. */
  var SAMPLING_FIELDS = [
    { id: "param-temperature", validate: validateNumberRange(0, 2, "Temperature", false) },
    { id: "param-top-p", validate: validateNumberRange(0, 1, "Top-p", false) },
    { id: "param-max-tokens", validate: validateNumberRange(1, 1048576, "Max tokens", true) }
  ];
  function samplingFieldPairs() {
    var pairs = [], i, node;
    for (i = 0; i < SAMPLING_FIELDS.length; i += 1) {
      node = $(SAMPLING_FIELDS[i].id);
      if (node) { pairs.push({ input: node, validate: SAMPLING_FIELDS[i].validate }); }
    }
    return pairs;
  }
  function wireSamplingValidation() {
    var pairs = samplingFieldPairs(), i;
    for (i = 0; i < pairs.length; i += 1) {
      wireFieldValidation(pairs[i].input, pairs[i].validate);
    }
  }
  /* Returns true when every sampling field is valid; focuses the first bad one otherwise. */
  function validateSamplingFields() {
    var pairs = samplingFieldPairs();
    if (!pairs.length) { return true; }
    return validateFields(pairs);
  }

  /* ---- (1) Skeletons: layout-shaped loading placeholders ---- */
  function skeletonLine(widthCls, tall) {
    return el("div", "skeleton skeleton-line" + (widthCls ? " " + widthCls : "") + (tall ? " tall" : ""));
  }
  function skeletonCard(lines) {
    var card = el("div", "skeleton-card");
    var n = lines || 3, i;
    for (i = 0; i < n; i += 1) {
      card.appendChild(skeletonLine(i === 0 ? "w-55" : (i === n - 1 ? "w-85" : "w-100"), i === 0));
    }
    return card;
  }
  function skeletonRow() {
    var row = el("div", "skeleton-row");
    row.appendChild(skeletonLine("w-40"));
    row.appendChild(skeletonLine("w-55"));
    row.appendChild(skeletonLine("w-70"));
    return row;
  }
  function skeletonStat() {
    var box = el("div", "skeleton-stat");
    box.appendChild(skeletonLine("w-40"));
    box.appendChild(skeletonLine("w-70", true));
    return box;
  }
  function skeletonGrid(kind, count) {
    var grid = el("div", "skeleton-grid" + (kind ? " " + kind : ""));
    var n = count || 4, i;
    for (i = 0; i < n; i += 1) {
      grid.appendChild(kind === "models" || kind === "copies" || kind === "sparks" ? skeletonCard(3) : skeletonStat());
    }
    return grid;
  }
  /* Render a skeleton into `host` and mark it aria-busy; returns the host. */
  function showSkeleton(host, kind, count) {
    if (!host) { return null; }
    clearNode(host);
    host.setAttribute("aria-busy", "true");
    var sr = el("span", "skeleton-sr", "Loading\u2026");
    host.appendChild(sr);
    host.appendChild(skeletonGrid(kind, count));
    return host;
  }
  function clearSkeleton(host) {
    if (!host) { return null; }
    host.setAttribute("aria-busy", "false");
    return host;
  }
  /* Monitor (Status) skeletons: stat cards, copy cards, GPU cards, sparklines.
     Each host is marked aria-busy="true" while loading and cleared after render. */
  function showStatusSkeletons() {
    var sum = $("summary-cards");
    if (sum) {
      clearNode(sum);
      sum.setAttribute("aria-busy", "true");
      sum.appendChild(el("span", "skeleton-sr", "Loading status\u2026"));
      sum.appendChild(skeletonGrid("", 6));
    }
    var cc = $("copy-cards");
    if (cc) {
      clearNode(cc);
      cc.setAttribute("aria-busy", "true");
      cc.appendChild(el("span", "skeleton-sr", "Loading copies\u2026"));
      cc.appendChild(skeletonGrid("copies", 2));
    }
    var gpu = $("gpu-cards");
    if (gpu) {
      clearNode(gpu);
      gpu.setAttribute("aria-busy", "true");
      gpu.appendChild(el("span", "skeleton-sr", "Loading cards\u2026"));
      gpu.appendChild(skeletonGrid("copies", 1));
    }
    var sparks = ["spark-tps-host", "spark-kv-host"];
    for (var i = 0; i < sparks.length; i += 1) {
      var host = $(sparks[i]);
      if (!host) { continue; }
      clearNode(host);
      host.setAttribute("aria-busy", "true");
      host.appendChild(el("span", "skeleton-sr", "Loading trend\u2026"));
      host.appendChild(skeletonLine("w-100", true));
    }
  }
  function clearStatusSkeletons() {
    var ids = ["summary-cards", "copy-cards", "gpu-cards", "spark-tps-host", "spark-kv-host"];
    for (var i = 0; i < ids.length; i += 1) { clearSkeleton($(ids[i])); }
  }

  /* ---- (4) Progress stepper: Hardware -> Model -> Download -> Ready ---- */
  var WIZARD_STEPS = ["hardware", "model", "download", "ready"];
  var wizardState = { step: "hardware", done: {} };

  function wizardStepIndex(name) {
    return WIZARD_STEPS.indexOf(String(name || ""));
  }
  function setWizardStep(name, opts) {
    var idx = wizardStepIndex(name);
    if (idx < 0) { return wizardState.step; }
    var o = (opts && typeof opts === "object") ? opts : {};
    wizardState.step = WIZARD_STEPS[idx];
    var list = $("wizard-stepper-list");
    if (!list || !list.children) { return wizardState.step; }
    var i, li, state, btn;
    for (i = 0; i < list.children.length; i += 1) {
      li = list.children[i];
      var stepName = li.getAttribute ? li.getAttribute("data-step") : null;
      if (!stepName) { continue; }
      var sIdx = wizardStepIndex(stepName);
      if (sIdx < idx) { state = "done"; }
      else if (sIdx === idx) { state = "current"; }
      else { state = "upcoming"; }
      li.setAttribute("data-state", state);
      if (state === "current") { li.setAttribute("aria-current", "step"); }
      else { li.removeAttribute("aria-current"); }
      btn = li.children && li.children[0];
      if (btn && btn.setAttribute) {
        if (state === "current") { btn.setAttribute("aria-current", "step"); }
        else { btn.removeAttribute("aria-current"); }
        btn.disabled = (state === "upcoming") && !o.allowJump;
      }
    }
    return wizardState.step;
  }
  function wizardStep() { return wizardState.step; }
  /* Derive the stepper state from the live status payload (never a fake progress bar). */
  function syncWizardFromStatus(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    var gpus = Array.isArray(p.gpus) ? p.gpus : [];
    var up = 0, i;
    for (i = 0; i < copies.length; i += 1) {
      if (copies[i] && copies[i].up === true) { up += 1; }
    }
    var step = "hardware";
    if (gpus.length > 0 || copies.length > 0) { step = "model"; }
    if (state.models && state.models.length > 0) { step = "download"; }
    if (up > 0) { step = "ready"; }
    return setWizardStep(step);
  }

  /* --------------------------------- key storage ------------------------------------
     sessionStorage("bline_api_key") is the only place the key lives in the browser.
     It is never mirrored into localStorage or IndexedDB, never logged, never placed
     in URLs, and never written to the Setup snippets or chat exports. */
  function readKey() {
    try { return sessionStorage.getItem("bline_api_key") || ""; } catch (err) { return ""; }
  }
  function storeKey(k) {
    try { sessionStorage.setItem("bline_api_key", k); return true; } catch (err) { return false; }
  }
  function wipeKey() {
    try { sessionStorage.removeItem("bline_api_key"); } catch (err) { /* storage blocked */ }
  }
  function bearer(k) {
    return { "Authorization": "Bearer " + (k === undefined ? readKey() : k) };
  }
  function redactKey(text) {
    var s = String(text || "");
    var k = readKey();
    if (k && k.length >= 4) {
      s = s.split(k).join("(redacted)");
    }
    return s;
  }

  /* ------------------------------------- state & hooks ------------------------------ */
  var state = {
    authed: false,
    models: [],
    model: "",
    history: [],
    pendingImage: null,
    status: null,
    statusOk: false,
    statusHistory: [],
    lastTurnStats: null,
    density: "clean",
    fleetView: "cards",
    fleetViewUserSet: false,
    fleetFilter: "all",
    fleetSort: "name",
    expandedCopies: {},
    arcHistoryOpen: false,
    arcHistory: [],
    inspectorOpen: false,
    activeTab: "chat",
    pollTimer: null,
    healthTimer: null,
    healthOk: null,
    healthLevel: "unknown",
    inflight: null,
    streaming: false
  };
  var STATUS_HISTORY_MAX = 60;
  var TAB_ALIASES = {
    "chat": "chat",
    "models": "models",
    "model": "models",
    "picker": "models",
    "monitor": "status",
    "fleet": "status",
    "copies": "status",
    "status": "status",
    "metrics": "metrics",
    "telemetry": "metrics",
    "charts": "metrics",
    "bench": "bench",
    "benchmark": "bench",
    "setup": "setup",
    "connect": "setup",
    "settings": "setup"
  };
  var HASH_FOR_TAB = {
    "chat": "chat",
    "models": "models",
    "status": "monitor",
    "metrics": "metrics",
    "bench": "benchmark",
    "setup": "connect"
  };
  function resolveTabAlias(raw) {
    var k = String(raw || "").replace(/^#+/, "").trim().toLowerCase();
    return Object.prototype.hasOwnProperty.call(TAB_ALIASES, k) ? TAB_ALIASES[k] : "";
  }

  var hooks = {
    onUnlock: [],
    onLock: [],
    onModelsUpdated: [],
    onModelChanged: [],
    onTabSelect: []
  };

  function registerHook(name, fn) {
    if (!hooks[name] || typeof fn !== "function") { return; }
    hooks[name].push(fn);
    if (name === "onUnlock" && state.authed) {
      try { fn(); } catch (err) { /* hook error */ }
    }
    if (name === "onModelsUpdated" && state.models.length > 0) {
      try { fn(); } catch (err) { /* hook error */ }
    }
  }
  function runHooks(name, arg) {
    var list = hooks[name] || [];
    var i;
    for (i = 0; i < list.length; i += 1) {
      try { list[i](arg); } catch (err) { /* isolate hook errors */ }
    }
  }

  /* ================================ auth gate & health ============================== */
  function setHealth(ok, label, level) {
    state.healthOk = ok;
    var resolved = level || (ok === true ? "ok" : (ok === false ? "bad" : "unknown"));
    state.healthLevel = resolved;
    var dot = $("health-dot");
    var txt = $("health-text");
    var wrap = $("health-wrap");
    var cls = (resolved === "ok" || resolved === "warn" || resolved === "bad") ? resolved : "";
    if (dot) {
      dot.className = "health-dot" + (cls ? " " + cls : "");
    }
    if (wrap) {
      wrap.className = "status-pill" + (cls ? " " + cls : "");
    }
    setText(txt, label || (resolved === "ok" ? "healthy" : (resolved === "warn" ? "pressure" : (resolved === "bad" ? "offline" : "checking"))));
  }

  function evaluateStatusHealth(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    if (!copies.length) {
      return { ok: false, level: "bad", label: "no copies" };
    }
    var upCount = 0, pressure = false, i, c, kv;
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      if (c.up === true) {
        upCount += 1;
        if (c.metrics_ok === false) { pressure = true; }
        kv = c.kv_used_perc;
        if (typeof kv === "number" && isFinite(kv) && kv >= 0.85) { pressure = true; }
      }
    }
    if (typeof p.waiting === "number" && isFinite(p.waiting) && p.waiting > 0) {
      pressure = true;
    }
    if (upCount === 0) {
      return { ok: false, level: "bad", label: "offline (0/" + copies.length + ")" };
    }
    if (upCount < copies.length) {
      return { ok: true, level: "warn", label: "degraded (" + upCount + "/" + copies.length + ")" };
    }
    if (pressure) {
      return { ok: true, level: "warn", label: "pressure (" + upCount + "/" + copies.length + ")" };
    }
    return { ok: true, level: "ok", label: "healthy (" + upCount + "/" + copies.length + ")" };
  }

  function updateHeaderModelPill() {
    var pill = $("hdr-model-pill");
    var nameEl = $("hdr-model-name");
    var spdEl = $("hdr-speed-val");
    if (!pill) { return; }
    setHidden(pill, !state.authed);
    if (!state.authed) { return; }
    var modelLabel = state.model || "\u2014";
    var safeTipModel = String(modelLabel).replace(/[\x00-\x1f\x7f]+/g, " ").slice(0, 120);
    setText(nameEl, modelLabel);
    pill.setAttribute("title", "Active model: " + safeTipModel + " (click to open Monitor)");
    var tps = null;
    if (state.status && typeof state.status.total_decode_tps === "number" && isFinite(state.status.total_decode_tps)) {
      tps = state.status.total_decode_tps;
    } else if (state.lastTurnStats && typeof state.lastTurnStats.tps === "number" && isFinite(state.lastTurnStats.tps)) {
      tps = state.lastTurnStats.tps;
    }
    setText(spdEl, tps !== null ? (tps.toFixed(1) + " tok/s") : "\u2014");
  }

  function updateStreamingControls(isStreaming) {
    state.streaming = !!isStreaming;
    var stopHdr = $("hdr-stop-btn");
    if (stopHdr) {
      stopHdr.disabled = !state.streaming;
      stopHdr.setAttribute("title", state.streaming
        ? "Stop the active generation"
        : "No active generation to stop");
    }
  }

  function checkHealth() {
    fetch(END_HEALTH, { method: "GET", cache: "no-store" }).then(function (resp) {
      if (!resp.ok) {
        setHealth(false, "no healthy copy", "bad");
      } else if (state.status && state.statusOk) {
        var ev = evaluateStatusHealth(state.status);
        setHealth(ev.ok, ev.label, ev.level);
      } else {
        setHealth(true, "endpoint up", "ok");
      }
    }).catch(function () {
      setHealth(false, "endpoint unreachable", "bad");
    });
  }

  /* ---- per-model reasoning levels, vision capability, and context window ---- */
  function modelIdOf(m) {
    if (typeof m === "string") { return m; }
    if (m && typeof m.id === "string") { return m.id; }
    return "";
  }
  function indexOfId(id) {
    var i;
    for (i = 0; i < state.models.length; i += 1) {
      if (modelIdOf(state.models[i]) === id) { return i; }
    }
    return -1;
  }
  function currentModelObj(modelOrId) {
    if (modelOrId && typeof modelOrId === "object") { return modelOrId; }
    var id = typeof modelOrId === "string" ? modelOrId : state.model;
    var idx = indexOfId(id);
    if (idx >= 0) { return state.models[idx]; }
    return id ? { id: id } : null;
  }
  function effortsForModel(modelOrId) {
    var m = currentModelObj(modelOrId);
    if (m && Array.isArray(m.reasoning_efforts)) {
      if (m.reasoning_efforts.length === 0) {
        return { mode: "toggle", levels: ["off", "on"], def: "on" };
      }
      var list = [], i, v;
      for (i = 0; i < m.reasoning_efforts.length; i += 1) {
        v = String(m.reasoning_efforts[i] || "").trim();
        if (v && list.indexOf(v) < 0) { list.push(v); }
      }
      if (list.length) {
        var def = (typeof m.default_reasoning_effort === "string" && list.indexOf(m.default_reasoning_effort) >= 0)
          ? m.default_reasoning_effort
          : (list.indexOf("high") >= 0 ? "high" : list[list.length - 1]);
        return { mode: "effort", levels: list, def: def };
      }
    }
    var id = modelIdOf(m).toLowerCase();
    if (/qwen3[._-]?8|qwen3[._-]?5|swift15/.test(id)) {
      return { mode: "effort", levels: ["off", "low", "medium", "xhigh"], def: "xhigh" };
    }
    if (/nanbeige|flint/.test(id)) {
      return { mode: "toggle", levels: ["off", "on"], def: "on" };
    }
    return { mode: "effort", levels: ["off", "low", "high", "xhigh"], def: "high" };
  }
  function modelSupportsVision(modelOrId) {
    var m = currentModelObj(modelOrId);
    var arch = m && m.architecture;
    var mods = arch && Array.isArray(arch.input_modalities) ? arch.input_modalities : [];
    return mods.indexOf("image") >= 0;
  }
  function maxModelLenForModel(modelOrId) {
    var m = currentModelObj(modelOrId);
    if (!m || typeof m !== "object") { return null; }
    var cand = [m.max_model_len, m.context_length, m.max_context_length];
    var i, v;
    for (i = 0; i < cand.length; i += 1) {
      v = cand[i];
      if (typeof v === "number" && isFinite(v) && v > 0) { return Math.floor(v); }
    }
    return null;
  }

  /* v1.5.13: the chat model <select> shows a skeleton option while the catalog loads. */
  function showModelSelectSkeleton() {
    var sel = $("model-select");
    if (!sel) { return; }
    clearNode(sel);
    sel.setAttribute("aria-busy", "true");
    var opt = el("option", "skeleton", "Loading models\u2026");
    opt.value = "";
    sel.appendChild(opt);
  }

  function populateModels(list) {
    state.models = Array.isArray(list) ? list : [];
    var sel = $("model-select");
    if (sel) {
      clearNode(sel);
      sel.setAttribute("aria-busy", "false");
      var i, id;
      for (i = 0; i < state.models.length; i += 1) {
        id = modelIdOf(state.models[i]);
        if (!id) { continue; }
        sel.appendChild(el("option", null, id));
      }
      if (state.models.length === 0) {
        sel.appendChild(el("option", null, "(no models reported)"));
        state.model = "";
      } else {
        if (!state.model || indexOfId(state.model) < 0) { state.model = modelIdOf(state.models[0]); }
        sel.value = state.model;
      }
    }
    runHooks("onModelsUpdated");
    updateHeaderModelPill();
    updateInspector();
    renderModelTable();
  }

  function renderModelTable() {
    var wrap = $("model-list-wrap");
    if (!wrap) { return; }
    clearNode(wrap);
    if (state.models.length === 0) {
      wrap.appendChild(el("p", "muted", "No models returned by " + END_MODELS + "."));
      return;
    }
    var table = el("table", "models");
    var thead = el("thead");
    var hrow = el("tr");
    hrow.appendChild(el("th", null, "Model id"));
    hrow.appendChild(el("th", null, "Context"));
    hrow.appendChild(el("th", null, "Owned by"));
    hrow.appendChild(el("th", null, "Created"));
    thead.appendChild(hrow);
    table.appendChild(thead);
    var tbody = el("tbody");
    var i, m, tr, ml;
    for (i = 0; i < state.models.length; i += 1) {
      m = state.models[i];
      tr = el("tr");
      tr.appendChild(el("td", "mono", modelIdOf(m) || "?"));
      ml = maxModelLenForModel(m);
      tr.appendChild(el("td", "mono", ml ? groupDigits(ml, 0) : "-"));
      tr.appendChild(el("td", null, (m && m.owned_by) ? String(m.owned_by) : "-"));
      tr.appendChild(el("td", null, (m && m.created) ? String(m.created) : "-"));
      tbody.appendChild(tr);
    }
    table.appendChild(tbody);
    wrap.appendChild(table);
  }

  function verifyAndUnlock(key, opts) {
    var notify = !!(opts && opts.notify);
    var btn = $("connect-btn");
    if (btn) { btn.disabled = true; }
    setMsg($("gate-msg"), "Checking the key against " + END_MODELS + " ...", null);
    showModelSelectSkeleton();

    fetch(END_MODELS, { method: "GET", headers: bearer(key), cache: "no-store" }).then(function (resp) {
      if (resp.status === 401 || resp.status === 403) {
        setHealth(true, "key rejected", "warn");
        populateModels([]);
        setMsg($("gate-msg"), "That key was rejected (HTTP " + resp.status + "). Re-enter the key from " +
          "~/.local/share/bline/api-key (cat ~/.local/share/bline/api-key) - do not add quotes or spaces.", "bad");
        blineToast("That key was rejected (HTTP " + resp.status + ").", { kind: "error" });
        if (btn) { btn.disabled = false; }
        return null;
      }
      if (!resp.ok) {
        setHealth(false, "endpoint error");
        populateModels([]);
        setMsg($("gate-msg"), "Endpoint returned HTTP " + resp.status + " on " + END_MODELS + ".", "bad");
        blineToast("The endpoint returned HTTP " + resp.status + " on " + END_MODELS + ".", { kind: "error" });
        if (btn) { btn.disabled = false; }
        return null;
      }
      return resp.json().then(function (data) {
        var list = (data && Array.isArray(data.data)) ? data.data : [];
        storeKey(key);
        state.authed = true;
        populateModels(list);
        enterApp();
        setHealth(true, "endpoint up");
        startPolling();
        checkStatusOnce();
        refreshModels();
        mxStart();
        /* v1.5.13: connect confirmation toast on interactive connect only (no noise on reload/auto-unlock). */
        if (notify) {
          blineToast("Connected to " + END_MODELS + " \u00b7 " + state.models.length +
            " model" + (state.models.length === 1 ? "" : "s") + " available.", { kind: "success" });
        }
      });
    }).catch(function () {
      setHealth(false, "endpoint unreachable");
      populateModels([]);
      setMsg($("gate-msg"), "Cannot reach this B-Line endpoint. Check that B-Line is running " +
        "(scripts/bline-ctl.sh status) and reload.", "bad");
      blineToast("Cannot reach this B-Line endpoint. Is B-Line running?", { kind: "error" });
      if (btn) { btn.disabled = false; }
    });
  }

  function enterApp() {
    setHidden($("auth-gate"), true);
    setHidden($("app"), false);
    setHidden($("lock-btn"), false);
    setHidden($("hdr-ops-group"), false);
    updateHeaderModelPill();
    updateStreamingControls(false);
    updateInspector();
    var btn = $("connect-btn");
    if (btn) { btn.disabled = false; }
    var input = $("key-input");
    if (input) { input.value = ""; }
    runHooks("onUnlock");
  }

  function lockDown() {
    runHooks("onLock");
    stopPolling();
    resetMetrics();
    wipeKey();
    state.authed = false;
    state.models = [];
    state.model = "";
    state.history = [];
    state.pendingImage = null;
    state.status = null;
    state.statusOk = false;
    state.statusHistory = [];
    state.arcHistory = [];
    state.expandedCopies = {};
    state.fleetViewUserSet = false;
    state.fleetFilter = "all";
    state.fleetSort = "name";
    state.arcHistoryOpen = false;
    state.lastTurnStats = null;
    setInspectorOpen(false);
    updateStreamingControls(false);
    updateHeaderModelPill();
    pk.data = null;
    pk.filter = "all";
    renderPicker();
    setMsg($("models-msg"), "", null);
    setText($("models-stamp"), "");
    populateModels([]);
    clearNode($("summary-cards"));
    clearNode($("arc-telemetry-strip"));
    clearNode($("arc-secondary-bar"));
    clearNode($("copy-cards"));
    clearNode($("fleet-table-wrap"));
    setText($("fleet-summary-line"), "\u2014");
    clearNode($("gpu-cards"));
    clearNode($("client-card-grid"));
    clearNode($("spark-tps-host"));
    clearNode($("spark-kv-host"));
    setText($("spark-tps-val"), "\u2014");
    setText($("spark-kv-val"), "\u2014");
    setText($("spark-tps-meta"), "Waiting for samples\u2026");
    setText($("spark-kv-meta"), "Waiting for samples\u2026");
    clearNode($("setup-meta"));
    clearNode($("setup-snippets"));
    setHidden($("app"), true);
    setHidden($("lock-btn"), true);
    setHidden($("hdr-ops-group"), true);
    setHidden($("auth-gate"), false);
    var btn = $("connect-btn");
    if (btn) { btn.disabled = false; }
    setMsg($("gate-msg"), "Locked. The key was removed from this tab.", null);
    /* v1.5.13: the wizard restarts at Hardware once the key is gone. */
    setWizardStep("hardware");
    clearToasts();
    checkHealth();
  }

  function httpErrorText(status, bodyText) {
    var detail = "";
    if (bodyText) {
      try {
        var j = JSON.parse(bodyText);
        if (j && j.error && j.error.message) { detail = String(j.error.message); }
      } catch (err) { detail = String(bodyText).slice(0, 200); }
    }
    if (status === 401) { return "401 unauthorized - the key is wrong or was rotated."; }
    if (status === 403) { return "403 forbidden - this key may not use the endpoint."; }
    if (status === 429) { return "429 all copies are at capacity - try again in a moment."; }
    if (status === 503) { return "503 no healthy copy right now - check the Status tab."; }
    return "HTTP " + status + (detail ? " - " + detail : "");
  }

  /* ===================== status dashboard + client setup ==================== */
  /* c643 F4: only the Status tab needs the 2 s /ui/api/status poll. That route reads every GPU's hwmon
     registers, so polling it from Chat / Metrics / Setup / Models / Benchmark wakes cards that would
     otherwise sit in PCIe D3. The one-shot checkStatusOnce() (unlock, tab switch to Status or Setup)
     and the 10 s /health header check are untouched -- Setup and the header still learn api_base_url
     and key_file_path, and the header still knows the endpoint is up. */
  function statusTabActive() {
    var panel = $("panel-status");
    if (panel && !panel.hasAttribute("hidden")) { return true; }
    var tab = $("tab-status");
    return !!(tab && tab.getAttribute("aria-selected") === "true");
  }
  function startPolling() {
    /* c643 F4: the 2 s poll reads every GPU's hwmon registers, so it is armed ONLY while the
       Status tab is the active tab. Unlock and visibilitychange on Chat / Metrics / Setup /
       Models / Benchmark never even schedule the idle timer; selectTab("status") and the
       visibilitychange re-arm (below) cover the moments the poll must run. */
    if (!statusTabActive()) { return; }
    if (state.pollTimer) { return; }
    state.pollTimer = setTimeout(pollTick, POLL_MS);
  }
  function stopPolling() {
    if (state.pollTimer) { clearTimeout(state.pollTimer); state.pollTimer = null; }
  }
  function pollTick() {
    state.pollTimer = null;
    if (!state.authed) { return; }
    if (document.hidden) { return; }
    if (!statusTabActive()) { return; }
    checkStatusOnce(function () {
      if (state.authed && !document.hidden && statusTabActive()) { state.pollTimer = setTimeout(pollTick, POLL_MS); }
    });
  }

  function checkStatusOnce(done) {
    /* v1.5.13: layout-shaped skeletons on the first load only (a 2 s poll must not flash). */
    if (!state.status) { showStatusSkeletons(); }
    fetch(END_STATUS, { headers: bearer(), cache: "no-store" }).then(function (resp) {
      if (resp.status === 401) {
        state.statusOk = false;
        clearStatusSkeletons();
        setMsg($("status-msg"), "401 on " + END_STATUS + " - lock and re-enter the key.", "bad");
        if (done) { done(); }
        return null;
      }
      if (!resp.ok) {
        state.statusOk = false;
        clearStatusSkeletons();
        setMsg($("status-msg"), "Status endpoint returned HTTP " + resp.status +
          " on " + END_STATUS + ".", "warn");
        if (done) { done(); }
        return null;
      }
      return resp.json().then(function (payload) {
        state.status = payload;
        state.statusOk = true;
        var hv = evaluateStatusHealth(payload);
        setHealth(hv.ok, hv.label, hv.level);
        recordStatusSample(payload);
        setMsg($("status-msg"), "Live \u00b7 polled every 2 s \u00b7 schema v" +
          ((payload && payload.schema_version) !== undefined ? payload.schema_version : "?"), null);
        updateHeaderModelPill();
        updateInspector();
        renderStatus(payload);
        renderSetupPanel(payload);
        syncWizardFromStatus(payload);
        if (done) { done(); }
      });
    }).catch(function () {
      state.statusOk = false;
      clearStatusSkeletons();
      setMsg($("status-msg"), "Cannot reach " + END_STATUS + " - the UI is being served without the " +
        "status endpoint, or the endpoint went down.", "warn");
      if (done) { done(); }
    });
  }

  function statCard(key, value, unit) {
    var c = el("div", "card stat");
    c.appendChild(el("div", "k", key));
    c.appendChild(el("div", "v", value));
    if (unit) { c.appendChild(el("div", "u", unit)); }
    return c;
  }

  function recordStatusSample(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    var tps = (typeof p.total_decode_tps === "number" && isFinite(p.total_decode_tps)) ? p.total_decode_tps : null;
    var kvUsed = 0, kvPool = 0, running = 0, slots = 0, hasKv = false, hasSlots = false, i, c;
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      if (typeof c.kv_used_tokens === "number" && isFinite(c.kv_used_tokens)) { kvUsed += c.kv_used_tokens; hasKv = true; }
      if (typeof c.kv_pool_tokens === "number" && isFinite(c.kv_pool_tokens)) { kvPool += c.kv_pool_tokens; }
      if (typeof c.running === "number" && isFinite(c.running)) { running += c.running; hasSlots = true; }
      if (typeof c.slots === "number" && isFinite(c.slots)) { slots += c.slots; }
    }
    var kvPct = null;
    if (hasKv && kvPool > 0) {
      kvPct = (kvUsed / kvPool) * 100;
    } else if (copies.length === 1 && typeof copies[0].kv_used_perc === "number" && isFinite(copies[0].kv_used_perc)) {
      kvPct = copies[0].kv_used_perc * 100;
    }
    var sample = {
      t: Date.now() / 1000,
      tps: tps,
      kv_pct: kvPct,
      running: hasSlots ? running : null,
      slots: slots > 0 ? slots : null
    };
    state.statusHistory.push(sample);
    if (state.statusHistory.length > STATUS_HISTORY_MAX) {
      state.statusHistory.shift();
    }
    recordArcSample(p);
  }

  function classifyCopyStatus(c) {
    var copy = (c && typeof c === "object") ? c : {};
    var st = copy.state ? String(copy.state).toLowerCase() : "";
    if (copy.up !== true) {
      if (st === "sleeping" || st === "waking") { return "pressure"; }
      return "down";
    }
    if (copy.metrics_ok === false) { return "pressure"; }
    if (typeof copy.kv_used_perc === "number" && isFinite(copy.kv_used_perc) && copy.kv_used_perc >= 0.85) { return "pressure"; }
    if (typeof copy.waiting === "number" && isFinite(copy.waiting) && copy.waiting > 0) { return "pressure"; }
    if (copy.pressure_band && String(copy.pressure_band).toLowerCase() !== "nominal") { return "pressure"; }
    return "healthy";
  }

  function statusClassFor(statusKey) {
    if (statusKey === "healthy") { return "st-ok"; }
    if (statusKey === "pressure") { return "st-warn"; }
    return "st-bad";
  }

  function computeArcAggregates(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    var tokSteps = [], specAccs = [], expHits = [], pfxHits = [];
    var spillRam = 0, spillNvme = 0, hasSpillBytes = false;
    var spillSaves = 0, hasSpillSaves = false;
    var prefillSum = 0, hasPrefill = false;
    var decodeSum = (typeof p.total_decode_tps === "number" && isFinite(p.total_decode_tps)) ? p.total_decode_tps : null;
    var drafterNames = [], pressureBands = [], i, c, pv, pf;
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      if (c.up !== true) { continue; }
      if (typeof c.tok_per_step === "number" && isFinite(c.tok_per_step)) { tokSteps.push(c.tok_per_step); }
      if (typeof c.spec_accept_pct === "number" && isFinite(c.spec_accept_pct)) { specAccs.push(c.spec_accept_pct); }
      if (typeof c.expert_cache_hit_pct === "number" && isFinite(c.expert_cache_hit_pct)) { expHits.push(c.expert_cache_hit_pct); }
      else if (typeof c.expert_cache_hit_rate === "number" && isFinite(c.expert_cache_hit_rate)) { expHits.push(c.expert_cache_hit_rate * 100); }
      if (typeof c.prefix_hit_rate === "number" && isFinite(c.prefix_hit_rate)) { pfxHits.push(c.prefix_hit_rate * 100); }
      else if (typeof c.prefix_hit_pct === "number" && isFinite(c.prefix_hit_pct)) { pfxHits.push(c.prefix_hit_pct); }
      if (typeof c.spill_ram_gib === "number" && isFinite(c.spill_ram_gib)) { spillRam += c.spill_ram_gib; hasSpillBytes = true; }
      if (typeof c.spill_nvme_gib === "number" && isFinite(c.spill_nvme_gib)) { spillNvme += c.spill_nvme_gib; hasSpillBytes = true; }
      if (typeof c.spill_saves === "number" && isFinite(c.spill_saves)) { spillSaves += c.spill_saves; hasSpillSaves = true; }
      pf = isPresent(c.prefill_tps) ? c.prefill_tps : (isPresent(c.prompt_tps) ? c.prompt_tps : null);
      if (typeof pf === "number" && isFinite(pf)) { prefillSum += pf; hasPrefill = true; }
      if (typeof c.drafter_name === "string" && c.drafter_name && drafterNames.indexOf(c.drafter_name) < 0) { drafterNames.push(c.drafter_name); }
      pv = c.pressure_band || c.never_oom_status || c.oom_guard;
      if (typeof pv === "string" && pv && pressureBands.indexOf(pv) < 0) { pressureBands.push(pv); }
    }
    var avg = function (arr) {
      if (!arr.length) { return null; }
      var s = 0; for (var k = 0; k < arr.length; k += 1) { s += arr[k]; }
      return s / arr.length;
    };
    return {
      tsAvg: avg(tokSteps),
      saAvg: avg(specAccs),
      exAvg: avg(expHits),
      pfAvg: avg(pfxHits),
      spillRam: spillRam,
      spillNvme: spillNvme,
      hasSpillBytes: hasSpillBytes,
      spillSaves: spillSaves,
      hasSpillSaves: hasSpillSaves,
      prefillSum: prefillSum,
      hasPrefill: hasPrefill,
      decodeSum: decodeSum,
      drafterNames: drafterNames,
      pressureBands: pressureBands
    };
  }

  function recordArcSample(payload) {
    var agg = computeArcAggregates(payload);
    state.arcHistory.push({
      t: Date.now() / 1000,
      tok_per_step: agg.tsAvg,
      expert_pct: agg.exAvg,
      prefix_pct: agg.pfAvg,
      spill_gib: agg.hasSpillBytes ? (agg.spillRam + agg.spillNvme) : null
    });
    if (state.arcHistory.length > STATUS_HISTORY_MAX) {
      state.arcHistory.shift();
    }
  }

  function renderStatus(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    var upCount = 0, totalRunning = 0, totalSlots = 0, hasRun = false, hasSlots = false;
    var kvUsed = 0, kvPool = 0, hasKv = false, i, c;
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      if (c.up === true) { upCount += 1; }
      if (typeof c.running === "number" && isFinite(c.running)) { totalRunning += c.running; hasRun = true; }
      if (typeof c.slots === "number" && isFinite(c.slots)) { totalSlots += c.slots; hasSlots = true; }
      if (typeof c.kv_used_tokens === "number" && isFinite(c.kv_used_tokens)) { kvUsed += c.kv_used_tokens; hasKv = true; }
      if (typeof c.kv_pool_tokens === "number" && isFinite(c.kv_pool_tokens)) { kvPool += c.kv_pool_tokens; }
    }
    var kvPctStr = (hasKv && kvPool > 0) ? optPctDirect((kvUsed / kvPool) * 100) : "\u2014";
    var slotsStr = (hasRun || hasSlots) ? ((hasRun ? String(Math.round(totalRunning)) : "\u2014") + " / " + (hasSlots ? String(Math.round(totalSlots)) : "\u2014")) : "\u2014";

    var sum = $("summary-cards");
    if (sum) {
      clearNode(sum);
      sum.appendChild(statCard("Mode", p.mode ? String(p.mode) : "\u2014", ""));
      sum.appendChild(statCard("Healthy copies", upCount + " / " + copies.length, ""));
      sum.appendChild(statCard("Total decode", optNum(p.total_decode_tps, 1), "tok/s"));
      sum.appendChild(statCard("Active slots", slotsStr, "running / total"));
      sum.appendChild(statCard("Waiting queue", optInt(p.waiting), "requests"));
      sum.appendChild(statCard("KV pool", kvPctStr, kvPool > 0 ? (optInt(kvUsed) + " / " + optInt(kvPool) + " tok") : ""));
    }

    renderArcTelemetry(p);
    renderArcLiveHistory();
    renderStatusSparklines();

    if (!state.fleetViewUserSet && copies.length > 4) {
      state.fleetView = "table";
    }
    renderFleetSummaryAndToolbar(copies);
    var shownCopies = filterAndSortCopies(copies);

    var cc = $("copy-cards");
    if (cc) {
      clearNode(cc);
      if (shownCopies.length === 0) {
        cc.appendChild(el("p", "muted", copies.length ? "No copies match the active filter." : "No copies reported by this endpoint."));
      }
      for (i = 0; i < shownCopies.length; i += 1) { cc.appendChild(renderCopyCard(shownCopies[i])); }
    }

    renderFleetTable(shownCopies);
    applyFleetView();
    renderGpuSection(p.gpus);
    /* v1.5.13: every host above has real content now - drop aria-busy. */
    clearStatusSkeletons();
  }

  function renderFleetSummaryAndToolbar(copies) {
    var healthy = 0, pressure = 0, down = 0, totalSlots = 0, hasSlots = false, i, c, st;
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      st = classifyCopyStatus(c);
      if (st === "healthy") { healthy += 1; }
      else if (st === "pressure") { pressure += 1; }
      else { down += 1; }
      if (typeof c.slots === "number" && isFinite(c.slots)) { totalSlots += c.slots; hasSlots = true; }
    }
    var parts = [
      healthy + " healthy",
      pressure + " under pressure",
      down + " down"
    ];
    if (hasSlots) { parts.push(Math.round(totalSlots) + " slots total"); }
    setText($("fleet-summary-line"), parts.join(" \u00b7 "));
    var pillsHost = $("fleet-filter-pills");
    if (pillsHost && pillsHost.children) {
      for (i = 0; i < pillsHost.children.length; i += 1) {
        var b = pillsHost.children[i];
        var f = b.getAttribute ? b.getAttribute("data-fleet-filter") : null;
        if (f) { b.setAttribute("aria-pressed", f === state.fleetFilter ? "true" : "false"); }
      }
    }
    var sortSel = $("fleet-sort-select");
    if (sortSel && sortSel.value !== state.fleetSort) { sortSel.value = state.fleetSort; }
  }

  function filterAndSortCopies(copies) {
    var list = Array.isArray(copies) ? copies.slice() : [];
    var filtered = [];
    var i, st;
    for (i = 0; i < list.length; i += 1) {
      st = classifyCopyStatus(list[i]);
      if (state.fleetFilter === "all" || st === state.fleetFilter) {
        filtered.push(list[i]);
      }
    }
    var rank = { "down": 0, "pressure": 1, "healthy": 2 };
    filtered.sort(function (a, b) {
      var mode = state.fleetSort;
      if (mode === "decode") {
        var da = (typeof a.decode_tps === "number" && isFinite(a.decode_tps)) ? a.decode_tps : -1;
        var db = (typeof b.decode_tps === "number" && isFinite(b.decode_tps)) ? b.decode_tps : -1;
        return db - da;
      }
      if (mode === "queue") {
        var qa = (typeof a.waiting === "number" && isFinite(a.waiting)) ? a.waiting : -1;
        var qb = (typeof b.waiting === "number" && isFinite(b.waiting)) ? b.waiting : -1;
        return qb - qa;
      }
      if (mode === "status") {
        return (rank[classifyCopyStatus(a)] || 9) - (rank[classifyCopyStatus(b)] || 9);
      }
      return String(a.name || "").localeCompare(String(b.name || ""));
    });
    return filtered;
  }

  function setFleetFilter(filter) {
    state.fleetFilter = (filter === "healthy" || filter === "pressure" || filter === "down") ? filter : "all";
    if (state.status) { renderStatus(state.status); }
  }

  function setFleetSort(sortBy) {
    state.fleetSort = (sortBy === "decode" || sortBy === "queue" || sortBy === "status") ? sortBy : "name";
    if (state.status) { renderStatus(state.status); }
  }

  function toggleCopyExpanded(name) {
    var k = String(name || "");
    if (!k) { return; }
    state.expandedCopies[k] = !state.expandedCopies[k];
    if (state.status) { renderStatus(state.status); }
  }

  function arcHeroTile(k, v, u, alt) {
    var t = el("div", alt ? "arc-hero-tile alt" : "arc-hero-tile");
    t.appendChild(el("div", "k", k));
    t.appendChild(el("div", "v", v));
    if (u) { t.appendChild(el("div", "u", u)); }
    return t;
  }

  function renderArcTelemetry(payload) {
    var strip = $("arc-telemetry-strip");
    if (!strip) { return; }
    clearNode(strip);
    var p = (payload && typeof payload === "object") ? payload : {};
    var copies = Array.isArray(p.copies) ? p.copies : [];
    var agg = computeArcAggregates(p);
    var drafterLabel = agg.drafterNames.length ? agg.drafterNames.join(", ") : "DBlaze / DFly";
    strip.appendChild(arcHeroTile(drafterLabel,
      agg.tsAvg !== null ? (agg.tsAvg.toFixed(2) + " tok/step") : "\u2014",
      agg.saAvg !== null ? (agg.saAvg.toFixed(1) + "% accept") : "awaiting drafter metrics", false));
    strip.appendChild(arcHeroTile("Expert Cache Hit",
      agg.exAvg !== null ? (agg.exAvg.toFixed(1) + "%") : "\u2014",
      agg.exAvg !== null ? "hot experts in VRAM" : "not reported by copy", true));
    strip.appendChild(arcHeroTile("KV Prefix Hit",
      agg.pfAvg !== null ? (agg.pfAvg.toFixed(1) + "%") : "\u2014",
      agg.pfAvg !== null ? "reused prompt tokens" : "no prefix data", false));
    strip.appendChild(arcHeroTile("RAM / NVMe Spill",
      agg.hasSpillBytes ? (agg.spillRam.toFixed(1) + " / " + agg.spillNvme.toFixed(1) + " GiB") : (agg.hasSpillSaves ? (String(Math.round(agg.spillSaves)) + " saves") : "\u2014"),
      agg.hasSpillBytes ? (agg.hasSpillSaves ? (String(Math.round(agg.spillSaves)) + " saves") : "tiered KV spill") : "no spill reported", true));

    var sec = $("arc-secondary-bar");
    if (sec) {
      clearNode(sec);
      var oomTxt = agg.pressureBands.length ? agg.pressureBands[0] : "\u2014";
      var oomSub = agg.pressureBands.length ? "" : "";
      if (!agg.pressureBands.length && copies.length) {
        var maxKv = 0, anyKv = false, i, c;
        for (i = 0; i < copies.length; i += 1) {
          c = copies[i] || {};
          if (c.up === true && typeof c.kv_used_perc === "number" && isFinite(c.kv_used_perc)) {
            anyKv = true;
            if (c.kv_used_perc > maxKv) { maxKv = c.kv_used_perc; }
          }
        }
        if (anyKv) {
          oomTxt = maxKv >= 0.9 ? "high" : (maxKv >= 0.75 ? "elevated" : "nominal");
          oomSub = " (from KV " + (maxKv * 100).toFixed(0) + "%)";
        }
      }
      var pfSpan = el("span", null, "Prefill / Decode: ");
      pfSpan.appendChild(el("b", null, (agg.hasPrefill ? optNum(agg.prefillSum, 0) : "\u2014") + " / " + (agg.decodeSum !== null ? optNum(agg.decodeSum, 1) : "\u2014") + " tok/s"));
      sec.appendChild(pfSpan);
      sec.appendChild(el("span", "footer-sep", "\u00b7"));
      var prSpan = el("span", null, "Pressure band: ");
      prSpan.appendChild(el("b", null, oomTxt + oomSub));
      sec.appendChild(prSpan);
    }
  }

  function renderArcLiveHistory() {
    var drawer = $("arc-history-drawer");
    var btn = $("arc-history-toggle");
    setHidden(drawer, !state.arcHistoryOpen);
    if (btn) {
      btn.setAttribute("aria-expanded", state.arcHistoryOpen ? "true" : "false");
      setText(btn, state.arcHistoryOpen ? "Hide Live History" : "Expand Live History");
    }
    if (!drawer || !state.arcHistoryOpen) { return; }
    var hist = state.arcHistory || [];
    var specs = [
      ["tok_per_step", "ah-tps-host", "ah-tps-val", "ah-tps-meta", " tok/step", 2, false, null],
      ["expert_pct", "ah-exp-host", "ah-exp-val", "ah-exp-meta", "%", 1, true, 100],
      ["prefix_pct", "ah-pfx-host", "ah-pfx-val", "ah-pfx-meta", "%", 1, false, 100],
      ["spill_gib", "ah-spl-host", "ah-spl-val", "ah-spl-meta", " GiB", 2, true, null]
    ];
    for (var si = 0; si < specs.length; si += 1) {
      var sp = specs[si];
      var vals = [];
      for (var hi = 0; hi < hist.length; hi += 1) {
        var v = hist[hi] ? hist[hi][sp[0]] : null;
        if (typeof v === "number" && isFinite(v)) { vals.push(v); }
      }
      var res = drawSparklineSvg($(sp[1]), vals, sp[6], sp[7]);
      setText($(sp[2]), res ? (res.last.toFixed(sp[5]) + sp[4]) : "\u2014");
      setText($(sp[3]), vals.length >= 2
        ? (res.count + " samples \u00b7 min " + res.min.toFixed(sp[5]) + " \u00b7 max " + res.max.toFixed(sp[5]))
        : "Collecting samples\u2026");
    }
  }

  function toggleArcHistory(forceOpen) {
    state.arcHistoryOpen = (typeof forceOpen === "boolean") ? forceOpen : !state.arcHistoryOpen;
    renderArcLiveHistory();
  }

  function formatCardsLabel(cardsVal) {
    if (Array.isArray(cardsVal) && cardsVal.length) { return cardsVal.join(", "); }
    if (typeof cardsVal === "string" && cardsVal.trim()) { return cardsVal.trim(); }
    return "";
  }

  function applyFleetView() {
    var isTable = state.fleetView === "table";
    setHidden($("copy-cards"), isTable);
    setHidden($("fleet-table-wrap"), !isTable);
    var bc = $("fleet-view-cards"), bt = $("fleet-view-table");
    if (bc) { bc.setAttribute("aria-pressed", isTable ? "false" : "true"); }
    if (bt) { bt.setAttribute("aria-pressed", isTable ? "true" : "false"); }
  }

  function setFleetView(view, fromUser) {
    state.fleetView = view === "table" ? "table" : "cards";
    if (fromUser) { state.fleetViewUserSet = true; }
    applyFleetView();
  }

  function renderCopyCard(c) {
    var copy = (c && typeof c === "object") ? c : {};
    var stKey = classifyCopyStatus(copy);
    var card = el("div", "card copy-card " + statusClassFor(stKey));

    var head = el("div", "copy-head");
    head.appendChild(el("strong", null, copy.name ? String(copy.name) : "copy"));
    var copyState = copy.state ? String(copy.state).toLowerCase() : "";
    var badgeCls = stKey === "healthy" ? "up" : (stKey === "pressure" ? "warn" : "down");
    var badgeTxt = stKey === "healthy" ? "healthy" : (copyState || stKey);
    head.appendChild(el("span", "badge " + badgeCls, badgeTxt));
    if (copy.up === true && copy.metrics_ok !== true) {
      head.appendChild(el("span", "badge warn", "metrics unavailable"));
    }
    if (copy.model) {
      head.appendChild(el("span", "badge info", String(copy.model)));
    }
    var cardLbl = formatCardsLabel(copy.cards);
    if (cardLbl) {
      head.appendChild(el("span", "badge", "cards " + cardLbl));
    }
    card.appendChild(head);

    if (copy.up !== true) {
      if (copy.last_error) { card.appendChild(el("div", "err-line", String(copy.last_error))); }
      card.appendChild(el("div", "kv-text", "url: " + (copy.url ? String(copy.url) : "\u2014")));
      return card;
    }

    if (copy.metrics_ok !== true) {
      card.appendChild(el("div", "kv-text",
        "decode \u2014 \u00b7 kv \u2014 \u00b7 prefix \u2014 (scrape failed for this copy)"));
      if (copy.last_error) { card.appendChild(el("div", "err-line", String(copy.last_error))); }
      return card;
    }

    var grid = el("div", "copy-stats-grid");
    grid.appendChild(statCard("Decode", optNum(copy.decode_tps, 1), "tok/s"));
    var prefillVal = isPresent(copy.prefill_tps) ? copy.prefill_tps : (isPresent(copy.prompt_tps) ? copy.prompt_tps : null);
    if (prefillVal !== null || state.density === "pro") {
      grid.appendChild(statCard("Prefill", optNum(prefillVal, 0), "tok/s"));
    }
    grid.appendChild(statCard("Slots", optInt(copy.running) + " / " + optInt(copy.slots),
      "inflight " + optInt(copy.inflight)));
    if (isPresent(copy.waiting) || state.density === "pro") {
      grid.appendChild(statCard("Queue", optInt(copy.waiting), "waiting"));
    }
    var memVal = isPresent(copy.vram_used_gib) ? optNum(copy.vram_used_gib, 1) + " / " + optNum(copy.rss_gib, 1) : optNum(copy.rss_gib, 1);
    var memLabel = isPresent(copy.vram_used_gib) ? "VRAM / RSS" : "RSS";
    grid.appendChild(statCard(memLabel, memVal, "GiB"));
    var prefixVal = isPresent(copy.prefix_hit_rate) ? optPct(copy.prefix_hit_rate) : (isPresent(copy.prefix_hit_pct) ? optPctDirect(copy.prefix_hit_pct) : "\u2014");
    grid.appendChild(statCard("Prefix hit", prefixVal, ""));
    if (isPresent(copy.tok_per_step) || state.density === "pro") {
      grid.appendChild(statCard("Drafter", optNum(copy.tok_per_step, 2),
        isPresent(copy.spec_accept_pct) ? (optPctDirect(copy.spec_accept_pct) + " accept") : "tok/step"));
    }
    if (isPresent(copy.expert_cache_hit_rate) || isPresent(copy.expert_cache_hit_pct)) {
      var expVal = isPresent(copy.expert_cache_hit_rate) ? optPct(copy.expert_cache_hit_rate) : optPctDirect(copy.expert_cache_hit_pct);
      grid.appendChild(statCard("Expert cache", expVal, "hit rate"));
    }
    card.appendChild(grid);

    var tags = [];
    if (isPresent(copy.p2p_status)) { tags.push(["P2P: " + String(copy.p2p_status), String(copy.p2p_status).toLowerCase() === "ok" ? "up" : "warn"]); }
    if (isPresent(copy.never_oom_status)) { tags.push(["OOM guard: " + String(copy.never_oom_status), "info"]); }
    else if (isPresent(copy.oom_guard)) { tags.push(["OOM guard: " + String(copy.oom_guard), "info"]); }
    if (tags.length) {
      var tagRow = el("div", "copy-tags");
      for (var t = 0; t < tags.length; t += 1) {
        tagRow.appendChild(el("span", "badge " + tags[t][1], tags[t][0]));
      }
      card.appendChild(tagRow);
    }

    var bar = el("div", "kvbar");
    var fill = el("span");
    var perc = (typeof copy.kv_used_perc === "number" && isFinite(copy.kv_used_perc)) ? copy.kv_used_perc : 0;
    fill.style.width = Math.max(0, Math.min(100, perc * 100)).toFixed(1) + "%";
    if (perc >= 0.9) { fill.className = "full"; } else if (perc >= 0.75) { fill.className = "hot"; }
    bar.appendChild(fill);
    card.appendChild(bar);
    card.appendChild(el("div", "kv-text", "KV " + optPct(copy.kv_used_perc) + " \u00b7 " +
      optInt(copy.kv_used_tokens) + " / " + optInt(copy.kv_pool_tokens) + " tokens"));

    if (copy.last_error) { card.appendChild(el("div", "err-line", String(copy.last_error))); }
    var acts = el("div", "copy-actions");
    var openChatBtn = el("button", "tiny ghost", "Open in Chat");
    openChatBtn.type = "button";
    openChatBtn.addEventListener("click", function () {
      if (copy.model && indexOfId(String(copy.model)) >= 0) {
        state.model = String(copy.model);
        var sel = $("model-select");
        if (sel) { sel.value = state.model; }
        runHooks("onModelChanged");
      }
      selectTab("chat");
    });
    acts.appendChild(openChatBtn);
    var inspectBtn = el("button", "tiny ghost", "Inspect");
    inspectBtn.type = "button";
    inspectBtn.addEventListener("click", function () { selectTab("metrics"); });
    acts.appendChild(inspectBtn);
    acts.appendChild(el("span", "badge", state.streaming ? "streaming" : "read-only"));
    card.appendChild(acts);
    return card;
  }

  function renderFleetTable(copies) {
    var wrap = $("fleet-table-wrap");
    if (!wrap) { return; }
    clearNode(wrap);
    if (!Array.isArray(copies) || !copies.length) {
      wrap.appendChild(el("p", "muted", "No copies match the active filter."));
      return;
    }
    var tbl = el("table", "models");
    var thead = el("thead");
    var hrow = el("tr");
    var cols = ["Name", "Status", "Model", "Decode tok/s", "Slots", "Queue", "Expert Hit", "KV %", "Actions"];
    var i, c, tr, stKey, exp, tdAct, ob, detBtn, detTr, detTd, detBox, detGrid, kvPair, prefill, pfx, mem, drf, spillStr, detActs, openChatB, inspB;
    for (i = 0; i < cols.length; i += 1) { hrow.appendChild(el("th", null, cols[i])); }
    thead.appendChild(hrow);
    tbl.appendChild(thead);
    var tbody = el("tbody");
    for (i = 0; i < copies.length; i += 1) {
      c = copies[i] || {};
      stKey = classifyCopyStatus(c);
      var cName = c.name ? String(c.name) : ("copy-" + i);
      var isExp = !!state.expandedCopies[cName];
      tr = el("tr", "fleet-row " + statusClassFor(stKey));
      tr.setAttribute("data-copy-name", cName);
      tr.setAttribute("aria-expanded", isExp ? "true" : "false");
      (function (nameKey) {
        tr.addEventListener("click", function () { toggleCopyExpanded(nameKey); });
      }(cName));
      tr.appendChild(el("td", "mono", cName));
      var tdSt = el("td");
      tdSt.appendChild(el("span", "badge " + (stKey === "healthy" ? "up" : (stKey === "pressure" ? "warn" : "down")), c.state ? String(c.state) : stKey));
      tr.appendChild(tdSt);
      tr.appendChild(el("td", "mono", c.model ? String(c.model) : "\u2014"));
      tr.appendChild(el("td", "mono", isPresent(c.decode_tps) ? optNum(c.decode_tps, 1) : "\u2014"));
      tr.appendChild(el("td", "mono", (isPresent(c.running) || isPresent(c.slots)) ? (optInt(c.running) + " / " + optInt(c.slots)) : "\u2014"));
      tr.appendChild(el("td", "mono", optInt(c.waiting)));
      exp = isPresent(c.expert_cache_hit_pct) ? optPctDirect(c.expert_cache_hit_pct) : (isPresent(c.expert_cache_hit_rate) ? optPct(c.expert_cache_hit_rate) : "\u2014");
      tr.appendChild(el("td", "mono", exp));
      tr.appendChild(el("td", "mono", optPct(c.kv_used_perc)));
      tdAct = el("td");
      ob = el("button", "tiny ghost", "Chat");
      ob.type = "button";
      (function (copyObj) {
        ob.addEventListener("click", function (ev) {
          if (ev && ev.stopPropagation) { ev.stopPropagation(); }
          if (copyObj.model && indexOfId(String(copyObj.model)) >= 0) {
            state.model = String(copyObj.model);
            var sel = $("model-select");
            if (sel) { sel.value = state.model; }
            runHooks("onModelChanged");
          }
          selectTab("chat");
        });
      }(c));
      tdAct.appendChild(ob);
      detBtn = el("button", "tiny ghost", isExp ? "Less" : "Details");
      detBtn.type = "button";
      (function (nameKey) {
        detBtn.addEventListener("click", function (ev) {
          if (ev && ev.stopPropagation) { ev.stopPropagation(); }
          toggleCopyExpanded(nameKey);
        });
      }(cName));
      tdAct.appendChild(detBtn);
      tr.appendChild(tdAct);
      tbody.appendChild(tr);

      if (isExp) {
        detTr = el("tr", "fleet-detail-row");
        detTd = el("td");
        detTd.setAttribute("colspan", "9");
        detBox = el("div", "fleet-detail-box");
        detGrid = el("div", "fleet-detail-grid");
        prefill = isPresent(c.prefill_tps) ? c.prefill_tps : (isPresent(c.prompt_tps) ? c.prompt_tps : null);
        pfx = isPresent(c.prefix_hit_rate) ? optPct(c.prefix_hit_rate) : (isPresent(c.prefix_hit_pct) ? optPctDirect(c.prefix_hit_pct) : "\u2014");
        mem = isPresent(c.vram_used_gib) ? (optNum(c.vram_used_gib, 1) + " / " + optNum(c.rss_gib, 1) + " GiB") : (isPresent(c.rss_gib) ? optNum(c.rss_gib, 1) + " GiB" : "\u2014");
        drf = isPresent(c.tok_per_step) ? (optNum(c.tok_per_step, 2) + (isPresent(c.spec_accept_pct) ? " (" + optPctDirect(c.spec_accept_pct) + ")" : " tok/step")) : "\u2014";
        spillStr = (isPresent(c.spill_ram_gib) || isPresent(c.spill_nvme_gib)) ? (optNum(c.spill_ram_gib, 1) + " / " + optNum(c.spill_nvme_gib, 1) + " GiB") : "\u2014";
        kvPair = [
          ["Cards", formatCardsLabel(c.cards) || "\u2014"],
          ["Prefill", prefill !== null ? (optNum(prefill, 0) + " tok/s") : "\u2014"],
          ["KV tokens", optInt(c.kv_used_tokens) + " / " + optInt(c.kv_pool_tokens)],
          ["Prefix hit", pfx],
          ["Drafter", drf],
          ["VRAM / RSS", mem],
          ["Spill (RAM/NVMe)", spillStr],
          ["P2P / OOM", (c.p2p_status || "\u2014") + " / " + (c.pressure_band || c.never_oom_status || "\u2014")]
        ];
        for (var ki = 0; ki < kvPair.length; ki += 1) {
          var item = el("div", "fleet-detail-item");
          item.appendChild(el("div", "k", kvPair[ki][0]));
          item.appendChild(el("div", "v", kvPair[ki][1]));
          detGrid.appendChild(item);
        }
        detBox.appendChild(detGrid);
        if (c.last_error) { detBox.appendChild(el("div", "err-line", String(c.last_error))); }
        detActs = el("div", "copy-actions");
        openChatB = el("button", "tiny ghost", "Open in Chat");
        openChatB.type = "button";
        (function (copyObj) {
          openChatB.addEventListener("click", function () {
            if (copyObj.model && indexOfId(String(copyObj.model)) >= 0) {
              state.model = String(copyObj.model);
              var sel = $("model-select");
              if (sel) { sel.value = state.model; }
              runHooks("onModelChanged");
            }
            selectTab("chat");
          });
        }(c));
        detActs.appendChild(openChatB);
        inspB = el("button", "tiny ghost", "Inspect");
        inspB.type = "button";
        inspB.addEventListener("click", function () { selectTab("metrics"); });
        detActs.appendChild(inspB);
        detActs.appendChild(el("span", "badge", state.streaming ? "streaming" : "read-only"));
        detBox.appendChild(detActs);
        detTd.appendChild(detBox);
        detTr.appendChild(detTd);
        tbody.appendChild(detTr);
      }
    }
    tbl.appendChild(tbody);
    wrap.appendChild(tbl);
  }

  function renderGpuSection(gpus) {
    var wrap = $("gpu-cards");
    if (!wrap) { return; }
    clearNode(wrap);
    if (!Array.isArray(gpus) || gpus.length === 0) {
      wrap.appendChild(el("p", "muted", "Card sensors not exposed here"));
      return;
    }
    var i, g, card, head, grid, bar, fill, temp, vramRow, vramLbl, vramPct, clockStr, p2pVal;
    for (i = 0; i < gpus.length; i += 1) {
      g = (gpus[i] && typeof gpus[i] === "object") ? gpus[i] : {};
      card = el("div", "card copy-card");
      head = el("div", "copy-head");
      head.appendChild(el("span", "gpu-card-title",
        (g.model ? String(g.model) + " \u00b7 " : "") + "card " + (g.card !== undefined ? g.card : "?")));
      head.appendChild(el("span", "gpu-bdf", g.bdf ? String(g.bdf) : "no BDF"));
      p2pVal = g.p2p_status;
      if (isPresent(p2pVal)) {
        head.appendChild(el("span", "badge " + (String(p2pVal).toLowerCase() === "ok" ? "up" : "warn"), "P2P: " + String(p2pVal)));
      }
      card.appendChild(head);

      grid = el("div", "gpu-stats-grid");
      grid.appendChild(statCard("Package", optNum(g.temp_pkg_c, 1), "\u00b0C"));
      grid.appendChild(statCard("VRAM temp", optNum(g.temp_vram_c, 1), "\u00b0C"));
      grid.appendChild(statCard("Power", optNum(g.power_w, 1), (g.cap_w !== null && g.cap_w !== undefined)
        ? "W of " + optNum(g.cap_w, 0) + " W cap" : "W"));
      clockStr = isPresent(g.freq_mhz) ? optNum(g.freq_mhz, 0) : (isPresent(g.clock_mhz) ? optNum(g.clock_mhz, 0) : "\u2014");
      if (clockStr !== "\u2014" || isPresent(g.busy_pct) || state.density === "pro") {
        grid.appendChild(statCard("Clock", clockStr, isPresent(g.busy_pct) ? ("MHz \u00b7 " + optNum(g.busy_pct, 0) + "% busy") : "MHz"));
      }
      grid.appendChild(statCard("Fan", optInt(g.fan_rpm), "rpm"));
      card.appendChild(grid);

      if (isPresent(g.vram_used_gib) && isPresent(g.vram_total_gib) && g.vram_total_gib > 0) {
        vramPct = Math.max(0, Math.min(100, (g.vram_used_gib / g.vram_total_gib) * 100));
        vramRow = el("div", "gpu-bar-row");
        vramLbl = el("div", "gpu-bar-label");
        vramLbl.appendChild(el("span", null, "VRAM"));
        vramLbl.appendChild(el("span", null, optNum(g.vram_used_gib, 1) + " / " + optNum(g.vram_total_gib, 1) + " GiB (" + vramPct.toFixed(0) + "%)"));
        vramRow.appendChild(vramLbl);
        bar = el("div", "kvbar");
        fill = el("span");
        fill.style.width = vramPct.toFixed(1) + "%";
        fill.className = vramPct >= 90 ? "full" : (vramPct >= 75 ? "hot" : "");
        bar.appendChild(fill);
        vramRow.appendChild(bar);
        card.appendChild(vramRow);
      }

      temp = (typeof g.temp_pkg_c === "number" && isFinite(g.temp_pkg_c)) ? g.temp_pkg_c : null;
      if (temp !== null) {
        vramRow = el("div", "gpu-bar-row");
        vramLbl = el("div", "gpu-bar-label");
        vramLbl.appendChild(el("span", null, "Thermal"));
        vramLbl.appendChild(el("span", null, temp.toFixed(1) + " \u00b0C"));
        vramRow.appendChild(vramLbl);
        bar = el("div", "kvbar");
        fill = el("span");
        fill.style.width = Math.max(0, Math.min(100, (temp / 100) * 100)).toFixed(1) + "%";
        fill.className = temp >= 85 ? "full" : (temp >= 70 ? "hot" : "ok");
        bar.appendChild(fill);
        vramRow.appendChild(bar);
        card.appendChild(vramRow);
      }
      wrap.appendChild(card);
    }
  }

  /* ------------------------------ Client Setup tab ---------------------------------- */
  function keyPathForDisplay(payload) {
    var p = (payload && typeof payload === "object" && typeof payload.key_file_path === "string"
      && payload.key_file_path) ? payload.key_file_path : PLACEHOLDER_KEY_PATH;
    return p;
  }
  function baseUrlForDisplay(payload) {
    var b = (payload && typeof payload === "object" && typeof payload.api_base_url === "string"
      && payload.api_base_url) ? payload.api_base_url : PLACEHOLDER_BASE;
    return b;
  }
  function shQuote(v) {
    return "'" + String(v).replace(/'/g, "'\\''") + "'";
  }
  function snippetCurl(base, keyPath, model) {
    var pathLine = (keyPath === PLACEHOLDER_KEY_PATH)
      ? "# Replace <API_KEY_FROM_FILE> with the path in key_file_path above.\n"
      : "# Uses key_file_path above; the key itself is never printed.\n";
    return "# The key is read from the file by the shell itself: $(cat ...) is expanded inside\n" +
      "# the shell, so no helper process carries it and nothing here prints the key.\n" +
      pathLine +
      "curl " + base + "/chat/completions \\\n" +
      "  -H \"Authorization: Bearer $(cat " + shQuote(keyPath) + ")\" \\\n" +
      "  -H \"Content-Type: application/json\" \\\n" +
      "  -d '{\"model\":\"" + model + "\"," +
      "\"messages\":[{\"role\":\"user\",\"content\":\"Hello\"}]," +
      "\"stream\":true,\"stream_options\":{\"include_usage\":true}}'\n";
  }
  function snippetPython(base, keyPath, model) {
    return "# openai SDK for Python (pip install openai). The key is read from the file at\n" +
      "# call time: open(...) names the path in key_file_path above - the key value is\n" +
      "# never hardcoded, never echoed, and never taken from the browser.\n" +
      "from openai import OpenAI\n" +
      "\n" +
      "client = OpenAI(\n" +
      "    base_url=\"" + base + "\",\n" +
      "    api_key=open(" + JSON.stringify(String(keyPath)) + ", encoding=\"utf-8\").read().strip(),\n" +
      ")\n" +
      "\n" +
      "stream = client.chat.completions.create(\n" +
      "    model=" + JSON.stringify(String(model)) + ",\n" +
      "    messages=[{\"role\": \"user\", \"content\": \"Hello\"}],\n" +
      "    stream=True,\n" +
      "    stream_options={\"include_usage\": True},\n" +
      ")\n" +
      "\n" +
      "for chunk in stream:\n" +
      "    if chunk.choices and chunk.choices[0].delta.content:\n" +
      "        print(chunk.choices[0].delta.content, end=\"\", flush=True)\n";
  }
  function snippetSettings(base, keyPath, model) {
    return "{\n" +
      "  \"base_url\": \"" + base + "\",\n" +
      "  \"model\": \"" + model + "\",\n" +
      "  \"key_file\": \"" + keyPath + "\",\n" +
      "  \"key_file_path_note\": \"read the key from this path at call time; the file is owned by you\",\n" +
      "  \"stream\": true,\n" +
      "  \"tls\": false,\n" +
      "  \"note\": \"loopback endpoint; this card contains no secret\"\n" +
      "}\n";
  }
  /* c643 F18: one card per coding tool, matching scripts/bline-connect.py and docs/connect.md.
     The base URL is injected at runtime from the live payload (never hard-coded here), the key
     only ever appears as the FILE PATH (shell-quoted) or as an env/secret reference, and every
     card ends with the bline-ctl.sh connect one-liner that writes or checks the same setup. */
  function snippetCodex(base, keyPath, model) {
    return "# Codex CLI - ~/.codex/config.toml. The file stores the key VARIABLE NAME\n" +
      "# (env_key), never the key itself; same block as scripts/bline-connect.py codex.\n" +
      "[model_providers.bline]\n" +
      "name = \"B-Line (local)\"\n" +
      "base_url = \"" + base + "\"\n" +
      "env_key = \"BLINE_API_KEY\"\n" +
      "wire_api = \"responses\"\n" +
      "\n" +
      "[profiles.bline]\n" +
      "model_provider = \"bline\"\n" +
      "model = \"" + model + "\"\n" +
      "\n" +
      "# Launch with the key read from the file at launch time (nothing here prints it):\n" +
      "BLINE_API_KEY=\"$(cat " + shQuote(keyPath) + ")\" codex --profile bline\n" +
      "\n" +
      "# Or run: scripts/bline-ctl.sh connect codex --write\n";
  }
  function snippetOpenCode(base, keyPath, model) {
    /* No "$schema" URL line on purpose: the /ui assets must carry zero external http(s) URLs. */
    return "// OpenCode - ~/.config/opencode/opencode.json. Merge provider.bline into the\n" +
      "// existing file, keeping every other provider (scripts/bline-connect.py opencode does\n" +
      "// the merge and never clobbers a corrupt file). The apiKey placeholder reads the key\n" +
      "// from the environment, so no secret sits in JSON.\n" +
      "{\n" +
      "  \"provider\": {\n" +
      "    \"bline\": {\n" +
      "      \"npm\": \"@ai-sdk/openai-compatible\",\n" +
      "      \"name\": \"B-Line (local)\",\n" +
      "      \"options\": {\n" +
      "        \"baseURL\": \"" + base + "\",\n" +
      "        \"apiKey\": \"{env:BLINE_API_KEY}\"\n" +
      "      },\n" +
      "      \"models\": {\n" +
      "        \"" + model + "\": {\n" +
      "          \"name\": \"B-Line (" + model + ")\"\n" +
      "        }\n" +
      "      }\n" +
      "    }\n" +
      "  },\n" +
      "  \"model\": \"bline/" + model + "\"\n" +
      "}\n" +
      "\n" +
      "// Launch: BLINE_API_KEY=\"$(cat " + shQuote(keyPath) + ")\" opencode\n" +
      "// Or run: scripts/bline-ctl.sh connect opencode --write\n";
  }
  function snippetContinue(base, keyPath, model) {
    return "# Continue - ~/.continue/config.yaml (scripts/bline-connect.py continue inserts\n" +
      "# this entry under the top-level models: key and backs the old file up first). The\n" +
      "# apiKey reads Continue's secret store, never a raw key in a committed file.\n" +
      "name: B-Line Local\n" +
      "version: 1.0.0\n" +
      "schema: v1\n" +
      "models:\n" +
      "  - name: B-Line " + model + "\n" +
      "    provider: openai\n" +
      "    model: " + model + "\n" +
      "    apiBase: " + base + "\n" +
      "    apiKey: ${{ secrets.BLINE_API_KEY }}\n" +
      "    roles:\n" +
      "      - chat\n" +
      "      - edit\n" +
      "      - apply\n" +
      "\n" +
      "# Then put the key into Continue's secret store: BLINE_API_KEY = the contents of\n" +
      "# " + keyPath + " (or export BLINE_API_KEY=\"$(cat " + shQuote(keyPath) + ")\" in the\n" +
      "# shell that starts Continue), then reload Continue.\n" +
      "# Or run: scripts/bline-ctl.sh connect continue --write\n";
  }
  function snippetAider(base, keyPath, model) {
    return "# Aider - no config file needed: launch it with the key read from the file at\n" +
      "# launch time (same launch line as scripts/bline-connect.py aider; no key in a URL\n" +
      "# or a log).\n" +
      "OPENAI_API_BASE=\"" + base + "\" \\\n" +
      "OPENAI_API_KEY=\"$(cat " + shQuote(keyPath) + ")\" \\\n" +
      "  aider --model openai/" + model + "\n" +
      "\n" +
      "# Or run: scripts/bline-ctl.sh connect aider --check\n";
  }
  function buildSetupSnippets(base, keyPath, model) {
    return [
      { title: "curl (key read from the file by the shell)", lang: "bash", text: snippetCurl(base, keyPath, model) },
      { title: "Python client (key read from the file)", lang: "python", text: snippetPython(base, keyPath, model) },
      { title: "App settings card (no secret inside)", lang: "json", text: snippetSettings(base, keyPath, model) },
      { title: "Codex CLI (~/.codex/config.toml)", lang: "toml", text: snippetCodex(base, keyPath, model) },
      { title: "OpenCode (~/.config/opencode/opencode.json)", lang: "json", text: snippetOpenCode(base, keyPath, model) },
      { title: "Continue (~/.continue/config.yaml)", lang: "yaml", text: snippetContinue(base, keyPath, model) },
      { title: "Aider (env launch, no config file)", lang: "bash", text: snippetAider(base, keyPath, model) }
    ];
  }
  function metaField(k, v) {
    var d = el("div");
    d.appendChild(el("div", "k", k));
    d.appendChild(el("div", "v", v));
    return d;
  }
  function buildClientSettingsCard(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var base = baseUrlForDisplay(p);
    var keyPath = keyPathForDisplay(p);
    var model = state.model || "<MODEL_ID>";
    var ml = maxModelLenForModel(model);
    var mObj = currentModelObj(model);
    var maxOut = (mObj && typeof mObj.max_output_tokens === "number" && isFinite(mObj.max_output_tokens) && mObj.max_output_tokens > 0)
      ? Math.floor(mObj.max_output_tokens) : null;
    var modalities = modelSupportsVision(model) ? "Text / Image" : "Text";
    return {
      base_url: base,
      api_key_source: "Bearer from file: " + keyPath + " (never paste key here)",
      model_id: model,
      context_window: ml ? (groupDigits(ml, 0) + " tokens") : "\u2014",
      max_output_tokens: maxOut ? (groupDigits(maxOut, 0) + " tokens") : "\u2014",
      modalities: modalities
    };
  }
  function formatClientSettingsCardText(cardObj) {
    var c = cardObj || {};
    return [
      "Base URL: " + (c.base_url || "\u2014"),
      "API Key: " + (c.api_key_source || "\u2014"),
      "Model ID: " + (c.model_id || "\u2014"),
      "Context Window: " + (c.context_window || "\u2014"),
      "Max Output Tokens: " + (c.max_output_tokens || "\u2014"),
      "Input Modalities: " + (c.modalities || "Text")
    ].join("\n");
  }
  function renderSetupPanel(payload) {
    var p = (payload && typeof payload === "object") ? payload : {};
    var base = baseUrlForDisplay(p);
    var keyPath = keyPathForDisplay(p);
    var model = state.model || "<MODEL_ID>";
    var cc = buildClientSettingsCard(p);

    var ccGrid = $("client-card-grid");
    if (ccGrid) {
      clearNode(ccGrid);
      var fields = [
        ["Base URL", cc.base_url],
        ["API Key (file path)", keyPath],
        ["Model ID", cc.model_id],
        ["Context Window", cc.context_window],
        ["Max Output Tokens", cc.max_output_tokens],
        ["Modalities", cc.modalities]
      ];
      for (var fi = 0; fi < fields.length; fi += 1) {
        var kv = el("div", "client-kv");
        kv.appendChild(el("div", "k", fields[fi][0]));
        kv.appendChild(el("div", "v", fields[fi][1]));
        ccGrid.appendChild(kv);
      }
    }
    var ccBtn = $("copy-client-card-btn");
    if (ccBtn) {
      ccBtn.setAttribute("data-label", "Copy Settings Card");
    }

    var meta = $("setup-meta");
    if (meta) {
      clearNode(meta);
      meta.appendChild(metaField("api_base_url", base));
      meta.appendChild(metaField("key_file_path", keyPath));
      meta.appendChild(metaField("active model", model));
      meta.appendChild(metaField("credit", p.credit ? String(p.credit) : "B-Line"));
    }

    var host = $("setup-snippets");
    if (!host) { return; }
    clearNode(host);
    var snips = buildSetupSnippets(base, keyPath, model);
    var i, block, head, pre;
    for (i = 0; i < snips.length; i += 1) {
      block = el("div", "snippet");
      head = el("div", "snippet-head");
      head.appendChild(el("h3", null, snips[i].title));
      head.appendChild(copyButton(function (s) { return function () { return s.text; }; }(snips[i]), "Copy"));
      block.appendChild(head);
      pre = el("pre", "snippet-body", snips[i].text);
      pre.setAttribute("tabindex", "0");
      block.appendChild(pre);
      host.appendChild(block);
    }
  }

  /* ========================= model picker ======================= */
  var FIT_META = {
    "fits":         { label: "Fits your cards", cls: "up" },
    "fits-slower":  { label: "Hybrid VRAM+RAM", cls: "warn" },
    "needs-disk":   { label: "Needs disk",      cls: "warn" },
    "does-not-fit": { label: "Needs more VRAM", cls: "down" }
  };
  var PICKER_FILTERS = [
    { id: "all",       label: "All" },
    { id: "fits",      label: "Fits my box" },
    { id: "flagship",  label: "Flagships" },
    { id: "bline",     label: "B-Line installer" },
    { id: "xenithium", label: "Other Xenithium" }
  ];
  var pk = { data: null, filter: "all", loading: false, expanded: {} };

  function gibText(v) {
    return (typeof v === "number" && isFinite(v)) ? intStr(v) + " GiB" : "?";
  }
  function cardSummary(hw) {
    var cards = (hw && hw.cards) || [];
    var counts = {}, order = [], i, c, name, vram;
    for (i = 0; i < cards.length; i += 1) {
      c = cards[i] || {};
      name = String(c.model || c.name || "card");
      vram = (c.card_vram_gib !== undefined) ? c.card_vram_gib : c.vram_gib;
      if (typeof vram === "number" && isFinite(vram) && name.indexOf("GB") < 0) {
        name += " (" + intStr(vram) + " GB)";
      }
      if (counts[name] === undefined) { counts[name] = 0; order.push(name); }
      counts[name] += 1;
    }
    if (!order.length) { return "no supported Intel Arc GPU"; }
    var out = [];
    for (i = 0; i < order.length; i += 1) { out.push(counts[order[i]] + " x " + order[i]); }
    return out.join(", ");
  }
  function renderHardwareBanner(hw) {
    var wrap = $("hw-banner");
    if (!wrap) { return; }
    clearNode(wrap);
    hw = (hw && typeof hw === "object") ? hw : {};
    var cards = Array.isArray(hw.cards) ? hw.cards : [];
    var vramTotal = 0, i;
    for (i = 0; i < cards.length; i += 1) {
      vramTotal += Number((cards[i] || {}).card_vram_gib) || 0;
    }
    var stats = [
      ["Cards", String(cards.length), cardSummary(hw)],
      ["VRAM", cards.length ? intStr(vramTotal) + " GB" : "n/a", "sum of the detected cards"],
      ["RAM available", gibText(hw.ram_available_gib),
       (hw.ram_total_gib !== undefined && hw.ram_total_gib !== null) ? gibText(hw.ram_total_gib) + " total" : ""],
      ["Free disk", gibText(hw.disk_free_gib), "where the models land"]
    ];
    for (i = 0; i < stats.length; i += 1) {
      var stat = el("div", "stat");
      stat.appendChild(el("div", "k", stats[i][0]));
      stat.appendChild(el("div", "v", stats[i][1]));
      if (stats[i][2]) { stat.appendChild(el("div", "u", stats[i][2])); }
      wrap.appendChild(stat);
    }
  }
  function groupOf(entry) {
    var mode = entry && entry.install_mode;
    if (mode === "upstream_download") { return "xenithium"; }
    if (mode === "unified_hf" || mode === "bline_install_sh" || mode === "ds41_iq") { return "bline"; }
    return (entry && entry.tier) === "bline" ? "bline" : "xenithium";
  }
  function passFilter(entry) {
    var fit = (entry && entry.fit) || {};
    if (pk.filter === "fits") { return fit.status === "fits" || fit.status === "fits-slower"; }
    if (pk.filter === "flagship") { return Boolean(entry && entry.flagship); }
    if (pk.filter === "bline") { return groupOf(entry) === "bline"; }
    if (pk.filter === "xenithium") { return groupOf(entry) === "xenithium"; }
    return true;
  }
  function sizeLine(entry) {
    var recDl = entry && entry.recommended_tier_download_gib;
    var recDisk = entry && entry.recommended_tier_disk_need_gib;
    var rawDl = (recDl !== undefined && recDl !== null) ? recDl : entry.download_gib;
    var rawDisk = (recDisk !== undefined && recDisk !== null) ? recDisk : entry.disk_need_gib;
    var approx = Boolean(entry && !entry.recommended_tier && entry.download_gib_approx);
    var dl = (rawDl === undefined || rawDl === null)
      ? "?" : (approx ? "~" : "") + intStr(rawDl);
    var disk = (rawDisk === undefined || rawDisk === null)
      ? "?" : intStr(rawDisk);
    return dl + " GB download, " + disk + " GB on disk";
  }
  function cardLine(entry) {
    var supported = Array.isArray(entry.cards_supported) ? entry.cards_supported : [];
    var ram = entry.ram_gib_by_tp || {};
    var keys = [], k;
    for (k in ram) { if (Object.prototype.hasOwnProperty.call(ram, k)) { keys.push(k); } }
    keys.sort();
    var floor = [];
    for (var i = 0; i < keys.length; i += 1) {
      floor.push(intStr(ram[keys[i]]) + " GiB on " + keys[i] + (keys[i] === "1" ? " card" : " cards"));
    }
    var line = "cards " + (supported.length ? supported.join(", ") : "?") + " supported, " +
      (entry.cards_recommended !== undefined && entry.cards_recommended !== null ? intStr(entry.cards_recommended) : "?") +
      " recommended, " +
      (entry.min_vram_per_card_gib !== undefined && entry.min_vram_per_card_gib !== null ? intStr(entry.min_vram_per_card_gib) : "?") +
      " GB min per card";
    return floor.length ? line + "; RAM floor " + floor.join(", ") : line;
  }
  function plainReason(fit) {
    var reasons = (fit && fit.reasons) || [];
    if (reasons.length) { return String(reasons[0]); }
    var notes = (fit && fit.notes) || [];
    return notes.length ? String(notes[0]) : "";
  }
  function installCmdFor(entry) {
    var id = (entry && entry.id) ? String(entry.id) : "";
    if (entry && typeof entry.recommended_install_cmd === "string" && entry.recommended_install_cmd) {
      return entry.recommended_install_cmd;
    }
    return (entry && typeof entry.install_cmd === "string" && entry.install_cmd)
      ? entry.install_cmd
      : "cd <your B-Line folder> && scripts/bline-ctl.sh models install " + id;
  }
  function modelCard(entry) {
    var fit = (entry && entry.fit) || {};
    var meta = FIT_META[fit.status] || { label: String(fit.status || "unknown"), cls: "" };
    var mid = String((entry && entry.id) || "");
    var isExp = !!pk.expanded[mid];
    var card = el("article", isExp ? "model-card expanded" : "model-card");
    card.appendChild(el("h3", null, entry.name || entry.id || "?"));
    card.appendChild(el("div", "model-sub", (entry.id || "?") + (entry.variant ? " \u00b7 " + entry.variant : "")));
    var chips = el("div", "model-chips-row");
    chips.appendChild(el("span", "badge" + (meta.cls ? " " + meta.cls : ""), meta.label));
    if (entry.flagship) { chips.appendChild(el("span", "chip flagship", "flagship")); }
    if (entry.recommended_tier) { chips.appendChild(el("span", "chip", "recommended")); }
    if (entry.installed) { chips.appendChild(el("span", "chip on", "installed")); }
    if (entry.active) { chips.appendChild(el("span", "chip live", "active")); }
    var ctxVal = entry.context_length || entry.max_context_tokens || entry.max_model_len;
    if (typeof ctxVal === "number" && isFinite(ctxVal) && ctxVal > 0) {
      chips.appendChild(el("span", "chip", Math.round(ctxVal / 1024) + "K ctx"));
    }
    var sp0 = (entry.measured_speeds && typeof entry.measured_speeds === "object") ? (entry.measured_speeds.decode_tps || entry.measured_speeds.decode) : null;
    if (sp0) {
      chips.appendChild(el("span", "chip", String(sp0)));
    }
    card.appendChild(chips);
    if (entry.summary) {
      card.appendChild(el("p", "model-summary", entry.summary));
    }
    if (entry.recommended_tier) {
      var recText = "Recommended GPU pack: " + entry.recommended_tier +
        (entry.recommended_tier_tp ? " (" + entry.recommended_tier_tp + (entry.recommended_tier_tp === 1 ? " GPU)" : " GPUs)") : "");
      if (entry.recommended_tier_summary) { recText += " \u2014 " + entry.recommended_tier_summary; }
      card.appendChild(el("div", "model-rec-tier", recText));
    }
    var verbose = el("div", "model-verbose");
    if (entry.best_for) {
      verbose.appendChild(el("p", "model-best", "Best for: " + entry.best_for));
    }
    var reason = plainReason(fit);
    if (reason) { verbose.appendChild(el("p", "fit-reason", reason)); }
    var specs = el("div", "model-specs");
    specs.appendChild(el("div", null, sizeLine(entry)));
    specs.appendChild(el("div", null, cardLine(entry)));
    if (entry.recommended_hardware) {
      specs.appendChild(el("div", null, "Recommended GPUs: " + entry.recommended_hardware));
    }
    if (entry.footprint_summary) {
      specs.appendChild(el("div", null, "Footprint: " + entry.footprint_summary));
    }
    if (entry.kv_note) {
      specs.appendChild(el("div", null, "Context & KV cache: " + entry.kv_note));
    }
    verbose.appendChild(specs);
    var speeds = (entry.measured_speeds && typeof entry.measured_speeds === "object") ? entry.measured_speeds : null;
    if (speeds) {
      var sp = el("div", "model-speeds");
      var k, any = false;
      for (k in speeds) {
        if (!Object.prototype.hasOwnProperty.call(speeds, k) || k === "source" || !speeds[k]) { continue; }
        any = true;
        if (k === "note") {
          sp.appendChild(el("div", "muted", String(speeds[k])));
        } else {
          sp.appendChild(el("div", null, "measured " + k.replace(/_/g, " ") + ": " + speeds[k]));
        }
      }
      if (speeds.source) { sp.appendChild(el("div", "src", "source: " + speeds.source)); }
      if (any || speeds.source) { verbose.appendChild(sp); }
    }
    var tiers = Array.isArray(entry.tiers) ? entry.tiers : [];
    if (tiers.length) {
      var td = el("details", "model-lic");
      td.appendChild(el("summary", null, "GPU packs (" + tiers.length + ")"));
      var tl = el("div", "model-detail-list");
      var ti, tRow, tText;
      for (ti = 0; ti < tiers.length; ti += 1) {
        tRow = tiers[ti] || {};
        tText = (tRow.subfolder || tRow.id || "?") + " (" +
          (tRow.download_gib !== undefined ? String(tRow.download_gib) : "?") + " GB): " +
          (tRow.summary || tRow.label || "");
        tl.appendChild(el("div", null, tText));
      }
      td.appendChild(tl);
      verbose.appendChild(td);
    }
    var addons = Array.isArray(entry.addons) ? entry.addons : [];
    var fnotes = Array.isArray(entry.feature_notes) ? entry.feature_notes : [];
    if (addons.length || fnotes.length) {
      var ad = el("details", "model-lic");
      ad.appendChild(el("summary", null, addons.length
        ? "Add-ons: Drafter, Engram & Vision (" + addons.length + ")"
        : "Built-in & optional features (" + fnotes.length + ")"));
      var al = el("div", "model-detail-list");
      var ai, aRow, aText;
      if (addons.length) {
        for (ai = 0; ai < addons.length; ai += 1) {
          aRow = addons[ai] || {};
          aText = (aRow.id || "?") + " [" + (aRow.subfolder || "?") + ", " +
            (aRow.download_gib !== undefined ? String(aRow.download_gib) : "?") + " GB]: " +
            (aRow.summary || aRow.label || "");
          al.appendChild(el("div", null, aText));
        }
      } else {
        for (ai = 0; ai < fnotes.length; ai += 1) {
          aRow = fnotes[ai] || {};
          if (aRow.name && aRow.summary) {
            al.appendChild(el("div", null, aRow.name + ": " + aRow.summary));
          }
        }
      }
      ad.appendChild(al);
      verbose.appendChild(ad);
    }
    if (entry.license_note) {
      var lic = el("details", "model-lic");
      lic.appendChild(el("summary", null, "Licence note"));
      lic.appendChild(el("p", null, entry.license_note));
      verbose.appendChild(lic);
    }
    card.appendChild(verbose);
    var foot = el("div", "model-foot");
    var cmdCode = el("code", null, installCmdFor(entry));
    verbose.appendChild(cmdCode);
    var fRow = el("div", "model-foot-row");
    fRow.appendChild(copyButton(function () { return installCmdFor(entry); }, "Copy install command"));
    var detTog = el("button", "tiny ghost model-details-btn", isExp ? "Hide details" : "Details");
    detTog.type = "button";
    detTog.addEventListener("click", function () {
      pk.expanded[mid] = !pk.expanded[mid];
      renderPicker();
    });
    fRow.appendChild(detTog);
    foot.appendChild(fRow);
    card.appendChild(foot);
    return card;
  }
  function renderPicker() {
    var grid = $("model-grid");
    var pills = $("model-pills");
    var i, btn;
    if (pills) {
      clearNode(pills);
      for (i = 0; i < PICKER_FILTERS.length; i += 1) {
        btn = el("button", "tiny ghost", PICKER_FILTERS[i].label);
        btn.type = "button";
        btn.setAttribute("aria-pressed", pk.filter === PICKER_FILTERS[i].id ? "true" : "false");
        btn.setAttribute("data-filter", PICKER_FILTERS[i].id);
        btn.addEventListener("click", function (ev) {
          pk.filter = ev.currentTarget.getAttribute("data-filter") || "all";
          renderPicker();
        });
        pills.appendChild(btn);
      }
    }
    if (!grid) { return; }
    clearNode(grid);
    var data = pk.data;
    var models = (data && Array.isArray(data.models)) ? data.models : [];
    renderHardwareBanner(data ? data.hardware : null);
    if (!models.length) {
      grid.appendChild(el("p", "muted", pk.data ? "No models in the payload." : "Not loaded yet - press Refresh."));
      return;
    }
    var shown = 0;
    for (i = 0; i < models.length; i += 1) {
      if (!passFilter(models[i])) { continue; }
      shown += 1;
      grid.appendChild(modelCard(models[i]));
    }
    if (!shown) {
      grid.appendChild(el("p", "muted", "No models match this filter."));
    }
  }
  function refreshModels() {
    if (!state.authed || pk.loading) { return; }
    pk.loading = true;
    var btn = $("models-refresh");
    if (btn) { btn.disabled = true; }
    setMsg($("models-msg"), "Loading the model catalog ...", null);
    /* v1.5.13: layout-shaped skeleton while the catalog loads (aria-busy on the grid). */
    showSkeleton($("model-grid"), "models", 4);
    fetch(END_PICKER, { method: "GET", headers: bearer(), cache: "no-store" }).then(function (resp) {
      if (resp.status === 401 || resp.status === 403) {
        setMsg($("models-msg"), "The endpoint rejected the key (HTTP " + resp.status + "). Lock and re-enter it.", "bad");
        return null;
      }
      if (!resp.ok) {
        setMsg($("models-msg"), "Endpoint returned HTTP " + resp.status + " on " + END_PICKER + ".", "bad");
        return null;
      }
      return resp.json().then(function (data) {
        pk.data = (data && typeof data === "object") ? data : null;
        renderPicker();
        setMsg($("models-msg"), "", null);
        setText($("models-stamp"), "fetched " + END_PICKER + " at " + new Date().toTimeString().slice(0, 8));
      });
    }).catch(function () {
      setMsg($("models-msg"), "Cannot reach " + END_PICKER + " on this endpoint.", "bad");
    }).then(function () {
      pk.loading = false;
      if (btn) { btn.disabled = false; }
      /* v1.5.13: the skeleton is replaced by real cards (or the empty-state line) - clear aria-busy. */
      clearSkeleton($("model-grid"));
      if (!pk.data && typeof blineToast === "function") {
        blineToast("The model catalog could not be loaded. Press Refresh to try again.", { kind: "error" });
      }
    });
  }
  function wirePicker() {
    var btn = $("models-refresh");
    if (btn) { btn.addEventListener("click", refreshModels); }
    renderPicker();
  }

  /* ------------------------------------ Benchmark tab --------------------------------- */
  var bench = { data: null, loading: false, timer: null, history: [] };

  function formatBenchXPost(r) {
    var d = (r && typeof r === "object") ? r : {};
    var xenFlagRe = new RegExp("XEN" + "_[A-Z0-9_]+", "g");
    var model = String(d.model || state.model || "B-Line").replace(/xenithium/gi, "B-Line").replace(xenFlagRe, "").trim();
    var parts = ["B-Line benchmark on " + model + ":"];
    if (isNum(d.decode_tps)) { parts.push(d.decode_tps.toFixed(1) + " tok/s decode (1 user)"); }
    if (isNum(d.peak_total_tps)) { parts.push(d.peak_total_tps.toFixed(0) + " tok/s peak"); }
    if (Array.isArray(d.prefill) && d.prefill.length && isNum(d.prefill[0].prefill_tps)) {
      parts.push(d.prefill[0].prefill_tps.toFixed(0) + " tok/s prefill (" + String(d.prefill[0].depth || "long") + ")");
    }
    if (isNum(d.quality_pct)) { parts.push("quality " + d.quality_pct.toFixed(1) + "%"); }
    parts.push("100% local via @nxtlvltech #LocalAI");
    var msg = parts.join(" \u00b7 ").replace(/\$/g, "").replace(/\s{2,}/g, " ").trim();
    if (msg.length > 280) {
      msg = msg.slice(0, 277) + "...";
    }
    return msg;
  }

  function recordBenchRun(d) {
    if (!d || !d.result || !d.run) { return; }
    var i;
    for (i = 0; i < bench.history.length; i += 1) {
      if (bench.history[i].run === d.run) { return; }
    }
    bench.history.push({ run: String(d.run), result: d.result });
    if (bench.history.length > 8) { bench.history.shift(); }
  }

  function drawBenchBarChart(host, title, rows, prevMap, unit) {
    if (!host || !rows.length) { return null; }
    var card = el("div", "bench-chart-card");
    card.appendChild(el("h3", null, title));
    var hasPrev = !!(prevMap && Object.keys(prevMap).length);
    var W = 440, labelW = 104, rightPad = 92, rowH = hasPrev ? 34 : 24, topPad = 8;
    var maxVal = 1, i;
    for (i = 0; i < rows.length; i += 1) {
      if (isNum(rows[i].val) && rows[i].val > maxVal) { maxVal = rows[i].val; }
      if (prevMap && isNum(prevMap[rows[i].label]) && prevMap[rows[i].label] > maxVal) { maxVal = prevMap[rows[i].label]; }
    }
    var barMaxW = W - labelW - rightPad;
    var H = topPad + rows.length * rowH + 6;
    var svg = svgEl("svg", "bench-svg", { viewBox: "0 0 " + W + " " + H, role: "img", "aria-label": title + " bar chart" });
    var y, wCur, wPrev, pv, lbl, txt;
    for (i = 0; i < rows.length; i += 1) {
      y = topPad + i * rowH;
      lbl = svgEl("text", "bench-bar-lbl", { x: 0, y: y + (hasPrev ? 16 : 13) });
      lbl.textContent = String(rows[i].label).slice(0, 16);
      svg.appendChild(lbl);
      svg.appendChild(svgEl("rect", "bench-bar-track", { x: labelW, y: y + 2, width: barMaxW, height: hasPrev ? 10 : 12, rx: 4 }));
      wCur = Math.max(0, Math.min(barMaxW, (Math.max(0, rows[i].val || 0) / maxVal) * barMaxW));
      svg.appendChild(svgEl("rect", "bench-bar-fill", { x: labelW, y: y + 2, width: wCur.toFixed(1), height: hasPrev ? 10 : 12, rx: 4 }));
      txt = svgEl("text", "bench-bar-val", { x: labelW + barMaxW + 6, y: y + 12 });
      txt.textContent = (isNum(rows[i].val) ? rows[i].val.toFixed(1) : "\u2014") + " " + unit;
      svg.appendChild(txt);
      if (hasPrev && prevMap && isNum(prevMap[rows[i].label])) {
        pv = prevMap[rows[i].label];
        wPrev = Math.max(0, Math.min(barMaxW, (Math.max(0, pv) / maxVal) * barMaxW));
        svg.appendChild(svgEl("rect", "bench-bar-track", { x: labelW, y: y + 15, width: barMaxW, height: 7, rx: 3 }));
        svg.appendChild(svgEl("rect", "bench-bar-fill prev", { x: labelW, y: y + 15, width: wPrev.toFixed(1), height: 7, rx: 3 }));
        txt = svgEl("text", "bench-bar-val", { x: labelW + barMaxW + 6, y: y + 22 });
        txt.textContent = pv.toFixed(1) + " prev";
        svg.appendChild(txt);
      }
    }
    card.appendChild(svg);
    host.appendChild(card);
    return card;
  }

  function renderBenchCharts(r, prev) {
    var host = $("bench-charts");
    if (!host) { return; }
    clearNode(host);
    if (!r) {
      host.appendChild(el("p", "muted", "Run a benchmark to see decode & prefill comparison charts."));
      return;
    }
    var decRows = [], prevDec = {}, i;
    if (isNum(r.decode_tps)) { decRows.push({ label: "1 user", val: r.decode_tps }); }
    if (prev && isNum(prev.decode_tps)) { prevDec["1 user"] = prev.decode_tps; }
    if (Array.isArray(r.concurrency)) {
      for (i = 0; i < r.concurrency.length; i += 1) {
        if (isNum(r.concurrency[i].total_tps)) {
          var stStr = String(r.concurrency[i].streams);
          if (stStr === "1" && isNum(r.decode_tps)) { continue; }
          decRows.push({ label: stStr + (stStr === "1" ? " stream" : " streams"), val: r.concurrency[i].total_tps });
        }
      }
    }
    if (prev && Array.isArray(prev.concurrency)) {
      for (i = 0; i < prev.concurrency.length; i += 1) {
        if (isNum(prev.concurrency[i].total_tps)) {
          var pstStr = String(prev.concurrency[i].streams);
          prevDec[pstStr + (pstStr === "1" ? " stream" : " streams")] = prev.concurrency[i].total_tps;
        }
      }
    }
    if (Array.isArray(r.deep_decode)) {
      for (i = 0; i < r.deep_decode.length; i += 1) {
        if (isNum(r.deep_decode[i].decode_tps)) {
          decRows.push({ label: "Deep " + String(r.deep_decode[i].depth || "?"), val: r.deep_decode[i].decode_tps });
        }
      }
    }
    if (prev && Array.isArray(prev.deep_decode)) {
      for (i = 0; i < prev.deep_decode.length; i += 1) {
        if (isNum(prev.deep_decode[i].decode_tps)) {
          prevDec["Deep " + String(prev.deep_decode[i].depth || "?")] = prev.deep_decode[i].decode_tps;
        }
      }
    }
    if (decRows.length) {
      drawBenchBarChart(host, "Decode throughput", decRows, prevDec, "tok/s");
    }
    var pfRows = [], prevPf = {};
    if (Array.isArray(r.prefill)) {
      for (i = 0; i < r.prefill.length; i += 1) {
        if (isNum(r.prefill[i].prefill_tps)) {
          pfRows.push({ label: String(r.prefill[i].depth || "?"), val: r.prefill[i].prefill_tps });
        }
      }
    }
    if (prev && Array.isArray(prev.prefill)) {
      for (i = 0; i < prev.prefill.length; i += 1) {
        if (isNum(prev.prefill[i].prefill_tps)) {
          prevPf[String(prev.prefill[i].depth || "?")] = prev.prefill[i].prefill_tps;
        }
      }
    }
    if (pfRows.length) {
      drawBenchBarChart(host, "Prefill speed", pfRows, prevPf, "tok/s");
    }
    if (!decRows.length && !pfRows.length) {
      host.appendChild(el("p", "muted", "No chartable throughput values in this run."));
    }
  }

  function benchCell(v, digits) {
    if (v === null || v === undefined) { return "-"; }
    return num(v, digits === undefined ? 0 : digits);
  }
  function benchTable(title, head, rows) {
    var box = el("div", "section-space");
    box.appendChild(el("h3", null, title));
    var table = el("table", "models");
    var thead = el("thead");
    var hrow = el("tr");
    var i, j, tr;
    for (i = 0; i < head.length; i += 1) { hrow.appendChild(el("th", null, head[i])); }
    thead.appendChild(hrow);
    table.appendChild(thead);
    var tbody = el("tbody");
    for (i = 0; i < rows.length; i += 1) {
      tr = el("tr");
      for (j = 0; j < rows[i].length; j += 1) { tr.appendChild(el("td", j === 0 ? "mono" : null, rows[i][j])); }
      tbody.appendChild(tr);
    }
    table.appendChild(tbody);
    box.appendChild(table);
    return box;
  }
  function renderBench(data) {
    if (data !== undefined) { bench.data = (data && typeof data === "object") ? data : null; }
    var d = bench.data;
    var running = !!(d && d.state === "running");
    var startBtn = $("bench-start"), stopBtn = $("bench-stop");
    if (startBtn) { startBtn.disabled = running || !!(d && d.available === false); }
    if (stopBtn) { stopBtn.disabled = !running; }
    var log = $("bench-log");
    if (log) {
      var lines = (d && Array.isArray(d.log)) ? d.log : [];
      setText(log, lines.join("\n"));
      setHidden(log, lines.length === 0);
    }
    var msg = "", kind = null;
    if (!d) { msg = "Not loaded yet - press Refresh."; }
    else if (d.available === false) { msg = "xenithium-bench is not built on this machine (scripts/build-host.sh xenithium-bench)."; kind = "warn"; }
    else if (running) { msg = "Running the " + d.suite + " suite: " + intStr(d.elapsed_s) + " s so far (about 180 s in all)."; }
    else if (d.state === "done") { msg = "Finished in " + intStr(d.elapsed_s) + " s."; kind = "ok"; }
    else if (d.state === "failed") { msg = "The benchmark ended with exit code " + intStr(d.exit_code) + " - its last lines are below."; kind = "bad"; }
    else if (d.state === "stopped") { msg = "Stopped."; kind = "warn"; }
    setMsg($("bench-msg"), msg, kind);
    var wrap = $("bench-results");
    if (!wrap) { return; }
    clearNode(wrap);
    var r = d && d.result;
    if (r) { recordBenchRun(d); }
    var prevEntry = bench.history.length >= 2 ? bench.history[bench.history.length - 2] : null;
    var copyXBtn = $("bench-copy-x");
    if (copyXBtn) { copyXBtn.disabled = !r; }
    var hbar = $("bench-history-bar");
    if (hbar) {
      clearNode(hbar);
      if (r && prevEntry) {
        setHidden(hbar, false);
        hbar.appendChild(el("span", null, "Comparing " + String(d.run || "current") + " vs " + prevEntry.run));
        if (isNum(r.decode_tps) && isNum(prevEntry.result.decode_tps)) {
          var diff = r.decode_tps - prevEntry.result.decode_tps;
          hbar.appendChild(el("span", diff >= 0 ? "bench-delta-pos" : "bench-delta-neg",
            (diff >= 0 ? "+" : "") + diff.toFixed(1) + " tok/s decode"));
        }
      } else {
        setHidden(hbar, true);
      }
    }
    renderBenchCharts(r, prevEntry ? prevEntry.result : null);
    if (!r) {
      wrap.appendChild(el("p", "muted", running ? "Results appear when the run finishes." : "No run yet."));
      return;
    }
    var i, rows = [];
    wrap.appendChild(el("p", "muted", "Run " + (d.run || "?") + (r.model ? " - model " + r.model : "") + (r.timestamp ? " - " + r.timestamp : "") +
      " (suite " + (r.suite || "quick") + "; the launcher's Bench tab and xenithium-bench compare read the same run)."));
    rows.push(["Decode, 1 user" + (r.decode_mix ? " (" + r.decode_mix + ")" : ""), benchCell(r.decode_tps, 1) + " tok/s"]);
    for (i = 0; r.decode_mixes && i < r.decode_mixes.length; i += 1) {
      rows.push(["Decode, " + (r.decode_mixes[i].mix || "?"), benchCell(r.decode_mixes[i].decode_tps, 1) + " tok/s"]);
    }
    if (r.peak_total_tps !== null && r.peak_total_tps !== undefined) { rows.push(["Peak total", benchCell(r.peak_total_tps, 0) + " tok/s"]); }
    if (r.quality_pct !== null && r.quality_pct !== undefined) { rows.push(["Answer quality", benchCell(r.quality_pct, 1) + " %"]); }
    if (r.best_tokens_per_joule) { rows.push(["Best tokens per joule", benchCell(r.best_tokens_per_joule, 2)]); }
    wrap.appendChild(benchTable("Headline", ["What", "Result"], rows));
    if (r.concurrency && r.concurrency.length) {
      rows = [];
      for (i = 0; i < r.concurrency.length; i += 1) { rows.push([String(r.concurrency[i].streams || "?"), benchCell(r.concurrency[i].total_tps, 0) + " tok/s"]); }
      wrap.appendChild(benchTable("Users at once", ["Users", "All together"], rows));
    }
    if (r.prefill && r.prefill.length) {
      rows = [];
      for (i = 0; i < r.prefill.length; i += 1) { rows.push([String(r.prefill[i].depth || "?"), benchCell(r.prefill[i].prefill_tps, 0) + " tok/s", benchCell(r.prefill[i].ttft_ms, 0) + " ms"]); }
      wrap.appendChild(benchTable("Prompt reading", ["Prompt", "Read speed", "First token"], rows));
    }
    if (r.deep_decode && r.deep_decode.length) {
      rows = [];
      for (i = 0; i < r.deep_decode.length; i += 1) { rows.push([String(r.deep_decode[i].depth || "?"), benchCell(r.deep_decode[i].decode_tps, 1) + " tok/s"]); }
      wrap.appendChild(benchTable("Decode deep in a long prompt", ["Depth", "Decode"], rows));
    }
    if (r.decode_by_category && r.decode_by_category.length) {
      rows = [];
      for (i = 0; i < r.decode_by_category.length; i += 1) { rows.push([String(r.decode_by_category[i].category || "?"), benchCell(r.decode_by_category[i].decode_tps, 1) + " tok/s"]); }
      wrap.appendChild(benchTable("Decode by kind of text", ["Kind", "Decode"], rows));
    }
  }
  function benchSchedule() {
    if (bench.timer) { clearTimeout(bench.timer); bench.timer = null; }
    if (bench.data && bench.data.state === "running") {
      bench.timer = setTimeout(function () {
        bench.timer = null;
        var panel = $("panel-bench");
        if (!document.hidden && panel && !panel.hasAttribute("hidden")) { refreshBench(); } else { benchSchedule(); }
      }, BENCH_POLL_MS);
    }
  }
  function refreshBench() {
    if (!state.authed || bench.loading) { return; }
    bench.loading = true;
    fetch(END_BENCH, { method: "GET", headers: bearer(), cache: "no-store" }).then(function (resp) {
      if (resp.status === 401 || resp.status === 403) {
        setMsg($("bench-msg"), "The endpoint rejected the key (HTTP " + resp.status + "). Lock and re-enter it.", "bad");
        return null;
      }
      if (!resp.ok) {
        setMsg($("bench-msg"), "Endpoint returned HTTP " + resp.status + " on " + END_BENCH + " (a server without the Benchmark tab?).", "bad");
        return null;
      }
      return resp.json().then(function (data) { renderBench(data); });
    }).catch(function () {
      setMsg($("bench-msg"), "Cannot reach " + END_BENCH + " on this endpoint.", "bad");
    }).then(function () {
      bench.loading = false;
      benchSchedule();
    });
  }
  function benchAction(action) {
    if (!state.authed) { return; }
    var h = bearer();
    h["Content-Type"] = "application/json";
    fetch(END_BENCH, { method: "POST", headers: h, cache: "no-store", body: JSON.stringify({ action: action }) }).then(function (resp) {
      return resp.json().then(function (data) {
        if (!resp.ok) {
          var m = (data && data.error && data.error.message) ? String(data.error.message) : ("HTTP " + resp.status);
          setMsg($("bench-msg"), "Could not " + action + " the benchmark: " + m, "bad");
        }
      }, function () { setMsg($("bench-msg"), "HTTP " + resp.status + " on " + END_BENCH + ".", "bad"); });
    }).catch(function () {
      setMsg($("bench-msg"), "Cannot reach " + END_BENCH + " on this endpoint.", "bad");
    }).then(function () { refreshBench(); });
  }
  function startBench() { benchAction("start"); }
  function stopBench() { benchAction("stop"); }
  function wireBench() {
    var b = $("bench-start");
    if (b) { b.addEventListener("click", startBench); }
    b = $("bench-stop");
    if (b) { b.addEventListener("click", stopBench); }
    b = $("bench-refresh");
    if (b) { b.addEventListener("click", refreshBench); }
    b = $("bench-copy-x");
    if (b) {
      b.setAttribute("data-label", "Copy X Post");
      b.addEventListener("click", function () {
        if (!bench.data || !bench.data.result) { return; }
        copyText(formatBenchXPost(bench.data.result), b);
      });
    }
    renderBench();
  }

  /* ------------------------------------- Metrics tab ---------------------------------- */
  var SVG_NS = "http://www.w3.org/2000/svg";   /* the SVG namespace name, an identifier: nothing is fetched from it */
  var MX_POLL_MS = 2000;
  var MX_POLL_HOUR_MS = 10000;
  var MX_SLOTS = 8;
  var MX_PLOT_H = 160;
  var MX_AXIS_H = 24;
  var MX_PAD_TOP = 10;
  var MX_LEFT = 48;
  var MX_RIGHT = 46;
  var mx = { view: "live", latWindow: 30, samples: [], instance: null, seq: 0, window: 600, interval: 2, capacity: 300, cards: [],
             sampling: false, timer: null, loading: false, stale: false, slots: {}, nextSlot: {}, charts: [],
             hover: null, resizeTimer: null };

  function svgEl(tag, cls, attrs) {
    var n = document.createElementNS(SVG_NS, tag);
    if (cls) { n.setAttribute("class", cls); }
    var k;
    for (k in attrs) { if (Object.prototype.hasOwnProperty.call(attrs, k)) { n.setAttribute(k, String(attrs[k])); } }
    return n;
  }
  function isNum(v) { return typeof v === "number" && isFinite(v); }
  function groupDigits(v, digits) {
    var s = Math.abs(v).toFixed(digits || 0);
    var parts = s.split(".");
    parts[0] = parts[0].replace(/\B(?=(\d{3})+(?!\d))/g, ",");
    return (v < 0 ? "-" : "") + parts.join(".");
  }
  function mxFmt(v, digits) {
    if (!isNum(v)) { return "n/a"; }
    if (Math.abs(v) >= 1e6) { return (v / 1e6).toFixed(1) + "M"; }
    return groupDigits(v, digits);
  }
  function mxTick(v, step, top) {
    if (top >= 10000) { return v === 0 ? "0" : (v >= 1e6 ? (v / 1e6) + "M" : (v / 1000) + "K"); }
    var d = step >= 1 ? 0 : (step >= 0.1 ? 1 : 2);
    return groupDigits(v, d);
  }
  function niceStep(raw) {
    if (!(raw > 0)) { return 1; }
    var p = Math.pow(10, Math.floor(Math.log(raw) / Math.LN10));
    var f = raw / p;
    return (f <= 1 ? 1 : f <= 2 ? 2 : f <= 2.5 ? 2.5 : f <= 5 ? 5 : 10) * p;
  }
  function clockOf(wall) {
    if (!isNum(wall)) { return ""; }
    return new Date(wall * 1000).toTimeString().slice(0, 8);
  }
  function mxSlot(kind, id) {
    var key = kind + ":" + id;
    if (mx.slots[key] === undefined) {
      mx.nextSlot[kind] = (mx.nextSlot[kind] || 0) + 1;
      mx.slots[key] = mx.nextSlot[kind];
    }
    return mx.slots[key];
  }
  function mxCopyNames() {
    var names = [], seen = {}, i, j, cs;
    for (i = 0; i < mx.samples.length; i += 1) {
      cs = Array.isArray(mx.samples[i].copies) ? mx.samples[i].copies : [];
      for (j = 0; j < cs.length; j += 1) {
        if (cs[j] && typeof cs[j].name === "string" && !seen[cs[j].name]) { seen[cs[j].name] = true; names.push(cs[j].name); }
      }
    }
    return names;
  }
  function mxCardIds() {
    var ids = [], seen = {}, i, j, cs;
    for (i = 0; i < mx.samples.length; i += 1) {
      cs = Array.isArray(mx.samples[i].cards) ? mx.samples[i].cards : [];
      for (j = 0; j < cs.length; j += 1) {
        if (cs[j] && isNum(cs[j].card) && !seen[cs[j].card]) { seen[cs[j].card] = true; ids.push(cs[j].card); }
      }
    }
    return ids.sort(function (a, b) { return a - b; });
  }
  function mxFind(list, key, id) {
    var i;
    if (!Array.isArray(list)) { return null; }
    for (i = 0; i < list.length; i += 1) { if (list[i] && list[i][key] === id) { return list[i]; } }
    return null;
  }
  function mxField(s, kind, id, field) {
    var e = kind === "copy" ? mxFind(s.copies, "name", id) : mxFind(s.cards, "card", id);
    return (e && isNum(e[field])) ? e[field] : null;
  }
  function mxSum(s, field) {
    var cs = Array.isArray(s.copies) ? s.copies : [], tot = 0, any = false, i;
    for (i = 0; i < cs.length; i += 1) { if (cs[i] && isNum(cs[i][field])) { tot += cs[i][field]; any = true; } }
    return any ? tot : null;
  }
  function mxSeries(id, label, slot, fn) {
    var vals = [], i;
    for (i = 0; i < mx.samples.length; i += 1) { vals.push(fn(mx.samples[i])); }
    return { id: id, label: label, slot: slot, vals: vals };
  }
  function mxEntitySeries(kind, ids, field, fold, label) {
    var out = [], i, rest;
    for (i = 0; i < ids.length; i += 1) {
      (function (id) {
        out.push(mxSeries(kind + ":" + id, label(id), mxSlot(kind, id), function (s) { return mxField(s, kind, id, field); }));
      }(ids[i]));
    }
    if (out.length > MX_SLOTS) {
      rest = ids.slice(MX_SLOTS - 1);
      out = out.slice(0, MX_SLOTS - 1);
      out.push(mxSeries(kind + ":other", "other " + rest.length + " (" + fold + ")", MX_SLOTS, function (s) {
        var tot = 0, n = 0, j, v;
        for (j = 0; j < rest.length; j += 1) { v = mxField(s, kind, rest[j], field); if (v !== null) { tot += v; n += 1; } }
        return n ? (fold === "sum" ? tot : tot / n) : null;
      }));
    }
    return out;
  }
  function mxCopySeries(field, agg, oneLabel, fold) {
    var names = mxCopyNames();
    if (names.length <= 1) {
      return [mxSeries("copy", oneLabel, 1, function (s) { return names.length ? mxField(s, "copy", names[0], field) : null; })];
    }
    var out = agg ? [mxSeries("all", "all copies", 0, agg)] : [];
    return out.concat(mxEntitySeries("copy", names, field, fold || "mean", function (n) { return n; }));
  }
  function mxCardSeries(field, fold) {
    return mxEntitySeries("card", mxCardIds(), field, fold, function (c) { return "card " + c; });
  }
  function mxCumulative(name, field) {
    var vals = [], tot = null, prev = null, i, v;
    for (i = 0; i < mx.samples.length; i += 1) {
      v = mxField(mx.samples[i], "copy", name, field);
      if (v !== null) {
        if (tot === null) { tot = 0; } else if (prev !== null) { tot += (v >= prev ? v - prev : v); }
        prev = v;
      }
      vals.push(tot);
    }
    return vals;
  }
  function mxEventSeries(field, label, slot) {
    var names = mxCopyNames(), per = [], vals = [], i, j, tot, any;
    for (j = 0; j < names.length; j += 1) { per.push(mxCumulative(names[j], field)); }
    for (i = 0; i < mx.samples.length; i += 1) {
      tot = 0; any = false;
      for (j = 0; j < per.length; j += 1) { if (per[j][i] !== null) { tot += per[j][i]; any = true; } }
      vals.push(any ? tot : null);
    }
    return { id: field, label: label, slot: slot, vals: vals };
  }
  function mxLat(s, key, q) {
    var l = (s.lat && typeof s.lat === "object") ? s.lat[key] : null;
    return (l && isNum(l[q]) && isNum(l.n) && l.n > 0) ? l[q] : null;
  }
  function mxPct3(key, scale) {
    var qs = [["p50", "median (p50)", 1], ["p90", "p90", 2], ["p99", "p99", 3]], out = [], i;
    for (i = 0; i < qs.length; i += 1) {
      (function (q) {
        out.push(mxSeries("lat:" + key + ":" + q[0], q[1], q[2], function (s) {
          var v = mxLat(s, key, q[0]);
          return v === null ? null : v * scale;
        }));
      }(qs[i]));
    }
    return out;
  }
  function mxTrail(fn) {
    var raw = null, n = Math.max(1, Math.round(mx.latWindow / (mx.interval > 0 ? mx.interval : 2)));
    return function (s) {
      var i, k, tot, c;
      if (raw === null) { raw = []; for (i = 0; i < mx.samples.length; i += 1) { raw.push(fn(mx.samples[i])); } }
      i = mx.samples.indexOf(s);
      if (i < 0) { return fn(s); }
      tot = 0; c = 0;
      for (k = Math.max(0, i - n + 1); k <= i; k += 1) { if (raw[k] !== null && raw[k] !== undefined) { tot += raw[k]; c += 1; } }
      return c ? tot / c : null;
    };
  }
  function mxFinishReasons() {
    var order = ["stop", "length", "cancelled", "error", "expired"], seen = {}, out = [], i, j, k, cs, fp;
    for (i = 0; i < mx.samples.length; i += 1) {
      cs = Array.isArray(mx.samples[i].copies) ? mx.samples[i].copies : [];
      for (j = 0; j < cs.length; j += 1) {
        fp = (cs[j] && cs[j].finish_ps && typeof cs[j].finish_ps === "object") ? cs[j].finish_ps : null;
        if (!fp) { continue; }
        for (k in fp) { if (Object.prototype.hasOwnProperty.call(fp, k) && isNum(fp[k]) && fp[k] > 0) { seen[k] = true; } }
      }
    }
    for (i = 0; i < order.length; i += 1) { if (seen[order[i]]) { out.push(order[i]); delete seen[order[i]]; } }
    for (k in seen) { if (Object.prototype.hasOwnProperty.call(seen, k)) { out.push(k); } }
    return out.slice(0, 5);
  }
  function mxFinishRate(s, reason) {
    var cs = Array.isArray(s.copies) ? s.copies : [], tot = 0, any = false, i;
    for (i = 0; i < cs.length; i += 1) {
      if (cs[i] && cs[i].finish_ps && isNum(cs[i].finish_ps[reason])) { tot += cs[i].finish_ps[reason]; any = true; }
    }
    return any ? tot : null;
  }
  var MX_LAT_SUB = "p50, p90 and p99 of the requests in the trailing window (30 s live, 60 s in the hour view), from the " +
    "server's histogram, interpolated inside its buckets; empty while none finished in the window.";
  var MX_COPY_FIELDS = ["tps", "per_request_tps", "steps_ps", "spec_steps_ps", "tok_per_step", "running", "waiting", "slots",
    "kv_used_pct", "kv_used_tokens", "kv_pool_tokens", "prompt_tps", "prefix_hit_pct", "spec_accept_pct", "started_ps",
    "spill_saves", "spill_restores", "spill_index_moved", "preemptions"];
  var MX_CARD_FIELDS = ["power_w", "busy_pct", "freq_mhz", "temp_c", "vram_used_gib"];
  var MX_LAT_KEYS = ["ttft", "itl", "tpot", "e2e", "queue", "prefill", "plen", "glen"];

  var MX_CHARTS = [
    { id: "tps", title: "Decode speed, all requests (tok/s)", unit: "tok/s", digits: 1,
      sub: "Tokens generated per second by all requests together.",
      series: function () {
        return mxCopySeries("tps", function (s) { return mxSum(s, "tps"); }, "all requests", "sum");
      } },
    { id: "perreq", title: "Speed per request (tok/s)", unit: "tok/s", digits: 1,
      sub: "Decode speed over the requests running; empty while none runs.",
      series: function () {
        return mxCopySeries("per_request_tps", function (s) {
          var t = mxSum(s, "tps"), r = mxSum(s, "running");
          return (t !== null && r) ? t / r : null;
        }, "per request");
      } },
    { id: "req", title: "Requests", unit: "requests", digits: 0,
      sub: "Running, waiting in the server for a slot, and held at this port when every slot is taken.",
      series: function () {
        return [mxSeries("running", "running", 1, function (s) { return mxSum(s, "running"); }),
                mxSeries("waiting", "waiting in the server", 2, function (s) { return mxSum(s, "waiting"); }),
                mxSeries("port", "waiting at this port", 3, function (s) { return isNum(s.port_waiting) ? s.port_waiting : null; })];
      } },
    { id: "kv", title: "KV cache in use (%)", unit: "%", digits: 1, fixed: [0, 100],
      sub: "Share of the KV pool held by requests (and parked prefix-cache sequences).",
      series: function () { return mxCopySeries("kv_used_pct", null, "KV pool"); } },
    { id: "steps", title: "Engine steps per second", unit: "steps/s", digits: 0,
      sub: "Decode steps the engine runs; a dip with requests running is a stall.",
      series: function () { return mxCopySeries("steps_ps", null, "engine steps"); } },
    { id: "tpstep", title: "Tokens per step, with the drafter", unit: "tokens", digits: 2,
      sub: "1 + accepted draft tokens per speculative step (as xenithium-bench reports it); empty without a drafter or when idle.",
      series: function () { return mxCopySeries("tok_per_step", null, "tokens per step"); } },
    { id: "ttft", title: "Time to first token (ms)", unit: "ms", digits: 0, sub: MX_LAT_SUB,
      series: function () { return mxPct3("ttft", 1000); } },
    { id: "itl", title: "Inter-token latency (ms)", unit: "ms", digits: 1,
      sub: "Gap between one step's tokens for a request and the previous step's. " + MX_LAT_SUB,
      series: function () { return mxPct3("itl", 1000); } },
    { id: "e2e", title: "End-to-end request latency (s)", unit: "s", digits: 2, sub: MX_LAT_SUB,
      series: function () { return mxPct3("e2e", 1); } },
    { id: "queue", title: "Queue time (ms)", unit: "ms", digits: 1,
      sub: "Time a request waited for a slot. " + MX_LAT_SUB,
      series: function () { return mxPct3("queue", 1000); } },
    { id: "pfdec", title: "Prefill and decode speed (tok/s)", unit: "tok/s", digits: 0,
      sub: "Prompt tokens the engine prefilled per second, smoothed as a trailing 30 s average (60 s in the hour view) because prefill comes in bursts, next to the tokens it generated per second (as read, not smoothed).",
      series: function () {
        return [mxSeries("prefill", "prefill (prompt tokens), trailing average", 1, mxTrail(function (s) { return mxSum(s, "prompt_tps"); })),
                mxSeries("decode", "decode (generated tokens)", 2, function (s) { return mxSum(s, "tps"); })];
      } },
    { id: "prefix", title: "Prefix-cache hit rate (%)", unit: "%", digits: 1, fixed: [0, 100],
      sub: "Share of prompt tokens continued from the prefix cache instead of prefilled, over the trailing 30 s (the hour view averages the 10 s readings).",
      series: function () { return mxCopySeries("prefix_hit_pct", null, "prefix-cache hits"); } },
    { id: "accept", title: "Drafter acceptance (%)", unit: "%", digits: 1, fixed: [0, 100],
      sub: "Draft tokens the model accepted out of those proposed in each interval; empty without a drafter or when idle.",
      series: function () { return mxCopySeries("spec_accept_pct", null, "drafter acceptance"); } },
    { id: "rate", title: "Requests started per second", unit: "requests/s", digits: 2,
      sub: "Requests that began, as a trailing 30 s rate (60 s in the hour view): one reading of 2 s holds too few requests to give a steady rate.",
      series: function () {
        return [mxSeries("started", "started", 1, mxTrail(function (s) { return mxSum(s, "started_ps"); }))];
      } },
    { id: "ended", title: "Requests ended per second, by reason", unit: "requests/s", digits: 2,
      sub: "Requests that ended, one line per reason, as a trailing 30 s rate (60 s in the hour view).",
      series: function () {
        var out = [], rs = mxFinishReasons(), i;
        for (i = 0; i < rs.length; i += 1) {
          (function (r, slot) {
            out.push(mxSeries("fin:" + r, r, slot, mxTrail(function (s) { return mxFinishRate(s, r); })));
          }(rs[i], i + 1));
        }
        return out;
      } },
    { id: "plen", title: "Prompt length (tokens)", unit: "tokens", digits: 0,
      sub: "Prompt tokens per request: p50, p90 and p99 of the requests that ended in the trailing window.",
      series: function () { return mxPct3("plen", 1); } },
    { id: "glen", title: "Output length (tokens)", unit: "tokens", digits: 0,
      sub: "Generated tokens per request: p50, p90 and p99 of the requests that ended in the trailing window.",
      series: function () { return mxPct3("glen", 1); } },
    { id: "temp", title: "Card temperature (\u00b0C)", unit: "\u00b0C", digits: 0,
      sub: "Package temperature of each card (hwmon).",
      series: function () { return mxCardSeries("temp_c", "mean"); } },
    { id: "power", title: "Card power (W)", unit: "W", digits: 0, ref: "cap",
      sub: "Board power of each card, from its energy counter over the last interval.",
      series: function () { return mxCardSeries("power_w", "sum"); } },
    { id: "busy", title: "Cards busy (%)", unit: "%", digits: 0, fixed: [0, 100],
      sub: "Share of each interval the card's GT was out of its idle state (the xe driver's idle counter).",
      series: function () { return mxCardSeries("busy_pct", "mean"); } },
    { id: "events", title: "Spill and preemption events", unit: "events", digits: 0,
      sub: "Counted since the start of the window: Tier-2 spill saves and restores, index moves, preemptions.",
      series: function () {
        return [mxEventSeries("spill_saves", "spill saves", 1), mxEventSeries("spill_restores", "spill restores", 2),
                mxEventSeries("spill_index_moved", "index moved", 3), mxEventSeries("preemptions", "preemptions", 4)];
      } }
  ];

  function mxBuildCharts() {
    var host = $("mx-charts");
    if (!host || mx.charts.length) { return; }
    var i, def, fig, head, plot, svg, tip, legend, det, tableWrap;
    for (i = 0; i < MX_CHARTS.length; i += 1) {
      def = MX_CHARTS[i];
      fig = el("figure", "card mx-chart");
      head = el("h3", null, def.title);
      fig.appendChild(head);
      fig.appendChild(el("p", "mx-sub", def.sub));
      legend = el("div", "mx-legend");
      fig.appendChild(legend);
      plot = el("div", "mx-plot");
      svg = svgEl("svg", null, { role: "img", tabindex: "0", "aria-label": def.title + " chart. Arrow keys read the values." });
      tip = el("div", "mx-tip");
      tip.setAttribute("hidden", "");
      tip.setAttribute("aria-live", "polite");
      plot.appendChild(svg);
      plot.appendChild(tip);
      fig.appendChild(plot);
      det = el("details", "mx-table");
      det.appendChild(el("summary", null, "Table"));
      tableWrap = el("div", "mx-scroll");
      det.appendChild(tableWrap);
      fig.appendChild(det);
      host.appendChild(fig);
      mx.charts.push({ def: def, fig: fig, legend: legend, plot: plot, svg: svg, tip: tip, det: det, tableWrap: tableWrap,
                       series: [], x0: 0, xs: [], ys: [], geo: null, index: -1 });
      (function (ch) {
        svg.addEventListener("pointermove", function (ev) { mxPointer(ch, ev); });
        svg.addEventListener("pointerleave", function () { mxHide(ch); });
        svg.addEventListener("focus", function () { mxShowAt(ch, mx.samples.length - 1); });
        svg.addEventListener("blur", function () { mxHide(ch); });
        svg.addEventListener("keydown", function (ev) { mxKey(ch, ev); });
        det.addEventListener("toggle", function () { if (det.open) { mxTable(ch); } });
      }(mx.charts[mx.charts.length - 1]));
    }
  }

  function mxDrawChart(ch) {
    var def = ch.def, svg = ch.svg, n = mx.samples.length;
    var W = Math.max(280, Math.round(ch.plot.clientWidth || 480));
    var H = MX_PAD_TOP + MX_PLOT_H + MX_AXIS_H;
    var pw = W - MX_LEFT - MX_RIGHT, top = MX_PAD_TOP, bottom = MX_PAD_TOP + MX_PLOT_H;
    clearNode(svg);
    svg.setAttribute("viewBox", "0 0 " + W + " " + H);
    svg.setAttribute("height", String(H));
    ch.series = n ? def.series() : [];
    var last = n ? mx.samples[n - 1] : null;
    var tEnd = last ? last.t : 0, tStart = tEnd - mx.window;
    var i, j, s, v, max = 0;
    for (i = 0; i < ch.series.length; i += 1) {
      for (j = 0; j < n; j += 1) { v = ch.series[i].vals[j]; if (v !== null && v > max) { max = v; } }
    }
    var refVal = null, refText = "";
    if (def.ref === "cap" && mx.cards.length) {
      var caps = {}, capList = [];
      for (i = 0; i < mx.cards.length; i += 1) {
        v = mx.cards[i] ? mx.cards[i].cap_w : null;
        if (isNum(v) && !caps[v]) { caps[v] = true; capList.push(v); }
      }
      if (capList.length === 1) { refVal = capList[0]; refText = "limit " + groupDigits(refVal, 0) + " W"; }
    }
    var lo = 0, hi, step;
    if (def.fixed) { hi = def.fixed[1]; step = 25; } else {
      hi = Math.max(max, refVal || 0);
      step = niceStep((hi > 0 ? hi * 1.08 : 1) / 4);
      hi = Math.max(step, Math.ceil((hi > 0 ? hi * 1.04 : 1) / step) * step);
    }
    function X(t) { return MX_LEFT + (t - tStart) / mx.window * pw; }
    function Y(val) { return bottom - (Math.max(lo, Math.min(hi, val)) - lo) / (hi - lo) * MX_PLOT_H; }
    ch.geo = { X: X, Y: Y, top: top, bottom: bottom, W: W, pw: pw, hi: hi, step: step };
    var gy, txt;
    for (v = lo; v <= hi + 1e-9; v += step) {
      gy = Math.round(Y(v)) + 0.5;
      svg.appendChild(svgEl("line", v === lo ? "mx-baseline" : "mx-gridline", { x1: MX_LEFT, x2: MX_LEFT + pw, y1: gy, y2: gy }));
      txt = svgEl("text", "mx-tick", { x: MX_LEFT - 6, y: gy + 4, "text-anchor": "end" });
      txt.textContent = mxTick(v, step, hi);
      svg.appendChild(txt);
    }
    var mins = Math.max(1, Math.round(mx.window / 60)), steps = [1, 2, 5, 10, 15, 30, 60], tickEvery = mins, m, tx;
    for (m = 0; m < steps.length; m += 1) { if (mins / steps[m] + 1 <= Math.max(2, Math.floor(pw / 64))) { tickEvery = steps[m]; break; } }
    for (m = 0; m <= mins; m += tickEvery) {
      tx = X(tEnd - m * 60);
      txt = svgEl("text", "mx-tick", { x: tx, y: bottom + 16, "text-anchor": m === 0 ? "end" : (m === mins ? "start" : "middle") });
      txt.textContent = m === 0 ? "now" : "-" + m + " min";
      svg.appendChild(txt);
    }
    if (refVal !== null) {
      var ry = Math.round(Y(refVal)) + 0.5;
      svg.appendChild(svgEl("line", "mx-ref", { x1: MX_LEFT, x2: MX_LEFT + pw, y1: ry, y2: ry }));
      txt = svgEl("text", "mx-reflabel", { x: MX_LEFT + 4, y: ry - 5 });
      txt.textContent = refText;
      svg.appendChild(txt);
    }
    var d, pts, ends = [];
    for (i = 0; i < ch.series.length; i += 1) {
      s = ch.series[i];
      d = ""; pts = 0;
      for (j = 0; j < n; j += 1) {
        v = s.vals[j];
        if (v === null || (mx.samples[j].gap && j > 0)) { if (pts === 1) { d += " l0 0"; } pts = 0; }
        if (v === null) { continue; }
        d += (pts === 0 ? " M" : " L") + X(mx.samples[j].t).toFixed(1) + " " + Y(v).toFixed(1);
        pts += 1;
      }
      if (pts === 1) { d += " l0 0"; }
      if (d) { svg.appendChild(svgEl("path", "mx-line c" + s.slot, { d: d })); }
      v = n ? s.vals[n - 1] : null;
      if (v !== null) { ends.push({ s: s, y: Y(v), v: v }); }
    }
    var labels = ch.series.length <= 4, k;
    ends.sort(function (a, b) { return a.y - b.y; });
    for (k = 1; k < ends.length; k += 1) { if (ends[k].y - ends[k - 1].y < 13) { labels = false; } }
    for (k = 0; k < ends.length; k += 1) {
      svg.appendChild(svgEl("circle", "mx-dot c" + ends[k].s.slot, { cx: X(tEnd).toFixed(1), cy: ends[k].y.toFixed(1), r: 4 }));
      if (labels) {
        txt = svgEl("text", "mx-endval", { x: (X(tEnd) + 8).toFixed(1), y: (ends[k].y + 4).toFixed(1) });
        txt.textContent = mxFmt(ends[k].v, def.digits);
        svg.appendChild(txt);
      }
    }
    if (!n || !ch.series.length || !ends.length && !mxAnyValue(ch.series)) {
      txt = svgEl("text", "mx-note", { x: MX_LEFT + pw / 2, y: top + MX_PLOT_H / 2, "text-anchor": "middle" });
      txt.textContent = !n ? "Waiting for the first readings ..." : (!ch.series.length ? "Not exposed on this machine" : "No values in this window");
      svg.appendChild(txt);
    }
    ch.cross = svgEl("line", "mx-cross", { x1: 0, x2: 0, y1: top, y2: bottom, visibility: "hidden" });
    svg.appendChild(ch.cross);
    svg.appendChild(svgEl("rect", "mx-hit", { x: MX_LEFT, y: top, width: pw, height: MX_PLOT_H }));
    mxLegend(ch);
    if (ch.det.open) { mxTable(ch); }
  }
  function mxAnyValue(series) {
    var i, j;
    for (i = 0; i < series.length; i += 1) { for (j = 0; j < series[i].vals.length; j += 1) { if (series[i].vals[j] !== null) { return true; } } }
    return false;
  }
  function mxLegend(ch) {
    clearNode(ch.legend);
    if (ch.series.length < 2) { return; }
    var i, key;
    for (i = 0; i < ch.series.length; i += 1) {
      key = el("span", "mx-key");
      key.appendChild(el("span", "mx-sw c" + ch.series[i].slot));
      key.appendChild(el("span", null, ch.series[i].label));
      ch.legend.appendChild(key);
    }
  }
  function mxTable(ch) {
    clearNode(ch.tableWrap);
    if (!ch.series.length) { ch.tableWrap.appendChild(el("p", "muted", "No values.")); return; }
    var rows = [], i, j, v, mn, mxv, tot, cnt, now;
    for (i = 0; i < ch.series.length; i += 1) {
      mn = null; mxv = null; tot = 0; cnt = 0; now = null;
      for (j = 0; j < ch.series[i].vals.length; j += 1) {
        v = ch.series[i].vals[j];
        if (v === null) { continue; }
        mn = mn === null ? v : Math.min(mn, v); mxv = mxv === null ? v : Math.max(mxv, v); tot += v; cnt += 1; now = v;
      }
      rows.push([ch.series[i].label, mxFmt(now, ch.def.digits), mxFmt(mn, ch.def.digits),
                 mxFmt(cnt ? tot / cnt : null, ch.def.digits), mxFmt(mxv, ch.def.digits)]);
    }
    ch.tableWrap.appendChild(benchTable("The window, in " + ch.def.unit, ["Series", "Now", "Lowest", "Mean", "Highest"], rows));
  }
  function mxNearest(t) {
    var lo = 0, hi = mx.samples.length - 1, mid;
    if (hi < 0) { return -1; }
    while (hi - lo > 1) { mid = (lo + hi) >> 1; if (mx.samples[mid].t < t) { lo = mid; } else { hi = mid; } }
    return Math.abs(mx.samples[lo].t - t) <= Math.abs(mx.samples[hi].t - t) ? lo : hi;
  }
  function mxPointer(ch, ev) {
    if (!ch.geo || !mx.samples.length) { return; }
    var r = ch.svg.getBoundingClientRect();
    var scale = r.width ? ch.geo.W / r.width : 1;
    var x = (ev.clientX - r.left) * scale;
    var last = mx.samples[mx.samples.length - 1].t;
    var t = last - mx.window + (x - MX_LEFT) / ch.geo.pw * mx.window;
    mxShowAt(ch, mxNearest(t));
  }
  function mxKey(ch, ev) {
    var n = mx.samples.length, i = ch.index < 0 ? n - 1 : ch.index;
    if (ev.key === "ArrowLeft") { i -= 1; } else if (ev.key === "ArrowRight") { i += 1; }
    else if (ev.key === "Home") { i = 0; } else if (ev.key === "End") { i = n - 1; }
    else if (ev.key === "Escape") { mxHide(ch); return; } else { return; }
    ev.preventDefault();
    mxShowAt(ch, Math.max(0, Math.min(n - 1, i)));
  }
  function mxHide(ch) {
    ch.index = -1;
    if (mx.hover === ch) { mx.hover = null; }
    if (ch.cross) { ch.cross.setAttribute("visibility", "hidden"); }
    setHidden(ch.tip, true);
  }
  function mxShowAt(ch, i) {
    if (!ch.geo || i < 0 || i >= mx.samples.length) { mxHide(ch); return; }
    ch.index = i;
    ch.seq = mx.samples[i].seq;
    mx.hover = ch;
    var s = mx.samples[i], x = ch.geo.X(s.t), k, row, v;
    ch.cross.setAttribute("x1", x.toFixed(1));
    ch.cross.setAttribute("x2", x.toFixed(1));
    ch.cross.setAttribute("visibility", "visible");
    clearNode(ch.tip);
    var ago = Math.round(mx.samples[mx.samples.length - 1].t - s.t);
    ch.tip.appendChild(el("div", "mx-when", clockOf(s.wall) + " \u00b7 " + (ago < 1 ? "now" :
      (ago >= 60 ? Math.floor(ago / 60) + " min " : "") + (ago % 60) + " s ago")));
    for (k = 0; k < ch.series.length; k += 1) {
      v = ch.series[k].vals[i];
      row = el("div", "mx-row");
      row.appendChild(el("span", "mx-sw c" + ch.series[k].slot));
      row.appendChild(el("b", null, v === null ? "-" : mxFmt(v, ch.def.digits)));
      row.appendChild(el("span", null, ch.series[k].label));
      ch.tip.appendChild(row);
    }
    if (!ch.series.length) { ch.tip.appendChild(el("div", "mx-row", "no values")); }
    setHidden(ch.tip, false);
    var r = ch.svg.getBoundingClientRect(), scale = ch.geo.W ? (r.width || ch.geo.W) / ch.geo.W : 1;
    var px = x * scale, tw = ch.tip.offsetWidth || 160, left = px + 12;
    if (left + tw > (r.width || ch.geo.W)) { left = Math.max(0, px - 12 - tw); }
    ch.tip.style.left = Math.round(left) + "px";
  }
  function mxWindowDelta(field) {
    var names = mxCopyNames(), tot = 0, any = false, j, vals, k;
    for (j = 0; j < names.length; j += 1) {
      vals = mxCumulative(names[j], field);
      for (k = vals.length - 1; k >= 0; k -= 1) { if (vals[k] !== null) { tot += vals[k]; any = true; break; } }
    }
    return any ? tot : null;
  }
  function renderMxTiles() {
    var wrap = $("mx-tiles");
    if (!wrap) { return; }
    clearNode(wrap);
    var L = mx.samples.length ? mx.samples[mx.samples.length - 1] : null;
    if (!L) { return; }
    var tps = mxSum(L, "tps"), run = mxSum(L, "running"), slots = mxSum(L, "slots"), wait = mxSum(L, "waiting");
    var used = mxSum(L, "kv_used_tokens"), pool = mxSum(L, "kv_pool_tokens");
    var kv = (used !== null && pool) ? used / pool * 100 : null;
    var cs = Array.isArray(L.copies) ? L.copies : [], wsum = 0, wn = 0, i;
    for (i = 0; i < cs.length; i += 1) {
      if (cs[i] && isNum(cs[i].tok_per_step) && isNum(cs[i].spec_steps_ps) && cs[i].spec_steps_ps > 0) {
        wsum += cs[i].tok_per_step * cs[i].spec_steps_ps; wn += cs[i].spec_steps_ps;
      }
    }
    var cards = Array.isArray(L.cards) ? L.cards : [], pw = 0, pn = 0, bs = 0, bn = 0;
    for (i = 0; i < cards.length; i += 1) {
      if (cards[i] && isNum(cards[i].power_w)) { pw += cards[i].power_w; pn += 1; }
      if (cards[i] && isNum(cards[i].busy_pct)) { bs += cards[i].busy_pct; bn += 1; }
    }
    var waitAll = (wait !== null || isNum(L.port_waiting)) ? (wait || 0) + (isNum(L.port_waiting) ? L.port_waiting : 0) : null;
    wrap.appendChild(statCard("Decode, all requests", mxFmt(tps, 1), "tok/s"));
    wrap.appendChild(statCard("Per request", mxFmt((tps !== null && run) ? tps / run : null, 1), "tok/s"));
    wrap.appendChild(statCard("Running", mxFmt(run, 0) + " / " + mxFmt(slots, 0), "requests / slots"));
    wrap.appendChild(statCard("Waiting", mxFmt(waitAll, 0), "in the server + at this port"));
    wrap.appendChild(statCard("KV cache", kv === null ? "n/a" : kv.toFixed(1) + "%", pool ? "of " + mxFmt(pool, 0) + " tokens" : ""));
    wrap.appendChild(statCard("Engine steps", mxFmt(mxSum(L, "steps_ps"), 0), "per second"));
    wrap.appendChild(statCard("Tokens per step", wn ? (wsum / wn).toFixed(2) : "n/a", "with the drafter"));
    wrap.appendChild(statCard("Cards' power", pn ? mxFmt(pw, 0) : "n/a", pn ? "W over " + pn + (pn === 1 ? " card" : " cards") : "W"));
    wrap.appendChild(statCard("Cards busy", bn ? (bs / bn).toFixed(0) + "%" : "n/a", bn ? "mean of " + bn + (bn === 1 ? " card" : " cards") : ""));
    var tt = mxLat(L, "ttft", "p50"), it = mxLat(L, "itl", "p50");
    var started = mxSum(L, "started_ps");
    wrap.appendChild(statCard("First token (median)", tt === null ? "n/a" : mxFmt(tt * 1000, 0), "ms, p99 " + (mxLat(L, "ttft", "p99") === null ? "n/a" : mxFmt(mxLat(L, "ttft", "p99") * 1000, 0))));
    wrap.appendChild(statCard("Between tokens (median)", it === null ? "n/a" : mxFmt(it * 1000, 1), "ms, p99 " + (mxLat(L, "itl", "p99") === null ? "n/a" : mxFmt(mxLat(L, "itl", "p99") * 1000, 1))));
    wrap.appendChild(statCard("Prefill", mxFmt(mxSum(L, "prompt_tps"), 0), "prompt tok/s"));
    wrap.appendChild(statCard("Requests", mxFmt(started, 2), "started per second"));
    var pfx = [], acc = [];
    for (i = 0; i < cs.length; i += 1) {
      if (cs[i] && isNum(cs[i].prefix_hit_pct)) { pfx.push(cs[i].prefix_hit_pct); }
      if (cs[i] && isNum(cs[i].spec_accept_pct)) { acc.push(cs[i].spec_accept_pct); }
    }
    wrap.appendChild(statCard("Prefix-cache hits", pfx.length ? mxFmt(pfx.reduce(function (a, b) { return a + b; }, 0) / pfx.length, 1) + "%" : "n/a", "of prompt tokens"));
    wrap.appendChild(statCard("Drafter acceptance", acc.length ? mxFmt(acc.reduce(function (a, b) { return a + b; }, 0) / acc.length, 1) + "%" : "n/a", "of proposed tokens"));
    var counters = [["Spill saves", "spill_saves"], ["Spill restores", "spill_restores"],
                    ["Spill index moved", "spill_index_moved"], ["Preemptions", "preemptions"]];
    for (i = 0; i < counters.length; i += 1) {
      var d = mxWindowDelta(counters[i][1]);
      wrap.appendChild(statCard(counters[i][0], mxFmt(mxSum(L, counters[i][1]), 0),
        d === null ? "since the copy started" : "since start, +" + mxFmt(d, 0) + " in the window"));
    }
  }
  function renderMxCards() {
    var wrap = $("mx-cards");
    if (!wrap) { return; }
    clearNode(wrap);
    var L = mx.samples.length ? mx.samples[mx.samples.length - 1] : null;
    var live = (L && Array.isArray(L.cards)) ? L.cards : [];
    if (!mx.cards.length) {
      wrap.appendChild(el("p", "muted", L ? "Card sensors not exposed here (no xe card under /sys/class/drm)." : "Not loaded yet."));
      return;
    }
    var rows = [], i, c, g;
    for (i = 0; i < mx.cards.length; i += 1) {
      c = mx.cards[i] || {};
      g = mxFind(live, "card", c.card) || {};
      rows.push(["card " + (c.card !== undefined ? c.card : "?") + (c.bdf ? " (" + c.bdf + ")" : ""),
                 mxFmt(g.power_w, 0) + (isNum(c.cap_w) ? " of " + mxFmt(c.cap_w, 0) : "") + " W",
                 isNum(g.busy_pct) ? g.busy_pct.toFixed(0) + "%" : "n/a",
                 mxFmt(g.freq_mhz, 0) + (isNum(c.max_freq_mhz) ? " of " + mxFmt(c.max_freq_mhz, 0) : "") + " MHz",
                 isNum(g.temp_c) ? g.temp_c.toFixed(0) + " \u00b0C" : "n/a",
                 isNum(g.vram_used_gib) ? g.vram_used_gib.toFixed(1) + (isNum(c.vram_total_gib) ? " of " + c.vram_total_gib.toFixed(1) : "") + " GiB" : "n/a"]);
    }
    wrap.appendChild(benchTable("Reading of " + clockOf(L ? L.wall : null), ["Card", "Power", "Busy", "Clock", "Package",
      "VRAM (your programs)"], rows));
    wrap.appendChild(el("p", "mx-sub", "Power from the board's energy counter; busy and clock from the xe driver's idle counter and " +
      "act_freq; VRAM is what this user's programs hold on the card (kernel DRM fdinfo), others' are not visible without root."));
  }
  function renderMetrics() {
    mxBuildCharts();
    var i;
    for (i = 0; i < mx.charts.length; i += 1) {
      mx.charts[i].fig.className = "card mx-chart" + (mx.stale ? " stale" : "");
      mxDrawChart(mx.charts[i]);
    }
    if (mx.hover) {
      var ch = mx.hover, j;
      for (j = mx.samples.length - 1; j >= 0 && mx.samples[j].seq !== ch.seq; j -= 1) { /* find */ }
      if (j >= 0) { mxShowAt(ch, j); } else { mxHide(ch); }
    }
    renderMxTiles();
    renderMxCards();
  }
  function mxIngest(d) {
    if (!d || typeof d !== "object" || !Array.isArray(d.samples)) { return false; }
    var inst = typeof d.instance === "string" ? d.instance : "";
    if (inst !== mx.instance) { mx.samples = []; mx.seq = 0; mx.instance = inst; }
    if (isNum(d.lat_window_s) && d.lat_window_s > 0) { mx.latWindow = d.lat_window_s; }
    if (isNum(d.window_s) && d.window_s > 0) { mx.window = Math.min(d.window_s, 86400); }
    if (isNum(d.interval_s) && d.interval_s > 0) { mx.interval = d.interval_s; }
    if (isNum(d.capacity) && d.capacity > 0) { mx.capacity = Math.min(Math.floor(d.capacity), 20000); }
    mx.cards = Array.isArray(d.cards) ? d.cards : [];
    mx.sampling = d.sampling === true;
    var i, s;
    for (i = 0; i < d.samples.length; i += 1) {
      s = d.samples[i];
      if (!s || typeof s !== "object" || !isNum(s.seq) || !isNum(s.t) || s.seq <= mx.seq) { continue; }
      if (mx.samples.length && s.t < mx.samples[mx.samples.length - 1].t) { continue; }
      mx.samples.push(s);
      mx.seq = Math.floor(s.seq);
    }
    var lastT = mx.samples.length ? mx.samples[mx.samples.length - 1].t : 0;
    while (mx.samples.length && (mx.samples.length > mx.capacity || mx.samples[0].t < lastT - mx.window)) { mx.samples.shift(); }
    return true;
  }
  function mxVisible() {
    var p = $("panel-metrics");
    return state.authed && !document.hidden && !!p && !p.hasAttribute("hidden");
  }
  function mxStop() {
    if (mx.timer) { clearTimeout(mx.timer); mx.timer = null; }
  }
  function mxSchedule() {
    mxStop();
    if (mxVisible()) { mx.timer = setTimeout(function () { mx.timer = null; refreshMetrics(); }, mx.view === "hour" ? MX_POLL_HOUR_MS : MX_POLL_MS); }
  }
  function mxStart() {
    if (!mxVisible() || mx.timer || mx.loading) { return; }
    refreshMetrics();
  }
  function mxMessage() {
    var n = mx.samples.length;
    if (!n) { return "Waiting for the first readings ..."; }
    var span = mx.samples[n - 1].t - mx.samples[0].t;
    return (mx.view === "hour" ? "Last hour" : "Live") + " \u00b7 a reading every " + num(mx.interval, 0) + " s \u00b7 " + (span >= 60 ? Math.floor(span / 60) + " min " : "") +
      Math.round(span % 60) + " s of the last " + Math.round(mx.window / 60) + " min shown \u00b7 newest " +
      clockOf(mx.samples[n - 1].wall) + (mx.view === "hour" ? " \u00b7 only the time this page was open has readings" : "");
  }
  function refreshMetrics() {
    if (!state.authed || mx.loading || !mxVisible()) { return; }
    mx.loading = true;
    var asked = mx.view, query = [];
    if (asked === "hour") { query.push("view=hour"); }
    if (mx.instance && mx.seq > 0) { query.push("since=" + String(mx.seq)); }
    fetch(END_METRICS + (query.length ? "?" + query.join("&") : ""),
          { method: "GET", headers: bearer(), cache: "no-store" }).then(function (resp) {
      if (resp.status === 401 || resp.status === 403) {
        mx.stale = true;
        setMsg($("mx-msg"), "The endpoint rejected the key (HTTP " + resp.status + "). Lock and re-enter it.", "bad");
        return null;
      }
      if (!resp.ok) {
        mx.stale = true;
        setMsg($("mx-msg"), "Endpoint returned HTTP " + resp.status + " on " + END_METRICS + " (a server without the Metrics tab?).", "bad");
        return null;
      }
      return resp.json().then(function (data) {
        if (asked !== mx.view) { return; }
        mx.stale = !mxIngest(data);
        renderMetrics();
        setMsg($("mx-msg"), mxMessage(), null);
      });
    }).catch(function () {
      mx.stale = true;
      setMsg($("mx-msg"), "Cannot reach " + END_METRICS + " on this endpoint; the charts keep their last readings.", "warn");
    }).then(function () {
      mx.loading = false;
      if (mx.stale) { renderMetrics(); }
      if (mx.again) { mx.again = false; refreshMetrics(); return; }
      mxSchedule();
    });
  }
  function resetMetrics() {
    mxStop();
    mx.samples = []; mx.instance = null; mx.seq = 0; mx.cards = []; mx.stale = false; mx.hover = null; mx.view = "live";
    mxViewButtons();
    var i;
    for (i = 0; i < mx.charts.length; i += 1) { mxHide(mx.charts[i]); }
    clearNode($("mx-tiles"));
    clearNode($("mx-charts"));
    mx.charts = [];
    setMsg($("mx-msg"), "", null);
    var cards = $("mx-cards");
    if (cards) { clearNode(cards); cards.appendChild(el("p", "muted", "Not loaded yet.")); }
  }
  function mxViewButtons() {
    var live = $("mx-view-live"), hour = $("mx-view-hour");
    if (live) { live.setAttribute("aria-pressed", mx.view === "live" ? "true" : "false"); }
    if (hour) { hour.setAttribute("aria-pressed", mx.view === "hour" ? "true" : "false"); }
  }
  function mxSetView(v) {
    if (v === mx.view) { return; }
    mxStop();
    mx.view = v;
    mx.samples = []; mx.seq = 0; mx.instance = null; mx.stale = false;
    mx.window = v === "hour" ? 3600 : 600;
    mx.interval = v === "hour" ? 10 : 2;
    mxViewButtons();
    renderMetrics();
    setMsg($("mx-msg"), "Waiting for the first readings ...", null);
    if (!mx.loading) { refreshMetrics(); } else { mx.again = true; }
  }
  function csvCell(v) {
    if (v === null || v === undefined) { return ""; }
    if (typeof v === "number") { return isFinite(v) ? String(v) : ""; }
    var t = String(v);
    if (/^[=+\-@\t\r]/.test(t)) { t = "'" + t; }
    return /[",\r\n]/.test(t) ? '"' + t.replace(/"/g, '""') + '"' : t;
  }
  function mxCsv() {
    var names = mxCopyNames(), cards = mxCardIds(), head = ["time_utc", "seq", "gap", "port_waiting"], rows = [], i, j, k, s, e, c, l, f, row, reasons = {}, rs;
    for (i = 0; i < mx.samples.length; i += 1) {
      for (j = 0; j < (mx.samples[i].copies || []).length; j += 1) {
        e = mx.samples[i].copies[j];
        if (e && e.finish_ps && typeof e.finish_ps === "object") { for (k in e.finish_ps) { if (Object.prototype.hasOwnProperty.call(e.finish_ps, k)) { reasons[k] = true; } } }
      }
    }
    rs = Object.keys(reasons).sort();
    for (j = 0; j < names.length; j += 1) {
      for (k = 0; k < MX_COPY_FIELDS.length; k += 1) { head.push("copy " + names[j] + " " + MX_COPY_FIELDS[k]); }
      for (k = 0; k < rs.length; k += 1) { head.push("copy " + names[j] + " ended_" + rs[k] + "_ps"); }
    }
    for (j = 0; j < cards.length; j += 1) {
      for (k = 0; k < MX_CARD_FIELDS.length; k += 1) { head.push("card " + cards[j] + " " + MX_CARD_FIELDS[k]); }
    }
    for (j = 0; j < MX_LAT_KEYS.length; j += 1) {
      head.push("lat " + MX_LAT_KEYS[j] + " n", "lat " + MX_LAT_KEYS[j] + " p50", "lat " + MX_LAT_KEYS[j] + " p90", "lat " + MX_LAT_KEYS[j] + " p99", "lat " + MX_LAT_KEYS[j] + " mean");
    }
    rows.push(head.map(csvCell).join(","));
    for (i = 0; i < mx.samples.length; i += 1) {
      s = mx.samples[i];
      row = [isNum(s.wall) ? new Date(s.wall * 1000).toISOString() : "", s.seq, s.gap === true ? 1 : 0, s.port_waiting];
      for (j = 0; j < names.length; j += 1) {
        e = mxFind(s.copies, "name", names[j]);
        for (k = 0; k < MX_COPY_FIELDS.length; k += 1) { row.push(e && isNum(e[MX_COPY_FIELDS[k]]) ? e[MX_COPY_FIELDS[k]] : null); }
        for (k = 0; k < rs.length; k += 1) { row.push(e && e.finish_ps && isNum(e.finish_ps[rs[k]]) ? e.finish_ps[rs[k]] : null); }
      }
      for (j = 0; j < cards.length; j += 1) {
        c = mxFind(s.cards, "card", cards[j]);
        for (k = 0; k < MX_CARD_FIELDS.length; k += 1) { row.push(c && isNum(c[MX_CARD_FIELDS[k]]) ? c[MX_CARD_FIELDS[k]] : null); }
      }
      for (j = 0; j < MX_LAT_KEYS.length; j += 1) {
        l = (s.lat && typeof s.lat === "object") ? s.lat[MX_LAT_KEYS[j]] : null;
        f = ["n", "p50", "p90", "p99", "mean"];
        for (k = 0; k < f.length; k += 1) { row.push(l && isNum(l[f[k]]) ? l[f[k]] : null); }
      }
      rows.push(row.map(csvCell).join(","));
    }
    return rows.join("\r\n") + "\r\n";
  }
  function mxJson() {
    return JSON.stringify({ view: mx.view, instance: mx.instance, interval_s: mx.interval, window_s: mx.window,
                            lat_window_s: mx.latWindow, units: "latency in seconds, lengths in tokens, rates per second",
                            cards: mx.cards, samples: mx.samples }, null, 1);
  }
  function downloadBlob(text, mime, filename) {
    var blob = new Blob([text], { type: mime });
    var url = URL.createObjectURL(blob);
    var a = document.createElement("a");
    a.href = url;
    a.download = filename;
    document.body.appendChild(a);
    a.click();
    document.body.removeChild(a);
    setTimeout(function () { URL.revokeObjectURL(url); }, 2000);
  }
  function mxDownload(kind) {
    if (!mx.samples.length) { setMsg($("mx-msg"), "Nothing to download yet: no readings.", "warn"); return; }
    var last = mx.samples[mx.samples.length - 1], d = new Date((isNum(last.wall) ? last.wall : 0) * 1000), pad = function (v) { return (v < 10 ? "0" : "") + v; };
    var stamp = d.getUTCFullYear() + pad(d.getUTCMonth() + 1) + pad(d.getUTCDate()) + "-" + pad(d.getUTCHours()) + pad(d.getUTCMinutes()) + pad(d.getUTCSeconds()) + "Z";
    var csv = kind === "csv";
    downloadBlob(csv ? mxCsv() : mxJson(), csv ? "text/csv" : "application/json", "bline-metrics-" + mx.view + "-" + stamp + (csv ? ".csv" : ".json"));
  }
  function wireMetrics() {
    var b = $("mx-view-live");
    if (b) { b.addEventListener("click", function () { mxSetView("live"); }); }
    b = $("mx-view-hour");
    if (b) { b.addEventListener("click", function () { mxSetView("hour"); }); }
    b = $("mx-dl-csv");
    if (b) { b.addEventListener("click", function () { mxDownload("csv"); }); }
    b = $("mx-dl-json");
    if (b) { b.addEventListener("click", function () { mxDownload("json"); }); }
    window.addEventListener("resize", function () {
      if (mx.resizeTimer) { clearTimeout(mx.resizeTimer); }
      mx.resizeTimer = setTimeout(function () { mx.resizeTimer = null; if (mxVisible() && mx.charts.length) { renderMetrics(); } }, 150);
    });
  }

  /* ---------------------------------- tabs & wiring ---------------------------------- */
  var TAB_IDS = ["chat", "status", "metrics", "setup", "models", "bench"];

  function drawSparklineSvg(host, values, alt, fixedMax) {
    if (!host) { return null; }
    clearNode(host);
    var pts = [], i, v;
    for (i = 0; i < values.length; i += 1) {
      v = values[i];
      if (typeof v === "number" && isFinite(v)) { pts.push(v); }
    }
    var W = 280, H = 64, P = 5;
    var svg = svgEl("svg", "spark-svg", { viewBox: "0 0 " + W + " " + H, role: "img", "aria-label": "Trend sparkline" });
    svg.appendChild(svgEl("line", "mx-baseline", { x1: 0, x2: W, y1: H - P, y2: H - P }));
    if (pts.length === 0) {
      host.appendChild(svg);
      return null;
    }
    var minV = pts[0], maxV = pts[0];
    for (i = 1; i < pts.length; i += 1) {
      if (pts[i] < minV) { minV = pts[i]; }
      if (pts[i] > maxV) { maxV = pts[i]; }
    }
    var lo = 0;
    var hi = (fixedMax && fixedMax > maxV) ? fixedMax : Math.max(maxV * 1.15, 1);
    if (hi <= lo) { hi = lo + 1; }
    var denom = pts.length > 1 ? (pts.length - 1) : 1;
    var xAt = function (idx) { return pts.length > 1 ? (idx / denom) * (W - 2 * P) + P : (W / 2); };
    var yAt = function (val) { return (H - P) - (Math.max(lo, Math.min(hi, val)) - lo) / (hi - lo) * (H - 2 * P); };
    var d = "", area = "";
    for (i = 0; i < pts.length; i += 1) {
      d += (i === 0 ? "M" : " L") + xAt(i).toFixed(1) + " " + yAt(pts[i]).toFixed(1);
    }
    if (pts.length > 1) {
      area = d + " L" + xAt(pts.length - 1).toFixed(1) + " " + (H - P) + " L" + xAt(0).toFixed(1) + " " + (H - P) + " Z";
      svg.appendChild(svgEl("path", alt ? "spark-area alt" : "spark-area", { d: area }));
      svg.appendChild(svgEl("path", alt ? "spark-line alt" : "spark-line", { d: d }));
    }
    svg.appendChild(svgEl("circle", alt ? "spark-dot alt" : "spark-dot", {
      cx: xAt(pts.length - 1).toFixed(1), cy: yAt(pts[pts.length - 1]).toFixed(1), r: 3.5
    }));
    host.appendChild(svg);
    return { min: minV, max: maxV, last: pts[pts.length - 1], count: pts.length };
  }

  function renderStatusSparklines() {
    var hist = state.statusHistory || [];
    var tpsVals = [], kvVals = [], i, s, lastRun = null, lastSlots = null;
    for (i = 0; i < hist.length; i += 1) {
      s = hist[i];
      if (s && s.tps !== null) { tpsVals.push(s.tps); }
      if (s && s.kv_pct !== null) { kvVals.push(s.kv_pct); }
      if (s && s.running !== null) { lastRun = s.running; }
      if (s && s.slots !== null) { lastSlots = s.slots; }
    }
    var st = drawSparklineSvg($("spark-tps-host"), tpsVals, false, null);
    setText($("spark-tps-val"), st ? (st.last.toFixed(1) + " tok/s") : "\u2014");
    setText($("spark-tps-meta"), st
      ? (st.count + " sample" + (st.count === 1 ? "" : "s") + " \u00b7 min " + st.min.toFixed(1) + " \u00b7 max " + st.max.toFixed(1) + " tok/s")
      : "Waiting for real decode samples\u2026");
    var sk = drawSparklineSvg($("spark-kv-host"), kvVals, true, 100);
    setText($("spark-kv-val"), sk ? (sk.last.toFixed(1) + "%") : "\u2014");
    var slotSuffix = (lastRun !== null && lastSlots !== null)
      ? (" \u00b7 slots " + optInt(lastRun) + "/" + optInt(lastSlots))
      : "";
    setText($("spark-kv-meta"), sk
      ? (sk.count + " sample" + (sk.count === 1 ? "" : "s") + " \u00b7 peak " + sk.max.toFixed(1) + "%" + slotSuffix)
      : "Waiting for real KV pool samples\u2026");
  }

  function updateDensityButtons() {
    var d = state.density === "pro" ? "pro" : "clean";
    var pairs = [["density-clean", "clean"], ["density-pro", "pro"],
                 ["pref-density-clean", "clean"], ["pref-density-pro", "pro"]];
    var i, btn;
    for (i = 0; i < pairs.length; i += 1) {
      btn = $(pairs[i][0]);
      if (btn) { btn.setAttribute("aria-pressed", pairs[i][1] === d ? "true" : "false"); }
    }
  }

  var settingsBridge = { setOpen: null };
  var previewBridge = { close: null };

  function setDensity(mode) {
    var next = mode === "pro" ? "pro" : "clean";
    state.density = next;
    document.documentElement.setAttribute("data-density", next);
    updateDensityButtons();
    if (next === "pro" && state.activeTab === "chat") {
      if (!state.inspectorOpen) {
        setInspectorOpen(true);
      }
      if (typeof settingsBridge.setOpen === "function") {
        settingsBridge.setOpen(true);
      } else {
        setHidden($("chat-settings-panel"), false);
        syncInspSettingsHint();
      }
    } else if (next === "clean") {
      if (state.inspectorOpen) {
        setInspectorOpen(false);
      }
    }
    if (state.status && state.statusOk) {
      renderStatus(state.status);
    }
  }

  function setInspectorOpen(open) {
    state.inspectorOpen = !!open;
    if (state.inspectorOpen && typeof previewBridge.close === "function") {
      previewBridge.close();
    }
    var insp = $("chat-inspector");
    var shell = $("chat-shell");
    var btn = $("inspector-toggle-btn");
    setHidden(insp, !state.inspectorOpen);
    if (shell && shell.classList) {
      if (state.inspectorOpen) { shell.classList.remove("inspector-closed"); }
      else { shell.classList.add("inspector-closed"); }
    }
    if (btn) { btn.setAttribute("aria-expanded", state.inspectorOpen ? "true" : "false"); }
    if (!state.inspectorOpen && typeof settingsBridge.setOpen === "function") {
      settingsBridge.setOpen(false);
    }
    if (state.inspectorOpen) { updateInspector(); }
    syncInspSettingsHint();
  }

  function syncInspSettingsHint() {
    var sp = $("chat-settings-panel");
    var hint = $("insp-settings-hint");
    var tog = $("insp-settings-toggle");
    var open = !!(sp && !sp.hasAttribute("hidden"));
    setHidden(hint, open);
    if (tog) { setText(tog, open ? "Hide" : "Edit"); }
  }

  function updateInspector() {
    var modelEl = $("insp-model");
    if (!modelEl) { return; }
    setText(modelEl, state.model || "\u2014");
    var ml = maxModelLenForModel(state.model);
    setText($("insp-context"), ml ? groupDigits(ml, 0) + " tok" : "\u2014");
    setText($("insp-vision"), state.model ? (modelSupportsVision(state.model) ? "enabled" : "off") : "\u2014");
    var liveTps = (state.status && typeof state.status.total_decode_tps === "number" && isFinite(state.status.total_decode_tps))
      ? (state.status.total_decode_tps.toFixed(1) + " tok/s") : "\u2014";
    setText($("insp-decode-tps"), liveTps);
    var lt = state.lastTurnStats;
    setText($("insp-last-tps"), (lt && typeof lt.tps === "number" && isFinite(lt.tps)) ? (lt.tps.toFixed(1) + " tok/s") : "\u2014");
    setText($("insp-last-ttft"), (lt && typeof lt.ttft === "number" && isFinite(lt.ttft) && lt.ttft > 0) ? (lt.ttft.toFixed(2) + " s") : "\u2014");
    setText($("insp-last-tokens"), (lt && (isPresent(lt.prompt) || isPresent(lt.completion)))
      ? (optInt(lt.prompt) + " / " + optInt(lt.completion)) : "\u2014");
    var logEl = $("chat-log");
    var msgCnt = (logEl && logEl.children) ? logEl.children.length : 0;
    setText($("insp-msg-count"), String(msgCnt));
    var efEl = $("effort-select");
    setText($("insp-effort"), (efEl && efEl.value) ? String(efEl.value) : "\u2014");
  }

  function updateLastTurnStats(stats) {
    state.lastTurnStats = (stats && typeof stats === "object") ? stats : null;
    updateHeaderModelPill();
    updateInspector();
  }

  function syncHashForTab(name) {
    var h = HASH_FOR_TAB[name];
    if (!h) { return; }
    try {
      if (window.history && typeof window.history.replaceState === "function" && window.location) {
        var next = "#" + h;
        if (window.location.hash !== next) {
          window.history.replaceState(null, "", next);
        }
      }
    } catch (err) { /* non-browser mock environment */ }
  }

  function selectTab(rawName, opts) {
    var name = resolveTabAlias(rawName) || rawName;
    if (TAB_IDS.indexOf(name) < 0) { name = "chat"; }
    state.activeTab = name;
    var i, tab, panel;
    for (i = 0; i < TAB_IDS.length; i += 1) {
      tab = $("tab-" + TAB_IDS[i]);
      panel = $("panel-" + TAB_IDS[i]);
      if (tab) { tab.setAttribute("aria-selected", TAB_IDS[i] === name ? "true" : "false"); }
      setHidden(panel, TAB_IDS[i] !== name);
    }
    var isMon = (name === "status" || name === "metrics");
    var monTab = $("tab-monitor");
    var monPanel = $("panel-monitor");
    if (monTab) { monTab.setAttribute("aria-selected", isMon ? "true" : "false"); }
    setHidden(monPanel, !isMon);
    if (!opts || opts.updateHash !== false) {
      syncHashForTab(name);
    }
    if (name === "status") {
      if (state.authed) { startPolling(); checkStatusOnce(); }
    } else {
      stopPolling();                     /* c643 F4: leave Status, stop the 2 s GPU-reading poll */
    }
    if (name === "setup" && state.authed) { checkStatusOnce(); }
    if (name === "models" && state.authed) { refreshModels(); }
    if (name === "bench" && state.authed) { refreshBench(); }
    if (name === "metrics") { mxStart(); } else { mxStop(); }
    runHooks("onTabSelect", name);
  }

  function wireTabs() {
    var i;
    for (i = 0; i < TAB_IDS.length; i += 1) {
      (function (name) {
        var tab = $("tab-" + name);
        if (tab) {
          tab.addEventListener("click", function () { selectTab(name); });
        }
      }(TAB_IDS[i]));
    }
    var monTab = $("tab-monitor");
    if (monTab) {
      monTab.addEventListener("click", function () {
        var target = state.activeTab === "metrics" ? "metrics" : "status";
        selectTab(target);
      });
    }
    if ($("hdr-model-pill")) {
      $("hdr-model-pill").addEventListener("click", function () { selectTab("status"); });
    }
    if ($("insp-open-monitor-btn")) {
      $("insp-open-monitor-btn").addEventListener("click", function () { selectTab("status"); });
    }
    if ($("hdr-stop-btn")) {
      $("hdr-stop-btn").addEventListener("click", function () {
        if (typeof api.stopStream === "function") { api.stopStream(); }
      });
    }
    if ($("density-clean")) { $("density-clean").addEventListener("click", function () { setDensity("clean"); }); }
    if ($("density-pro")) { $("density-pro").addEventListener("click", function () { setDensity("pro"); }); }
    if ($("fleet-view-cards")) { $("fleet-view-cards").addEventListener("click", function () { setFleetView("cards", true); }); }
    if ($("fleet-view-table")) { $("fleet-view-table").addEventListener("click", function () { setFleetView("table", true); }); }
    if ($("arc-history-toggle")) { $("arc-history-toggle").addEventListener("click", function () { toggleArcHistory(); }); }
    if ($("fleet-sort-select")) {
      $("fleet-sort-select").addEventListener("change", function () { setFleetSort($("fleet-sort-select").value); });
    }
    var fPills = $("fleet-filter-pills");
    if (fPills && fPills.children) {
      for (var fp = 0; fp < fPills.children.length; fp += 1) {
        (function (btn) {
          var fk = btn.getAttribute ? btn.getAttribute("data-fleet-filter") : null;
          if (fk) { btn.addEventListener("click", function () { setFleetFilter(fk); }); }
        }(fPills.children[fp]));
      }
    }
    if ($("copy-client-card-btn")) {
      $("copy-client-card-btn").setAttribute("data-label", "Copy Settings Card");
      $("copy-client-card-btn").addEventListener("click", function () {
        var cc = buildClientSettingsCard(state.status || {});
        copyText(formatClientSettingsCardText(cc), $("copy-client-card-btn"));
      });
    }
    if ($("pref-density-clean")) { $("pref-density-clean").addEventListener("click", function () { setDensity("clean"); }); }
    if ($("pref-density-pro")) { $("pref-density-pro").addEventListener("click", function () { setDensity("pro"); }); }
    if ($("pref-theme-toggle")) { $("pref-theme-toggle").addEventListener("click", toggleTheme); }
    if ($("inspector-toggle-btn")) {
      $("inspector-toggle-btn").addEventListener("click", function () { setInspectorOpen(!state.inspectorOpen); });
    }
    if ($("inspector-close-btn")) {
      $("inspector-close-btn").addEventListener("click", function () { setInspectorOpen(false); });
    }
    window.addEventListener("hashchange", function () {
      var mapped = resolveTabAlias(window.location ? window.location.hash : "");
      if (mapped) { selectTab(mapped, { updateHash: false }); }
    });
  }

  function currentTheme() {
    return document.documentElement.getAttribute("data-theme") || "dark";
  }
  function toggleTheme() {
    var prev = currentTheme();
    var next = prev === "dark" ? "light" : "dark";
    document.documentElement.setAttribute("data-theme", next);
    try { localStorage.setItem("bline_theme", next); } catch (err) { /* storage blocked */ }
    labelThemeButton();
    /* v1.5.13: theme change is a reversible preference - offer Undo in the toast. */
    blineToast(next === "light" ? "Light mode on." : "Dark mode on.", {
      kind: "info",
      durationMs: 4000,
      undoLabel: "Undo",
      onUndo: function () {
        document.documentElement.setAttribute("data-theme", prev);
        try { localStorage.setItem("bline_theme", prev); } catch (err) { /* storage blocked */ }
        labelThemeButton();
      }
    });
  }
  function labelThemeButton() {
    var label = currentTheme() === "dark" ? "Light mode" : "Dark mode";
    var b = $("theme-toggle");
    if (b) { b.textContent = label; }
    var pb = $("pref-theme-toggle");
    if (pb) { pb.textContent = label; }
  }

  var coreInited = false;
  function initCore() {
    if (coreInited) { return; }
    coreInited = true;
    labelThemeButton();
    updateDensityButtons();
    setInspectorOpen(false);
    wireTabs();
    wirePicker();
    wireBench();
    wireMetrics();
    var initialTab = resolveTabAlias(window.location ? window.location.hash : "") || "chat";
    selectTab(initialTab, { updateHash: false });

    var conn = $("connect-btn");
    if (conn) {
      conn.addEventListener("click", function () {
        var keyInput = $("key-input");
        /* v1.5.13 inline validation: block an invalid submit and focus the first bad field. */
        if (!validateFields([{ input: keyInput, validate: validateApiKey }])) {
          setMsg($("gate-msg"), "Fix the highlighted field, then connect.", "warn");
          return;
        }
        var k = keyInput.value.trim();
        setFieldError(keyInput, "");
        verifyAndUnlock(k, { notify: true });
      });
    }
    if ($("key-input")) {
      wireFieldValidation($("key-input"), validateApiKey);
    }
    /* v1.5.13 inline validation on the chat sampling fields (temperature / top-p / max tokens).
       Checked on blur, re-checked on input once invalid, and blocked before a turn is sent. */
    wireSamplingValidation();
    /* v1.5.13 progress stepper: keyboard-focusable steps, state synced from live status. */
    var stepList = $("wizard-stepper-list");
    if (stepList && stepList.children) {
      for (var si = 0; si < stepList.children.length; si += 1) {
        (function (li) {
          var btn = li.children && li.children[0];
          if (!btn || !btn.addEventListener) { return; }
          btn.addEventListener("click", function () {
            var name = btn.getAttribute ? btn.getAttribute("data-step-btn") : null;
            if (name) { setWizardStep(name, { allowJump: true }); }
          });
        }(stepList.children[si]));
      }
    }
    setWizardStep(wizardState.step);
    if ($("copy-key-cmd")) {
      $("copy-key-cmd").setAttribute("data-label", "Copy command");
      $("copy-key-cmd").addEventListener("click", function () {
        copyText(DEFAULT_KEY_CMD, $("copy-key-cmd"));
      });
    }
    if ($("key-input")) {
      $("key-input").addEventListener("keydown", function (ev) {
        if (ev.key === "Enter" && $("connect-btn")) { $("connect-btn").click(); }
      });
    }
    document.addEventListener("keydown", function (ev) {
      if (ev.key !== "Escape" || ev.defaultPrevented || !toastLive.length) { return; }
      var lb = $("img-lightbox");
      if (lb && !lb.hasAttribute("hidden")) { return; }
      dismissToast(toastLive[toastLive.length - 1]);
    });
    if ($("lock-btn")) { $("lock-btn").addEventListener("click", lockDown); }
    if ($("theme-toggle")) { $("theme-toggle").addEventListener("click", toggleTheme); }
    if ($("model-select")) {
      $("model-select").addEventListener("change", function () {
        state.model = $("model-select").value;
        runHooks("onModelChanged");
      });
    }

    document.addEventListener("visibilitychange", function () {
      /* c643 F4: re-arm the 2 s poll only from the Status tab; the one-shot status check and
         the metrics start stay clean on every visible tab. */
      if (document.hidden) { stopPolling(); mxStop(); } else if (state.authed) {
        if (statusTabActive()) { startPolling(); }
        checkStatusOnce();
        mxStart();
      }
    });

    checkHealth();
    setInterval(function () { if (!document.hidden) { checkHealth(); } }, 10000);

    if (readKey()) {
      verifyAndUnlock(readKey());
    }
  }

  /* Public API surface + core bridge for chat.js and agent.js */
  var api = {
    normalizeEol: normalizeEol,
    effortsForModel: effortsForModel,
    modelSupportsVision: modelSupportsVision,
    maxModelLenForModel: maxModelLenForModel,
    buildSetupSnippets: buildSetupSnippets,
    renderStatus: renderStatus,
    renderDashboard: renderStatus,
    httpErrorText: httpErrorText,
    verifyAndUnlock: verifyAndUnlock,
    authenticate: verifyAndUnlock,
    login: verifyAndUnlock,
    lockDown: lockDown,
    lock: lockDown,
    logout: lockDown,
    checkStatusOnce: checkStatusOnce,
    startPolling: startPolling,
    stopPolling: stopPolling,
    toggleTheme: toggleTheme,
    selectTab: selectTab,
    resolveTabAlias: resolveTabAlias,
    setDensity: setDensity,
    setFleetView: setFleetView,
    setFleetFilter: setFleetFilter,
    setFleetSort: setFleetSort,
    toggleArcHistory: toggleArcHistory,
    toggleCopyExpanded: toggleCopyExpanded,
    classifyCopyStatus: classifyCopyStatus,
    filterAndSortCopies: filterAndSortCopies,
    setInspectorOpen: setInspectorOpen,
    evaluateStatusHealth: evaluateStatusHealth,
    renderArcTelemetry: renderArcTelemetry,
    renderStatusSparklines: renderStatusSparklines,
    drawSparklineSvg: drawSparklineSvg,
    buildClientSettingsCard: buildClientSettingsCard,
    formatClientSettingsCardText: formatClientSettingsCardText,
    formatBenchXPost: formatBenchXPost,
    drawBenchBarChart: drawBenchBarChart,
    renderBenchCharts: renderBenchCharts,
    updateStreamingControls: updateStreamingControls,
    updateLastTurnStats: updateLastTurnStats,
    optNum: optNum,
    optInt: optInt,
    optPct: optPct,
    refreshModels: refreshModels,
    renderPicker: renderPicker,
    pickerState: pk,
    renderBench: renderBench,
    refreshBench: refreshBench,
    startBench: startBench,
    stopBench: stopBench,
    benchState: bench,
    renderMetrics: renderMetrics,
    metricsCsv: mxCsv,
    metricsJson: mxJson,
    setMetricsView: mxSetView,
    refreshMetrics: refreshMetrics,
    ingestMetrics: mxIngest,
    metricsState: mx,
    csvCell: csvCell,
    state: state
  };

  function registerApi(extra) {
    var k;
    for (k in extra) {
      if (Object.prototype.hasOwnProperty.call(extra, k)) {
        api[k] = extra[k];
      }
    }
  }

  window.BLine = api;
  /* v1.5.13: one shared toast entry point for app.js, chat.js and agent.js. */
  window.blineToast = blineToast;
  window.blineToastClear = clearToasts;
  window.blineToastCount = toastCount;
  window.BLineCore = {
    dom: {
      $: $,
      el: el,
      clearNode: clearNode,
      setHidden: setHidden,
      setText: setText,
      setMsg: setMsg,
      num: num,
      intStr: intStr,
      pct: pct,
      groupDigits: groupDigits,
      normalizeEol: normalizeEol,
      copyText: copyText,
      copyButton: copyButton,
      downloadBlob: downloadBlob
    },
    auth: {
      bearer: bearer,
      redactKey: redactKey,
      hasKey: function () { return !!readKey(); }
    },
    models: {
      currentModelObj: currentModelObj,
      modelIdOf: modelIdOf,
      indexOfId: indexOfId,
      effortsForModel: effortsForModel,
      modelSupportsVision: modelSupportsVision,
      maxModelLenForModel: maxModelLenForModel
    },
    httpErrorText: httpErrorText,
    polish: {
      toast: blineToast,
      toastCount: toastCount,
      clearToasts: clearToasts,
      setFieldError: setFieldError,
      isFieldInvalid: isFieldInvalid,
      wireFieldValidation: wireFieldValidation,
      validateFields: validateFields,
      validateApiKey: validateApiKey,
      validateNumberRange: validateNumberRange,
      validateSamplingFields: validateSamplingFields,
      wireSamplingValidation: wireSamplingValidation,
      showSkeleton: showSkeleton,
      clearSkeleton: clearSkeleton,
      showStatusSkeletons: showStatusSkeletons,
      clearStatusSkeletons: clearStatusSkeletons,
      showModelSelectSkeleton: showModelSelectSkeleton,
      setWizardStep: setWizardStep,
      wizardStep: wizardStep,
      syncWizardFromStatus: syncWizardFromStatus,
      wizardSteps: WIZARD_STEPS
    },
    ui: {
      updateStreaming: updateStreamingControls,
      updateLastTurnStats: updateLastTurnStats,
      openInspector: setInspectorOpen,
      updateInspector: updateInspector,
      updateHeaderModelPill: updateHeaderModelPill,
      syncInspSettingsHint: syncInspSettingsHint,
      registerSettingsSetter: function (fn) { settingsBridge.setOpen = typeof fn === "function" ? fn : null; },
      registerPreviewCloser: function (fn) { previewBridge.close = typeof fn === "function" ? fn : null; }
    },
    state: state,
    registerHook: registerHook,
    registerApi: registerApi
  };

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", initCore);
  } else {
    initCore();
  }
}());
