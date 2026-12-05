#!/usr/bin/env python3
"""Clang-AST binding generator for the full V8 C++ -> TypeScript Wasm API."""

import argparse
import bisect
import json
import os
import re
import subprocess
import sys
from collections import defaultdict

# Classes that are v8::Local<T> handle types (all v8::Data subclasses + 4 handle types).
EXTRA_HANDLE_TYPES = {
    "v8::Message",
    "v8::ScriptOrModule",
    "v8::StackFrame",
    "v8::StackTrace",
}

# Classes excluded from auto-generation (OS-specific, internal, or fully hand-written).
EXCLUDED_CLASSES = {
    "v8::HandleScope",
    "v8::EscapableHandleScope",
    "v8::SealHandleScope",
    "v8::TryCatch",
    "v8::Isolate::Scope",
    "v8::Context::Scope",
    "v8::Locker",
    "v8::Unlocker",
    "v8::MicrotasksScope",
    "v8::Isolate::DisallowJavascriptExecutionScope",
    "v8::Isolate::AllowJavascriptExecutionScope",
    "v8::Isolate::SafeForTerminationScope",
    "v8::Isolate::SuppressMicrotaskExecutionScope",
    "v8::Unwinder",
    "v8::RegisterState",
    "v8::JSEntryStub",
    "v8::JSEntryStubs",
    "v8::MemoryRange",
    "v8::VirtualAddressSpace",
    "v8::PageAllocator",
    "v8::ThreadIsolatedAllocator",
    "v8::CTypeInfo",
    "v8::CFunctionInfo",
    "v8::CFunction",
    "v8::FastApiCallbackOptions",
    "v8::FastOneByteString",
    "v8::FunctionCallbackInfo",
    "v8::PropertyCallbackInfo",
    "v8::ReturnValue",
    "v8::WeakCallbackInfo",
    "v8::Global",
    "v8::Persistent",
    "v8::PersistentBase",
    "v8::TracedReference",
    "v8::TracedReferenceBase",
    "v8::Local",
    "v8::MaybeLocal",
    "v8::Maybe",
    "v8::LocalBase",
    "v8::LocalVector",
    "v8::MemorySpan",
    "v8::WasmMemoryMapDescriptor",
}

EXCLUDED_METHODS = {
    "IsWasmMemoryMapDescriptor",
}

# Classes whose names collide with JS built-in globals (aliased as V8* at top-level, exact name in v8.* namespace).
JS_GLOBAL_COLLISIONS = {
    "Object", "Function", "Array", "String", "Number", "Boolean", "Symbol",
    "BigInt", "Date", "RegExp", "Map", "Set", "Promise", "Proxy", "DataView",
    "ArrayBuffer", "SharedArrayBuffer", "Int8Array", "Uint8Array",
    "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array",
    "Uint32Array", "Float16Array", "Float32Array", "Float64Array",
    "BigInt64Array", "BigUint64Array", "JSON", "Error",
}

TS_RESERVED = {
    "delete", "default", "new", "in", "instanceof", "typeof", "void",
    "return", "throw", "try", "catch", "finally", "class", "extends",
    "super", "this", "function", "var", "let", "const", "import", "export",
    "from", "as", "switch", "case", "break", "continue", "for", "while",
    "do", "if", "else", "with", "yield", "await", "async", "static",
    "public", "private", "protected", "readonly", "enum", "interface",
    "type", "namespace", "module", "declare", "abstract", "implements",
    "package", "arguments", "eval", "debugger", "null", "true", "false",
}


def to_camel(name: str, is_method: bool = False) -> str:
    if not name:
        return name
    i = 0
    while i < len(name) and name[i].isupper():
        i += 1
    if i == 0:
        out = name
    elif i == 1:
        out = name[0].lower() + name[1:]
    elif i == len(name):
        out = name.lower()
    else:
        out = name[: i - 1].lower() + name[i - 1 :]
    if not is_method and out in TS_RESERVED:
        return out + "_"
    return out


def safe_param_name(name: str, idx: int) -> str:
    if not name:
        return f"arg{idx}"
    if name in TS_RESERVED or name in ("self", "wasm", "ptr"):
        return name + "_"
    return name


def c_ident(fqn: str) -> str:
    return re.sub(r"[^A-Za-z0-9_]", "_", fqn.replace("::", "_"))


def parse_ast_chunks(ast_path: str):
    txt = open(ast_path, "r", encoding="utf-8").read()
    dec = json.JSONDecoder()
    objs = []
    idx, n = 0, len(txt)
    while idx < n:
        while idx < n and txt[idx].isspace():
            idx += 1
        if idx >= n:
            break
        o, idx = dec.raw_decode(txt, idx)
        objs.append(o)
    return objs


def is_deprecated(node) -> bool:
    for c in node.get("inner", []):
        if c.get("kind") in ("DeprecatedAttr", "UnavailableAttr"):
            return True
    return False


class HeaderSourceCache:
    """Caches V8 C++ header files for exact byte-offset-to-line lookup and comment extraction."""

    def __init__(self):
        self._files = {}

    def _load(self, path: str):
        if path not in self._files:
            if not path or not os.path.isfile(path):
                self._files[path] = None
            else:
                raw = open(path, "rb").read()
                starts = [0]
                for i, b in enumerate(raw):
                    if b == 10:
                        starts.append(i + 1)
                lines = raw.decode("utf-8", errors="replace").splitlines()
                self._files[path] = (lines, starts)
        return self._files[path]

    def offset_to_line(self, path: str, offset):
        info = self._load(path)
        if not info or offset is None:
            return None
        _, starts = info
        return bisect.bisect_right(starts, offset)

    def extract_comment(self, path: str, line_1based, allow_inline: bool = False):
        info = self._load(path)
        if not info or not line_1based:
            return None
        lines, _ = info
        idx = line_1based - 1
        if idx < 0 or idx >= len(lines):
            return None

        # Walk upward past declaration attributes/macros/templates/guards directly above decl.
        i = idx - 1
        while i >= 0:
            s = lines[i].strip()
            if (
                s.startswith("V8_DEPRECATE")
                or s.startswith("V8_EXPORT")
                or s.startswith("V8_INLINE")
                or s.startswith("V8_WARN_UNUSED_RESULT")
                or s.startswith("V8_NODISCARD")
                or s.startswith("[[")
                or s.startswith("template")
                or s.startswith("#if")
                or s.startswith("#ifdef")
                or s.startswith("#ifndef")
            ):
                i -= 1
                continue
            break

        comment = None
        if i >= 0:
            s = lines[i].strip()
            if s.endswith("*/"):
                block = []
                j = i
                while j >= 0:
                    block.append(lines[j])
                    if "/*" in lines[j]:
                        break
                    j -= 1
                block.reverse()
                raw = "\n".join(block)
                if "/*" in raw and "Copyright" not in raw:
                    comment = raw
            elif s.startswith("//"):
                block = []
                j = i
                while j >= 0 and lines[j].strip().startswith("//"):
                    block.append(lines[j])
                    j -= 1
                block.reverse()
                raw = "\n".join(block)
                if "Copyright" not in raw and not all(
                    re.match(r"^\s*//\s*(NOLINT|clang-format|[-=]{4,}|namespace\b|$)", l)
                    for l in block
                ):
                    comment = raw

        if not comment and allow_inline:
            cur = lines[idx]
            m = re.search(r"//(.*)$", cur)
            if m:
                txt = m.group(1).strip()
                if txt and not txt.startswith("NOLINT") and not txt.startswith("clang-format"):
                    comment = "// " + txt
            else:
                m = re.search(r"/\*(.*?)\*/", cur)
                if m and m.group(1).strip():
                    comment = "/* " + m.group(1).strip() + " */"
        return comment


