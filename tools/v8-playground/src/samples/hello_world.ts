// Copyright 2015 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// @source v8/samples/hello-world.cc — faithful TypeScript port over the mirrored
// V8 embedder API (@browser-ports/v8-wasm). Every C++ comment below is preserved
// verbatim; only the code is translated (v8:: calls -> the camelCased TS mirror,
// HandleScope / Isolate::Scope / Context::Scope -> the `using`-scope forms). The
// C preprocessor `#if defined(__EMSCRIPTEN__)` branches — the wasm target is
// always emscripten — are kept as marker comments so the file stays diffable
// against the original. The package's browser wasm transport needs the v8_capi
// flat-ABI module (not built in this tree), so main() is a reference translation;
// the playground executes `guestScript` through the real V8->wasm binary via the
// sandboxed-iframe runner (see src/sandbox.ts).

import v8 from "@browser-ports/v8-wasm";
import { NewStringType } from "@browser-ports/v8-wasm";

// #if defined(__EMSCRIPTEN__)
// Validates the runtime-JIT install + dispatch spine (defined in
// src/execution/wasm/wasm-builtin-dispatch.cc) before V8 init; it needs only the
// wasm linear memory, not an isolate, and aborts on failure.
declare function WasmRuntimeJitSelfTest(): void;

// Host-Intl marshalling bridge (src/execution/wasm/wasm-builtin-dispatch.cc).
// The jitless wasm build drops ICU (v8_enable_i18n_support=false) to save code
// size; the Intl surface is delegated to the host engine's native Intl through
// this single generic bridge (V8_WASM_PERF_PLAN.md §7.1/§7.2). {req} is a UTF-8
// JSON request {op,kind,locales,options,method,args}; the result is UTF-8 JSON
// written to {out} (capacity {out_cap}); the return value is the result byte
// length (which may exceed {out_cap}, signalling the caller to retry larger).
declare function v8_host_intl(req_ptr: number, req_len: number, out_ptr: number, out_cap: number): number;
// #endif

// Compiles and runs one source string, printing "RESULT[label]: value" (or
// "RESULT: value" when label is null) on success and the thrown message on
// stderr otherwise. Uses a TryCatch rather than ToLocalChecked so a syntax or
// runtime error from arbitrary input reports cleanly instead of aborting.
function RunSource(isolate: v8.Isolate, context: v8.Context, src: string, label: string | null): void {
  using try_catch = new v8.TryCatch(isolate);
  let source: v8.String | undefined;
  if ((source = v8.String.newFromUtf8(isolate, src).toLocal()) === undefined) return;
  // Give the script a resource name so stack frames render "test.js:line:col"
  // rather than "<anonymous>" (several mjsunit stack-trace tests assert the
  // absence of "anonymous" and real line/column numbers). Mirrors how d8 / file
  // execution name the top-level script via ScriptOrigin's resource_name.
  const origin = new v8.ScriptOrigin(v8.String.newFromUtf8Literal(isolate, "test.js"));
  let script: v8.Script | undefined;
  if ((script = v8.Script.compile(context, source, origin).toLocal()) === undefined) {
    const error = new v8.String.Utf8Value(isolate, try_catch.exception());
    process.stderr.write(`ERROR: ${error}\n`);
    return;
  }
  let result: v8.Value | undefined;
  if ((result = script.run(context).toLocal()) === undefined) {
    const error = new v8.String.Utf8Value(isolate, try_catch.exception());
    process.stderr.write(`ERROR: ${error}\n`);
    return;
  }
  const utf8 = new v8.String.Utf8Value(isolate, result);
  if (label !== null) {
    process.stdout.write(`RESULT[${label}]: ${utf8}\n`);
  } else {
    process.stdout.write(`RESULT: ${utf8}\n`);
  }
}

// #if defined(__EMSCRIPTEN__)
// __hostIntl(jsonRequest) -> jsonResult. Forwards a UTF-8 JSON request to the
// host engine's native Intl through the wasm dispatch bridge and returns the
// host's UTF-8 JSON reply, growing the buffer if the first attempt was too
// small. The guest-side polyfill (kIntlPolyfill) parses the reply and rethrows
// host errors in its own realm.
function HostIntlCallback(args: v8.FunctionCallbackInfo<v8.Value>): void {
  const isolate = args.getIsolate();
  using _scope = new v8.HandleScope(isolate);
  const req = new v8.String.Utf8Value(isolate, args.get(0));
  if (req.ptr() === null) return;
  let buf = new Uint8Array(4096);
  let needed = v8_host_intl(req.ptr(), req.length(), buf.byteOffset, buf.length);
  if (needed + 1 > buf.length) {
    buf = new Uint8Array(needed + 1);
    needed = v8_host_intl(req.ptr(), req.length(), buf.byteOffset, buf.length);
  }
  const out = v8.String.newFromUtf8(isolate, buf, NewStringType.kNormal, needed).toLocal();
  if (out !== undefined) {
    args.getReturnValue().set(out);
  }
}

