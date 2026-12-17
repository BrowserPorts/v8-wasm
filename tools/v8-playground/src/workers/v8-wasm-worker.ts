// Dedicated Web Worker driving our full-JIT V8-wasm browser build (d8_web.mjs)
// under COOP/COEP (SharedArrayBuffer + Emscripten pthreads + dynamic WebAssembly.Module JIT).

interface WasmRunMsg {
  type: "run";
  kind: "wasm" | "native";
  id: number;
  code: string;
  urls?: {
    glue: string;
    wasm: string;
    icu: string;
    snapshot: string;
  };
  flags?: string;
  readLog?: string;
}

async function runWasm(msg: WasmRunMsg) {
  const urls = msg.urls!;
  const stdoutLines: string[] = [];
  const stderrLines: string[] = [];
  const tInst0 = performance.now();

  const [modNs, wasmBytes, snapResp, icuResp] = await Promise.all([
    import(/* @vite-ignore */ urls.glue),
    fetch(urls.wasm).then((r) => {
      if (!r.ok) throw new Error(`Failed to fetch ${urls.wasm} (${r.status})`);
      return r.arrayBuffer();
    }),
    fetch(urls.snapshot).then((r) => (r.ok ? r.arrayBuffer() : null)),
    fetch(urls.icu).then((r) => (r.ok ? r.arrayBuffer() : null)),
  ]);

  const factory = modNs.default;
  if (typeof factory !== "function") {
    throw new Error(`Module ${urls.glue} has no default Emscripten factory export`);
  }

  let exitCode = 0;
  let postedResult = false;
  let instMs = 0;
  let tExec0 = performance.now();
  let capturedLogFile = "";
  let fallbackTimer: ReturnType<typeof setTimeout> | null = null;
  let safetyTimer: ReturnType<typeof setTimeout> | null = null;
  let resolveExit!: (code: number) => void;
  let rejectExit!: (err: Error) => void;
  const exitPromise = new Promise<number>((resolve, reject) => {
    resolveExit = resolve;
    rejectExit = reject;
  });
  const baseGlueDir = new URL(".", new URL(urls.glue, self.location.href)).href;

  const readLogFromFS = (m: any) => {
    if (!msg.readLog || capturedLogFile) return;
    try {
      const p = msg.readLog.startsWith("/") ? msg.readLog : "/" + msg.readLog;
      capturedLogFile = m.FS.readFile(p, { encoding: "utf8" });
    } catch {}
  };

  const buildPayload = (isError: boolean) => {
    const execMs = performance.now() - tExec0;
    readLogFromFS(mod);
    let output = "";
    const cleanStdout: string[] = [];
    for (const line of stdoutLines) {
      if (line.startsWith("__V8PG_RESULT__:")) {
        output = line.slice("__V8PG_RESULT__:".length);
      } else {
        cleanStdout.push(line);
      }
    }
    const stdout = cleanStdout.join("\n");
    const stderr = stderrLines.join("\n");
    if (!output && stdout) output = stdout;
    return {
      type: "result",
      engine: "wasm" as const,
      ok: exitCode === 0 && !isError,
      output,
      execMs,
      instMs,
      exitCode,
      stdout,
      stderr,
      logFile: capturedLogFile,
      isError: isError || exitCode !== 0,
    };
  };

  const mod = await factory({
    wasmBinary: new Uint8Array(wasmBytes),
    noInitialRun: true,
    mainScriptUrlOrBlob: new URL(urls.glue, self.location.href).href,
    locateFile: (p: string) => {
      if (p.endsWith(".wasm")) return urls.wasm;
      return baseGlueDir + p;
    },
    print: (line: string) => {
      const s = String(line);
      stdoutLines.push(s);
      if (s.startsWith("__V8PG_RESULT__:") && !postedResult && !fallbackTimer) {
        // Under PROXY_TO_PTHREAD + EXIT_RUNTIME=1, onExit fires once the
        // proxied main thread finishes and flushes libc buffers. Keep a short
        // fallback timer so the worker still resolves if teardown ever stalls.
        fallbackTimer = setTimeout(() => {
          if (!postedResult) {
            postedResult = true;
            (self as any).postMessage(buildPayload(false));
            resolveExit(0);
          }
        }, 1500);
      }
    },
    printErr: (line: string) => stderrLines.push(String(line)),
    onExit: (code: number) => {
      exitCode = code;
      readLogFromFS(mod);
      if (fallbackTimer) {
        clearTimeout(fallbackTimer);
        fallbackTimer = null;
      }
      if (safetyTimer) {
        clearTimeout(safetyTimer);
        safetyTimer = null;
      }
      resolveExit(code);
    },
    onAbort: (what: any) => {
      if (fallbackTimer) {
        clearTimeout(fallbackTimer);
        fallbackTimer = null;
      }
      if (safetyTimer) {
        clearTimeout(safetyTimer);
        safetyTimer = null;
      }
      rejectExit(new Error(`Wasm aborted: ${String(what)}`));
    },
  });

  if (snapResp) mod.FS.writeFile("/snapshot_blob.bin", new Uint8Array(snapResp));
  if (icuResp) mod.FS.writeFile("/icudtl.dat", new Uint8Array(icuResp));

  // Wrap user code so we reliably extract the completion value on stdout while preserving prints.
  const wrapped = `
const __src = ${JSON.stringify(msg.code)};
try {
  const __res = (0, eval)(__src);
  print("__V8PG_RESULT__:" + (__res === undefined ? "undefined" : String(__res)));
} catch (__e) {
  printErr(String((__e && __e.stack) || __e));
  quit(1);
}
`;
  mod.FS.writeFile("/__run.js", wrapped);
  instMs = performance.now() - tInst0;

  const userFlags = msg.flags ? msg.flags.trim().split(/\s+/).filter(Boolean) : [];
  const args: string[] = ["--thread-pool-size=2"];
  for (const tok of userFlags) args.push(tok);
  args.push("/__run.js");

  tExec0 = performance.now();
  let isError = false;
  try {
    safetyTimer = setTimeout(() => {
      rejectExit(new Error("V8-wasm execution timed out waiting for proxied main thread"));
    }, 120000);
    const ret = await mod.callMain(args);
    if (typeof ret === "number") exitCode = ret;
    await exitPromise;
  } catch (e: any) {
    if (typeof e?.status === "number") {
      exitCode = e.status;
    } else {
      isError = true;
      stderrLines.push(String(e?.stack || e));
    }
  } finally {
    if (fallbackTimer) clearTimeout(fallbackTimer);
    if (safetyTimer) clearTimeout(safetyTimer);
  }
  if (postedResult) return null;
  postedResult = true;
  return buildPayload(isError);
}

function runNative(msg: WasmRunMsg) {
  const t0 = performance.now();
  try {
    const val = (0, eval)(msg.code);
    const execMs = performance.now() - t0;
    return {
      type: "result",
      engine: "native",
      ok: true,
      output: val === undefined ? "undefined" : String(val),
      execMs,
      isError: false,
      error: null,
    };
  } catch (e: any) {
    const execMs = performance.now() - t0;
    return {
      type: "result",
      engine: "native",
      ok: false,
      output: "",
      execMs,
      isError: true,
      error: String(e?.stack || e),
    };
  }
}

self.onmessage = async (ev: MessageEvent<WasmRunMsg>) => {
  const msg = ev.data;
  if (!msg || msg.type !== "run") return;
  try {
    const res = msg.kind === "native" ? runNative(msg) : await runWasm(msg);
    if (res) (self as any).postMessage(res);
  } catch (e: any) {
    (self as any).postMessage({
      type: "result",
      engine: msg.kind,
      ok: false,
      output: "",
      execMs: 0,
      instMs: 0,
      exitCode: -1,
      stdout: "",
      stderr: String(e?.stack || e),
      logFile: "",
      isError: true,
      error: String(e?.stack || e),
    });
  }
};
