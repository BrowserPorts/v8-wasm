// Client orchestration for the "Library" engine mode: load @browser-ports/v8-wasm
// subpath packages by dynamic import inside a worker, list their exported symbols,
// and run editor code with those exports injected into the eval scope. A fresh
// worker per call (like runtimes.ts's runHost) keeps runs isolated. Importing a
// subpath and inspecting/calling its API works; execution that reaches the core
// engine fails closed with the package's own missing-binding error (the v8_capi
// dist/v8.wasm artifact is not built in this tree) — surfaced verbatim, not faked.
import LibraryWorker from "./workers/library-worker.ts?worker";
import type { RunResult } from "./lib/types";
import type { LibPkg, LibLoad } from "./workers/library-worker";

export type { LibPkg, LibLoad } from "./workers/library-worker";

let counter = 0;

/** Static, source-derived metadata for the three loadable subpaths. */
export interface LibraryMeta {
  id: LibPkg;
  /** The bare import specifier a user writes in their own code. */
  subpath: string;
  label: string;
  /** One-line description drawn from the subpath module header. */
  blurb: string;
  /** How the exports appear in the run scope. */
  exposes: string;
}

export const LIBRARIES: LibraryMeta[] = [
  {
    id: "shadowrealm-polyfill",
    subpath: "@browser-ports/v8-wasm/shadowrealm-polyfill",
    label: "shadowrealm-polyfill",
    blurb: "TC39 ShadowRealm, each realm is a real separate wasm-V8 Isolate and Context with its own intrinsics",
    exposes: "ShadowRealm",
  },
  {
    id: "jsc",
    subpath: "@browser-ports/v8-wasm/jsc",
    label: "jsc",
    blurb: "JavaScriptCore C-API drop-in implemented over the v8:: mirror (JSGlobalContextCreate, JSEvaluateScript)",
    exposes: "JS* C-API fns + JSC namespace",
  },
  {
    id: "ses",
    subpath: "@browser-ports/v8-wasm/ses",
    label: "ses",
    blurb: "SES: lockdown() + harden() + Compartment, each Compartment a separate wasm-V8 realm",
    exposes: "Compartment, lockdown, harden + SES namespace",
  },
];

interface InspectedReply {
  type: "inspected";
  reqId: number;
  loaded: Record<string, LibLoad>;
}
interface RanReply {
  type: "ran";
  reqId: number;
  result: RunResult;
  loaded: Record<string, LibLoad>;
}

/** Import the given subpaths in a worker and return their exported symbol names. */
export function inspectLibraries(packages: LibPkg[], timeoutMs = 10000): Promise<Record<string, LibLoad>> {
  return new Promise((resolve) => {
    if (packages.length === 0) return resolve({});
    const worker = new LibraryWorker();
    const reqId = ++counter;
    let done = false;
    const finish = (r: Record<string, LibLoad>) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      worker.terminate();
      resolve(r);
    };
    const timer = setTimeout(() => finish(Object.fromEntries(packages.map((p) => [p, { exports: [], error: "import timed out" }]))), timeoutMs);
    worker.onmessage = (e: MessageEvent<InspectedReply>) => finish(e.data.loaded);
    worker.onerror = (e) => finish(Object.fromEntries(packages.map((p) => [p, { exports: [], error: e.message || "worker error" }])));
    worker.postMessage({ type: "inspect", reqId, packages });
  });
}

export interface LibraryRun {
  result: RunResult;
  loaded: Record<string, LibLoad>;
}

/** Run `code` with the checked subpaths' exports injected into the eval scope. */
export function runLibrary(code: string, packages: LibPkg[], timeoutMs = 8000): Promise<LibraryRun> {
  return new Promise((resolve) => {
    const worker = new LibraryWorker();
    const reqId = ++counter;
    let done = false;
    const finish = (r: LibraryRun) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      worker.terminate();
      resolve(r);
    };
    const timer = setTimeout(() => {
      finish({
        loaded: {},
        result: {
          ok: false,
          runId: reqId,
          engine: "host",
          console: [],
          ms: timeoutMs,
          isError: true,
          timedOut: true,
          error: { name: "Timeout", message: `Execution exceeded ${timeoutMs} ms and was terminated` },
        },
      });
    }, timeoutMs);
    worker.onmessage = (e: MessageEvent<RanReply>) => finish({ result: e.data.result, loaded: e.data.loaded });
    worker.onerror = (e) => finish({
      loaded: {},
      result: { ok: false, runId: reqId, engine: "host", console: [], ms: 0, isError: true, error: { name: "WorkerError", message: e.message || "worker crashed" } },
    });
    worker.postMessage({ type: "run", reqId, code, packages });
  });
}
