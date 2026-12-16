/*
 * Home page of the slicer (Home tab).
 *
 * Bridge with the native side (src/slic3r/GUI/GUI_App.cpp, WebViewDialog.cpp):
 *   page -> app : window.wx.postMessage(JSON string) with {sequence_id, command, data?}
 *       get_recent_projects, get_login_info, homepage_newproject, homepage_openproject,
 *       homepage_open_recentfile {path}, homepage_explore_recentfile {path},
 *       homepage_delete_recentfile {path}, homepage_delete_all_recentfile,
 *       homepage_login_or_register, homepage_logout, begin_network_plugin_download, get_web_shortcut
 *   app -> page : window.postMessage(object) (aliased to HandleStudio) and SetLoginPanelVisibility(bool)
 *       get_recent_projects {response:[{path, project_name, time, image?}]}
 *       studio_userlogin {data:{name, avatar}}, studio_useroffline, network_plugin_installtip {show}
 *
 * The app only sends thumbnails on some refreshes (SendRecentList(-1) sends none), so they are cached by path.
 * Theme: the app writes "dark"/"light" into the user agent and reloads the page on theme change
 * (WebView::RecreateAll); index.html applies it before first paint and we re-check on focus as a safety net.
 */
(function () {
  "use strict";

  /* ---------------- language ---------------- */
  var LANG_KEY = "ui-next.home.lang";
  function pickLang() {
    var q = new URLSearchParams(location.search).get("lang");
    if (q) { try { localStorage.setItem(LANG_KEY, q); } catch (e) {} }
    else { try { q = localStorage.getItem(LANG_KEY); } catch (e) {} }
    return /^pt/i.test(q || "") ? "pt-BR" : "en-US";
  }
  var LANG = pickLang();
  var STR = Object.assign({}, window.HOME_I18N["en-US"], window.HOME_I18N[LANG] || {});
  function t(key, vars) {
    var s = STR[key] != null ? STR[key] : key;
    if (vars) s = s.replace(/\{(\w+)\}/g, function (m, k) { return vars[k] != null ? vars[k] : m; });
    return s;
  }
  function translatePage() {
    document.documentElement.lang = LANG;
    document.title = t("doc.title");
    document.querySelectorAll("[data-i18n]").forEach(function (el) { el.textContent = t(el.dataset.i18n); });
    document.querySelectorAll("[data-i18n-ph]").forEach(function (el) { el.placeholder = t(el.dataset.i18nPh); });
    document.querySelectorAll("[data-i18n-title]").forEach(function (el) { el.setAttribute("aria-label", t(el.dataset.i18nTitle)); });
  }

  /* ---------------- theme ---------------- */
  function applyTheme() {
    var theme = /\bdark\b/i.test(navigator.userAgent) ? "dark" : "light";
    if (document.documentElement.dataset.theme !== theme) document.documentElement.dataset.theme = theme;
  }

  /* ---------------- bridge ---------------- */
  function send(command, data, extra) {
    var msg = { sequence_id: String(Math.round(Date.now() / 1000)), command: command };
    if (data) msg.data = data;
    if (extra) Object.assign(msg, extra);
    if (window.wx && typeof window.wx.postMessage === "function") window.wx.postMessage(JSON.stringify(msg));
    else console.debug("[bridge]", msg);
  }

  /* ---------------- state ---------------- */
  var $ = function (id) { return document.getElementById(id); };
  var projects = [];          // [{path, name, time: Date|null, image}]
  var thumbCache = {};        // path -> data URL
  var query = "";
  var account = { panel: false, user: null, pluginMissing: false };

  /* ---------------- dates ---------------- */
  function parseTime(s) {
    var m = /^(\d{4})[-\/](\d{1,2})[-\/](\d{1,2})[ T](\d{1,2}):(\d{2})(?::(\d{2}))?/.exec(s || "");
    if (!m) return null;
    return new Date(+m[1], +m[2] - 1, +m[3], +m[4], +m[5], +(m[6] || 0));
  }
  function startOfDay(d) { return new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime(); }
  function relTime(d) {
    var now = new Date(), diff = (now - d) / 1000;
    if (diff < 0) diff = 0;
    var days = Math.round((startOfDay(now) - startOfDay(d)) / 86400000);
    if (diff < 60) return t("time.now");
    if (diff < 3600) { var mn = Math.floor(diff / 60); return t(mn === 1 ? "time.min.one" : "time.min.other", { n: mn }); }
    if (days === 0) { var h = Math.floor(diff / 3600); return t(h === 1 ? "time.hour.one" : "time.hour.other", { n: h }); }
    if (days === 1) return t("time.yesterday");
    var opts = { day: "numeric", month: "short" };
    if (d.getFullYear() !== now.getFullYear()) opts.year = "numeric";
    return d.toLocaleDateString(LANG, opts);
  }
  function fullTime(d) {
    return d.toLocaleString(LANG, { year: "numeric", month: "long", day: "numeric", hour: "2-digit", minute: "2-digit" });
  }

  /* ---------------- recent projects ---------------- */
  function baseName(p) { return String(p).split(/[\\/]/).pop(); }

  function setProjects(list) {
    projects = (list || []).map(function (f) {
      var path = f.path || "";
      if (f.image) thumbCache[path] = f.image;
      return { path: path, name: f.project_name || baseName(path), time: parseTime(f.time), image: thumbCache[path] || "" };
    });
    render();
  }

  function highlight(el, text, q) {
    el.textContent = "";
    var i = q ? text.toLowerCase().indexOf(q.toLowerCase()) : -1;
    if (i < 0) { el.textContent = text; return; }
    el.append(text.slice(0, i));
    var mk = document.createElement("mark"); mk.textContent = text.slice(i, i + q.length); el.append(mk);
    el.append(text.slice(i + q.length));
  }

  function svgIcon(id, cls) {
    var ns = "http://www.w3.org/2000/svg";
    var s = document.createElementNS(ns, "svg"); s.setAttribute("class", "i" + (cls ? " " + cls : ""));
    var u = document.createElementNS(ns, "use"); u.setAttribute("href", "#" + id); s.appendChild(u);
    return s;
  }

  function placeholder() {
    var ph = document.createElement("div"); ph.className = "ph";
    ph.appendChild(svgIcon("i-cube"));
    var tx = document.createElement("span"); tx.textContent = t("card.noThumb"); ph.appendChild(tx);
    return ph;
  }

  function makeCard(p) {
    var card = document.createElement("div");
    card.className = "card" + (p.time ? "" : " missing");
    card.setAttribute("role", "listitem");
    card.tabIndex = 0;
    card.dataset.path = p.path;
    card.setAttribute("aria-label", p.name);

    var th = document.createElement("div"); th.className = "thumb";
    if (p.image) {
      var img = document.createElement("img"); img.alt = ""; img.draggable = false; img.src = p.image;
      img.onerror = function () { img.replaceWith(placeholder()); };
      th.appendChild(img);
    } else th.appendChild(placeholder());

    var more = document.createElement("button");
    more.type = "button"; more.className = "more";
    more.setAttribute("aria-label", t("card.menu", { name: p.name }));
    more.setAttribute("aria-haspopup", "menu");
    more.appendChild(svgIcon("i-dots"));
    more.addEventListener("click", function (e) {
      e.stopPropagation();
      var r = more.getBoundingClientRect();
      openCardMenu(p, card, r.right, r.bottom + 4, true);
    });
    th.appendChild(more);
    card.appendChild(th);

    var nm = document.createElement("div"); nm.className = "nm"; highlight(nm, p.name, query); card.appendChild(nm);
    var sub = document.createElement("div"); sub.className = "sub";
    sub.textContent = p.time ? relTime(p.time) : t("card.missing");
    card.appendChild(sub);
    card._project = p;

    card.addEventListener("click", function () { openProject(p); });
    card.addEventListener("mouseenter", function () { scheduleTip(card, p); });
    card.addEventListener("mouseleave", hideTip);
    card.addEventListener("keydown", function (e) {
      if (e.target !== card) return;
      if (e.key === "Enter" || e.key === " ") { e.preventDefault(); openProject(p); }
      else if (e.key === "ContextMenu" || (e.shiftKey && e.key === "F10")) {
        e.preventDefault(); var r = card.getBoundingClientRect(); openCardMenu(p, card, r.left + 12, r.top + 40, false);
      } else if (e.key === "Delete") { e.preventDefault(); removeProject(p); }
    });
    card.addEventListener("contextmenu", function (e) { e.preventDefault(); openCardMenu(p, card, e.clientX, e.clientY, false); });
    return card;
  }

  function render() {
    var q = query.trim();
    var shown = q ? projects.filter(function (p) { return p.name.toLowerCase().indexOf(q.toLowerCase()) >= 0; }) : projects;
    var grid = $("grid");
    grid.textContent = "";
    var frag = document.createDocumentFragment();
    shown.forEach(function (p) { frag.appendChild(makeCard(p)); });
    grid.appendChild(frag);

    $("recentCount").textContent = projects.length ? String(projects.length) : "";
    var hasAny = projects.length > 0;
    $("searchField").hidden = !hasAny;
    $("listMenuBtn").hidden = !hasAny;
    $("searchClear").hidden = !query;

    var empty = $("empty");
    if (!hasAny) {
      $("emptyTitle").textContent = t("recent.empty.title");
      $("emptyBody").textContent = t("recent.empty.body");
      $("emptyClear").hidden = true;
      $("emptyIcon").setAttribute("href", "#i-clock");
      empty.hidden = false;
    } else if (!shown.length) {
      $("emptyTitle").textContent = t("recent.noMatch.title", { q: q });
      $("emptyBody").textContent = t("recent.noMatch.body");
      $("emptyClear").hidden = false;
      $("emptyIcon").setAttribute("href", "#i-search");
      empty.hidden = false;
    } else empty.hidden = true;
    grid.hidden = !shown.length;
  }

  function refreshTimes() {
    if (document.hidden) return;
    document.querySelectorAll(".card").forEach(function (c) {
      var p = c._project; if (p && p.time) c.querySelector(".sub").textContent = relTime(p.time);
    });
  }

  function openProject(p) { closeMenu(); hideTip(); send("homepage_open_recentfile", { path: p.path }); }
  function revealProject(p) { send("homepage_explore_recentfile", { path: p.path }); }
  function removeProject(p) {
    projects = projects.filter(function (x) { return x.path !== p.path; });
    delete thumbCache[p.path];
    render();
    send("homepage_delete_recentfile", { path: p.path });
  }
  function clearAll() {
    projects = []; thumbCache = {}; query = ""; $("search").value = "";
    render();
    send("homepage_delete_all_recentfile");
  }

  /* ---------------- hover details (full path + exact date) ---------------- */
  var tipTimer = 0;
  function scheduleTip(card, p) {
    clearTimeout(tipTimer);
    tipTimer = setTimeout(function () { if ($("menu").hidden) showTip(card, p); }, 550);
  }
  function hideTip() { clearTimeout(tipTimer); $("tip").hidden = true; }
  function showTip(card, p) {
    var tip = $("tip");
    $("tipPath").textContent = p.path;
    $("tipDate").textContent = p.time ? t("card.modified", { date: fullTime(p.time) }) : t("card.missing");
    tip.hidden = false;
    var r = card.getBoundingClientRect(), w = tip.offsetWidth, h = tip.offsetHeight;
    var left = Math.max(8, Math.min(r.left, window.innerWidth - w - 8));
    var top = r.bottom + 6;
    if (top + h > window.innerHeight - 8) top = Math.max(8, r.top - h - 6);
    tip.style.left = left + "px"; tip.style.top = top + "px";
  }

  /* ---------------- menus ---------------- */
  var menuOwner = null, menuReturnFocus = null;
  function closeMenu() {
    var m = $("menu");
    if (m.hidden) return;
    m.hidden = true; m.textContent = "";
    if (menuOwner) { menuOwner.classList.remove("menu-open"); menuOwner.removeAttribute("aria-expanded"); }
    menuOwner = null;
  }
  function showMenu(items, x, y, alignRight, owner) {
    closeMenu(); hideTip();
    var m = $("menu");
    items.forEach(function (it) {
      if (it === "-") { m.appendChild(document.createElement("hr")); return; }
      var b = document.createElement("button");
      b.type = "button"; b.setAttribute("role", "menuitem");
      if (it.danger) b.className = "danger";
      b.appendChild(svgIcon(it.icon)); b.append(it.label);
      b.addEventListener("click", function (e) { e.stopPropagation(); closeMenu(); it.run(); });
      m.appendChild(b);
    });
    m.hidden = false;
    var w = m.offsetWidth, h = m.offsetHeight, vw = window.innerWidth, vh = window.innerHeight;
    var left = alignRight ? x - w : x, top = y;
    left = Math.max(8, Math.min(left, vw - w - 8));
    if (top + h > vh - 8) top = Math.max(8, (alignRight ? y - 8 - 30 : y) - h);
    m.style.left = left + "px"; m.style.top = top + "px";
    menuOwner = owner;
    if (owner) { owner.classList.add("menu-open"); }
    menuReturnFocus = document.activeElement;
    var first = m.querySelector("button"); if (first) first.focus({ preventScroll: true });
  }
  function openCardMenu(p, card, x, y, alignRight) {
    var items = [
      { icon: "i-open", label: t("card.open"), run: function () { openProject(p); } },
      { icon: "i-folder", label: t("card.reveal"), run: function () { revealProject(p); } },
      "-",
      { icon: "i-trash", label: t("card.remove"), danger: true, run: function () { removeProject(p); } }
    ];
    showMenu(items, x, y, alignRight, card);
  }
  function openListMenu() {
    var b = $("listMenuBtn"), r = b.getBoundingClientRect();
    showMenu([{ icon: "i-trash", label: t("recent.clearAll"), danger: true, run: confirmClearAll }], r.right, r.bottom + 4, true, null);
    b.setAttribute("aria-expanded", "true");
    menuOwner = b;
  }

  /* ---------------- confirm dialog ---------------- */
  function confirmClearAll() {
    $("dlgTitle").textContent = t("confirm.clear.title");
    $("dlgBody").textContent = projects.length === 1 ? t("confirm.clear.body1") : t("confirm.clear.body", { n: projects.length });
    $("dialog").hidden = false;
    $("dlgCancel").focus();
  }
  function closeDialog() { $("dialog").hidden = true; }

  /* ---------------- account / plugin notice ---------------- */
  function renderAccount() {
    var u = account.user;
    $("greeting").textContent = u && u.name ? t("greet.user", { name: u.name }) : t("greet.anon");
    $("account").hidden = !account.panel;
    $("loginBtn").hidden = !!u;
    $("logoutBtn").hidden = !u;
    var av = $("avatar");
    if (u && u.avatar) { if (av.getAttribute("src") !== u.avatar) av.src = u.avatar; av.hidden = false; }
    else { av.hidden = true; av.removeAttribute("src"); }
    $("pluginNote").hidden = !(account.panel && account.pluginMissing);
  }

  /* ---------------- messages from the app ---------------- */
  function HandleStudio(msg) {
    if (typeof msg === "string") { try { msg = JSON.parse(msg); } catch (e) { return; } }
    if (!msg || typeof msg !== "object") return;
    switch (msg.command) {
      case "get_recent_projects": setProjects(msg.response); break;
      case "studio_userlogin":
        account.user = { name: (msg.data && msg.data.name) || "", avatar: (msg.data && msg.data.avatar) || "" };
        renderAccount(); break;
      case "studio_useroffline": account.user = null; renderAccount(); break;
      case "network_plugin_installtip": account.pluginMissing = (msg.show * 1) === 1; renderAccount(); break;
      default: break; // studio_set_mallurl, studio_clickmenu, modelmall_*: no longer shown on this page
    }
  }
  window.HandleStudio = HandleStudio;
  window.postMessage = HandleStudio; // the app calls window.postMessage(object)
  window.SetLoginPanelVisibility = function (visible) { account.panel = !!visible; renderAccount(); };

  /* ---------------- keyboard shortcuts forwarded to the app ---------------- */
  var EDIT_KEYS = { 65: 1, 67: 1, 86: 1, 88: 1, 89: 1, 90: 1 }; // A C V X Y Z
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape") {
      if (!$("dialog").hidden) { closeDialog(); return; }
      if (!$("menu").hidden) { closeMenu(); if (menuReturnFocus) menuReturnFocus.focus(); return; }
      if (document.activeElement === $("search") && query) { setQuery(""); return; }
    }
    if (!$("menu").hidden && (e.key === "ArrowDown" || e.key === "ArrowUp")) {
      e.preventDefault();
      var items = Array.prototype.slice.call($("menu").querySelectorAll("button"));
      var i = items.indexOf(document.activeElement);
      i = e.key === "ArrowDown" ? (i + 1) % items.length : (i - 1 + items.length) % items.length;
      items[i].focus(); return;
    }
    if (!(e.ctrlKey || e.metaKey)) return;
    var inField = e.target && e.target.tagName === "INPUT";
    if (inField && !e.shiftKey && EDIT_KEYS[e.keyCode]) return;
    if (e.keyCode === 16 || e.keyCode === 17 || e.keyCode === 91 || e.keyCode === 93 || e.keyCode === 224) return;
    send("get_web_shortcut", null, { key_event: { key: e.keyCode, ctrl: e.ctrlKey, shift: e.shiftKey, cmd: e.metaKey } });
    e.preventDefault();
  });
  window.addEventListener("wheel", function (e) { if (e.ctrlKey || e.metaKey) e.preventDefault(); }, { passive: false });

  /* ---------------- wiring ---------------- */
  function setQuery(q) { query = q; $("search").value = q; render(); }

  function init() {
    translatePage();
    applyTheme();
    renderAccount();
    render();

    $("newBtn").addEventListener("click", function () { send("homepage_newproject"); });
    $("openBtn").addEventListener("click", function () { send("homepage_openproject"); });
    $("loginBtn").addEventListener("click", function () { send("homepage_login_or_register"); });
    $("logoutBtn").addEventListener("click", function () { send("homepage_logout"); });
    $("pluginBtn").addEventListener("click", function () { send("begin_network_plugin_download"); });
    $("search").addEventListener("input", function () { query = this.value; render(); });
    $("searchClear").addEventListener("click", function (e) { e.preventDefault(); setQuery(""); $("search").focus(); });
    $("emptyClear").addEventListener("click", function () { setQuery(""); $("search").focus(); });
    $("listMenuBtn").addEventListener("click", function (e) {
      e.stopPropagation();
      if (menuOwner === this) closeMenu(); else openListMenu();
    });
    $("dlgCancel").addEventListener("click", closeDialog);
    $("dlgOk").addEventListener("click", function () { closeDialog(); clearAll(); });
    $("dialog").addEventListener("click", function (e) { if (e.target === this) closeDialog(); });

    document.addEventListener("click", function (e) { if (!$("menu").contains(e.target)) closeMenu(); });
    document.addEventListener("contextmenu", function (e) { if (!e.target.closest(".card")) { e.preventDefault(); closeMenu(); } });
    var lastW = window.innerWidth;
    window.addEventListener("resize", function () { if (window.innerWidth !== lastW) { lastW = window.innerWidth; closeMenu(); } });
    window.addEventListener("scroll", function () { closeMenu(); hideTip(); }, true);
    window.addEventListener("focus", applyTheme);
    document.addEventListener("visibilitychange", function () {
      if (document.hidden) { hideTip(); closeMenu(); } else { applyTheme(); refreshTimes(); }
    });
    window.addEventListener("blur", hideTip);
    document.addEventListener("mouseleave", hideTip);
    setInterval(refreshTimes, 60000);

    send("get_login_info");
    send("get_recent_projects");
  }
  init();
})();
