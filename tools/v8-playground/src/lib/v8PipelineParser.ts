// Structured parser for V8 compilation pipeline traces:
//   --trace-opt, --trace-deopt, --trace-gc, --print-bytecode,
//   --print-maglev-graph, --trace-turbo-graph, --print-opt-code.
//
// Separates user console/stdout output from V8 trace & IR output and groups
// timeline events and IR/code artifacts per function.

export type PipelinePresetId =
  | "off"
  | "tier-up"
  | "bytecode"
  | "maglev"
  | "turboshaft"
  | "emitted-wasm"
  | "full";

export interface PipelinePreset {
  id: PipelinePresetId;
  label: string;
  flags: string;
  description: string;
}

export const PIPELINE_PRESETS: readonly PipelinePreset[] = [
  {
    id: "off",
    label: "Off",
    flags: "",
    description: "Run without V8 pipeline tracing flags",
  },
  {
    id: "tier-up",
    label: "Tier-up",
    flags: "--trace-opt --trace-deopt",
    description: "Trace optimization tier-ups and speculative deoptimizations",
  },
  {
    id: "bytecode",
    label: "Bytecode",
    flags: "--print-bytecode --trace-opt",
    description: "Print Ignition bytecode arrays alongside tier-up events",
  },
  {
    id: "maglev",
    label: "Maglev",
    flags: "--print-maglev-code --trace-opt",
    description: "Print Maglev compilation and bytecode alongside tier-up events",
  },
  {
    id: "turboshaft",
    label: "Turboshaft",
    flags: "--trace-turbo-graph --trace-opt",
    description: "Trace Turboshaft and TurboFan IR graphs per phase",
  },
  {
    id: "emitted-wasm",
    label: "Emitted Wasm",
    flags: "--print-maglev-code --trace-turbo-graph --trace-opt",
    description: "Trace Maglev and TurboFan codegen alongside tier-up events",
  },
  {
    id: "full",
    label: "Full",
    flags:
      "--trace-opt --trace-deopt --print-bytecode --print-maglev-code --trace-turbo-graph",
    description: "Capture every release-safe tier from Ignition bytecode through TurboFan",
  },
];

export function presetById(id: PipelinePresetId): PipelinePreset {
  return PIPELINE_PRESETS.find((p) => p.id === id) ?? PIPELINE_PRESETS[0];
}

export function buildPipelineFlags(preset: PipelinePresetId, traceGc: boolean): string {
  const parts: string[] = [];
  const base = presetById(preset).flags.trim();
  if (base) parts.push(base);
  if (traceGc) parts.push("--trace-gc");
  return parts.join(" ");
}

export type TierName = "Ignition" | "Sparkplug" | "Maglev" | "TurboFan";

export const TIER_RANK: Record<TierName, number> = {
  Ignition: 0,
  Sparkplug: 1,
  Maglev: 2,
  TurboFan: 3,
};

export type PipelineStageId = "timeline" | "bytecode" | "maglev" | "turboshaft" | "code" | "raw";

export type TimelineEventKind =
  | "mark"
  | "compile-start"
  | "compile-done"
  | "compile-abort"
  | "cache-hit"
  | "deopt"
  | "gc";

export interface CompileTiming {
  prepareMs?: number;
  executeMs?: number;
  finalizeMs?: number;
  totalMs: number;
}

export interface TimelineEvent {
  id: number;
  seq: number;
  kind: TimelineEventKind;
  fnName: string;
  tier?: TierName;
  fromTier?: TierName;
  isOsr?: boolean;
  mode?: string;
  reason?: string;
  deoptKind?: string;
  bytecodeOffset?: number;
  compileMs?: CompileTiming;
  gcKind?: string;
  gcDetail?: string;
  rawLine: string;
}

export type IrBlockKind = "preamble" | "block" | "loop" | "merge" | "section";

export interface IrBlock {
  header: string;
  kind: IrBlockKind;
  lines: string[];
  startLine: number;
}

export interface IrPhaseSection {
  id: string;
  stage: "bytecode" | "maglev" | "turboshaft" | "code";
  title: string;
  fnName: string;
  tier?: TierName;
  codeKind?: string;
  optimizationId?: number;
  rawSource?: string;
  text: string;
  lineCount: number;
  blocks: IrBlock[];
}

export interface FunctionPipeline {
  name: string;
  highestTier: TierName;
  tiersSeen: TierName[];
  deoptCount: number;
  deoptReasons: string[];
  events: TimelineEvent[];
  bytecode: IrPhaseSection[];
  maglev: IrPhaseSection[];
  turboshaft: IrPhaseSection[];
  code: IrPhaseSection[];
}

export interface PipelineStageCounts {
  timeline: number;
  bytecode: number;
  maglev: number;
  turboshaft: number;
  code: number;
  rawLines: number;
}

