/*
 * Wizard step: printer and nozzle.
 * In : response_userguide_profile {model:[{model, name, vendor, cover, nozzle_diameter:"0.4;0.6", nozzle_selected}]}
 * Out: save_userguide_models {<model>:{model, nozzle_diameter:"0.4;0.6", vendor}} — same payload as before — then 22.
 */
(function () {
  "use strict";
  var $ = function (id) { return document.getElementById(id); };
  function bind(id, ev, fn) { var e = $(id); if (e) e.addEventListener(ev, fn); }
  var ONLY = document.body.dataset.mode === "only";   // 24/index.html: printer dialog opened from the app
  var t = G.t;
  var models = [];
  var sel = {};            // model -> Set of nozzles
  var query = "";
  var FIRST = G.edition === "generic" ? ["Custom"] : ["Anycubic", "Custom"];

  function vendorName(v) {
    if (v === "BBL") return "Bambu Lab";
    if (v === "Custom") return t("printer.custom");
    return v;
  }

  function build(p) {
    models = (p.model || []).slice();
    models.forEach(function (m) {
      sel[m.model] = new Set(String(m.nozzle_selected || "").split(";").filter(Boolean));
    });
    models.sort(function (a, b) {
      var ia = FIRST.indexOf(a.vendor), ib = FIRST.indexOf(b.vendor);
      if (ia < 0) ia = 9; if (ib < 0) ib = 9;
      return ia - ib || vendorName(a.vendor).localeCompare(vendorName(b.vendor)) || a.name.localeCompare(b.name, undefined, { numeric: true });
    });
    $("loading").hidden = true;
    render();
    // bring the first selected printer into view
    var on = document.querySelector(".pcard.on");
    if (on) on.scrollIntoView({ block: "center" });
  }

  function highlight(el, text, words) {
    if (!words.length) { el.textContent = text; return; }
    var low = text.toLowerCase(), marks = [];
    words.forEach(function (w) { var i = low.indexOf(w); if (i >= 0) marks.push([i, i + w.length]); });
    marks.sort(function (a, b) { return a[0] - b[0]; });
    var pos = 0;
    marks.forEach(function (m) {
      if (m[0] < pos) return;
      el.append(text.slice(pos, m[0]));
      var mk = document.createElement("mark"); mk.textContent = text.slice(m[0], m[1]); el.append(mk);
      pos = m[1];
    });
    el.append(text.slice(pos));
  }

  function card(m, words) {
    var c = G.el("div", "pcard");
    var im = G.el("div", "pimg");
    if (m.cover) {
      var img = G.el("img"); img.alt = ""; img.loading = "lazy"; img.src = m.cover; img.draggable = false;
      img.onerror = function () { img.remove(); im.innerHTML = '<svg class="i"><use href="#i-printer"/></svg>'; };
      im.appendChild(img);
    } else im.innerHTML = '<svg class="i"><use href="#i-printer"/></svg>';
    c.appendChild(im);
    var nm = G.el("div", "pname"); nm.title = m.name; highlight(nm, m.name, words); c.appendChild(nm);
    var noz = G.el("div", "noz");
    String(m.nozzle_diameter || "").split(";").filter(Boolean).forEach(function (d) {
      var b = G.el("button", "chip", t("printer.nozzle", { d: d }));
      b.type = "button";
      var s = sel[m.model];
      b.setAttribute("aria-pressed", s.has(d) ? "true" : "false");
      b.addEventListener("click", function () {
        if (s.has(d)) s.delete(d); else s.add(d);
        b.setAttribute("aria-pressed", s.has(d) ? "true" : "false");
        c.classList.toggle("on", s.size > 0);
        updateInfo();
      });
      noz.appendChild(b);
    });
    c.appendChild(noz);
    c.classList.toggle("on", sel[m.model].size > 0);
    return c;
  }

  function render() {
    var words = query.toLowerCase().match(/\S+/g) || [];
    var list = $("list");
    list.textContent = "";
    var frag = document.createDocumentFragment(), lastVendor = null, grid = null, n = 0;
    models.forEach(function (m) {
      var hay = (m.name + " " + m.vendor + " " + vendorName(m.vendor)).toLowerCase();
      if (!words.every(function (w) { return hay.indexOf(w) >= 0; })) return;
      if (m.vendor !== lastVendor) {
        lastVendor = m.vendor;
        var sec = G.el("section", "vendor");
        sec.appendChild(G.el("h2", null, vendorName(m.vendor)));
        grid = G.el("div", "pgrid"); sec.appendChild(grid);
        frag.appendChild(sec);
      }
      grid.appendChild(card(m, words)); n++;
    });
    list.appendChild(frag);
    $("none").hidden = n > 0;
    $("noneT").textContent = t("printer.none.title", { q: query.trim() });
    $("qx").hidden = !query;
    updateInfo();
  }

  function chosen() {
    var out = [];
    models.forEach(function (m) { if (sel[m.model].size) out.push(m); });
    return out;
  }
  function updateInfo(err) {
    var info = $("info");
    info.classList.toggle("err", !!err);
    if (err) { info.textContent = err; return; }
    info.textContent = chosen().map(function (m) {
      return m.name + " · " + Array.from(sel[m.model]).sort().join(" / ") + " mm";
    }).join(", ");
  }

  function next() { if (save()) G.go("22"); }
  function confirm() { if (save()) G.send("user_guide_finish", { action: "finish" }); }

  function save() {
    var data = {}, total = 0;
    chosen().forEach(function (m) {
      var nz = Array.from(sel[m.model]);
      data[m.model] = { model: m.model, nozzle_diameter: nz.join(";"), vendor: m.vendor };
      total += nz.length;
    });
    if (!total) { updateInfo(t("printer.need")); return false; }
    G.send("save_userguide_models", data);
    return true;
  }

  G.on("response_userguide_profile", function (msg) { if (!models.length) build(msg.response || {}); });

  document.addEventListener("DOMContentLoaded", function () {
    $("q").addEventListener("input", function () { query = this.value; render(); });
    $("qx").addEventListener("click", function () { query = ""; $("q").value = ""; render(); $("q").focus(); });
    bind("back", "click", function () { G.go("11"); });
    bind("next", "click", next);
    bind("cancel", "click", function () { G.send("user_guide_cancel", {}); });
    bind("confirm", "click", confirm);
    G.send("request_userguide_profile");
    $("q").focus();
  });
})();
