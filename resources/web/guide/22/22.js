/*
 * Wizard step: filaments.
 * In : response_userguide_profile {model:[{model, vendor, nozzle_selected, materials}], filament:{name:{name, vendor, type,
 *      models:"[Model++0.4][...]" or "" (= any printer), selected}}, network_plugin_install, network_plugin_compability}
 * Out: save_userguide_filaments {filament:[full preset names]}; then 4orca (Next) or user_guide_finish (Finish) —
 *      same messages and rules as the previous page.
 * Filaments are grouped by short name (name before "@"); the old page grouped by vendor + type + short name but
 * saved by short name, which showed duplicates when the same filament had presets under two vendors. The list starts on
 * "For your printer": presets made for the selected printer(s) plus the printer's default materials. "All compatible"
 * adds the generic presets that work on any printer. Type / brand filters are collapsed by default.
 */
(function () {
  "use strict";
  var $ = function (id) { return document.getElementById(id); };
  function bind(id, ev, fn) { var e = $(id); if (e) e.addEventListener(ev, fn); }
  var ONLY = document.body.dataset.mode === "only";   // 23/index.html: filaments dialog opened from the app
  var t = G.t;
  var profile = null;
  var groups = [];          // [{key, short, vendor, type, explicit, rec, universal, printers:Set, on}]
  var scope = "printer";
  var query = "";
  var fType = new Set(), fBrand = new Set(), fPrinter = new Set();
  var TYPE_ORDER = ["PLA", "PETG", "ABS", "ASA", "TPU", "PC", "PA"];

  function shortName(n) { return String(n).split("@")[0].trim(); }

  function build(p) {
    profile = p;
    var models = (p.model || []).filter(function (m) { return m.nozzle_selected; });
    var tokens = [];               // [{tok:"[Model++0.4]", model}]
    var defaults = new Set(), defaultsShort = new Set();
    models.forEach(function (m) {
      String(m.nozzle_selected).split(";").forEach(function (nz) { if (nz) tokens.push({ tok: "[" + m.model + "++" + nz + "]", model: m.model }); });
      String(m.materials || "").split(";").forEach(function (x) { x = x.trim(); if (x) { defaults.add(x); defaultsShort.add(shortName(x)); } });
    });

    var byKey = {};
    Object.keys(p.filament || {}).forEach(function (name) {
      var f = p.filament[name];
      var fm = f.models || "";
      var matched = tokens.filter(function (x) { return fm.indexOf(x.tok) >= 0; });
      if (fm !== "" && !matched.length) return;           // not for the selected printers
      var short = shortName(f.name || name);
      // one row per short name: the selection is saved by short name anyway (see saveSelection)
      var key = short;
      var g = byKey[key];
      if (!g) {
        g = byKey[key] = { key: key, short: short, vendor: f.vendor || "", type: f.type || "", explicit: false, rec: false,
                           universal: false, printers: new Set(), on: false };
        groups.push(g);
      } else if ((g.vendor === "Generic" || !g.vendor) && f.vendor && f.vendor !== "Generic") g.vendor = f.vendor;
      if (fm === "") g.universal = true;
      if (matched.length) { g.explicit = true; matched.forEach(function (x) { g.printers.add(x.model); }); }
      if (defaults.has(f.name || name) || defaultsShort.has(short)) g.rec = true;
      if (f.selected * 1 === 1) g.on = true;
    });

    groups.sort(function (a, b) {
      var ra = (a.rec ? 0 : 2) + (a.explicit ? 0 : 1), rb = (b.rec ? 0 : 2) + (b.explicit ? 0 : 1);
      return ra - rb || a.short.localeCompare(b.short);
    });
    if (!groups.some(function (g) { return g.on; })) useRecommended();

    var nPrinter = groups.filter(inPrinterScope).length;
    if (!nPrinter) scope = "all";
    $("nPrinter").textContent = nPrinter;
    $("nAll").textContent = groups.length;
    $("scope").querySelector('[data-scope="printer"]').hidden = !nPrinter;
    $("lead").textContent = nPrinter ? t("fila.body") : t("fila.bodyNone");

    // printer filter only matters with several printers
    var printerNames = models.map(function (m) { return m.model; });
    $("rowPrinter").hidden = printerNames.length < 2;
    makeChips($("chipsPrinter"), printerNames, fPrinter);

    var lowPlugin = p.network_plugin_install != "1" || (p.network_plugin_install == "1" && p.network_plugin_compability == "0");
    if (!ONLY) { $("finish").hidden = lowPlugin; $("next").hidden = !lowPlugin; }

    $("loading").hidden = true;
    renderFilterChips();
    setScope(scope);
  }

  function inPrinterScope(g) { return g.explicit || g.rec; }

  function useRecommended() {
    var any = false;
    groups.forEach(function (g) { g.on = g.rec; any = any || g.rec; });
    if (!any) groups.forEach(function (g) { g.on = g.explicit; });
  }

  /* ---------- filters ---------- */
  function scoped() { return groups.filter(function (g) { return scope === "all" || inPrinterScope(g); }); }

  function countBy(list, f) {
    var m = new Map(); list.forEach(function (g) { var k = f(g); m.set(k, (m.get(k) || 0) + 1); }); return m;
  }
  function makeChips(box, values, set) {
    box.textContent = "";
    values.forEach(function (v) {
      var b = G.el("button", "chip", v);
      b.type = "button";
      b.setAttribute("aria-pressed", set.has(v) ? "true" : "false");
      b.addEventListener("click", function () {
        if (set.has(v)) set.delete(v); else set.add(v);
        b.setAttribute("aria-pressed", set.has(v) ? "true" : "false");
        render();
      });
      box.appendChild(b);
    });
  }
  function renderFilterChips() {
    var list = scoped();
    // keep only active values that still exist in this scope
    var types = countBy(list, function (g) { return g.type; });
    var brands = countBy(list, function (g) { return g.vendor; });
    [[fType, types], [fBrand, brands]].forEach(function (p) { p[0].forEach(function (v) { if (!p[1].has(v)) p[0].delete(v); }); });
    var tv = Array.from(types.keys()).sort(function (a, b) {
      var ia = TYPE_ORDER.indexOf(a), ib = TYPE_ORDER.indexOf(b);
      if (ia < 0) ia = 99; if (ib < 0) ib = 99;
      return ia - ib || types.get(b) - types.get(a) || a.localeCompare(b);
    });
    var bv = Array.from(brands.keys()).sort(function (a, b) { return brands.get(b) - brands.get(a) || a.localeCompare(b); });
    makeChips($("chipsType"), tv, fType);
    makeChips($("chipsBrand"), bv, fBrand);
  }
  function activeFilters() { return fType.size + fBrand.size + fPrinter.size; }

  function visible() {
    var q = query.trim().toLowerCase();
    return scoped().filter(function (g) {
      if (fType.size && !fType.has(g.type)) return false;
      if (fBrand.size && !fBrand.has(g.vendor)) return false;
      if (fPrinter.size && !g.universal && !Array.from(g.printers).some(function (m) { return fPrinter.has(m); })) return false;
      if (q && (g.short + " " + g.vendor + " " + g.type).toLowerCase().indexOf(q) < 0) return false;
      return true;
    });
  }

  /* ---------- render ---------- */
  function render() {
    var shown = visible();
    var list = $("list");
    list.textContent = "";
    var frag = document.createDocumentFragment();
    shown.forEach(function (g) {
      var row = G.el("label", "fitem" + (g.on ? " on" : ""));
      row.setAttribute("role", "listitem");
      var ck = G.el("input", "ck"); ck.type = "checkbox"; ck.checked = g.on;
      ck.addEventListener("change", function () { g.on = ck.checked; row.classList.toggle("on", g.on); updateInfo(); });
      row.appendChild(ck);
      var tx = G.el("div", "txt");
      var nm = G.el("div", "nm", g.short); nm.title = g.short; tx.appendChild(nm);
      var sub = G.el("div", "sub");
      sub.appendChild(G.el("span", "badge", g.type));
      // brand only when it adds something ("Generic" is also the vendor of the Anycubic presets in the profiles)
      if (g.vendor && g.vendor !== "Generic" && g.short.toLowerCase().indexOf(g.vendor.toLowerCase()) !== 0) sub.appendChild(G.el("span", null, g.vendor));
      if (g.rec) sub.appendChild(G.el("span", "badge rec", t("fila.recommended")));
      tx.appendChild(sub);
      row.appendChild(tx);
      frag.appendChild(row);
    });
    list.appendChild(frag);
    $("none").hidden = shown.length > 0;
    $("selShown").disabled = !shown.length;
    $("shownInfo").textContent = shown.length + " / " + scoped().length;
    var n = activeFilters();
    $("filtersLabel").textContent = n ? t("fila.filtersOn", { n: n }) : t("fila.filters");
    $("filtersBtn").classList.toggle("on", n > 0);
    $("qx").hidden = !query;
    updateInfo();
  }
  function updateInfo(err) {
    var n = groups.filter(function (g) { return g.on; }).length;
    var info = $("info");
    info.classList.toggle("err", !!err);
    info.textContent = err || t("common.selected", { n: n });
  }

  function setScope(s) {
    scope = s;
    var custom = s === "custom";
    ["body"].forEach(function (id) { $(id).hidden = custom; });
    if ($("custom")) $("custom").hidden = !custom;
    $("filtersBtn").hidden = custom; $("q").closest(".field").hidden = custom;
    if (custom) { $("filters").hidden = true; $("filtersBtn").setAttribute("aria-expanded", "false"); }
    $("scope").querySelectorAll("button").forEach(function (b) { b.setAttribute("aria-pressed", b.dataset.scope === s ? "true" : "false"); });
    if (custom) return;
    renderFilterChips();
    render();
  }

  /* ---------- custom filaments (dialog mode only) ---------- */
  function renderCustom(list) {
    var box = $("customList"); if (!box) return;
    box.textContent = "";
    (list || []).forEach(function (it) {
      var row = G.el("div", "citem");
      var nm = G.el("div", "nm", it.name); nm.title = it.name; row.appendChild(nm);
      var b = G.el("button", "btn sm", t("fila.edit")); b.type = "button";
      b.addEventListener("click", function () { G.send("modify_custom_filament", undefined, { id: it.id }); });
      row.appendChild(b);
      box.appendChild(row);
    });
    $("customEmpty").hidden = (list || []).length > 0;
  }
  G.on("update_custom_filaments", function (msg) { renderCustom(msg.data); });

  /* ---------- leaving the page ---------- */
  function saveSelection() {
    var chosen = new Set(groups.filter(function (g) { return g.on; }).map(function (g) { return g.short; }));
    if (!chosen.size) { $("need").hidden = false; $("needOk").focus(); return false; }
    // same rule as before: every preset whose short name was chosen
    var names = Object.keys(profile.filament).filter(function (k) { return chosen.has(shortName(k)); });
    G.send("save_userguide_filaments", { filament: names });
    return true;
  }

  G.on("response_userguide_profile", function (msg) { if (!profile) build(msg.response || {}); });

  document.addEventListener("DOMContentLoaded", function () {
    $("scope").addEventListener("click", function (e) { var b = e.target.closest("button"); if (b) setScope(b.dataset.scope); });
    bind("customNew", "click", function () { G.send("create_custom_filament"); });
    bind("cancel", "click", function () { G.send("user_guide_cancel", {}); });
    bind("confirm", "click", function () { if (saveSelection()) G.send("user_guide_finish", { action: "finish" }); });
    $("q").addEventListener("input", function () { query = this.value; render(); });
    $("qx").addEventListener("click", function () { query = ""; $("q").value = ""; render(); $("q").focus(); });
    $("filtersBtn").addEventListener("click", function () {
      var open = $("filters").hidden;
      $("filters").hidden = !open;
      this.setAttribute("aria-expanded", open ? "true" : "false");
    });
    $("clearFilters").addEventListener("click", function () { fType.clear(); fBrand.clear(); fPrinter.clear(); renderFilterChips(); makeChipsPrinterAgain(); render(); });
    $("selShown").addEventListener("click", function () { visible().forEach(function (g) { g.on = true; }); render(); });
    $("clearSel").addEventListener("click", function () { groups.forEach(function (g) { g.on = false; }); render(); });
    bind("back", "click", function () { G.go("21"); });
    bind("next", "click", function () { if (saveSelection()) G.go("4orca"); });
    bind("finish", "click", function () {
      if (saveSelection()) G.send("user_guide_finish", { action: "finish" });
    });
    $("needOk").addEventListener("click", function () { useRecommended(); $("need").hidden = true; render(); });
    $("needNo").addEventListener("click", function () { $("need").hidden = true; });
    document.addEventListener("keydown", function (e) { if (e.key === "Escape") $("need").hidden = true; });

    G.send("request_userguide_profile");
    if (ONLY) G.send("request_custom_filaments");
  });

  function makeChipsPrinterAgain() {
    if (!profile) return;
    var names = (profile.model || []).filter(function (m) { return m.nozzle_selected; }).map(function (m) { return m.model; });
    makeChips($("chipsPrinter"), names, fPrinter);
  }
})();