export interface ParsedV8Pipeline {
  events: TimelineEvent[];
  functions: FunctionPipeline[];
  functionsByName: Record<string, FunctionPipeline>;
  stageCounts: PipelineStageCounts;
  /** Clean stdout lines from guest JS (console.log / print), stripped of V8 trace & IR dumps. */
  userStdout: string;
  /** Only lines classified as V8 trace / IR / code output. */
  rawTrace: string;
  /** Full combined stdout + stderr output for raw inspection. */
  combinedRaw: string;
  hasTraceData: boolean;
}

// ---------- Helpers ----------

export function normalizeTier(raw?: string | null): TierName | undefined {
  if (!raw) return undefined;
  const u = raw.trim().toUpperCase();
  if (u.includes("TURBOFAN") || u.includes("TURBOSHAFT") || u === "OPTIMIZED") return "TurboFan";
  if (u.includes("MAGLEV")) return "Maglev";
  if (u.includes("SPARKPLUG") || u.includes("BASELINE")) return "Sparkplug";
  if (u.includes("IGNITION") || u.includes("INTERPRETED")) return "Ignition";
  return undefined;
}

function extractFunctionName(fragment: string): string {
  // <JSFunction sumScaled (sfi = 0x...)>
  const jsFn = /<JSFunction\s+([^\s(>]+)?(?:\s*\(sfi\s*=|\s*>)/.exec(fragment);
  if (jsFn) {
    const n = (jsFn[1] || "").trim();
    return n || "(anonymous)";
  }
  // <SharedFunctionInfo sumScaled>
  const sfi = /<SharedFunctionInfo(?:\s+([^>]+))?>/.exec(fragment);
  if (sfi) {
    const n = (sfi[1] || "").trim();
    return n || "(top-level)";
  }
  // Fallback: quoted or bare token
  const stripped = fragment
    .replace(/0x[0-9a-f]+/gi, "")
    .replace(/[<>]/g, "")
    .trim();
  if (!stripped) return "(anonymous)";
  const tok = stripped.split(/\s+/)[0];
  return tok || "(anonymous)";
}

function parseCompileTiming(tail: string): CompileTiming | undefined {
  // "- took 0.123, 0.456, 0.012 ms"
  const three = /took\s+([\d.]+),\s*([\d.]+),\s*([\d.]+)\s*ms/i.exec(tail);
  if (three) {
    const prepareMs = Number(three[1]);
    const executeMs = Number(three[2]);
    const finalizeMs = Number(three[3]);
    return {
      prepareMs,
      executeMs,
      finalizeMs,
      totalMs: prepareMs + executeMs + finalizeMs,
    };
  }
  // "- took 1.23 ms"
  const one = /took\s+([\d.]+)\s*ms/i.exec(tail);
  if (one) {
    return { totalMs: Number(one[1]) };
  }
  return undefined;
}

function cleanMode(raw?: string): string | undefined {
  if (!raw) return undefined;
  return raw.replace(/^ConcurrencyMode::k/i, "").trim() || undefined;
}

// ---------- Block splitter for IR / Bytecode / Code ----------

const RE_MAGLEV_BLOCK = /^\s*Block\s+(b\d+)(.*)$/;
const RE_TURBOSHAFT_BLOCK = /^\s*(MERGE|LOOP|BLOCK)\s+(B\d+)(.*)$/;
const RE_TURBOFAN_BLOCK = /^\s*---\s*BLOCK\s+(B\d+)(.*?)\s*---\s*$/;
const RE_BYTECODE_TABLE = /^(Constant pool|Handler Table|Source Position Table)\s*\(/;
const RE_CODE_SECTION =
  /^(Instructions\s*\(|Safepoints\s*\(|Deoptimization Input Data|RelocInfo|Inlined functions|--- Raw source ---|--- Optimized code ---|--- Code ---|--- Wasm)/;

export function parseIrBlocks(text: string, stage: IrPhaseSection["stage"]): IrBlock[] {
  const lines = text.split("\n");
  const blocks: IrBlock[] = [];
  let cur: IrBlock = {
    header: stage === "bytecode" ? "Header & Bytecode" : stage === "code" ? "Metadata" : "Preamble",
    kind: "preamble",
    lines: [],
    startLine: 1,
  };

  const flush = () => {
    if (cur.lines.length > 0 || cur.kind !== "preamble") {
      blocks.push(cur);
    }
  };

  for (let i = 0; i < lines.length; i++) {
    const line = lines[i];
    const lineNo = i + 1;

    if (stage === "maglev") {
      const m = RE_MAGLEV_BLOCK.exec(line);
      if (m) {
        flush();
        const isLoop = /loop/i.test(m[2]);
        cur = {
          header: line.trim(),
          kind: isLoop ? "loop" : "block",
          lines: [],
          startLine: lineNo,
        };
        continue;
      }
    } else if (stage === "turboshaft") {
      const ts = RE_TURBOSHAFT_BLOCK.exec(line);
      if (ts) {
        flush();
        const kw = ts[1].toUpperCase();
        cur = {
          header: line.trim(),
          kind: kw === "LOOP" ? "loop" : kw === "MERGE" ? "merge" : "block",
          lines: [],
          startLine: lineNo,
        };
        continue;
      }
      const tf = RE_TURBOFAN_BLOCK.exec(line);
      if (tf) {
        flush();
        cur = {
          header: line.trim(),
          kind: /loop/i.test(tf[2]) ? "loop" : "block",
          lines: [],
          startLine: lineNo,
        };
        continue;
      }
    } else if (stage === "bytecode") {
      if (RE_BYTECODE_TABLE.test(line)) {
        flush();
        cur = {
          header: line.trim(),
          kind: "section",
          lines: [],
          startLine: lineNo,
        };
        continue;
      }
    } else if (stage === "code") {
      if (RE_CODE_SECTION.test(line)) {
        flush();
        cur = {
          header: line.trim(),
          kind: "section",
          lines: [],
          startLine: lineNo,
        };
        continue;
      }
    }

    cur.lines.push(line);
  }

  flush();
  return blocks;
}

// ---------- Single-line trace event parser ----------

const RE_MARK =
  /^\[(?:manually\s+)?marking\s+(.+?)\s+for optimization(?:\s+to\s+([A-Z0-9_]+))?(?:,\s*([^,\]]+))?(?:,\s*reason:\s*([^\]]+))?\]$/i;
const RE_COMPILE_START =
  /^\[compiling method\s+(.+?)\s+(?:\(target\s+([A-Z0-9_]+)\)|using\s+([A-Za-z0-9_]+))(.*?)\]$/i;
const RE_COMPILE_DONE =
  /^\[completed (?:compiling|optimizing)\s+(.+?)\s+(?:\(target\s+([A-Z0-9_]+)\)|using\s+([A-Za-z0-9_]+))(.*?)\]$/i;
const RE_COMPILE_ABORT =
  /^\[aborted (?:compiling|optimizing)\s+(.+?)\s+(?:\(target\s+([A-Z0-9_]+)\)|using\s+([A-Za-z0-9_]+))(.*?)\]$/i;
const RE_CACHE_HIT =
  /^\[found optimized code for\s+(.+?)\s+\(target\s+([A-Z0-9_]+)\)(.*?)\]$/i;
const RE_BAILOUT_BEGIN =
  /^\[bailout\s*\(kind:\s*([^,]+),\s*reason:\s*([^,\)]+)(?:,\s*type:\s*([^\)]+))?\):\s*begin\.\s*deoptimizing\s+(.+?)\]$/i;
const RE_DEOPT_CLASSIC =
  /^\[deoptimizing\s*\((?:DEOPT\s+)?([^\)]+)\):\s*begin\s+(.+?)\]$/i;
