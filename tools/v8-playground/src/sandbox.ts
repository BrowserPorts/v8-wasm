// Dedicated Web Worker execution: runs guest JS inside a COOP/COEP Worker hosting
// our full-JIT V8-wasm build (d8_web.mjs), and separately under the browser's native
// V8 engine in a Worker, capturing output + wall-clock timing + bytecode/map internals.
import V8WasmWorker from "./workers/v8-wasm-worker.ts?worker";
import type { BuildInfo } from "./lib/types";

let seq = 0;

export interface WasmSandboxResult {
  engine: "wasm";
  ok: boolean;
  output: string;
  execMs: number;
  instMs: number;
  exitCode: number;
  stdout: string;
  stderr: string;
  /** Contents of the V8 low-level logfile (--log-*), when one was requested. */
  logFile: string;
  isError: boolean;
  timedOut?: boolean;
}

export interface NativeSandboxResult {
  engine: "native";
  ok: boolean;
  output: string;
  execMs: number;
  isError: boolean;
  error: string | null;
  timedOut?: boolean;
}

interface WasmUrls {
  glue: string;
  wasm: string;
  icu: string;
  snapshot: string;
  embedded?: string;
}

function wasmUrls(build: BuildInfo): WasmUrls {
  const base = `/v8wasm/${encodeURIComponent(build.id)}/`;
  return {
    glue: base + build.glueFile,
    wasm: base + build.wasmFile,
    icu: base + "icudtl.dat",
    snapshot: base + "snapshot_blob.bin",
    embedded: build.hasEmbedded ? base + "gen/v8/embedded.wasm" : undefined,
  };
}

function runInSandbox<T>(
  job: Record<string, unknown>,
  timeoutMs: number,
): Promise<T> {
  return new Promise<T>((resolve, reject) => {
    const id = ++seq;
    const worker = new V8WasmWorker();

    let done = false;
    const cleanup = () => {
      clearTimeout(timer);
      worker.terminate();
    };
    const finish = (r: T) => {
      if (done) return;
      done = true;
      cleanup();
      resolve(r);
    };
    const timer = setTimeout(() => {
      if (done) return;
      done = true;
      cleanup();
      reject(new Error(`worker run exceeded ${timeoutMs} ms`));
    }, timeoutMs);

    worker.onmessage = (ev: MessageEvent) => {
      if (ev.data?.type === "result") {
        finish(ev.data as T);
      }
    };
    worker.onerror = (ev) => {
      if (done) return;
      done = true;
      cleanup();
      reject(new Error(ev.message || "worker crashed"));
    };

    worker.postMessage({ type: "run", id, ...job });
  });
}

/** Run guest JS through the real V8->wasm build in a sandboxed iframe. */
export async function runWasmSandbox(
  build: BuildInfo,
  code: string,
  timeoutMs = 60000,
  flags?: string,
  readLog?: string,
): Promise<WasmSandboxResult> {
  try {
    const r = await runInSandbox<WasmSandboxResult>(
      { kind: "wasm", code, urls: wasmUrls(build), flags, readLog },
      timeoutMs,
    );
    return { ...r, logFile: r.logFile || "", ok: r.exitCode === 0 && !r.isError };
  } catch (e) {
    return {
      engine: "wasm", ok: false, output: "", execMs: 0, instMs: 0, exitCode: -2,
      stdout: "", stderr: String((e as Error)?.message || e), logFile: "", isError: true, timedOut: true,
    };
  }
}

// The diagnostic flags the V8 Internals inspector turns on for one real run:
//   --print-bytecode                    full Ignition disassembly to stdout
//   --no-enable-lazy-source-positions   force source positions into the dump so
//                                       bytecodes link back to JS source spans
//   --log-maps --log-maps-details       hidden-class create/transition events +
//                                       per-Map structure, written to the logfile
//   --no-logfile-per-isolate --logfile=v8.log   a stable MEMFS path to read back
export const INTERNALS_FLAGS =
  "--print-bytecode --no-enable-lazy-source-positions --log-maps --log-maps-details --no-logfile-per-isolate --logfile=v8.log";
const INTERNALS_LOGFILE = "v8.log";

export interface InternalsRun {
  ok: boolean;
  /** RESULT: value from the run. */
  output: string;
  execMs: number;
  instMs: number;
  exitCode: number;
  /** Full stdout (bytecode dump + RESULT lines). */
  stdout: string;
  stderr: string;
  /** Full V8 low-level logfile (map events). */
  logFile: string;
  isError: boolean;
  timedOut?: boolean;
}

/**
 * Run the guest JS once through the real V8->wasm build with the internals flags,
 * returning the raw bytecode dump (stdout) and map log (logfile) for parsing.
 */
