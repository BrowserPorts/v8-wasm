// Lazy per-function disassembly of a build's gen/v8/embedded.wasm (the module
// holding every Ignition bytecode handler as a real wasm function). We decode
// the actual bytes with wasmparser's BinaryReader — never fabricated text: one
// sequential pass reads the type/import/function sections for the signature,
// skips every other function body (pointer arithmetic, no decode), and decodes
// only the requested function's operators into WAT-style lines with absolute
// file byte offsets, so output is cross-checkable against `wasm-objdump -d`.
// (A full-module `wasm-objdump -d` of the ~7.5 MB module is ~55 s / ~1 GB of
// text, hence on-demand single-function decode.)
import { readFile, stat } from "node:fs/promises";
import { existsSync } from "node:fs";
import { join } from "node:path";
import {
  BinaryReader,
  BinaryReaderState,
  OperatorCodeNames,
  OperatorCode,
  ExternalKind,
  Int64,
} from "wasmparser";

// TypeKind (wasmparser const enum) -> WAT type names.
const TYPE_NAMES = new Map([
  [-1, "i32"], [-2, "i64"], [-3, "f32"], [-4, "f64"], [-5, "v128"],
  [-8, "i8"], [-9, "i16"],
  [-12, "nullexnref"], [-13, "nullfuncref"], [-14, "nullexternref"], [-15, "nullref"],
  [-16, "funcref"], [-17, "externref"], [-18, "anyref"], [-19, "eqref"],
  [-20, "i31ref"], [-21, "structref"], [-22, "arrayref"], [-23, "exnref"],
]);

function typeName(t) {
  if (t == null) return "?";
  if (typeof t === "number") return TYPE_NAMES.get(t) ?? `type[${t}]`;
  // wasmparser Type / RefType instance.
  if (t.isIndex) return `(type $t${t.index})`;
  const k = t.kind;
  if (k === -28 /* ref */) return `(ref $t${t.ref_index})`;
  if (k === -29 /* ref_null */) return `(ref null $t${t.ref_index})`;
  return TYPE_NAMES.get(k) ?? `type(${k})`;
}

function fmtLiteral(lit) {
  if (lit instanceof Int64) return lit.toString();
  if (lit instanceof Uint8Array) return "0x" + [...lit].map((b) => b.toString(16).padStart(2, "0")).join("");
  if (typeof lit === "number" && !Number.isInteger(lit)) {
    return Object.is(lit, Math.fround(lit)) || Math.abs(lit) < 1e21 ? String(lit) : lit.toExponential();
  }
  return String(lit);
}

// Render one decoded operator's immediates the way WAT spells them.
function fmtOperands(op, funcNames) {
  const parts = [];
  if (op.blockType != null && op.blockType.kind !== -64 /* empty_block_type */) {
    parts.push("(result " + typeName(op.blockType) + ")");
  }
  if (op.brDepth != null) parts.push(String(op.brDepth));
  if (op.brTable != null) {
    const t = op.brTable;
    parts.push(t.slice(0, -1).join(" ") + " default=" + t[t.length - 1]);
  }
  if (op.relativeDepth != null) parts.push(String(op.relativeDepth));
  if (op.funcIndex != null) {
    const nm = funcNames?.get(op.funcIndex);
    parts.push(String(op.funcIndex) + (nm ? ` <${nm}>` : ""));
  }
  if (op.typeIndex != null) parts.push(`(type $t${op.typeIndex})`);
  if (op.tableIndex != null) parts.push(`(table ${op.tableIndex})`);
  if (op.localIndex != null) parts.push(String(op.localIndex));
  if (op.globalIndex != null) parts.push(String(op.globalIndex));
  if (op.fieldIndex != null) parts.push(String(op.fieldIndex));
  if (op.tagIndex != null) parts.push(String(op.tagIndex));
  if (op.segmentIndex != null) parts.push(String(op.segmentIndex));
  if (op.destinationIndex != null) parts.push(String(op.destinationIndex));
  if (op.memoryAddress != null) {
    const { flags, offset } = op.memoryAddress;
    if (offset) parts.push("offset=" + offset);
    parts.push("align=" + (1 << flags));
  }
  if (op.selectType != null) parts.push(typeName(op.selectType));
  if (op.refType != null) parts.push(typeName(op.refType));
  if (op.literal != null) parts.push(fmtLiteral(op.literal));
  return parts.join(" ");
}

const OPENERS = new Set([OperatorCode.block, OperatorCode.loop, OperatorCode.if, OperatorCode.try, OperatorCode.try_table]);

// name->index of every builtin in embedded.wasm.names, inverted to index->name
// so `call` targets and the function title show the real builtin symbol.
const NAME_LINE = /^(\d+)\s+\S+\s+(\S+)\s*$/;
async function builtinNames(buildDir) {
  const p = join(buildDir, "gen", "v8", "embedded.wasm.names");
  if (!existsSync(p)) return null;
  const names = new Map();
  for (const line of (await readFile(p, "utf8")).split("\n")) {
    const m = NAME_LINE.exec(line);
    if (m) names.set(Number(m[1]), m[2]);
  }
  return names;
}

// One decoded module + names cache per build, keyed by file identity, so a
// rebuilt embedded.wasm invalidates it. Holds the raw bytes (~7.5 MB) to make
// per-selection decodes take milliseconds instead of re-reading the file.
let moduleCache = null;

