(function () {
  var btn = document.getElementById("theme-toggle");
  if (!btn) return;
  btn.addEventListener("click", function () {
    var next = document.documentElement.dataset.theme === "dark" ? "light" : "dark";
    document.documentElement.dataset.theme = next;
    localStorage.setItem("theme", next);
  });
})();

// The documentation's menu on a narrow screen: folded behind its button. Without
// this script it is simply open.
(function () {
  var b = document.querySelector(".docs-menu");
  if (!b) return;
  b.parentNode.classList.add("folds");
  b.addEventListener("click", function () {
    b.setAttribute("aria-expanded", b.parentNode.classList.toggle("open"));
  });
})();
