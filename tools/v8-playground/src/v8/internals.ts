// Orchestrates one "V8 Internals" analysis: run the guest JS once through the
// real V8->wasm build with the internals flags, then parse the engine's own
// output into the inspector model (bytecode functions, source<->bytecode line
// map, hidden-class transitions, and the bytecode->wasm-handler index). Every
// field traces to real engine output; nothing is fabricated.
import type { BuildInfo } from "../lib/types";
import { runWasmInternals, type InternalsRun } from "../sandbox";
import { parseBytecodeDump, hasSourcePositions, buildSourceLineMap, type ParsedBytecode, type BcFunction, type BcInstruction } from "./bytecode";
import { parseMapLog, type ParsedMaps } from "./maps";
import { fetchHandlers, type HandlerIndex } from "./handlers";

export interface InternalsModel {
  source: string;
  run: InternalsRun;
  bytecode: ParsedBytecode;
  hasSourcePositions: boolean;
  maps: ParsedMaps;
  handlers: HandlerIndex | null;
  /** Instruction offset -> 1-based source line, per function. */
  lineMap: ReturnType<typeof buildSourceLineMap>;
  /** Whether the run produced any bytecode at all. */
  ok: boolean;
  error?: string;
}

export async function analyzeInternals(build: BuildInfo, source: string): Promise<InternalsModel> {
  const [run, handlers] = await Promise.all([
    runWasmInternals(build, source),
    fetchHandlers(build.id),
  ]);
  const bytecode = parseBytecodeDump(run.stdout);
  const maps = parseMapLog(run.logFile);
  const lineMap = buildSourceLineMap(source);
  const ok = bytecode.functions.length > 0;
  return {
    source,
    run,
    bytecode,
    hasSourcePositions: hasSourcePositions(bytecode),
    maps,
    handlers,
    lineMap,
    ok,
    error: ok ? undefined : run.stderr || run.output || "no bytecode produced",
  };
}

/**
 * Map a function's instructions to 1-based source lines using their (inherited)
 * source positions. Returns, per instruction index, the source line or null.
 */
export function instructionLines(fn: BcFunction, lineMap: ReturnType<typeof buildSourceLineMap>): (number | null)[] {
  return fn.instructions.map((ins) => (ins.sourcePos ? lineMap.lineForOffset(ins.sourcePos.offset) : null));
}

/** Instruction indices attributed to a given 1-based source line. */
export function instructionsForLine(
  fn: BcFunction,
  lineMap: ReturnType<typeof buildSourceLineMap>,
  line: number,
): number[] {
  const out: number[] = [];
  fn.instructions.forEach((ins, i) => {
    if (ins.sourcePos && lineMap.lineForOffset(ins.sourcePos.offset) === line) out.push(i);
  });
  return out;
}

/** A short human label for a function in the list. */
export function functionLabel(fn: BcFunction, index: number): string {
  if (fn.name) return fn.name;
  return index === 0 ? "(top-level)" : "(anonymous)";
}

export type { BcFunction, BcInstruction };
