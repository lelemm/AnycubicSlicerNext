/*
 * Wizard step: stealth mode. Messages as before: save_stealth_mode {action:"yes"|"no"} on load and on change.
 * The plug-in step (5) only applies to Bambu Lab printers (BBL vendor) when the plug-in is not ready; otherwise this
 * step ends the wizard with user_guide_finish {action:"finish"}.
 */
(function () {
  "use strict";
  var box = document.getElementById("stealth");
  function save() { G.send("save_stealth_mode", { action: box.checked ? "yes" : "no" }); }
  var got = false;
  G.on("response_userguide_profile", function (msg) {
    if (got) return; got = true;
    var p = msg.response || {};
    box.checked = p.stealth_mode === true || p.stealth_mode === "1" || p.stealth_mode === 1;
    save();
    var pluginReady = p.network_plugin_install == "1" && p.network_plugin_compability != "0";
    var hasBBL = (p.model || []).some(function (m) { return m.nozzle_selected && m.vendor === "BBL"; });
    var needPlugin = hasBBL && !pluginReady;
    document.getElementById("next").hidden = !needPlugin;
    document.getElementById("finish").hidden = needPlugin;
  });
  box.addEventListener("change", save);
  document.getElementById("back").addEventListener("click", function () { G.go("22"); });
  document.getElementById("next").addEventListener("click", function () { save(); G.go("5"); });
  document.getElementById("finish").addEventListener("click", function () { save(); G.send("user_guide_finish", { action: "finish" }); });
  save();
  G.send("request_userguide_profile");
})();