def annotate_ast_locations(objs, cache: HeaderSourceCache):
    """Walk Clang AST JSON in pre-order to propagate elided file paths and attach (_file, _line)."""
    state = {"file": None}

    def resolve_loc(loc_dict):
        if not isinstance(loc_dict, dict):
            return None, None
        sub = loc_dict.get("expansionLoc") or loc_dict
        if "file" in sub:
            state["file"] = sub["file"]
        elif "file" in loc_dict:
            state["file"] = loc_dict["file"]
        f = sub.get("file") or loc_dict.get("file") or state["file"]
        line = sub.get("line")
        if line is None and "offset" in sub:
            line = cache.offset_to_line(f, sub["offset"])
        return f, line

    def walk(node):
        rng = node.get("range") or {}
        loc = node.get("loc") or {}
        bf, bl = resolve_loc(rng.get("begin")) if "begin" in rng else (None, None)
        lf, ll = resolve_loc(loc)
        f = bf or lf
        l = bl if (bl is not None and bf == lf) else (ll or bl)
        node["_file"] = f
        node["_line"] = l
        for c in node.get("inner", []):
            walk(c)

    for o in objs:
        walk(o)


def _adapt_cpp_inline(code: str) -> str:
    """Adapt C++ type spellings inside an inline backtick span to TypeScript / V8-wasm."""
    s = code
    s = re.sub(
        r"\b(?:v8::)?MaybeLocal<\s*(?:v8::)?([A-Za-z0-9_:]+)\s*>",
        lambda m: f"{m.group(1).replace('::', '.')} | null",
        s,
    )
    s = re.sub(
        r"\b(?:v8::)?Local<\s*(?:v8::)?([A-Za-z0-9_:]+)\s*>",
        lambda m: m.group(1).replace("::", "."),
        s,
    )
    s = re.sub(r"\b(?:v8::)?Isolate\s*\*", "Isolate", s)
    s = re.sub(r"\b(?:v8::)?Context\s*\*", "Context", s)
    s = re.sub(r"\bv8::([A-Za-z_][A-Za-z0-9_:]*)", lambda m: m.group(1).replace("::", "."), s)
    s = re.sub(r"\bv8_inspector::([A-Za-z_][A-Za-z0-9_:]*)", lambda m: m.group(1).replace("::", "."), s)
    s = re.sub(
        r"(?<![:/\w])([A-Za-z_][A-Za-z0-9_]*)::([A-Za-z_][A-Za-z0-9_:]*)",
        lambda m: f"{m.group(1)}.{m.group(2).replace('::', '.')}",
        s,
    )
    s = re.sub(r"\bnullptr\b", "null", s)
    return s


def _adapt_prose_segment(seg: str) -> str:
    """Adapt non-backtick prose from upstream V8 C++ comments to TypeScript / V8-wasm TSDoc."""
    # Convert URLs in angle brackets <https://...> -> https://...
    seg = re.sub(r"<(https?://[^>\s]+)>", r"\1", seg)

    # Convert Chromium/V8 |identifier| references to `identifier`.
    seg = re.sub(
        r"\|([A-Za-z_][A-Za-z0-9_.:()*\-]*)\|",
        lambda m: f"`{_adapt_cpp_inline(m.group(1))}`",
        seg,
    )

    # Convert Doxygen \p / \c inline code markers.
    seg = re.sub(r"\\[pc]\s+([A-Za-z_][A-Za-z0-9_:.*()<>]*)", r"`\1`", seg)

    # Adapt MaybeLocal<T>, Local<T>, Maybe<T>, Isolate*, Context*.
    seg = re.sub(
        r"\b(?:v8::)?MaybeLocal<\s*(?:v8::)?([A-Za-z0-9_:]+)\s*>",
        lambda m: f"`{m.group(1).replace('::', '.')} | null`",
        seg,
    )
    seg = re.sub(
        r"\b(?:v8::)?Local<\s*(?:v8::)?([A-Za-z0-9_:]+)\s*>",
        lambda m: f"`{m.group(1).replace('::', '.')}`",
        seg,
    )
    seg = re.sub(
        r"\b(?:v8::)?Maybe<\s*(?:v8::)?([A-Za-z0-9_: ]+?)\s*>",
        lambda m: f"`Maybe<{m.group(1).strip().replace('::', '.')}>`",
        seg,
    )
    seg = re.sub(r"\b(?:v8::)?Isolate\s*\*", "`Isolate`", seg)
    seg = re.sub(r"\b(?:v8::)?Context\s*\*", "`Context`", seg)

    # Wrap C++ template expressions like Persistent<T>, std::unique_ptr<Foo>, vector<int> in backticks.
    seg = re.sub(
        r"\b([A-Za-z_][A-Za-z0-9_:]*<[^<>\n`]+>)",
        lambda m: f"`{m.group(1).replace('v8::', '').replace('::', '.')}`",
        seg,
    )

    # Clean up v8:: and v8_inspector:: qualified names.
    seg = re.sub(
        r"\bv8::([A-Za-z_][A-Za-z0-9_:]*(?:\(\))?)",
        lambda m: f"`{m.group(1).replace('::', '.')}`",
        seg,
    )
    seg = re.sub(
        r"\bv8_inspector::([A-Za-z_][A-Za-z0-9_:]*(?:\(\))?)",
        lambda m: f"`{m.group(1).replace('::', '.')}`",
        seg,
    )

    # Convert remaining C++ Foo::Bar symbols (avoiding URLs).
    seg = re.sub(
        r"(?<![:/\w])([A-Za-z_][A-Za-z0-9_]*::[A-Za-z_][A-Za-z0-9_:]*(?:\(\))?)",
        lambda m: f"`{m.group(1).replace('::', '.')}`",
        seg,
    )

    # nullptr / NULL -> `null`
    seg = re.sub(r"\b(?:nullptr|NULL)\b", "`null`", seg)

    # Wrap any remaining bare angle-bracket tokens like <T>, <foo>, <script> so MDX never treats them as JSX.
    seg = re.sub(r"(?<!`)(</?[A-Za-z_][^<>\n`]*>)(?!`)", r"`\1`", seg)

    # Neutralize stray Doxygen/TSDoc @tags in prose so TypeDoc does not emit unknown-tag warnings.
    seg = re.sub(r"(^|[\s(])@([A-Za-z][A-Za-z0-9_-]*)", r"\1\\@\2", seg)
    return seg


def adapt_v8_doc(raw_comment: str) -> str:
    """Clean and adapt an upstream V8 C++ header comment to TypeScript / V8-wasm TSDoc."""
    if not raw_comment:
        return ""

    raw_lines = raw_comment.splitlines()
    cleaned = []
    first_stripped = raw_lines[0].strip() if raw_lines else ""
    if first_stripped.startswith("/*"):
        # Block comment: strip opening /* / /** / /*! and closing */ and leading * prefixes.
        text = raw_comment.strip()
        text = re.sub(r"^/\*[*!]?", "", text)
        text = re.sub(r"\*/$", "", text)
        for line in text.splitlines():
            s = line.lstrip()
            if s.startswith("*"):
                s = s[1:]
                if s.startswith(" "):
                    s = s[1:]
                cleaned.append(s.rstrip())
            else:
                cleaned.append(line.rstrip())
    else:
        for line in raw_lines:
            s = line.lstrip()
            if s.startswith("///"):
                s = s[3:]
            elif s.startswith("//"):
                s = s[2:]
            if s.startswith(" "):
                s = s[1:]
            cleaned.append(s.rstrip())

    # Trim leading/trailing empty lines.
    while cleaned and not cleaned[0].strip():
        cleaned.pop(0)
    while cleaned and not cleaned[-1].strip():
        cleaned.pop()
    if not cleaned:
        return ""

    out_lines = []
    in_code = False
    for line in cleaned:
        st = line.strip()
        # Drop V8 internal lint/TODO noise lines? Keep notes/caveats, only drop clang-format/NOLINT.
        if re.match(r"^(NOLINT|clang-format)\b", st):
            continue
        if re.match(r"^[\\@]code\b", st):
            in_code = True
            out_lines.append("```cpp")
            continue
        if re.match(r"^[\\@]endcode\b", st):
            in_code = False
            out_lines.append("```")
            continue
        if st.startswith("```"):
            in_code = not in_code
            out_lines.append(line)
            continue

        if in_code:
            out_lines.append(line.replace("*/", "*\\/"))
            continue

        # Normalize leading Doxygen block commands before prose adaptation.
        m_param = re.match(r"^(\s*)[\\@]param(?:\[[^\]]+\])?\s+([A-Za-z_][A-Za-z0-9_]*)\s*(.*)$", line)
        if m_param:
            indent, pname, desc = m_param.groups()
            line = f"{indent}- `{pname}`: {desc}" if desc else f"{indent}- `{pname}`"
        else:
            line = re.sub(r"^(\s*)[\\@]returns?\b:?\s*", r"\1Returns: ", line)
            line = re.sub(r"^(\s*)[\\@]note\b:?\s*", r"\1Note: ", line)
            line = re.sub(r"^(\s*)[\\@]warning\b:?\s*", r"\1Warning: ", line)
            line = re.sub(r"^(\s*)[\\@]see\b:?\s*", r"\1See: ", line)
            line = re.sub(r"^(\s*)[\\@]brief\b\s*", r"\1", line)

        # Split by inline backtick spans so we adapt code spans gently and prose thoroughly.
        parts = re.split(r"(`[^`\n]+`)", line)
        rebuilt = []
        for idx, part in enumerate(parts):
            if idx % 2 == 1:
                rebuilt.append("`" + _adapt_cpp_inline(part[1:-1]) + "`")
            else:
                rebuilt.append(_adapt_prose_segment(part))
        out_lines.append("".join(rebuilt).replace("*/", "*\\/"))

    if in_code:
        out_lines.append("```")

    # Collapse runs of 2+ empty lines to a single blank line.
    final = []
    prev_blank = False
    for line in out_lines:
        is_blank = not line.strip()
        if is_blank and prev_blank:
            continue
        final.append(line)
        prev_blank = is_blank
    while final and not final[0].strip():
        final.pop(0)
    while final and not final[-1].strip():
        final.pop()
    return "\n".join(final)


