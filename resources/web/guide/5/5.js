/* Wizard step: Bambu Lab network plug-in. Messages as before: network_plugin_install {action:"yes"|"no"}
   on load and on change; Finish sends user_guide_finish {action:"finish"}. */
(function () {
  "use strict";
  var box = document.getElementById("install");
  function save() { G.send("network_plugin_install", { action: box.checked ? "yes" : "no" }); }
  box.addEventListener("change", save);
  document.getElementById("back").addEventListener("click", function () { G.go("4orca"); });
  document.getElementById("finish").addEventListener("click", function () { save(); G.send("user_guide_finish", { action: "finish" }); });
  save();
})();
