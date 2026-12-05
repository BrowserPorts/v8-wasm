// The "V8 Internals" inspector. Renders the parsed real output of one V8->wasm
// run: Ignition bytecode disassembly, the source<->bytecode mapping, the
// bytecode->wasm-interpreter-handler pipeline, and the hidden-class (Map)
// transition graph. Phase-2 seams (per-bytecode execution trace, feedback
// vectors) are surfaced as explicit "needs trace build" placeholders naming the
// exact flags, never fabricated.
import { createSignal, createMemo, createEffect, createResource, For, Show, Index, type JSX } from "solid-js";
import { icon } from "../icons";
import { fmtBytes, fmtMs } from "../lib/format";
import type { InternalsModel } from "../v8/internals";
import { functionLabel, instructionsForLine } from "../v8/internals";
import type { BcFunction, OperandToken } from "../v8/bytecode";
import { resolveHandler } from "../v8/handlers";
import { fetchWasmFn, type WasmFnDisasm } from "../v8/disasm";
import { hiddenClassChains, propertyTransitions, type MapNode } from "../v8/maps";
import { StaticBytecodeTrace, IGNITION_TRACE_REQUIREMENTS, FEEDBACK_VECTOR_REQUIREMENTS } from "../v8/trace";

type SubView = "bytecode" | "heap" | "stepper" | "raw";

const hex2 = (b: number) => b.toString(16).padStart(2, "0");

function OperandBits(p: { tokens: OperandToken[] }): JSX.Element {
  return (
    <Index each={p.tokens}>
      {(tok) => <span class={"bc-op bc-" + tok().kind}>{tok().text}</span>}
    </Index>
  );
}