// Guest-realm Intl polyfill installed only when the build dropped ICU (so the
// real Intl is absent). Each constructor and method marshals a JSON request to
// the host through __hostIntl; the host's native Intl is the implementation.
// Errors come back as {__error,__message} and are rethrown in this realm. This
// mirrors Intl's shape (NumberFormat/DateTimeFormat/Collator/PluralRules/
// RelativeTimeFormat/ListFormat/Segmenter/DisplayNames + getCanonicalLocales/
// supportedValuesOf) for the surface mjsunit exercises.
const kIntlPolyfill = String.raw`
(function() {
  if (typeof Intl !== "undefined") return;
  var send = globalThis.__hostIntl;
  function call(req) {
    // Intl date methods accept a Date or a numeric time value, but JSON cannot
    // carry a Date (it serializes to an ISO string the host reads as NaN). Marshal
    // any Date argument as its time value; the host formats it identically.
    if (req.args) {
      for (var i = 0; i < req.args.length; i++) {
        if (req.args[i] instanceof Date) req.args[i] = req.args[i].getTime();
      }
    }
    var r = JSON.parse(send(JSON.stringify(req)));
    if (r && r.__error) {
      var ctor = globalThis[r.__error] || Error;
      throw new ctor(r.__message);
    }
    return r;
  }
  function makeKind(kind, callMethods, resolveResult) {
    function Ctor(locales, options) {
      if (!(this instanceof Ctor)) return new Ctor(locales, options);
      this.__locales = locales;
      this.__options = options;
    }
    callMethods.forEach(function(m) {
      Ctor.prototype[m] = function() {
        return call({op: "call", kind: kind, locales: this.__locales,
                     options: this.__options, method: m,
                     args: Array.prototype.slice.call(arguments)});
      };
    });
    if (resolveResult) {
      Ctor.prototype.resolvedOptions = function() {
        return call({op: "resolve", kind: kind, locales: this.__locales,
                     options: this.__options});
      };
    }
    Ctor.supportedLocalesOf = function() {
      return call({op: "static", method: "supportedLocalesOf", kind: kind,
                   args: Array.prototype.slice.call(arguments)});
    };
    return Ctor;
  }
  var Intl = {};
  Intl.NumberFormat = makeKind("NumberFormat",
      ["format", "formatToParts", "formatRange", "formatRangeToParts"], true);
  Intl.DateTimeFormat = makeKind("DateTimeFormat",
      ["format", "formatToParts", "formatRange", "formatRangeToParts"], true);
  Intl.Collator = makeKind("Collator", ["compare"], true);
  Intl.PluralRules = makeKind("PluralRules", ["select", "selectRange"], true);
  Intl.RelativeTimeFormat = makeKind("RelativeTimeFormat",
      ["format", "formatToParts"], true);
  Intl.ListFormat = makeKind("ListFormat", ["format", "formatToParts"], true);
  Intl.Segmenter = makeKind("Segmenter", ["segment"], true);
  Intl.DisplayNames = makeKind("DisplayNames", ["of"], true);
  Intl.getCanonicalLocales = function() {
    return call({op: "static", method: "getCanonicalLocales",
                 args: Array.prototype.slice.call(arguments)});
  };
  Intl.supportedValuesOf = function() {
    return call({op: "static", method: "supportedValuesOf",
                 args: Array.prototype.slice.call(arguments)});
  };
  Object.defineProperty(globalThis, "Intl",
      {value: Intl, writable: true, configurable: true});
})();
`;

// Installs __hostIntl on the global and runs the polyfill silently (no RESULT
// print). A no-op when ICU is compiled in (the polyfill self-disables because
// the real Intl is present).
function InstallHostIntl(isolate: v8.Isolate, context: v8.Context): void {
  const fn = v8.Function.new(context, HostIntlCallback).toLocal();
  if (fn === undefined) return;
  const name = v8.String.newFromUtf8(isolate, "__hostIntl").toLocal();
  if (name === undefined) return;
  if (context.global().set(context, name, fn).isNothing()) return;
  using _try_catch = new v8.TryCatch(isolate);
  const source = v8.String.newFromUtf8(isolate, kIntlPolyfill).toLocal();
  if (source === undefined) return;
  const script = v8.Script.compile(context, source).toLocal();
  if (script === undefined) return;
  void script.run(context).toLocal();
}
// #endif  // defined(__EMSCRIPTEN__)

