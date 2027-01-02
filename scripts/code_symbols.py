"""Lightweight C symbol, reference and variable-binding analyzer for the viewer.

This mirrors the markup contract used by freebsd-src-comment's highlighter:
  * definitions become clickable function/type/variable symbols with popovers
  * local/parameter/field definitions and uses share a `data-bind` id
The analyzer is intentionally heuristic (no tree-sitter/libclang dependency) so
the static site can be rebuilt in CI with only Python + Pygments.
"""
from __future__ import annotations

import bisect
import html
import re
from typing import Iterable

C_KEYWORDS = {
    "auto", "break", "case", "char", "const", "continue", "default", "do",
    "double", "else", "enum", "extern", "float", "for", "goto", "if",
    "inline", "int", "long", "register", "restrict", "return", "short",
    "signed", "sizeof", "static", "struct", "switch", "typedef", "union",
    "unsigned", "void", "volatile", "while", "_Bool", "_Complex", "_Imaginary",
    "__inline", "__inline__", "__restrict", "__restrict__", "__const",
    "__volatile", "__signed", "__signed__", "__typeof__", "typeof",
    "_Static_assert", "static_assert", "asm", "__asm", "__asm__",
}

STORAGE_QUALS = {
    "static", "extern", "const", "volatile", "restrict", "register", "auto",
    "inline", "__inline", "__inline__", "__const", "__volatile", "__restrict",
    "__restrict__", "__unused", "__packed", "__aligned", "__dead2", "__pure2",
    "__printflike", "__printf0like", "__always_inline", "_Thread_local",
    "_Noreturn", "__no_inline_not_in_flash_func", "__attribute__", "__attribute",
    "__declspec", "__section", "__used", "__weak", "__maybe_unused",
}

BASE_TYPE_WORDS = {
    "void", "char", "short", "int", "long", "float", "double", "signed",
    "unsigned", "_Bool", "bool", "_Complex", "_Imaginary", "__int128",
}

TYPE_KEYWORDS = {"struct", "union", "enum"}

BASIC_TYPEDEF_NAMES = {
    "bool", "size_t", "ssize_t", "ptrdiff_t", "intptr_t", "uintptr_t",
    "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t",
    "int64_t", "uint64_t", "u_char", "u_short", "u_int", "u_long",
    "u_int8_t", "u_int16_t", "u_int32_t", "u_int64_t", "caddr_t",
    "off_t", "pid_t", "uid_t", "gid_t", "time_t", "clock_t", "va_list",
    "vm_offset_t", "vm_size_t", "vm_paddr_t", "vim_paddr_t",
    "boolean_t", "register_t", "sbintime_t", "if_t", "ifaddr_t",
}

ATTR_PREFIXES = ("__", "_Alignas")
ATTR_NAMES = {
    "__attribute__", "__attribute", "__asm", "__asm__", "__declspec",
    "__aligned", "__section", "__unused", "__packed", "__dead2", "__pure2",
    "__printflike", "__printf0like", "__always_inline", "__used", "__weak",
    "__maybe_unused", "__no_inline_not_in_flash_func",
}

CONTROL_START = {
    "return", "if", "else", "for", "while", "do", "switch", "case",
    "default", "goto", "break", "continue", "sizeof", "typeof",
    "__typeof__", "_Static_assert", "static_assert", "asm", "__asm", "__asm__",
}

COMMON_TYPE_SUFFIX = ("_t", "_tag")

_IDENT_RE = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")


class Token:
    __slots__ = ("kind", "text", "start", "end", "line", "col")

    def __init__(self, kind: str, text: str, start: int, end: int, line: int, col: int):
        self.kind = kind
        self.text = text
        self.start = start
        self.end = end
        self.line = line
        self.col = col

    def __repr__(self) -> str:  # pragma: no cover - debugging aid
        return f"Token({self.kind},{self.text!r},{self.line}:{self.col})"


class Symbol:
    __slots__ = (
        "kind", "name", "path", "line", "col", "offset", "end_offset",
        "end_line", "header_line", "signature", "static", "parent", "bind_id",
        "scope_start", "scope_end",
    )

    def __init__(
        self,
        kind: str,
        name: str,
        path: str,
        line: int,
        col: int,
        offset: int,
        end_offset: int,
        signature: str = "",
        *,
        end_line: int = 0,
        header_line: int = 0,
        static: bool = False,
        parent: str = "",
        bind_id: str = "",
        scope_start: int = 0,
        scope_end: int = 0,
    ) -> None:
        self.kind = kind
        self.name = name
        self.path = path
        self.line = line
        self.col = col
        self.offset = offset
        self.end_offset = end_offset
        self.end_line = end_line or line
        self.header_line = header_line or line
        self.signature = signature
        self.static = static
        self.parent = parent
        self.bind_id = bind_id
        self.scope_start = scope_start
        self.scope_end = scope_end

    @property
    def scope_span(self) -> int:
        return self.scope_end - self.scope_start


class MacroDef:
    __slots__ = ("name", "offset", "line", "col", "signature")

    def __init__(self, name: str, offset: int, line: int, col: int, signature: str):
        self.name = name
        self.offset = offset
        self.line = line
        self.col = col
        self.signature = signature