def format_tsdoc(doc_text: str, indent: str = "") -> list:
    """Format cleaned doc text as a TypeScript /** ... */ JSDoc/TSDoc block."""
    if not doc_text:
        return []
    safe = doc_text.replace("*/", "*\\/")
    lines = safe.splitlines()
    if len(lines) == 1 and len(lines[0]) <= 100:
        return [f"{indent}/** {lines[0]} */"]
    out = [f"{indent}/**"]
    for ln in lines:
        if ln.strip():
            out.append(f"{indent} * {ln}")
        else:
            out.append(f"{indent} *")
    out.append(f"{indent} */")
    return out


def collect_ast(objs, cache: HeaderSourceCache = None):
    if cache is not None:
        annotate_ast_locations(objs, cache)
    classes = {}
    enums = {}
    free_funcs = []

    def get_doc(node, allow_inline: bool = False) -> str:
        if cache is None:
            return ""
        raw = cache.extract_comment(node.get("_file"), node.get("_line"), allow_inline=allow_inline)
        return adapt_v8_doc(raw) if raw else ""

    def walk(node, prefix):
        k = node.get("kind")
        name = node.get("name", "")
        if k == "NamespaceDecl":
            if name in ("internal", "base", "debug", "tracing"):
                return
            sub = f"{prefix}::{name}" if prefix else name
            for c in node.get("inner", []):
                walk(c, sub)
        elif k == "CXXRecordDecl":
            if not name or not node.get("completeDefinition"):
                return
            if node.get("kind") == "ClassTemplateDecl":
                return
            fqn = f"{prefix}::{name}"
            if fqn in EXCLUDED_CLASSES:
                return
            bases = [b.get("type", {}).get("qualType", "") for b in node.get("bases", [])]
            cls_doc = get_doc(node)
            rec = classes.setdefault(
                fqn,
                {
                    "fqn": fqn,
                    "name": name,
                    "ns": prefix,
                    "bases": bases,
                    "methods": [],
                    "abstract": False,
                    "is_struct": node.get("tagUsed") == "struct",
                    "deprecated": is_deprecated(node),
                    "doc": cls_doc,
                    "header": os.path.basename(node.get("_file") or ""),
                },
            )
            if cls_doc and not rec.get("doc"):
                rec["doc"] = cls_doc
            access = "public" if node.get("tagUsed") == "struct" else "private"
            for c in node.get("inner", []):
                ck = c.get("kind")
                if ck == "AccessSpecDecl":
                    access = c.get("access", access)
                    continue
                if ck == "CXXMethodDecl" and c.get("pure"):
                    rec["abstract"] = True
                if access != "public":
                    continue
                if ck == "CXXMethodDecl" and not c.get("isImplicit") and not c.get("deleted"):
                    mname = c.get("name", "")
                    if not mname or mname.startswith("operator") or mname.startswith("~"):
                        continue
                    if mname in EXCLUDED_METHODS:
                        continue
                    if is_deprecated(c):
                        continue
                    # Skip template methods or variadic methods.
                    if c.get("variadic"):
                        continue
                    c["_doc"] = get_doc(c)
                    rec["methods"].append(c)
                elif ck == "EnumDecl" and c.get("name") and not is_deprecated(c):
                    efqn = f"{fqn}::{c['name']}"
                    vals = []
                    val_docs = {}
                    for ec in c.get("inner", []):
                        if ec.get("kind") == "EnumConstantDecl" and ec.get("name"):
                            vals.append(ec["name"])
                            edoc = get_doc(ec, allow_inline=True)
                            if edoc:
                                val_docs[ec["name"]] = edoc
                    if vals:
                        enums[efqn] = {
                            "fqn": efqn,
                            "name": c["name"],
                            "parent": fqn,
                            "scoped": bool(c.get("scopedEnumTag")),
                            "values": vals,
                            "val_docs": val_docs,
                            "doc": get_doc(c),
                            "header": os.path.basename(c.get("_file") or ""),
                        }
                elif ck == "CXXRecordDecl" and c.get("completeDefinition") and c.get("name"):
                    walk(c, fqn)
        elif k == "EnumDecl" and name and not is_deprecated(node):
            efqn = f"{prefix}::{name}"
            vals = []
            val_docs = {}
            for ec in node.get("inner", []):
                if ec.get("kind") == "EnumConstantDecl" and ec.get("name"):
                    vals.append(ec["name"])
                    edoc = get_doc(ec, allow_inline=True)
                    if edoc:
                        val_docs[ec["name"]] = edoc
            if vals:
                enums[efqn] = {
                    "fqn": efqn,
                    "name": name,
                    "parent": prefix,
                    "scoped": bool(node.get("scopedEnumTag")),
                    "values": vals,
                    "val_docs": val_docs,
                    "doc": get_doc(node),
                    "header": os.path.basename(node.get("_file") or ""),
                }
        elif k == "FunctionDecl" and name and not node.get("isImplicit") and not is_deprecated(node):
            if not name.startswith("operator") and not node.get("variadic"):
                free_funcs.append((prefix, node))

    for o in objs:
        walk(o, "")
    return classes, enums, free_funcs


