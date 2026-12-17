#!/usr/bin/env python3
"""Compile & link browser d8_web.mjs and @ferrochrome/v8 v8_wasm_api.mjs using
the exact compiled V8 objects/libs from a finished wasm d8 ninja build."""

import argparse
import json
import os
import re
import subprocess
import sys


def parse_d8_ninja(ninja_path: str):
    txt = open(ninja_path, "r", encoding="utf-8").read()
    m_build = re.search(r"^build wasm/d8\.cjs [^:]*:\s*\S+\s+(.+?)\s*(?:\||\|\||\n)", txt, re.M)
    if not m_build:
        raise RuntimeError(f"Could not find build wasm/d8.cjs rule in {ninja_path}")
    inputs = m_build.group(1).split()
    tail = txt[m_build.end() :]
    m_ld = re.search(r"^  ldflags = (.+)$", tail, re.M)
    m_rlibs = re.search(r"^  rlibs = (.+)$", tail, re.M)
    ldflags = m_ld.group(1).split() if m_ld else []
    rlibs = m_rlibs.group(1).split() if m_rlibs else []
    return inputs, ldflags, rlibs


def filter_ldflags(ldflags, drop_prefixes):
    out = []
    i = 0
    while i < len(ldflags):
        tok = ldflags[i]
        if any(tok.startswith(p) for p in drop_prefixes):
            i += 1
            continue
        out.append(tok)
        i += 1
    return out


def base_drop(fast_link: bool):
    drop = [
        "-sENVIRONMENT=",
        "-sNODERAWFS=",
        "-sPROXY_TO_PTHREAD=",
        "-sEXIT_RUNTIME=",
        "--js-library=../../build/wasm/process_exit.js",
    ]
    if fast_link:
        drop.append("-O3")
    return drop


def link_d8_web(out_dir: str, emxx: str, fast_link: bool = False):
    ninja_path = os.path.join(out_dir, "wasm/obj/v8/d8.ninja")
    inputs, ldflags, rlibs = parse_d8_ninja(ninja_path)
    web_inputs = [p for p in inputs if "process_exit" not in p]
    ld = filter_ldflags(ldflags, base_drop(fast_link))
    if fast_link:
        ld.append("-O1")
    ld += [
        "-sENVIRONMENT=web,worker",
        "-sMODULARIZE=1",
        "-sEXPORT_ES6=1",
        "-sINVOKE_RUN=0",
        "-sPROXY_TO_PTHREAD=1",
        "-sEXIT_RUNTIME=1",
        "-sPTHREAD_POOL_SIZE=Math.max(3,Math.min(navigator.hardwareConcurrency||4,8))",
        "-sEXPORTED_RUNTIME_METHODS=FS,callMain",
    ]
    out_mjs = os.path.join(out_dir, "wasm/d8_web.mjs")
    rsp = os.path.join(out_dir, "wasm/d8_web.rsp")
    with open(rsp, "w", encoding="utf-8") as f:
        for tok in web_inputs + rlibs:
            f.write(tok + "\n")
    cmd = [emxx] + ld + [f"@{rsp}", "-o", out_mjs]
    print(f"[link_d8_web] Linking {out_mjs} ({len(inputs)} inputs, {len(rlibs)} rlibs)...")
    subprocess.run(cmd, cwd=out_dir, check=True)
    print(f"[link_d8_web] Built {out_mjs}")