async function loadModule(outRoot, buildId) {
  if (buildId.includes("/") || buildId.includes("..")) return null;
  const buildDir = join(outRoot, buildId);
  const wasmPath = join(buildDir, "gen", "v8", "embedded.wasm");
  if (!existsSync(wasmPath)) return null;
  const st = await stat(wasmPath);
  const key = `${wasmPath}:${st.size}:${st.mtimeMs}`;
  if (moduleCache && moduleCache.key === key) return moduleCache;
  const buf = await readFile(wasmPath);
  const bytes = new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength);
  moduleCache = {
    key,
    wasmPath,
    bytes,
    size: st.size,
    names: await builtinNames(buildDir),
    fnCache: new Map(),
  };
  return moduleCache;
}

/**
 * Disassemble one function (by module-wide function index) of the build's
 * gen/v8/embedded.wasm. Returns { error } when the build/index can't be
 * resolved — the UI shows that verbatim, never fake instructions.
 */
export async function disassembleFunction(outRoot, buildId, funcIndex, limit = 4000) {
  if (!Number.isInteger(funcIndex) || funcIndex < 0) return { error: `invalid function index ${funcIndex}` };
  const mod = await loadModule(outRoot, buildId);
  if (!mod) return { error: `no gen/v8/embedded.wasm for build "${buildId}"` };
  const cacheKey = `${funcIndex}:${limit}`;
  const hit = mod.fnCache.get(cacheKey);
  if (hit) return hit;

  const reader = new BinaryReader();
  // Uint8Array views share the underlying buffer; give the reader the exact window.
  reader.setData(mod.bytes.buffer, mod.bytes.byteOffset, mod.bytes.byteLength, true);

  const funcTypeIndices = [];
  const types = [];
  let importedFuncs = 0;
  let codeEntry = -1;
  let inTarget = false;
  let bodyStart = 0;
  let bodyEnd = 0;
  let locals = [];
  let depth = 0;
  const instructions = [];
  let truncated = false;
  let prevPos = 0;

  const finish = () => {
    const typeIdx = funcTypeIndices[funcIndex - importedFuncs];
    const ty = types[typeIdx];
    const sigParts = [];
    if (ty?.params?.length) sigParts.push(`(param ${ty.params.map(typeName).join(" ")})`);
    if (ty?.returns?.length) sigParts.push(`(result ${ty.returns.map(typeName).join(" ")})`);
    const sig = ty ? sigParts.join(" ") : "?";
    const result = {
      build: buildId,
      funcIndex,
      name: mod.names?.get(funcIndex) ?? null,
      signature: sig,
      locals: locals.map((l) => ({ count: l.count, type: typeName(l.type) })),
      bodyStart,
      bodyEnd,
      bodyBytes: bodyEnd - bodyStart,
      instructionCount: instructions.length,
      truncated,
      instructions,
      decoder: "wasmparser@5 BinaryReader (server-side, decoded from the real module bytes)",
    };
    mod.fnCache.set(cacheKey, result);
    return result;
  };

  while (true) {
    prevPos = reader.position;
    if (!reader.read()) return { error: "unexpected end of module while decoding" };
    switch (reader.state) {
      case BinaryReaderState.ERROR:
        return { error: "wasm decode error: " + String(reader.error?.message || reader.error) };
      case BinaryReaderState.END_WASM:
        return { error: `function index ${funcIndex} not found (module has ${importedFuncs + funcTypeIndices.length} functions)` };
      case BinaryReaderState.TYPE_SECTION_ENTRY:
        types.push(reader.result);
        break;
      case BinaryReaderState.IMPORT_SECTION_ENTRY:
        if (reader.result.kind === ExternalKind.Function) importedFuncs++;
        break;
      case BinaryReaderState.FUNCTION_SECTION_ENTRY:
        funcTypeIndices.push(reader.result.typeIndex);
        break;
      case BinaryReaderState.BEGIN_FUNCTION_BODY: {
        codeEntry++;
        if (funcIndex < importedFuncs) return { error: `function ${funcIndex} is an import — it has no wasm body in this module` };
        if (codeEntry === funcIndex - importedFuncs) {
          inTarget = true;
          bodyStart = reader.position;
          // BinaryReader's private _functionRange.end is the true entry end
          // (bodyStart is post-locals); needed for an honest size + truncation.
          bodyEnd = reader._functionRange?.end ?? reader.position;
          locals = reader.result.locals ?? [];
        } else {
          reader.skipFunctionBody();
        }
        break;
      }
      case BinaryReaderState.CODE_OPERATOR: {
        if (!inTarget) break;
        const op = reader.result;
        if (op.code === OperatorCode.end || op.code === OperatorCode.else) depth = Math.max(0, depth - 1);
        instructions.push({
          offset: prevPos,
          depth,
          mnemonic: OperatorCodeNames[op.code] ?? `op(0x${op.code.toString(16)})`,
          operands: fmtOperands(op, mod.names),
        });
        if (op.code === OperatorCode.else) depth++;
        if (OPENERS.has(op.code)) depth++;
        if (instructions.length >= limit) {
          truncated = true;
          reader.skipFunctionBody();
          return finish();
        }
        break;
      }
      case BinaryReaderState.END_FUNCTION_BODY:
        if (inTarget) return finish();
        break;
      default:
        break;
    }
  }
}