class TypeResolver:
    def __init__(self, classes, enums):
        self.classes = classes
        self.enums = enums
        self.handle_types = set(EXTRA_HANDLE_TYPES)
        # Compute transitive v8::Data subclasses.
        def resolve_base(b, fqn):
            b = b.replace("class ", "").replace("struct ", "").strip()
            if b in self.classes:
                return b
            ns = "::".join(fqn.split("::")[:-1])
            if f"{ns}::{b}" in self.classes:
                return f"{ns}::{b}"
            if f"v8::{b}" in self.classes:
                return f"v8::{b}"
            return b

        def inherits_data(fqn, seen=None):
            if seen is None:
                seen = set()
            if fqn in seen:
                return False
            seen.add(fqn)
            if fqn == "v8::Data":
                return True
            rec = self.classes.get(fqn)
            if not rec:
                return False
            for b in rec["bases"]:
                if inherits_data(resolve_base(b, fqn), seen):
                    return True
            return False

        for fqn in self.classes:
            if inherits_data(fqn):
                self.handle_types.add(fqn)

        # Build canonical base map for TS class hierarchy.
        self.base_map = {}
        for fqn, rec in self.classes.items():
            for b in rec["bases"]:
                rb = resolve_base(b, fqn)
                if rb in self.classes:
                    self.base_map[fqn] = rb
                    break

    def resolve_fqn(self, raw: str, ctx_fqn: str) -> str:
        s = raw.strip()
        for pfx in ("const ", "class ", "struct ", "enum "):
            while s.startswith(pfx):
                s = s[len(pfx) :].strip()
        if s in self.classes or s in self.enums or s in self.handle_types:
            return s
        parts = ctx_fqn.split("::")
        for i in range(len(parts), 0, -1):
            cand = "::".join(parts[:i]) + "::" + s
            if cand in self.classes or cand in self.enums or cand in self.handle_types:
                return cand
        if f"v8::{s}" in self.classes or f"v8::{s}" in self.enums or f"v8::{s}" in self.handle_types:
            return f"v8::{s}"
        if f"v8_inspector::{s}" in self.classes or f"v8_inspector::{s}" in self.enums:
            return f"v8_inspector::{s}"
        return s

    def ts_class_name(self, fqn: str) -> str:
        # e.g. v8::Promise::Resolver -> PromiseResolver, v8::Object -> V8Object
        if fqn.startswith("v8::platform::"):
            short = fqn[len("v8::platform::") :].replace("::", "")
        elif fqn.startswith("v8::metrics::"):
            short = "Metrics" + fqn[len("v8::metrics::") :].replace("::", "")
        elif fqn.startswith("v8_inspector::"):
            short = fqn[len("v8_inspector::") :].replace("::", "")
        elif fqn.startswith("v8::"):
            short = fqn[len("v8::") :].replace("::", "")
        else:
            short = fqn.replace("::", "")
        if short in JS_GLOBAL_COLLISIONS:
            return "V8" + short
        return short

    def ts_enum_name(self, efqn: str) -> str:
        return self.ts_class_name(efqn)

    def classify_type(self, type_obj: dict, ctx_fqn: str, is_return: bool):
        """Return a structured ABI descriptor or None if unbindable."""
        qt = (type_obj or {}).get("qualType", "").strip()
        desug = (type_obj or {}).get("desugaredQualType", qt).strip()
        if not qt or "internal::" in qt or "internal::" in desug or "&&" in qt:
            return None

        # Exact void.
        if qt == "void":
            return {"kind": "void", "c_type": "void", "ts_type": "void"}

        # Primitives (check both qt and desugared).
        q_clean = qt.replace("const ", "").strip()
        d_clean = desug.replace("const ", "").strip()
        if q_clean == "bool" or d_clean == "bool":
            return {"kind": "bool", "c_type": "uint32_t", "ts_type": "boolean"}
        if q_clean in ("int", "int32_t", "signed int", "short", "int16_t", "int8_t", "signed char"):
            return {"kind": "i32", "c_type": "int32_t", "ts_type": "number", "cpp_type": q_clean}
        if q_clean in (
            "unsigned int", "uint32_t", "size_t", "uintptr_t", "uint16_t",
            "uint8_t", "unsigned char", "unsigned short", "Address",
        ):
            cpp_t = "v8::Address" if q_clean == "Address" else q_clean
            return {"kind": "u32", "c_type": "uint32_t", "ts_type": "number", "cpp_type": cpp_t}
        if q_clean in ("int64_t", "long long", "ssize_t", "ptrdiff_t") or d_clean in ("long long",):
            return {"kind": "i64", "c_type": "int64_t", "ts_type": "bigint", "cpp_type": "int64_t"}
        if q_clean in ("uint64_t", "unsigned long long") or d_clean in ("unsigned long long",):
            return {"kind": "u64", "c_type": "uint64_t", "ts_type": "bigint", "cpp_type": "uint64_t"}
        if q_clean in ("double", "float"):
            return {"kind": "f64", "c_type": "double", "ts_type": "number", "cpp_type": q_clean}

        # C strings.
        if qt in ("const char *", "const char*"):
            return {"kind": "cstr", "c_type": "uint32_t", "ts_type": "string | null"}

        # Raw byte / char / uint16 linear-memory pointers.
        if qt in ("char *", "char*", "uint8_t *", "uint8_t*", "const uint8_t *", "const uint8_t*",
                  "uint16_t *", "uint16_t*", "const uint16_t *", "const uint16_t*",
                  "unsigned char *", "const unsigned char *"):
            return {
                "kind": "bufptr",
                "c_type": "uint32_t",
                "ts_type": "number",
                "cpp_ptr_type": qt.replace(" *", "*"),
                "is_const": qt.startswith("const "),
            }

        # Opaque void* / const void*.
        if qt in ("void *", "void*", "const void *", "const void*"):
            return {
                "kind": "voidptr",
                "c_type": "uint32_t",
                "ts_type": "number",
                "is_const": qt.startswith("const "),
            }

        # Local<Value>* / Local<Value>[] arrays (for Function::Call, NewInstance, etc.)
        m_arr = re.match(r"^(?:const\s+)?(?:v8::)?Local<([^<>]+)>\s*(?:\*|\[\])$", qt)
        if m_arr and not is_return:
            inner = self.resolve_fqn(m_arr.group(1), ctx_fqn)
            if inner in self.handle_types:
                return {
                    "kind": "local_ptr",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "is_const": qt.startswith("const "),
                    "ts_type": f"{self.ts_class_name(inner)}[]",
                }
            return None

        # v8_inspector::StringView parameter (passed as linear-memory ptr to StringView or UTF-8 string).
        if q_clean in ("StringView", "v8_inspector::StringView") and not is_return:
            return {
                "kind": "inspector_string_view",
                "c_type": "uint32_t",
                "ts_type": "string",
            }

        # v8::Local<T>
        m = re.match(r"^(?:const\s+)?(?:v8::)?Local<([^<>]+)>(?:\s*&)?$", qt)
        if m:
            inner = self.resolve_fqn(m.group(1), ctx_fqn)
            if inner in self.handle_types:
                return {
                    "kind": "local",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "ts_type": self.ts_class_name(inner),
                }
            return None

        # v8::MaybeLocal<T>
        m = re.match(r"^(?:const\s+)?(?:v8::)?MaybeLocal<([^<>]+)>(?:\s*&)?$", qt)
        if m:
            inner = self.resolve_fqn(m.group(1), ctx_fqn)
            if inner in self.handle_types:
                return {
                    "kind": "maybe_local",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "ts_type": f"MaybeLocal<{self.ts_class_name(inner)}>",
                    "ts_inner": self.ts_class_name(inner),
                }
            return None

        # v8::Maybe<T> (return only)
        m = re.match(r"^(?:v8::)?Maybe<([^<>]+)>$", qt)
        if m and is_return:
            inner_q = m.group(1).strip()
            if inner_q == "void":
                return {"kind": "maybe_void", "c_type": "uint32_t", "ts_type": "boolean"}
            if inner_q == "bool":
                return {"kind": "maybe_bool", "c_type": "uint32_t", "ts_type": "Maybe<boolean>"}
            if inner_q in ("int", "int32_t"):
                return {"kind": "maybe_i32", "c_type": "uint32_t", "ts_type": "Maybe<number>"}
            if inner_q in ("uint32_t", "unsigned int", "size_t"):
                return {"kind": "maybe_u32", "c_type": "uint32_t", "ts_type": "Maybe<number>"}
            if inner_q in ("int64_t",):
                return {"kind": "maybe_i64", "c_type": "uint32_t", "ts_type": "Maybe<bigint>"}
            if inner_q in ("uint64_t",):
                return {"kind": "maybe_u64", "c_type": "uint32_t", "ts_type": "Maybe<bigint>"}
            if inner_q in ("double", "float"):
                return {"kind": "maybe_f64", "c_type": "uint32_t", "ts_type": "Maybe<number>"}
            efqn = self.resolve_fqn(inner_q, ctx_fqn)
            if efqn in self.enums:
                return {
                    "kind": "maybe_enum",
                    "c_type": "uint32_t",
                    "cpp_enum": efqn,
                    "ts_type": f"Maybe<{self.ts_enum_name(efqn)}>",
                }
            return None

        # Enums (exact or desugared).
        efqn = self.resolve_fqn(q_clean, ctx_fqn)
        if efqn in self.enums:
            return {
                "kind": "enum",
                "c_type": "int32_t",
                "cpp_enum": efqn,
                "ts_type": self.ts_enum_name(efqn),
            }

        # std::unique_ptr<T> (return only -> releases raw pointer).
        m = re.match(r"^std::unique_ptr<([^<>]+)>$", qt)
        if m and is_return:
            inner = self.resolve_fqn(m.group(1), ctx_fqn)
            if inner in self.classes and inner not in self.handle_types:
                return {
                    "kind": "unique_ptr",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "ts_type": self.ts_class_name(inner),
                }
            return None

        # std::shared_ptr<T>
        m = re.match(r"^(?:const\s+)?std::shared_ptr<([^<>]+)>(?:\s*&)?$", qt)
        if m:
            inner = self.resolve_fqn(m.group(1), ctx_fqn)
            if inner in ("v8::BackingStore", "v8::ArrayBuffer::Allocator", "v8::TaskRunner", "v8::WasmStreaming"):
                return {
                    "kind": "shared_ptr",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "ts_type": self.ts_class_name(inner) + "Shared",
                }
            return None

        # Raw pointers to known non-handle C++ classes (Isolate*, Platform*, CpuProfiler*, HeapSnapshot*, etc.)
        m = re.match(r"^(const\s+)?([A-Za-z0-9_:]+)\s*\*$", qt)
        if m:
            is_const = bool(m.group(1))
            inner = self.resolve_fqn(m.group(2), ctx_fqn)
            if inner in self.classes and inner not in self.handle_types:
                return {
                    "kind": "raw_ptr",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "is_const": is_const,
                    "ts_type": self.ts_class_name(inner) + (" | null" if is_return else ""),
                    "ts_class": self.ts_class_name(inner),
                }
            return None

        # const T& for known non-handle C++ structs/classes (ScriptOrigin, HeapStatistics, PropertyDescriptor, etc.)
        m = re.match(r"^(const\s+)?([A-Za-z0-9_:]+)\s*&$", qt)
        if m and not is_return:
            is_const = bool(m.group(1))
            inner = self.resolve_fqn(m.group(2), ctx_fqn)
            if inner in self.classes and inner not in self.handle_types:
                return {
                    "kind": "ref",
                    "c_type": "uint32_t",
                    "cpp_inner": inner,
                    "is_const": is_const,
                    "ts_type": self.ts_class_name(inner),
                }
            return None

        # Desugared integer typedefs (e.g. WriteFlags = int, SnapshotObjectId = uint32_t, EmbedderDataTypeTag = uint16_t, etc.)
        if d_clean in (
            "int", "signed int", "unsigned int", "unsigned long", "long",
            "uint32_t", "int32_t", "unsigned short", "short", "uint16_t",
            "int16_t", "unsigned char", "signed char", "uint8_t", "int8_t",
        ):
            signed = d_clean in ("int", "signed int", "long", "int32_t", "short", "int16_t", "signed char", "int8_t")
            return {
                "kind": "i32" if signed else "u32",
                "c_type": "int32_t" if signed else "uint32_t",
                "ts_type": "number",
                "cpp_type": d_clean,
            }

        return None


