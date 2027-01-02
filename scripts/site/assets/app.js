/* freebsd-src-comment — progressive enhancement only.
   Syntax highlighting and all source pages are already rendered on the server. */
(function () {
  "use strict";

  var root = document.body.getAttribute("data-root") || "";

  /* --------------------------------------------------------------- theme */
  var themeBtn = document.getElementById("theme-toggle");
  function currentTheme() {
    return document.documentElement.getAttribute("data-theme") === "light" ? "light" : "dark";
  }
  function syncThemeButton() {
    if (!themeBtn) return;
    var light = currentTheme() === "light";
    var label = light ? "Switch to dark theme" : "Switch to light theme";
    themeBtn.setAttribute("aria-label", label);
    themeBtn.setAttribute("title", label);
    themeBtn.setAttribute("aria-pressed", light ? "true" : "false");
  }
  if (themeBtn) {
    syncThemeButton();
    themeBtn.addEventListener("click", function () {
      var next = currentTheme() === "light" ? "dark" : "light";
      document.documentElement.setAttribute("data-theme", next);
      try { localStorage.setItem("theme", next); } catch (e) {}
      syncThemeButton();
    });
  }

  /* ------------------------------------------------- preprocessor arch */
  var ARCHES = ["amd64", "arm64", "riscv"];
  var ARCH_KEY = "freebsd-arch";
  var archSelect = document.getElementById("arch-select");

  function currentArch() {
    var a = document.documentElement.getAttribute("data-arch");
    return ARCHES.indexOf(a) >= 0 ? a : "amd64";
  }

  function parseInactiveRanges() {
    var el = document.getElementById("inactive-variants");
    if (!el) return null;
    try {
      var data = JSON.parse(el.textContent || "{}");
      return data && typeof data === "object" ? data : null;
    } catch (e) {
      return null;
    }
  }

  function lineIsInactive(ranges, line) {
    for (var i = 0; i < ranges.length; i++) {
      var r = ranges[i];
      if (line >= r[0] && line <= r[1]) return true;
    }
    return false;
  }

  function applyArchInactive() {
    var arch = currentArch();
    if (archSelect) archSelect.value = arch;
    var data = parseInactiveRanges();
    if (!data) return;
    var ranges = data[arch] || [];
    var countEl = document.getElementById("inactive-line-count");
    var note = document.getElementById("inactive-lines-note");
    var label = document.getElementById("inactive-arch-label");
    if (countEl) {
      var count = 0;
      for (var j = 0; j < ranges.length; j++) {
        var rr = ranges[j];
        if (rr[1] >= rr[0]) count += rr[1] - rr[0] + 1;
      }
      countEl.textContent = count.toLocaleString();
      if (note) note.hidden = count === 0;
      if (label) label.textContent = arch;
    }
    var nodes = document.querySelectorAll('.sl[id^="L"], .diff-row[id]');
    for (var k = 0; k < nodes.length; k++) {
      var node = nodes[k];
      var m = /(\d+)$/.exec(node.id || "");
      if (!m) continue;
      var line = parseInt(m[1], 10);
      node.classList.toggle("inactive", lineIsInactive(ranges, line));
    }
  }

  if (archSelect) {
    archSelect.value = currentArch();
    archSelect.addEventListener("change", function () {
      var next = archSelect.value;
      if (ARCHES.indexOf(next) < 0) next = "amd64";
      document.documentElement.setAttribute("data-arch", next);
      try { localStorage.setItem(ARCH_KEY, next); } catch (e) {}
      applyArchInactive();
    });
  }
  applyArchInactive();

  /* ------------------------------------------- variable binding highlight */
  var activeBind = "";
  function bindFromEvent(e) {
    var t = e.target;
    if (!t || !t.closest) return null;
    var el = t.closest("[data-bind]");
    return el;
  }
  function setBindHighlight(id) {
    if (id === activeBind) return;
    var previous = document.querySelectorAll(".bind-highlight");
    for (var i = 0; i < previous.length; i++) previous[i].classList.remove("bind-highlight");
    activeBind = id || "";
    if (!activeBind) return;
    var nodes = document.querySelectorAll("[data-bind]");
    for (var j = 0; j < nodes.length; j++) {
      if (nodes[j].getAttribute("data-bind") === activeBind) nodes[j].classList.add("bind-highlight");
    }
  }
  document.addEventListener("mouseover", function (e) {
    var b = bindFromEvent(e);
    if (b) setBindHighlight(b.getAttribute("data-bind"));
  });
  document.addEventListener("mouseout", function (e) {
    if (!activeBind) return;
    var b = bindFromEvent(e);
    if (!b) return;
    var rel = e.relatedTarget && e.relatedTarget.closest ? e.relatedTarget.closest("[data-bind]") : null;
    if (!rel || rel.getAttribute("data-bind") !== activeBind) setBindHighlight("");
  });
  document.addEventListener("focusin", function (e) {
    var b = bindFromEvent(e);
    if (b) setBindHighlight(b.getAttribute("data-bind"));
  });
  document.addEventListener("focusout", function (e) {
    if (!activeBind) return;
    var b = bindFromEvent(e);
    if (!b) return;
    var rel = e.relatedTarget && e.relatedTarget.closest ? e.relatedTarget.closest("[data-bind]") : null;
    if (!rel || rel.getAttribute("data-bind") !== activeBind) setBindHighlight("");
  });

  /* ------------------------------------------------------- symbol popovers */
  var popEl = null;
  var popAnchor = null;
  var popHideTimer = null;
  function ensurePopover() {
    if (popEl) return popEl;
    popEl = document.createElement("div");
    popEl.className = "popover";
    popEl.id = "symbol-popover";
    popEl.setAttribute("role", "tooltip");
    document.body.appendChild(popEl);
    return popEl;
  }
  function renderPopover(content) {
    var el = ensurePopover();
    el.textContent = "";
    var lines = content.split("\n").filter(function (line, i) { return !(i > 0 && line === ""); });
    if (!lines.length) return;
    var head = document.createElement("div");
    head.className = "popover-head";
    head.textContent = lines.shift();
    el.appendChild(head);
    if (lines.length) {
      var meta = document.createElement("div");
      meta.className = "popover-meta";
      meta.textContent = lines.shift();
      el.appendChild(meta);
    }
    var sigLines = [];
    var flushSig = function () {
      if (!sigLines.length) return;
      var sig = document.createElement("div");
      sig.className = "popover-sig";
      sig.textContent = sigLines.join("\n");
      el.appendChild(sig);
      sigLines = [];
    };
    lines.forEach(function (line) {
      if (line.indexOf("Alias: ") === 0) {
        flushSig();
        var wrap = document.createElement("div");
        wrap.className = "popover-alias";
        line.split(" → ").forEach(function (part, idx) {
          if (idx > 0) {
            var arrow = document.createElement("span");
            arrow.className = "pop-arrow";
            arrow.textContent = " → ";
            wrap.appendChild(arrow);
          }
          wrap.appendChild(document.createTextNode(part));
        });
        el.appendChild(wrap);
      } else if (line !== "") {
        sigLines.push(line);
      }
    });
    flushSig();
  }
  function positionPopover(anchor) {
    var el = ensurePopover();
    var r = anchor.getBoundingClientRect();
    var pr = el.getBoundingClientRect();
    var left = r.left;
    if (left + pr.width > window.innerWidth - 10) left = window.innerWidth - pr.width - 10;
    if (left < 10) left = 10;
    var top = r.bottom + 8;
    if (top + pr.height > window.innerHeight - 10) top = Math.max(10, r.top - pr.height - 8);
    el.style.left = Math.round(left) + "px";
    el.style.top = Math.round(top) + "px";
  }
  function showPopover(anchor) {
    if (!anchor) return;
    var content = anchor.getAttribute("data-pop");
    if (!content) return;
    if (popHideTimer) { clearTimeout(popHideTimer); popHideTimer = null; }
    if (popAnchor && popAnchor !== anchor) restoreNativeTitle(popAnchor);
    popAnchor = anchor;
    var nativeTitle = anchor.getAttribute("title");
    if (nativeTitle) {
      anchor.setAttribute("data-native-title", nativeTitle);
      anchor.removeAttribute("title");
    }
    renderPopover(content);
    var el = ensurePopover();
    el.classList.add("visible");
    positionPopover(anchor);
    anchor.setAttribute("aria-describedby", "symbol-popover");
  }
  function restoreNativeTitle(anchor) {
    if (!anchor) return;
    var t = anchor.getAttribute("data-native-title");
    if (t) {
      anchor.setAttribute("title", t);
      anchor.removeAttribute("data-native-title");
    }
    if (anchor.getAttribute("aria-describedby") === "symbol-popover") anchor.removeAttribute("aria-describedby");
  }
  function hidePopover(now) {
    var doHide = function () {
      if (popEl) popEl.classList.remove("visible");
      if (popAnchor) {
        restoreNativeTitle(popAnchor);
        popAnchor = null;
      }
      popHideTimer = null;
    };
    if (now) { if (popHideTimer) clearTimeout(popHideTimer); doHide(); return; }
    if (popHideTimer) clearTimeout(popHideTimer);
    popHideTimer = setTimeout(doHide, 80);
  }
  function popAnchorFromEvent(e) {
    var t = e.target;
    if (!t || !t.closest) return null;
    var a = t.closest("a[data-pop]");
    return a || null;
  }
  document.addEventListener("mouseover", function (e) {
    var a = popAnchorFromEvent(e);
    if (a && a !== popAnchor) showPopover(a);
  });
  document.addEventListener("mouseout", function (e) {
    if (!popAnchor) return;
    var a = popAnchorFromEvent(e);
    if (a === popAnchor && !(e.relatedTarget && popAnchor.contains(e.relatedTarget))) hidePopover(false);
  });
  document.addEventListener("focusin", function (e) {
    var a = popAnchorFromEvent(e);
    if (a) showPopover(a);
  });
  document.addEventListener("focusout", function (e) {
    if (popAnchor && popAnchorFromEvent(e) === popAnchor) hidePopover(false);
  });
  window.addEventListener("scroll", function () { if (popAnchor) hidePopover(true); }, true);
  window.addEventListener("resize", function () { if (popAnchor) hidePopover(true); });
  document.addEventListener("keydown", function (e) {
    if (e.key === "Escape" && popAnchor) hidePopover(true);
  });

  /* ------------------------------------------------------- annotation version */
  var versionSelect = document.getElementById("annotation-version");
  var versionBar = document.getElementById("version-bar");
  function allVersionBlocks() {
    return Array.prototype.slice.call(document.querySelectorAll(".annotation-version"));
  }
  var initialVersionBlocks = allVersionBlocks();
  var currentVersion = versionSelect && versionSelect.value ? versionSelect.value : (initialVersionBlocks[0] ? initialVersionBlocks[0].getAttribute("data-version") : "");

  function applyVersion(v) {
    var blocks = allVersionBlocks();
    if (!blocks.length) return;
    var exists = blocks.some(function (b) { return b.getAttribute("data-version") === v; });
    if (!exists) v = blocks[0].getAttribute("data-version");
    currentVersion = v;
    if (versionSelect) versionSelect.value = v;
    blocks.forEach(function (b) {
      b.hidden = b.getAttribute("data-version") !== v;
    });
  }

  function selectVersion(v, updateURL) {
    applyVersion(v);
    if (!updateURL) return;
    try {
      var u = new URL(window.location.href);
      if (currentVersion && currentVersion !== "default") u.searchParams.set("version", currentVersion);
      else if (currentVersion === "default" && allVersionBlocks().length > 1) u.searchParams.set("version", "default");
      else u.searchParams.delete("version");
      history.replaceState(null, "", u.pathname + u.search + u.hash);
    } catch (e) {}
  }

  if (versionSelect) {
    versionSelect.addEventListener("change", function () {
      selectVersion(versionSelect.value, true);
    });
    try {
      var qv = new URLSearchParams(window.location.search).get("version");
      if (qv) applyVersion(qv);
      else applyVersion(currentVersion);
    } catch (e) {
      applyVersion(currentVersion);
    }
  }

  /* ------------------------------------------------------------------ tabs */
  var tabs = Array.prototype.slice.call(document.querySelectorAll(".tab[data-tab]"));
  var panels = Array.prototype.slice.call(document.querySelectorAll(".code-panel[data-view]"));

  var lineSelectionAnchor = null;

  function parseLineSelection(hash) {
    if (!hash || hash.charAt(0) !== "#") return null;
    var m = /^#((?:S\d+-|[LAS]))(\d+):(\d+)$/.exec(hash);
    if (m) {
      var start = parseInt(m[2], 10), end = parseInt(m[3], 10);
      if (start < 1 || end < 1) return null;
      if (start > end) { var t = start; start = end; end = t; }
      return { prefix: m[1], start: start, end: end, range: true };
    }
    m = /^#((?:S\d+-|[LAS]))(\d+)$/.exec(hash);
    if (m) {
      var line = parseInt(m[2], 10);
      if (line < 1) return null;
      return { prefix: m[1], start: line, end: line, range: false };
    }
    return null;
  }

  var scrollToHash = function () {
    var prev = document.querySelectorAll(".hash-target");
    for (var i = 0; i < prev.length; i++) prev[i].classList.remove("hash-target");
    if (!window.location.hash || window.location.hash.length < 2) return;
    var selection = parseLineSelection(window.location.hash);
    if (selection) {
      if (!lineSelectionAnchor) {
        lineSelectionAnchor = { prefix: selection.prefix, line: selection.start };
      }
      var first = null;
      var firstLine = Infinity;
      var nodes = document.querySelectorAll(".sl[id], .diff-row[id]");
      var prefix = selection.prefix;
      for (var j = 0; j < nodes.length; j++) {
        var node = nodes[j];
        var id = node.id || "";
        if (id.indexOf(prefix) !== 0) continue;
        var n = parseInt(id.slice(prefix.length), 10);
        if (!isFinite(n) || n < selection.start || n > selection.end) continue;
        // :target does not reliably match elements inserted into the DOM by
        // the lazy panel loader; apply an explicit class so cross-page
        // #L/#S/#A line and block links stay highlighted after scrolling.
        node.classList.add("hash-target");
        if (n < firstLine) {
          firstLine = n;
          first = node;
        }
      }
      if (first) first.scrollIntoView({ block: "center" });
      return;
    }
    var el = document.getElementById(window.location.hash.slice(1));
    if (!el) return;
    el.classList.add("hash-target");
    el.scrollIntoView({ block: "center" });
  };

  document.addEventListener("click", function (e) {
    var link = e.target && e.target.closest ? e.target.closest("a.line-link, a.diff-ln") : null;
    if (!link) return;
    var sel = parseLineSelection(link.getAttribute("href") || "");
    if (!sel) return;
    if (!e.shiftKey) {
      lineSelectionAnchor = { prefix: sel.prefix, line: sel.start };
      return;
    }
    e.preventDefault();
    var anchor = lineSelectionAnchor;
    if (!anchor || anchor.prefix !== sel.prefix) {
      var current = parseLineSelection(window.location.hash);
      if (current && current.prefix === sel.prefix) {
        anchor = { prefix: current.prefix, line: current.start };
      } else {
        anchor = { prefix: sel.prefix, line: sel.start };
      }
    }
    var start = Math.min(anchor.line, sel.start);
    var end = Math.max(anchor.line, sel.start);
    var newHash = start === end
      ? "#" + sel.prefix + start
      : "#" + sel.prefix + start + ":" + end;
    try {
      history.replaceState(null, "", window.location.pathname + window.location.search + newHash);
    } catch (err) {
      window.location.hash = newHash;
    }
    scrollToHash();
  });

  function loadLazyPanel(panel, done) {
    var url = panel.getAttribute("data-frag");
    if (!url) {
      if (done) done();
      return;
    }
    if (panel.getAttribute("data-loaded") === "1") {
      if (done) done();
      return;
    }
    if (panel.getAttribute("data-loading") === "1") return;
    panel.setAttribute("data-loading", "1");
    if (!panel.firstChild) {
      var loading = document.createElement("div");
      loading.className = "empty-state";
      loading.textContent = "Loading…";
      panel.appendChild(loading);
    }
    fetch(url).then(function (resp) {
      if (!resp.ok) throw new Error("HTTP " + resp.status);
      return resp.text();
    }).then(function (html) {
      panel.innerHTML = html;
      panel.setAttribute("data-loaded", "1");
      panel.removeAttribute("data-loading");
      applyVersion(currentVersion);
      applyArchInactive();
      if (done) done();
    }).catch(function () {
      panel.innerHTML = '<div class="empty-state">Could not load this view. Reload the page and try again.</div>';
      panel.removeAttribute("data-loading");
      if (done) done();
    });
  }

  function showTab(name) {
    if (!panels.some(function (p) { return p.getAttribute("data-view") === name; })) {
      name = "source";
    }
    tabs.forEach(function (t) {
      var on = t.getAttribute("data-tab") === name;
      t.classList.toggle("active", on);
      t.setAttribute("aria-selected", on ? "true" : "false");
    });
    var activePanel = null;
    panels.forEach(function (p) {
      var on = p.getAttribute("data-view") === name;
      p.hidden = !on;
      if (on) activePanel = p;
    });
    if (versionBar) {
      versionBar.hidden = !(name === "annotated" || name === "commented");
    }
    if (name === "annotated" || name === "commented") {
      applyVersion(currentVersion);
    }
    if (activePanel && activePanel.hasAttribute("data-frag")) {
      loadLazyPanel(activePanel, scrollToHash);
    }
  }

  function setLocationHash(hash) {
    try {
      if (hash) history.replaceState(null, "", hash);
      else history.replaceState(null, "", window.location.pathname + window.location.search);
    } catch (e) {
      if (hash) window.location.hash = hash;
    }
  }

  function hasView(name) {
    return panels.some(function (p) { return p.getAttribute("data-view") === name; });
  }

  function defaultTab() {
    return hasView("annotated") ? "annotated" : "source";
  }

  function queryView() {
    try {
      return new URLSearchParams(window.location.search).get("view") || "";
    } catch (e) {
      return "";
    }
  }

  function syncTabFromHash() {
    if (!panels.length) return;
    var h = window.location.hash || "";
    if (h === "#functions" || h.indexOf("#fn-") === 0) {
      showTab("functions");
    } else if (h === "#types" || h.indexOf("#struct-") === 0) {
      showTab("types");
    } else if (h === "#clang" || h === "#clang-facts") {
      showTab("clang");
    } else if (h === "#annotated" || h === "#diff" || h.indexOf("#S") === 0) {
      showTab("annotated");
    } else if (h === "#commented" || h.indexOf("#A") === 0) {
      showTab("commented");
    } else if (h === "#source" || h.indexOf("#L") === 0) {
      showTab("source");
    } else {
      var qv = queryView();
      if (qv && hasView(qv)) showTab(qv);
      else showTab(defaultTab());
    }
  }

  if (panels.length) {
    tabs.forEach(function (t) {
      t.addEventListener("click", function () {
        var name = t.getAttribute("data-tab");
        showTab(name);
        setLocationHash("#" + name);
      });
    });
    Array.prototype.forEach.call(document.querySelectorAll(".js-show-source"), function (b) {
      b.addEventListener("click", function () {
        showTab("source");
        setLocationHash("#source");
      });
    });
    window.addEventListener("hashchange", function () {
      syncTabFromHash();
      scrollToHash();
    });
    syncTabFromHash();
    // A #L123 search hit on an annotated page starts in the hidden Source
    // tab; scroll once its lazy fragment has loaded.
    requestAnimationFrame(scrollToHash);
  }

  /* ---------------------------------------------------------- files filter */
  var filterInput = document.getElementById("file-filter");
  if (filterInput) {
    var groups = Array.prototype.slice.call(document.querySelectorAll(".dir-group"));
    Array.prototype.forEach.call(document.querySelectorAll(".dir-group > summary a.dir-link"), function (a) {
      a.addEventListener("click", function (e) { e.stopPropagation(); });
    });
    var rows = Array.prototype.slice.call(document.querySelectorAll(".file-row"));
    var annOnly = document.getElementById("annotated-only");
    var countEl = document.getElementById("filter-count");
    var emptyEl = document.getElementById("no-files-match");
    var browseEl = document.getElementById("files-browse");
    var fuzzyEl = document.getElementById("fuzzy-results");
    var timer = null;
    var indexState = window.SEARCH_INDEX ? "ready" : "idle";
    var FUZZY_LIMIT = 250;
    var filesMode = browseEl ? (browseEl.getAttribute("data-files-mode") || "all") : "all";
    var annotatedPage = filesMode === "annotated";
    function filesPageHref(annotated) {
      return root + (annotated ? "files.annotated.html" : "files.html");
    }

    var groupData = groups.map(function (g) {
      var gr = Array.prototype.slice.call(g.querySelectorAll(".file-row"));
      return { el: g, rows: gr, openBefore: false };
    });

    function fuzzySubseqScore(hay, needle) {
      var ni = 0, first = -1, last = -1, prev = -2, score = 0;
      for (var i = 0; i < hay.length && ni < needle.length; i++) {
        if (hay.charAt(i) !== needle.charAt(ni)) continue;
        if (first < 0) first = i;
        if (i === prev + 1) score += 8;
        else if (prev >= 0) score -= Math.min(6, i - prev - 2);
        if (i === 0 || "/_-.".indexOf(hay.charAt(i - 1)) >= 0) score += 10;
        prev = i;
        last = i;
        ni++;
      }
      if (ni < needle.length) return 0;
      score += 20;
      score -= Math.max(0, (last - first + 1) - needle.length) * 0.5;
      return Math.max(1, Math.round(score));
    }

    function fuzzyTokenScore(path, base, token) {
      if (!token) return 0;
      if (base === token) return 1200;
      if (base.indexOf(token) === 0) return 900;
      var bi = base.indexOf(token);
      if (bi > 0) {
        var bs = 650 - Math.min(120, bi * 2);
        if ("/_-.".indexOf(base.charAt(bi - 1)) >= 0) bs += 80;
        return bs;
      }
      var pi = path.indexOf(token);
      if (pi >= 0) {
        var ps = 450 - Math.min(100, pi);
        if (pi === 0 || "/_-.".indexOf(path.charAt(pi - 1)) >= 0) ps += 60;
        return ps;
      }
      var subBase = fuzzySubseqScore(base, token);
      if (subBase > 0) return 180 + subBase * 2;
      var subPath = fuzzySubseqScore(path, token);
      if (subPath > 0) return 50 + subPath;
      return 0;
    }

    function fuzzyScore(path, query) {
      var q = (query || "").trim().toLowerCase();
      if (!q) return 0;
      var lower = path.toLowerCase();
      var slash = lower.lastIndexOf("/");
      var base = slash >= 0 ? lower.slice(slash + 1) : lower;
      var tokens = q.split(/\s+/);
      var total = 0, matched = 0;
      for (var i = 0; i < tokens.length; i++) {
        var t = tokens[i];
        if (!t) continue;
        var s = fuzzyTokenScore(lower, base, t);
        if (!s) return 0;
        total += s;
        matched++;
      }
      return matched ? total : 0;
    }

    function fuzzyFileHref(path) {
      return root + "file/" + path.split("/").map(encodeURIComponent).join("/") + ".html";
    }

    function formatBytes(n) {
      if (!n) return "";
      if (n < 1024) return n + " B";
      var units = ["KiB", "MiB", "GiB"];
      var v = n / 1024, i = 0;
      while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
      return v.toFixed(v >= 10 ? 0 : 1) + " " + units[i];
    }

    function loadSearchIndex() {
      if (indexState === "ready" || indexState === "loading") return;
      if (window.SEARCH_INDEX) { indexState = "ready"; return; }
      indexState = "loading";
      var src = document.body.getAttribute("data-search-src") || "data/search.js";
      var s = document.createElement("script");
      s.src = src;
      s.onload = function () {
        indexState = window.SEARCH_INDEX ? "ready" : "error";
        if (filterInput.value.trim() !== "") applyFilter();
      };
      s.onerror = function () {
        indexState = "error";
        if (filterInput.value.trim() !== "") applyFilter();
      };
      document.head.appendChild(s);
    }

    function renderFuzzyResults(rawQuery, onlyAnn) {
      if (!fuzzyEl) return 0;
      fuzzyEl.textContent = "";
      var files = window.SEARCH_INDEX.files || [];
      var hits = [];
      for (var i = 0; i < files.length; i++) {
        var f = files[i];
        if (onlyAnn && !f[1]) continue;
        var sc = fuzzyScore(f[0], rawQuery);
        if (sc > 0) hits.push({ entry: f, score: sc });
      }
      hits.sort(function (a, b) {
        if (b.score !== a.score) return b.score - a.score;
        if (a.entry[0].length !== b.entry[0].length) return a.entry[0].length - b.entry[0].length;
        return a.entry[0].localeCompare(b.entry[0]);
      });
      if (!hits.length) {
        var empty = document.createElement("div");
        empty.className = "fuzzy-empty";
        empty.textContent = "No source files fuzzy-match “" + rawQuery + "”.";
        fuzzyEl.appendChild(empty);
        return 0;
      }
      var shown = hits.slice(0, FUZZY_LIMIT);
      if (hits.length > shown.length) {
        var note = document.createElement("div");
        note.className = "fuzzy-status";
        note.textContent = "Showing top " + shown.length.toLocaleString() + " of " + hits.length.toLocaleString() + " fuzzy matches — refine the query to narrow results.";
        fuzzyEl.appendChild(note);
      }
      var frag = document.createDocumentFragment();
      shown.forEach(function (h) {
        var f = h.entry;
        var full = f[0];
        var slash = full.lastIndexOf("/");
        var dir = slash >= 0 ? full.slice(0, slash + 1) : "";
        var base = slash >= 0 ? full.slice(slash + 1) : full;
        var a = document.createElement("a");
        a.className = "fuzzy-result";
        a.href = fuzzyFileHref(full);
        var name = document.createElement("span");
        name.className = "fuzzy-name";
        name.textContent = base;
        a.appendChild(name);
        if (dir) {
          var dirEl = document.createElement("span");
          dirEl.className = "fuzzy-dir";
          dirEl.textContent = dir;
          a.appendChild(dirEl);
        }
        var metaParts = [];
        if (f[2]) metaParts.push(f[2].toLocaleString() + " lines");
        if (f[3]) metaParts.push(formatBytes(f[3]));
        if (metaParts.length) {
          var meta = document.createElement("span");
          meta.className = "fuzzy-meta";
          meta.textContent = metaParts.join(" · ");
          a.appendChild(meta);
        }
        if (f[1]) {
          var badge = document.createElement("span");
          badge.className = "badge annotated";
          badge.textContent = "Annotated";
          a.appendChild(badge);
        }
        frag.appendChild(a);
      });
      fuzzyEl.appendChild(frag);
      return hits.length;
    }

    var applyLocalFilter = function (q, onlyAnn) {
      var active = q !== "" || onlyAnn;
      var total = 0;
      groupData.forEach(function (g) {
        var matched = 0;
        g.rows.forEach(function (row) {
          var ok = true;
          if (q && fuzzyScore(row.getAttribute("data-path"), q) === 0) ok = false;
          if (onlyAnn && row.getAttribute("data-annotated") !== "1") ok = false;
          row.classList.toggle("filtered-out", !ok);
          if (ok) matched++;
        });
        total += matched;
        g.el.classList.toggle("filtered-out", matched === 0);
        if (active) {
          if (matched > 0) g.el.open = true;
        } else if (!g.wasAutoOpened) {
          g.el.open = g.openBefore;
        }
        g.wasAutoOpened = active && matched > 0;
        if (!active && !g.wasAutoOpened) g.openBefore = g.el.open;
      });
      if (countEl) {
        countEl.textContent = active ? total.toLocaleString() + " of " + rows.length.toLocaleString() + " files on this page" : rows.length.toLocaleString() + " files on this page";
      }
      if (emptyEl) emptyEl.hidden = !(active && total === 0);
      return total;
    };

    var applyFilter = function () {
      var raw = filterInput.value.trim();
      var q = raw.toLowerCase();
      var onlyAnn = !!(annOnly && annOnly.checked);
      if (raw === "" && onlyAnn && !annotatedPage) {
        window.location.href = filesPageHref(true);
        return;
      }
      if (raw === "" && !onlyAnn && annotatedPage) {
        window.location.href = filesPageHref(false);
        return;
      }
      if (raw !== "") {
        if (window.SEARCH_INDEX && indexState !== "error") indexState = "ready";
        if (indexState === "ready") {
          if (browseEl) browseEl.hidden = true;
          if (fuzzyEl) fuzzyEl.hidden = false;
          if (emptyEl) emptyEl.hidden = true;
          var total = renderFuzzyResults(raw, onlyAnn);
          if (countEl) {
            countEl.textContent = total.toLocaleString() + (total === 1 ? " fuzzy match across all source files" : " fuzzy matches across all source files");
          }
          return;
        }
        if (indexState === "error") {
          if (browseEl) browseEl.hidden = false;
          if (fuzzyEl) fuzzyEl.hidden = true;
          applyLocalFilter(q, onlyAnn);
          if (countEl) countEl.textContent += " · fuzzy, this page only";
          return;
        }
        loadSearchIndex();
        if (browseEl) browseEl.hidden = true;
        if (fuzzyEl) {
          fuzzyEl.hidden = false;
          fuzzyEl.textContent = "";
          var st = document.createElement("div");
          st.className = "fuzzy-empty";
          st.textContent = "Loading file index…";
          fuzzyEl.appendChild(st);
        }
        if (countEl) countEl.textContent = "Loading file index…";
        if (emptyEl) emptyEl.hidden = true;
        return;
      }
      if (browseEl) browseEl.hidden = false;
      if (fuzzyEl) fuzzyEl.hidden = true;
      applyLocalFilter("", onlyAnn);
      if (countEl && !onlyAnn) countEl.textContent = rows.length.toLocaleString() + " files on this page";
    };

    // Remember initial open state (all closed) so clearing a filter restores it.
    groupData.forEach(function (g) { g.openBefore = g.el.open; });

    filterInput.addEventListener("input", function () {
      clearTimeout(timer);
      timer = setTimeout(applyFilter, 60);
    });
    if (annOnly) {
      var params = new URLSearchParams(window.location.search);
      if (params.get("annotated") === "1" && !annotatedPage) {
        window.location.replace(filesPageHref(true));
        return;
      }
      annOnly.addEventListener("change", applyFilter);
    }
    var expandAll = document.getElementById("expand-all");
    var collapseAll = document.getElementById("collapse-all");
    if (expandAll) expandAll.addEventListener("click", function () {
      groupData.forEach(function (g) { if (!g.el.classList.contains("filtered-out")) g.el.open = true; });
    });
    if (collapseAll) collapseAll.addEventListener("click", function () {
      groupData.forEach(function (g) { g.el.open = false; });
    });
    applyFilter();
  }

  /* ------------------------------------------------------- quick search UI */
  var overlay = document.getElementById("search-overlay");
  var openBtn = document.getElementById("search-open");
  if (!overlay || !openBtn) return;

  var input = document.getElementById("search-input");
  var resultsEl = document.getElementById("search-results");
  var data = null;
  var fileAnnotated = null;
  var symKinds = ["function", "struct", "union", "enum", "typedef"];
  var selected = -1;
  var currentResults = [];
  var searchTimer = null;
  var loadingStarted = false;

  function loadIndex() {
    if (data) return;
    if (window.SEARCH_INDEX) {
      data = window.SEARCH_INDEX;
      fileAnnotated = {};
      (data.files || []).forEach(function (f) {
        if (f[1]) fileAnnotated[f[0]] = true;
      });
      render();
      return;
    }
    if (loadingStarted) return;
    loadingStarted = true;
    var src = document.body.getAttribute("data-search-src");
    var s = document.createElement("script");
    s.src = src;
    s.onload = function () {
      if (window.SEARCH_INDEX) {
        data = window.SEARCH_INDEX;
        fileAnnotated = {};
        (data.files || []).forEach(function (f) {
          if (f[1]) fileAnnotated[f[0]] = true;
        });
        render();
      }
    };
    s.onerror = function () {
      resultsEl.textContent = "Could not load the search index.";
    };
    document.head.appendChild(s);
  }

  function fileHref(path, line) {
    var page = line ? Math.floor((line - 1) / 400) + 1 : 1;
    var base = root + "file/" + path.split("/").map(encodeURIComponent).join("/");
    return base + (page > 1 ? ".p" + page : "") + ".html";
  }

  function score(text, q) {
    var lower = text.toLowerCase();
    if (lower === q) return 100;
    var slash = lower.lastIndexOf("/");
    var base = slash >= 0 ? lower.slice(slash + 1) : lower;
    if (base === q) return 95;
    if (base.indexOf(q) === 0) return 80;
    if (lower.indexOf(q) === 0) return 70;
    if (base.indexOf(q) !== -1) return 50;
    if (lower.indexOf(q) !== -1) return 30;
    return 0;
  }

  function computeResults(q) {
    var out = [];
    if (!data) return out;
    var seen = {};
    var add = function (item) {
      var key = item.kind + "\u0000" + item.name + "\u0000" + item.path + "\u0000" + (item.line || 0);
      if (seen[key]) return;
      seen[key] = true;
      out.push(item);
    };

    var files = data.files || [];
    if (q === "") {
      files.forEach(function (f) {
        if (f[1]) add({ kind: "file", name: f[0].split("/").pop(), path: f[0], score: 100 });
      });
      out.sort(function (a, b) { return a.path.localeCompare(b.path); });
      return out.slice(0, 12);
    }

    var syms = data.symbols || [];
    var symHits = [];
    for (var i = 0; i < syms.length; i++) {
      var s = syms[i];
      var ns = score(s[0], q);
      if (ns > 0) {
        symHits.push({ kind: "symbol", symKind: s[3], name: s[0], path: files[s[1]][0], line: s[2], score: ns });
      }
    }
    symHits.sort(function (a, b) {
      if (b.score !== a.score) return b.score - a.score;
      if (a.name.length !== b.name.length) return a.name.length - b.name.length;
      return a.name.localeCompare(b.name);
    });
    symHits.slice(0, 14).forEach(add);

    var fileHits = [];
    for (var j = 0; j < files.length; j++) {
      var f = files[j];
      var fs = score(f[0], q);
      if (fs > 0) fileHits.push({ kind: "file", name: f[0].split("/").pop(), path: f[0], score: fs });
    }
    fileHits.sort(function (a, b) {
      if (b.score !== a.score) return b.score - a.score;
      return a.path.localeCompare(b.path);
    });
    fileHits.slice(0, 12).forEach(add);
    return out.slice(0, 24);
  }

  function render() {
    if (!data) return;
    var q = input.value.trim().toLowerCase();
    currentResults = computeResults(q);
    selected = currentResults.length ? 0 : -1;
    resultsEl.textContent = "";

    if (!currentResults.length) {
      var empty = document.createElement("div");
      empty.className = "search-empty";
      empty.textContent = "No files match “" + input.value.trim() + "”.";
      resultsEl.appendChild(empty);
      return;
    }

    if (q === "") {
      var label = document.createElement("div");
      label.className = "search-section-label";
      label.textContent = "Annotated files";
      resultsEl.appendChild(label);
    }

    currentResults.forEach(function (r, idx) {
      var a = document.createElement("a");
      a.className = "search-result" + (idx === 0 ? " selected" : "");
      var anchor = "";
      if (r.line) anchor = (r.kind === "symbol" && r.symKind === 0) ? "#fn-" + r.line : "#L" + r.line;
      a.href = fileHref(r.path, r.line) + anchor;
      var kind = document.createElement("span");
      kind.className = "res-kind";
      kind.textContent = r.kind === "symbol" ? (symKinds[r.symKind] || "sym") : "file";
      a.appendChild(kind);
      var name = document.createElement("span");
      name.className = "res-name";
      name.textContent = r.name;
      a.appendChild(name);
      if (r.kind === "symbol") {
        var line = document.createElement("span");
        line.className = "res-kind";
        line.textContent = "L" + r.line;
        a.appendChild(line);
      }
      if (fileAnnotated && fileAnnotated[r.path]) {
        var badge = document.createElement("span");
        badge.className = "res-kind";
        badge.style.color = "var(--annotated)";
        badge.textContent = "annotated";
        a.appendChild(badge);
      }
      var p = document.createElement("span");
      p.className = "res-path";
      p.textContent = r.path;
      a.appendChild(p);
      resultsEl.appendChild(a);
    });
  }

  function updateSelected() {
    var els = resultsEl.querySelectorAll(".search-result");
    Array.prototype.forEach.call(els, function (el, i) {
      el.classList.toggle("selected", i === selected);
    });
    if (selected >= 0 && els[selected]) els[selected].scrollIntoView({ block: "nearest" });
  }

  function openSearch() {
    overlay.hidden = false;
    input.focus();
    input.select();
    loadIndex();
    render();
  }

  function closeSearch() {
    overlay.hidden = true;
    openBtn.focus();
  }

  openBtn.addEventListener("click", openSearch);
  overlay.addEventListener("mousedown", function (e) {
    if (e.target === overlay) closeSearch();
  });
  input.addEventListener("input", function () {
    clearTimeout(searchTimer);
    searchTimer = setTimeout(render, 45);
  });
  input.addEventListener("keydown", function (e) {
    if (e.key === "ArrowDown") {
      e.preventDefault();
      if (currentResults.length) {
        selected = (selected + 1) % currentResults.length;
        updateSelected();
      }
    } else if (e.key === "ArrowUp") {
      e.preventDefault();
      if (currentResults.length) {
        selected = (selected - 1 + currentResults.length) % currentResults.length;
        updateSelected();
      }
    } else if (e.key === "Enter") {
      e.preventDefault();
      var a = resultsEl.querySelectorAll(".search-result")[selected];
      if (a) window.location.href = a.getAttribute("href");
    } else if (e.key === "Escape") {
      e.preventDefault();
      closeSearch();
    }
  });

  document.addEventListener("keydown", function (e) {
    var tag = (e.target && e.target.tagName) || "";
    var typing = tag === "INPUT" || tag === "TEXTAREA" || (e.target && e.target.isContentEditable);
    if ((e.key === "/" && !typing) || ((e.metaKey || e.ctrlKey) && (e.key === "k" || e.key === "K"))) {
      e.preventDefault();
      if (overlay.hidden) openSearch(); else closeSearch();
    } else if (e.key === "Escape" && !overlay.hidden) {
      closeSearch();
    }
  });
})();