const RE_DEP_DEOPT =
  /^\[marking dependent code\s+0x[0-9a-f]+\s+\(([^\)]+)\)\s+for deoptimization\]$/i;
const RE_GC =
  /^\[[^\]]+\]\s*([\d.]+)\s*ms:\s*(Scavenge|Mark-Compact|Mark-Sweep|MinorMS|MinorMC|Incremental Marking)\b(.*)$/i;

// Non-event V8 trace lines that should still be filtered from user stdout
const RE_TRACE_NOISE =
  /^\[(?:bailout end\.|deoptimizing\s*\([^)]+\):\s*end|not marking function|disabled optimization|resetting|flushed compiling|OSR)/i;

function tryParseTimelineEvent(
  line: string,
  nextId: () => number,
  seq: number,
): { event?: TimelineEvent; isNoise?: boolean } {
  const trimmed = line.trim();
  if (!trimmed.startsWith("[")) return {};

  let m: RegExpExecArray | null;

  if ((m = RE_MARK.exec(trimmed))) {
    const fnName = extractFunctionName(m[1]);
    let tier = normalizeTier(m[2]);
    let mode: string | undefined;
    let reason = m[4]?.trim();
    const mid = m[3]?.trim();
    if (mid) {
      if (/^reason:/i.test(mid)) {
        reason = mid.replace(/^reason:\s*/i, "").trim();
      } else {
        mode = cleanMode(mid);
      }
    }
    if (!tier) {
      if (/MAGLEV/i.test(trimmed)) tier = "Maglev";
      else if (/TURBOFAN|TURBOSHAFT/i.test(trimmed)) tier = "TurboFan";
      else if (/BASELINE|SPARKPLUG/i.test(trimmed)) tier = "Sparkplug";
    }
    return {
      event: {
        id: nextId(),
        seq,
        kind: "mark",
        fnName,
        tier,
        mode,
        reason,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_COMPILE_START.exec(trimmed))) {
    const fnName = extractFunctionName(m[1]);
    const tier = normalizeTier(m[2] || m[3]);
    const tail = m[4] || "";
    const isOsr = /\bOSR\b/.test(tail);
    const modeMatch = /mode:\s*([^\],]+)/i.exec(tail);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "compile-start",
        fnName,
        tier,
        isOsr,
        mode: cleanMode(modeMatch?.[1]),
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_COMPILE_DONE.exec(trimmed))) {
    const fnName = extractFunctionName(m[1]);
    const tier = normalizeTier(m[2] || m[3]);
    const tail = m[4] || "";
    const isOsr = /\bOSR\b/.test(tail);
    const compileMs = parseCompileTiming(tail);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "compile-done",
        fnName,
        tier,
        isOsr,
        compileMs,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_COMPILE_ABORT.exec(trimmed))) {
    const fnName = extractFunctionName(m[1]);
    const tier = normalizeTier(m[2] || m[3]);
    const tail = m[4] || "";
    const isOsr = /\bOSR\b/.test(tail);
    const reasonMatch = /because:\s*([^-]+)/i.exec(tail);
    const compileMs = parseCompileTiming(tail);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "compile-abort",
        fnName,
        tier,
        isOsr,
        reason: reasonMatch?.[1]?.trim(),
        compileMs,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_CACHE_HIT.exec(trimmed))) {
    const fnName = extractFunctionName(m[1]);
    const tier = normalizeTier(m[2]);
    const tail = m[3] || "";
    const isOsr = /\bOSR\b/i.test(tail);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "cache-hit",
        fnName,
        tier,
        isOsr,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_BAILOUT_BEGIN.exec(trimmed))) {
    const deoptKind = m[1].trim();
    const reason = m[2].trim();
    const rest = m[4];
    const fnName = extractFunctionName(rest);
    const codeTier = /<Code\s+([A-Z0-9_]+)>/i.exec(rest);
    const bcOff = /bytecode offset\s+(\d+)/i.exec(rest);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "deopt",
        fnName,
        tier: normalizeTier(codeTier?.[1]),
        deoptKind,
        reason,
        bytecodeOffset: bcOff ? Number(bcOff[1]) : undefined,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_DEOPT_CLASSIC.exec(trimmed))) {
    const deoptKind = m[1].trim();
    const rest = m[2];
    const fnName = extractFunctionName(rest);
    const reasonMatch = /reason:\s*([^,\]]+)/i.exec(rest);
    const bcOff = /bytecode offset\s+(\d+)/i.exec(rest);
    return {
      event: {
        id: nextId(),
        seq,
        kind: "deopt",
        fnName,
        deoptKind,
        reason: reasonMatch?.[1]?.trim(),
        bytecodeOffset: bcOff ? Number(bcOff[1]) : undefined,
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_DEP_DEOPT.exec(trimmed))) {
    return {
      event: {
        id: nextId(),
        seq,
        kind: "deopt",
        fnName: "(dependent code)",
        deoptKind: "dependent-code",
        reason: m[1].trim(),
        rawLine: trimmed,
      },
    };
  }

  if ((m = RE_GC.exec(trimmed))) {
    const elapsedMs = m[1];
    const gcKind = m[2].trim();
    const detail = m[3].trim();
    return {
      event: {
        id: nextId(),
        seq,
        kind: "gc",
        fnName: "(GC)",
        gcKind,
        gcDetail: `${elapsedMs} ms: ${detail}`,
        rawLine: trimmed,
      },
    };
  }

  if (RE_TRACE_NOISE.test(trimmed)) {
    return { isNoise: true };
  }

  return {};
}

