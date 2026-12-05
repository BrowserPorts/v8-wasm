// Maps an Ignition bytecode mnemonic to the real wasm interpreter handler that
// executes it. On this jitless V8->wasm build every bytecode is dispatched to a
// builtin named "<Bytecode>Handler" that lives as a function inside
// gen/v8/embedded.wasm. The server (/v8api/handlers) parses the build's
// embedded.wasm.names to return name->index; we look up "<Mnemonic>Handler" to
// draw the true "bytecode -> wasm function" pipeline edge from the build artifact.

export interface HandlerIndex {
  build: string;
  namesPath: string;
  totalBuiltins: number;
  handlerCount: number;
  embeddedSize: number | null;
  handlers: Record<string, number>;
}

export interface HandlerResolution {
  /** The builtin name, e.g. "LdarHandler" or "ShortStarHandler". */
  handler: string;
  /** Its function index inside gen/v8/embedded.wasm. */
  index: number;
}

let cache: { build: string; data: HandlerIndex } | null = null;

export async function fetchHandlers(buildId: string): Promise<HandlerIndex | null> {
  if (cache && cache.build === buildId) return cache.data;
  try {
    const r = await fetch(`/v8api/handlers?build=${encodeURIComponent(buildId)}`);
    if (!r.ok) return null;
    const data = (await r.json()) as HandlerIndex;
    if (!data.handlers) return null;
    cache = { build: buildId, data };
    return data;
  } catch {
    return null;
  }
}

// The short-star bytecodes Star0..Star15 all dispatch to a single ShortStarHandler
// (V8 collapses them into one handler); everything else is "<Mnemonic>Handler",
// with operand-scale prefixes ("Ldar.Wide") folding into "<base>WideHandler".
export function resolveHandler(mnemonic: string, index: HandlerIndex): HandlerResolution | null {
  const handlers = index.handlers;
  const tryName = (name: string): HandlerResolution | null =>
    name in handlers ? { handler: name, index: handlers[name] } : null;

  if (/^Star\d+$/.test(mnemonic)) return tryName("ShortStarHandler") ?? tryName("StarHandler");
  if (/^Ldar\d+$/.test(mnemonic)) return tryName("LdarHandler");

  const dot = mnemonic.indexOf(".");
  if (dot >= 0) {
    const base = mnemonic.slice(0, dot);
    const scale = mnemonic.slice(dot + 1); // "Wide" | "ExtraWide"
    return tryName(base + scale + "Handler") ?? tryName(base + "Handler");
  }
  return tryName(mnemonic + "Handler");
}
