(function () {
  "use strict";

  var html = document.documentElement;
  var themeBtn = document.getElementById("theme-toggle");
  var archImg = document.getElementById("arch-diagram");

  function applyTheme(theme) {
    html.setAttribute("data-theme", theme);
    if (themeBtn) {
      themeBtn.textContent = theme === "dark" ? "Light Theme" : "Dark Theme";
    }
    if (archImg) {
      archImg.src = theme === "dark"
        ? "assets/architecture-dark.svg"
        : "assets/architecture-light.svg";
    }
  }

  if (themeBtn) {
    themeBtn.addEventListener("click", function () {
      var next = html.getAttribute("data-theme") === "dark" ? "light" : "dark";
      applyTheme(next);
    });
  }

  var tabs = document.querySelectorAll('[role="tab"]');
  tabs.forEach(function (tab) {
    tab.addEventListener("click", function () {
      var targetId = tab.getAttribute("aria-controls");
      tabs.forEach(function (t) {
        var selected = t === tab;
        t.setAttribute("aria-selected", selected ? "true" : "false");
        var panel = document.getElementById(t.getAttribute("aria-controls"));
        if (panel) {
          panel.hidden = !selected;
        }
      });
      var activePanel = document.getElementById(targetId);
      if (activePanel) {
        activePanel.hidden = false;
      }
    });
  });

  var copyButtons = document.querySelectorAll("[data-copy]");
  copyButtons.forEach(function (btn) {
    btn.addEventListener("click", function () {
      var id = btn.getAttribute("data-copy");
      var el = document.getElementById(id);
      if (!el || !navigator.clipboard) return;
      navigator.clipboard.writeText(el.textContent || "").then(function () {
        var prev = btn.textContent;
        btn.textContent = "Copied";
        window.setTimeout(function () {
          btn.textContent = prev;
        }, 1400);
      }).catch(function () {});
    });
  });
})();
