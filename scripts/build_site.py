#!/usr/bin/env python3
"""Generate the Pico2BSD GitHub Pages source viewer into dist/.

Only port-specific and changed code is rendered here; unmodified upstream
FreeBSD sources are linked to https://akhenakh.github.io/freebsd-commented/.
The WASM demo under dist/demo/ and firmware under dist/firmware/ are managed
by scripts/build_wasm_dist.sh and are left untouched by this script.
"""
from __future__ import annotations

import html
import json
import os
import shutil
import sys
import urllib.parse
from pathlib import Path

from pygments import lex
from pygments.formatters.html import HtmlFormatter
from pygments.lexers import (
    BashLexer,
    CLexer,
    CMakeLexer,
    DiffLexer,
    GasLexer,
    JsonLexer,
    PythonLexer,
    TextLexer,
    YamlLexer,
)
from pygments.token import STANDARD_TYPES

ROOT = Path(__file__).resolve().parent.parent
SITE_DIR = ROOT / "scripts" / "site"
ASSETS_DIR = SITE_DIR / "assets"
DIST = Path(os.environ.get("DIST_DIR", ROOT / "dist")).resolve()
UPSTREAM_BASE = "https://akhenakh.github.io/freebsd-commented"
UPSTREAM_HOME = UPSTREAM_BASE + "/"
TRACE_LOG = SITE_DIR / "boot-trace.log"
TRACE_JSON = SITE_DIR / "boot-trace.json"

ROOT_FILES = ["build.sh", "run.sh", "CMakeLists.txt", "Taskfile.yml"]
TOP_DIRS = ["src", "boards"]
FREEDBSD_SUBDIRS = [
    "freebsd/sys/arm/rp2350",
    "freebsd/userland",
    "freebsd/include",
    "freebsd/patches",
]
FREEDBSD_TOP_SCRIPTS = [
    "freebsd/build.sh",
    "freebsd/build_ethernet.sh",
    "freebsd/build_final.sh",
    "freebsd/build_plusw.sh",
    "freebsd/build_ssh.sh",
    "freebsd/merge_image.py",
    "freebsd/pico_netraw_config.sh",
    "freebsd/run.sh",
    "freebsd/run_ethernet.sh",
    "freebsd/run_final.sh",
    "freebsd/run_loopback.sh",
    "freebsd/run_plusw.sh",
    "freebsd/run_ssh.sh",
    "freebsd/test.sh",
    "freebsd/test_ethernet.sh",
    "freebsd/test_final.sh",
    "freebsd/test_loopback.sh",
    "freebsd/test_plusw.sh",
    "freebsd/test_ssh.sh",
]
SCRIPT_FILES = [
    "scripts/build_site.py",
    "scripts/build_uf2.sh",
    "scripts/build_wasm_dist.sh",
    "scripts/fetch_freebsd.sh",
    "scripts/provision_keys.py",
    "scripts/rp2350sim-pico2bsd.patch",
    "scripts/test_freebsd_final.py",
    "scripts/test_freebsd_flash.py",
    "scripts/test_freebsd_ssh.py",
]

# Related upstream FreeBSD files for the port layer. All paths were checked
# against the published freebsd-commented source browser.
UPSTREAM_RELATED = {
    "freebsd/sys/arm/rp2350/start.S": [
        "sys/arm/arm/locore.S",
        "sys/kern/init_main.c",
    ],
    "freebsd/sys/arm/rp2350/context.S": [
        "sys/kern/kern_context.c",
        "sys/kern/subr_sleepqueue.c",
    ],
    "freebsd/sys/arm/rp2350/machdep.c": [
        "sys/kern/init_main.c",
        "sys/kern/subr_prf.c",
        "sys/kern/subr_sbuf.c",
        "sys/kern/subr_msgbuf.c",
        "sys/sys/copyright.h",
    ],
    "freebsd/sys/arm/rp2350/sched.c": [
        "sys/kern/sched_ule.c",
        "sys/kern/sched_shim.c",
        "sys/kern/kern_mutex.c",
        "sys/kern/kern_rwlock.c",
        "sys/kern/kern_rmlock.c",
        "sys/kern/kern_sx.c",
        "sys/kern/kern_condvar.c",
        "sys/kern/subr_sleepqueue.c",
        "sys/kern/subr_turnstile.c",
        "sys/kern/kern_timeout.c",
        "sys/kern/subr_lock.c",
        "sys/kern/kern_switch.c",
        "sys/kern/kern_idle.c",
    ],
    "freebsd/sys/arm/rp2350/vfs.c": [
        "sys/kern/subr_uio.c",
        "sys/kern/vnode_if.src",
        "sys/kern/vfs_subr.c",
        "sys/sys/sysent.h",
        "sys/kern/sys_generic.c",
    ],
    "freebsd/sys/arm/rp2350/net.c": [
        "sys/kern/uipc_mbuf.c",
        "sys/kern/uipc_socket.c",
        "sys/kern/uipc_sockbuf.c",
        "sys/kern/uipc_domain.c",
        "sys/netinet/tcp_input.c",
        "sys/netinet/tcp_output.c",
        "sys/netinet/udp_usrreq.c",
        "sys/netinet/in_pcb.c",
    ],
    "freebsd/sys/arm/rp2350/net_stubs.c": [
        "sys/netinet/in.c",
        "sys/netinet/ip_input.c",
        "sys/netinet/ip_output.c",
    ],
    "freebsd/sys/arm/rp2350/ethernet.c": [
        "sys/net/if_ethersubr.c",
        "sys/netinet/if_ether.c",
        "sys/net/if_llatbl.c",
        "sys/net/route.c",
        "sys/net/route/route_ctl.c",
    ],
    "freebsd/sys/arm/rp2350/dhcp.c": [
        "sys/netinet/udp_usrreq.c",
        "sys/netinet/in_pcb.c",
    ],
    "freebsd/sys/arm/rp2350/dns.c": [
        "sys/netinet/udp_usrreq.c",
    ],
    "freebsd/sys/arm/rp2350/shell.c": [
        "sys/kern/kern_descrip.c",
        "sys/kern/sys_generic.c",
    ],
    "freebsd/sys/arm/rp2350/console_shell.c": [
        "sys/kern/kern_cons.c",
    ],
    "freebsd/sys/arm/rp2350/usb_cdc.c": [
        "sys/dev/usb/usb_device.c",
    ],
    "freebsd/sys/arm/rp2350/sshd.c": [
        "sys/kern/uipc_socket.c",
        "sys/netinet/tcp_input.c",
    ],
    "freebsd/sys/arm/rp2350/trng.c": [
        "sys/dev/random/random_harvestq.c",
    ],
    "freebsd/sys/arm/rp2350/kernel_stubs.c": [
        "sys/kern/subr_prf.c",
        "sys/kern/kern_malloc.c",
    ],
    "freebsd/sys/arm/rp2350/vm_stubs.c": [
        "sys/vm/vm_phys.c",
        "sys/vm/vm_page.c",
        "sys/vm/uma_core.c",
        "sys/vm/vm_domainset.c",
        "sys/vm/vm_radix.c",
        "sys/kern/kern_malloc.c",
    ],
    "freebsd/sys/arm/rp2350/include/pcpu.h": ["sys/arm/include/pcpu.h"],
    "freebsd/sys/arm/rp2350/include/atomic.h": ["sys/arm/include/atomic.h"],
    "freebsd/sys/arm/rp2350/include/vmparam.h": ["sys/arm/include/vmparam.h"],
    "freebsd/sys/arm/rp2350/include/sf_buf.h": ["sys/sys/sf_buf.h"],
    "freebsd/userland/user.c": [
        "sys/kern/kern_fork.c",
        "sys/kern/kern_exec.c",
        "sys/kern/kern_exit.c",
        "sys/kern/kern_sig.c",
        "sys/kern/sys_generic.c",
    ],
    "freebsd/userland/user_syscall.S": [
        "sys/kern/syscalls.master",
        "sys/sys/sysent.h",
    ],
    "freebsd/userland/hello.S": [
        "sys/kern/kern_exec.c",
    ],
    "freebsd/build.sh": [
        "sys/kern/vnode_if.src",
        "sys/kern/sched_shim.c",
    ],
    "freebsd/patches/0001-rp2350-init-main-no-proc0.patch": [
        "sys/kern/init_main.c",
    ],
    "freebsd/patches/0002-rp2350-sched-shim-no-ifunc.patch": [
        "sys/kern/sched_shim.c",
    ],
    "freebsd/include/opt/opt_inet.h": ["sys/conf/options"],
}

