#!/usr/bin/env python3
"""Generate the Pico2BSD GitHub Pages source viewer into dist/.

Renders port-specific/changed code plus the mirrored imported FreeBSD 15.2
kernel sources under sys/; other unmodified upstream FreeBSD sources are
linked to https://akhenakh.github.io/freebsd-commented/.
The WASM demo under dist/demo/ and firmware under dist/firmware/ are managed
by scripts/build_wasm_dist.sh and are left untouched by this script.
"""
from __future__ import annotations

import bisect
import difflib
import html
import json
import os
import re
import shutil
import sys
import urllib.parse
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from code_symbols import CodeIndex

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
ANNOTATIONS_DIR = ROOT / "annotations"
DIST = Path(os.environ.get("DIST_DIR", ROOT / "dist")).resolve()
ANNOTATION_VERSION_PREF = "Qwen4-35B-A3B"
PAGE_LINES = 400
UPSTREAM_BASE = "https://akhenakh.github.io/freebsd-commented"
UPSTREAM_HOME = UPSTREAM_BASE + "/"
TRACE_LOG = SITE_DIR / "boot-trace.log"
TRACE_JSON = SITE_DIR / "boot-trace.json"
BOOT_GUIDE_MD = SITE_DIR / "boot-guide.md"
BOOT_SEQUENCE_JSON = SITE_DIR / "boot-sequence.json"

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
    "scripts/code_symbols.py",
    "scripts/annotate_pico2bsd.sh",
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
UPSTREAM_MIRRORED = set(UPSTREAM_HIGHLIGHTS)