export async function runWasmInternals(build: BuildInfo, code: string, timeoutMs = 90000): Promise<InternalsRun> {
  const r = await runWasmSandbox(build, code, timeoutMs, INTERNALS_FLAGS, INTERNALS_LOGFILE);
  return {
    ok: r.ok,
    output: r.output,
    execMs: r.execMs,
    instMs: r.instMs,
    exitCode: r.exitCode,
    stdout: r.stdout,
    stderr: r.stderr,
    logFile: r.logFile,
    isError: r.isError,
    timedOut: r.timedOut,
  };
}

/** Run guest JS under the sandbox's own native JS engine (indirect eval). */
export async function runNativeSandbox(code: string, timeoutMs = 15000): Promise<NativeSandboxResult> {
  try {
    const r = await runInSandbox<NativeSandboxResult>({ kind: "native", code }, timeoutMs);
    return { ...r, ok: !r.isError };
  } catch (e) {
    return { engine: "native", ok: false, output: "", execMs: 0, isError: true, error: String((e as Error)?.message || e), timedOut: true };
  }
}

// A stable microbenchmark driver (ported from src/workers/host-worker.ts's
// doBench: warmup, adaptive batch, multiple rounds, median). Both engines run
// this IDENTICAL program: it evaluates the script once to capture its completion
// value (the output), compiles it once via `new Function`, then times repeated
// calls with Date.now() (the V8->wasm context has no `performance` global) and
// returns a JSON summary. Time is reported as median ms/call.
export function benchDriver(code: string): string {
  const encoded = JSON.stringify(code);
  return `(function(){
  var __code = ${encoded};
  var __out;
  try { __out = eval(__code); } catch (e) { return JSON.stringify({ error: String((e && e.stack) || e) }); }
  var __fn;
  try { __fn = new Function(__code); } catch (e) { return JSON.stringify({ error: String((e && e.stack) || e) }); }
  for (var i = 0; i < 50; i++) __fn();
  var batch = 1;
  while (true) {
    var t0 = Date.now();
    for (var i = 0; i < batch; i++) __fn();
    var dt = Date.now() - t0;
    if (dt >= 5 || batch >= (1 << 20)) break;
    batch = batch * 2;
  }
  var rounds = 12;
  var samples = [];
  for (var r = 0; r < rounds; r++) {
    var s = Date.now();
    for (var i = 0; i < batch; i++) __fn();
    samples.push((Date.now() - s) / batch);
  }
  samples.sort(function(a, b){ return a - b; });
  var sum = 0; for (var i = 0; i < samples.length; i++) sum += samples[i];
  var out; try { out = __out === undefined ? "undefined" : String(__out); } catch (e) { out = "<value>"; }
  return JSON.stringify({
    output: out,
    medianMsPerCall: samples[rounds >> 1],
    meanMsPerCall: sum / rounds,
    minMsPerCall: samples[0],
    batch: batch, rounds: rounds
  });
})()`;
}

export interface BenchSummary {
  output: string;
  medianNsPerCall: number;
  meanNsPerCall: number;
  minNsPerCall: number;
  batch: number;
  rounds: number;
  error?: string;
}

function parseBench(raw: string): BenchSummary | null {
  try {
    const j = JSON.parse(raw);
    if (j.error) return { output: "", medianNsPerCall: 0, meanNsPerCall: 0, minNsPerCall: 0, batch: 0, rounds: 0, error: j.error };
    return {
      output: j.output,
      medianNsPerCall: j.medianMsPerCall * 1e6,
      meanNsPerCall: j.meanMsPerCall * 1e6,
      minNsPerCall: j.minMsPerCall * 1e6,
      batch: j.batch,
      rounds: j.rounds,
    };
  } catch {
    return null;
  }
}

export interface CompareResult {
  native: { result: NativeSandboxResult; bench: BenchSummary | null };
  wasm: { result: WasmSandboxResult; bench: BenchSummary | null };
  outputsMatch: boolean;
  /** wasm median / native median (how many times slower V8-wasm is). */
  ratio: number | null;
}

/** Deliverable 3: run the SAME script under native JS and V8-wasm in the sandbox,
 *  comparing outputs and stable median timings. */
export async function compareNativeVsWasm(build: BuildInfo, code: string): Promise<CompareResult> {
  const driver = benchDriver(code);
  const [nativeRes, wasmRes] = await Promise.all([runNativeSandbox(driver), runWasmSandbox(build, driver)]);
  const nativeBench = nativeRes.isError ? null : parseBench(nativeRes.output);
  const wasmBench = wasmRes.isError ? null : parseBench(wasmRes.output);
  const nOut = nativeBench?.output ?? "";
  const wOut = wasmBench?.output ?? "";
  const outputsMatch = nativeBench != null && wasmBench != null && !nativeBench.error && !wasmBench.error && nOut === wOut;
  const ratio =
    nativeBench && wasmBench && nativeBench.medianNsPerCall > 0 ? wasmBench.medianNsPerCall / nativeBench.medianNsPerCall : null;
  return {
    native: { result: nativeRes, bench: nativeBench },
    wasm: { result: wasmRes, bench: wasmBench },
    outputsMatch,
    ratio,
  };
}
