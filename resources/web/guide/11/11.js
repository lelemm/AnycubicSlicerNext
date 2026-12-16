/*
 * Wizard step: region. Same values and messages as before:
 * request_userguide_profile -> response {region}; Next sends save_region {region} (top level) and opens 21.
 */
(function () {
  "use strict";
  var REGIONS = ["Asia-Pacific", "China", "Europe", "North America", "Others"];
  var region = REGIONS[0];
  var box = document.getElementById("regions");

  function render() {
    box.textContent = "";
    REGIONS.forEach(function (r) {
      var b = G.el("button"); b.type = "button"; b.setAttribute("role", "radio");
      b.setAttribute("aria-checked", r === region ? "true" : "false");
      b.appendChild(G.el("span", "dot"));
      b.appendChild(G.el("span", null, G.t("region." + r)));
      b.addEventListener("click", function () { region = r; render(); box.querySelector('[aria-checked="true"]').focus(); });
      box.appendChild(b);
    });
  }
  G.on("response_userguide_profile", function (msg) {
    var r = msg.response && msg.response.region;
    if (REGIONS.indexOf(r) >= 0) { region = r; render(); }
  });
  box.addEventListener("keydown", function (e) {
    var i = REGIONS.indexOf(region);
    if (e.key === "ArrowDown" || e.key === "ArrowRight") i = (i + 1) % REGIONS.length;
    else if (e.key === "ArrowUp" || e.key === "ArrowLeft") i = (i + REGIONS.length - 1) % REGIONS.length;
    else return;
    e.preventDefault(); region = REGIONS[i]; render(); box.querySelector('[aria-checked="true"]').focus();
  });
  document.getElementById("back").addEventListener("click", function () { G.go("1"); });
  document.getElementById("next").addEventListener("click", function () {
    G.send("save_region", undefined, { region: region });
    G.go("21");
  });
  render();
  G.send("request_userguide_profile");
})();
