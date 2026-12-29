// Open a folded board section when it is the URL target — jump bar, bookmark,
// or a link from another page. Browsers auto-expand a <details> only when the
// fragment lands on something INSIDE it; the board puts the id on the <details>
// itself (so the anchor still resolves with JS off, just folded), so opening it
// is on us.
(function () {
  function openTarget() {
    var id = decodeURIComponent(location.hash.slice(1));
    if (!id) return;
    var el = document.getElementById(id);
    if (el && el.tagName === "DETAILS" && !el.open) {
      el.open = true;
      el.scrollIntoView();
    }
  }
  window.addEventListener("hashchange", openTarget);
  openTarget();
})();