// ---------- Section headers ----------

const RE_DASH_RULE = /^-{20,}\s*$/;
const RE_BEGIN_COMPILE = /^Begin compiling method\s+(.*?)\s+using\s+([A-Za-z0-9_]+)\s*$/i;
const RE_FINISH_COMPILE = /^Finished compiling method\s+(.*?)\s+using\s+([A-Za-z0-9_]+)\s*$/i;
const RE_BYTECODE_HDR =
  /^\[generated bytecode for function:\s*(.*?)\s*\(0x([0-9a-f]+)\s*<SharedFunctionInfo(?:\s+[^>]*)?>\)\]\s*$/;
const RE_MAGLEV_GRAPH_AFTER = /^Graph after\s+(.+?)\s*$/i;
const RE_TURBO_PHASE_5 = /^-----\s+(.+?)\s+-----\s*$/;
const RE_TURBO_NAMED = /^---\s+(Turboshaft|TurboFan|Maglev|Schedule)(.*?)---\s*$/i;
const RE_RAW_SOURCE = /^---\s*Raw source\s*---\s*$/i;
const RE_OPT_CODE = /^---\s*(Optimized code|Code|Wasm code|Emitted Wasm[^-]*)\s*---\s*$/i;
const RE_END_CODE = /^---\s*End code\s*---\s*$/i;

