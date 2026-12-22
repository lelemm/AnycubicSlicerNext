/*
 * Setup wizard — shared helpers (language, theme, bridge, navigation).
 *
 * Bridge (src/slic3r/GUI/WebGuideDialog.cpp, GuideFrame::OnScriptMessage):
 *   page -> app : window.wx.postMessage(JSON string) {sequence_id, command, data?}
 *   app -> page : HandleStudio(object)   (e.g. response_userguide_profile)
 * Language: ?lang=<app code> on the first page (0/index.html?target=..&lang=pt_BR); it is carried in the
 * links between pages and remembered in localStorage. Edition: ?edition=anycubic|generic (product name, logo,
 * printer order), carried and remembered the same way. Theme: the app writes "dark"/"light" into the user
 * agent and reloads web views when the theme changes, so it is read once at load.
 */
(function () {
  "use strict";
  var LANG_KEY = "ui-next.guide.lang";
  var EDITION_KEY = "ui-next.guide.edition";

  document.documentElement.dataset.theme = /\bdark\b/i.test(navigator.userAgent) ? "dark" : "light";

  var params = new URLSearchParams(location.search);
  var appLang = params.get("lang");
  if (appLang) { try { localStorage.setItem(LANG_KEY, appLang); } catch (e) {} }
  // pages opened without ?lang (e.g. 6, the plug-in download dialog) use the language last passed to Home (loaded at every start), else the wizard's
  else { try { appLang = localStorage.getItem("ui-next.home.lang") || localStorage.getItem(LANG_KEY) || ""; } catch (e) { appLang = ""; } }
  var lang = /^pt/i.test(appLang) ? "pt-BR" : "en-US";
  var edition = params.get("edition");
  if (edition) { try { localStorage.setItem(EDITION_KEY, edition); } catch (e) {} }
  else { try { edition = localStorage.getItem(EDITION_KEY) || ""; } catch (e) { edition = ""; } }
  edition = edition === "generic" ? "generic" : "anycubic";
  document.documentElement.dataset.edition = edition;
  var all = window.GUIDE_I18N || {};
  var STR = Object.assign({}, all["en-US"], all[lang] || {});

  function t(key, vars) {
    var s = STR[key] != null ? STR[key] : key;
    if (vars) s = s.replace(/\{(\w+)\}/g, function (m, k) { return vars[k] != null ? vars[k] : m; });
    return s;
  }
  function translate(root) {
    root = root || document;
    root.querySelectorAll("[data-i18n]").forEach(function (el) { el.textContent = t(el.dataset.i18n); });
    root.querySelectorAll("[data-i18n-ph]").forEach(function (el) { el.placeholder = t(el.dataset.i18nPh); });
    root.querySelectorAll("[data-i18n-label]").forEach(function (el) { el.setAttribute("aria-label", t(el.dataset.i18nLabel)); });
  }
  function send(command, data, extra) {
    var msg = { sequence_id: String(Math.round(Date.now() / 1000)), command: command };
    if (data !== undefined) msg.data = data;
    if (extra) Object.assign(msg, extra);
    if (window.wx && typeof window.wx.postMessage === "function") window.wx.postMessage(JSON.stringify(msg));
    else console.debug("[bridge]", JSON.stringify(msg));
  }
  /* go("22") -> ../22/index.html?lang=.. */
  function go(page) {
    var q = "?edition=" + edition + (appLang ? "&lang=" + encodeURIComponent(appLang) : "");
    window.location.href = "../" + page + "/index.html" + q;
  }
  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }
  /* app message handlers registered by each page */
  var handlers = {};
  function on(cmd, fn) { handlers[cmd] = fn; }
  window.HandleStudio = function (msg) {
    if (typeof msg === "string") { try { msg = JSON.parse(msg); } catch (e) { return; } }
    if (msg && handlers[msg.command]) handlers[msg.command](msg);
  };

  window.addEventListener("wheel", function (e) { if (e.ctrlKey || e.metaKey) e.preventDefault(); }, { passive: false });

  window.G = { lang: lang, appLang: appLang, edition: edition, t: t, translate: translate, send: send, go: go, el: el, on: on };
  document.documentElement.lang = lang;
  document.addEventListener("DOMContentLoaded", function () { translate(); });
})();