UPSTREAM_HIGHLIGHTS = [
    "sys/kern/init_main.c",
    "sys/kern/subr_prf.c",
    "sys/kern/subr_sbuf.c",
    "sys/kern/subr_msgbuf.c",
    "sys/kern/sched_ule.c",
    "sys/kern/sched_shim.c",
    "sys/kern/kern_mutex.c",
    "sys/kern/kern_rwlock.c",
    "sys/kern/kern_rmlock.c",
    "sys/kern/kern_sx.c",
    "sys/kern/kern_condvar.c",
    "sys/kern/subr_sleepqueue.c",
    "sys/kern/subr_turnstile.c",
    "sys/kern/kern_timeout.c",
    "sys/kern/subr_uio.c",
    "sys/kern/kern_malloc.c",
    "sys/kern/uipc_mbuf.c",
    "sys/kern/uipc_socket.c",
    "sys/kern/uipc_sockbuf.c",
    "sys/vm/uma_core.c",
    "sys/vm/vm_phys.c",
    "sys/vm/vm_page.c",
    "sys/vm/vm_domainset.c",
    "sys/vm/vm_radix.c",
    "sys/net/if_llatbl.c",
    "sys/net/if_ethersubr.c",
    "sys/net/radix.c",
    "sys/net/route.c",
    "sys/net/route/route_ctl.c",
    "sys/netinet/if_ether.c",
    "sys/netinet/in_fib.c",
    "sys/netinet/ip_input.c",
    "sys/netinet/ip_output.c",
    "sys/netinet/tcp_input.c",
    "sys/netinet/tcp_output.c",
    "sys/netinet/tcp_timer.c",
    "sys/netinet/tcp_usrreq.c",
    "sys/netinet/udp_usrreq.c",
    "sys/crypto/siphash/siphash.c",
]

CATEGORY_LABELS = {
    "Core 1 bridge": "core-1 bridge",
    "Board definition": "board",
    "Port glue": "port glue",
    "Userland": "userland",
    "Port header": "port header",
    "Generated config": "opt header",
    "Upstream patch": "upstream patch",
    "Build & test": "build/test",
    "Tooling": "tooling",
    "Build & tooling": "build/tooling",
}

GROUP_ORDER = [
    "src",
    "boards",
    "freebsd/sys/arm/rp2350",
    "freebsd/userland",
    "freebsd/include",
    "freebsd/include/mbedtls-compat",
    "freebsd/include/opt",
    "freebsd/patches",
    "freebsd",
    "scripts",
    "root",
]


def human_bytes(n: int) -> str:
    units = ["B", "KiB", "MiB", "GiB"]
    v = float(n)
    i = 0
    while v >= 1024 and i < len(units) - 1:
        v /= 1024
        i += 1
    if i == 0:
        return f"{int(v)} B"
    return f"{v:.1f} {units[i]}"


def esc(s: str) -> str:
    return html.escape(s, quote=True)


def url_path(p: str) -> str:
    return "/".join(urllib.parse.quote(part, safe="") for part in p.split("/"))


def upstream_file_url(path: str, line: int = 0) -> str:
    u = f"{UPSTREAM_BASE}/file/{url_path(path)}.html"
    if line:
        u += f"#L{line}"
    return u


def local_file_rel(path: str) -> str:
    return f"file/{url_path(path)}.html"


def local_dir_rel(path: str) -> str:
    return f"file/{url_path(path)}/index.html"


def root_prefix(rel_out: str) -> str:
    depth = len(Path(rel_out).parts) - 1
    return "../" * depth