const RE_BYTECODE_BODY_LINE =
  /^(?:Bytecode length:|Parameter count|Register count|Frame size|OSR urgency:|Bytecode age:|Constant pool|Handler Table|Source Position Table|\s+0x[0-9a-f]+\s+@|\s+\d+\s+[SE]>\s+0x|\s+\d+:\s|\s+from\s+to|\s+\(\d+,\d+\)|\s+\d+\s+->\s+\d+)/;

const RE_DEOPT_DETAIL_LINE =
  /^\s+(?:translating|reading|stack|input|output|frame|materialized|caller|pc|fp|sp)\b/i;

// ---------- Main Parser ----------

interface ActiveSection {
  stage: IrPhaseSection["stage"];
  title: string;
  fnName: string;
  tier?: TierName;
  codeKind?: string;
  optimizationId?: number;
  rawSource?: string;
  lines: string[];
  sawSourcePosTable?: boolean;
}

export function parseV8Pipeline(stdout: string, stderr = ""): ParsedV8Pipeline {
  const events: TimelineEvent[] = [];
  const sections: IrPhaseSection[] = [];
  const userStdoutLines: string[] = [];
  const rawTraceLines: string[] = [];

  let nextEventId = 1;
  let nextSectionId = 1;
  let seq = 0;

  let activeCompile: { fnName: string; compiler: "maglev" | "turboshaft" } | null = null;
  let lastKnownFn = "(top-level)";
  let lastMaglevFn = "";
  let lastTurboFn = "";
  let activeSection: ActiveSection | null = null;
  let collectingRawSource = false;
  let rawSourceBuf: string[] = [];
  let pendingRawSource: string | undefined;
  let inDeoptBlock = false;
  let pendingDashRule = false;

  const flushSection = () => {
    if (!activeSection) return;
    // Trim trailing blank lines cleanly
    while (
      activeSection.lines.length > 0 &&
      activeSection.lines[activeSection.lines.length - 1].trim() === ""
    ) {
      activeSection.lines.pop();
    }
    const text = activeSection.lines.join("\n");
    if (text.trim().length > 0) {
      const blocks = parseIrBlocks(text, activeSection.stage);
      sections.push({
        id: `sec-${nextSectionId++}`,
        stage: activeSection.stage,
        title: activeSection.title,
        fnName: activeSection.fnName || "(anonymous)",
        tier: activeSection.tier,
        codeKind: activeSection.codeKind,
        optimizationId: activeSection.optimizationId,
        rawSource: activeSection.rawSource,
        text,
        lineCount: activeSection.lines.length,
        blocks,
      });
    }
    activeSection = null;
  };

  const processStream = (raw: string, isStderr: boolean) => {
    if (!raw) return;
    const lines = raw.split("\n");

    for (let i = 0; i < lines.length; i++) {
      const line = lines[i].replace(/\r$/, "");
      const trimmed = line.trim();

      // Handle deferred dash rule before Begin/Finished compiling
      if (RE_DASH_RULE.test(trimmed)) {
        pendingDashRule = true;
        rawTraceLines.push(line);
        continue;
      }

      // 1. Begin / Finished compiling method banners
      let m: RegExpExecArray | null;
      if ((m = RE_BEGIN_COMPILE.exec(trimmed))) {
        pendingDashRule = false;
        inDeoptBlock = false;
        flushSection();
        const fnName = m[1].trim() || "(anonymous)";
        const compilerRaw = m[2].trim().toLowerCase();
        const compiler: "maglev" | "turboshaft" = compilerRaw.includes("maglev")
          ? "maglev"
          : "turboshaft";
        activeCompile = { fnName, compiler };
        lastKnownFn = fnName;
        if (compiler === "maglev") lastMaglevFn = fnName;
        else lastTurboFn = fnName;
        rawTraceLines.push(line);
        continue;
      }

      if ((m = RE_FINISH_COMPILE.exec(trimmed))) {
        pendingDashRule = false;
        inDeoptBlock = false;
        flushSection();
        activeCompile = null;
        rawTraceLines.push(line);
        continue;
      }

      if (pendingDashRule) {
        pendingDashRule = false;
        if (activeSection) {
          activeSection.lines.push("---------------------------------------------------");
        }
      }

      // 2. End code marker
      if (RE_END_CODE.test(trimmed)) {
        rawTraceLines.push(line);
        if (activeSection?.stage === "code") {
          flushSection();
        }
        continue;
      }

      // 3. Raw source preamble before Optimized code
      if (RE_RAW_SOURCE.test(trimmed)) {
        inDeoptBlock = false;
        flushSection();
        collectingRawSource = true;
        rawSourceBuf = [];
        rawTraceLines.push(line);
        continue;
      }

      // 4. Emitted code / optimized code header
      if ((m = RE_OPT_CODE.exec(trimmed))) {
        inDeoptBlock = false;
        if (collectingRawSource) {
          pendingRawSource = rawSourceBuf.join("\n").trim();
          collectingRawSource = false;
          rawSourceBuf = [];
        }
        flushSection();
        const title = m[1].trim();
        const inferredFn = activeCompile?.fnName || lastKnownFn || "(anonymous)";
        activeSection = {
          stage: "code",
          title,
          fnName: inferredFn,
          tier:
            activeCompile?.compiler === "maglev"
              ? "Maglev"
              : activeCompile?.compiler === "turboshaft"
                ? "TurboFan"
                : undefined,
          rawSource: pendingRawSource,
          lines: [line],
        };
        pendingRawSource = undefined;
        rawTraceLines.push(line);
        continue;
      }

      if (collectingRawSource) {
        rawSourceBuf.push(line);
        rawTraceLines.push(line);
        continue;
      }

      // 5. Ignition bytecode header
      if ((m = RE_BYTECODE_HDR.exec(trimmed))) {
        inDeoptBlock = false;
        flushSection();
        const fnName = m[1].trim() || "(top-level)";
        lastKnownFn = fnName;
        activeSection = {
          stage: "bytecode",
          title: "Ignition Bytecode",
          fnName,
          tier: "Ignition",
          lines: [line],
          sawSourcePosTable: false,
        };
        rawTraceLines.push(line);
        continue;
      }

      // 6. Maglev "Graph after <phase>" header
      if ((m = RE_MAGLEV_GRAPH_AFTER.exec(trimmed))) {
        inDeoptBlock = false;
        flushSection();
        const phase = m[1].trim();
        const fnName = activeCompile?.fnName || lastMaglevFn || lastKnownFn || "(anonymous)";
        activeSection = {
          stage: "maglev",
          title: `Graph after ${phase}`,
          fnName,
          tier: "Maglev",
          lines: [line],
        };
        rawTraceLines.push(line);
        continue;
      }

      // 7. Turboshaft / TurboFan / Maglev dashed headers
      if ((m = RE_TURBO_PHASE_5.exec(trimmed))) {
        inDeoptBlock = false;
        const phaseTitle = m[1].trim();
        // Skip "----- Bytecode array -----" inside Maglev dump or route to bytecode
        if (/^Bytecode array$/i.test(phaseTitle)) {
          flushSection();
          activeSection = {
            stage: "bytecode",
            title: "Bytecode array",
            fnName: activeCompile?.fnName || lastKnownFn || "(anonymous)",
            tier: "Ignition",
            lines: [line],
          };
          rawTraceLines.push(line);
          continue;
        }
        flushSection();
        const isMaglev =
          activeCompile?.compiler === "maglev" || /\bmaglev\b/i.test(phaseTitle);
        const stage: IrPhaseSection["stage"] = isMaglev ? "maglev" : "turboshaft";
        const fnName =
          activeCompile?.fnName ||
          (isMaglev ? lastMaglevFn : lastTurboFn) ||
          lastKnownFn ||
          "(anonymous)";
        activeSection = {
          stage,
          title: phaseTitle,
          fnName,
          tier: isMaglev ? "Maglev" : "TurboFan",
          lines: [line],
        };
        rawTraceLines.push(line);
        continue;
      }

      if ((m = RE_TURBO_NAMED.exec(trimmed))) {
        inDeoptBlock = false;
        flushSection();
        const kindWord = m[1].trim();
        const rest = m[2].trim();
        const title = rest ? `${kindWord} ${rest}` : kindWord;
        const isMaglev = /^maglev$/i.test(kindWord);
        const stage: IrPhaseSection["stage"] = isMaglev ? "maglev" : "turboshaft";
        const fnName =
          activeCompile?.fnName ||
          (isMaglev ? lastMaglevFn : lastTurboFn) ||
          lastKnownFn ||
          "(anonymous)";
        activeSection = {
          stage,
          title,
          fnName,
          tier: isMaglev ? "Maglev" : "TurboFan",
          lines: [line],
        };
        rawTraceLines.push(line);
        continue;
      }

      // 8. Single-line V8 timeline events (may occur interleaved with IR dumps)
      const parsedEvt = tryParseTimelineEvent(line, () => nextEventId++, seq);
      if (parsedEvt.event) {
        seq++;
        events.push(parsedEvt.event);
        if (parsedEvt.event.fnName && !parsedEvt.event.fnName.startsWith("(")) {
          lastKnownFn = parsedEvt.event.fnName;
          if (parsedEvt.event.tier === "Maglev") lastMaglevFn = parsedEvt.event.fnName;
          if (parsedEvt.event.tier === "TurboFan") lastTurboFn = parsedEvt.event.fnName;
        }
        if (parsedEvt.event.kind === "deopt") {
          inDeoptBlock = true;
        }
        rawTraceLines.push(line);
        continue;
      }
      if (parsedEvt.isNoise) {
        if (/^\[(?:bailout end\.|deoptimizing\s*\([^)]+\):\s*end)/i.test(trimmed)) {
          inDeoptBlock = false;
        }
        rawTraceLines.push(line);
        continue;
      }

      // 9. Deopt detail lines right after [bailout ... begin]
      if (inDeoptBlock) {
        if (trimmed === "" || RE_DEOPT_DETAIL_LINE.test(line)) {
          rawTraceLines.push(line);
          continue;
        }
        inDeoptBlock = false;
      }

      // 10. Auto-open Maglev graph if inside Begin compiling Maglev and seeing Block b0
      if (!activeSection && activeCompile?.compiler === "maglev" && RE_MAGLEV_BLOCK.test(line)) {
        activeSection = {
          stage: "maglev",
          title: "Maglev Graph",
          fnName: activeCompile.fnName,
          tier: "Maglev",
          lines: [line],
        };
        rawTraceLines.push(line);
        continue;
      }

      // 11. Active section continuation
      if (activeSection) {
        if (activeSection.stage === "bytecode") {
          if (/^Source Position Table\s*\(/.test(trimmed)) {
            activeSection.sawSourcePosTable = true;
            activeSection.lines.push(line);
            rawTraceLines.push(line);
            continue;
          }
          const looksLikeBytecode =
            trimmed === "" ||
            RE_BYTECODE_BODY_LINE.test(line) ||
            /^\s+/.test(line);
          if (looksLikeBytecode) {
            // If we already passed Source Position Table and hit a blank line, check if next line is non-indented user output
            if (activeSection.sawSourcePosTable && trimmed === "") {
              const nextLine = i + 1 < lines.length ? lines[i + 1].replace(/\r$/, "") : "";
              if (nextLine && !/^\s+/.test(nextLine) && !RE_BYTECODE_BODY_LINE.test(nextLine)) {
                flushSection();
                rawTraceLines.push(line);
                continue;
              }
            }
            activeSection.lines.push(line);
            rawTraceLines.push(line);
            continue;
          }
          // Non-bytecode line ends bytecode section; fall through to classify line as user output
          flushSection();
        } else if (activeSection.stage === "code") {
          const optId = /^optimization_id\s*=\s*(\d+)/.exec(trimmed);
          if (optId) activeSection.optimizationId = Number(optId[1]);
          const kindM = /^kind\s*=\s*([A-Z0-9_]+)/.exec(trimmed);
          if (kindM) {
            activeSection.codeKind = kindM[1];
            const t = normalizeTier(kindM[1]);
            if (t) activeSection.tier = t;
          }
          const nameM = /^name\s*=\s*(.+)$/.exec(trimmed);
          if (nameM && nameM[1].trim()) {
            activeSection.fnName = nameM[1].trim();
            lastKnownFn = activeSection.fnName;
          }
          activeSection.lines.push(line);
          rawTraceLines.push(line);
          continue;
        } else {
          // maglev or turboshaft section
          // If inside Begin compiling ... Finished compiling, every line belongs to the graph dump
          if (activeCompile) {
            activeSection.lines.push(line);
            rawTraceLines.push(line);
            continue;
          }
          // Standalone graph (without Begin/Finished wrapper): continue while line looks like IR/blank/indented/block
          const looksLikeIr =
            trimmed === "" ||
            /^\s/.test(line) ||
            RE_MAGLEV_BLOCK.test(line) ||
            RE_TURBOSHAFT_BLOCK.test(line) ||
            RE_TURBOFAN_BLOCK.test(line) ||
            /^[│├└┌┐┘┤┬┴┼─|+\\/\d#:@]/.test(trimmed) ||
            /^(?:predecessors|successors|live|phi|use|v\d+|n\d+|#\d+|b\d+|B\d+)\b/i.test(trimmed);
          if (looksLikeIr) {
            activeSection.lines.push(line);
            rawTraceLines.push(line);
            continue;
          }
          flushSection();
        }
      }

      // 12. Remaining lines inside an open Begin compiling ... Finished compiling block are trace metadata
      if (activeCompile) {
        rawTraceLines.push(line);
        continue;
      }

      // 13. Otherwise this is clean user stdout (or stderr)
      if (!isStderr) {
        userStdoutLines.push(line);
      }
    }

    // Flush any open section at end of stream
    if (collectingRawSource) {
      collectingRawSource = false;
      rawSourceBuf = [];
    }
    flushSection();
    activeCompile = null;
    inDeoptBlock = false;
  };

  processStream(stdout, false);
  processStream(stderr, true);

  // ---------- Group per function ----------
  const fnMap = new Map<string, FunctionPipeline>();

  const ensureFn = (name: string): FunctionPipeline => {
    const key = name || "(anonymous)";
    let entry = fnMap.get(key);
    if (!entry) {
      entry = {
        name: key,
        highestTier: "Ignition",
        tiersSeen: [],
        deoptCount: 0,
        deoptReasons: [],
        events: [],
        bytecode: [],
        maglev: [],
        turboshaft: [],
        code: [],
      };
      fnMap.set(key, entry);
    }
    return entry;
  };

  const recordTier = (fn: FunctionPipeline, tier?: TierName) => {
    if (!tier) return;
    if (!fn.tiersSeen.includes(tier)) {
      fn.tiersSeen.push(tier);
      fn.tiersSeen.sort((a, b) => TIER_RANK[a] - TIER_RANK[b]);
    }
    if (TIER_RANK[tier] > TIER_RANK[fn.highestTier]) {
      fn.highestTier = tier;
    }
  };

  // Track last known tier per function to annotate fromTier on tier-up events
  const lastTierByFn = new Map<string, TierName>();

  for (const evt of events) {
    if (evt.kind === "gc") continue;
    const fn = ensureFn(evt.fnName);
    const prevTier = lastTierByFn.get(fn.name) ?? "Ignition";
    if (
      (evt.kind === "mark" || evt.kind === "compile-start" || evt.kind === "compile-done") &&
      evt.tier &&
      TIER_RANK[evt.tier] > TIER_RANK[prevTier]
    ) {
      evt.fromTier = prevTier;
    }
    if (evt.kind === "compile-done" && evt.tier) {
      lastTierByFn.set(fn.name, evt.tier);
    }
    fn.events.push(evt);
    recordTier(fn, evt.tier);
    if (evt.kind === "deopt") {
      fn.deoptCount++;
      if (evt.reason && !fn.deoptReasons.includes(evt.reason)) {
        fn.deoptReasons.push(evt.reason);
      }
      // After a deopt, execution falls back to Ignition
      lastTierByFn.set(fn.name, "Ignition");
    }
  }

  for (const sec of sections) {
    const fn = ensureFn(sec.fnName);
    if (sec.stage === "bytecode") {
      fn.bytecode.push(sec);
      recordTier(fn, "Ignition");
    } else if (sec.stage === "maglev") {
      fn.maglev.push(sec);
      recordTier(fn, "Maglev");
    } else if (sec.stage === "turboshaft") {
      fn.turboshaft.push(sec);
      recordTier(fn, "TurboFan");
    } else if (sec.stage === "code") {
      fn.code.push(sec);
      recordTier(fn, sec.tier);
    }
  }

  // Sort functions: highest tier first, then deopts, then artifact/event count, keeping named user functions before synthetic ones
  const functions = [...fnMap.values()].sort((a, b) => {
    const aSynth = a.name.startsWith("(") ? 1 : 0;
    const bSynth = b.name.startsWith("(") ? 1 : 0;
    if (aSynth !== bSynth) return aSynth - bSynth;
    const tierDiff = TIER_RANK[b.highestTier] - TIER_RANK[a.highestTier];
    if (tierDiff !== 0) return tierDiff;
    if (b.deoptCount !== a.deoptCount) return b.deoptCount - a.deoptCount;
    const aWeight =
      a.events.length + a.bytecode.length + a.maglev.length + a.turboshaft.length + a.code.length;
    const bWeight =
      b.events.length + b.bytecode.length + b.maglev.length + b.turboshaft.length + b.code.length;
    if (bWeight !== aWeight) return bWeight - aWeight;
    return a.name.localeCompare(b.name);
  });

  const functionsByName: Record<string, FunctionPipeline> = {};
  for (const fn of functions) functionsByName[fn.name] = fn;

  const stageCounts: PipelineStageCounts = {
    timeline: events.length,
    bytecode: sections.filter((s) => s.stage === "bytecode").length,
    maglev: sections.filter((s) => s.stage === "maglev").length,
    turboshaft: sections.filter((s) => s.stage === "turboshaft").length,
    code: sections.filter((s) => s.stage === "code").length,
    rawLines: rawTraceLines.length,
  };

  // Trim leading/trailing empty lines from userStdout while keeping internal spacing
  let startIdx = 0;
  let endIdx = userStdoutLines.length;
  while (startIdx < endIdx && userStdoutLines[startIdx].trim() === "") startIdx++;
  while (endIdx > startIdx && userStdoutLines[endIdx - 1].trim() === "") endIdx--;
  const userStdout = userStdoutLines.slice(startIdx, endIdx).join("\n");

  const rawTrace = rawTraceLines.join("\n").trim();
  const combinedRaw = [stdout.trim(), stderr.trim()].filter(Boolean).join("\n\n");
  const hasTraceData =
    events.length > 0 ||
    sections.length > 0 ||
    rawTraceLines.length > 0;

  return {
    events,
    functions,
    functionsByName,
    stageCounts,
    userStdout,
    rawTrace,
    combinedRaw,
    hasTraceData,
  };
}
