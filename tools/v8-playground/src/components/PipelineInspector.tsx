import { createSignal, createMemo, createEffect, For, Show, Switch, Match, type JSX } from "solid-js";
import { icon } from "../icons";
import { Tip } from "./Tooltip";
import { Spinner } from "./Spinner";
import { fmtMs } from "../lib/format";
import {
  PIPELINE_PRESETS,
  type PipelinePresetId,
  type PipelineStageId,
  type ParsedV8Pipeline,
  type FunctionPipeline,
  type TimelineEvent,
  type IrPhaseSection,
  type IrBlock,
  type TierName,
} from "../lib/v8PipelineParser";

export interface PipelineRunMeta {
  execMs: number;
  instMs: number;
  exitCode: number;
  ok: boolean;
  timedOut?: boolean;
  output: string;
  stderr: string;
}

export interface PipelineInspectorProps {
  preset: PipelinePresetId;
  onPresetChange: (preset: PipelinePresetId) => void;
  traceGc: boolean;
  onTraceGcChange: (enabled: boolean) => void;
  activeFlags: string;
  engine: string;
  hasBuild: boolean;
  buildId?: string;
  running: boolean;
  runMeta: PipelineRunMeta | null;
  parsed: ParsedV8Pipeline | null;
  onRunPipeline: () => void;
  onLoadSample: () => void;
  onOpenBuildTab: () => void;
}

type TimelineFilter = "all" | "tier" | "deopt" | "gc";

const STAGES: { id: PipelineStageId; label: string; icon: string }[] = [
  { id: "timeline", label: "Timeline", icon: "lightning" },
  { id: "bytecode", label: "Bytecode", icon: "cpu" },
  { id: "maglev", label: "Maglev IR", icon: "graph" },
  { id: "turboshaft", label: "Turboshaft IR", icon: "layers" },
  { id: "code", label: "Emitted Code", icon: "code" },
  { id: "raw", label: "Raw Trace", icon: "terminal" },
];

function tierClass(tier?: TierName): string {
  switch (tier) {
    case "TurboFan":
      return "tier-turbofan";
    case "Maglev":
      return "tier-maglev";
    case "Sparkplug":
      return "tier-sparkplug";
    default:
      return "tier-ignition";
  }
}

function eventTone(evt: TimelineEvent): string {
  if (evt.kind === "deopt" || evt.kind === "compile-abort") return "tone-deopt";
  if (evt.kind === "gc") return "tone-gc";
  if (evt.tier === "TurboFan") return "tone-turbofan";
  if (evt.tier === "Maglev") return "tone-maglev";
  if (evt.tier === "Sparkplug") return "tone-sparkplug";
  return "tone-ignition";
}

function eventVerb(evt: TimelineEvent): string {
  switch (evt.kind) {
    case "mark":
      return "Marked for optimization";
    case "compile-start":
      return "Compiling";
    case "compile-done":
      return "Compiled";
    case "compile-abort":
      return "Aborted optimization";
    case "cache-hit":
      return "Optimized cache hit";
    case "deopt":
      return "Deoptimized";
    case "gc":
      return evt.gcKind || "GC";
  }
}

function formatMsVal(ms: number): string {
  if (ms < 0.01) return "<0.01 ms";
  if (ms < 10) return `${ms.toFixed(2)} ms`;
  return `${ms.toFixed(1)} ms`;
}

function highlightSearch(line: string, query: string): JSX.Element {
  if (!query) return line;
  const lowerLine = line.toLowerCase();
  const lowerQ = query.toLowerCase();
  const parts: JSX.Element[] = [];
  let cursor = 0;
  let idx = lowerLine.indexOf(lowerQ, cursor);
  while (idx !== -1) {
    if (idx > cursor) parts.push(line.slice(cursor, idx));
    parts.push(<mark class="pipe-mark">{line.slice(idx, idx + query.length)}</mark>);
    cursor = idx + query.length;
    idx = lowerLine.indexOf(lowerQ, cursor);
  }
  if (cursor < line.length) parts.push(line.slice(cursor));
  return <>{parts}</>;
}

