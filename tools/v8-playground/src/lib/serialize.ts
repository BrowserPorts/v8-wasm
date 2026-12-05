import type { SNode, SEntry, SErr } from "./types";

const MAX_DEPTH = 6;
const MAX_ENTRIES = 120;
const MAX_STRING = 12000;

function ctorName(v: object): string {
  try {
    const proto = Object.getPrototypeOf(v);
    if (proto === null) return "Object(null)";
    return proto.constructor?.name || "Object";
  } catch {
    return "Object";
  }
}

function funcSig(v: Function): string {
  try {
    const s = Function.prototype.toString.call(v).replace(/\s+/g, " ").trim();
    return s.length > 90 ? s.slice(0, 90) : s;
  } catch {
    return "function";
  }
}

function previewOf(v: object): string {
  try {
    if (Array.isArray(v)) return `Array(${v.length})`;
    return ctorName(v) + " {}";
  } catch {
    return "{}";
  }
}

function ownEntries(v: object, depth: number, seen: WeakSet<object>): SEntry[] {
  const out: SEntry[] = [];
  let descs: Record<string | symbol, PropertyDescriptor>;
  try {
    descs = Object.getOwnPropertyDescriptors(v);
  } catch {
    return out;
  }
  const keys: (string | symbol)[] = [...Object.getOwnPropertyNames(v), ...Object.getOwnPropertySymbols(v)];
  let n = 0;
  for (const key of keys) {
    if (n++ >= MAX_ENTRIES) {
      out.push({ more: keys.length - MAX_ENTRIES });
      break;
    }
    const d = descs[key as string];
    const label = typeof key === "symbol" ? key.toString() : key;
    if (d && (d.get || d.set)) {
      if (d.get) {
        try {
          out.push({ k: label, accessor: "get", value: serialize(d.get.call(v), depth + 1, seen) });
        } catch (e) {
          out.push({ k: label, accessor: "get", value: { t: "error", v: "[throws: " + (e as Error)?.message + "]" } });
        }
      } else {
        out.push({ k: label, accessor: "set", value: { t: "undefined" } });
      }
      continue;
    }
    try {
      out.push({ k: label, value: serialize((v as Record<string, unknown>)[key as string], depth + 1, seen), enumerable: d ? d.enumerable : true });
    } catch {
      out.push({ k: label, value: { t: "error", v: "[throws]" } });
    }
  }
  return out;
}

export function serialize(v: unknown, depth: number, seen: WeakSet<object>): SNode {
  if (v === null) return { t: "null" };
  const tp = typeof v;
  if (tp === "undefined") return { t: "undefined" };
  if (tp === "number") return { t: "number", v: Object.is(v, -0) ? "-0" : String(v) };
  if (tp === "string") {
    const s = v as string;
    return s.length > MAX_STRING ? { t: "string", v: s.slice(0, MAX_STRING), len: s.length, truncated: true } : { t: "string", v: s, len: s.length };
  }
  if (tp === "boolean") return { t: "boolean", v: String(v) };
  if (tp === "bigint") return { t: "bigint", v: (v as bigint).toString() + "n" };
  if (tp === "symbol") return { t: "symbol", v: (v as symbol).toString() };
  if (tp === "function") {
    const fn = v as Function;
    const isClass = /^\s*class[\s{]/.test(Function.prototype.toString.call(fn).slice(0, 12));
    return { t: isClass ? "class" : "function", v: fn.name || "(anonymous)", preview: funcSig(fn) };
  }
  const obj = v as object;
  if (seen.has(obj)) return { t: "circular" };
  if (depth >= MAX_DEPTH) return { t: "truncated", preview: previewOf(obj) };
  seen.add(obj);
  try {
    if (Array.isArray(obj)) {
      const entries: SEntry[] = [];
      for (let i = 0; i < obj.length && i < MAX_ENTRIES; i++) entries.push({ k: String(i), value: serialize(obj[i], depth + 1, seen) });
      if (obj.length > MAX_ENTRIES) entries.push({ more: obj.length - MAX_ENTRIES });
      const cn = ctorName(obj);
      return { t: "array", len: obj.length, ctor: cn !== "Array" ? cn : undefined, entries };
    }
    if (obj instanceof Date) return { t: "date", v: isNaN(obj.getTime()) ? "Invalid Date" : obj.toISOString() };
    if (obj instanceof RegExp) return { t: "regexp", v: obj.toString() };
    if (obj instanceof Error) {
      const err = obj as Error;
      return { t: "error", v: `${err.name}: ${err.message}`, preview: err.stack, entries: ownEntries(obj, depth, seen).filter((e) => e.k !== "stack" && e.k !== "message") };
    }
    if (obj instanceof Map) {
      const entries: SEntry[] = [];
      let i = 0;
      for (const [k, val] of obj) {
        if (i++ >= MAX_ENTRIES) break;
        entries.push({ key: serialize(k, depth + 1, seen), value: serialize(val, depth + 1, seen) });
      }
      return { t: "map", len: obj.size, entries };
    }
    if (obj instanceof Set) {
      const entries: SEntry[] = [];
      let i = 0;
      for (const val of obj) {
        if (i++ >= MAX_ENTRIES) break;
        entries.push({ value: serialize(val, depth + 1, seen) });
      }
      return { t: "set", len: obj.size, entries };
    }
    if (obj instanceof Promise) return { t: "promise", v: "Promise", preview: "Promise { <pending> }" };
    if (ArrayBuffer.isView(obj) && !(obj instanceof DataView)) {
      const ta = obj as unknown as { length: number; constructor: { name: string }; [i: number]: number };
      const entries: SEntry[] = [];
      for (let i = 0; i < ta.length && i < MAX_ENTRIES; i++) entries.push({ k: String(i), value: serialize(ta[i], depth + 1, seen) });
      return { t: "typedarray", ctor: ta.constructor.name, len: ta.length, entries };
    }
    if (obj instanceof ArrayBuffer) return { t: "object", ctor: `ArrayBuffer(${obj.byteLength})`, entries: [] };
    return { t: "object", ctor: ctorName(obj), entries: ownEntries(obj, depth, seen) };
  } finally {
    seen.delete(obj);
  }
}

export function safeSerialize(v: unknown): SNode {
  try {
    return serialize(v, 0, new WeakSet());
  } catch (e) {
    return { t: "error", v: "[unserializable: " + (e as Error)?.message + "]" };
  }
}

export function serializeError(e: unknown): SErr {
  if (e instanceof Error) {
    const out: SErr = { name: e.name, message: e.message, stack: e.stack };
    const loc = parseStackLoc(e.stack);
    if (loc) {
      out.line = loc.line;
      out.column = loc.column;
    }
    return out;
  }
  return { name: "Uncaught", message: typeof e === "string" ? e : String(e) };
}

// Find the first <anonymous>/playground frame line:col so we can place an editor marker.
function parseStackLoc(stack?: string): { line: number; column: number } | null {
  if (!stack) return null;
  for (const line of stack.split("\n")) {
    const m = line.match(/<anonymous>:(\d+):(\d+)/) || line.match(/eval:(\d+):(\d+)/) || line.match(/playground[^:]*:(\d+):(\d+)/);
    if (m) return { line: Number(m[1]), column: Number(m[2]) };
  }
  return null;
}