class FileAnalysis:
    def __init__(self, path: str, source: str):
        self.path = path
        self.source = source
        self.line_starts: list[int] = [0]
        for m in re.finditer("\n", source):
            self.line_starts.append(m.end())
        self.tokens: list[Token] = []
        self.match: dict[int, int] = {}
        self.macros: list[MacroDef] = []
        self.functions: list[Symbol] = []
        self.types: list[Symbol] = []
        self.typedefs: list[Symbol] = []
        self.globals: list[Symbol] = []
        self.fields: list[Symbol] = []
        self.bind_defs: list[Symbol] = []
        self.function_def_offsets: set[int] = set()
        self.function_lines: set[int] = set()
        self.function_bodies: dict[int, tuple[int, int]] = {}
        self.self_def_offsets: set[int] = set()
        self.field_def_offsets: set[int] = set()
        self._parse()

    def pos(self, offset: int) -> tuple[int, int]:
        idx = bisect.bisect_right(self.line_starts, offset) - 1
        if idx < 0:
            idx = 0
        return idx + 1, offset - self.line_starts[idx] + 1

    def text_between(self, start_off: int, end_off: int) -> str:
        s = self.source[start_off:end_off]
        return re.sub(r"\s+", " ", s).strip()

    def _parse(self) -> None:
        self._tokenize()
        self._build_matches()
        for mdef in self.macros:
            sym = Symbol(
                "macro", mdef.name, self.path, mdef.line, mdef.col,
                mdef.offset, mdef.offset + len(mdef.name), mdef.signature,
            )
            self.types.append(sym)  # macros stored alongside search symbols
        self._parse_top()
        self._parse_locals_all()

    # -------------------------------------------------------------- tokenizer
    def _tokenize(self) -> None:
        src = self.source
        n = len(src)
        i = 0
        toks = self.tokens
        macros = self.macros

        def line_col(off: int) -> tuple[int, int]:
            return self.pos(off)

        while i < n:
            c = src[i]
            if c in " \t\r\f\v":
                i += 1
                continue
            if c == "\n":
                i += 1
                continue
            if c == "/" and i + 1 < n and src[i + 1] == "/":
                nl = src.find("\n", i + 2)
                i = n if nl < 0 else nl
                continue
            if c == "/" and i + 1 < n and src[i + 1] == "*":
                end = src.find("*/", i + 2)
                i = n if end < 0 else end + 2
                continue
            if c == "#" and self._at_line_start(i):
                start = i
                while i < n:
                    nl = src.find("\n", i)
                    if nl < 0:
                        nl = n
                    line = src[i:nl]
                    cont = line.rstrip(" \t\r").endswith("\\")
                    i = nl
                    if i < n:
                        i += 1
                    if not cont:
                        break
                seg = src[start:i]
                m = re.match(r"#\s*define\s+([A-Za-z_][A-Za-z0-9_]*)", seg)
                if m:
                    name = m.group(1)
                    noff = start + m.start(1)
                    lno, col = line_col(noff)
                    sig = re.sub(r"\s+", " ", seg.strip()).rstrip("\\ ").strip()
                    macros.append(MacroDef(name, noff, lno, col, sig[:300]))
                continue
            if c in ("'", '"'):
                quote = c
                i += 1
                while i < n:
                    ch = src[i]
                    if ch == "\\":
                        i += 2
                        continue
                    i += 1
                    if ch == quote:
                        break
                continue
            if c.isalpha() or c == "_":
                j = i + 1
                while j < n and (src[j].isalnum() or src[j] == "_"):
                    j += 1
                text = src[i:j]
                lno, col = line_col(i)
                toks.append(Token("id", text, i, j, lno, col))
                i = j
                continue
            if c.isdigit():
                j = i + 1
                while j < n and (src[j].isalnum() or src[j] in "._"):
                    j += 1
                i = j
                continue
            if c == "-" and i + 1 < n and src[i + 1] == ">":
                lno, col = line_col(i)
                toks.append(Token("op", "->", i, i + 2, lno, col))
                i += 2
                continue
            if c == "." and i + 2 < n and src[i:i + 3] == "...":
                lno, col = line_col(i)
                toks.append(Token("op", "...", i, i + 3, lno, col))
                i += 3
                continue
            lno, col = line_col(i)
            toks.append(Token("op", c, i, i + 1, lno, col))
            i += 1

    def _at_line_start(self, off: int) -> bool:
        ls = self.line_starts[bisect.bisect_right(self.line_starts, off) - 1]
        return self.source[ls:off].strip() == ""

    def _build_matches(self) -> None:
        stacks: dict[str, list[int]] = {"(": [], "[": [], "{": []}
        pairs = {")": "(", "]": "[", "}": "{"}
        for idx, t in enumerate(self.tokens):
            if t.text in stacks:
                stacks[t.text].append(idx)
            elif t.text in pairs:
                st = stacks[pairs[t.text]]
                if st:
                    o = st.pop()
                    self.match[o] = idx
                    self.match[idx] = o

    # --------------------------------------------------------------- helpers
    def _split_top(self, start: int, end: int, sep: str = ",") -> list[tuple[int, int]]:
        toks = self.tokens
        out: list[tuple[int, int]] = []
        seg = start
        par = brk = brc = 0
        for i in range(start, end):
            tx = toks[i].text
            if tx == "(":
                par += 1
            elif tx == ")":
                par = max(0, par - 1)
            elif tx == "[":
                brk += 1
            elif tx == "]":
                brk = max(0, brk - 1)
            elif tx == "{":
                brc += 1
            elif tx == "}":
                brc = max(0, brc - 1)
            elif tx == sep and par == 0 and brk == 0 and brc == 0:
                out.append((seg, i))
                seg = i + 1
        if seg < end:
            out.append((seg, end))
        return out

    def _parse_type_end(self, start: int, end: int) -> int:
        toks = self.tokens
        pos = start
        consumed_any = False
        while pos < end:
            t = toks[pos]
            if t.kind != "id":
                break
            tx = t.text
            if tx in STORAGE_QUALS or tx in BASE_TYPE_WORDS or tx in ("bool", "_Bool"):
                pos += 1
                consumed_any = True
                if tx in ATTR_NAMES and pos < end and toks[pos].text == "(":
                    close = self.match.get(pos)
                    if close is not None and close < end:
                        pos = close + 1
                continue
            if tx in TYPE_KEYWORDS:
                pos += 1
                consumed_any = True
                if pos < end and toks[pos].kind == "id" and toks[pos].text not in C_KEYWORDS:
                    pos += 1
                continue
            if tx in ATTR_NAMES or tx.startswith("__"):
                pos += 1
                consumed_any = True
                if pos < end and toks[pos].text == "(":
                    close = self.match.get(pos)
                    if close is not None and close < end:
                        pos = close + 1
                continue
            # Heuristic for typedef names not defined in the local mirror.
            if not consumed_any or (pos + 1 < end):
                nxt = toks[pos + 1] if pos + 1 < end else None
                if nxt is not None:
                    if nxt.kind == "id" and nxt.text not in C_KEYWORDS:
                        # Two identifiers: first is a type name, second declarator.
                        pos += 1
                        consumed_any = True
                        continue
                    if nxt.text == "*":
                        # `foo_t *x` (or `foo_t *` in a parameter)
                        pos += 1
                        consumed_any = True
                        continue
                    if nxt.text == "(" and pos + 2 < end and toks[pos + 2].text == "*":
                        pos += 1
                        consumed_any = True
                        continue
            break
        return pos

    def _find_declarator_name(self, start: int, end: int) -> Token | None:
        toks = self.tokens
        # Cut off initializer / bitfield width.
        cut = end
        par = brk = 0
        for i in range(start, end):
            tx = toks[i].text
            if tx == "(":
                par += 1
            elif tx == ")":
                par = max(0, par - 1)
            elif tx == "[":
                brk += 1
            elif tx == "]":
                brk = max(0, brk - 1)
            elif par == 0 and brk == 0 and tx in ("=", ":"):
                cut = i
                break
        # Function-pointer/array declarator: pick the identifier inside (*name).
        i = start
        while i < cut:
            if toks[i].text == "(":
                close = self.match.get(i)
                if close is not None and close <= cut:
                    inner = range(i + 1, close)
                    seen_star = any(toks[k].text == "*" for k in inner)
                    if seen_star:
                        for k in inner:
                            t = toks[k]
                            if t.kind == "id" and t.text not in STORAGE_QUALS and t.text not in C_KEYWORDS:
                                return t
            i += 1
        for i in range(start, cut):
            t = toks[i]
            if t.kind != "id":
                continue
            if t.text in C_KEYWORDS or t.text in STORAGE_QUALS or t.text in ATTR_NAMES:
                continue
            return t
        return None

    def _looks_like_prototype(self, start: int, end: int) -> bool:
        toks = self.tokens
        i = start
        while i < end:
            t = toks[i]
            if t.kind == "id":
                if t.text in STORAGE_QUALS or t.text in BASE_TYPE_WORDS or t.text in TYPE_KEYWORDS:
                    i += 1
                    if i < end and toks[i].text == "(":
                        close = self.match.get(i)
                        if close is not None and close < end:
                            i = close + 1
                    continue
                # first declarator identifier
                if i + 1 < end and toks[i + 1].text == "(":
                    # Unless it is a function-pointer variable `(*name)`.
                    if i + 2 < end and toks[i + 2].text == "*":
                        return False
                    return True
                return False
            if t.text == "(" and i + 1 < end and toks[i + 1].text == "*":
                return False
            i += 1
        return False

    def _is_function_pointer_decl(self, start: int, end: int) -> bool:
        toks = self.tokens
        if start >= end:
            return False
        if toks[start].text == "(" and start + 1 < end and toks[start + 1].text == "*":
            return True
        return False

    def _parse_type_decl(self, start: int, end: int, *, kind: str, parent: str = "",
                         scope_start: int = 0, scope_end: int = 0,
                         is_global: bool = False, is_field: bool = False,
                         struct_type_end: int | None = None) -> None:
        toks = self.tokens
        if start >= end:
            return
        if struct_type_end is None:
            tstart = start
            type_end = self._parse_type_end(tstart, end)
        else:
            tstart = start
            type_end = struct_type_end
        if type_end >= end:
            return
        if toks[tstart].text == "extern" and not is_field:
            return
        decl_end = end
        signature = self.text_between(toks[tstart].start, toks[end - 1].end)
        if len(signature) > 320:
            signature = signature[:317] + "..."
        for seg_start, seg_end in self._split_top(type_end, decl_end, ","):
            if seg_start >= seg_end:
                continue
            if seg_start < decl_end and toks[seg_start].text in C_KEYWORDS and toks[seg_start].text not in ("struct", "union", "enum"):
                continue
            if not is_field and not self._is_function_pointer_decl(seg_start, seg_end):
                if self._looks_like_prototype(seg_start, seg_end):
                    continue
            name_tok = self._find_declarator_name(seg_start, seg_end)
            if name_tok is None:
                continue
            name = name_tok.text
            if name in C_KEYWORDS or name in STORAGE_QUALS:
                continue
            if is_field:
                bind_id = f"field:{self.path}:{name_tok.line}:{name}"
                sym = Symbol(
                    "field", name, self.path, name_tok.line, name_tok.col,
                    name_tok.start, name_tok.end, signature,
                    parent=parent, bind_id=bind_id,
                )
                self.fields.append(sym)
                self.field_def_offsets.add(name_tok.start)
                self.self_def_offsets.add(name_tok.start)
                continue
            bind_id = f"v{name_tok.line}:{name_tok.col}:{name}"
            if kind == "param":
                sym = Symbol(
                    "param", name, self.path, name_tok.line, name_tok.col,
                    name_tok.start, name_tok.end, signature,
                    bind_id=bind_id, scope_start=scope_start, scope_end=scope_end,
                )
                self.bind_defs.append(sym)
                self.self_def_offsets.add(name_tok.start)
                continue
            if is_global:
                static = any(toks[k].text == "static" for k in range(tstart, type_end))
                sym = Symbol(
                    "variable", name, self.path, name_tok.line, name_tok.col,
                    name_tok.start, name_tok.end, signature,
                    static=static, bind_id=bind_id,
                    scope_start=0, scope_end=len(self.source),
                )
                self.globals.append(sym)
                self.bind_defs.append(sym)
                self.self_def_offsets.add(name_tok.start)
            else:
                sym = Symbol(
                    "variable", name, self.path, name_tok.line, name_tok.col,
                    name_tok.start, name_tok.end, signature,
                    bind_id=bind_id, scope_start=scope_start, scope_end=scope_end,
                )
                self.bind_defs.append(sym)
                self.self_def_offsets.add(name_tok.start)

    def _parse_typedef(self, start: int, end: int, *, trailing_only: bool = False) -> None:
        toks = self.tokens
        if start >= end:
            return
        if not trailing_only:
            if toks[start].text != "typedef":
                return
            type_end = self._parse_type_end(start + 1, end)
        else:
            type_end = start
        if type_end >= end:
            return
        signature = self.text_between(toks[start].start, toks[end - 1].end)
        if len(signature) > 320:
            signature = signature[:317] + "..."
        for seg_start, seg_end in self._split_top(type_end, end, ","):
            name_tok = self._find_declarator_name(seg_start, seg_end)
            if name_tok is None:
                continue
            if name_tok.text in C_KEYWORDS or name_tok.text in STORAGE_QUALS:
                continue
            sym = Symbol(
                "typedef", name_tok.text, self.path, name_tok.line, name_tok.col,
                name_tok.start, name_tok.end, signature,
            )
            self.typedefs.append(sym)
            self.self_def_offsets.add(name_tok.start)

    def _struct_header_info(self, start: int, end: int) -> tuple[str, int | None, str] | None:
        toks = self.tokens
        s_idx = None
        for i in range(start, end):
            if toks[i].kind == "id" and toks[i].text in TYPE_KEYWORDS:
                s_idx = i
                break
        if s_idx is None:
            return None
        # Before the struct keyword, only typedef/storage/qualifiers/attributes.
        for i in range(start, s_idx):
            t = toks[i]
            if t.kind != "id":
                return None
            if t.text == "typedef" or t.text in STORAGE_QUALS or t.text in BASE_TYPE_WORDS or t.text in ATTR_NAMES or t.text.startswith("__"):
                continue
            return None
        kind = toks[s_idx].text
        tag_idx = None
        pos = s_idx + 1
        if pos < end and toks[pos].kind == "id" and toks[pos].text not in C_KEYWORDS:
            tag_idx = pos
            pos += 1
        # After the tag, only attribute-ish tokens are allowed before '{'.
        while pos < end:
            t = toks[pos]
            if t.kind == "id" and (t.text in ATTR_NAMES or t.text.startswith("__") or t.text in STORAGE_QUALS):
                pos += 1
                if pos < end and toks[pos].text == "(":
                    close = self.match.get(pos)
                    if close is not None and close < end:
                        pos = close + 1
                continue
            return None
        tag_name = toks[tag_idx].text if tag_idx is not None else ""
        return kind, tag_idx, tag_name

    def _parse_fields(self, start: int, end: int, parent: str) -> None:
        toks = self.tokens
        i = start
        while i < end:
            if toks[i].text == ";":
                i += 1
                continue
            j = i
            par = brk = 0
            while j < end:
                tx = toks[j].text
                if tx == "(":
                    par += 1
                elif tx == ")":
                    par = max(0, par - 1)
                elif tx == "[":
                    brk += 1
                elif tx == "]":
                    brk = max(0, brk - 1)
                elif par == 0 and brk == 0 and tx in (";", "{"):
                    break
                j += 1
            if j >= end:
                break
            if toks[j].text == "{":
                # Nested anonymous/named struct/union/enum definition.
                close = self.match.get(j)
                if close is None or close >= end:
                    break
                info = self._struct_header_info(i, j)
                if info:
                    kind, tag_idx, tag_name = info
                    if tag_idx is not None:
                        nt = toks[tag_idx]
                        self.types.append(Symbol(
                            kind, tag_name, self.path, nt.line, nt.col,
                            nt.start, nt.end, self.text_between(toks[i].start, toks[j].start),
                        ))
                        self.self_def_offsets.add(nt.start)
                    self._parse_fields(j + 1, close, tag_name or parent)
                # trailing declarator after nested struct body until ';'
                k = close + 1
                while k < end and toks[k].text != ";":
                    k += 1
                if k > close + 1:
                    # field declarators after anonymous/nested body
                    self._parse_type_decl(close + 1, k, kind="field", parent=tag_name or parent,
                                          is_field=True, struct_type_end=close + 1)
                i = k + 1
                continue
            self._parse_type_decl(i, j, kind="field", parent=parent, is_field=True)
            i = j + 1

    # ------------------------------------------------------------ top-level
    def _parse_top(self) -> None:
        toks = self.tokens
        n = len(toks)
        i = 0
        while i < n:
            t = toks[i]
            if t.text in (";", "}"):
                i += 1
                continue
            j = i
            par = brk = 0
            equ = False
            body_open = None
            while j < n:
                tx = toks[j].text
                if tx == "(":
                    par += 1
                elif tx == ")":
                    par = max(0, par - 1)
                elif tx == "[":
                    brk += 1
                elif tx == "]":
                    brk = max(0, brk - 1)
                elif par == 0 and brk == 0:
                    if tx == "=":
                        equ = True
                    elif tx == "{":
                        if equ:
                            close = self.match.get(j)
                            if close is None:
                                j += 1
                                continue
                            j = close + 1
                            continue
                        body_open = j
                        break
                    elif tx == ";":
                        break
                j += 1
            if j >= n:
                break
            if toks[j].text == ";":
                self._parse_top_semicolon(i, j)
                i = j + 1
                continue
            # body_open at j
            info = self._struct_header_info(i, j)
            if info is not None:
                close = self.match.get(j)
                if close is None:
                    i = j + 1
                    continue
                kind, tag_idx, tag_name = info
                if toks[i].text == "typedef" or any(toks[k].text == "typedef" for k in range(i, j)):
                    header_sig = self.text_between(toks[i].start, toks[j].start)
                    if tag_idx is not None:
                        nt = toks[tag_idx]
                        self.types.append(Symbol(kind, tag_name, self.path, nt.line, nt.col,
                                                 nt.start, nt.end, header_sig,
                                                 end_line=toks[close].line))
                        self.self_def_offsets.add(nt.start)
                    k = close + 1
                    while k < n and toks[k].text != ";":
                        k += 1
                    self._parse_typedef(close + 1, k, trailing_only=True) if k > close + 1 else None
                    self._parse_fields(j + 1, close, tag_name)
                    i = k + 1 if k < n else close + 1
                    continue
                # struct/union/enum definition with no typedef
                if tag_idx is not None:
                    nt = toks[tag_idx]
                    header_sig = self.text_between(toks[i].start, toks[j].start)
                    self.types.append(Symbol(kind, tag_name, self.path, nt.line, nt.col,
                                             nt.start, nt.end, header_sig,
                                             end_line=toks[close].line))
                    self.self_def_offsets.add(nt.start)
                self._parse_fields(j + 1, close, tag_name)
                # optional trailing variables `struct foo { ... } var;`
                k = close + 1
                while k < n and toks[k].text != ";":
                    k += 1
                if k > close + 1:
                    self._parse_type_decl(close + 1, k, kind="variable", is_global=True,
                                          struct_type_end=close + 1)
                i = k + 1 if k < n else close + 1
                continue
            fn = self._function_header(i, j)
            if fn is not None:
                name_idx, paren_open, paren_close = fn
                close = self.match.get(j)
                if close is not None:
                    self._parse_function(i, j, name_idx, paren_open, paren_close, j, close)
                    i = close + 1
                    continue
            close = self.match.get(j)
            i = (close + 1) if close is not None else j + 1

    def _parse_top_semicolon(self, start: int, end: int) -> None:
        toks = self.tokens
        if start >= end:
            return
        if toks[start].text == "typedef":
            self._parse_typedef(start, end)
            return
        self._parse_type_decl(start, end, kind="variable", is_global=True)

    def _function_header(self, start: int, end: int) -> tuple[int, int, int] | None:
        toks = self.tokens
        candidate = None
        par = brk = 0
        for i in range(start, end):
            t = toks[i]
            tx = t.text
            if tx == "(":
                if par == 0 and brk == 0 and i > start:
                    prev = toks[i - 1]
                    if prev.kind == "id" and prev.text not in C_KEYWORDS and prev.text not in ATTR_NAMES and prev.text not in STORAGE_QUALS:
                        close = self.match.get(i)
                        if close is not None and close < end:
                            candidate = (i - 1, i, close)
                    elif prev.text == ")":
                        prev_open = self.match.get(i - 1)
                        if prev_open is not None and prev_open > start:
                            wrapper = toks[prev_open - 1]
                            if wrapper.kind == "id" and (
                                wrapper.text in ATTR_NAMES or wrapper.text in STORAGE_QUALS
                            ):
                                inner_ids = [
                                    k for k in range(prev_open + 1, i - 1)
                                    if toks[k].kind == "id"
                                ]
                                if len(inner_ids) == 1:
                                    close = self.match.get(i)
                                    if close is not None and close < end:
                                        candidate = (inner_ids[0], i, close)
                par += 1
            elif tx == ")":
                par = max(0, par - 1)
            elif tx == "[":
                brk += 1
            elif tx == "]":
                brk = max(0, brk - 1)
        return candidate

    def _parse_function(self, header_start: int, body_open: int, name_idx: int,
                        paren_open: int, paren_close: int, brace_open: int,
                        brace_close: int) -> None:
        toks = self.tokens
        nt = toks[name_idx]
        header_sig = self.text_between(toks[header_start].start, toks[brace_open].start)
        if len(header_sig) > 320:
            header_sig = header_sig[:317] + "..."
        static = any(toks[k].text == "static" for k in range(header_start, name_idx))
        sym = Symbol(
            "function", nt.text, self.path, nt.line, nt.col, nt.start, nt.end,
            header_sig,
            end_line=toks[brace_close].line,
            header_line=toks[header_start].line,
            static=static,
        )
        self.functions.append(sym)
        self.function_def_offsets.add(nt.start)
        self.function_lines.add(nt.line)
        self.function_bodies[nt.start] = (brace_open, brace_close)
        self.self_def_offsets.add(nt.start)
        scope_start = toks[header_start].start
        scope_end = toks[brace_close].end
        # Parameters.
        if paren_close > paren_open + 1:
            for pstart, pend in self._split_top(paren_open + 1, paren_close, ","):
                if pstart >= pend:
                    continue
                if pend - pstart == 1 and toks[pstart].text in ("void", "..."):
                    continue
                if any(toks[k].text in (".", "..") or toks[k].text == "..." for k in range(pstart, pend)):
                    pass
                type_end = self._parse_type_end(pstart, pend)
                if type_end >= pend:
                    continue
                self._parse_type_decl(pstart, pend, kind="param",
                                      scope_start=scope_start, scope_end=scope_end)

    # ---------------------------------------------------------------- locals
    def _parse_locals_all(self) -> None:
        for sym in list(self.functions):
            body = self.function_bodies.get(sym.offset)
            if body is None:
                continue
            self._parse_locals_body(body[0], body[1])

    def _current_scope(self, stack: list[tuple[int, int]]) -> tuple[int, int]:
        o, c = stack[-1]
        return self.tokens[o].start, self.tokens[c].end

    def _looks_like_decl(self, i: int, end: int, known_types: set[str]) -> bool:
        toks = self.tokens
        t = toks[i]
        if t.kind != "id" or t.text in CONTROL_START or t.text in C_KEYWORDS and t.text not in (
            "const", "volatile", "static", "register", "auto", "struct", "union", "enum",
            "int", "char", "short", "long", "float", "double", "signed", "unsigned",
            "void", "bool", "_Bool",
        ):
            return False
        tx = t.text
        if tx in ("const", "volatile", "static", "register", "auto", "struct", "union", "enum",
                  "int", "char", "short", "long", "float", "double", "signed", "unsigned",
                  "void", "bool", "_Bool"):
            return True
        if tx in known_types or tx in BASIC_TYPEDEF_NAMES or tx.endswith(COMMON_TYPE_SUFFIX):
            return True
        if i + 1 >= end:
            return False
        nxt = toks[i + 1]
        if nxt.kind == "id" and nxt.text not in C_KEYWORDS and nxt.text not in CONTROL_START:
            return True
        if nxt.text == "*" and i + 2 < end and toks[i + 2].kind == "id":
            after = toks[i + 3].text if i + 3 < end else ""
            if after in (";", "=", ",", "[", ")"):
                return True
        if nxt.text == "(" and i + 2 < end and toks[i + 2].text == "*":
            return True
        return False

    def _find_decl_semicolon(self, start: int, limit: int) -> int:
        toks = self.tokens
        par = brk = 0
        j = start
        while j < limit:
            tx = toks[j].text
            if tx == "(":
                par += 1
            elif tx == ")":
                par = max(0, par - 1)
            elif tx == "[":
                brk += 1
            elif tx == "]":
                brk = max(0, brk - 1)
            elif tx == "{" and par == 0 and brk == 0:
                close = self.match.get(j)
                if close is not None and close < limit:
                    j = close + 1
                    continue
            elif tx == ";" and par == 0 and brk == 0:
                return j
            j += 1
        return limit

    def _parse_locals_body(self, body_open: int, body_close: int) -> None:
        toks = self.tokens
        known_types = {td.name for td in self.typedefs} | BASIC_TYPEDEF_NAMES
        stack: list[tuple[int, int]] = [(body_open, body_close)]
        i = body_open + 1
        stmt_start = True
        while i < body_close:
            t = toks[i]
            if t.text == "{":
                close = self.match.get(i)
                if close is None or close > body_close:
                    i += 1
                    continue
                stack.append((i, close))
                i += 1
                stmt_start = True
                continue
            if t.text == "}":
                if len(stack) > 1:
                    stack.pop()
                i += 1
                stmt_start = True
                continue
            if t.text == ";":
                i += 1
                stmt_start = True
                continue
            if stmt_start and t.text == "for" and i + 1 < body_close and toks[i + 1].text == "(":
                open_i = i + 1
                close_i = self.match.get(open_i)
                if close_i is not None and close_i < body_close:
                    semi = self._find_decl_semicolon_oneline(open_i + 1, close_i)
                    if semi < close_i and self._looks_like_decl(open_i + 1, close_i, known_types):
                        # Scope spans the for statement body.
                        loop_start = toks[open_i].start
                        after = close_i + 1
                        if after < body_close and toks[after].text == "{":
                            end_brace = self.match.get(after)
                            loop_end = toks[end_brace].end if end_brace is not None else toks[close_i].end
                        else:
                            k = after
                            while k < body_close and toks[k].text != ";":
                                k += 1
                            loop_end = toks[k].end if k < body_close else toks[close_i].end
                        self._parse_type_decl(open_i + 1, semi, kind="variable",
                                              scope_start=loop_start, scope_end=loop_end)
                    i = close_i + 1
                    stmt_start = True
                    continue
            if stmt_start and t.text in ("case", "default"):
                j = i + 1
                while j < body_close and toks[j].text != ":":
                    j += 1
                i = j + 1
                stmt_start = True
                continue
            if stmt_start and t.kind == "id" and i + 1 < body_close and toks[i + 1].text == ":":
                i += 2
                stmt_start = True
                continue
            if stmt_start and self._looks_like_decl(i, body_close, known_types):
                semi = self._find_decl_semicolon(i, body_close)
                if semi < body_close:
                    scope_start, scope_end = self._current_scope(stack)
                    self._parse_type_decl(i, semi, kind="variable",
                                          scope_start=scope_start, scope_end=scope_end)
                    i = semi + 1
                    stmt_start = True
                    continue
            i += 1
            stmt_start = False

    def _find_decl_semicolon_oneline(self, start: int, limit: int) -> int:
        toks = self.tokens
        par = brk = 0
        for j in range(start, limit):
            tx = toks[j].text
            if tx == "(":
                par += 1
            elif tx == ")":
                par = max(0, par - 1)
            elif tx == "[":
                brk += 1
            elif tx == "]":
                brk = max(0, brk - 1)
            elif tx == ";" and par == 0 and brk == 0:
                return j
        return limit