def generate(ast_path: str, out_cc: str, out_exports: str, out_ts: str, out_report: str, ts_only: bool = False):
    objs = parse_ast_chunks(ast_path)
    cache = HeaderSourceCache()
    classes, enums, _ = collect_ast(objs, cache=cache)
    tr = TypeResolver(classes, enums)

    bound_methods = []
    skipped_methods = []
    exports = []

    cc_lines = [
        '// AUTO-GENERATED by tools/wasm-ts-api/gen_bindings.py — DO NOT EDIT.',
        '#include "src/wasm-api/v8_bridge_core.h"',
        '',
        'using namespace v8_wasm_api;',
        '',
        'extern "C" {',
        '',
    ]

    # Track per-class generated methods for TS emission.
    class_ts_methods = defaultdict(list)
    used_c_names = set()

    for fqn in sorted(classes.keys()):
        rec = classes[fqn]
        if rec["deprecated"]:
            continue
        is_handle = fqn in tr.handle_types

        # Group methods by name to handle overloads cleanly.
        by_name = defaultdict(list)
        for m in rec["methods"]:
            by_name[m["name"]].append(m)

        for mname, overloads in sorted(by_name.items()):
            valid_overloads = []
            for m in overloads:
                is_static = m.get("storageClass") == "static"
                qt = m.get("type", {}).get("qualType", "")
                # Parse return type from Clang's qualType, or use inner/type heuristic.
                # Note: Clang CXXMethodDecl qualType is e.g. "MaybeLocal<Value> (Local<Context>, ...)"
                ret_str = qt.split("(")[0].strip()
                ret_desug = m.get("type", {}).get("desugaredQualType", qt).split("(")[0].strip()
                ret_info = tr.classify_type({"qualType": ret_str, "desugaredQualType": ret_desug}, fqn, True)
                if ret_info is None:
                    skipped_methods.append((fqn, mname, f"ret:{ret_str}"))
                    continue

                params = []
                ok = True
                for p in m.get("inner", []):
                    if p.get("kind") != "ParmVarDecl":
                        continue
                    ptype = p.get("type", {})
                    pinfo = tr.classify_type(ptype, fqn, False)
                    if pinfo is None:
                        skipped_methods.append((fqn, mname, f"param:{ptype.get('qualType', '')}"))
                        ok = False
                        break
                    has_default = any(
                        pc.get("kind") not in ("FullComment", "VisibilityAttr", "UnusedAttr")
                        for pc in p.get("inner", [])
                    )
                    params.append({
                        "name": p.get("name", ""),
                        "info": pinfo,
                        "has_default": has_default,
                    })
                if not ok:
                    continue

                # Skip non-static methods on non-handle classes that have no public constructor / no way to obtain instance unless abstract or commonly returned.
                valid_overloads.append({
                    "node": m,
                    "is_static": is_static,
                    "is_const": qt.endswith("const"),
                    "ret": ret_info,
                    "params": params,
                })

            # Share primary overload's upstream doc with sibling overloads that lack their own comment.
            shared_doc = ""
            for m in overloads:
                if m.get("_doc"):
                    shared_doc = m["_doc"]
                    break

            # Deduplicate identical TS arity+types signatures; suffix overloads cleanly.
            seen_sigs = set()
            emitted_idx = 0
            for ov in valid_overloads:
                sig_key = (ov["is_static"], tuple(p["info"]["ts_type"] for p in ov["params"]))
                if sig_key in seen_sigs:
                    continue
                seen_sigs.add(sig_key)

                base_c = f"v8_gen_{c_ident(fqn)}_{mname}"
                c_name = base_c if emitted_idx == 0 else f"{base_c}_{emitted_idx}"
                while c_name in used_c_names:
                    emitted_idx += 1
                    c_name = f"{base_c}_{emitted_idx}"
                used_c_names.add(c_name)

                # Emit C++ thunk.
                c_params = []
                if not ov["is_static"]:
                    c_params.append("uint32_t self_bits")
                cpp_call_args = []
                for idx, p in enumerate(ov["params"]):
                    pname = f"p{idx}"
                    pi = p["info"]
                    c_params.append(f"{pi['c_type']} {pname}")
                    pk = pi["kind"]
                    if pk == "bool":
                        cpp_call_args.append(f"({pname} != 0)")
                    elif pk in ("i32", "u32", "i64", "u64", "f64"):
                        cpp_call_args.append(f"static_cast<{pi['cpp_type']}>({pname})")
                    elif pk == "cstr":
                        cpp_call_args.append(f"U32ToPtr<const char>({pname})")
                    elif pk == "bufptr":
                        cpp_call_args.append(f"reinterpret_cast<{pi['cpp_ptr_type']}>(static_cast<uintptr_t>({pname}))")
                    elif pk == "voidptr":
                        cast_t = "const void" if pi["is_const"] else "void"
                        cpp_call_args.append(f"U32ToPtr<{cast_t}>({pname})")
                    elif pk == "local_ptr":
                        cast_t = f"const v8::Local<{pi['cpp_inner']}>" if pi["is_const"] else f"v8::Local<{pi['cpp_inner']}>"
                        cpp_call_args.append(f"U32ToPtr<{cast_t}>({pname})")
                    elif pk == "inspector_string_view":
                        cpp_call_args.append(
                            f"v8_inspector::StringView(U32ToPtr<const uint8_t>({pname}), "
                            f"{pname} ? std::strlen(U32ToPtr<const char>({pname})) : 0)"
                        )
                    elif pk == "local":
                        cpp_call_args.append(f"U32ToLocal<{pi['cpp_inner']}>({pname})")
                    elif pk == "maybe_local":
                        cpp_call_args.append(f"U32ToMaybeLocal<{pi['cpp_inner']}>({pname})")
                    elif pk == "enum":
                        cpp_call_args.append(f"static_cast<{pi['cpp_enum']}>({pname})")
                    elif pk == "shared_ptr":
                        cpp_call_args.append(f"U32ToShared<{pi['cpp_inner']}>({pname})")
                    elif pk == "raw_ptr":
                        cast_t = f"const {pi['cpp_inner']}" if pi["is_const"] else pi["cpp_inner"]
                        cpp_call_args.append(f"U32ToPtr<{cast_t}>({pname})")
                    elif pk == "ref":
                        cast_t = f"const {pi['cpp_inner']}" if pi["is_const"] else pi["cpp_inner"]
                        cpp_call_args.append(f"*U32ToPtr<{cast_t}>({pname})")

                if ov["is_static"]:
                    call_expr = f"{fqn}::{mname}({', '.join(cpp_call_args)})"
                elif is_handle:
                    call_expr = f"U32ToLocal<{fqn}>(self_bits)->{mname}({', '.join(cpp_call_args)})"
                else:
                    cast_t = f"const {fqn}" if ov["is_const"] else fqn
                    call_expr = f"U32ToPtr<{cast_t}>(self_bits)->{mname}({', '.join(cpp_call_args)})"

                ri = ov["ret"]
                rk = ri["kind"]
                if rk == "void":
                    body = f"  {call_expr};"
                elif rk == "bool":
                    body = f"  return ({call_expr}) ? 1 : 0;"
                elif rk in ("i32", "u32", "i64", "u64", "f64"):
                    body = f"  return static_cast<{ri['c_type']}>({call_expr});"
                elif rk == "cstr":
                    body = f"  return ConstPtrToU32({call_expr});"
                elif rk == "bufptr":
                    body = f"  return static_cast<uint32_t>(reinterpret_cast<uintptr_t>({call_expr}));"
                elif rk == "voidptr":
                    body = f"  return ConstPtrToU32({call_expr});" if ri["is_const"] else f"  return PtrToU32({call_expr});"
                elif rk == "local":
                    body = f"  return LocalToU32({call_expr});"
                elif rk == "maybe_local":
                    body = f"  return MaybeLocalToU32({call_expr});"
                elif rk == "maybe_void":
                    body = f"  return StoreMaybeVoid({call_expr});"
                elif rk == "maybe_bool":
                    body = f"  return StoreMaybeBool({call_expr});"
                elif rk in ("maybe_i32", "maybe_u32", "maybe_i64", "maybe_u64"):
                    body = f"  return StoreMaybeInt({call_expr});"
                elif rk == "maybe_f64":
                    body = f"  return StoreMaybeDouble({call_expr});"
                elif rk == "maybe_enum":
                    body = f"  return StoreMaybeInt({call_expr});"
                elif rk == "enum":
                    body = f"  return static_cast<int32_t>({call_expr});"
                elif rk == "unique_ptr":
                    body = f"  return UniqueToU32({call_expr});"
                elif rk == "shared_ptr":
                    body = f"  return SharedToU32({call_expr});"
                elif rk == "raw_ptr":
                    body = f"  return ConstPtrToU32({call_expr});" if ri["is_const"] else f"  return PtrToU32({call_expr});"
                else:
                    continue

                cc_lines.append(f"V8_WASM_EXPORT {ri['c_type']} {c_name}({', '.join(c_params)}) {{")
                cc_lines.append(body)
                cc_lines.append("}")
                cc_lines.append("")

                exports.append("_" + c_name)
                bound_methods.append((fqn, mname, c_name))
                ts_mname = to_camel(mname, is_method=True) if emitted_idx == 0 else f"{to_camel(mname, is_method=True)}{emitted_idx + 1}"
                mdoc = ov["node"].get("_doc") or shared_doc
                class_ts_methods[fqn].append({
                    "ts_name": ts_mname,
                    "cpp_name": mname,
                    "c_name": c_name,
                    "is_static": ov["is_static"],
                    "ret": ri,
                    "params": ov["params"],
                    "doc": mdoc,
                    "has_upstream_doc": bool(mdoc),
                })
                emitted_idx += 1

    cc_lines.append('}  // extern "C"')
    cc_lines.append("")

    if not ts_only and out_cc:
        os.makedirs(os.path.dirname(out_cc), exist_ok=True)
        with open(out_cc, "w", encoding="utf-8") as f:
            f.write("\n".join(cc_lines))

    # Core hand-written exports.
    core_exports = [
        "_v8_api_scratch_ptr", "_v8_api_scratch_size", "_v8_api_alloc", "_v8_api_free",
        "_v8_api_maybe_i32", "_v8_api_maybe_u32", "_v8_api_maybe_i64", "_v8_api_maybe_f64",
        "_v8_api_scope_handle_enter", "_v8_api_scope_handle_exit",
        "_v8_api_scope_escapable_enter", "_v8_api_scope_escapable_escape", "_v8_api_scope_escapable_exit",
        "_v8_api_scope_seal_enter", "_v8_api_scope_seal_exit",
        "_v8_api_scope_isolate_enter", "_v8_api_scope_isolate_exit",
        "_v8_api_scope_context_enter", "_v8_api_scope_context_exit",
        "_v8_api_scope_locker_enter", "_v8_api_scope_locker_exit",
        "_v8_api_scope_unlocker_enter", "_v8_api_scope_unlocker_exit",
        "_v8_api_scope_microtasks_enter", "_v8_api_scope_microtasks_exit",
        "_v8_api_try_catch_enter", "_v8_api_try_catch_exit",
        "_v8_api_try_catch_has_caught", "_v8_api_try_catch_can_continue",
        "_v8_api_try_catch_has_terminated", "_v8_api_try_catch_exception",
        "_v8_api_try_catch_stack_trace", "_v8_api_try_catch_message",
        "_v8_api_try_catch_reset", "_v8_api_try_catch_rethrow",
        "_v8_api_try_catch_set_verbose", "_v8_api_try_catch_set_capture_message",
        "_v8_api_global_new", "_v8_api_global_get", "_v8_api_global_reset",
        "_v8_api_global_is_empty", "_v8_api_global_set_weak",
        "_v8_api_global_clear_weak", "_v8_api_global_is_weak",
        "_v8_api_new_default_platform", "_v8_api_new_single_threaded_default_platform",
        "_v8_api_delete_platform", "_v8_api_pump_message_loop",
        "_v8_api_run_idle_tasks", "_v8_api_notify_isolate_shutdown",
        "_v8_api_array_buffer_allocator_new_default", "_v8_api_array_buffer_allocator_delete",
        "_v8_api_create_params_new", "_v8_api_create_params_delete",
        "_v8_api_create_params_set_allocator", "_v8_api_create_params_set_snapshot_blob",
        "_v8_api_isolate_new", "_v8_api_isolate_dispose",
        "_v8_api_string_new_from_utf8", "_v8_api_string_utf8_length", "_v8_api_string_write_utf8",
        "_v8_api_backing_store_data", "_v8_api_backing_store_byte_length",
        "_v8_api_backing_store_is_shared", "_v8_api_backing_store_dispose",
        "_v8_api_script_origin_new", "_v8_api_script_origin_delete",
        "_v8_api_script_source_new", "_v8_api_script_source_delete",
        "_v8_api_function_template_new_cb", "_v8_api_function_new_cb",
        "_v8_api_object_template_set_native_data_property",
        "_v8_api_fci_length", "_v8_api_fci_get", "_v8_api_fci_this",
        "_v8_api_fci_new_target", "_v8_api_fci_is_construct_call", "_v8_api_fci_isolate",
        "_v8_api_fci_return_set", "_v8_api_fci_return_set_bool",
        "_v8_api_fci_return_set_i32", "_v8_api_fci_return_set_f64",
        "_v8_api_fci_return_set_undefined", "_v8_api_fci_return_set_null",
        "_v8_api_pci_this", "_v8_api_pci_isolate", "_v8_api_pci_return_set",
        "_v8_api_isolate_set_promise_reject_cb", "_v8_api_isolate_request_interrupt",
        "_v8_api_isolate_enqueue_microtask_cb", "_v8_api_module_instantiate",
        "_v8_api_inspector_client_new", "_v8_api_inspector_client_delete",
        "_v8_api_inspector_channel_new", "_v8_api_inspector_channel_delete",
        "_v8_api_inspector_create", "_v8_api_inspector_delete",
        "_v8_api_inspector_context_created", "_v8_api_inspector_connect",
        "_v8_api_inspector_session_dispatch", "_v8_api_inspector_session_delete",
        "_v8_api_heap_snapshot_serialize",
        "_v8_api_heap_statistics_new", "_v8_api_heap_statistics_delete",
        "_v8_api_undefined", "_v8_api_null", "_v8_api_true", "_v8_api_false",
        "_v8_api_context_new",
    ]
    all_exports = sorted(set(core_exports + exports))
    if not ts_only and out_exports:
        with open(out_exports, "w", encoding="utf-8") as f:
            json.dump(all_exports, f, indent=2)

    # Emit TypeScript bindings (topologically sorted so base classes precede subclasses!).
    emitted_classes = set()
    ordered_fqns = []

    def visit_cls(fqn):
        if fqn in emitted_classes or fqn not in classes:
            return
        b = tr.base_map.get(fqn)
        if b and b in classes:
            visit_cls(b)
        emitted_classes.add(fqn)
        ordered_fqns.append(fqn)

    for fqn in sorted(classes.keys()):
        visit_cls(fqn)

    ts_lines = [
        "// AUTO-GENERATED by tools/wasm-ts-api/gen_bindings.py — DO NOT EDIT.",
        "import {",
        "  WasmHandle, MaybeLocal, Maybe, getWasm,",
        "  withUtf8Z, readUtf8Z, withLocalArray, SharedHandle,",
        "} from '../runtime.js';",
        "",
    ]

    # Emit enums with upstream V8 header documentation.
    seen_enum_ts = set()
    doc_enum_count = 0
    total_emitted_enums = 0
    doc_enum_val_count = 0
    total_enum_vals = 0
    for efqn in sorted(enums.keys()):
        e = enums[efqn]
        ename = tr.ts_enum_name(efqn)
        if ename in seen_enum_ts:
            continue
        seen_enum_ts.add(ename)
        total_emitted_enums += 1
        edoc = e.get("doc", "")
        if edoc:
            doc_enum_count += 1
            header_note = f"\n\nUpstream C++: `{efqn}`" + (f" (`{e['header']}`)" if e.get("header") else "")
            ts_lines.extend(format_tsdoc(edoc + header_note))
        else:
            header_note = f" (`{e['header']}`)" if e.get("header") else ""
            ts_lines.extend(format_tsdoc(f"Upstream V8 C++ enum `{efqn}`{header_note}."))
        ts_lines.append(f"export enum {ename} {{")
        val_docs = e.get("val_docs", {})
        for idx, val in enumerate(e["values"]):
            total_enum_vals += 1
            vdoc = val_docs.get(val, "")
            if vdoc:
                doc_enum_val_count += 1
                ts_lines.extend(format_tsdoc(vdoc, indent="  "))
            ts_lines.append(f"  {val} = {idx},")
        ts_lines.append("}")
        ts_lines.append("")

    # Emit SharedHandle subclasses for shared_ptr types.
    shared_docs = {
        "BackingStore": "Reference-counted `std.shared_ptr<BackingStore>` wrapper for V8 `ArrayBuffer` / `SharedArrayBuffer` backing stores. Call `dispose()` or use `using` when done.",
        "ArrayBufferAllocator": "Reference-counted `std.shared_ptr<ArrayBuffer.Allocator>` wrapper for custom V8 `ArrayBuffer` allocators. Call `dispose()` or use `using` when done.",
        "TaskRunner": "Reference-counted `std.shared_ptr<TaskRunner>` wrapper for V8 platform task runners. Call `dispose()` or use `using` when done.",
        "WasmStreaming": "Reference-counted `std.shared_ptr<WasmStreaming>` wrapper for streaming WebAssembly compilation handles. Call `dispose()` or use `using` when done.",
    }
    for sh in ("BackingStore", "ArrayBufferAllocator", "TaskRunner", "WasmStreaming"):
        ts_lines.extend(format_tsdoc(shared_docs[sh]))
        ts_lines.append(f"export class {sh}Shared extends SharedHandle {{}}")
    ts_lines.append("")

    # Resolve TS inheritance signature conflicts cleanly (both static TS2417 and instance TS2416).
    def method_sig(m):
        return (tuple(p["info"]["ts_type"] for p in m["params"]), m["ret"]["ts_type"])

    # Identify base classes that have any descendant with a conflicting static method of the same name.
    descendants_map = defaultdict(list)
    for fqn in ordered_fqns:
        cur = tr.base_map.get(fqn)
        while cur and cur in classes:
            descendants_map[cur].append(fqn)
            cur = tr.base_map.get(cur)

    for fqn in ordered_fqns:
        descs = descendants_map.get(fqn, [])
        if not descs:
            continue
        short = classes[fqn]["name"]
        for m in class_ts_methods.get(fqn, []):
            if not m["is_static"]:
                continue
            my_sig = method_sig(m)
            conflicts = False
            for d in descs:
                for dm in class_ts_methods.get(d, []):
                    if dm["is_static"] and dm["ts_name"] == m["ts_name"] and method_sig(dm) != my_sig:
                        conflicts = True
                        break
                if conflicts:
                    break
            if conflicts:
                m["ts_name"] = f"{m['ts_name']}{short}"

    # Resolve instance method overrides with incompatible signatures (TS2416) on subclasses.
    inherited_inst = {}
    for fqn in ordered_fqns:
        base_fqn = tr.base_map.get(fqn)
        anc = dict(inherited_inst.get(base_fqn, {})) if base_fqn else {}
        short = classes[fqn]["name"]
        prefix_lc = short[0].lower() + short[1:]
        for m in class_ts_methods.get(fqn, []):
            if m["is_static"]:
                continue
            sig = method_sig(m)
            if m["ts_name"] in anc and anc[m["ts_name"]] != sig:
                cap = m["ts_name"][0].upper() + m["ts_name"][1:]
                cand = f"{prefix_lc}{cap}"
                if cand in anc and anc[cand] != sig:
                    cand = f"get{short}{cap}"
                m["ts_name"] = cand
            anc[m["ts_name"]] = sig
        inherited_inst[fqn] = anc

    # Emit classes with upstream V8 header documentation.
    seen_cls_ts = set()
    doc_cls_count = 0
    total_emitted_cls = 0
    doc_meth_count = 0
    total_emitted_meth = 0
    for fqn in ordered_fqns:
        rec = classes[fqn]
        if rec["deprecated"]:
            continue
        cname = tr.ts_class_name(fqn)
        if cname in seen_cls_ts:
            continue
        seen_cls_ts.add(cname)
        total_emitted_cls += 1
        base_fqn = tr.base_map.get(fqn)
        base_ts = tr.ts_class_name(base_fqn) if (base_fqn and base_fqn in classes and not classes[base_fqn]["deprecated"]) else "WasmHandle"

        cdoc = rec.get("doc", "")
        header_tag = f" (`{rec['header']}`)" if rec.get("header") else ""
        if cdoc:
            doc_cls_count += 1
            ts_lines.extend(format_tsdoc(f"{cdoc}\n\nUpstream C++: `{fqn}`{header_tag}"))
        else:
            kind_lbl = "struct" if rec.get("is_struct") else "class"
            ts_lines.extend(format_tsdoc(f"Upstream V8 C++ {kind_lbl} `{fqn}`{header_tag}."))

        ts_lines.append(f"export class {cname} extends {base_ts} {{")
        if fqn in tr.handle_types:
            ts_lines.extend(format_tsdoc(f"Wraps a raw V8-wasm handle pointer as a `{cname}`.", indent="  "))
            ts_lines.append(f"  static override fromPtr(ptr: number): {cname} {{ return new {cname}(ptr); }}")
        for m in class_ts_methods.get(fqn, []):
            total_emitted_meth += 1
            mdoc = m.get("doc", "")
            if m.get("has_upstream_doc"):
                doc_meth_count += 1
                ts_lines.extend(format_tsdoc(f"{mdoc}\n\nUpstream C++: `{fqn}::{m['cpp_name']}`", indent="  "))
            else:
                ts_lines.extend(format_tsdoc(f"Binds upstream V8 C++ `{fqn}::{m['cpp_name']}`.", indent="  "))
            prefix = "static " if m["is_static"] else ""
            p_sigs = []
            c_args = []
            cstr_wrappers = []
            if not m["is_static"]:
                c_args.append("this.ptr")
            # Determine which trailing params can safely default to null/0 in TS when C++ has a default arg.
            opt_flags = [False] * len(m["params"])
            for idx in range(len(m["params"]) - 1, -1, -1):
                p = m["params"][idx]
                pk = p["info"]["kind"]
                if p["has_default"] and pk in ("local", "raw_ptr", "cstr", "voidptr"):
                    opt_flags[idx] = True
                else:
                    break
            for idx, p in enumerate(m["params"]):
                pname = safe_param_name(p["name"], idx)
                pi = p["info"]
                opt = "?" if opt_flags[idx] else ""
                p_sigs.append(f"{pname}{opt}: {pi['ts_type']}")
                pk = pi["kind"]
                if pk == "bool":
                    c_args.append(f"{pname} ? 1 : 0")
                elif pk in ("local", "raw_ptr", "ref", "shared_ptr"):
                    c_args.append(f"{pname} ? {pname}.ptr : 0")
                elif pk == "maybe_local":
                    c_args.append(f"{pname}.ptr")
                elif pk in ("cstr", "inspector_string_view"):
                    cstr_wrappers.append(("str", pname, f"__p{idx}"))
                    c_args.append(f"__p{idx}")
                elif pk == "local_ptr":
                    cstr_wrappers.append(("arr", pname, f"__p{idx}"))
                    c_args.append(f"__p{idx}")
                elif pk == "voidptr" and opt_flags[idx]:
                    c_args.append(f"{pname} ?? 0")
                else:
                    c_args.append(pname)

            ri = m["ret"]
            rk = ri["kind"]
            raw_call = f"getWasm()._{m['c_name']}({', '.join(c_args)})"
            if rk == "void":
                ret_expr = f"{raw_call};"
            elif rk == "bool":
                ret_expr = f"return {raw_call} !== 0;"
            elif rk in ("i32", "u32", "i64", "u64", "f64", "enum", "voidptr", "bufptr"):
                ret_expr = f"return {raw_call};"
            elif rk == "cstr":
                ret_expr = f"return readUtf8Z({raw_call});"
            elif rk == "local":
                ret_expr = f"return new {ri['ts_type']}({raw_call});"
            elif rk == "maybe_local":
                ret_expr = f"return new MaybeLocal({raw_call}, {ri['ts_inner']});"
            elif rk == "maybe_void":
                ret_expr = f"return {raw_call} !== 0;"
            elif rk == "maybe_bool":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_i32() !== 0) : Maybe.nothing();"
            elif rk == "maybe_i32":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_i32()) : Maybe.nothing();"
            elif rk == "maybe_u32":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_u32() >>> 0) : Maybe.nothing();"
            elif rk == "maybe_i64":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_i64()) : Maybe.nothing();"
            elif rk == "maybe_u64":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(BigInt.asUintN(64, getWasm()._v8_api_maybe_i64())) : Maybe.nothing();"
            elif rk == "maybe_f64":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_f64()) : Maybe.nothing();"
            elif rk == "maybe_enum":
                ret_expr = f"return {raw_call} !== 0 ? Maybe.just(getWasm()._v8_api_maybe_i32()) : Maybe.nothing();"
            elif rk in ("unique_ptr", "shared_ptr"):
                ret_expr = f"return new {ri['ts_type']}({raw_call});"
            elif rk == "raw_ptr":
                ret_expr = f"const __r = {raw_call}; return __r ? new {ri['ts_class']}(__r) : null;"
            else:
                ret_expr = f"return {raw_call};"

            if cstr_wrappers:
                inner_body = ret_expr
                for wkind, pname, tmp in reversed(cstr_wrappers):
                    helper = "withUtf8Z" if wkind == "str" else "withLocalArray"
                    inner_body = f"return {helper}({pname}, ({tmp}) => {{ {inner_body} }});" if rk != "void" else f"{helper}({pname}, ({tmp}) => {{ {inner_body} }});"
                ts_lines.append(f"  {prefix}{m['ts_name']}({', '.join(p_sigs)}): {ri['ts_type']} {{ {inner_body} }}")
            else:
                ts_lines.append(f"  {prefix}{m['ts_name']}({', '.join(p_sigs)}): {ri['ts_type']} {{ {ret_expr} }}")
        ts_lines.append("}")
        ts_lines.append("")

    os.makedirs(os.path.dirname(out_ts), exist_ok=True)
    with open(out_ts, "w", encoding="utf-8") as f:
        f.write("\n".join(ts_lines))

    report = {
        "total_classes": len(classes),
        "total_enums": len(enums),
        "bound_methods": len(bound_methods),
        "skipped_methods": len(skipped_methods),
        "total_exports": len(all_exports),
        "coverage_pct": round(100.0 * len(bound_methods) / max(1, len(bound_methods) + len(skipped_methods)), 1),
        "upstream_docs": {
            "classes_documented": doc_cls_count,
            "classes_total": total_emitted_cls,
            "classes_pct": round(100.0 * doc_cls_count / max(1, total_emitted_cls), 1),
            "enums_documented": doc_enum_count,
            "enums_total": total_emitted_enums,
            "enums_pct": round(100.0 * doc_enum_count / max(1, total_emitted_enums), 1),
            "enum_members_documented": doc_enum_val_count,
            "enum_members_total": total_enum_vals,
            "enum_members_pct": round(100.0 * doc_enum_val_count / max(1, total_enum_vals), 1),
            "methods_documented": doc_meth_count,
            "methods_total": total_emitted_meth,
            "methods_pct": round(100.0 * doc_meth_count / max(1, total_emitted_meth), 1),
        },
        "top_skip_reasons": sorted(
            defaultdict(int, {r: sum(1 for _, _, x in skipped_methods if x == r) for _, _, r in skipped_methods}).items(),
            key=lambda kv: -kv[1],
        )[:25],
    }
    if out_report:
        with open(out_report, "w", encoding="utf-8") as f:
            json.dump(report, f, indent=2)
    print(json.dumps(report, indent=2))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ast", required=True)
    ap.add_argument("--out-cc", default="")
    ap.add_argument("--out-exports", default="")
    ap.add_argument("--out-ts", required=True)
    ap.add_argument("--out-report", default="")
    ap.add_argument("--ts-only", action="store_true", help="Emit only TypeScript bindings (do not touch C++ files)")
    args = ap.parse_args()
    if not args.ts_only and (not args.out_cc or not args.out_exports):
        ap.error("--out-cc and --out-exports are required unless --ts-only is set")
    generate(args.ast, args.out_cc, args.out_exports, args.out_ts, args.out_report, ts_only=args.ts_only)


if __name__ == "__main__":
    main()
