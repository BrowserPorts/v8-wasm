// Client for /v8api/wasmfn: the lazily-decoded WASM body of one interpreter
// handler function inside gen/v8/embedded.wasm. The server decodes the real
// module bytes with wasmparser (verified offset-for-offset against
// `wasm-objdump -d`); this module only fetches and caches per (build, index).
// On failure we surface the reason — the UI must say "disassembly unavailable"
// rather than show anything fabricated.

export interface WasmInstruction {
  /** Absolute byte offset of the instruction inside embedded.wasm. */
  offset: number;
  /** Block nesting depth, for indentation. */
  depth: number;
  mnemonic: string;
  operands: string;
}

export interface WasmFnDisasm {
  build: string;
  funcIndex: number;
  /** Builtin name from embedded.wasm.names, e.g. "LdarHandler". */
  name: string | null;
  /** WAT-style signature, e.g. "(param i32 ...) (result i32)". */
  signature: string;
  locals: { count: number; type: string }[];
  bodyStart: number;
  bodyEnd: number;
  bodyBytes: number;
  instructionCount: number;
  truncated: boolean;
  instructions: WasmInstruction[];
  decoder: string;
}

export type WasmFnResult = { ok: true; dis: WasmFnDisasm } | { ok: false; error: string };

const cache = new Map<string, WasmFnResult>();

export async function fetchWasmFn(build: string, funcIndex: number): Promise<WasmFnResult> {
  const key = `${build}:${funcIndex}`;
  const hit = cache.get(key);
  if (hit) return hit;
  let result: WasmFnResult;
  try {
    const r = await fetch(`/v8api/wasmfn?build=${encodeURIComponent(build)}&index=${funcIndex}`);
    const body = (await r.json()) as WasmFnDisasm & { error?: string };
    result = body.error || !r.ok ? { ok: false, error: body.error || `HTTP ${r.status}` } : { ok: true, dis: body };
  } catch (e) {
    result = { ok: false, error: String(e) };
  }
  // Don't cache transient network failures; do cache server verdicts.
  if (result.ok || !String((result as { error?: string }).error).startsWith("TypeError")) cache.set(key, result);
  return result;
}