def _attr_escape(s: str) -> str:
    return html.escape(s, quote=True).replace("\n", "&#10;")


def _collapse(s: str, limit: int = 320) -> str:
    s = re.sub(r"\s+", " ", s).strip()
    return s if len(s) <= limit else s[: limit - 3] + "..."


class Decoration:
    __slots__ = ("kind", "href", "popover", "bind_id", "bind_kind", "start", "end")

    def __init__(self, kind: str, href: str = "", popover: str = "",
                 bind_id: str = "", bind_kind: str = ""):
        self.kind = kind  # bind_def | sym_def | sym_use
        self.href = href
        self.popover = popover
        self.bind_id = bind_id
        self.bind_kind = bind_kind
        self.start = 0
        self.end = 0

    def render(self, text: str) -> str:
        esc_text = html.escape(text)
        if self.kind == "bind_def":
            attrs = f' data-bind="{_attr_escape(self.bind_id)}" data-bind-kind="def"'
            return f'<span class="bind-def"{attrs}>{esc_text}</span>'
        cls = "ref sym-ref"
        attrs = ""
        if self.bind_id:
            cls += " bind-use"
            attrs += (
                f' data-bind="{_attr_escape(self.bind_id)}"'
                ' data-bind-kind="use"'
            )
        out = f'<a class="{cls}" href="{html.escape(self.href, quote=True)}"'
        if self.popover:
            out += f' data-pop="{_attr_escape(self.popover)}"'
        out += attrs + f">{esc_text}</a>"
        return out


