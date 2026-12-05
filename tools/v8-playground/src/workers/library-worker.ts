// Library-experiment worker for the "Library" engine mode. It dynamically
// imports the @browser-ports/v8-wasm subpath packages the user checked, exposes
// their exports in the eval scope (as flat globals + a per-package namespace),
// and runs the editor code through the SAME completion-eval path the host worker
// uses (indirect eval, async fallback, console capture, structured serialize).
//
// A fresh worker is spun per request (like runtimes.ts's host worker), so nothing
// leaks between runs. Importing a subpath succeeds and its API is inspectable and
// callable; anything that reaches through to the core engine (new ShadowRealm(),
// Compartment.evaluate, JSEvaluateScript) fails closed with the package's own
// specific missing-binding error because the v8_capi dist/v8.wasm artifact is not
// built in this tree — those errors are surfaced verbatim, never faked.
import { safeSerialize, serializeError } from "../lib/serialize";
import type { ConsoleEvent, RunResult, SNode } from "../lib/types";

/** The subpath package ids the Library panel can load. */
export type LibPkg = "shadowrealm-polyfill" | "jsc" | "ses";

interface InspectMsg {
  type: "inspect";
  reqId: number;
  packages: LibPkg[];
}
interface RunMsg {
  type: "run";
  reqId: number;
  code: string;
  packages: LibPkg[];
}
type LibMsg = InspectMsg | RunMsg;

/** Per-package load outcome: the runtime export names, or the import error. */
export interface LibLoad {
  exports: string[];
  error?: string;
}

// ---- console capture (compact form of host-worker's patched console) ----
const consoleEvents: ConsoleEvent[] = [];
let groupDepth = 0;
function rec(level: string, args: unknown[]) {
  if (consoleEvents.length < 5000) consoleEvents.push({ level, group: groupDepth, args: args.map(safeSerialize) });
}
const patched = {
  log: (...a: unknown[]) => rec("log", a),
  info: (...a: unknown[]) => rec("info", a),
  warn: (...a: unknown[]) => rec("warn", a),
  error: (...a: unknown[]) => rec("error", a),
  debug: (...a: unknown[]) => rec("debug", a),
  dir: (o: unknown) => rec("log", [o]),
  trace: (...a: unknown[]) => rec("trace", a.length ? a : ["console.trace"]),
  table: (o: unknown) => rec("table", [o]),
  assert: (c: unknown, ...a: unknown[]) => {
    if (!c) rec("error", ["Assertion failed:", ...a]);
  },
  group: (...a: unknown[]) => {
    rec("group", a);
    groupDepth++;
  },
  groupCollapsed: (...a: unknown[]) => {
    rec("group", a);
    groupDepth++;
  },
  groupEnd: () => {
    if (groupDepth > 0) groupDepth--;
  },
  clear: () => {
    consoleEvents.length = 0;
  },
};
(self as unknown as { console: unknown }).console = patched;

const indirectEval = eval;

// Static import() literals so Vite can resolve the aliases and code-split each
// subpath; the map key is the checkbox id the client sends.
function importPackage(pkg: LibPkg): Promise<Record<string, unknown>> {
  switch (pkg) {
    case "shadowrealm-polyfill":
      return import("@browser-ports/v8-wasm/shadowrealm-polyfill");
    case "jsc":
      return import("@browser-ports/v8-wasm/jsc");
    case "ses":
      return import("@browser-ports/v8-wasm/ses");
    default:
      return Promise.reject(new Error(`unknown library subpath: ${pkg satisfies never}`));
  }
}

// Friendly per-package namespace globals (in addition to the flat exports). The
// shadowrealm package's primary export is already the flat `ShadowRealm` class,
// so it gets no namespace alias that would shadow it.
const NS_ALIAS: Partial<Record<LibPkg, string>> = { ses: "SES", jsc: "JSC" };

interface Loaded {
  ns: Record<string, unknown>;
  exports: string[];
}

async function load(pkg: LibPkg): Promise<{ loaded?: Loaded; info: LibLoad }> {
  try {
    const ns = await importPackage(pkg);
    const exports = Object.keys(ns)
      .filter((k) => k !== "default")
      .sort();
    return { loaded: { ns, exports }, info: { exports } };
  } catch (e) {
    return { info: { exports: [], error: (e as Error)?.message || String(e) } };
  }
}

async function loadAll(packages: LibPkg[]): Promise<{ loaded: Map<LibPkg, Loaded>; report: Record<string, LibLoad> }> {
  const loaded = new Map<LibPkg, Loaded>();
  const report: Record<string, LibLoad> = {};
  for (const pkg of packages) {
    const { loaded: l, info } = await load(pkg);
    report[pkg] = info;
    if (l) loaded.set(pkg, l);
  }
  return { loaded, report };
}

