// Executes user code in the page's own V8 (the "native" engine), isolated in a
// fresh worker per run so global/lexical state never leaks between runs and a
// runaway run can be terminated from the main thread. One run per worker.
import { safeSerialize, serializeError } from "../lib/serialize";
import type { ConsoleEvent, RunResult, BenchResult, SNode } from "../lib/types";

interface RunMsg {
  type: "run" | "bench";
  runId: number;
  code: string;
}

interface PerfMemory {
  usedJSHeapSize: number;
  totalJSHeapSize: number;
  jsHeapSizeLimit: number;
}

const consoleEvents: ConsoleEvent[] = [];
let groupDepth = 0;
const counters: Record<string, number> = Object.create(null);
const timers = new Map<string, number>();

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
  count: (l = "default") => {
    counters[l] = (counters[l] || 0) + 1;
    rec("log", [`${l}: ${counters[l]}`]);
  },
  countReset: (l = "default") => {
    counters[l] = 0;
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
  time: (l = "default") => timers.set(l, performance.now()),
  timeEnd: (l = "default") => {
    const t = timers.get(l);
    if (t != null) {
      rec("log", [`${l}: ${(performance.now() - t).toFixed(3)} ms`]);
      timers.delete(l);
    }
  },
  timeLog: (l = "default", ...a: unknown[]) => {
    const t = timers.get(l);
    if (t != null) rec("log", [`${l}: ${(performance.now() - t).toFixed(3)} ms`, ...a]);
  },
  clear: () => {
    consoleEvents.length = 0;
  },
};
// eslint-disable-next-line @typescript-eslint/no-explicit-any
(self as unknown as { console: unknown }).console = patched;

const indirectEval = eval;

function memorySnapshot(): PerfMemory | undefined {
  const m = (performance as unknown as { memory?: PerfMemory }).memory;
  return m ? { usedJSHeapSize: m.usedJSHeapSize, totalJSHeapSize: m.totalJSHeapSize, jsHeapSizeLimit: m.jsHeapSizeLimit } : undefined;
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

async function doRun(code: string): Promise<Partial<RunResult>> {
  const before = new Set(Object.getOwnPropertyNames(globalThis));
  const memBefore = memorySnapshot();
  const t0 = performance.now();
  let result: SNode | undefined;
  let isError = false;
  let error;
  try {
    const value = await evalCompletion(code);
    result = safeSerialize(value);
  } catch (e) {
    isError = true;
    error = serializeError(e);
  }
  const ms = performance.now() - t0;
  const memAfter = memorySnapshot();
  const added = Object.getOwnPropertyNames(globalThis).filter((k) => !before.has(k));
  const memory = memAfter
    ? { ...memAfter, deltaUsed: memBefore ? memAfter.usedJSHeapSize - memBefore.usedJSHeapSize : undefined }
    : undefined;
  return { result, isError, error, ms, memory, globalsAdded: added.slice(0, 64) };
}

async function doBench(code: string): Promise<Partial<RunResult>> {
  let fn: () => unknown;
  let error;
  try {
    fn = indirectEval(`(function __bench(){\n${code}\n})`) as () => unknown;
  } catch (e) {
    return { isError: true, error: serializeError(e) };
  }
  try {
    for (let i = 0; i < 50; i++) fn();
  } catch (e) {
    error = serializeError(e);
    return { isError: true, error };
  }
  const samples: number[] = [];
  const batch = 1000;
  const rounds = 40;
  for (let r = 0; r < rounds; r++) {
    const t0 = performance.now();
    for (let i = 0; i < batch; i++) fn();
    const t1 = performance.now();
    samples.push(((t1 - t0) * 1e6) / batch); // ns per call
  }
  samples.sort((a, b) => a - b);
  const sum = samples.reduce((a, b) => a + b, 0);
  const mean = sum / samples.length;
  const bench: BenchResult = {
    meanNs: mean,
    medianNs: samples[Math.floor(samples.length / 2)],
    minNs: samples[0],
    p95Ns: samples[Math.floor(samples.length * 0.95)],
    opsPerSec: 1e9 / mean,
    samples: rounds,
    totalCalls: batch * rounds,
  };
  return { bench };
}

self.onmessage = async (e: MessageEvent<RunMsg>) => {
  const msg = e.data;
  let partial: Partial<RunResult> = {};
  try {
    partial = msg.type === "bench" ? await doBench(msg.code) : await doRun(msg.code);
  } catch (err) {
    partial = { isError: true, error: serializeError(err) };
  }
  const out: RunResult = {
    ok: !partial.isError,
    runId: msg.runId,
    engine: "host",
    console: consoleEvents,
    ms: partial.ms ?? 0,
    ...partial,
  };
  (self as unknown as { postMessage: (m: unknown) => void }).postMessage(out);
};