export async function main(argv: string[]): Promise<number> {
  // Initialize V8. `init()` loads the engine backend (the wasm/native transport)
  // — the browser-ports equivalent of InitializePlatform + Initialize.
  await v8.init();
  // #if defined(__EMSCRIPTEN__)
  WasmRuntimeJitSelfTest();
  // Under emscripten/NODERAWFS argv[0] is "./this.program", so resolve the data
  // files from the working directory rather than the executable path.
  if (!v8.V8.initializeICU("icudtl.dat")) {
    process.stderr.write("Failed to initialize ICU\n");
    return 1;
  }
  v8.V8.initializeExternalStartupDataFromFile("snapshot_blob.bin");
  // #endif
  // #if defined(__EMSCRIPTEN__)
  // The wasm build has no worker threads, so run V8 single-threaded (the V8 flag
  // and the platform must agree, or the worker task runner fails to start).
  // The build is jitless; --jitless makes the runtime flags agree (it implies
  // --regexp_interpret_all, so RegExp uses the bytecode interpreter instead of
  // the native macro-assembler the jitless target cannot create).
  //
  // --gc-global: the generational young-generation Scavenger is unsound on this
  // target. The minor GC relies on conservative stack scanning
  // (Heap::IterateConservativeStackRoots) to pin young objects reachable only
  // through raw (non-Handle) pointers held in C++ stack frames; on wasm the C++
  // stack is the engine's own value stack / locals, which cannot be scanned, so
  // the Scavenger evacuates such an object without updating its raw referent and
  // leaves a stale pointer (observed as source/string corruption after enough
  // young-gen churn: mul-exhaustive parts, string-indexof-2, etc.). The full
  // mark-compactor is sound here because its marking visits every live slot
  // precisely, so forcing every GC to be a global (full) GC removes the unsound
  // Scavenger while keeping GC correct. This is a required jitless-wasm
  // configuration, not a stub: the working collector is used, not a faked one.
  v8.V8.setFlagsFromString("--single-threaded --jitless --gc-global");
  // A browser embedder may pass extra V8 flags (e.g. --print-bytecode) through
  // the environment for diagnostics; applied before initialization.
  const extra_flags = process.env.V8PG_FLAGS;
  if (extra_flags) {
    v8.V8.setFlagsFromString(extra_flags);
  }
  // argv[2], when present, carries extra V8 flags (process.argv is forwarded to
  // main under emscripten/node, unlike getenv); used for --print-bytecode etc.
  if (argv.length > 2 && argv[2] != null && argv[2][0] !== "") {
    v8.V8.setFlagsFromString(argv[2]);
  }
  // #endif

  // Create a new Isolate and make it the current one.
  const create_params = v8.Isolate.createParams();
  const isolate = v8.Isolate.new(create_params);
  {
    using _isolate_scope = new v8.Isolate.Scope(isolate);

    // Create a stack-allocated handle scope.
    using _handle_scope = new v8.HandleScope(isolate);

    // Create a new context. Mirror d8's global template (Shell::CreateGlobalTemplate,
    // src/d8/d8.cc) so the global carries @@toStringTag="global" and
    // Object.prototype.toString.call(globalThis) / String(this) yield
    // "[object global]" as in d8 and Node -- several mjsunit tests assert this.
    const global_template = v8.ObjectTemplate.new(isolate);
    global_template.set(v8.Symbol.getToStringTag(isolate), v8.String.newFromUtf8Literal(isolate, "global"));
    const context = v8.Context.new(isolate, null, global_template);

    // Enter the context for compiling and running the hello world script.
    using _context_scope = new v8.Context.Scope(context);

    // #if defined(__EMSCRIPTEN__)
    // The wasm build drops ICU; delegate Intl to the host engine.
    InstallHostIntl(isolate, context);
    // #endif

    {
      let user_source: string | null = null;
      // A command-line argument is the most robust input channel under
      // emscripten/node (process.argv is forwarded to main, whereas getenv
      // reads emscripten's ENV which is not populated from process.env).
      if (argv.length > 1 && argv[1] != null && argv[1][0] !== "") {
        user_source = argv[1];
      }
      // #if defined(__EMSCRIPTEN__)
      // A browser embedder passes the source to run through the environment;
      // absent that, run the built-in regression+progress sequence.
      if (user_source === null) {
        user_source = process.env.V8PG_SOURCE ?? null;
      }
      // #endif
      if (user_source !== null && user_source[0] !== "") {
        RunSource(isolate, context, user_source, null);
      } else {
        // Each is a separate Run so an earlier result is flushed before a later
        // script can trap.
        const scripts = ["1+1", "var o; 7", "({x:5})", "({x:5}).x", "({a:1,b:2}).b"];
        for (const src of scripts) {
          RunSource(isolate, context, src, src);
        }
      }
    }
  }

  // Dispose the isolate and tear down V8.
  isolate.dispose();
  v8.V8.dispose();
  return 0;
}

// ---------------------------------------------------------------------------
// Playground bindings (not part of hello-world.cc): the guest JavaScript this
// sample compiles and runs through V8, plus display metadata. The iconic V8
// hello-world program; the in-tree hello-world.cc additionally runs a five-script
// regression sequence when no source is supplied (see the `scripts` array above).
export const guestScript = `'Hello' + ', World!'`;
export const sampleMeta = {
  id: "hello-world",
  title: "hello-world.cc",
  cc: "v8/samples/hello-world.cc",
  description:
    "The canonical V8 embedding: create an Isolate + Context, compile a source string, run it, and read the result. Runs 'Hello' + ', World!' through V8-compiled-to-wasm.",
} as const;