class CodeIndex:
    """Cross-file symbol table and per-file decoration builder."""

    def __init__(self, sources: dict[str, str]):
        self.analyses: dict[str, FileAnalysis] = {}
        for path, source in sources.items():
            if path.endswith((".c", ".h")):
                try:
                    self.analyses[path] = FileAnalysis(path, source)
                except Exception:
                    # Never let heuristic parsing break the static site.
                    self.analyses[path] = FileAnalysis.__new__(FileAnalysis)
        # Use a fresh analyzer for the base attrs if an exception happened.
        self.analyses = {p: a for p, a in self.analyses.items() if hasattr(a, "tokens")}
        self.functions_by_name: dict[str, list[Symbol]] = {}
        self.types_by_key: dict[tuple[str, str], list[Symbol]] = {}
        self.typedefs_by_name: dict[str, list[Symbol]] = {}
        self.macros_by_name: dict[str, list[Symbol]] = {}
        self.globals_by_name: dict[str, list[Symbol]] = {}
        self.fields_by_name: dict[str, list[Symbol]] = {}
        for path, an in self.analyses.items():
            for f in an.functions:
                self.functions_by_name.setdefault(f.name, []).append(f)
            for t in an.types:
                if t.kind in TYPE_KEYWORDS:
                    self.types_by_key.setdefault((t.kind, t.name), []).append(t)
                elif t.kind == "macro":
                    self.macros_by_name.setdefault(t.name, []).append(t)
            for td in an.typedefs:
                self.typedefs_by_name.setdefault(td.name, []).append(td)
            for g in an.globals:
                self.globals_by_name.setdefault(g.name, []).append(g)
            for fld in an.fields:
                self.fields_by_name.setdefault(fld.name, []).append(fld)

    def function_lines(self, path: str) -> set[int]:
        an = self.analyses.get(path)
        return an.function_lines if an else set()

    def search_symbols(self, file_order: list[str]) -> list[list]:
        file_index = {p: i for i, p in enumerate(file_order)}
        kinds = {"function": 0, "struct": 1, "union": 2, "enum": 3, "typedef": 4}
        out: list[list] = []
        for path, an in self.analyses.items():
            if path not in file_index:
                continue
            idx = file_index[path]
            for f in an.functions:
                out.append([f.name, idx, f.line, kinds["function"]])
            for t in an.types:
                if t.kind in kinds and t.kind != "function":
                    out.append([t.name, idx, t.line, kinds[t.kind]])
            for td in an.typedefs:
                out.append([td.name, idx, td.line, kinds["typedef"]])
        out.sort(key=lambda s: (s[0].lower(), s[1], s[2]))
        return out

    def _pick(self, candidates: list[Symbol], path: str, *, static_ok: bool = True) -> Symbol | None:
        if not candidates:
            return None
        same = [c for c in candidates if c.path == path]
        if static_ok and same:
            return sorted(same, key=lambda c: (c.line, c.col))[0]
        nonstatic = [c for c in candidates if not c.static]
        if nonstatic:
            return sorted(nonstatic, key=lambda c: (c.path, c.line, c.col))[0]
        if same:
            return sorted(same, key=lambda c: (c.line, c.col))[0]
        return None

    def decorations_for(
        self,
        path: str,
        root: str,
        file_lines: dict[str, int],
        local_paths: tuple[str, ...] | None = None,
        href_builder=None,
    ) -> dict[int, Decoration]:
        an = self.analyses.get(path)
        if an is None:
            return {}
        toks = an.tokens
        decos: dict[int, Decoration] = {}

        def target_href(tpath: str, line: int, fn: bool = False) -> str:
            if href_builder is not None:
                return href_builder(tpath, line, fn)
            return f"#{'fn-' if fn else 'L'}{line}"

        def symbol_popover(sym: Symbol, label: str) -> str:
            lines = [f"{label} {sym.name}"]
            if sym.kind == "field" and sym.parent:
                lines[0] = f"field {sym.name} (struct {sym.parent})"
            lines.append(f"{sym.path}:{sym.line}")
            if sym.signature:
                lines.append(_collapse(sym.signature))
            return "\n".join(lines)

        def sym_use(sym: Symbol, *, bind_id: str = "") -> Decoration:
            is_fn = sym.kind == "function"
            if is_fn:
                label = "function"
            elif sym.kind == "field":
                label = "field"
            elif sym.kind in TYPE_KEYWORDS:
                label = sym.kind
            elif sym.kind == "typedef":
                label = "typedef"
            elif sym.kind == "macro":
                label = "macro"
            else:
                label = "variable"
            return Decoration(
                "sym_use",
                href=target_href(sym.path, sym.line, fn=is_fn),
                popover=symbol_popover(sym, label),
                bind_id=bind_id,
                bind_kind="use" if bind_id else "",
            )

        # File-local binding definitions.
        bind_by_offset: dict[int, Symbol] = {}
        bind_by_name: dict[str, list[Symbol]] = {}
        for b in an.bind_defs:
            bind_by_offset[b.offset] = b
            bind_by_name.setdefault(b.name, []).append(b)
        field_by_offset: dict[int, Symbol] = {f.offset: f for f in an.fields}
        field_by_name: dict[str, list[Symbol]] = {}
        for fld in an.fields:
            field_by_name.setdefault(fld.name, []).append(fld)
        self_def_offsets = an.self_def_offsets
        function_def_offsets = an.function_def_offsets
        macro_def_offsets = {m.offset: m for m in an.macros}

        def resolve_binding(name: str, pos: int) -> Symbol | None:
            cands = bind_by_name.get(name)
            if not cands:
                return None
            best = None
            best_span = None
            for c in cands:
                if pos <= c.end_offset:
                    continue
                if pos < c.scope_start or pos > c.scope_end:
                    continue
                span = c.scope_span
                if best is None or span < best_span or (span == best_span and c.offset > best.offset):
                    best = c
                    best_span = span
            return best

        def resolve_field(name: str, pos: int) -> Symbol | None:
            same = field_by_name.get(name, [])
            if len(same) == 1:
                return same[0]
            if len(same) > 1:
                # Prefer the closest preceding field declaration in this file.
                before = [f for f in same if f.offset < pos]
                if before:
                    return max(before, key=lambda f: f.offset)
                return same[0]
            gl = self.fields_by_name.get(name, [])
            if len(gl) == 1:
                return gl[0]
            return None

        def prev_token(idx: int) -> Token | None:
            return toks[idx - 1] if idx > 0 else None

        for idx, t in enumerate(toks):
            if t.kind != "id":
                continue
            name = t.text
            if name in C_KEYWORDS or name in STORAGE_QUALS or name.startswith("__"):
                # __-prefixed project macros/types are handled by symbol maps below.
                if name not in self.macros_by_name and name not in self.typedefs_by_name:
                    continue
            prev = prev_token(idx)

            # Definition tokens.
            if t.start in bind_by_offset:
                b = bind_by_offset[t.start]
                if b.kind == "variable" or b.kind == "param":
                    decos[t.start] = Decoration(
                        "bind_def",
                        bind_id=b.bind_id,
                        bind_kind="def",
                    )
                continue
            if t.start in field_by_offset:
                fld = field_by_offset[t.start]
                decos[t.start] = Decoration(
                    "bind_def",
                    bind_id=fld.bind_id,
                    bind_kind="def",
                )
                continue
            if t.start in function_def_offsets:
                # Function definitions link to their own #fn- anchor.
                fn_sym = None
                for fs in an.functions:
                    if fs.offset == t.start:
                        fn_sym = fs
                        break
                if fn_sym is not None:
                    decos[t.start] = Decoration(
                        "sym_def",
                        href=target_href(an.path, fn_sym.line, fn=True),
                    )
                continue
            if t.start in self_def_offsets:
                continue

            # Field uses after '.' / '->'.
            if prev is not None and prev.text in (".", "->"):
                fld = resolve_field(name, t.start)
                if fld is not None:
                    decos[t.start] = sym_use(fld, bind_id=fld.bind_id)
                continue

            # Tag names after struct/union/enum.
            if prev is not None and prev.kind == "id" and prev.text in TYPE_KEYWORDS:
                cands = self.types_by_key.get((prev.text, name), [])
                sym = self._pick(cands, an.path)
                if sym is not None:
                    decos[t.start] = sym_use(sym)
                continue

            # Local/parameter/global bindings resolve first.
            b = resolve_binding(name, t.start)
            if b is not None:
                decos[t.start] = sym_use(b, bind_id=b.bind_id)
                continue

            # Functions.
            if name in self.functions_by_name:
                fn_sym = self._pick(self.functions_by_name[name], an.path)
                if fn_sym is not None:
                    if fn_sym.offset == t.start and fn_sym.path == an.path:
                        decos[t.start] = Decoration(
                            "sym_def",
                            href=target_href(an.path, fn_sym.line, fn=True),
                        )
                    else:
                        decos[t.start] = sym_use(fn_sym)
                    continue

            # Macros (all caps or __ / project macro names).
            if name in self.macros_by_name:
                m_sym = self._pick(self.macros_by_name[name], an.path)
                if m_sym is not None:
                    decos[t.start] = sym_use(m_sym)
                    continue

            # Typedefs.
            if name in self.typedefs_by_name and name not in BASIC_TYPEDEF_NAMES:
                td = self._pick(self.typedefs_by_name[name], an.path)
                if td is not None:
                    decos[t.start] = sym_use(td)
                    continue

            # Cross-file globals (extern declarations are not binding defs).
            if name in self.globals_by_name:
                g_sym = self._pick(self.globals_by_name[name], an.path)
                if g_sym is not None:
                    decos[t.start] = sym_use(g_sym)
                    continue
        for t in toks:
            d = decos.get(t.start)
            if d is not None:
                d.start = t.start
                d.end = t.end
        return decos
