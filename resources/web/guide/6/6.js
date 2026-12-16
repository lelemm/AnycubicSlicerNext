/*
 * Network plug-in download dialog (src/slic3r/GUI/WebDownPluginDlg.cpp). Messages as before:
 * out: Begin_Download_network_plugin, begin_install_plugin, netplugin_download_cancel, restart_studio,
 *      close_download_dialog, open_plugin_folder
 * in : ShowStatusPercent {data:{status, percent}} — 0 downloading, 1 download failed, 2 downloaded (install next),
 *      3 install failed, 4 installed.
 */
(function () {
  "use strict";
  var $ = function (id) { return document.getElementById(id); };
  function show(id) { ["sDown", "sOk", "sFail"].forEach(function (s) { $(s).hidden = s !== id; }); }
  function buttons(cancel, finish, close) { $("cancel").hidden = !cancel; $("finish").hidden = !finish; $("close").hidden = !close; }

  G.on("ShowStatusPercent", function (msg) {
    var d = msg.data || {}, st = d.status * 1;
    if (st === 0) { show("sDown"); $("downText").textContent = G.t("dl.downloading"); $("downText").className = ""; $("retry").hidden = true; $("pct").style.width = (d.percent || 0) + "%"; }
    else if (st === 1) { $("downText").textContent = G.t("dl.failed"); $("downText").className = "err"; $("pct").style.width = "0"; $("retry").hidden = false; }
    else if (st === 2) { $("pct").style.width = "100%"; setTimeout(function () { G.send("begin_install_plugin"); }, 100); }
    else if (st === 3) { show("sFail"); buttons(false, false, true); }
    else if (st === 4) { show("sOk"); buttons(false, true, false); $("finish").focus(); }
  });

  $("retry").addEventListener("click", function () {
    $("retry").hidden = true; $("downText").textContent = G.t("dl.downloading"); $("downText").className = "";
    G.send("Begin_Download_network_plugin");
  });
  $("cancel").addEventListener("click", function () { G.send("netplugin_download_cancel"); });
  $("finish").addEventListener("click", function () { G.send("restart_studio"); });
  $("close").addEventListener("click", function () { G.send("close_download_dialog"); });
  $("folder").addEventListener("click", function () { G.send("open_plugin_folder"); });
  G.send("Begin_Download_network_plugin");
})();