def link_v8_wasm_api(out_dir: str, v8_dir: str, emxx: str, fast_link: bool = False):
    ninja_path = os.path.join(out_dir, "wasm/obj/v8/d8.ninja")
    inputs, ldflags, rlibs = parse_d8_ninja(ninja_path)

    # Match dcheck/debug defines with the target build's v8_build_config.json.
    cfg_path = os.path.join(out_dir, "wasm/v8_build_config.json")
    cfg = json.load(open(cfg_path, "r", encoding="utf-8")) if os.path.exists(cfg_path) else {}
    dcheck_flags = ["-DDCHECK_ALWAYS_ON=1", "-DDEBUG"] if cfg.get("dcheck_always_on") else ["-DNDEBUG"]

    # Compile v8_bridge_core.cc and gen/v8_c_api.cc with matching wasm32 flags.
    obj_dir = os.path.join(out_dir, "wasm/obj/v8/v8_wasm_api")
    os.makedirs(obj_dir, exist_ok=True)
    cflags = [
        "-std=c++20",
        "-O3",
        *dcheck_flags,
        "-pthread",
        "-fwasm-exceptions",
        "-sWASM_LEGACY_EXCEPTIONS=0",
        "-mextended-const",
        "-mrelaxed-simd",
        "-msimd128",
        "-mtail-call",
        "-fno-rtti",
        "-fno-exceptions",
        "-fdata-sections",
        "-ffunction-sections",
        f"-I{v8_dir}",
        f"-I{v8_dir}/include",
        "-DV8_HAVE_TARGET_OS",
        "-DV8_TARGET_OS_EMSCRIPTEN",
        "-DV8_TARGET_ARCH_WASM",
        "-DV8_INTL_SUPPORT",
        "-DV8_TEMPORAL_SUPPORT",
        "-DV8_ENABLE_WEBASSEMBLY",
        "-DV8_CPPGC_MICROTASK_QUEUE",
        "-DV8_USE_PERFETTO",
        "-DV8_ENABLE_SPARKPLUG",
        "-DV8_ENABLE_MAGLEV",
        "-DV8_ENABLE_TURBOFAN",
        "-DV8_USE_EXTERNAL_STARTUP_DATA",
    ]

    api_objs = []
    for src_rel in ("src/wasm-api/v8_bridge_core.cc", "src/wasm-api/gen/v8_c_api.cc"):
        src_abs = os.path.join(v8_dir, src_rel)
        obj_abs = os.path.join(obj_dir, os.path.basename(src_rel).replace(".cc", ".o"))
        print(f"[compile] {src_rel} -> {os.path.relpath(obj_abs, out_dir)}")
        subprocess.run([emxx] + cflags + ["-c", src_abs, "-o", obj_abs], cwd=out_dir, check=True)
        api_objs.append(obj_abs)

    # Drop d8's own object files (main(), d8 shell) and process_exit.o.
    lib_inputs = [
        p
        for p in inputs
        if "/obj/v8/d8/" not in p
        and "/d8-" not in os.path.basename(p)
        and os.path.basename(p) != "d8.o"
        and "process_exit" not in p
    ]

    exports_path = os.path.join(v8_dir, "src/wasm-api/gen/v8_exports.json")
    exports = json.load(open(exports_path, "r", encoding="utf-8"))
    exports_arg = ",".join(exports)

    ld = filter_ldflags(ldflags, base_drop(fast_link))
    if fast_link:
        ld.append("-O1")
    ld += [
        "-sENVIRONMENT=web,worker,node",
        "-sMODULARIZE=1",
        "-sEXPORT_ES6=1",
        "-sEXIT_RUNTIME=0",
        "-sPTHREAD_POOL_SIZE=4",
        f"-sEXPORTED_FUNCTIONS={exports_arg}",
        "-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPU32,FS",
        "--no-entry",
    ]
    out_mjs = os.path.join(out_dir, "wasm/v8_wasm_api.mjs")
    rsp = os.path.join(out_dir, "wasm/v8_wasm_api.rsp")
    with open(rsp, "w", encoding="utf-8") as f:
        for tok in api_objs + lib_inputs + rlibs:
            f.write(tok + "\n")
    cmd = [emxx] + ld + [f"@{rsp}", "-o", out_mjs]
    print(f"[link_v8_wasm_api] Linking {out_mjs} ({len(exports)} exports)...")
    subprocess.run(cmd, cwd=out_dir, check=True)
    print(f"[link_v8_wasm_api] Built {out_mjs}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir", required=True)
    ap.add_argument("--v8-dir", required=True)
    ap.add_argument("--emxx", required=True)
    ap.add_argument("--target", choices=["d8_web", "v8_wasm_api", "all"], default="all")
    ap.add_argument("--fast-link", action="store_true")
    args = ap.parse_args()
    if args.target in ("d8_web", "all"):
        link_d8_web(args.out_dir, args.emxx, fast_link=args.fast_link)
    if args.target in ("v8_wasm_api", "all"):
        link_v8_wasm_api(args.out_dir, args.v8_dir, args.emxx, fast_link=args.fast_link)


if __name__ == "__main__":
    main()