// Expose each loaded package's exports as globals so indirect eval (which runs in
// global scope) sees ShadowRealm / Compartment / lockdown / harden / JS* functions, plus
// SES and JSC namespace objects. Returns the injected keys so we can restore.
function inject(loaded: Map<LibPkg, Loaded>): string[] {
  const g = globalThis as unknown as Record<string, unknown>;
  const keys: string[] = [];
  for (const [pkg, { ns }] of loaded) {
    for (const name of Object.keys(ns)) {
      if (name === "default") continue;
      g[name] = ns[name];
      keys.push(name);
    }
    const alias = NS_ALIAS[pkg];
    if (alias) {
      g[alias] = ns;
      keys.push(alias);
    }
  }
  return keys;
}
function restore(keys: string[]): void {
  const g = globalThis as unknown as Record<string, unknown>;
  for (const k of keys) delete g[k];
}

async function evalCompletion(code: string): Promise<unknown> {
  try {
    let value = indirectEval(code);
    if (value && (typeof value === "object" || typeof value === "function") && typeof (value as { then?: unknown }).then === "function") {
      value = await (value as Promise<unknown>);
    }
    return value;
  } catch (e) {
    const msg = (e as Error)?.message || "";
    if (e instanceof SyntaxError && /await is only valid|await is only allowed|Unexpected reserved word|may only be used/i.test(msg)) {
      return await indirectEval(`(async()=>{\n${code}\n})()`);
    }
    throw e;
  }
}

import { initV8, v8, createDefaultPlatform } from "@ferrochrome/v8";

let v8Initialized = false;
async function ensureV8Initialized(): Promise<void> {
  if (v8Initialized) return;
  const resp = await fetch("/v8api/builds");
  if (!resp.ok) return;
  const { builds } = (await resp.json()) as { builds: Array<{ id: string; hasApi?: boolean }> };
  const apiBuild = builds.find((b) => b.hasApi);
  if (!apiBuild) return;
  const base = `/v8wasm/${encodeURIComponent(apiBuild.id)}/`;
  const [modNs, wasmBuf, snapResp, icuResp] = await Promise.all([
    import(/* @vite-ignore */ `${base}v8_wasm_api.mjs`),
    fetch(`${base}v8_wasm_api.wasm`).then((r) => r.arrayBuffer()),
    fetch(`${base}snapshot_blob.bin`).then((r) => (r.ok ? r.arrayBuffer() : null)),
    fetch(`${base}icudtl.dat`).then((r) => (r.ok ? r.arrayBuffer() : null)),
  ]);
  const mod = await initV8({
    module: modNs.default,
    emscriptenOptions: {
      wasmBinary: new Uint8Array(wasmBuf),
      locateFile: (p: string) => (p.endsWith(".wasm") ? `${base}v8_wasm_api.wasm` : p),
    },
  });
  if (icuResp) {
    mod.FS.writeFile("/icudtl.dat", new Uint8Array(icuResp));
    v8.V8.initializeICU("/icudtl.dat");
  }
  if (snapResp) {
    mod.FS.writeFile("/snapshot_blob.bin", new Uint8Array(snapResp));
    v8.V8.initializeExternalStartupDataFromFile("/snapshot_blob.bin");
  }
  const platform = createDefaultPlatform(2);
  v8.V8.initializePlatform(platform);
  v8.V8.initialize();
  v8Initialized = true;
}

async function doRun(msg: RunMsg): Promise<{ result: RunResult; loaded: Record<string, LibLoad> }> {
  await ensureV8Initialized();
  const { loaded, report } = await loadAll(msg.packages);
  const injected = inject(loaded);
  const t0 = performance.now();
  let result: SNode | undefined;
  let isError = false;
  let error;
  try {
    result = safeSerialize(await evalCompletion(msg.code));
  } catch (e) {
    isError = true;
    error = serializeError(e);
  } finally {
    restore(injected);
  }
  const ms = performance.now() - t0;
  const runResult: RunResult = {
    ok: !isError,
    runId: msg.reqId,
    engine: "host",
    console: consoleEvents,
    ms,
    result,
    isError,
    error,
    globalsAdded: injected.slice(0, 64),
  };
  return { result: runResult, loaded: report };
}

self.onmessage = async (e: MessageEvent<LibMsg>) => {
  const msg = e.data;
  const post = (self as unknown as { postMessage: (m: unknown) => void }).postMessage;
  if (msg.type === "inspect") {
    const { report } = await loadAll(msg.packages);
    post({ type: "inspected", reqId: msg.reqId, loaded: report });
    return;
  }
  try {
    const { result, loaded } = await doRun(msg);
    post({ type: "ran", reqId: msg.reqId, result, loaded });
  } catch (err) {
    post({
      type: "ran",
      reqId: msg.reqId,
      loaded: {},
      result: {
        ok: false,
        runId: msg.reqId,
        engine: "host",
        console: consoleEvents,
        ms: 0,
        isError: true,
        error: serializeError(err),
      } satisfies RunResult,
    });
  }
};
