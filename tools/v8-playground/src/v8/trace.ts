// Execution-trace seam for the bytecode stepper.
//
// Today V8's per-bytecode execution trace (`--trace-ignition`, which would give
// the accumulator + register-file state after each dispatch) and the feedback
// vectors (`--print-feedback-vectors`) are NOT compiled into this jitless build
// (both flags are rejected — they need a `v8_enable_trace_ignition` +
// object-print trace build). So the stepper can only replay the STATIC bytecode:
// it walks the instruction stream in offset order and follows jumps structurally,
// but cannot show live accumulator/register values.
//
// This `TraceProvider` interface is the seam that lets a real recorded trace slot
// in later without touching the stepper UI: `StaticBytecodeTrace` implements it
// from the parsed `--print-bytecode` dump now; an `IgnitionTrace` implementation
// (Phase 2) will implement the same interface from a real `--trace-ignition`
// recording, adding the register/accumulator snapshots per step.

import type { BcFunction, BcInstruction } from "./bytecode";

export interface RegisterFile {
  /** accumulator value, when a real trace provides it. */
  accumulator?: string;
  /** register (r0..) / argument (a0..) values, when a real trace provides it. */
  registers?: Record<string, string>;
}

export interface TraceStep {
  /** Index into the function's instruction array. */
  instructionIndex: number;
  instruction: BcInstruction;
  /** Live machine state after this step — only present with a real trace. */
  state?: RegisterFile;
}

export interface TraceProvider {
  readonly kind: "static" | "ignition";
  /** Human label describing the fidelity of this trace. */
  readonly label: string;
  /** Whether live accumulator/register state is available. */
  readonly hasState: boolean;
  steps(): TraceStep[];
}

/**
 * Structural replay of a single function's static bytecode: one step per
 * instruction in program (offset) order. No live values — this is the honest
 * "what the interpreter will run" view until a real Ignition trace exists.
 */
export class StaticBytecodeTrace implements TraceProvider {
  readonly kind = "static" as const;
  readonly label = "static bytecode (no live state — needs --trace-ignition build)";
  readonly hasState = false;

  constructor(private readonly fn: BcFunction) {}

  steps(): TraceStep[] {
    return this.fn.instructions.map((instruction, instructionIndex) => ({ instructionIndex, instruction }));
  }
}

/** Exact build flags a real per-bytecode execution trace (Phase 2) requires. */
export const IGNITION_TRACE_REQUIREMENTS = {
  flags: ["--trace-ignition", "--trace-ignition-scopes"],
  buildFlag: "v8_enable_trace_ignition = true",
  note: "Per-bytecode dispatch trace with accumulator + register file after each step.",
} as const;

export const FEEDBACK_VECTOR_REQUIREMENTS = {
  flags: ["--print-feedback-vectors"],
  buildFlag: "object-print (v8_enable_object_print = true)",
  note: "Inline-cache / feedback state per call site.",
} as const;