CATEGORY_LABELS = {
    "Core 1 bridge": "core-1 bridge",
    "Board definition": "board",
    "Port glue": "port glue",
    "Userland": "userland",
    "Port header": "port header",
    "Generated config": "opt header",
    "Upstream patch": "upstream patch",
    "Upstream FreeBSD": "upstream mirror",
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


def local_page_rel(path: str, page: int) -> str:
    if page <= 1:
        return local_file_rel(path)
    return f"file/{url_path(path)}.p{page}.html"


def file_page_for_line(line_count: int, line: int) -> int:
    if line_count <= PAGE_LINES or line <= 0:
        return 1
    return max(1, (line - 1) // PAGE_LINES + 1)


def page_file_name(path: str, page: int) -> str:
    base = urllib.parse.quote(Path(path).name, safe="")
    return f"{base}.html" if page <= 1 else f"{base}.p{page}.html"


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
    # Mirrored unmodified upstream FreeBSD 15.2 files (canonical paths).
    for f in UPSTREAM_HIGHLIGHTS:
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
    if path in UPSTREAM_MIRRORED:
        return "Upstream FreeBSD"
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
    if g == "sys" or g.startswith("sys/"):
        return (len(GROUP_ORDER) + 1, g)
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


def highlight_line_fragments(
    source: str, path: str, decorations: dict[int, object] | None = None
) -> list[str]:
    """Return highlighted inner HTML for each source line."""
    lexer = lexer_for(path, source)
    lines: list[list[tuple[int, str, str]]] = [[]]
    line_starts = [0]
    for m in re.finditer("\n", source):
        line_starts.append(m.end())
    deco_by_line: dict[int, list[object]] = {}
    if decorations:
        for off, deco in decorations.items():
            li = bisect.bisect_right(line_starts, off) - 1
            deco_by_line.setdefault(li, []).append(deco)
        for dl in deco_by_line.values():
            dl.sort(key=lambda d: d.start)
    offset = 0
    try:
        tokens = lex(source, lexer)
        for ttype, value in tokens:
            cls = token_class(ttype)
            chunks = value.split("\n")
            for i, chunk in enumerate(chunks):
                if i > 0:
                    lines.append([])
                    offset += 1
                if chunk:
                    lines[-1].append((offset, cls, chunk))
                    offset += len(chunk)
    except Exception:
        lines = []
        for ln in source.splitlines(keepends=False):
            start = line_starts[len(lines)]
            lines.append([(start, "", ln)] if ln else [])
        if not lines:
            lines = [[]]
    expected = len(source.splitlines())
    while len(lines) > expected and lines and not lines[-1]:
        lines.pop()
    if len(lines) < expected:
        lines.extend([[] for _ in range(expected - len(lines))])

    out = []
    for li, parts in enumerate(lines):
        line_decos = deco_by_line.get(li, [])
        inner = ""
        for abs_start, cls, text in parts:
            rel_decos = [
                d for d in line_decos
                if abs_start <= d.start and d.end <= abs_start + len(text)
            ] if line_decos else []
            if not rel_decos:
                rendered = html.escape(text)
            else:
                buf = []
                pos = 0
                for d in rel_decos:
                    rs = d.start - abs_start
                    re_ = d.end - abs_start
                    if rs < pos or re_ > len(text):
                        continue
                    buf.append(html.escape(text[pos:rs]))
                    buf.append(d.render(text[rs:re_]))
                    pos = re_
                buf.append(html.escape(text[pos:]))
                rendered = "".join(buf)
            if cls:
                inner += f'<span class="{cls}">{rendered}</span>'
            else:
                inner += rendered
        out.append(inner)
    return out


def highlight_spans(
    inner_lines: list[str],
    start_line: int,
    prefix: str = "L",
    fn_lines: set[int] | None = None,
) -> list[str]:
    out = []
    for offset, inner in enumerate(inner_lines):
        num = start_line + offset
        anchor = ""
        if prefix == "L" and fn_lines and num in fn_lines:
            anchor = f'<span class="fn-anchor" id="fn-{num}"></span>'
        out.append(
            f'<span class="sl" id="{prefix}{num}"><a class="line-link" href="#{prefix}{num}" '
            f'aria-label="Link to line {num}" title="Link to line {num}">{num}</a>{anchor}{inner}</span>'
        )
    return out


def highlight_lines(source: str, path: str, prefix: str = "L", start_line: int = 1) -> list[str]:
    """Return one highlighted HTML line span per source line."""
    return highlight_spans(highlight_line_fragments(source, path), start_line, prefix)


def build_pager(page: int, total: int, info: str, path: str, view: str) -> str:
    if total <= 1:
        return ""
    links: list[str] = []
    if page > 1:
        href = page_file_name(path, page - 1)
        if view:
            href += "?view=" + view
        links.append(f'<a class="pager-btn" href="{href}" rel="prev">← Prev</a>')
    nums: list[int | None] = []
    if total <= 11:
        nums = list(range(1, total + 1))
    else:
        start = max(1, page - 2)
        end = min(total, page + 2)
        nums = [1]
        if start > 2:
            nums.append(None)
        nums.extend(n for n in range(start, end + 1) if n != 1 and n != total)
        if end < total - 1:
            nums.append(None)
        nums.append(total)
    for n in nums:
        if n is None:
            links.append('<span class="pager-gap" aria-hidden="true">…</span>')
            continue
        label = str(n)
        if n == page:
            links.append(f'<span class="pager-num current" aria-current="page">{label}</span>')
        else:
            href = page_file_name(path, n)
            if view:
                href += "?view=" + view
            links.append(f'<a class="pager-num" href="{href}">{label}</a>')
    if page < total:
        href = page_file_name(path, page + 1)
        if view:
            href += "?view=" + view
        links.append(f'<a class="pager-btn" href="{href}" rel="next">Next →</a>')
    return f"""<nav class="pager" aria-label="Pagination">
  <div class="pager-info">{esc(info)}</div>
  <div class="pager-links">{"".join(links)}</div>
</nav>"""


def _annotated_boundary(ops, orig_len: int, ann_len: int, b: int) -> int:
    if b <= 0:
        return 0
    if b >= orig_len:
        return ann_len
    pos = 0
    for tag, i1, i2, j1, j2 in ops:
        if tag == "insert":
            if i1 >= b:
                if i1 == b:
                    return j1
                pos = j2
                continue
            pos = j2
            continue
        if b < i1:
            return j1
        if b == i1:
            return j1
        if b < i2:
            if tag == "equal":
                return j1 + (b - i1)
            if tag == "delete":
                return j1
            if tag == "replace":
                off = b - i1
                maxoff = j2 - j1
                if off > maxoff:
                    off = maxoff
                return j1 + off
        if b == i2:
            pos = j2
            continue
        if b > i2:
            pos = j2
            continue
    return pos


def annotated_range(original: str, annotated: str, start: int, end: int) -> tuple[int, int]:
    orig = _split_lines(original)
    ann = _split_lines(annotated)
    if not orig or not ann or start > end:
        return 1, 0
    start = max(1, start)
    end = min(end, len(orig))
    if start > len(orig) or start > end:
        return 1, 0
    ops = difflib.SequenceMatcher(None, orig, ann, autojunk=False).get_opcodes()
    b0 = _annotated_boundary(ops, len(orig), len(ann), start - 1)
    b1 = _annotated_boundary(ops, len(orig), len(ann), end)
    if b1 < b0:
        b1 = b0
    return b0 + 1, b1


# ---- Annotation sidecar alignment (same conventions as freebsd-src-comment) ----

def _split_lines(s: str) -> list[str]:
    if not s:
        return []
    lines = s.split("\n")
    if lines and lines[-1] == "":
        lines = lines[:-1]
    return [line[:-1] if line.endswith("\r") else line for line in lines]


def _clean_block_comment(raw: str) -> str:
    out = []
    for line in raw.split("\n"):
        s = line.strip()
        if s.startswith("*"):
            s = s[1:]
            if s.startswith(" "):
                s = s[1:]
        out.append(s.rstrip(" \t"))
    while out and not out[0].strip():
        out.pop(0)
    while out and not out[-1].strip():
        out.pop()
    return "\n".join(out)


def _parse_code_lines(lines: list[str]) -> tuple[list[dict], list[str]]:
    """Split C-like source into code lines and comment blocks."""
    infos = [{"code": [], "comments": []} for _ in lines]
    in_block = False
    block_start = -1
    block_closer = "*/"
    block_text: list[str] = []
    for li, raw in enumerate(lines):
        if in_block:
            block_text.append("\n")
        code: list[str] = []
        i = 0
        while i < len(raw):
            if in_block:
                if raw.startswith(block_closer, i):
                    in_block = False
                    txt = _clean_block_comment("".join(block_text))
                    if txt and block_start >= 0:
                        infos[block_start]["comments"].append(txt)
                    block_text = []
                    block_start = -1
                    i += len(block_closer)
                    continue
                block_text.append(raw[i])
                i += 1
                continue
            c = raw[i]
            if c in "\"'":
                quote = c
                code.append(c)
                i += 1
                while i < len(raw):
                    code.append(raw[i])
                    if raw[i] == "\\" and i + 1 < len(raw):
                        i += 1
                        code.append(raw[i])
                        i += 1
                        continue
                    if raw[i] == quote:
                        i += 1
                        break
                    i += 1
                continue
            if raw.startswith("//", i):
                txt = raw[i + 2 :].strip()
                if txt:
                    infos[li]["comments"].append(txt)
                break
            if raw.startswith("/*", i):
                in_block = True
                block_start = li
                block_closer = "*/"
                block_text = []
                i += 2
                continue
            code.append(c)
            i += 1
        infos[li]["code"] = "".join(code)

    pending: list[str] = []
    code_lines: list[dict] = []
    for li, info in enumerate(infos):
        code = info["code"].strip()
        if code:
            comments = pending + info["comments"]
            pending = []
            code_lines.append({"raw": li, "code": code, "comments": comments})
        else:
            pending.extend(info["comments"])
    return code_lines, pending


def _subtract_comments(all_comments: list[str], existing: list[str]) -> list[str]:
    counts: dict[str, int] = {}
    for c in existing:
        counts[c] = counts.get(c, 0) + 1
    out = []
    for c in all_comments:
        if counts.get(c, 0) > 0:
            counts[c] -= 1
            continue
        out.append(c)
    return out


def align_annotations(original: str, annotated: str) -> dict[int, list[str]]:
    """Return comments added by the annotated copy keyed by 0-based raw line."""
    orig_lines = _split_lines(original)
    ann_lines = _split_lines(annotated)
    out: dict[int, list[str]] = {}
    orig_code, orig_trailing = _parse_code_lines(orig_lines)
    ann_code, ann_trailing = _parse_code_lines(ann_lines)

    def add_to(orig_code_idx: int, comments: list[str]) -> None:
        if not comments:
            return
        key = len(orig_lines)
        if 0 <= orig_code_idx < len(orig_code):
            key = orig_code[orig_code_idx]["raw"]
        out.setdefault(key, []).extend(comments)

    if orig_code or ann_code:
        sm = difflib.SequenceMatcher(
            None,
            [c["code"] for c in orig_code],
            [c["code"] for c in ann_code],
            autojunk=False,
        )
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal":
                for k in range(i2 - i1):
                    added = _subtract_comments(
                        ann_code[j1 + k]["comments"], orig_code[i1 + k]["comments"]
                    )
                    add_to(i1 + k, added)
            elif tag == "insert":
                added = []
                for cl in ann_code[j1:j2]:
                    added.extend(cl["comments"])
                add_to(i1, added)
            elif tag == "replace":
                ob = orig_code[i1:i2]
                ab = ann_code[j1:j2]
                n = min(len(ob), len(ab))
                for k in range(n):
                    added = _subtract_comments(ab[k]["comments"], ob[k]["comments"])
                    add_to(i1 + k, added)
                if len(ab) > n:
                    orig_comments = []
                    for cl in ob:
                        orig_comments.extend(cl["comments"])
                    extra = []
                    for cl in ab[n:]:
                        extra.extend(cl["comments"])
                    add_to(i1, _subtract_comments(extra, orig_comments))
    added = _subtract_comments(ann_trailing, orig_trailing)
    if added:
        out.setdefault(len(orig_lines), []).extend(added)
    return out


def annotation_versions_for(rel_path: str) -> list[tuple[str, Path]]:
    """Find sidecars for a port source path under annotations/."""
    directory = ANNOTATIONS_DIR / Path(rel_path).parent
    base = Path(rel_path).name
    out: list[tuple[str, Path]] = []
    if not directory.is_dir():
        return out
    prefix = base + ".annotated."
    legacy = base + ".annotated"
    for p in sorted(directory.iterdir()):
        if not p.is_file():
            continue
        if p.name == legacy:
            out.append(("default", p))
        elif p.name.startswith(prefix):
            version = p.name[len(prefix) :]
            if version:
                out.append((version, p))
    out.sort(key=lambda item: (item[0] == "default", item[0]))
    return out


def load_annotations(files: list[dict]) -> int:
    count = 0
    for f in files:
        versions = annotation_versions_for(f["path"])
        f["annotation_versions"] = versions
        f["has_annotation"] = False
        if not versions:
            continue
        chosen = next((v for v in versions if v[0] == ANNOTATION_VERSION_PREF), versions[0])
        try:
            ann_text = chosen[1].read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        f["annotation_version"] = chosen[0]
        f["annotation_text"] = ann_text
        f["annotation_comments"] = align_annotations(f["text"], ann_text)
        f["has_annotation"] = True
        count += 1
    return count


_UPSTREAM_PATH_RE = re.compile(r"(?<![\w./-])(sys/[A-Za-z0-9_./-]+\.(?:c|h|S))(?::(\d+))?")
_LOCAL_PATH_RE_CACHE: dict[tuple[str, ...], re.Pattern | None] = {}


def _local_path_re(port_paths: tuple[str, ...]) -> re.Pattern | None:
    if port_paths in _LOCAL_PATH_RE_CACHE:
        return _LOCAL_PATH_RE_CACHE[port_paths]
    local_paths = sorted(port_paths, key=len, reverse=True)
    if local_paths:
        pat = re.compile(
            r"(?<![\w./-])("
            + "|".join(re.escape(p) for p in local_paths)
            + r")(?::(\d+))?(?![\w./-])"
        )
    else:
        pat = None
    _LOCAL_PATH_RE_CACHE[port_paths] = pat
    return pat


def _linkify_annotation_text(
    text: str, root: str, port_paths: tuple[str, ...], file_lines: dict[str, int]
) -> str:
    """Escape annotation prose and turn local/upstream source paths into links."""
    local_re = _local_path_re(port_paths)
    parts: list[str] = []
    pos = 0
    while pos < len(text):
        next_match = None
        next_kind = ""
        if local_re is not None:
            m = local_re.search(text, pos)
            if m:
                next_match = m
                next_kind = "local"
        m = _UPSTREAM_PATH_RE.search(text, pos)
        if m and (next_match is None or m.start() < next_match.start()):
            next_match = m
            next_kind = "upstream"
        if next_match is None:
            parts.append(html.escape(text[pos:]))
            break
        if next_match.start() > pos:
            parts.append(html.escape(text[pos : next_match.start()]))
        if next_kind == "local":
            path = next_match.group(1)
            line = int(next_match.group(2)) if next_match.group(2) else 0
            page = file_page_for_line(file_lines.get(path, 1), line)
            href = root + local_page_rel(path, page)
            if line:
                href += f"#L{line}"
            label = next_match.group(0)
            parts.append(
                f'<a class="ref file-ref" href="{href}">{html.escape(label)}</a>'
            )
        else:
            path = next_match.group(1)
            line = int(next_match.group(2)) if next_match.group(2) else 0
            href = upstream_file_url(path, line)
            label = next_match.group(0)
            parts.append(
                f'<a class="ref file-ref" href="{href}" target="_blank" rel="noopener">{html.escape(label)}</a>'
            )
        pos = next_match.end()
    return "".join(parts)


def render_annotation_html(
    comments: list[str],
    root: str,
    port_paths: tuple[str, ...],
    file_lines: dict[str, int],
) -> str:
    text = "\n\n".join(c.strip() for c in comments if c.strip())
    if not text:
        return ""
    paras = re.split(r"\n\s*\n", text)
    out = []
    for para in paras:
        para = para.strip()
        if not para:
            continue
        rendered = _linkify_annotation_text(para, root, port_paths, file_lines)
        rendered = rendered.replace("\n", "<br>\n")
        out.append(f"<p>{rendered}</p>")
    return "\n".join(out)


def base_common(root: str, title: str, active: str) -> dict:
    return {"root": root, "title": title, "active": active}


def render_page(root: str, title: str, active: str, body: str, description: str) -> str:
    nav_items = [
        ("home", root + "index.html", "Home", False),
        ("bootguide", root + "boot.html", "Boot Guide", False),
        ("bootseq", root + "boot-sequence.html", "Boot Sequence", False),
        ("files", root + "files.html", "Source Files", False),
        ("demo", root + "demo/index.html", "Web Demo", False),
        ("upstream", UPSTREAM_HOME, "Upstream ↗", True),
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
      <input id="search-input" type="search" placeholder="Jump to a source file…" autocomplete="off" spellcheck="false">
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
    <a href="#scope">Scope: port code + mirrors</a>
    <a href="#map">Source map</a>
    <a href="#ai">AI annotations</a>
    <a href="#bootguide">Boot Guide</a>
    <a href="#boot">Follow the boot sequence</a>
    <a href="#demo">Web Demo</a>
    <a href="#search">Search, anchors &amp; theme</a>
    <a href="#pipeline">How it is built</a>
  </nav>
  <div class="help-content">
    <section id="scope" class="help-section help-why">
      <h2>Scope: port-specific code plus upstream mirrors</h2>
      <p>This viewer contains the code that is new or changed for Pico2BSD — the RP2350 Cortex-M33 port layer, port headers and userland, the two patches applied to upstream FreeBSD 15.2, the core-1 CYW43439 raw bridge, board definitions, and the build/test tooling — plus 39 unmodified imported FreeBSD 15.2 kernel files mirrored under <code>sys/</code>. Port code is annotated with educational comments generated by the local <code>Qwen4-35B-A3B</code> model using the same <code>freebsd-src-comment</code> annotator as the upstream browser; the mirrored upstream files carry the existing upstream <code>Qwen4-35B-A3B</code> sidecars where available.</p>
      <p>References to those 39 files — from port pages, annotation prose and the boot trace — open the local mirror page at the exact line. The rest of unmodified upstream FreeBSD 15.2 opens in the annotated upstream browser at <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">akhenakh.github.io/freebsd-commented ↗</a>. The two upstream files touched by <code>freebsd/patches/</code> link both to the patched port copy and to the unmodified mirror.</p>
      <p>This is an experimental / teaching port. It is not a supported FreeBSD architecture and is not suitable for production. Expected limitations are listed in <code>freebsd/README.md</code>.</p>
    </section>

    <section id="map" class="help-section">
      <h2>Source map</h2>
      <ul class="help-list">
        <li><strong>Core 1 bridge</strong> (<code>src/</code>) — Pico SDK CYW43439 Wi-Fi join, raw Ethernet TX/RX bridge and shared-SRAM ring ABI (<code>CYW43_LWIP=0</code>, no lwIP/SSH on core 1).</li>
        <li><strong>Port glue</strong> (<code>freebsd/sys/arm/rp2350/</code>) — <code>start.S</code>/<code>context.S</code>, <code>machdep.c</code>, <code>usb_cdc.c</code>, <code>trng.c</code>, <code>sched.c</code>, <code>vfs.c</code>, <code>net.c</code>, <code>ethernet.c</code>, <code>dhcp.c</code>, <code>dns.c</code>, <code>shell.c</code>, <code>console_shell.c</code>, <code>sshd.c</code>, <code>ssh_auth.c</code>, <code>rp_flash.c</code>, and the stub layers.</li>
        <li><strong>Upstream patches</strong> (<code>freebsd/patches/</code>) — the only two edits made to FreeBSD 15.2 sources: proc0/init guards in <code>sys/kern/init_main.c</code> and direct ULE dispatchers replacing IFUNCs in <code>sys/kern/sched_shim.c</code>.</li>
        <li><strong>Mirrored upstream</strong> (<code>sys/</code>) — 39 unmodified FreeBSD 15.2 kernel sources imported by the port (kern, vm, net, netinet, crypto/siphash) mirrored for local browsing, with their existing upstream annotation sidecars under <code>annotations/sys/</code>; the port build still compiles from the external FreeBSD 15.2 source tree.</li>
        <li><strong>Port headers</strong> (<code>freebsd/include/</code>) — no-MMU <code>pcpu.h</code>/<code>atomic.h</code>/<code>vmparam.h</code>/<code>sf_buf.h</code>, generated <code>opt_*.h</code> configuration, mbedTLS compatibility headers and the demo authorized-key fixture.</li>
        <li><strong>Userland</strong> (<code>freebsd/userland/</code>) — flat FreeBSD-ABI Thumb test program, <code>/bin/hello</code> ELF32 payload, syscall stubs and linker script.</li>
        <li><strong>Build &amp; tooling</strong> — <code>build.sh</code>, <code>run.sh</code>, <code>CMakeLists.txt</code>, <code>Taskfile.yml</code>, <code>freebsd/*.sh</code>, <code>merge_image.py</code>, <code>scripts/*</code> including the rp2350sim patch.</li>
      </ul>
    </section>

    <section id="ai" class="help-section">
      <h2>AI annotations</h2>
      <p>Annotated files carry an <span class="badge annotated">Annotated</span> badge and open on the <strong>Side by side</strong> tab: the real Pygments-highlighted source on the left, with the explanations aligned to the exact original line on the right by diffing comment-stripped code lines. The <strong>Source</strong> tab shows the unmodified source and the <strong>Commented code</strong> tab shows the complete annotated copy with the comments inserted. Files longer than 400 lines are paginated with a pager on each tab; page links keep the active view via <code>?view=annotated|source|commented</code> and line anchors remain global (<code>#L</code>, <code>#S</code>, <code>#A</code>). Sidecars live under <code>annotations/</code> as <code>&lt;file&gt;.annotated.Qwen4-35B-A3B</code>; the annotator used the same <code>freebsd-src-comment</code> binary, local llama.cpp server, boot-context summaries in <code>scripts/annotator-content/</code>, and a port-specific symbol/call-graph SQLite index. Generated headers under <code>freebsd/include/opt/</code> are shown unannotated because they are one-line configuration snippets.</p>
    </section>

    <section id="bootguide" class="help-section">
      <h2>Boot Guide</h2>
      <p>The <a href="{root}boot.html">Boot Guide</a> is a curated reading path through how Pico2BSD boots on the RP2350: the two-core image handoff from the Pico SDK program to the FreeBSD reset vector, <code>start.S</code> and <code>mi_startup()</code>, the real FreeBSD SYSINIT walk with the port's own handlers, no-MMU VM/UMA, the Cortex-M33 timer and ULE scheduler, MPU/PSP userland, imported FreeBSD networking, the CYW43439 raw bridge, flash-backed SSH host keys, kernel SSH-2 and the interactive <code>/dev/console</code> shell.</p>
      <p>The guide has explanatory prose followed by an ordered <strong>Boot and reading sequence</strong>. Each step opens the local source file at the relevant line and offers a direct <strong>Read annotated</strong> link when a sidecar exists. Guide prose and sequence summaries link source paths and <code>path:line</code> references to local port or mirrored upstream pages (and to <code>freebsd-commented</code> only for files outside the mirror).</p>
    </section>

    <section id="boot" class="help-section">
      <h2>Follow the boot sequence</h2>
      <p><strong>Follow Boot Sequence</strong> is the real console capture of the final <code>build/freebsd.elf</code> image booting on the rp2350sim <code>pico2bsd</code> board; it is the chronological companion to the curated <a href="{root}boot.html">Boot Guide</a>. Every line is collapsed by default; click a line to expand its explanation and source references.</p>
      <ul class="help-list">
        <li><strong>Stages</strong> — kernel entry/banner, SYSINIT subsystems, userland VFS tests, loopback/Ethernet/SSH startup, console prompt with concurrent fork tests, and self-test completion.</li>
        <li><strong>Local references</strong> open the port source file or mirrored upstream file (for example <code>sys/kern/init_main.c</code>, <code>sys/netinet/if_ether.c</code>, <code>sys/netinet/tcp_input.c</code>) at the exact line in this viewer.</li>
        <li><strong>Other upstream references</strong> (files not among the 39 mirrors) open <code>freebsd-commented</code> externally at the matching line.</li>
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
        <li><strong>Quick search</strong> — press <kbd>/</kbd> or <kbd>Ctrl</kbd>/<kbd>Cmd</kbd>+<kbd>K</kbd>, or click <em>Search files</em>, to jump to a local source file (port or mirrored upstream).</li>
        <li><strong>Fuzzy files</strong> — <a href="{root}files.html">Source Files</a> filters by full path, basename, tokens and subsequences; directory groups are collapsible.</li>
        <li><strong>Line anchors</strong> — click a gutter number to copy a <code>#L&lt;n&gt;</code> link; hold <kbd>Shift</kbd> and click another gutter number to select and share a line range.</li>
        <li><strong>Clickable symbols &amp; variable highlight</strong> — function definitions and calls, structs/unions/enums, typedefs, macros, fields and variables link to their definition line, with hover/focus signature popovers. Hovering or focusing a local variable, parameter or field highlights every occurrence with the same binding in the file. Quick search also matches indexed function and type names and maps them to the right page and <code>#fn</code>/<code>#L</code> anchor.</li>
        <li><strong>Themes</strong> — the moon/sun button switches dark/light theme and stores the choice in <code>localStorage</code>.</li>
      </ul>
    </section>

    <section id="pipeline" class="help-section">
      <h2>How it is built</h2>
      <ul class="help-list">
        <li><code>scripts/build_site.py</code> collects the port files plus the 39 mirrored upstream files under <code>sys/</code>, loads the <code>annotations/</code> sidecars, aligns comments to original lines with the same diffview rules as <code>freebsd-src-comment</code>, highlights source with Pygments using Chroma-compatible token classes, renders pages (including <code>boot.html</code> from <code>scripts/site/boot-guide.md</code> + <code>boot-sequence.json</code> and the captured boot trace), and writes <code>data/search.js</code>. Static assets (CSS, JS, Iosevka font, Beastie) are vendored under <code>scripts/site/assets/</code> from the same design as <code>freebsd-src-comment</code>.</li>
        <li>Annotations are generated with <code>freebsd-src-comment annotate -provider openaicompat -base-url http://127.0.0.1:11434/v1 -model Qwen4-35B-A3B -annotation-version Qwen4-35B-A3B ...</code> against the local llama.cpp server and a port-only SQLite index built from this repository; sidecars are committed under <code>annotations/</code>.</li>
        <li><code>scripts/build_wasm_dist.sh</code> applies the minimal <code>scripts/rp2350sim-pico2bsd.patch</code> (Pico2BSD board, browser-local CYW43439 responder, keep the CYW43439 model in the browser) to the pinned upstream rp2350sim snapshot (hardware-parity fixes included), builds the Shirei UI into <code>dist/demo/</code>, injects <code>rp2350simDefaults</code>, and preserves the viewer at the site root.</li>
        <li>The GitHub Pages workflow checks out the same pinned rp2350sim commit, rebuilds the viewer, rebuilds the WASM demo and deploys <code>dist/</code>.</li>
      </ul>
    </section>
  </div>
</div>
"""
    return render_page(root, "Help", "help", body, "How the Pico2BSD source viewer, boot trace and WASM demo work.")


_INLINE_MD_RE = re.compile(r"`([^`]+)`|\*\*([^*]+)\*\*|\[([^\]]+)\]\(([^)]+)\)")


def _render_markdown_inline(
    text: str,
    root: str,
    local_paths: tuple[str, ...],
    file_lines: dict[str, int],
) -> str:
    parts: list[str] = []
    pos = 0
    for m in _INLINE_MD_RE.finditer(text):
        if m.start() > pos:
            parts.append(_linkify_annotation_text(text[pos : m.start()], root, local_paths, file_lines))
        if m.group(1) is not None:
            inner = _linkify_annotation_text(m.group(1), root, local_paths, file_lines)
            parts.append(f"<code>{inner}</code>")
        elif m.group(2) is not None:
            parts.append(
                "<strong>"
                + _render_markdown_inline(m.group(2), root, local_paths, file_lines)
                + "</strong>"
            )
        else:
            label = _render_markdown_inline(m.group(3), root, local_paths, file_lines)
            url = m.group(4)
            if url.startswith(("http://", "https://")):
                parts.append(
                    f'<a href="{esc(url)}" target="_blank" rel="noopener">{label}</a>'
                )
            else:
                parts.append(f'<a href="{esc(url)}">{label}</a>')
        pos = m.end()
    if pos < len(text):
        parts.append(_linkify_annotation_text(text[pos:], root, local_paths, file_lines))
    return "".join(parts)


def render_markdown_doc(
    md_text: str,
    root: str,
    local_paths: tuple[str, ...],
    file_lines: dict[str, int],
) -> str:
    """Small Markdown subset renderer for the curated boot guide."""
    out: list[str] = []
    para: list[str] = []
    list_kind = ""
    list_items: list[str] = []

    def flush_para() -> None:
        nonlocal para
        if para:
            text = " ".join(para)
            out.append(
                "<p>"
                + _render_markdown_inline(text, root, local_paths, file_lines)
                + "</p>"
            )
            para = []

    def flush_list() -> None:
        nonlocal list_kind, list_items
        if list_kind:
            items = "".join(
                "<li>"
                + _render_markdown_inline(item, root, local_paths, file_lines)
                + "</li>"
                for item in list_items
            )
            out.append(f"<{list_kind}>{items}</{list_kind}>")
            list_kind = ""
            list_items = []

    for raw in md_text.splitlines():
        line = raw.rstrip()
        if not line.strip():
            flush_para()
            flush_list()
            continue
        hm = re.match(r"^(#{1,4})\s+(.*)$", line)
        if hm:
            flush_para()
            flush_list()
            level = len(hm.group(1))
            out.append(
                f"<h{level}>"
                + _render_markdown_inline(hm.group(2), root, local_paths, file_lines)
                + f"</h{level}>"
            )
            continue
        um = re.match(r"^-\s+(.*)$", line)
        if um:
            flush_para()
            if list_kind != "ul":
                flush_list()
                list_kind = "ul"
            list_items.append(um.group(1))
            continue
        om = re.match(r"^\d+\.\s+(.*)$", line)
        if om:
            flush_para()
            if list_kind != "ol":
                flush_list()
                list_kind = "ol"
            list_items.append(om.group(1))
            continue
        if list_kind:
            list_items[-1] += " " + line.strip()
            continue
        para.append(line.strip())
    flush_para()
    flush_list()
    return "\n".join(out)


def render_boot_guide(
    files: list[dict],
    local_paths: tuple[str, ...],
    file_lines: dict[str, int],
) -> str:
    guide_md = BOOT_GUIDE_MD.read_text(encoding="utf-8")
    steps = json.loads(BOOT_SEQUENCE_JSON.read_text(encoding="utf-8"))
    by_path = {f["path"]: f for f in files}
    guide_html = render_markdown_doc(guide_md, "", local_paths, file_lines)
    step_html: list[str] = []
    unique_files: set[str] = set()
    annotated_files: set[str] = set()
    for num, step in enumerate(steps, 1):
        path = step["file"]
        f = by_path.get(path)
        line = int(step.get("line", 0) or 0)
        missing = f is None
        has_annotation = bool(f and f.get("has_annotation"))
        unique_files.add(path)
        if has_annotation:
            annotated_files.add(path)
        badges = f'<span class="stage">{esc(step["stage"])}</span>'
        if has_annotation:
            badges += ' <span class="badge annotated">Annotated</span>'
        if missing:
            badges += ' <span class="badge missing">Not in this tree</span>'
            base_href = "#"
            href = "#"
        else:
            page = file_page_for_line(f["lines"], line)
            base_href = local_page_rel(path, page)
            href = base_href + (f"#L{line}" if line else "")
        summary_html = _render_markdown_inline(
            step.get("summary", ""), "", local_paths, file_lines
        )
        if missing:
            title_html = esc(step["title"])
            links = ""
            lines_html = ""
        else:
            title_html = f'<a href="{href}">{esc(step["title"])}</a>'
            annotated_link = (
                f'<a class="link strong" href="{base_href}#annotated">Read annotated</a>'
                if has_annotation
                else ""
            )
            links = (
                '<span class="seq-links">'
                f'<a class="link" href="{href}">Read source</a>{annotated_link}'
                "</span>"
            )
            lines_html = f'<span class="muted">{f["lines"]:,} lines</span>'
        step_html.append(
            f"""    <li class="seq-step{' seq-missing' if missing else ''}" id="step-{num}">
      <div class="seq-num">{num}</div>
      <div class="seq-body">
        <div class="seq-meta">
          {badges}
        </div>
        <h3>{title_html}</h3>
        <p class="seq-summary">{summary_html}</p>
        <div class="seq-file">
          <code>{esc(path)}</code>
          {links}
          {lines_html}
        </div>
      </div>
    </li>"""
        )
    annotated_unique = len(annotated_files)
    body = f"""
<header class="page-head">
  <div class="eyebrow">Path 01 · Guided reading</div>
  <h1>How Pico2BSD boots on the RP2350</h1>
  <p class="page-lede">From the RP2350 boot ROM and the two-core image handoff to <code>mi_startup()</code>, the SYSINIT walk, no-MMU VM/UMA, the Cortex-M33 scheduler, unprivileged Thumb userland, imported FreeBSD networking, kernel SSH-2 and the <code>/dev/console</code> shell. Every numbered step links to local port or mirrored upstream source, with annotated views where available.</p>
  <div class="page-meta">
    <span class="pill">{len(steps)} sequence steps</span>
    <span class="pill">{annotated_unique} of {len(unique_files)} files annotated</span>
    <span class="pill">RP2350 · Cortex-M33 · no MMU</span>
    <a class="pill" href="boot-sequence.html">Follow captured Pico2BSD boot →</a>
  </div>
</header>

<article class="prose">
{guide_html}
</article>

<section class="sequence" id="sequence">
  <div class="section-head">
    <div>
      <div class="eyebrow">Ordered walkthrough</div>
      <h2>Boot and reading sequence</h2>
    </div>
    <span class="muted">{annotated_unique} of {len(unique_files)} files annotated</span>
  </div>
  <ol class="sequence-list">
{chr(10).join(step_html)}
  </ol>
</section>
"""
    return render_page(
        "",
        "Boot Guide",
        "bootguide",
        body,
        "Guided reading path through how Pico2BSD boots on the RP2350, from reset and mi_startup() through VM/UMA, scheduler, userland, networking, SSH and shell.",
    )


def render_home(files: list[dict], boot: dict, upstream_highlights: list[str]) -> tuple[str, str]:
    root = ""
    port_files = [f for f in files if f["path"] not in UPSTREAM_MIRRORED]
    mirror_files = [f for f in files if f["path"] in UPSTREAM_MIRRORED]
    total_lines = sum(f["lines"] for f in files)
    patch_count = sum(1 for f in port_files if f["path"].startswith("freebsd/patches/"))
    annotated_count = sum(1 for f in files if f.get("has_annotation"))
    mirror_annotated = sum(1 for f in mirror_files if f.get("has_annotation"))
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
        href = local_file_rel(p) + ("#annotated" if f.get("has_annotation") else "")
        badges = f'<span class="badge port">{esc(f["category"])}</span>'
        if f.get("has_annotation"):
            badges += ' <span class="badge annotated">Annotated</span>'
        cards.append(
            f"""    <a class="annotated-card interesting-card" href="{href}">
      <div class="annotated-card-top">
        {badges}
        <span class="pill">{esc(f["lang"])}</span>
      </div>
      <strong class="interesting-title">{esc(curated_titles.get(Path(p).name, Path(p).name))}</strong>
      <code class="annotated-path">{esc(p)}</code>
      <div class="annotated-meta">{f["lines"]} lines</div>
    </a>"""
        )

    upstream_chips = "\n".join(
        (
            f'<a class="clang-chip" href="{local_file_rel(p)}"><code>{esc(p)}</code></a>'
            if p in UPSTREAM_MIRRORED
            else f'<a class="clang-chip" href="{upstream_file_url(p)}" target="_blank" rel="noopener"><code>{esc(p)}</code> ↗</a>'
        )
        for p in upstream_highlights
    )

    body = f"""
<section class="hero">
  <div class="hero-copy">
    <div class="hero-kicker">FreeBSD 15.2 · RP2350 Cortex-M33 · port-specific source viewer</div>
    <h1>Read the Pico2BSD port</h1>
    <p class="hero-lede">A static source browser for the new and changed code that boots real FreeBSD 15.2 on the Raspberry Pi RP2350 — the Cortex-M33 machine layer, kernel SSH/VFS/networking glue, the core-1 CYW43439 raw bridge and the two upstream patches — plus local mirrors of the 39 imported FreeBSD 15.2 kernel sources. Other unmodified FreeBSD references link to the annotated <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented</a> browser.</p>
    <div class="hero-stats">
      <div><strong>{len(port_files)}</strong><span>port files</span></div>
      <div><strong>{len(mirror_files)}</strong><span>upstream mirrors</span></div>
      <div><strong>{total_lines:,}</strong><span>source lines</span></div>
      <div><strong>{annotated_count}</strong><span>annotated files</span></div>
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
    <div class="path-tag">Path 01 · Guided reading</div>
    <h2><a href="boot.html">How Pico2BSD boots on the RP2350</a></h2>
    <p>The curated boot guide: RP2350 reset and two-core handoff, <code>mi_startup()</code> and the SYSINIT walk, no-MMU VM/UMA, ULE scheduler, MPU/PSP userland, imported FreeBSD networking, CYW43439 raw Ethernet, kernel SSH-2 and the interactive shell. A numbered sequence links every step to local port and mirrored upstream source, with annotated views where available.</p>
    <div class="path-meta">Guided prose + ordered sequence <span>·</span> RP2350 · Cortex-M33 · no MMU</div>
    <a class="path-cta" href="boot.html">Open the boot guide →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 02 · Guided capture</div>
    <h2><a href="boot-sequence.html">Follow the boot sequence</a></h2>
    <p>A real console capture of the final combined image booting on rp2350sim: kernel entry, FreeBSD SYSINITs, UMA/ramfs/userland tests, loopback TCP, DHCP/ARP/NTP, kernel SSH-2 and the interactive console shell. Click any line to expand its explanation and source references.</p>
    <div class="path-meta">{line_count} console lines <span>·</span> {stage_count} boot stages <span>·</span> local port/mirror refs + external upstream refs</div>
    <a class="path-cta" href="boot-sequence.html">Open the captured boot trace →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 03 · Reference</div>
    <h2><a href="files.html">Browse the local source files</a></h2>
    <p>The code that differs from upstream FreeBSD 15.2 — port glue under <code>freebsd/sys/arm/rp2350/</code>, userland and port headers, the two patches, the core-1 raw CYW43439 bridge, board definitions and build/test tooling — plus 39 mirrored unmodified FreeBSD 15.2 kernel files under <code>sys/</code>. {annotated_count} files carry side-by-side AI annotations generated with the local <code>Qwen4-35B-A3B</code> model.</p>
    <div class="path-meta">{len(files)} files ({len(port_files)} port + {len(mirror_files)} upstream mirrors) across {len(groups)} directory groups <span>·</span> {annotated_count} annotated <span>·</span> {patch_count} upstream patches</div>
    <a class="path-cta" href="files.html">Open the file browser →</a>
    <a class="link" href="files.annotated.html">Browse annotated files only →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 04 · Live</div>
    <h2><a href="demo/index.html">Run the Web Demo</a></h2>
    <p>The rp2350sim Shirei UI compiled to WebAssembly with this same <code>pico2bsd</code> firmware. Boots FreeBSD 15.2 on core 0 with the raw CYW43439 bridge on core 1, entirely in the browser. Open the Console tab, click the panel and type <code>help</code>, <code>uname -a</code> or <code>ifconfig -a</code>.</p>
    <div class="path-meta">WASM rp2350sim · console shell · no host sockets</div>
    <a class="path-cta" href="demo/index.html">Open the Web Demo →</a>
  </div>
  <div class="path-card">
    <div class="path-tag">Path 05 · External</div>
    <h2><a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Full FreeBSD tree on freebsd-commented ↗</a></h2>
    <p>The 39 imported FreeBSD 15.2 kernel sources compiled by this port — <code>init_main.c</code>, <code>sched_ule.c</code>, VM/UMA, locks, mbuf/socket/netinet, Ethernet/ARP/route — are mirrored locally under <code>sys/</code>, including the {mirror_annotated} upstream annotation sidecars available for them. The full upstream tree and the remaining upstream annotations stay in the external browser.</p>
    <div class="path-meta">Mirror in <code>sys/</code> · <code>{len(mirror_files)}</code> files · external <code>{UPSTREAM_BASE}</code></div>
    <a class="path-cta" href="files.html">Browse local upstream mirrors →</a>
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
      <div class="eyebrow">Mirrored upstream · Unmodified FreeBSD 15.2</div>
      <h2>Imported FreeBSD kernel sources</h2>
    </div>
    <a class="link" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Browse the full upstream tree ↗</a>
  </div>
  <p class="page-lede" style="font-size:14px;max-width:960px">The port compiles these 39 real FreeBSD 15.2 files unmodified (the two patched build copies live under <code>freebsd/patches/</code>) and mirrors them here under <code>sys/</code>, with the existing <code>Qwen4-35B-A3B</code> annotation sidecars where upstream provides them ({mirror_annotated} of 39). Boot-trace and port-page references to these files now open locally; other upstream files still open in <code>freebsd-commented</code>.</p>
  <div class="clang-chips">
    {upstream_chips}
  </div>
</section>

<section class="section how-section">
  <div class="section-head">
    <div><div class="eyebrow">How it is built</div><h2>A static site with no server required</h2></div>
  </div>
  <div class="feature-grid">
    <div class="feature"><h3>Annotated by local AI</h3><p>Port code is annotated with the same <code>freebsd-src-comment</code> annotator and local llama.cpp <code>Qwen4-35B-A3B</code> model used for the upstream browser. File pages offer side-by-side annotations aligned by line diff plus the full commented copy.</p></div>
    <div class="feature"><h3>Honest scope boundary</h3><p>Port-specific and patched code is rendered locally together with the 39 mirrored imported FreeBSD 15.2 kernel files; the rest of upstream stays external. Port pages carry chips for the upstream files they wrap, and boot-trace references open local mirror pages when available, otherwise <code>freebsd-commented</code>.</p></div>
    <div class="feature"><h3>Guided path + real trace</h3><p>The <a href="boot.html">Boot Guide</a> curates the reading order from reset to shell; <a href="boot-sequence.html">Follow Boot Sequence</a> shows the real captured rp2350sim console run, line by line. The Web Demo runs the same firmware in the browser through the pinned rp2350sim WASM build and patch.</p></div>
  </div>
</section>
"""
    return render_page("", "Home", "home", body, "Port-specific source viewer and boot trace for Pico2BSD (FreeBSD 15.2 on RP2350)."), body


def render_files(files: list[dict], only_annotated: bool = False) -> str:
    root = ""
    all_files = files
    annotated_total = sum(1 for f in files if f.get("has_annotation"))
    if only_annotated:
        files = [f for f in files if f.get("has_annotation")]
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
            annotated = bool(f.get("has_annotation"))
            annotated_attr = "1" if annotated else "0"
            badges = f'<span class="badge port">{esc(f["category"])}</span>'
            if annotated:
                badges += f' <a class="badge annotated" href="{local_file_rel(f["path"])}#annotated">Annotated</a>'
            rows.append(
                f"""      <li class="file-row" data-path="{esc(f["path"])}" data-annotated="{annotated_attr}">
        <a class="file-name" href="{local_file_rel(f["path"])}">{esc(Path(f["path"]).name)}</a>
        {badges}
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
    mode = "annotated" if only_annotated else "all"
    title = "Source Files — Annotated" if only_annotated else "Source files"
    eyebrow = "Path 02 · Annotated source reference" if only_annotated else "Path 02 · Source reference"
    port_total = sum(1 for f in all_files if f["path"] not in UPSTREAM_MIRRORED)
    mirror_total = len(all_files) - port_total
    lede_scope = (
        f"{len(files)} annotated files out of {len(all_files)} total ({annotated_total} with Qwen4-35B-A3B side-by-side annotations)."
        if only_annotated
        else f"Port-specific and changed code for Pico2BSD plus mirrored unmodified FreeBSD 15.2 kernel sources: {len(files)} files across {len(groups)} directory groups ({port_total} port files, {mirror_total} upstream mirrors), {annotated_total} annotated with AI explanations generated by the local Qwen4-35B-A3B model using the same annotator as freebsd-src-comment."
    )
    checkbox = " checked" if only_annotated else ""
    other_href = "files.html" if only_annotated else "files.annotated.html"
    other_label = "Show all source files" if only_annotated else "Annotated files only"
    body = f"""
<header class="page-head">
  <div class="eyebrow">{eyebrow}</div>
  <h1>{esc(title)}</h1>
  <p class="page-lede">{lede_scope} Mirrored files under <code>sys/</code> are unmodified FreeBSD 15.2 sources shown locally; other upstream files link to <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a>.</p>
</header>

<div class="filter-bar">
  <div class="filter-input">
    <span aria-hidden="true">⌕</span>
    <input id="file-filter" type="search" placeholder="Fuzzy search source files: vfs, ethernet, sshd, tcp_input…" autocomplete="off" spellcheck="false" aria-label="Fuzzy search local source files">
  </div>
  <label class="filter-check"><input id="annotated-only" type="checkbox"{checkbox}> Annotated only</label>
  <button class="btn" id="expand-all" type="button">Expand all</button>
  <button class="btn" id="collapse-all" type="button">Collapse all</button>
  <span class="muted" id="filter-count" aria-live="polite"></span>
</div>
<p class="muted page-note" id="file-search-note">Fuzzy search matches {len(files)} local files by full path, basename or tokens (case-insensitive). Clear the box to browse directory groups; directory paths open their own listing page. <a href="{other_href}">{other_label} →</a></p>

<div class="fuzzy-results" id="fuzzy-results" hidden></div>

<div id="files-browse" data-files-mode="{mode}">
<div class="dir-groups" id="file-groups">
{chr(10).join(group_html)}
</div>
<div class="empty-state" id="no-files-match" hidden>No files match the current filter.</div>
</div>
"""
    return render_page(root, title, "files", body, "Browse the port source files and mirrored FreeBSD 15.2 kernel sources of Pico2BSD.")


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
            ann_badge = '<span class="badge annotated">Annotated</span>' if f.get("has_annotation") else ""
            file_items.append(
                f"""    <li>
      <a class="dir-entry dir-file-entry" href="{root}{local_file_rel(f["path"])}">
        <span class="dir-entry-name">{esc(Path(f["path"]).name)}</span>
        <span class="badge port">{esc(f["category"])}</span>
        {ann_badge}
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
        out[rel] = render_page(root, d + "/", "files", body, f"Source directory {d}/ in the Pico2BSD viewer.")
    return out


def render_file_pages(files: list[dict], code_index: CodeIndex) -> dict[str, str]:
    local_paths = tuple(f["path"] for f in files)
    file_lines = {f["path"]: f["lines"] for f in files}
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
        has_annotation = bool(f.get("has_annotation"))
        upstream_refs: list[str] = []
        is_mirror = p in UPSTREAM_MIRRORED
        if is_mirror:
            if has_annotation:
                sidecar = f"annotations/{p}.annotated.{f.get('annotation_version', ANNOTATION_VERSION_PREF)}"
                mirror_ann = (
                    "The side-by-side annotations are the existing upstream Qwen4 sidecar "
                    f"mirrored at <code>{esc(sidecar)}</code>."
                )
            else:
                mirror_ann = (
                    "No upstream Qwen4-35B-A3B annotation sidecar exists for this file, "
                    "so it is shown as plain source."
                )
            upstream_html = f"""
<div class="boot-callout">
  <div class="eyebrow">Mirrored upstream FreeBSD 15.2 · unmodified</div>
  <strong>Imported FreeBSD kernel source</strong>
  <p>Copied unmodified from FreeBSD 15.2 into this repository at <code>{esc(p)}</code> for local browsing. {mirror_ann}</p>
  <div style="margin-top:10px"><a class="link" href="{upstream_file_url(p)}" target="_blank" rel="noopener">Open this file on freebsd-commented ↗</a></div>
</div>
"""
        else:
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
                chips_parts = []
                for u in upstream_refs:
                    if u in UPSTREAM_MIRRORED:
                        chips_parts.append(
                            f'<a class="clang-chip" href="{root + local_file_rel(u)}" title="Mirrored upstream source in this viewer"><code>{esc(u)}</code></a>'
                        )
                    else:
                        chips_parts.append(
                            f'<a class="clang-chip" href="{upstream_file_url(u)}" target="_blank" rel="noopener"><code>{esc(u)}</code> ↗</a>'
                        )
                chips = "\n".join(chips_parts)
                upstream_html = f"""
<div class="boot-callout">
  <div class="eyebrow">Upstream FreeBSD reference</div>
  <strong>Related unmodified FreeBSD 15.2 sources</strong>
  <p>Mirrored upstream files open locally in this viewer; the remaining upstream files live in the annotated <code>freebsd-commented</code> source browser.</p>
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
  <p>This is port-specific or changed code. Unmodified FreeBSD 15.2 sources not mirrored under <code>sys/</code> are linked to the annotated upstream source browser.</p>
  <div style="margin-top:6px"><a class="link" href="{UPSTREAM_HOME}" target="_blank" rel="noopener">Open freebsd-commented ↗</a></div>
</div>
"""
        patch_note = ""
        if p.endswith(".patch"):
            patch_note = '<p class="muted page-note">This diff is applied to the external FreeBSD 15.2 source tree by <code>freebsd/build.sh</code>. The upstream files are never edited in place in this repository.</p>'
        ann_version = f.get("annotation_version", ANNOTATION_VERSION_PREF)
        ann_badge = ' <span class="badge annotated">Annotated</span>' if has_annotation else ""
        ann_pill = f' <span class="pill">{esc(ann_version)}</span>' if has_annotation else ""
        decorations: dict[int, object] = {}
        fn_lines: set[int] = set()
        if p.endswith((".c", ".h")):
            def href_builder(tpath: str, tline: int, fn: bool = False) -> str:
                page = file_page_for_line(file_lines.get(tpath, 1), tline) if tline else 1
                rel = local_page_rel(tpath, page)
                if fn:
                    return root + rel + f"#fn-{tline}"
                return root + rel + (f"#L{tline}" if tline else "")

            decorations = code_index.decorations_for(
                p, root, file_lines, local_paths, href_builder
            )
            fn_lines = code_index.function_lines(p)
        source_inner = highlight_line_fragments(f["text"], p, decorations)
        total_lines = len(source_inner)
        annotated_inner = highlight_line_fragments(f["annotation_text"], p) if has_annotation else []
        comments = f.get("annotation_comments", {}) if has_annotation else {}
        total_pages = max(1, (total_lines + PAGE_LINES - 1) // PAGE_LINES) if total_lines > PAGE_LINES else 1

        for page in range(1, total_pages + 1):
            page_rel = local_page_rel(p, page)
            page_root = root_prefix(page_rel)
            start = (page - 1) * PAGE_LINES + 1
            end = min(total_lines, page * PAGE_LINES)
            if total_pages == 1:
                start, end = 1, total_lines
            line_info = f"Lines {start:,}–{end:,} of {total_lines:,}"
            page_pill = f' <span class="pill">page {page}/{total_pages}</span>' if total_pages > 1 else ""
            source_spans = "".join(
                highlight_spans(source_inner[start - 1 : end], start, "L", fn_lines)
            )

            if has_annotation:
                rows = []
                for idx in range(start - 1, end):
                    line_no = idx + 1
                    inner = source_inner[idx]
                    cs = comments.get(idx, [])
                    ann_html = render_annotation_html(cs, page_root, local_paths, file_lines) if cs else ""
                    row_cls = "diff-row has-annotation" if cs else "diff-row"
                    rows.append(
                        f"""      <div class="{row_cls}" id="S{line_no}">
        <a class="diff-ln" href="#S{line_no}" aria-label="Link to line {line_no}" title="Link to line {line_no}">{line_no}</a>
        <div class="diff-code"><pre class="line-code chroma"><code>{inner}</code></pre></div>
        <div class="diff-ann">{ann_html}</div>
      </div>"""
                    )
                if end == total_lines:
                    trailing = comments.get(total_lines, [])
                    if trailing:
                        rows.append(
                            f"""      <div class="diff-row has-annotation annotation-only">
        <div class="diff-ln"></div>
        <div class="diff-code"><span class="diff-spacer"></span></div>
        <div class="diff-ann">{render_annotation_html(trailing, page_root, local_paths, file_lines)}</div>
      </div>"""
                        )
                a_start, a_end = annotated_range(f["text"], f["annotation_text"], start, end)
                if a_start >= 1 and a_end >= a_start and a_start <= len(annotated_inner):
                    a_end = min(a_end, len(annotated_inner))
                    commented_html = "".join(highlight_spans(annotated_inner[a_start - 1 : a_end], a_start, "A"))
                else:
                    commented_html = ""
                pager_ann = build_pager(page, total_pages, line_info, p, "annotated")
                pager_src = build_pager(page, total_pages, line_info, p, "source")
                pager_com = build_pager(page, total_pages, line_info, p, "commented")
                tabs_html = """<div class="tabs" role="tablist" aria-label="File views">
  <button class="tab active" type="button" data-tab="annotated" role="tab" aria-selected="true">Side by side</button>
  <button class="tab" type="button" data-tab="source" role="tab" aria-selected="false">Source</button>
  <button class="tab" type="button" data-tab="commented" role="tab" aria-selected="false">Commented code</button>
</div>"""
                panels_html = f"""<div class="code-panel" id="view-annotated" data-view="annotated" role="tabpanel">
  <div class="annotation-note">
    <span><strong>AI-assisted annotations</strong> — generated with the local <code>{esc(ann_version)}</code> model through the <code>freebsd-src-comment</code> annotator, aligned to the original source by line diff. Switch tabs for plain source or the full commented copy.</span>
    <a class="btn btn-small" href="#source">Plain source view</a>
  </div>
  {pager_ann}
  <div class="diff-view" role="table" aria-label="Source with side-by-side annotations">
{chr(10).join(rows)}
  </div>
  {pager_ann}
</div>
<div class="code-panel" id="view-source" data-view="source" role="tabpanel" hidden>
  {pager_src}
  <pre class="chroma code-block"><code>{source_spans}</code></pre>
  {pager_src}
</div>
<div class="code-panel" id="view-commented" data-view="commented" role="tabpanel" hidden>
  <div class="annotation-note">
    <span><strong>Commented code</strong> — the full annotated copy with comments inserted. Original code is preserved.</span>
    <button class="btn btn-small js-show-source" type="button">Plain source view</button>
  </div>
  {pager_com}
  <pre class="chroma code-block"><code>{commented_html}</code></pre>
  {pager_com}
</div>"""
            else:
                pager_src = build_pager(page, total_pages, line_info, p, "source")
                tabs_html = ""
                panels_html = f"""<div class="code-panel code-panel-single" id="view-source" data-view="source">
{pager_src}
<pre class="chroma code-block"><code>{source_spans}</code></pre>
{pager_src}
</div>"""

            footer_note = (
                f'Unmodified upstream FreeBSD 15.2 source mirrored in this repository · full upstream tree at <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a>.'
                if is_mirror
                else f'Port-specific/changed code · unmodified upstream FreeBSD 15.2 sources are mirrored under <code>sys/</code> or linked to <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a>.'
            )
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
    <span class="badge port">{esc(f["category"])}</span>
    {ann_badge}
    <span class="pill">{esc(f["lang"])}</span>
    <span class="pill">{f["lines"]:,} lines</span>
    <span class="pill">{human_bytes(f["size"])}</span>
    {ann_pill}
    {page_pill}
  </div>
</header>
{upstream_html}
{patch_note}
{tabs_html}
{panels_html}
<p class="muted page-note">{footer_note}</p>
"""
            title = Path(p).name + (f" (page {page})" if page > 1 else "")
            desc = (
                f"{p} — mirrored unmodified FreeBSD 15.2 source file in the Pico2BSD viewer."
                if is_mirror
                else f"{p} — port-specific source file in the Pico2BSD viewer."
            )
            out[page_rel] = render_page(page_root, title, "", body, desc)
    return out


def render_boot_page(
    boot: dict, local_paths: set[str], local_file_lines: dict[str, int]
) -> tuple[str, dict]:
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
        if path in local_paths:
            page = file_page_for_line(local_file_lines.get(path, 1), line)
            href = root_prefix(from_rel) + local_page_rel(path, page)
            if line:
                href += f"#L{line}"
            title = (
                f"{path}:{line} (mirrored upstream source in this viewer)"
                if path in UPSTREAM_MIRRORED
                else f"{path}:{line} (port source in this viewer)"
            )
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
                if ref["path"] in local_paths or not ref["path"].startswith("sys/"):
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
  <p class="page-lede">A real console boot of the final combined Pico2BSD image (FreeBSD {esc(boot["version"])} on core 0 + raw CYW43439 Ethernet bridge on core 1) in rp2350sim, presented like the console itself. Every line is collapsed by default; click a line to reveal its explanation and the port, mirrored upstream, or external upstream FreeBSD sources that produce it.</p>
  <div class="page-meta">
    <span class="pill">{line_count} console lines</span>
    <span class="pill">{ref_count} code references</span>
    <span class="pill">{stage_count} boot stages</span>
    <span class="pill">{esc(boot["arch"])} · FreeBSD {esc(boot["version"])}</span>
    <a class="pill" href="boot.html">Read the boot guide →</a>
  </div>
</header>

<section class="trace-metadata" aria-label="Capture details">
  <div class="trace-meta-grid">
    <div><span class="trace-meta-label">Capture date</span><strong>{esc(boot["captured"])}</strong></div>
    <div><span class="trace-meta-label">Kernel</span><code>{esc(boot["machine"])}</code></div>
    <div><span class="trace-meta-label">Image</span><code>{esc(boot["image"])}</code></div>
    <div><span class="trace-meta-label">Simulator / board</span><span>{esc(boot["firmware"])}</span></div>
    <div><span class="trace-meta-label">Reference files</span><strong>{len(ref_files)}</strong> <span class="muted">(port and mirrored refs open locally; other upstream refs open externally)</span></div>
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
  <p><strong>How to read this:</strong> this is the real console output of the final image captured from the simulator run above. Only two serial-buffer artifacts (a duplicated prefix on line 1 and a NUL byte before line 29) and blank lines around the console prompt were normalized; no boot messages were added, removed or reordered. Port and mirrored upstream references open this viewer at the exact line; other unmodified FreeBSD references open <a href="{UPSTREAM_HOME}" target="_blank" rel="noopener">freebsd-commented ↗</a> externally. The Web Demo runs the same firmware interactively.</p>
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

    # Collect local source files (port code + mirrored upstream sources).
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
    annotated_count = load_annotations(files)
    local_paths = {f["path"] for f in files}
    code_index = CodeIndex({f["path"]: f["text"] for f in files})

    # Search index: [path, annotated, lines, bytes] + [name, file, line, kind].
    search_index = {
        "files": [
            [f["path"], 1 if f.get("has_annotation") else 0, f["lines"], f["size"]]
            for f in files
        ],
        "symbols": code_index.search_symbols([f["path"] for f in files]),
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
    write_text(DIST / "files.annotated.html", render_files(files, only_annotated=True))
    write_text(DIST / "help.html", render_help(base_common("", "Help", "help")))
    local_file_lines = {f["path"]: f["lines"] for f in files}
    write_text(
        DIST / "boot.html",
        render_boot_guide(
            files,
            tuple(f["path"] for f in files),
            local_file_lines,
        ),
    )

    for rel, html_text in render_dir_pages(files).items():
        write_text(DIST / rel, html_text)
    for rel, html_text in render_file_pages(files, code_index).items():
        write_text(DIST / rel, html_text)

    boot_html, boot_stats = render_boot_page(boot, local_paths, local_file_lines)
    write_text(DIST / "boot-sequence.html", boot_html)

    mirror_count = sum(1 for f in files if f["path"] in UPSTREAM_MIRRORED)
    print(
        f"site: {len(files) - mirror_count} port + {mirror_count} mirrored upstream files, "
        f"{sum(f['lines'] for f in files)} lines, {annotated_count} annotated, "
        f"{len(search_index['symbols'])} symbols, "
        f"{boot_stats['line_count']} boot lines, {boot_stats['ref_count']} refs"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
