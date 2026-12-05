// Client orchestration of the two in-browser engines and the read-only build /
// test APIs. host = the page's own V8; wasm = our V8->wasm build in a worker.
import HostWorker from "./workers/host-worker.ts?worker";
import type { RunResult, BuildInfo } from "./lib/types";

let counter = 0;

export type Engine = "host" | "wasm";
export type RunMode = "run" | "bench";

export function runHost(code: string, mode: RunMode = "run", timeoutMs = 8000): Promise<RunResult> {
  return new Promise((resolve) => {
    const worker = new HostWorker();
    const runId = ++counter;
    let done = false;
    const finish = (r: RunResult) => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      worker.terminate();
      resolve(r);
    };
    const timer = setTimeout(() => {
      finish({
        ok: false,
        runId,
        engine: "host",
        console: [],
        ms: timeoutMs,
        isError: true,
        timedOut: true,
        error: { name: "Timeout", message: `Execution exceeded ${timeoutMs} ms and was terminated.` },
      });
    }, timeoutMs);
    worker.onmessage = (e: MessageEvent<RunResult>) => finish(e.data);
    worker.onerror = (e) => {
      finish({
        ok: false,
        runId,
        engine: "host",
        console: [],
        ms: 0,
        isError: true,
        error: { name: "WorkerError", message: e.message || "worker crashed" },
      });
    };
    worker.postMessage({ type: mode === "bench" ? "bench" : "run", runId, code });
  });
}

export interface SuiteInfo {
  id: string;
  label: string;
  available: boolean;
  count: number;
}
export interface TestEntry {
  name: string;
  size: number;
}

export async function fetchBuilds(): Promise<{ outRoot: string; builds: BuildInfo[] }> {
  const r = await fetch("/v8api/builds");
  if (!r.ok) return { outRoot: "", builds: [] };
  return r.json();
}

export async function fetchSuites(): Promise<SuiteInfo[]> {
  const r = await fetch("/v8api/suites");
  if (!r.ok) return [];
  return (await r.json()).suites;
}

export async function fetchTests(suite: string, filter: string): Promise<{ available: boolean; tests: TestEntry[]; truncated?: boolean }> {
  const r = await fetch(`/v8api/tests?suite=${encodeURIComponent(suite)}&filter=${encodeURIComponent(filter)}`);
  if (!r.ok) return { available: false, tests: [] };
  return r.json();
}

export async function fetchTestProgram(suite: string, name: string): Promise<{ program?: string; flags?: string[]; error?: string }> {
  const r = await fetch(`/v8api/test?suite=${encodeURIComponent(suite)}&name=${encodeURIComponent(name)}`);
  if (!r.ok) return { error: "fetch failed" };
  return r.json();
}

export async function fetchTestRaw(suite: string, name: string): Promise<{ code?: string; flags?: string[]; error?: string }> {
  const r = await fetch(`/v8api/test?suite=${encodeURIComponent(suite)}&name=${encodeURIComponent(name)}&raw=1`);
  if (!r.ok) return { error: "fetch failed" };
  return r.json();
}
