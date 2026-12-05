// Serialized value tree (produced in a worker, rendered by the inspector).
export type SNode =
  | { t: "null" }
  | { t: "undefined" }
  | { t: "number"; v: string }
  | { t: "string"; v: string; len?: number; truncated?: boolean }
  | { t: "boolean"; v: string }
  | { t: "bigint"; v: string }
  | { t: "symbol"; v: string }
  | { t: "function"; v: string; preview?: string }
  | { t: "class"; v: string; preview?: string }
  | { t: "circular" }
  | { t: "truncated"; preview?: string }
  | { t: "date"; v: string }
  | { t: "regexp"; v: string }
  | { t: "promise"; v: string; preview?: string }
  | { t: "error"; v: string; preview?: string; entries?: SEntry[] }
  | { t: "array"; len: number; ctor?: string; entries: SEntry[] }
  | { t: "typedarray"; ctor: string; len: number; entries: SEntry[] }
  | { t: "set"; len: number; entries: SEntry[] }
  | { t: "map"; len: number; entries: SEntry[] }
  | { t: "object"; ctor?: string; entries: SEntry[] };

export interface SEntry {
  k?: string;
  key?: SNode;
  value?: SNode;
  accessor?: "get" | "set";
  enumerable?: boolean;
  more?: number;
}

export interface SErr {
  name: string;
  message: string;
  stack?: string;
  line?: number;
  column?: number;
}

export interface ConsoleEvent {
  level: string;
  group: number;
  args: SNode[];
}

export interface BenchResult {
  meanNs: number;
  medianNs: number;
  minNs: number;
  p95Ns: number;
  opsPerSec: number;
  samples: number;
  totalCalls: number;
}

export interface RunResult {
  ok: boolean;
  runId: number;
  result?: SNode;
  isError?: boolean;
  error?: SErr;
  console: ConsoleEvent[];
  ms: number;
  memory?: { usedJSHeapSize?: number; totalJSHeapSize?: number; jsHeapSizeLimit?: number; deltaUsed?: number };
  globalsAdded?: string[];
  bench?: BenchResult;
  timedOut?: boolean;
  engine: "host" | "wasm";
}

export interface BuildInfo {
  id: string;
  browser: boolean;
  glueFile: string;
  wasmFile: string;
  wasmSize: number;
  builtAt: number;
  hasEmbedded: boolean;
  hasIcu: boolean;
  hasSnapshot: boolean;
  snapshotSize?: number;
  icuSize?: number;
  embeddedSize?: number;
  mksnapshotSize?: number;
  glueSize?: number;
  buildDurationMs?: number | null;
}