function classifyIrLine(line: string): string {
  const t = line.trim();
  if (!t) return "";
  if (/\b(?:Deoptimize|Deopt|Bailout|CheckMaps|CheckSmi|CheckNumber|SoftDeopt|EagerDeopt)\b/i.test(t)) {
    return "ir-deopt";
  }
  if (/^\s*(?:0x[0-9a-f]+\s+@|v\d+\s*:|n\d+\s*:|#\d+:|\d+:)/.test(line)) {
    return "ir-node";
  }
  if (/^\s*(?:return|jmp|branch|goto|jump|call|tailcall|ret)\b/i.test(t)) {
    return "ir-ctrl";
  }
  return "";
}

export function PipelineInspector(props: PipelineInspectorProps): JSX.Element {
  const [stage, setStage] = createSignal<PipelineStageId>("timeline");
  const [selectedFn, setSelectedFn] = createSignal<string>("__all__");
  const [phaseIdx, setPhaseIdx] = createSignal<number>(0);
  const [timelineFilter, setTimelineFilter] = createSignal<TimelineFilter>("all");
  const [search, setSearch] = createSignal("");
  const [filterOnlyMatches, setFilterOnlyMatches] = createSignal(false);
  const [collapsedBlocks, setCollapsedBlocks] = createSignal<Set<number>>(new Set());
  const [rawMode, setRawMode] = createSignal<"trace" | "full">("trace");
  const [copiedKey, setCopiedKey] = createSignal<string | null>(null);

  const parsed = () => props.parsed;
  const functions = () => parsed()?.functions ?? [];

  // Reset phase & collapsed blocks when parsed result, stage, or function changes
  createEffect(() => {
    parsed();
    setSelectedFn((prev) => {
      if (prev === "__all__") return "__all__";
      const exists = functions().some((f) => f.name === prev);
      return exists ? prev : "__all__";
    });
  });

  createEffect(() => {
    stage();
    selectedFn();
    setPhaseIdx(0);
    setCollapsedBlocks(new Set<number>());
  });

  createEffect(() => {
    phaseIdx();
    setCollapsedBlocks(new Set<number>());
  });

  const stageCount = (id: PipelineStageId): number => {
    const p = parsed();
    if (!p) return 0;
    const fn = selectedFn();
    if (fn !== "__all__") {
      const f = p.functionsByName[fn];
      if (!f) return 0;
      if (id === "timeline") return f.events.length;
      if (id === "bytecode") return f.bytecode.length;
      if (id === "maglev") return f.maglev.length;
      if (id === "turboshaft") return f.turboshaft.length;
      if (id === "code") return f.code.length;
      return p.stageCounts.rawLines;
    }
    if (id === "timeline") return p.stageCounts.timeline;
    if (id === "bytecode") return p.stageCounts.bytecode;
    if (id === "maglev") return p.stageCounts.maglev;
    if (id === "turboshaft") return p.stageCounts.turboshaft;
    if (id === "code") return p.stageCounts.code;
    return p.stageCounts.rawLines;
  };

  // Sections for the currently selected IR / Bytecode / Code stage
  const stageSections = createMemo<IrPhaseSection[]>(() => {
    const p = parsed();
    const st = stage();
    if (!p || st === "timeline" || st === "raw") return [];
    const fn = selectedFn();
    const list: IrPhaseSection[] = [];
    const sourceFns: FunctionPipeline[] =
      fn === "__all__" ? p.functions : p.functionsByName[fn] ? [p.functionsByName[fn]] : [];
    for (const f of sourceFns) {
      if (st === "bytecode") list.push(...f.bytecode);
      else if (st === "maglev") list.push(...f.maglev);
      else if (st === "turboshaft") list.push(...f.turboshaft);
      else if (st === "code") list.push(...f.code);
    }
    return list;
  });

  const activeSection = createMemo<IrPhaseSection | null>(() => {
    const list = stageSections();
    if (!list.length) return null;
    const idx = Math.min(phaseIdx(), list.length - 1);
    return list[idx] ?? null;
  });

  // Filtered timeline events
  const filteredEvents = createMemo<TimelineEvent[]>(() => {
    const p = parsed();
    if (!p) return [];
    const fn = selectedFn();
    const tf = timelineFilter();
    const q = search().trim().toLowerCase();

    return p.events.filter((e) => {
      if (fn !== "__all__" && e.fnName !== fn) return false;
      if (tf === "tier" && (e.kind === "deopt" || e.kind === "gc")) return false;
      if (tf === "deopt" && e.kind !== "deopt" && e.kind !== "compile-abort") return false;
      if (tf === "gc" && e.kind !== "gc") return false;
      if (q) {
        const hay = `${e.fnName} ${e.tier || ""} ${e.reason || ""} ${e.deoptKind || ""} ${e.gcKind || ""} ${e.rawLine}`.toLowerCase();
        if (!hay.includes(q)) return false;
      }
      return true;
    });
  });

  // Summary counts for header strip
  const summaryStats = createMemo(() => {
    const p = parsed();
    if (!p) return null;
    let tierUps = 0;
    let deopts = 0;
    let gcs = 0;
    let highest: TierName = "Ignition";
    for (const e of p.events) {
      if (e.kind === "compile-done" || e.kind === "compile-start" || e.kind === "mark") tierUps++;
      if (e.kind === "deopt") deopts++;
      if (e.kind === "gc") gcs++;
    }
    for (const f of p.functions) {
      if (
        (f.highestTier === "TurboFan" && highest !== "TurboFan") ||
        (f.highestTier === "Maglev" && (highest === "Ignition" || highest === "Sparkplug")) ||
        (f.highestTier === "Sparkplug" && highest === "Ignition")
      ) {
        highest = f.highestTier;
      }
    }
    return { tierUps, deopts, gcs, highest, fnCount: p.functions.length };
  });

  const copyText = async (key: string, text: string) => {
    try {
      await navigator.clipboard?.writeText(text);
      setCopiedKey(key);
      window.setTimeout(() => {
        if (copiedKey() === key) setCopiedKey(null);
      }, 1800);
    } catch {}
  };

  const toggleBlock = (idx: number) => {
    const next = new Set(collapsedBlocks());
    if (next.has(idx)) next.delete(idx);
    else next.add(idx);
    setCollapsedBlocks(next);
  };

  const toggleFoldAll = (blocks: IrBlock[]) => {
    if (collapsedBlocks().size > 0) {
      setCollapsedBlocks(new Set<number>());
    } else {
      const next = new Set<number>();
      for (let i = 0; i < blocks.length; i++) next.add(i);
      setCollapsedBlocks(next);
    }
  };

  const jumpToFunctionStage = (fnName: string, target: PipelineStageId) => {
    setSelectedFn(fnName);
    setStage(target);
  };

  // ---------- Sub-views ----------

  const ControlBar = () => (
    <div class="pipe-controls group">
      <div class="pipe-ctrl-row">
        <span class="lbl">Preset</span>
        <div class="seg sm pipe-preset-seg" role="group" aria-label="Pipeline trace preset">
          <For each={PIPELINE_PRESETS}>
            {(p) => (
              <Tip
                label={p.description}
                class={props.preset === p.id ? "is-active" : ""}
                aria-pressed={props.preset === p.id}
                onClick={() => props.onPresetChange(p.id)}
              >
                <span>{p.label}</span>
              </Tip>
            )}
          </For>
        </div>

        <Tip
          label="Append --trace-gc to capture Scavenge and Mark-Compact pauses"
          class={"btn sm ghost pipe-gc-btn" + (props.traceGc ? " is-on" : "")}
          aria-pressed={props.traceGc}
          onClick={() => props.onTraceGcChange(!props.traceGc)}
        >
          {icon("gc", 13)}
          <span>--trace-gc</span>
        </Tip>

        <div class="spacer" />

        <button
          type="button"
          class="btn sm primary pipe-run-btn"
          disabled={props.running || !props.hasBuild}
          onClick={() => props.onRunPipeline()}
        >
          <Show when={props.running} fallback={icon("play-fill", 12)}>
            <span class="spin spin-on-accent" aria-hidden="true" />
          </Show>
          <span>{props.running ? "Tracing" : "Run in V8-wasm"}</span>
        </button>
      </div>

      <div class="pipe-flags-row">
        <span class="pipe-flags-label">Flags</span>
        <code class="pipe-flags-code">
          {props.activeFlags || "(none, tracing off)"}
        </code>
        <Show when={!props.hasBuild}>
          <button type="button" class="pipe-inline-link tone-warn" onClick={() => props.onOpenBuildTab()}>
            {icon("warn", 12)}
            <span>No V8-wasm build detected</span>
          </button>
        </Show>
        <Show when={props.hasBuild && props.engine === "host"}>
          <span class="pipe-runtime-note">
            {icon("info", 12)}
            <span>CLI trace flags run on V8-wasm ({props.buildId})</span>
          </span>
        </Show>
      </div>
    </div>
  );

  const StageBar = () => (
    <div class="pipe-stage-bar">
      <div class="libtabs pipe-libtabs">
        <div class="libtabs-list" role="tablist" aria-label="Pipeline stages">
          <For each={STAGES}>
            {(s) => {
              const active = () => stage() === s.id;
              const count = () => stageCount(s.id);
              return (
                <button
                  type="button"
                  role="tab"
                  aria-selected={active()}
                  class="libtab"
                  onClick={() => setStage(s.id)}
                >
                  {icon(s.icon, 13)}
                  <span>{s.label}</span>
                  <Show when={count() > 0}>
                    <span class="n">{count()}</span>
                  </Show>
                  <Show when={active()}>
                    <span class="libtab-bar" aria-hidden="true" />
                  </Show>
                </button>
              );
            }}
          </For>
        </div>

        {/* Compact function selector for narrow / embed panes */}
        <Show when={functions().length > 0}>
          <select
            class="st-select pipe-fn-compact"
            aria-label="Filter by function"
            value={selectedFn()}
            onChange={(e) => setSelectedFn(e.currentTarget.value)}
          >
            <option value="__all__">All functions ({functions().length})</option>
            <For each={functions()}>
              {(f) => (
                <option value={f.name}>
                  {f.name} [{f.highestTier}{f.deoptCount > 0 ? `, ${f.deoptCount} deopt` : ""}]
                </option>
              )}
            </For>
          </select>
        </Show>
      </div>
    </div>
  );

  const FunctionSidebar = () => (
    <aside class="pipe-fn-sidebar" aria-label="Discovered functions">
      <button
        type="button"
        class={"pipe-fn-item" + (selectedFn() === "__all__" ? " active" : "")}
        onClick={() => setSelectedFn("__all__")}
      >
        <div class="pipe-fn-top">
          <span class="pipe-fn-name">All functions</span>
          <span class="pipe-fn-count">{functions().length}</span>
        </div>
        <div class="pipe-fn-sub">Full execution trace</div>
      </button>

      <For each={functions()}>
        {(f) => (
          <button
            type="button"
            class={"pipe-fn-item" + (selectedFn() === f.name ? " active" : "")}
            onClick={() => setSelectedFn(f.name)}
          >
            <div class="pipe-fn-top">
              <span class="pipe-fn-name" title={f.name}>
                {f.name}
              </span>
            </div>
            <div class="pipe-fn-badges">
              <span class={"pipe-tier-badge " + tierClass(f.highestTier)}>{f.highestTier}</span>
              <Show when={f.deoptCount > 0}>
                <span class="pipe-deopt-badge">
                  {f.deoptCount} deopt{f.deoptCount === 1 ? "" : "s"}
                </span>
              </Show>
            </div>
            <div class="pipe-fn-meta">
              <Show when={f.bytecode.length > 0}>
                <span>BC {f.bytecode.length}</span>
              </Show>
              <Show when={f.maglev.length > 0}>
                <span>MG {f.maglev.length}</span>
              </Show>
              <Show when={f.turboshaft.length > 0}>
                <span>TS {f.turboshaft.length}</span>
              </Show>
              <Show when={f.code.length > 0}>
                <span>Code {f.code.length}</span>
              </Show>
            </div>
          </button>
        )}
      </For>
    </aside>
  );

  const SummaryStrip = () => (
    <Show when={summaryStats()}>
      {(st) => (
        <div class="pipe-summary">
          <Show when={props.runMeta}>
            {(meta) => (
              <>
                <span class={"chip " + (meta().ok ? "is-ok" : "is-warn")}>
                  {icon(meta().ok ? "check" : "alert", 12)}
                  <span>{meta().timedOut ? "Timeout" : `exit ${meta().exitCode}`}</span>
                </span>
                <span class="chip is-neutral">
                  {icon("clock", 12)}
                  <span>{fmtMs(meta().execMs)} exec</span>
                </span>
              </>
            )}
          </Show>
          <span class={"pipe-tier-chip " + tierClass(st().highest)}>
            {icon("lightning", 12)}
            <span>Peak {st().highest}</span>
          </span>
          <span class="chip is-neutral">
            <span>{st().fnCount} functions</span>
          </span>
          <Show when={st().deopts > 0}>
            <span class="pipe-tier-chip tone-deopt">
              {icon("alert", 12)}
              <span>
                {st().deopts} deopt{st().deopts === 1 ? "" : "s"}
              </span>
            </span>
          </Show>
          <Show when={st().gcs > 0}>
            <span class="pipe-tier-chip tone-gc">
              {icon("gc", 12)}
              <span>
                {st().gcs} GC event{st().gcs === 1 ? "" : "s"}
              </span>
            </span>
          </Show>
        </div>
      )}
    </Show>
  );

  const TimelineView = () => (
    <div class="pipe-stage-content">
      <div class="pipe-toolbar">
        <div class="seg sm" role="group" aria-label="Filter timeline events">
          <For
            each={
              [
                ["all", "All"],
                ["tier", "Tier-up"],
                ["deopt", "Deopt"],
                ["gc", "GC"],
              ] as [TimelineFilter, string][]
            }
          >
            {([id, label]) => (
              <button
                type="button"
                class={timelineFilter() === id ? "is-active" : ""}
                aria-pressed={timelineFilter() === id}
                onClick={() => setTimelineFilter(id)}
              >
                {label}
              </button>
            )}
          </For>
        </div>

        <div class="pipe-search-wrap">
          {icon("search", 13)}
          <input
            type="text"
            class="pipe-search"
            placeholder="Filter events or reasons"
            aria-label="Filter timeline events"
            value={search()}
            onInput={(e) => setSearch(e.currentTarget.value)}
          />
          <Show when={search()}>
            <button type="button" class="pipe-search-clear" aria-label="Clear filter" onClick={() => setSearch("")}>
              {icon("x", 11)}
            </button>
          </Show>
        </div>
      </div>

      <Show
        when={filteredEvents().length > 0}
        fallback={
          <div class="pipe-empty-stage">
            <Show
              when={parsed()?.events.length}
              fallback={
                <span>
                  No tier-up or deopt events recorded for this run, enable Tier-up or Full preset and run hot code
                </span>
              }
            >
              <span>No timeline events match the current filter</span>
            </Show>
          </div>
        }
      >
        <div class="pipe-timeline-list">
          <For each={filteredEvents()}>
            {(evt) => {
              const fnObj = () => parsed()?.functionsByName[evt.fnName];
              return (
                <div class={"pipe-event " + eventTone(evt)}>
                  <div class="pipe-event-rail" aria-hidden="true" />
                  <div class="pipe-event-body">
                    <div class="pipe-event-head">
                      <span class="pipe-event-seq">#{evt.seq + 1}</span>
                      <span class="pipe-event-verb">{eventVerb(evt)}</span>

                      <Show when={evt.kind !== "gc"}>
                        <button
                          type="button"
                          class="pipe-event-fn"
                          onClick={() => setSelectedFn(evt.fnName)}
                        >
                          {evt.fnName}
                        </button>
                      </Show>

                      <Show when={evt.fromTier && evt.tier && evt.fromTier !== evt.tier}>
                        <span class="pipe-tier-flow">
                          <span class={"pipe-tier-badge " + tierClass(evt.fromTier)}>{evt.fromTier}</span>
                          <span class="pipe-flow-arrow">→</span>
                          <span class={"pipe-tier-badge " + tierClass(evt.tier)}>{evt.tier}</span>
                        </span>
                      </Show>

                      <Show when={evt.tier && (!evt.fromTier || evt.fromTier === evt.tier)}>
                        <span class={"pipe-tier-badge " + tierClass(evt.tier)}>{evt.tier}</span>
                      </Show>

                      <Show when={evt.isOsr}>
                        <span class="pipe-osr-badge">OSR</span>
                      </Show>

                      <Show when={evt.deoptKind}>
                        <span class="pipe-deopt-badge">{evt.deoptKind}</span>
                      </Show>

                      <Show when={evt.compileMs}>
                        {(ms) => (
                          <span class="pipe-ms-badge">
                            {icon("clock", 11)}
                            <span>{formatMsVal(ms().totalMs)}</span>
                          </span>
                        )}
                      </Show>
                    </div>

                    <div class="pipe-event-details">
                      <Show when={evt.reason}>
                        <span class="pipe-detail-item">
                          <span class="pipe-detail-k">reason</span>
                          <span class="pipe-detail-v">{evt.reason}</span>
                        </span>
                      </Show>
                      <Show when={evt.bytecodeOffset != null}>
                        <span class="pipe-detail-item">
                          <span class="pipe-detail-k">bytecode</span>
                          <span class="pipe-detail-v">@{evt.bytecodeOffset}</span>
                        </span>
                      </Show>
                      <Show when={evt.mode}>
                        <span class="pipe-detail-item">
                          <span class="pipe-detail-k">mode</span>
                          <span class="pipe-detail-v">{evt.mode}</span>
                        </span>
                      </Show>
                      <Show when={evt.compileMs?.prepareMs != null}>
                        <span class="pipe-detail-item">
                          <span class="pipe-detail-k">phases</span>
                          <span class="pipe-detail-v">
                            {formatMsVal(evt.compileMs!.prepareMs!)} / {formatMsVal(evt.compileMs!.executeMs!)} /{" "}
                            {formatMsVal(evt.compileMs!.finalizeMs!)}
                          </span>
                        </span>
                      </Show>
                      <Show when={evt.gcDetail}>
                        <span class="pipe-detail-item">
                          <span class="pipe-detail-v">{evt.gcDetail}</span>
                        </span>
                      </Show>
                    </div>

                    <Show when={fnObj()}>
                      {(f) => (
                        <div class="pipe-event-jumps">
                          <Show when={f().bytecode.length > 0}>
                            <button
                              type="button"
                              class="pipe-jump-btn"
                              onClick={() => jumpToFunctionStage(f().name, "bytecode")}
                            >
                              Bytecode
                            </button>
                          </Show>
                          <Show when={f().maglev.length > 0}>
                            <button
                              type="button"
                              class="pipe-jump-btn"
                              onClick={() => jumpToFunctionStage(f().name, "maglev")}
                            >
                              Maglev IR
                            </button>
                          </Show>
                          <Show when={f().turboshaft.length > 0}>
                            <button
                              type="button"
                              class="pipe-jump-btn"
                              onClick={() => jumpToFunctionStage(f().name, "turboshaft")}
                            >
                              Turboshaft IR
                            </button>
                          </Show>
                          <Show when={f().code.length > 0}>
                            <button
                              type="button"
                              class="pipe-jump-btn"
                              onClick={() => jumpToFunctionStage(f().name, "code")}
                            >
                              Emitted Code
                            </button>
                          </Show>
                        </div>
                      )}
                    </Show>
                  </div>
                </div>
              );
            }}
          </For>
        </div>
      </Show>
    </div>
  );

  const IrViewer = () => {
    const sections = () => stageSections();
    const cur = () => activeSection();
    const query = () => search().trim();

    const matchCount = createMemo(() => {
      const sec = cur();
      const q = query().toLowerCase();
      if (!sec || !q) return 0;
      let n = 0;
      for (const b of sec.blocks) {
        if (b.header.toLowerCase().includes(q)) n++;
        for (const l of b.lines) {
          if (l.toLowerCase().includes(q)) n++;
        }
      }
      return n;
    });

    const stageHint = () => {
      const st = stage();
      if (st === "bytecode") return "Enable Bytecode or Full preset to capture Ignition bytecode arrays";
      if (st === "maglev") return "Enable Maglev or Full preset and run a warm loop to capture Maglev CFG graphs";
      if (st === "turboshaft") return "Enable Turboshaft or Full preset and run a hot loop to capture Turboshaft IR";
      return "Enable Emitted Wasm or Full preset to capture emitted optimized code";
    };

    return (
      <div class="pipe-stage-content">
        <Show
          when={sections().length > 0 && cur()}
          fallback={<div class="pipe-empty-stage">{stageHint()}</div>}
        >
          {(secAcc) => {
            const sec = () => secAcc();
            return (
              <>
                <Show when={sections().length > 1}>
                  <div class="pipe-phase-strip" role="tablist" aria-label="Captured passes">
                    <For each={sections()}>
                      {(s, idx) => (
                        <button
                          type="button"
                          role="tab"
                          aria-selected={phaseIdx() === idx()}
                          class={"pipe-phase-pill" + (phaseIdx() === idx() ? " active" : "")}
                          onClick={() => setPhaseIdx(idx())}
                        >
                          <span class="pipe-phase-fn">{s.fnName}</span>
                          <span class="pipe-phase-title">{s.title}</span>
                        </button>
                      )}
                    </For>
                  </div>
                </Show>

                <div class="pipe-viewer group">
                  <div class="pipe-viewer-head">
                    <div class="pipe-viewer-title">
                      <span class="mono">{sec().fnName}</span>
                      <span class="pipe-viewer-sep">/</span>
                      <span>{sec().title}</span>
                      <Show when={sec().codeKind}>
                        <span class={"pipe-tier-badge " + tierClass(sec().tier)}>{sec().codeKind}</span>
                      </Show>
                      <Show when={sec().optimizationId != null}>
                        <span class="tag">opt #{sec().optimizationId}</span>
                      </Show>
                      <span class="pipe-viewer-meta">
                        {sec().blocks.length} blocks, {sec().lineCount} lines
                      </span>
                    </div>

                    <div class="pipe-viewer-actions">
                      <div class="pipe-search-wrap compact">
                        {icon("search", 12)}
                        <input
                          type="text"
                          class="pipe-search"
                          placeholder="Search IR"
                          aria-label="Search IR viewer"
                          value={search()}
                          onInput={(e) => setSearch(e.currentTarget.value)}
                        />
                        <Show when={query()}>
                          <span class="pipe-match-badge">{matchCount()}</span>
                          <button
                            type="button"
                            class="pipe-search-clear"
                            aria-label="Clear search"
                            onClick={() => setSearch("")}
                          >
                            {icon("x", 11)}
                          </button>
                        </Show>
                      </div>

                      <Show when={query()}>
                        <button
                          type="button"
                          class={"btn sm ghost pipe-mini-btn" + (filterOnlyMatches() ? " is-on" : "")}
                          onClick={() => setFilterOnlyMatches(!filterOnlyMatches())}
                        >
                          {icon("filter", 12)}
                          <span>Matches only</span>
                        </button>
                      </Show>

                      <Show when={sec().blocks.length > 1}>
                        <button
                          type="button"
                          class="btn sm ghost pipe-mini-btn"
                          onClick={() => toggleFoldAll(sec().blocks)}
                        >
                          {icon(collapsedBlocks().size > 0 ? "caret-down" : "caret-up", 12)}
                          <span>{collapsedBlocks().size > 0 ? "Expand all" : "Fold all"}</span>
                        </button>
                      </Show>

                      <button
                        type="button"
                        class="btn sm ghost pipe-mini-btn"
                        onClick={() => copyText(sec().id, sec().text)}
                      >
                        {icon(copiedKey() === sec().id ? "check" : "copy", 12)}
                        <span>{copiedKey() === sec().id ? "Copied" : "Copy"}</span>
                      </button>
                    </div>
                  </div>

                  <Show when={sec().rawSource}>
                    <details class="pipe-raw-source">
                      <summary>Raw source ({sec().fnName})</summary>
                      <pre class="pipe-raw-source-pre">{sec().rawSource}</pre>
                    </details>
                  </Show>

                  <div class="pipe-viewer-body">
                    <For each={sec().blocks}>
                      {(block, bIdx) => {
                        const isFolded = () => collapsedBlocks().has(bIdx());
                        const q = () => query().toLowerCase();
                        const visibleLines = createMemo(() => {
                          const qStr = q();
                          const out: { lineNo: number; text: string; matched: boolean }[] = [];
                          for (let i = 0; i < block.lines.length; i++) {
                            const text = block.lines[i];
                            const matched = qStr ? text.toLowerCase().includes(qStr) : false;
                            if (qStr && filterOnlyMatches() && !matched) continue;
                            out.push({ lineNo: block.startLine + i, text, matched });
                          }
                          return out;
                        });
                        const headerMatches = () => Boolean(q() && block.header.toLowerCase().includes(q()));
                        const hideEmptyBlock = () =>
                          Boolean(q() && filterOnlyMatches() && !headerMatches() && visibleLines().length === 0);

                        return (
                          <Show when={!hideEmptyBlock()}>
                            <div class={"pipe-block block-" + block.kind}>
                              <button
                                type="button"
                                class={"pipe-block-head" + (headerMatches() ? " is-match" : "")}
                                aria-expanded={!isFolded()}
                                onClick={() => toggleBlock(bIdx())}
                              >
                                {icon(isFolded() ? "chevron" : "caret-down", 12)}
                                <span class="pipe-block-title">{highlightSearch(block.header, query())}</span>
                                <span class="pipe-block-count">{block.lines.length} lines</span>
                              </button>

                              <Show when={!isFolded()}>
                                <div class="pipe-block-lines">
                                  <For each={visibleLines()}>
                                    {(row) => (
                                      <div
                                        class={
                                          "pipe-code-row " +
                                          classifyIrLine(row.text) +
                                          (row.matched ? " is-match" : "")
                                        }
                                      >
                                        <span class="pipe-ln">{row.lineNo}</span>
                                        <span class="pipe-code-text">
                                          {row.text ? highlightSearch(row.text, query()) : " "}
                                        </span>
                                      </div>
                                    )}
                                  </For>
                                </div>
                              </Show>
                            </div>
                          </Show>
                        );
                      }}
                    </For>
                  </div>
                </div>
              </>
            );
          }}
        </Show>
      </div>
    );
  };

  const RawTraceView = () => {
    const content = () => {
      const p = parsed();
      if (!p) return "";
      return rawMode() === "trace" ? p.rawTrace || p.combinedRaw : p.combinedRaw;
    };
    const filteredLines = createMemo(() => {
      const lines = content().split("\n");
      const q = search().trim().toLowerCase();
      if (!q) return lines;
      return lines.filter((l) => l.toLowerCase().includes(q));
    });

    return (
      <div class="pipe-stage-content">
        <div class="pipe-viewer group">
          <div class="pipe-viewer-head">
            <div class="seg sm" role="group" aria-label="Raw trace stream">
              <button
                type="button"
                class={rawMode() === "trace" ? "is-active" : ""}
                onClick={() => setRawMode("trace")}
              >
                Trace lines
              </button>
              <button
                type="button"
                class={rawMode() === "full" ? "is-active" : ""}
                onClick={() => setRawMode("full")}
              >
                Full stdout / stderr
              </button>
            </div>

            <div class="pipe-viewer-actions">
              <div class="pipe-search-wrap compact">
                {icon("search", 12)}
                <input
                  type="text"
                  class="pipe-search"
                  placeholder="Filter raw trace"
                  aria-label="Filter raw trace"
                  value={search()}
                  onInput={(e) => setSearch(e.currentTarget.value)}
                />
                <Show when={search()}>
                  <button
                    type="button"
                    class="pipe-search-clear"
                    aria-label="Clear filter"
                    onClick={() => setSearch("")}
                  >
                    {icon("x", 11)}
                  </button>
                </Show>
              </div>

              <button
                type="button"
                class="btn sm ghost pipe-mini-btn"
                onClick={() => copyText("raw-trace", content())}
              >
                {icon(copiedKey() === "raw-trace" ? "check" : "copy", 12)}
                <span>{copiedKey() === "raw-trace" ? "Copied" : "Copy"}</span>
              </button>
            </div>
          </div>

          <div class="pipe-viewer-body pipe-raw-body">
            <Show when={content().trim()} fallback={<div class="pipe-empty-stage">No raw trace lines recorded</div>}>
              <pre class="pipe-raw-pre">
                <For each={filteredLines()}>
                  {(line, idx) => (
                    <div class="pipe-code-row">
                      <span class="pipe-ln">{idx() + 1}</span>
                      <span class="pipe-code-text">{highlightSearch(line, search().trim())}</span>
                    </div>
                  )}
                </For>
              </pre>
            </Show>
          </div>
        </div>
      </div>
    );
  };

  return (
    <div class="pipe-root">
      <ControlBar />

      <Show
        when={!props.running}
        fallback={
          <div class="pipe-loading">
            <Spinner
              label={
                props.buildId
                  ? `Running ${props.buildId} with ${props.activeFlags || "default flags"}`
                  : "Running V8 pipeline trace"
              }
            />
          </div>
        }
      >
        <Show
          when={parsed()}
          fallback={
            <div class="pipe-welcome group">
              <div class="pipe-welcome-head">
                {icon("pipeline", 16)}
                <span class="h2">V8 Pipeline & IR Inspector</span>
              </div>
              <p class="pipe-welcome-copy">
                Watch guest JavaScript tier through Ignition bytecode, Maglev CFG, Turboshaft IR, and emitted code inside the compiled V8-wasm build
              </p>
              <div class="pipe-welcome-actions">
                <button type="button" class="btn sm ghost" onClick={() => props.onLoadSample()}>
                  {icon("lightning", 13)}
                  <span>Load JIT Tier-Up & Deopt sample</span>
                </button>
                <button
                  type="button"
                  class="btn sm primary"
                  disabled={!props.hasBuild}
                  onClick={() => props.onRunPipeline()}
                >
                  {icon("play-fill", 12)}
                  <span>Run Pipeline</span>
                </button>
              </div>
            </div>
          }
        >
          <SummaryStrip />
          <StageBar />

          <div class="pipe-workspace">
            <Show when={functions().length > 0 && stage() !== "raw"}>
              <FunctionSidebar />
            </Show>

            <div class="pipe-main">
              <Switch>
                <Match when={stage() === "timeline"}>
                  <TimelineView />
                </Match>
                <Match when={stage() === "raw"}>
                  <RawTraceView />
                </Match>
                <Match when={true}>
                  <IrViewer />
                </Match>
              </Switch>
            </div>
          </div>
        </Show>
      </Show>
    </div>
  );
}
