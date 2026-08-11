(function () {
  if (location.protocol === "file:") {
    document.documentElement.classList.add("offline-file");
  }
})();