def write_text(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")


def collect_files() -> list[str]:
    paths: list[str] = []

    def add_file(rel: str) -> None:
        p = ROOT / rel
        if p.is_file():
            paths.append(rel)

    def add_tree(rel: str) -> None:
        base = ROOT / rel
        if not base.is_dir():
            return
        for p in sorted(base.rglob("*")):
            if not p.is_file():
                continue
            parts = p.relative_to(ROOT).parts
            if any(x in ("__pycache__", ".git") for x in parts):
                continue
            if p.suffix == ".pyc":
                continue
            paths.append(p.relative_to(ROOT).as_posix())

    for f in ROOT_FILES:
        add_file(f)
    for d in TOP_DIRS:
        add_tree(d)
    for d in FREEDBSD_SUBDIRS:
        add_tree(d)
    for f in FREEDBSD_TOP_SCRIPTS + SCRIPT_FILES:
        add_file(f)
    # Deduplicate while preserving sorted order.
    seen = set()
    out = []
    for p in paths:
        if p not in seen:
            seen.add(p)
            out.append(p)
    return sorted(out)


def category_for(path: str) -> str:
    if path.startswith("src/"):
        return "Core 1 bridge"
    if path.startswith("boards/"):
        return "Board definition"
    if path.startswith("freebsd/sys/arm/rp2350/"):
        return "Port glue"
    if path.startswith("freebsd/userland/"):
        return "Userland"
    if path.startswith("freebsd/patches/"):
        return "Upstream patch"
    if path.startswith("freebsd/include/opt/"):
        return "Generated config"
    if path.startswith("freebsd/include/"):
        return "Port header"
    if path.startswith("freebsd/"):
        return "Build & test"
    if path in ROOT_FILES:
        return "Build & tooling"
    if path.startswith("scripts/"):
        return "Tooling"
    return "Port glue"


def group_for(path: str) -> str:
    parent = str(Path(path).parent)
    return "root" if parent == "." else parent


def group_sort_key(g: str) -> tuple[int, str]:
    try:
        return (GROUP_ORDER.index(g), g)
    except ValueError:
        return (len(GROUP_ORDER), g)


def lang_for(path: str) -> str:
    p = Path(path)
    name = p.name
    ext = p.suffix
    if ext in (".c",):
        return "C"
    if ext in (".h",):
        return "C header"
    if ext == ".S":
        return "Assembly"
    if ext == ".ld":
        return "Linker script"
    if ext == ".patch":
        return "Diff"
    if ext in (".sh",):
        return "Shell"
    if ext == ".py":
        return "Python"
    if ext in (".yml", ".yaml"):
        return "YAML"
    if ext == ".json":
        return "JSON"
    if name == "CMakeLists.txt":
        return "CMake"
    if ext == ".txt":
        return "Text"
    return "Text"


def lexer_for(path: str, source: str):
    p = Path(path)
    name = p.name
    ext = p.suffix
    if ext == ".c":
        return CLexer()
    if ext == ".h":
        return CLexer()
    if ext == ".S":
        return GasLexer()
    if ext == ".patch":
        return DiffLexer()
    if ext == ".sh":
        return BashLexer()
    if ext == ".py":
        return PythonLexer()
    if ext in (".yml", ".yaml"):
        return YamlLexer()
    if ext == ".json":
        return JsonLexer()
    if name == "CMakeLists.txt":
        return CMakeLexer()
    return TextLexer()


def token_class(ttype) -> str:
    t = ttype
    while t is not None:
        if t in STANDARD_TYPES:
            cls = STANDARD_TYPES[t]
            if cls == "text":
                return ""
            return cls
        t = t.parent
    return ""


def highlight_lines(source: str, path: str) -> list[str]:
    """Return one highlighted HTML fragment per source line."""
    lexer = lexer_for(path, source)
    lines: list[list[tuple[str, str]]] = [[]]
    try:
        tokens = lex(source, lexer)
        for ttype, value in tokens:
            cls = token_class(ttype)
            chunks = value.split("\n")
            for i, chunk in enumerate(chunks):
                if i > 0:
                    lines.append([])
                if chunk:
                    lines[-1].append((cls, chunk))
    except Exception:
        lines = [[("", line)] for line in source.splitlines()]
    expected = len(source.splitlines())
    while len(lines) > expected and lines and not lines[-1]:
        lines.pop()
    if len(lines) < expected:
        lines.extend([[] for _ in range(expected - len(lines))])
    out = []
    for num, parts in enumerate(lines, 1):
        inner = ""
        for cls, text in parts:
            t = html.escape(text)
            if cls:
                inner += f'<span class="{cls}">{t}</span>'
            else:
                inner += t
        out.append(
            f'<span class="sl" id="L{num}"><a class="line-link" href="#L{num}" '
            f'aria-label="Link to line {num}" title="Link to line {num}">{num}</a>{inner}</span>'
        )
    return out


def base_common(root: str, title: str, active: str) -> dict:
    return {"root": root, "title": title, "active": active}


def render_page(root: str, title: str, active: str, body: str, description: str) -> str:
    nav_items = [
        ("home", root + "index.html", "Home", False),
        ("bootseq", root + "boot-sequence.html", "Boot Sequence", False),
        ("files", root + "files.html", "Source Files", False),
        ("demo", root + "demo/index.html", "Web Demo", False),
        ("upstream", UPSTREAM_HOME, "Upstream FreeBSD ↗", True),
        ("help", root + "help.html", "Help", False),
    ]
    nav = "\n".join(
        f'      <a class="{"active" if key == active else ""}" href="{href}"'
        + (' target="_blank" rel="noopener"' if ext else "")
        + f">{label}</a>"
        for key, href, label, ext in nav_items
    )
    return f"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>{esc(title)} · Pico2BSD (FreeBSD 15.2 on RP2350)</title>
<meta name="description" content="{esc(description)}">
<link rel="icon" href="{root}assets/favicon.svg" type="image/svg+xml">
<script>
(function () {{
  try {{
    var saved = localStorage.getItem("theme");
    if (saved !== "light" && saved !== "dark") {{
      saved = window.matchMedia && window.matchMedia("(prefers-color-scheme: light)").matches ? "light" : "dark";
    }}
    document.documentElement.setAttribute("data-theme", saved);
  }} catch (e) {{
    document.documentElement.setAttribute("data-theme", "dark");
  }}
}})();
</script>
<link rel="stylesheet" href="{root}assets/chroma.css">
<link rel="stylesheet" href="{root}assets/chroma-light.css">
<link rel="stylesheet" href="{root}assets/style.css">
<link rel="stylesheet" href="{root}assets/pico2bsd.css">
</head>
<body data-root="{root}" data-search-src="{root}data/search.js">
<a class="skip-link" href="#main">Skip to content</a>
<header class="topbar">
  <div class="topbar-inner">
    <a class="brand" href="{root}index.html">
      <span class="brand-mark">P</span>
      <span class="brand-text">Pico2BSD <small>RP2350 · FreeBSD 15.2</small></span>
    </a>
    <nav class="nav" aria-label="Primary">
{nav}
    </nav>
    <div class="topbar-actions">
      <button class="theme-toggle" id="theme-toggle" type="button" aria-label="Switch to light theme" title="Switch to light theme">
        <svg class="theme-icon theme-icon-sun" viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="4"/><path d="M12 2v2.2M12 19.8V22M4.9 4.9l1.6 1.6M17.5 17.5l1.6 1.6M2 12h2.2M19.8 12H22M4.9 19.1l1.6-1.6M17.5 6.5l1.6-1.6"/></svg>
        <svg class="theme-icon theme-icon-moon" viewBox="0 0 24 24" aria-hidden="true"><path d="M20.5 14.2A8.5 8.5 0 0 1 9.8 3.5 8.5 8.5 0 1 0 20.5 14.2Z"/></svg>
      </button>
      <button class="search-trigger" id="search-open" type="button" aria-label="Search files">
        <svg class="search-glyph" viewBox="0 0 24 24" aria-hidden="true"><circle cx="11" cy="11" r="7"/><path d="M16.5 16.5 21 21"/></svg>
        <span class="search-label">Search files</span>
        <kbd>/</kbd>
      </button>
    </div>
  </div>
</header>
<main id="main">
{body}
</main>
<footer class="footer">
  <div class="footer-inner">
    <span>Pico2BSD · FreeBSD 15.2 RP2350 port source viewer · port-specific and patched code only · unmodified upstream FreeBSD is on <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a></span>
    <span>Generated by <code>scripts/build_site.py</code></span>
  </div>
</footer>
<div class="search-overlay" id="search-overlay" hidden>
  <div class="search-dialog" role="dialog" aria-modal="true" aria-label="Search files">
    <div class="search-input-row">
      <svg class="search-glyph" viewBox="0 0 24 24" aria-hidden="true"><circle cx="11" cy="11" r="7"/><path d="M16.5 16.5 21 21"/></svg>
      <input id="search-input" type="search" placeholder="Jump to a port file…" autocomplete="off" spellcheck="false">
      <kbd>Esc</kbd>
    </div>
    <div class="search-results" id="search-results"></div>
    <div class="search-hint">Use <kbd>↑</kbd> <kbd>↓</kbd> to move, <kbd>Enter</kbd> to open. Files are matched by path.</div>
  </div>
</div>
<script src="{root}assets/app.js" defer></script>
</body>
</html>
"""


def render_help(home: dict) -> str:
    root = home["root"]
    body = f"""
<header class="page-head">
  <div class="eyebrow">Help · Feature guide</div>
  <h1>How this site works</h1>
  <p class="page-lede">A static browser for the Pico2BSD port layer and the RP2350 changes to FreeBSD 15.2, a real captured boot trace, and a WebAssembly rp2350sim demo of the final image.</p>
</header>

<div class="help-layout">
  <nav class="help-toc" aria-label="On this page">
    <strong>On this page</strong>
    <a href="#scope">Scope: port code only</a>
    <a href="#map">Source map</a>
    <a href="#boot">Follow the boot sequence</a>
    <a href="#demo">Web Demo</a>
    <a href="#search">Search, anchors &amp; theme</a>
    <a href="#pipeline">How it is built</a>
  </nav>
  <div class="help-content">
    <section id="scope" class="help-section help-why">
      <h2>Scope: port-specific code only</h2>
      <p>This viewer contains only the code that is new or changed for Pico2BSD: the RP2350 Cortex-M33 port layer, port headers and userland, the two patches applied to upstream FreeBSD 15.2, the core-1 CYW43439 raw bridge, board definitions, and the build/test tooling.</p>
      <p>Unmodified FreeBSD kernel files are <strong>not copied here</strong>. Whenever a port file relates to upstream code, or a boot-trace line comes from upstream FreeBSD, the link opens the annotated upstream browser at <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">akhenakh.github.io/freebsd-commented ↗</a>. The two upstream files touched by <code>freebsd/patches/</code> are linked both from the patch page and from the upstream site.</p>
      <p>This is an experimental / teaching port. It is not a supported FreeBSD architecture and is not suitable for production. Expected limitations are listed in <code>freebsd/README.md</code>.</p>
    </section>

    <section id="map" class="help-section">
      <h2>Source map</h2>
      <ul class="help-list">
        <li><strong>Core 1 bridge</strong> (<code>src/</code>) — Pico SDK CYW43439 Wi-Fi join, raw Ethernet TX/RX bridge and shared-SRAM ring ABI (<code>CYW43_LWIP=0</code>, no lwIP/SSH on core 1).</li>
        <li><strong>Port glue</strong> (<code>freebsd/sys/arm/rp2350/</code>) — <code>start.S</code>/<code>context.S</code>, <code>machdep.c</code>, <code>usb_cdc.c</code>, <code>trng.c</code>, <code>sched.c</code>, <code>vfs.c</code>, <code>net.c</code>, <code>ethernet.c</code>, <code>dhcp.c</code>, <code>dns.c</code>, <code>shell.c</code>, <code>console_shell.c</code>, <code>sshd.c</code>, <code>ssh_auth.c</code>, <code>rp_flash.c</code>, and the stub layers.</li>
        <li><strong>Upstream patches</strong> (<code>freebsd/patches/</code>) — the only two edits made to FreeBSD 15.2 sources: proc0/init guards in <code>sys/kern/init_main.c</code> and direct ULE dispatchers replacing IFUNCs in <code>sys/kern/sched_shim.c</code>.</li>
        <li><strong>Port headers</strong> (<code>freebsd/include/</code>) — no-MMU <code>pcpu.h</code>/<code>atomic.h</code>/<code>vmparam.h</code>/<code>sf_buf.h</code>, generated <code>opt_*.h</code> configuration, mbedTLS compatibility headers and the demo authorized-key fixture.</li>
        <li><strong>Userland</strong> (<code>freebsd/userland/</code>) — flat FreeBSD-ABI Thumb test program, <code>/bin/hello</code> ELF32 payload, syscall stubs and linker script.</li>
        <li><strong>Build &amp; tooling</strong> — <code>build.sh</code>, <code>run.sh</code>, <code>CMakeLists.txt</code>, <code>Taskfile.yml</code>, <code>freebsd/*.sh</code>, <code>merge_image.py</code>, <code>scripts/*</code> including the rp2350sim patch.</li>
      </ul>
    </section>

    <section id="boot" class="help-section">
      <h2>Follow the boot sequence</h2>
      <p><strong>Follow Boot Sequence</strong> is a real console capture of the final <code>build/freebsd.elf</code> image booting on the rp2350sim <code>pico2bsd</code> board. Every line is collapsed by default; click a line to expand its explanation and source references.</p>
      <ul class="help-list">
        <li><strong>Stages</strong> — kernel entry/banner, SYSINIT subsystems, userland VFS tests, loopback/Ethernet/SSH startup, console prompt with concurrent fork tests, and self-test completion.</li>
        <li><strong>Local references</strong> open the port source file at the exact line in this viewer.</li>
        <li><strong>Upstream references</strong> (for example <code>sys/kern/init_main.c</code>, <code>sys/netinet/if_ether.c</code>, <code>sys/netinet/tcp_input.c</code>) open <code>freebsd-commented</code> externally at the matching line.</li>
        <li><strong>Raw capture</strong> — the raw log is downloadable from the boot page. Two serial-buffer artifacts and blank prompt lines were normalized; no boot messages were invented, removed or reordered.</li>
      </ul>
    </section>

    <section id="demo" class="help-section">
      <h2>Web Demo</h2>
      <p>The <a href="{root}demo/index.html">Web Demo</a> tab runs the real rp2350sim Shirei UI compiled to WebAssembly with the final <code>pico2bsd</code> firmware. Everything runs locally in the browser: no host sockets, and the CYW43439 model answers DHCP/ARP/NTP in-page.</p>
      <ol class="help-list">
        <li>Open the <a href="{root}demo/index.html">Web Demo</a> tab (or <a href="{root}demo/index.html?tab=console">open it directly on the Console tab</a>).</li>
        <li>Wait for the boot log to reach the <code>pico2bsd#</code> prompt. Boot output appears in the black Console panel.</li>
        <li>Click the Console panel once so it shows <em>typing · Enter sends CR</em>; then type a command and press Enter.</li>
        <li>Try <code>help</code>, <code>uname -a</code>, <code>ifconfig -a</code>, <code>ls</code>, <code>cat /hello.txt</code>, <code>ps</code>, <code>vmstat</code>, <code>sysctl</code>, <code>dns app.lan</code>, <code>usb</code> or <code>trace</code>.</li>
      </ol>
      <p>Console keystrokes are delivered only to the USB CDC OUT endpoint, which is the console path the firmware uses after enumeration, so characters are not duplicated by UART0. The command engine is the same <code>shell.c</code> used by kernel SSH.</p>
    </section>

    <section id="search" class="help-section">
      <h2>Search, anchors &amp; theme</h2>
      <ul class="help-list">
        <li><strong>Quick search</strong> — press <kbd>/</kbd> or <kbd>Ctrl</kbd>/<kbd>Cmd</kbd>+<kbd>K</kbd>, or click <em>Search files</em>, to jump to a port source file.</li>
        <li><strong>Fuzzy files</strong> — <a href="{root}files.html">Source Files</a> filters by full path, basename, tokens and subsequences; directory groups are collapsible.</li>
        <li><strong>Line anchors</strong> — click a gutter number to copy a <code>#L&lt;n&gt;</code> link; hold <kbd>Shift</kbd> and click another gutter number to select and share a line range.</li>
        <li><strong>Themes</strong> — the moon/sun button switches dark/light theme and stores the choice in <code>localStorage</code>.</li>
      </ul>
    </section>

    <section id="pipeline" class="help-section">
      <h2>How it is built</h2>
      <ul class="help-list">
        <li><code>scripts/build_site.py</code> collects the port-specific file set, highlights source with Pygments using Chroma-compatible token classes, renders pages and writes <code>data/search.js</code>. Static assets (CSS, JS, Iosevka font, Beastie) are vendored under <code>scripts/site/assets/</code> from the same design as <code>freebsd-src-comment</code>.</li>
        <li><code>scripts/build_wasm_dist.sh</code> applies <code>scripts/rp2350sim-pico2bsd.patch</code> to the pinned rp2350sim snapshot and builds the Shirei UI into <code>dist/demo/</code>, preserving the viewer at the site root.</li>
        <li>The GitHub Pages workflow checks out the pinned rp2350sim commit, rebuilds the viewer, rebuilds the WASM demo and deploys <code>dist/</code>.</li>
      </ul>
    </section>
  </div>
</div>
"""
    return render_page(root, "Help", "help", body, "How the Pico2BSD source viewer, boot trace and WASM demo work.")


def render_home(files: list[dict], boot: dict, upstream_highlights: list[str]) -> tuple[str, str]:
    root = ""
    total_lines = sum(f["lines"] for f in files)
    patch_count = sum(1 for f in files if f["path"].startswith("freebsd/patches/"))
    stage_count = len(boot["stages"])
    line_count = len(boot["lines"])
    groups = {group_for(f["path"]) for f in files}

    curated = [
        "freebsd/sys/arm/rp2350/start.S",
        "freebsd/sys/arm/rp2350/machdep.c",
        "freebsd/sys/arm/rp2350/sched.c",
        "freebsd/sys/arm/rp2350/vfs.c",
        "freebsd/sys/arm/rp2350/net.c",
        "freebsd/sys/arm/rp2350/ethernet.c",
        "freebsd/sys/arm/rp2350/sshd.c",
        "freebsd/sys/arm/rp2350/console_shell.c",
    ]
    by_path = {f["path"]: f for f in files}
    cards = []
    curated_titles = {
        "start.S": "Cortex-M33 reset, .data copy and mi_startup() call",
        "machdep.c": "UART0/USB console, panic, dmesg and machine SYSINIT",
        "sched.c": "RP2350 timer, DPCPU, kthreads, SysTick/PendSV and ULE glue",
        "vfs.c": "Ramfs, /dev vnodes, sysent table, MPU/PSP userland and ELF loader",
        "net.c": "Loopback ifnet/netisr around imported mbuf/socket/netinet",
        "ethernet.c": "et0 driver edge over core-1 raw CYW43439 rings and RIB/ARP",
        "sshd.c": "Kernel SSH-2 server with per-device ECDSA host key and shell",
        "console_shell.c": "Interactive /dev/console shell kthread over UART0/USB RX",
    }
    for p in curated:
        f = by_path.get(p)
        if not f:
            continue
        cards.append(
            f"""    <a class="annotated-card interesting-card" href="{local_file_rel(p)}">
      <div class="annotated-card-top">
        <span class="badge annotated">{esc(f["category"])}</span>
        <span class="pill">{esc(f["lang"])}</span>
      </div>
      <strong class="interesting-title">{esc(curated_titles.get(Path(p).name, Path(p).name))}</strong>
      <code class="annotated-path">{esc(p)}</code>
      <div class="annotated-meta">{f["lines"]} lines</div>
    </a>"""
        )

    upstream_chips = "\n".join(
        f'<a class="clang-chip" href="{upstream_file_url(p)}" target="_blank" rel="noopener"><code>{esc(p)}</code> ↗</a>'
        for p in upstream_highlights
    )

    body = f"""
<section class="hero">
  <div class="hero-copy">
    <div class="hero-kicker">FreeBSD 15.2 · RP2350 Cortex-M33 · port-specific source viewer</div>
    <h1>Read the Pico2BSD port</h1>
    <p class="hero-lede">A static source browser for the new and changed code that boots real FreeBSD 15.2 on the Raspberry Pi RP2350 — the Cortex-M33 machine layer, kernel SSH/VFS/networking glue, the core-1 CYW43439 raw bridge and the two upstream patches. Unmodified FreeBSD sources are not duplicated here; every upstream reference links to the annotated <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented</a> browser.</p>
    <div class="hero-stats">
      <div><strong>{len(files)}</strong><span>port files</span></div>
      <div><strong>{total_lines:,}</strong><span>source lines</span></div>
      <div><strong>{patch_count}</strong><span>upstream patches</span></div>
      <div><strong>{line_count}</strong><span>boot trace lines</span></div>
      <div><strong>{stage_count}</strong><span>boot stages</span></div>
    </div>
  </div>
  <div class="hero-art beastie-hover" tabindex="0" role="group" aria-describedby="beastie-tip" aria-label="Beastie, the classic BSD Daemon mascot. Hover or focus for copyright and history.">
    <img class="beastie" src="assets/beastie.png" alt="Beastie, the classic FreeBSD daemon mascot" width="172" height="191">
    <span class="beastie-info" aria-hidden="true">i</span>
    <div class="beastie-tip" id="beastie-tip" role="tooltip">
      <div class="beastie-tip-head">Beastie · the old BSD Daemon</div>
      <p><strong>Why we prefer the old logo.</strong> FreeBSD’s 2005 redesign was meant to be scalable, corporate-friendly and unique to FreeBSD, but this is a source-reading and BSD-history project, not a product brand. We keep John Lasseter’s classic red daemon of 1988 because it is the face generations of Unix and BSD readers grew up with.</p>
      <p><strong>Copyright.</strong> All BSD Daemon artwork is copyright © Marshall Kirk McKusick, except as otherwise specified. Shown here with copyright notice and attribution for a BSD-history/source-browsing project; McKusick controls the image and reproduction in quantity requires his permission. See <a href="https://www.mckusick.com/beastie/" target="_blank" rel="noopener">mckusick.com/beastie ↗</a>.</p>
    </div>
  </div>
</section>

<div class="path-grid">
  <div class="path-card path-card-primary">
    <div class="path-tag">Path 01 · Guided</div>
    <h2><a href="boot-sequence.html">Follow the boot sequence</a></h2>
    <p>A real console capture of the final combined image booting on rp2350sim: kernel entry, FreeBSD SYSINITs, UMA/ramfs/userland tests, loopback TCP, DHCP/ARP/NTP, kernel SSH-2 and the interactive console shell. Click any line to expand its explanation and source references.</p>
    <div class="path-meta">{line_count} console lines <span>·</span> {stage_count} boot stages <span>·</span> local port refs + upstream FreeBSD refs</div>
    <a class="path-cta" href="boot-sequence.html">Open the captured boot trace →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 02 · Reference</div>
    <h2><a href="files.html">Browse the port source files</a></h2>
    <p>Only the code that differs from upstream FreeBSD 15.2: port glue under <code>freebsd/sys/arm/rp2350/</code>, userland and port headers, the two patches, the core-1 raw CYW43439 bridge, board definitions and build/test tooling.</p>
    <div class="path-meta">{len(files)} files across {len(groups)} directory groups</div>
    <a class="path-cta" href="files.html">Open the file browser →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 03 · Live</div>
    <h2><a href="demo/index.html">Run the Web Demo</a></h2>
    <p>The rp2350sim Shirei UI compiled to WebAssembly with this same <code>pico2bsd</code> firmware. Boots FreeBSD 15.2 on core 0 with the raw CYW43439 bridge on core 1, entirely in the browser. Open the Console tab, click the panel and type <code>help</code>, <code>uname -a</code> or <code>ifconfig -a</code>.</p>
    <div class="path-meta">WASM rp2350sim · console shell · no host sockets</div>
    <a class="path-cta" href="demo/index.html">Open the Web Demo →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 04 · External</div>
    <h2><a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Upstream FreeBSD on freebsd-commented ↗</a></h2>
    <p>The unmodified FreeBSD 15.2 kernel sources compiled by this port — <code>init_main.c</code>, <code>sched_ule.c</code>, VM/UMA, locks, VFS interfaces, mbuf/socket/netinet, Ethernet/ARP/route — live in the upstream source browser with line anchors and annotations.</p>
    <div class="path-meta">External link · <code>{UPSTREAM_BASE}</code></div>
    <a class="path-cta" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Open freebsd-commented ↗</a>
  </div>
</div>

<section class="section">
  <div class="section-head">
    <div>
      <div class="eyebrow">Start here · Port highlights</div>
      <h2>Eight key files from the port layer</h2>
    </div>
    <a class="link" href="files.html">Browse all {len(files)} port files →</a>
  </div>
  <div class="annotated-grid interesting-grid">
{chr(10).join(cards)}
  </div>
</section>

<section class="section">
  <div class="section-head">
    <div>
      <div class="eyebrow">External reference · Unmodified upstream FreeBSD 15.2</div>
      <h2>Imported FreeBSD kernel sources</h2>
    </div>
    <a class="link" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Browse the full upstream tree ↗</a>
  </div>
  <p class="page-lede" style="font-size:14px;max-width:960px">The port compiles these real FreeBSD 15.2 files unmodified (except the two files under <code>freebsd/patches/</code>) and links them as upstream references throughout the boot trace and port file pages. They are not mirrored in this repository’s viewer.</p>
  <div class="clang-chips">
    {upstream_chips}
  </div>
</section>

<section class="section how-section">
  <div class="section-head">
    <div><div class="eyebrow">How it is built</div><h2>A static site with no server required</h2></div>
  </div>
  <div class="feature-grid">
    <div class="feature"><h3>Highlighted ahead of time</h3><p>Every port source file is tokenised by Pygments during the build and written with the same Chroma token classes and Iosevka font as the upstream browser. The page only loads HTML, CSS and a small progressive-enhancement script.</p></div>
    <div class="feature"><h3>Honest scope boundary</h3><p>Only port-specific and patched code is rendered locally. Port pages carry chips for the upstream FreeBSD files they wrap, patches link the exact upstream files they modify, and boot-trace lines link upstream sources externally.</p></div>
    <div class="feature"><h3>Real trace, real demo</h3><p>The boot trace is captured from a real rp2350sim console run of the final ELF image. The Web Demo runs the same firmware in the browser through the pinned rp2350sim WASM build and patch.</p></div>
  </div>
</section>
"""
    return render_page("", "Home", "home", body, "Port-specific source viewer and boot trace for Pico2BSD (FreeBSD 15.2 on RP2350)."), body


def render_files(files: list[dict]) -> str:
    root = ""
    groups: dict[str, list[dict]] = {}
    for f in files:
        groups.setdefault(group_for(f["path"]), []).append(f)
    group_html = []
    for g in sorted(groups, key=group_sort_key):
        f_list = sorted(groups[g], key=lambda x: x["path"])
        display = "./" if g == "root" else g + "/"
        if g == "root":
            header_name = "./ (repository root)"
            dir_link = ""
        else:
            header_name = display
            dir_link = f'<a class="dir-path dir-link" href="{local_dir_rel(g)}" title="Open directory listing">{esc(display)}</a>'
        rows = []
        for f in f_list:
            rows.append(
                f"""      <li class="file-row" data-path="{esc(f["path"])}" data-annotated="1">
        <a class="file-name" href="{local_file_rel(f["path"])}">{esc(Path(f["path"]).name)}</a>
        <span class="badge annotated">{esc(f["category"])}</span>
        <span class="file-meta">{f["lines"]} lines · {human_bytes(f["size"])}</span>
      </li>"""
            )
        if g == "root":
            summary_path = f'<span class="dir-path">{esc(header_name)}</span>'
        else:
            summary_path = dir_link
        group_html.append(
            f"""  <details class="dir-group" data-dir="{esc(g)}">
    <summary>
      <span class="dir-chevron" aria-hidden="true">▸</span>
      {summary_path}
      <span class="dir-count">{len(f_list)} {"file" if len(f_list) == 1 else "files"}</span>
    </summary>
    <ul class="file-list">
{chr(10).join(rows)}
    </ul>
  </details>"""
        )
    body = f"""
<header class="page-head">
  <div class="eyebrow">Path 02 · Source reference</div>
  <h1>Source files</h1>
  <p class="page-lede">Port-specific and changed code for Pico2BSD: {len(files)} files across {len(groups)} directory groups. This includes the RP2350 machine layer, port headers/userland, the two upstream patches, the core-1 CYW43439 bridge, board definitions and build/test tooling. Unmodified FreeBSD 15.2 files are linked to <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a> instead of being copied here.</p>
</header>

<div class="filter-bar">
  <div class="filter-input">
    <span aria-hidden="true">⌕</span>
    <input id="file-filter" type="search" placeholder="Fuzzy search port files: vfs, ethernet, sshd, console…" autocomplete="off" spellcheck="false" aria-label="Fuzzy search port source files">
  </div>
  <button class="btn" id="expand-all" type="button">Expand all</button>
  <button class="btn" id="collapse-all" type="button">Collapse all</button>
  <span class="muted" id="filter-count" aria-live="polite"></span>
</div>
<p class="muted page-note" id="file-search-note">Fuzzy search matches all {len(files)} port files by full path, basename or tokens (case-insensitive). Clear the box to browse directory groups; directory paths open their own listing page.</p>

<div class="fuzzy-results" id="fuzzy-results" hidden></div>

<div id="files-browse" data-files-mode="all">
<div class="dir-groups" id="file-groups">
{chr(10).join(group_html)}
</div>
<div class="empty-state" id="no-files-match" hidden>No files match the current filter.</div>
</div>
"""
    return render_page(root, "Source files", "files", body, "Browse the port-specific and patched source files of Pico2BSD.")


def render_dir_pages(files: list[dict]) -> dict[str, str]:
    # Build directory tree with counts.
    dirs: dict[str, dict] = {}

    def ensure(d: str) -> dict:
        if d in dirs:
            return dirs[d]
        entry = {"dirs": set(), "files": []}
        dirs[d] = entry
        if d:
            parent = str(Path(d).parent)
            parent = "" if parent == "." else parent
            ensure(parent)["dirs"].add(d)
        return entry

    for f in files:
        parent = str(Path(f["path"]).parent)
        parent = "" if parent == "." else parent
        # Create all ancestors, but root is not rendered as a dir page.
        if parent:
            ensure(parent)["files"].append(f)

    def counts(d: str) -> tuple[int, int]:
        entry = dirs[d]
        fc = len(entry["files"])
        dc = len(entry["dirs"])
        for child in entry["dirs"]:
            cf, cd = counts(child)
            fc += cf
            dc += cd
        return fc, dc

    out: dict[str, str] = {}
    for d, entry in dirs.items():
        if not d:
            continue
        rel = f"file/{d}/index.html"
        root = root_prefix(rel)
        parts = d.split("/")
        crumbs = [("Home", root + "index.html", False), ("Source Files", root + "files.html", False)]
        for i, seg in enumerate(parts):
            pd = "/".join(parts[: i + 1])
            cur = i == len(parts) - 1
            crumbs.append((seg, "" if cur else root + local_dir_rel(pd), cur))
        crumb_html = '<span class="sep">/</span>'.join(
            f'<span>{esc(label)}</span>' if cur else f'<a href="{href}">{esc(label)}</a>'
            for label, href, cur in crumbs
        )
        parent = str(Path(d).parent)
        parent = "" if parent == "." else parent
        parent_html = ""
        if parent:
            parent_html = f'<p class="dir-parent-wrap"><a class="dir-entry dir-parent-link" href="{root}{local_dir_rel(parent)}">↑ Parent directory {esc(parent)}/</a></p>'
        dir_items = []
        for child in sorted(entry["dirs"]):
            cf, cd = counts(child)
            dir_items.append(
                f"""    <li>
      <a class="dir-entry" href="{root}{local_dir_rel(child)}">
        <span class="dir-entry-icon" aria-hidden="true">▸</span>
        <span class="dir-entry-name">{esc(Path(child).name)}/</span>
        <span class="dir-entry-meta">{cf} file{"s" if cf != 1 else ""}{f" · {cd} subdir" if cd else ""}</span>
      </a>
    </li>"""
            )
        file_items = []
        for f in sorted(entry["files"], key=lambda x: x["path"]):
            file_items.append(
                f"""    <li>
      <a class="dir-entry dir-file-entry" href="{root}{local_file_rel(f["path"])}">
        <span class="dir-entry-name">{esc(Path(f["path"]).name)}</span>
        <span class="badge annotated">{esc(f["category"])}</span>
        <span class="dir-entry-meta">{f["lines"]} lines · {human_bytes(f["size"])}</span>
      </a>
    </li>"""
            )
        listing = ""
        if dir_items:
            listing += '<h2 class="dir-listing-title">Subdirectories</h2>\n<ul class="dir-list">\n' + "\n".join(dir_items) + "\n</ul>\n"
        if file_items:
            listing += '<h2 class="dir-listing-title">Files</h2>\n<ul class="dir-list">\n' + "\n".join(file_items) + "\n</ul>\n"
        if not listing:
            listing = '<p class="empty-state">This directory is empty.</p>'
        fc, dc = counts(d)
        body = f"""
<nav class="breadcrumbs" aria-label="Breadcrumb">
  {crumb_html}
</nav>
<header class="page-head">
  <div class="eyebrow">Path 02 · Source directory</div>
  <h1>{esc(d)}/</h1>
  <p class="page-lede">{fc} file{"s" if fc != 1 else ""} and {dc} subdirector{"ies" if dc != 1 else "y"} in this directory.</p>
</header>
{parent_html}
<section class="dir-listing">
{listing}
</section>
"""
        out[rel] = render_page(root, d + "/", "files", body, f"Port source directory {d}/ in Pico2BSD.")
    return out


def render_file_pages(files: list[dict]) -> dict[str, str]:
    out: dict[str, str] = {}
    for f in files:
        p = f["path"]
        rel = local_file_rel(p)
        root = root_prefix(rel)
        parts = p.split("/")
        crumbs = [("Home", root + "index.html", False), ("Source Files", root + "files.html", False)]
        for i, seg in enumerate(parts):
            cur = i == len(parts) - 1
            if cur:
                crumbs.append((seg, "", True))
            else:
                d = "/".join(parts[: i + 1])
                crumbs.append((seg, root + local_dir_rel(d), False))
        crumb_html = '<span class="sep">/</span>'.join(
            f'<span>{esc(label)}</span>' if cur else f'<a href="{href}">{esc(label)}</a>'
            for label, href, cur in crumbs
        )
        upstream_refs: list[str] = []
        if p.startswith("freebsd/patches/") and p.endswith(".patch"):
            for line in f["text"].splitlines():
                if line.startswith("+++ b/"):
                    up = line[len("+++ b/"):].strip()
                    if up and up not in upstream_refs:
                        upstream_refs.append(up)
        if p in UPSTREAM_RELATED:
            for up in UPSTREAM_RELATED[p]:
                if up not in upstream_refs:
                    upstream_refs.append(up)
        if upstream_refs:
            chips = "\n".join(
                f'<a class="clang-chip" href="{upstream_file_url(u)}" target="_blank" rel="noopener"><code>{esc(u)}</code> ↗</a>'
                for u in upstream_refs
            )
            upstream_html = f"""
<div class="boot-callout">
  <div class="eyebrow">Upstream FreeBSD reference · external</div>
  <strong>Related unmodified FreeBSD 15.2 sources</strong>
  <p>These upstream files live in the annotated <code>freebsd-commented</code> source browser, not in this port-only viewer.</p>
  <div class="clang-chips">
    {chips}
  </div>
  <div style="margin-top:10px"><a class="link" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Browse all upstream FreeBSD sources ↗</a></div>
</div>
"""
        else:
            upstream_html = f"""
<div class="boot-callout">
  <div class="eyebrow">Scope · upstream FreeBSD is external</div>
  <p>This is port-specific or changed code. Unmodified FreeBSD 15.2 sources compiled by this port are not mirrored here; browse them in the annotated upstream source browser.</p>
  <div style="margin-top:6px"><a class="link" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Open freebsd-commented ↗</a></div>
</div>
"""
        lines_html = "".join(highlight_lines(f["text"], p))
        patch_note = ""
        if p.endswith(".patch"):
            patch_note = '<p class="muted page-note">This diff is applied to the external FreeBSD 15.2 source tree by <code>freebsd/build.sh</code>. The upstream files are never edited in place in this repository.</p>'
        body = f"""
<nav class="breadcrumbs" aria-label="Breadcrumb">
  {crumb_html}
</nav>
<header class="file-head">
  <div>
    <h1 class="file-title">{esc(Path(p).name)}</h1>
    <div class="file-path"><code>{esc(p)}</code></div>
  </div>
  <div class="file-stats">
    <span class="badge annotated">{esc(f["category"])}</span>
    <span class="pill">{esc(f["lang"])}</span>
    <span class="pill">{f["lines"]:,} lines</span>
    <span class="pill">{human_bytes(f["size"])}</span>
  </div>
</header>
{upstream_html}
{patch_note}
<div class="code-panel code-panel-single" id="view-source" data-view="source">
<pre class="chroma code-block"><code>{lines_html}</code></pre>
</div>
<p class="muted page-note">Port-specific/changed code only · unmodified upstream FreeBSD 15.2 sources are linked externally to <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a>.</p>
"""
        out[rel] = render_page(root, Path(p).name, "", body, f"{p} — port-specific source file in the Pico2BSD viewer.")
    return out


def render_boot_page(boot: dict, port_paths: set[str]) -> tuple[str, dict]:
    root = ""
    stages = boot["stages"]
    lines = boot["lines"]
    annotations = boot["annotations"]
    ref_count = 0
    ref_files = set()
    clickable = 0

    def render_ref(ref: dict, from_rel: str) -> str:
        nonlocal clickable
        path = ref["path"]
        line = int(ref.get("line", 0))
        label = ref["label"]
        if path in port_paths:
            href = root_prefix(from_rel) + local_file_rel(path)
            if line:
                href += f"#L{line}"
            title = f"{path}:{line} (port source in this viewer)"
            extra = ""
            cls = "trace-ref"
            external = False
        else:
            href = upstream_file_url(path, line)
            title = f"{path}:{line} (upstream FreeBSD source, external)"
            extra = " ↗"
            cls = "trace-ref trace-ref-upstream"
            external = True
        ref_count_inc = 1
        return (
            f'<a class="{cls}" href="{href}" title="{esc(title)}"'
            + (' target="_blank" rel="noopener"' if external else "")
            + f'><span class="trace-ref-fn">{esc(label)}</span><code class="trace-ref-path">{esc(path)}:{line}{extra}</code></a>'
        )

    stage_html = []
    for si, stage in enumerate(stages, 1):
        line_items = []
        for n in range(stage["start"], stage["end"] + 1):
            text = lines[n - 1]
            ann = annotations.get(str(n), {})
            note = ann.get("note", "")
            refs = ann.get("refs", [])
            ref_html = []
            for ref in refs:
                ref_count += 1
                ref_files.add(ref["path"])
                if ref["path"] in port_paths or not ref["path"].startswith("sys/"):
                    clickable += 1
                ref_html.append(render_ref(ref, "boot-sequence.html"))
            refs_block = ""
            if ref_html:
                refs_block = '<div class="trace-refs">\n            ' + "\n            ".join(ref_html) + "\n          </div>"
            note_block = f'<p class="trace-note">{esc(note)}</p>' if note else ""
            line_items.append(
                f"""    <li class="trace-line" id="trace-L{n}">
      <details class="trace-line-details">
        <summary class="trace-line-summary" title="Click to show details for log line {n}">
          <span class="trace-line-no">#{n}</span>
          <code class="trace-text">{esc(text)}</code>
          <span class="trace-line-toggle" aria-hidden="true">▸</span>
        </summary>
        <div class="trace-detail">
          {note_block}
          {refs_block}
        </div>
      </details>
    </li>"""
            )
        stage_html.append(
            f"""<section class="trace-stage trace-stage-{esc(stage["id"])}" id="stage-{esc(stage["id"])}">
  <div class="trace-stage-head">
    <div class="trace-stage-num">{si}</div>
    <div>
      <div class="eyebrow">{esc(stage["label"])} · lines {stage["start"]}–{stage["end"]}</div>
      <h2>{esc(stage["title"])}</h2>
      <p>{esc(stage["summary"])}</p>
    </div>
  </div>
  <ol class="trace-lines">
{chr(10).join(line_items)}
  </ol>
</section>"""
        )

    stage_nav = "\n".join(
        f'  <a class="trace-stage-chip trace-stage-chip-{esc(st["id"])}" href="#stage-{esc(st["id"])}"><span class="trace-stage-chip-num">{i}</span><span>{esc(st["label"])}</span></a>'
        for i, st in enumerate(stages, 1)
    )
    line_count = len(lines)
    stage_count = len(stages)
    body = f"""
<div class="trace-console-page">
<header class="page-head trace-head">
  <div class="eyebrow">Path 01 · Captured boot trace · {esc(boot["arch"])} · console</div>
  <h1>Follow the boot sequence</h1>
  <p class="page-lede">A real console boot of the final combined Pico2BSD image (FreeBSD {esc(boot["version"])} on core 0 + raw CYW43439 Ethernet bridge on core 1) in rp2350sim, presented like the console itself. Every line is collapsed by default; click a line to reveal its explanation and the port or upstream FreeBSD sources that produce it.</p>
  <div class="page-meta">
    <span class="pill">{line_count} console lines</span>
    <span class="pill">{ref_count} code references</span>
    <span class="pill">{stage_count} boot stages</span>
    <span class="pill">{esc(boot["arch"])} · FreeBSD {esc(boot["version"])}</span>
  </div>
</header>

<section class="trace-metadata" aria-label="Capture details">
  <div class="trace-meta-grid">
    <div><span class="trace-meta-label">Capture date</span><strong>{esc(boot["captured"])}</strong></div>
    <div><span class="trace-meta-label">Kernel</span><code>{esc(boot["machine"])}</code></div>
    <div><span class="trace-meta-label">Image</span><code>{esc(boot["image"])}</code></div>
    <div><span class="trace-meta-label">Simulator / board</span><span>{esc(boot["firmware"])}</span></div>
    <div><span class="trace-meta-label">Reference files</span><strong>{len(ref_files)}</strong> <span class="muted">(port refs open locally; upstream refs open externally)</span></div>
    <div><span class="trace-meta-label">Raw console log</span><a class="link" href="assets/boot-trace-rp2350.log">Download captured log</a></div>
  </div>
  <details class="trace-command">
    <summary>rp2350sim invocation used for the capture</summary>
    <pre><code>{esc(boot["command"])}</code></pre>
  </details>
</section>

<nav class="trace-stage-nav" aria-label="Boot trace stages">
{stage_nav}
</nav>

{chr(10).join(stage_html)}

<footer class="trace-footnote">
  <p><strong>How to read this:</strong> this is the real console output of the final image captured from the simulator run above. Only two serial-buffer artifacts (a duplicated prefix on line 1 and a NUL byte before line 29) and blank lines around the console prompt were normalized; no boot messages were added, removed or reordered. Port references open this viewer at the exact line; unmodified FreeBSD references open <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a> externally. The Web Demo runs the same firmware interactively.</p>
</footer>
</div>
"""
    data = {
        "ref_count": ref_count,
        "line_count": line_count,
        "stage_count": stage_count,
        "unique_ref_files": len(ref_files),
    }
    return render_page("", "Follow the boot sequence", "bootseq", body, "Captured rp2350sim console boot trace of Pico2BSD, line by line with source references."), data


def main() -> int:
    DIST.mkdir(parents=True, exist_ok=True)
    # Rebuild only viewer-owned trees; keep dist/demo and dist/firmware.
    for sub in ("file", "data"):
        target = DIST / sub
        if target.exists():
            shutil.rmtree(target)
    assets_target = DIST / "assets"
    if assets_target.exists():
        shutil.rmtree(assets_target)
    assets_target.mkdir(parents=True, exist_ok=True)
    for asset in sorted(ASSETS_DIR.iterdir()):
        if asset.is_file():
            shutil.copy2(asset, assets_target / asset.name)
    (DIST / ".nojekyll").write_text("", encoding="utf-8")

    # Load boot trace.
    log_text = TRACE_LOG.read_text(encoding="utf-8")
    boot = json.loads(TRACE_JSON.read_text(encoding="utf-8"))
    boot["lines"] = log_text.splitlines()

    # Collect port files.
    paths = collect_files()
    files: list[dict] = []
    for p in paths:
        fp = ROOT / p
        text = fp.read_text(encoding="utf-8", errors="replace")
        size = fp.stat().st_size
        files.append(
            {
                "path": p,
                "text": text,
                "size": size,
                "lines": len(text.splitlines()),
                "lang": lang_for(p),
                "category": category_for(p),
            }
        )
    port_paths = {f["path"] for f in files}

    # Search index: [path, 1, lines, bytes]. Flag 1 marks these port files.
    search_index = {
        "files": [[f["path"], 1, f["lines"], f["size"]] for f in files],
        "symbols": [],
    }
    write_text(
        DIST / "data" / "search.js",
        "window.SEARCH_INDEX = " + json.dumps(search_index, separators=(",", ":")) + ";\n",
    )

    # Copy raw boot log for download.
    write_text(DIST / "assets" / "boot-trace-rp2350.log", log_text)

    # Render pages.
    home_html, _ = render_home(files, boot, UPSTREAM_HIGHLIGHTS)
    write_text(DIST / "index.html", home_html)
    write_text(DIST / "files.html", render_files(files))
    write_text(DIST / "help.html", render_help(base_common("", "Help", "help")))

    for rel, html_text in render_dir_pages(files).items():
        write_text(DIST / rel, html_text)
    for rel, html_text in render_file_pages(files).items():
        write_text(DIST / rel, html_text)

    boot_html, boot_stats = render_boot_page(boot, port_paths)
    write_text(DIST / "boot-sequence.html", boot_html)

    print(
        f"site: {len(files)} port files, {sum(f['lines'] for f in files)} lines, "
        f"{boot_stats['line_count']} boot lines, {boot_stats['ref_count']} refs"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