export function Internals(props: { model: InternalsModel }): JSX.Element {
  const m = () => props.model;
  const funcs = () => m().bytecode.functions;

  const [sub, setSub] = createSignal<SubView>("bytecode");
  const [fnIndex, setFnIndex] = createSignal(pickInitialFn(props.model));
  const [selInstr, setSelInstr] = createSignal<number | null>(null);
  const [selLine, setSelLine] = createSignal<number | null>(null);

  const fn = (): BcFunction | undefined => funcs()[fnIndex()];

  // Instruction indices highlighted because the selected source line maps to them.
  const lineHighlights = createMemo<Set<number>>(() => {
    const f = fn();
    const ln = selLine();
    if (!f || ln == null) return new Set();
    return new Set(instructionsForLine(f, m().lineMap, ln));
  });

  const sourceLines = createMemo(() => m().source.split("\n"));

  // Reactive pipeline detail for the selected instruction.
  const pipeInfo = createMemo(() => {
    const f = fn();
    const i = selInstr();
    if (!f || i == null) return null;
    const ins = f.instructions[i];
    const handler = m().handlers ? resolveHandler(ins.mnemonic, m().handlers!) : null;
    const srcLine = ins.sourcePos ? m().lineMap.lineForOffset(ins.sourcePos.offset) : null;
    const srcText = srcLine != null ? sourceLines()[srcLine - 1] : null;
    return { ins, handler, srcLine, srcText };
  });

  // Lazy per-selection disassembly of the selected bytecode's wasm handler body
  // (real bytes of gen/v8/embedded.wasm decoded server-side).
  const [handlerWasm] = createResource(
    () => {
      const info = pipeInfo();
      const build = m().handlers?.build;
      return info?.handler && build ? `${build} ${info.handler.index}` : null;
    },
    (key: string) => {
      const sep = key.lastIndexOf(" ");
      return fetchWasmFn(key.slice(0, sep), Number(key.slice(sep + 1)));
    },
  );
  const handlerWasmOk = (): WasmFnDisasm | null => {
    const r = handlerWasm();
    return r && r.ok ? r.dis : null;
  };
  const handlerWasmErr = (): string | null => {
    const r = handlerWasm();
    return r && !r.ok ? r.error : null;
  };

  // Opcode histogram across the whole run.
  const opcodeHistogram = createMemo(() => {
    const counts = new Map<string, number>();
    for (const f of funcs()) for (const ins of f.instructions) counts.set(ins.mnemonic, (counts.get(ins.mnemonic) || 0) + 1);
    return [...counts.entries()].sort((a, b) => b[1] - a[1]);
  });

  const selectInstr = (i: number) => {
    setSelInstr(i);
    const f = fn();
    const ins = f?.instructions[i];
    if (ins?.sourcePos) setSelLine(m().lineMap.lineForOffset(ins.sourcePos.offset));
  };

  const jumpToOffset = (off: number) => {
    const f = fn();
    if (!f) return;
    const i = f.instructions.findIndex((x) => x.offset === off);
    if (i >= 0) selectInstr(i);
  };

  // ---- header / summary ----
  const Summary = () => (
    <div class="bc-summary">
      <span class="chip is-ok">{icon("check", 12)} RESULT {m().run.output || "—"}</span>
      <span class="chip is-neutral">{icon("clock", 12)} {fmtMs(m().run.execMs)} exec, {fmtMs(m().run.instMs)} boot</span>
      <span class="chip is-neutral">{icon("layers", 12)} {funcs().length} fns, {totalInstr(funcs())} bytecodes</span>
      <span class="chip is-neutral">{icon("memory", 12)} {m().maps.transitions.length} map events</span>
      <Show when={m().handlers}>
        <span class="chip">{icon("boxes", 12)} {m().handlers!.handlerCount} wasm handlers, {m().handlers!.embeddedSize ? fmtBytes(m().handlers!.embeddedSize!) : "?"} embedded.wasm</span>
      </Show>
      <Show when={!m().hasSourcePositions}>
        <span class="chip is-warn">{icon("warn", 12)} No source positions, mapping at function granularity</span>
      </Show>
    </div>
  );

  const SubTabs = () => (
    <div class="bc-subtabs-bar">
      <div class="seg sm" role="tablist" aria-label="Internals view">
        <For
          each={
            [
              ["bytecode", "Bytecode + Pipeline", "cpu"],
              ["heap", "Heap / Hidden Classes", "memory"],
              ["stepper", "Stepper", "play"],
              ["raw", "Raw evidence", "info"],
            ] as [SubView, string, string][]
          }
        >
          {([id, label, ic]) => (
            <button
              type="button"
              role="tab"
              aria-selected={sub() === id}
              class={sub() === id ? "is-active" : ""}
              onClick={() => setSub(id)}
            >
              {icon(ic, 13)}
              <span>{label}</span>
            </button>
          )}
        </For>
      </div>
    </div>
  );

  // ---- function selector ----
  const FnList = () => (
    <div class="bc-fnlist">
      <Index each={funcs()}>
        {(f, i) => (
          <button
            type="button"
            class={"bc-fnrow" + (i === fnIndex() ? " active" : "")}
            onClick={() => {
              setFnIndex(i);
              setSelInstr(null);
              setSelLine(null);
            }}
          >
            <span class="bc-fnname">{functionLabel(f(), i)}</span>
            <span class="bc-fnmeta">
              {f().instructions.length} bc, {f().parameterCount - 1 >= 0 ? f().parameterCount - 1 : 0} params, {f().registerCount} reg
            </span>
          </button>
        )}
      </Index>
    </div>
  );

  // ---- source pane (source <-> bytecode) ----
  const SourcePane = () => (
    <div class="bc-source group">
      <div class="bc-pane-head">
        <span>source</span>
        <Show when={m().hasSourcePositions} fallback={<span class="bc-hint">no positions in dump</span>}>
          <span class="bc-hint">click a line to highlight its bytecodes</span>
        </Show>
      </div>
      <div class="bc-source-body">
        <Index each={sourceLines()}>
          {(text, i) => {
            const line = i + 1;
            const has = () => {
              const f = fn();
              return f != null && instructionsForLine(f, m().lineMap, line).length > 0;
            };
            return (
              <div
                class={"bc-srcline" + (selLine() === line ? " sel" : "") + (has() ? " mapped" : "")}
                onClick={() => has() && setSelLine(selLine() === line ? null : line)}
              >
                <span class="bc-ln">{line}</span>
                <span class="bc-srctext">{text() || " "}</span>
              </div>
            );
          }}
        </Index>
      </div>
    </div>
  );

  // ---- disassembly ----
  const Disasm = () => (
    <Show when={fn()} fallback={<div class="muted">No function</div>}>
      {(f) => (
        <div class="bc-disasm group">
          <div class="bc-pane-head">
            <span class="bc-sig">
              {functionLabel(f(), fnIndex())}
              <span class="bc-sig-dim">
                {" "}
                ({f().parameterCount} args incl. receiver, {f().registerCount} registers, frame {f().frameSize}b, {f().bytecodeLength} bytes)
              </span>
            </span>
          </div>
          <div class="bc-disasm-body">
            <Index each={f().instructions}>
              {(insAcc, i) => {
                const ins = insAcc();
                const active = () => selInstr() === i;
                const hl = () => lineHighlights().has(i);
                return (
                  <div class={"bc-irow" + (active() ? " sel" : "") + (hl() ? " linehl" : "")} onClick={() => selectInstr(i)}>
                    <span class="bc-off">{ins.offset}</span>
                    <span class="bc-srcpos">{ins.ownSourcePos && ins.sourcePos ? `${ins.sourcePos.offset}${ins.sourcePos.kind}>` : ""}</span>
                    <span class="bc-hex">{ins.bytes.map(hex2).join(" ")}</span>
                    <span class="bc-mn">{ins.mnemonic}</span>
                    <span class="bc-ops">
                      <OperandBits tokens={ins.tokens} />
                      <Show when={ins.jumpTargetOffset != null}>
                        <button
                          type="button"
                          class="bc-jump"
                          title="Jump to target"
                          onClick={(e) => {
                            e.stopPropagation();
                            jumpToOffset(ins.jumpTargetOffset!);
                          }}
                        >
                          →@{ins.jumpTargetOffset}
                        </button>
                      </Show>
                    </span>
                  </div>
                );
              }}
            </Index>
          </div>
        </div>
      )}
    </Show>
  );

  // ---- pipeline card (JS -> bytecode -> wasm handler + JIT note) ----
  const Pipeline = () => (
    <Show
      when={pipeInfo()}
      fallback={
        <div class="bc-pipeline empty group">
          {icon("info", 14)}
          <span>Select a bytecode to trace its pipeline: JS source → Ignition bytecode → wasm interpreter handler</span>
        </div>
      }
    >
      {(info) => (
        <div class="bc-pipeline group">
          <div class="bc-pipe-title">
            {icon("layers", 13)}
            <span>Pipeline, offset @{info().ins.offset}</span>
          </div>
          <div class="bc-pipe-flow">
            <div class="bc-stage">
              <div class="bc-stage-h">JS source{info().srcLine != null ? `, line ${info().srcLine}` : ""}</div>
              <div class="bc-stage-b mono">
                {info().srcText != null ? info().srcText!.trim() : m().hasSourcePositions ? "(no position)" : "positions off"}
              </div>
            </div>
            <div class="bc-arrow">{icon("chevron", 15)}</div>
            <div class="bc-stage">
              <div class="bc-stage-h">Ignition bytecode</div>
              <div class="bc-stage-b mono">
                <span class="bc-mn">{info().ins.mnemonic}</span> <OperandBits tokens={info().ins.tokens} />
              </div>
              <div class="bc-stage-sub">
                opcode 0x{hex2(info().ins.bytes[0])}, {info().ins.bytes.length} bytes
              </div>
            </div>
            <div class="bc-arrow">{icon("chevron", 15)}</div>
            <div class="bc-stage">
              <div class="bc-stage-h">wasm interpreter handler</div>
              <Show
                when={info().handler}
                fallback={
                  <div class="bc-stage-b mono muted">
                    {m().handlers ? "No direct handler (macro or synthetic bytecode)" : "Handler index unavailable"}
                  </div>
                }
              >
                <div class="bc-stage-b mono">
                  <span class="bc-hn">{info().handler!.handler}</span>
                </div>
                <div class="bc-stage-sub">
                  gen/v8/embedded.wasm, fn #{info().handler!.index}
                </div>
              </Show>
            </div>
          </div>
          <Show when={info().handler}>
            <div class="bc-wat">
              <div class="bc-wat-head">
                {icon("cpu", 13)}
                <span>
                  Handler wasm, the instructions that <i>interpret</i> <span class="bc-mn">{info().ins.mnemonic}</span>
                </span>
                <Show when={handlerWasmOk()}>
                  <span class="bc-wat-meta">
                    {handlerWasmOk()!.signature}, {handlerWasmOk()!.instructionCount}
                    {handlerWasmOk()!.truncated ? "+" : ""} instructions, {handlerWasmOk()!.bodyBytes} body bytes @ 0x
                    {handlerWasmOk()!.bodyStart.toString(16)}
                  </span>
                </Show>
              </div>
              <Show
                when={!handlerWasm.loading}
                fallback={
                  <div class="bc-wat-state">
                    <span class="spin" aria-hidden="true" />
                    <span>
                      Disassembling <span class="bc-hn">{info().handler!.handler}</span> (fn #{info().handler!.index})
                    </span>
                  </div>
                }
              >
                <Show
                  when={handlerWasmOk()}
                  fallback={
                    <div class="bc-wat-state err">
                      {icon("warn", 13)}
                      <span class="tone-warn">Disassembly unavailable: {handlerWasmErr() ?? "unknown error"}</span>
                    </div>
                  }
                >
                  {(d) => (
                    <>
                      <Show when={d().locals.length}>
                        <div class="bc-wat-locals">locals: {d().locals.map((l) => `${l.count}×${l.type}`).join(", ")}</div>
                      </Show>
                      <div class="bc-wat-body">
                        <Index each={d().instructions}>
                          {(w) => (
                            <div class="bc-watrow">
                              <span class="bc-off">{w().offset.toString(16)}</span>
                              <span class="bc-wat-ins" style={{ "padding-left": w().depth * 12 + "px" }}>
                                <span class="bc-wat-mn">{w().mnemonic}</span>
                                <Show when={w().operands}>
                                  <span class="bc-wat-args"> {w().operands}</span>
                                </Show>
                              </span>
                            </div>
                          )}
                        </Index>
                        <Show when={d().truncated}>
                          <div class="bc-wat-trunc tone-warn">
                            Truncated after {d().instructions.length} instructions, body continues to 0x{d().bodyEnd.toString(16)} in embedded.wasm
                          </div>
                        </Show>
                      </div>
                      <div class="bc-wat-src">
                        Decoded on demand from the real bytes of gen/v8/embedded.wasm ({d().decoder}), offsets are absolute file offsets cross-checkable with wasm-objdump -d
                      </div>
                    </>
                  )}
                </Show>
              </Show>
            </div>
          </Show>
          <div class="bc-jit-note">
            {icon("info", 13)}
            <div class="c g4">
              <div>
                <b>Today (Tier 0, jitless):</b> the engine <i>tail-dispatches</i> this bytecode to the wasm handler above and interprets it with no native code
              </div>
              <div>
                The wasm shown is that <i>pre-built handler's</i> body, identical for every program, and is <b>not</b> a translation of your bytecode
              </div>
              <div>
                <b>Planned:</b> a future JIT mode compiles this bytecode region to a fresh WebAssembly function while the interpreter stays the fallback
              </div>
            </div>
          </div>
        </div>
      )}
    </Show>
  );

  // ---- heap / hidden classes ----
  const Heap = () => {
    const chains = createMemo(() => hiddenClassChains(m().maps));
    const props2 = createMemo(() => propertyTransitions(m().maps));
    const [selMap, setSelMap] = createSignal<string | null>(null);
    const node = (): MapNode | undefined => (selMap() ? m().maps.nodes.get(selMap()!) : undefined);
    return (
      <div class="bc-heap">
        <div class="bc-heap-note">
          {icon("info", 13)}
          <div class="c g4">
            <div>
              Each <b>Map</b> is a hidden class, and a <code>Transition</code> edge marks when an object gained a property
            </div>
            <div>
              A future JIT mode represents each Map as a <b>WasmGC struct type</b> (one <code>struct.get</code> per field), while today it is a linear-memory descriptor array
            </div>
          </div>
        </div>
        <Show
          when={chains().length}
          fallback={
            <div class="muted c g4">
              <span>No JS_OBJECT hidden-class transitions were recorded for this run</span>
              <span>
                Try creating objects with named properties such as <code>{"function P(x){this.x=x} new P(1)"}</code>
              </span>
            </div>
          }
        >
          <div class="bc-chains">
            <For each={chains()}>
              {(c) => (
                <div class="bc-chain group">
                  <div class="bc-chain-h">
                    {c.ctor} <span class="bc-sig-dim">{c.instanceType}</span>
                  </div>
                  <div class="bc-chain-flow">
                    <span class="bc-shape">{"{}"}</span>
                    <For each={c.steps}>
                      {(s) => (
                        <>
                          <span class="bc-arrow-s" title={`Added at line ${s.line}:${s.column}`}>
                            +{s.name}→
                          </span>
                          <button type="button" class="bc-shape sel-able" title={fullShape(c.steps, s)} onClick={() => setSelMap(s.to)}>
                            {shapeLabel(c.steps, s)}
                          </button>
                        </>
                      )}
                    </For>
                  </div>
                </div>
              )}
            </For>
          </div>
        </Show>

        <Show when={node()?.details}>
          <div class="bc-mapdetail group">
            <div class="bc-pane-head">Map {node()!.address}</div>
            <div class="bc-kvs">
              <Kv k="instance type" v={node()!.details!.instanceType || "?"} />
              <Kv k="instance size" v={node()!.details!.instanceSize != null ? node()!.details!.instanceSize + " b" : "?"} />
              <Kv k="in-object props" v={String(node()!.details!.inobjectProperties ?? "?")} />
              <Kv k="own descriptors" v={String(node()!.details!.ownDescriptors ?? "?")} />
              <Kv k="elements kind" v={node()!.details!.elementsKind || "?"} />
              <Kv k="constructor" v={node()!.details!.constructor || "?"} />
              <Kv k="back pointer" v={node()!.details!.backPointer || "—"} />
            </div>
          </div>
        </Show>

        <details class="bc-transitions">
          <summary>{props2().length} property transitions (raw)</summary>
          <div class="bc-tlist">
            <For each={props2()}>
              {(t) => (
                <div class="bc-trow">
                  <span class="bc-op bc-string">+{t.name}</span>
                  <span class="bc-op bc-register">
                    {t.from}→{t.to}
                  </span>
                  <span class="bc-op bc-immediate">
                    @{t.line}:{t.column}
                  </span>
                  <span class="bc-op bc-intrinsic">{t.reason || t.type}</span>
                </div>
              )}
            </For>
          </div>
        </details>
      </div>
    );
  };

  // ---- stepper (static replay; Phase-2 seam for real trace) ----
  const Stepper = () => {
    const trace = createMemo(() => {
      const f = fn();
      return f ? new StaticBytecodeTrace(f) : null;
    });
    const steps = createMemo(() => trace()?.steps() ?? []);
    const [pc, setPc] = createSignal(0);
    createEffect(() => {
      fnIndex();
      setPc(0);
    });
    const cur = () => steps()[pc()];
    const last = () => Math.max(0, steps().length - 1);
    return (
      <Show when={fn()} fallback={<div class="muted">No function</div>}>
        {(f) => (
          <div class="bc-stepper">
            <div class="bc-step-ctrls">
              <button type="button" class="btn sm sq ghost" onClick={() => setPc(0)} title="Reset">
                {icon("rerun", 14)}
              </button>
              <button type="button" class="btn sm ghost" disabled={pc() <= 0} onClick={() => setPc(Math.max(0, pc() - 1))}>
                {icon("caret-left", 13)}
                <span>Step</span>
              </button>
              <button type="button" class="btn sm ghost" disabled={pc() >= last()} onClick={() => setPc(Math.min(last(), pc() + 1))}>
                <span>Step</span>
                {icon("chevron", 13)}
              </button>
              <span class="bc-step-pos">
                step {pc() + 1} / {steps().length}, PC @{cur()?.instruction.offset}
              </span>
            </div>
            <div class="bc-step-note">
              {icon("warn", 13)}
              <div class="c g2">
                <span class="tone-warn">{trace()?.label}</span>
                <span class="xs dim">
                  Live accumulator and register file need a <b>--trace-ignition</b> build (see below)
                </span>
              </div>
            </div>
            <div class="bc-disasm-body bc-step-body group">
              <Index each={f().instructions}>
                {(insAcc, i) => {
                  const ins = insAcc();
                  return (
                    <div class={"bc-irow" + (pc() === i ? " sel pc" : "")} onClick={() => setPc(i)}>
                      <span class="bc-off">
                        {pc() === i ? "▶" : ""}
                        {ins.offset}
                      </span>
                      <span class="bc-hex">{ins.bytes.map(hex2).join(" ")}</span>
                      <span class="bc-mn">{ins.mnemonic}</span>
                      <span class="bc-ops">
                        <OperandBits tokens={ins.tokens} />
                      </span>
                    </div>
                  );
                }}
              </Index>
            </div>
            <Phase2 />
          </div>
        )}
      </Show>
    );
  };

  const Phase2 = () => (
    <div class="bc-phase2">
      <div class="bc-phase2-h">
        {icon("info", 13)}
        <span>Phase 2, needs a trace build (not on this jitless binary)</span>
      </div>
      <div class="bc-p2row">
        <b>Step-through execution state</b> (accumulator + register file per bytecode): flags <code>{IGNITION_TRACE_REQUIREMENTS.flags.join(" ")}</code>, build{" "}
        <code>{IGNITION_TRACE_REQUIREMENTS.buildFlag}</code>
      </div>
      <div class="bc-p2row">
        <b>Feedback vectors / IC state</b> per call site: flags <code>{FEEDBACK_VECTOR_REQUIREMENTS.flags.join(" ")}</code>, build{" "}
        <code>{FEEDBACK_VECTOR_REQUIREMENTS.buildFlag}</code>
      </div>
      <div class="bc-p2row">
        The <code>TraceProvider</code> seam (src/v8/trace.ts) replays static bytecode today and accepts a real Ignition recording unchanged when that build exists
      </div>
    </div>
  );

  const Raw = () => (
    <div class="bc-raw">
      <div class="bc-raw-note">
        {icon("info", 13)}
        <span>Unmodified engine output this inspector parses, the source of every value above</span>
      </div>
      <details open>
        <summary>Opcode histogram ({opcodeHistogram().length} distinct)</summary>
        <div class="bc-hist">
          <For each={opcodeHistogram()}>
            {([mn, n]) => (
              <div class="bc-histrow">
                <span class="bc-mn">{mn}</span>
                <span class="bc-histbar" style={{ width: Math.max(2, (n / opcodeHistogram()[0][1]) * 160) + "px" }} />
                <span class="bc-histn">{n}</span>
              </div>
            )}
          </For>
        </div>
      </details>
      <details>
        <summary>--print-bytecode stdout ({m().run.stdout.length.toLocaleString()} chars)</summary>
        <pre class="io-pre bc-rawpre">{m().run.stdout}</pre>
      </details>
      <details>
        <summary>--log-maps logfile ({m().run.logFile.length.toLocaleString()} chars)</summary>
        <pre class="io-pre bc-rawpre">{m().run.logFile || "(empty, no map log produced)"}</pre>
      </details>
      <Show when={m().run.stderr.trim()}>
        <details>
          <summary>stderr</summary>
          <pre class="io-pre err bc-rawpre">{m().run.stderr}</pre>
        </details>
      </Show>
    </div>
  );

  return (
    <div class="internals">
      <Summary />
      <SubTabs />
      <Show
        when={m().ok}
        fallback={
          <div class="error-box">
            <div class="error-head">
              {icon("alert", 15)}
              <span>No bytecode produced</span>
            </div>
            <pre class="error-stack">{m().error}</pre>
          </div>
        }
      >
        <Show when={sub() === "bytecode"}>
          <div class="bc-main">
            <FnList />
            <div class="bc-cols">
              <Show when={m().hasSourcePositions}>
                <SourcePane />
              </Show>
              <Disasm />
            </div>
          </div>
          <Pipeline />
        </Show>
        <Show when={sub() === "heap"}>
          <Heap />
        </Show>
        <Show when={sub() === "stepper"}>
          <div class="bc-main">
            <FnList />
            <Stepper />
          </div>
        </Show>
        <Show when={sub() === "raw"}>
          <Raw />
        </Show>
      </Show>
    </div>
  );
}

const Kv = (p: { k: string; v: string }): JSX.Element => (
  <div class="kv">
    <span class="kv-k">{p.k}</span>
    <span class="kv-v">{p.v}</span>
  </div>
);

function totalInstr(fns: BcFunction[]): number {
  return fns.reduce((a, f) => a + f.instructions.length, 0);
}

// Prefer the user's top-level / named function over the Intl-polyfill closures V8
// compiles first; pick the last named function if any, else the last function.
function pickInitialFn(model: InternalsModel): number {
  const fns = model.bytecode.functions;
  if (!fns.length) return 0;
  for (let i = fns.length - 1; i >= 0; i--) if (fns[i].name) return i;
  return fns.length - 1;
}

function shapeNames(steps: { name: string }[], upTo: { name: string }): string[] {
  const names: string[] = [];
  for (const s of steps) {
    names.push(s.name);
    if (s === upTo) break;
  }
  return names;
}

function fullShape(steps: { name: string }[], upTo: { name: string }): string {
  return "{" + shapeNames(steps, upTo).join(", ") + "}";
}

// Compact shape label: collapse the middle when a shape has many fields so the
// newly-added property (the tail) stays visible; full shape is on the tooltip.
function shapeLabel(steps: { name: string }[], upTo: { name: string }): string {
  const names = shapeNames(steps, upTo);
  if (names.length <= 4) return "{" + names.join(",") + "}";
  return `{${names[0]}, +${names.length - 3}, ${names.slice(-2).join(",")}}`;
}
