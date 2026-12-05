import { createSignal, For, Show, Switch, Match, type JSX } from "solid-js";
import { icon } from "./icons";
import { Editor } from "./components/Editor";
import { Inspector, ConsoleArg } from "./components/Inspector";
import { Spinner } from "./components/Spinner";
import { Tip } from "./components/Tooltip";
import { ThemePicker } from "./components/ThemePicker";
import { currentFlavor, currentAccent, setFlavor, setAccent, type Flavor, type Accent } from "./theme";
import { fmtBytes, fmtMs, fmtNs, timeAgo, fmtDate } from "./lib/format";
import {
  runHost,
  fetchBuilds,
  fetchSuites,
  fetchTests,
  fetchTestProgram,
  type RunMode,
  type SuiteInfo,
  type TestEntry,
} from "./runtimes";
import { runWasmSandbox, compareNativeVsWasm, type WasmSandboxResult, type CompareResult } from "./sandbox";
import { LIBRARIES, inspectLibraries, runLibrary, type LibPkg, type LibLoad } from "./library";
import { Internals } from "./components/Internals";
import { PipelineInspector, type PipelineRunMeta } from "./components/PipelineInspector";
import { analyzeInternals, type InternalsModel } from "./v8/internals";
import {
  PIPELINE_PRESETS,
  buildPipelineFlags,
  parseV8Pipeline,
  type ParsedV8Pipeline,
  type PipelinePresetId,
} from "./lib/v8PipelineParser";
import { SAMPLES, sampleById } from "./samples";
import type { BuildInfo, RunResult, SErr } from "./lib/types";
import type { EditorHandle } from "./editor";

type EngineMode = "host" | "wasm" | "pipeline" | "diff" | "internals" | "library";
type ResultKind = "host" | "bench" | "wasm" | "pipeline" | "diff" | "internals" | "library" | "none";

const DEFAULT_CODE = `// Host = this page's V8, V8-wasm = our compiled build
const fib = (n) => (n < 2 ? n : fib(n - 1) + fib(n - 2));
const seq = Array.from({ length: 12 }, (_, i) => fib(i));
console.log("fib:", seq);

const data = new Map([["a", 1], ["b", [2, 3, { deep: true }]]]);
({ seq, sum: seq.reduce((a, b) => a + b, 0), data })
`;

const TABS: { id: string; label: string; icon: string }[] = [
  { id: "result", label: "Result", icon: "play" },
  { id: "pipeline", label: "Pipeline", icon: "pipeline" },
  { id: "internals", label: "V8 Internals", icon: "cpu" },
  { id: "console", label: "Console", icon: "terminal" },
  { id: "diff", label: "Diff", icon: "diff" },
  { id: "memory", label: "Memory", icon: "memory" },
  { id: "tests", label: "Tests", icon: "flask" },
  { id: "build", label: "Build", icon: "boxes" },
];

const IS_MAC = typeof navigator !== "undefined" && /Mac|iPhone|iPad|iPod/i.test(navigator.platform || navigator.userAgent);

function loadInitialCode(): string {
  const m = location.hash.match(/#code=([^&]+)/);
  if (m) {
    try {
      return decodeURIComponent(escape(atob(decodeURIComponent(m[1]))));
    } catch {}
  }
  try {
    return localStorage.getItem("v8pg.code") || DEFAULT_CODE;
  } catch {
    return DEFAULT_CODE;
  }
}

export function App() {
  let ed: EditorHandle | undefined;

  const [flavor, setFlavorSig] = createSignal<Flavor>(currentFlavor());
  const [accent, setAccentSig] = createSignal<Accent>(currentAccent());
  const [engine, setEngineSig] = createSignal<EngineMode>((localStorage.getItem("v8pg.engine") as EngineMode) || "host");
  const [running, setRunning] = createSignal(false);
  const [tab, setTab] = createSignal("result");
  const [ready, setReady] = createSignal(false);
  const [editorError, setEditorError] = createSignal<string | null>(null);

  const [hostRes, setHostRes] = createSignal<RunResult | null>(null);
  const [wasmRes, setWasmRes] = createSignal<WasmSandboxResult | null>(null);
  const [resultKind, setResultKind] = createSignal<ResultKind>("none");
  const [cmp, setCmp] = createSignal<CompareResult | null>(null);
  const [internals, setInternals] = createSignal<InternalsModel | null>(null);
  const [flash, setFlash] = createSignal<string | null>(null);
  const [sample, setSample] = createSignal<string>("");

  // ---- Pipeline Inspector state ----
  const initialPreset = (): PipelinePresetId => {
    try {
      const saved = localStorage.getItem("v8pg.pipelinePreset") as PipelinePresetId | null;
      if (saved && PIPELINE_PRESETS.some((p) => p.id === saved)) return saved;
    } catch {}
    return "off";
  };
  const [pipelinePreset, setPipelinePresetSig] = createSignal<PipelinePresetId>(initialPreset());
  const [traceGc, setTraceGcSig] = createSignal<boolean>(localStorage.getItem("v8pg.traceGc") === "1");
  const [pipelineParsed, setPipelineParsed] = createSignal<ParsedV8Pipeline | null>(null);
  const [pipelineMeta, setPipelineMeta] = createSignal<PipelineRunMeta | null>(null);
  const [showRawInResult, setShowRawInResult] = createSignal(false);
  let presetTouched = false;

  const setPipelinePreset = (p: PipelinePresetId) => {
    presetTouched = true;
    setPipelinePresetSig(p);
    try {
      localStorage.setItem("v8pg.pipelinePreset", p);
    } catch {}
  };

  const setTraceGc = (v: boolean) => {
    setTraceGcSig(v);
    try {
      localStorage.setItem("v8pg.traceGc", v ? "1" : "0");
    } catch {}
  };

  const activePipelineFlags = () => buildPipelineFlags(pipelinePreset(), traceGc());

  // ---- Library experiment mode ----
  const [libSel, setLibSel] = createSignal<Set<LibPkg>>(new Set());
  const [libInfo, setLibInfo] = createSignal<Record<string, LibLoad & { loading?: boolean }>>({});
  const [libRes, setLibRes] = createSignal<RunResult | null>(null);

  const toggleLib = async (pkg: LibPkg, on: boolean) => {
    const next = new Set(libSel());
    if (on) next.add(pkg);
    else next.delete(pkg);
    setLibSel(next);
    if (on) {
      setLibInfo({ ...libInfo(), [pkg]: { exports: [], loading: true } });
      const info = await inspectLibraries([pkg]);
      setLibInfo({ ...libInfo(), ...info });
    }
  };

  const [builds, setBuilds] = createSignal<BuildInfo[]>([]);
  const [build, setBuild] = createSignal<BuildInfo | null>(null);

  const [suites, setSuites] = createSignal<SuiteInfo[]>([]);
  const [suite, setSuite] = createSignal("mjsunit");
  const [tests, setTests] = createSignal<{ available: boolean; tests: TestEntry[]; truncated?: boolean } | null>(null);
  let suitesLoaded = false;

  const [editorPct, setEditorPct] = createSignal(52);

  fetchBuilds().then(({ builds }) => {
    setBuilds(builds);
    const prefer = localStorage.getItem("v8pg.build");
    setBuild(builds.find((b) => b.id === prefer) || builds[0] || null);
  });

  const handleFlavorChange = (f: Flavor) => {
    setFlavor(f);
    setFlavorSig(f);
  };

  const handleAccentChange = (a: Accent) => {
    setAccent(a);
    setAccentSig(a);
  };

  const setEngine = (m: EngineMode) => {
    setEngineSig(m);
    localStorage.setItem("v8pg.engine", m);
    if (m === "pipeline" && pipelinePreset() === "off" && !presetTouched) {
      setPipelinePresetSig("tier-up");
    }
  };

  const persist = (code: string) => {
    try {
      localStorage.setItem("v8pg.code", code);
    } catch {}
  };

  const executeWasmPipeline = async (code: string, targetTab: "result" | "pipeline", kind: "wasm" | "pipeline") => {
    setTab(targetTab);
    setWasmRes(null);
    setPipelineParsed(null);
    setPipelineMeta(null);
    setShowRawInResult(false);
    setResultKind(kind);
    const b = build();
    if (!b) return;
    const flags = activePipelineFlags();
    const res = await runWasmSandbox(b, code, 90000, flags || undefined);
    const parsed = parseV8Pipeline(res.stdout, res.stderr);
    setWasmRes(res);
    setPipelineParsed(parsed);
    setPipelineMeta({
      execMs: res.execMs,
      instMs: res.instMs,
      exitCode: res.exitCode,
      ok: res.ok,
      timedOut: res.timedOut,
      output: res.output,
      stderr: res.stderr,
    });
  };

  // ---------- run ----------
  const run = async (mode: RunMode = "run") => {
    if (!ed || running()) return;
    const code = ed.getValue();
    persist(code);
    ed.clearMarkers();
    setFlash(null);
    setRunning(true);
    try {
      if (mode === "bench") {
        setTab("result");
        const r = await runHost(code, "bench");
        setHostRes(r);
        setResultKind("bench");
        return;
      }
      if (engine() === "host") {
        setTab("result");
        const r = await runHost(code, "run");
        setHostRes(r);
        setResultKind("host");
        if (r.error?.line) ed.setMarkers([r.error]);
      } else if (engine() === "wasm") {
        await executeWasmPipeline(code, "result", "wasm");
      } else if (engine() === "pipeline") {
        await executeWasmPipeline(code, "pipeline", "pipeline");
      } else if (engine() === "internals") {
        setTab("internals");
        setInternals(null);
        setResultKind("internals");
        const b = build();
        if (!b) return;
        setInternals(await analyzeInternals(b, code));
      } else if (engine() === "library") {
        setTab("result");
        setLibRes(null);
        setResultKind("library");
        const r = await runLibrary(code, [...libSel()]);
        setLibInfo({ ...libInfo(), ...r.loaded });
        setLibRes(r.result);
        if (r.result.error?.line) ed.setMarkers([r.result.error]);
      } else {
        setTab("diff");
        setCmp(null);
        setResultKind("diff");
        const b = build();
        if (!b) return;
        setCmp(await compareNativeVsWasm(b, code));
      }
    } finally {
      setRunning(false);
    }
  };

  const runPipelineNow = async () => {
    if (!ed || running()) return;
    if (pipelinePreset() === "off" && !traceGc() && !presetTouched) {
      setPipelinePresetSig("tier-up");
    }
    const code = ed.getValue();
    persist(code);
    ed.clearMarkers();
    setFlash(null);
    setRunning(true);
    try {
      await executeWasmPipeline(code, "pipeline", "pipeline");
    } finally {
      setRunning(false);
    }
  };

  const onEditorReady = (h: EditorHandle) => {
    ed = h;
    setReady(true);
  };

  // Load a ported V8 sample's guest JS into the editor.
  const loadSample = (id: string) => {
    const s = sampleById(id);
    if (!s || !ed) return;
    setSample(id);
    ed.setValue(s.guestScript);
    persist(s.guestScript);
    if (id === "jit-tierup") {
      setEngine("pipeline");
      setPipelinePreset("full");
      setTab("pipeline");
      setResultKind("none");
      setPipelineParsed(null);
      setPipelineMeta(null);
      return;
    }
    setTab("result");
    setResultKind("none");
  };

  const share = () => {
    const code = ed?.getValue() || "";
    const hash = "#code=" + encodeURIComponent(btoa(unescape(encodeURIComponent(code))));
    navigator.clipboard?.writeText(location.origin + location.pathname + hash);
    history.replaceState(null, "", hash);
    setFlash("Share link copied");
    window.setTimeout(() => setFlash(null), 2500);
  };

  // ---------- status bar ----------
  function pill(ic: JSX.Element, text: string, cls = ""): JSX.Element {
    return (
      <span class={"st-pill " + cls}>
        {ic}
        <span>{text}</span>
      </span>
    );
  }

  const StatusBar = () => (
    <>
      <Show when={!flash()} fallback={pill(icon("check", 12), flash()!, "ok")}>
        <Switch fallback={<span class="st-idle">Ready</span>}>
          <Match when={(resultKind() === "host" || resultKind() === "bench") && hostRes()}>
            {(r) => (
              <>
                {pill(icon(r().ok ? "check" : "alert", 12), r().ok ? "ok" : "error", r().ok ? "ok" : "error")}
                {pill(icon("clock", 12), fmtMs(r().ms))}
                <Show when={r().memory?.usedJSHeapSize != null}>
                  {pill(icon("memory", 12), fmtBytes(r().memory!.usedJSHeapSize) + " heap")}
                </Show>
                <span class="st-engine">Host V8</span>
              </>
            )}
          </Match>
          <Match when={resultKind() === "wasm" ? wasmRes() : null}>
            {(r) => (
              <>
                {pill(icon(r().ok ? "check" : "alert", 12), r().timedOut ? "timeout" : "exit " + r().exitCode, r().ok ? "ok" : "error")}
                {pill(icon("clock", 12), fmtMs(r().execMs))}
                <Show when={r().instMs > 0}>{pill(icon("boxes", 12), fmtMs(r().instMs) + " boot")}</Show>
                <span class="st-engine">V8-wasm {build()?.id}, Web Worker</span>
              </>
            )}
          </Match>
          <Match when={resultKind() === "pipeline" ? pipelineMeta() : null}>
            {(meta) => (
              <>
                {pill(
                  icon(meta().ok ? "check" : "alert", 12),
                  meta().timedOut ? "timeout" : "exit " + meta().exitCode,
                  meta().ok ? "ok" : "error",
                )}
                {pill(icon("clock", 12), fmtMs(meta().execMs))}
                <Show when={pipelineParsed()}>
                  {(p) => (
                    <>
                      {pill(icon("lightning", 12), `${p().events.length} events`)}
                      {pill(icon("layers", 12), `${p().functions.length} fns`)}
                    </>
                  )}
                </Show>
                <span class="st-engine">Pipeline, {build()?.id}</span>
              </>
            )}
          </Match>
          <Match when={resultKind() === "internals" ? internals() : null}>
            {(model) => (
              <>
                {pill(
                  icon(model().ok ? "check" : "alert", 12),
                  model().ok ? `${model().bytecode.functions.length} fns` : "no bytecode",
                  model().ok ? "ok" : "error",
                )}
                {pill(icon("clock", 12), fmtMs(model().run.execMs))}
                {pill(icon("memory", 12), `${model().maps.transitions.length} maps`)}
                <span class="st-engine">V8 Internals, {build()?.id}</span>
              </>
            )}
          </Match>
          <Match when={resultKind() === "library" ? libRes() : null}>
            {(r) => (
              <>
                {pill(icon(r().ok ? "check" : "alert", 12), r().ok ? "ok" : r().timedOut ? "timeout" : "fail-closed", r().ok ? "ok" : "error")}
                {pill(icon("clock", 12), fmtMs(r().ms))}
                <span class="st-engine">Library, {libSel().size} loaded</span>
              </>
            )}
          </Match>
          <Match when={resultKind() === "diff" && cmp()}>
            {(d) => (
              <>
                {pill(icon("diff", 12), d().outputsMatch ? "outputs match" : "outputs differ", d().outputsMatch ? "ok" : "error")}
                {pill(
                  icon("clock", 12),
                  `${d().native.bench ? fmtNs(d().native.bench!.medianNsPerCall) : "—"} / ${d().wasm.bench ? fmtNs(d().wasm.bench!.medianNsPerCall) : "—"}`,
                )}
                <Show when={d().ratio != null}>{pill(icon("gauge", 12), `${d().ratio!.toFixed(1)}× slower`)}</Show>
              </>
            )}
          </Match>
        </Switch>
      </Show>
      <span class="spacer" />
      <span class="st-hint">
        <kbd class="kbd">{IS_MAC ? "⌘" : "Ctrl"}</kbd>
        <kbd class="kbd">↵</kbd>
        <span>Run</span>
      </span>
    </>
  );

  // ---------- tests ----------
  const ensureSuites = async () => {
    if (suitesLoaded) return;
    suitesLoaded = true;
    setSuites(await fetchSuites());
    loadTests("");
  };
  const loadTests = async (filter: string) => {
    setTests(null);
    setTests(await fetchTests(suite(), filter));
  };
  const openTest = async (name: string, andRun: boolean) => {
    const pr = await fetchTestProgram(suite(), name);
    if (pr.program && ed) {
      ed.setValue(pr.program);
      if (andRun) await run();
      else setTab("result");
    }
  };

  const onTabChange = (v: string) => {
    setTab(v);
    if (v === "tests") ensureSuites();
    if (v === "pipeline" && pipelinePreset() === "off" && !presetTouched) {
      setPipelinePresetSig("tier-up");
    }
  };

  const onTabKeyDown = (e: KeyboardEvent, idx: number) => {
    let next = idx;
    if (e.key === "ArrowRight") next = (idx + 1) % TABS.length;
    else if (e.key === "ArrowLeft") next = (idx - 1 + TABS.length) % TABS.length;
    else if (e.key === "Home") next = 0;
    else if (e.key === "End") next = TABS.length - 1;
    else return;
    e.preventDefault();
    onTabChange(TABS[next].id);
    const list = (e.currentTarget as HTMLElement).parentElement;
    const target = list?.querySelectorAll<HTMLButtonElement>('[role="tab"]')[next];
    target?.focus();
  };

  // ---------- splitter ----------
  let mainEl!: HTMLDivElement;
  const startDrag = (e: MouseEvent) => {
    e.preventDefault();
    document.body.style.cursor = "col-resize";
    const move = (ev: MouseEvent) => {
      const pct = Math.min(80, Math.max(20, (ev.clientX / mainEl.clientWidth) * 100));
      setEditorPct(pct);
      ed?.layout();
    };
    const up = () => {
      document.body.style.cursor = "";
      window.removeEventListener("mousemove", move);
      window.removeEventListener("mouseup", up);
    };
    window.addEventListener("mousemove", move);
    window.addEventListener("mouseup", up);
  };

  // ---------- panels ----------
  const consoleCount = () => hostRes()?.console.length ?? 0;
  const pipelineCount = () => {
    const p = pipelineParsed();
    if (!p) return 0;
    return p.stageCounts.timeline + p.stageCounts.bytecode + p.stageCounts.maglev + p.stageCounts.turboshaft + p.stageCounts.code;
  };

  const ErrorBox = (p: { error: SErr }) => (
    <div class="error-box">
      <div class="error-head">
        {icon("alert", 15)}
        <span>
          {p.error.name}: {p.error.message}
        </span>
      </div>
      <Show when={p.error.stack}>
        <pre class="error-stack">{p.error.stack}</pre>
      </Show>
    </div>
  );

  const Bench = (p: { b: NonNullable<RunResult["bench"]> }) => {
    const cell = (label: string, val: string, big = false) => (
      <div class={"bench-cell" + (big ? " big" : "")}>
        <div class="bench-val">{val}</div>
        <div class="bench-label">{label}</div>
      </div>
    );
    return (
      <div class="bench">
        {cell("ops / sec", Math.round(p.b.opsPerSec).toLocaleString(), true)}
        {cell("mean", fmtNs(p.b.meanNs))}
        {cell("median", fmtNs(p.b.medianNs))}
        {cell("min", fmtNs(p.b.minNs))}
        {cell("p95", fmtNs(p.b.p95Ns))}
        {cell("calls", p.b.totalCalls.toLocaleString())}
      </div>
    );
  };

  const Msg = (p: { kind: "warn" | "info"; title: string; body: string }) => (
    <div class={"msg-banner " + p.kind}>
      {icon(p.kind === "warn" ? "warn" : "info", 16)}
      <div class="c g2">
        <div class={"msg-title" + (p.kind === "warn" ? " tone-warn" : "")}>{p.title}</div>
        <div class="msg-body lines">{p.body}</div>
      </div>
    </div>
  );

  const WasmNote = () => (
    <div class="wasm-banner">
      {icon("info", 14)}
      <div class="c g2">
        <span>Executed inside an &lt;iframe sandbox="allow-scripts"&gt; (opaque origin) hosting the real V8→wasm build</span>
        <span class="dimmer">Guest JS is passed via V8PG_SOURCE and its result is the RESULT print</span>
      </div>
    </div>
  );

  const WasmView = (p: { r: WasmSandboxResult }) => {
    const parsed = () => pipelineParsed();
    const hasTrace = () => Boolean(parsed()?.hasTraceData);
    const displayStdout = () => (hasTrace() && !showRawInResult() ? parsed()!.userStdout : p.r.stdout);
    return (
      <>
        <WasmNote />
        <Show when={p.r.output.trim()}>
          <div class="result-block">
            <div class="result-label">⟶ RESULT</div>
            <div class="wasm-result v-num">{p.r.output}</div>
          </div>
        </Show>
        <div class="bench">
          <div class="bench-cell big">
            <div class="bench-val">{fmtMs(p.r.execMs)}</div>
            <div class="bench-label">execution (wall clock)</div>
          </div>
          <div class="bench-cell">
            <div class="bench-val">{fmtMs(p.r.instMs)}</div>
            <div class="bench-label">V8 boot / instantiate</div>
          </div>
          <div class="bench-cell">
            <div class="bench-val">exit {p.r.exitCode}</div>
            <div class="bench-label">main() status</div>
          </div>
        </div>
        <Show when={hasTrace()}>
          <div class="pipe-result-bridge">
            {icon("pipeline", 13)}
            <span>
              Separated {parsed()!.stageCounts.rawLines} V8 trace lines ({parsed()!.events.length} events,{" "}
              {parsed()!.functions.length} functions)
            </span>
            <span class="spacer" />
            <button
              type="button"
              class={"btn sm ghost pipe-mini-btn" + (showRawInResult() ? " is-on" : "")}
              onClick={() => setShowRawInResult(!showRawInResult())}
            >
              <span>{showRawInResult() ? "Hide raw trace" : "Show raw trace"}</span>
            </button>
            <button type="button" class="btn sm ghost pipe-mini-btn" onClick={() => onTabChange("pipeline")}>
              {icon("arrow-up-right", 12)}
              <span>Pipeline Inspector</span>
            </button>
          </div>
        </Show>
        <Show when={displayStdout().trim()}>
          <div class="io-label">{hasTrace() && !showRawInResult() ? "stdout (user output)" : "stdout"}</div>
          <pre class="io-pre">{displayStdout()}</pre>
        </Show>
        <Show when={p.r.stderr.trim()}>
          <div class="io-label err">stderr</div>
          <pre class="io-pre err">{p.r.stderr}</pre>
        </Show>
      </>
    );
  };

  const PipelinePanel = () => (
    <Show when={ready()} fallback={<Spinner label="Starting editor" />}>
      <PipelineInspector
        preset={pipelinePreset()}
        onPresetChange={setPipelinePreset}
        traceGc={traceGc()}
        onTraceGcChange={setTraceGc}
        activeFlags={activePipelineFlags()}
        engine={engine()}
        hasBuild={Boolean(build())}
        buildId={build()?.id}
        running={running()}
        runMeta={pipelineMeta()}
        parsed={pipelineParsed()}
        onRunPipeline={runPipelineNow}
        onLoadSample={() => loadSample("jit-tierup")}
        onOpenBuildTab={() => onTabChange("build")}
      />
    </Show>
  );

  const LibraryPanel = () => (
    <div class="lib-panel">
      <div class="lib-note">
        {icon("info", 14)}
        <div class="c g4">
          <div class="lib-note-title">Importing works, execution needs the v8_capi wasm build (not built in this tree)</div>
          <div class="lib-note-body c g4">
            <span>
              Check a package to dynamically <code>import()</code> its subpath and expose its exports in the run scope
            </span>
            <span>
              Calls that reach the core engine (<code>new ShadowRealm().evaluate(code)</code>, <code>new Compartment().evaluate(code)</code>,{" "}
              <code>JSEvaluateScript()</code>) fail closed because <code>@browser-ports/v8-wasm</code> needs <code>init()</code> and{" "}
              <code>dist/v8.wasm</code>
            </span>
            <span>Missing-binding errors are surfaced verbatim, never faked</span>
          </div>
        </div>
      </div>

      <div class="lib-checks">
        <For each={LIBRARIES}>
          {(m) => {
            const checked = () => libSel().has(m.id);
            const info = () => libInfo()[m.id];
            return (
              <div class={"lib-card group" + (checked() ? " on" : "")}>
                <label class="lib-check">
                  <input type="checkbox" checked={checked()} onChange={(e) => toggleLib(m.id, e.currentTarget.checked)} />
                  <span class="lib-name">{m.label}</span>
                  <code class="lib-sub">{m.subpath}</code>
                </label>
                <div class="lib-blurb">{m.blurb}</div>
                <Show when={checked()}>
                  <div class="lib-exposes">
                    In scope as <b>{m.exposes}</b>
                  </div>
                  <Show when={info()?.loading}>
                    <span class="xs dimmer r g6">
                      <span class="spin" aria-hidden="true" />
                      Importing
                    </span>
                  </Show>
                  <Show when={info() && !info()!.loading && info()!.error}>
                    <div class="lib-err">
                      {icon("alert", 12)} Import error: {info()!.error}
                    </div>
                  </Show>
                  <Show when={info() && !info()!.loading && !info()!.error && info()!.exports.length}>
                    <div class="lib-syms">
                      <For each={info()!.exports}>{(s) => <span class="tag">{s}</span>}</For>
                    </div>
                  </Show>
                </Show>
              </div>
            );
          }}
        </For>
      </div>

      <Show when={libSel().size === 0}>
        <div class="muted">No packages checked, tick one or more above, write code that uses its exports, and press Run</div>
      </Show>

      <Show when={libRes()}>
        {(r) => (
          <div class="lib-result">
            <Show when={r().isError && r().error}>
              <ErrorBox error={r().error!} />
            </Show>
            <Show when={!r().isError && r().result}>
              <div class="result-block">
                <div class="result-label">⟶ result</div>
                <Inspector node={r().result!} />
              </div>
            </Show>
            <Show when={r().console.length}>
              <div class="io-label">console</div>
              <div class="lib-console">
                <For each={r().console}>
                  {(ev) => (
                    <div class={"log-row log-" + ev.level} style={{ "padding-left": 8 + ev.group * 14 + "px" }}>
                      <For each={ev.args}>
                        {(a, i) => (
                          <>
                            <Show when={i()}>{" "}</Show>
                            <ConsoleArg node={a} />
                          </>
                        )}
                      </For>
                    </div>
                  )}
                </For>
              </div>
            </Show>
          </div>
        )}
      </Show>
    </div>
  );

  const ResultPanel = () => (
    <Show
      when={ready()}
      fallback={editorError() ? <Msg kind="warn" title="Editor failed to load" body={editorError()!} /> : <Spinner label="Starting editor" />}
    >
      <Show when={engine() === "library"} fallback={<StandardResult />}>
        <LibraryPanel />
      </Show>
    </Show>
  );

  const StandardResult = () => (
    <Show when={resultKind() !== "none"} fallback={<div class="muted">Run to evaluate</div>}>
      <Show when={resultKind() === "wasm" || resultKind() === "pipeline"}>
        <Show
          when={wasmRes()}
          fallback={<Spinner label={build() ? `Instantiating ${build()!.id} (${fmtBytes(build()!.wasmSize)})` : "No build available"} />}
        >
          {(r) => <WasmView r={r()} />}
        </Show>
      </Show>
      <Show when={resultKind() === "bench" && hostRes()?.bench}>
        <Bench b={hostRes()!.bench!} />
      </Show>
      <Show when={resultKind() === "host"}>
        {(() => {
          const r = hostRes();
          if (!r) return null;
          return (
            <>
              <Show when={r.timedOut}>
                <Msg kind="warn" title="Timed out" body={r.error?.message || ""} />
              </Show>
              <Show when={r.isError && r.error}>
                <ErrorBox error={r.error!} />
              </Show>
              <Show when={!r.isError && r.result}>
                <div class="result-block">
                  <div class="result-label">⟶ result</div>
                  <Inspector node={r.result!} />
                </div>
              </Show>
              <Show when={r.globalsAdded && r.globalsAdded.length}>
                <div class="globals">
                  <span class="globals-label">globals + </span>
                  <span class="globals-list">{r.globalsAdded!.join(", ")}</span>
                </div>
              </Show>
            </>
          );
        })()}
      </Show>
    </Show>
  );

  const InternalsPanel = () => (
    <Show when={ready()} fallback={<Spinner label="Starting editor" />}>
      <Show
        when={resultKind() === "internals"}
        fallback={
          <div class="muted">
            Switch the engine to <b>Internals</b> and press Run to disassemble guest JS through the real V8→wasm build (Ignition bytecode, source↔bytecode, the bytecode→wasm-handler pipeline, and hidden-class transitions)
          </div>
        }
      >
        <Show
          when={internals()}
          fallback={<Spinner label={build() ? `Running ${build()!.id} with --print-bytecode and --log-maps` : "No build available"} />}
        >
          {(model) => <Internals model={model()} />}
        </Show>
      </Show>
    </Show>
  );

  const ConsolePanel = () => {
    const events = () => hostRes()?.console ?? [];
    return (
      <Show when={events().length} fallback={<div class="muted">Console is empty</div>}>
        <For each={events()}>
          {(ev) => (
            <div class={"log-row log-" + ev.level} style={{ "padding-left": 8 + ev.group * 14 + "px" }}>
              <Show when={ev.level === "error"}>
                <span class="log-ic">{icon("alert", 12)}</span>
              </Show>
              <Show when={ev.level === "warn"}>
                <span class="log-ic">{icon("warn", 12)}</span>
              </Show>
              <For each={ev.args}>
                {(a, i) => (
                  <>
                    <Show when={i()}>{" "}</Show>
                    <ConsoleArg node={a} />
                  </>
                )}
              </For>
            </div>
          )}
        </For>
      </Show>
    );
  };

  const MemoryPanel = () => {
    const m = () => hostRes()?.memory;
    return (
      <Show
        when={m() && m()!.usedJSHeapSize != null}
        fallback={<div class="muted">performance.memory unavailable (V8 heap stats need a Chromium host)</div>}
      >
        <div class="mem-grid">
          <div class="mem-cell">
            <div class="mem-val">{fmtBytes(m()!.usedJSHeapSize)}</div>
            <div class="mem-label">used heap</div>
          </div>
          <div class="mem-cell">
            <div class="mem-val">{fmtBytes(m()!.totalJSHeapSize)}</div>
            <div class="mem-label">total heap</div>
          </div>
          <div class="mem-cell">
            <div class="mem-val">{fmtBytes(m()!.jsHeapSizeLimit)}</div>
            <div class="mem-label">heap limit</div>
          </div>
          <div class="mem-cell">
            <div class="mem-val">
              {m()!.deltaUsed != null ? (m()!.deltaUsed! >= 0 ? "+" : "−") + fmtBytes(Math.abs(m()!.deltaUsed!)) : "—"}
            </div>
            <div class="mem-label">Δ used (run)</div>
          </div>
        </div>
      </Show>
    );
  };

  const DiffPanel = () => (
    <Show when={cmp()} fallback={<div class="muted">Run in Diff mode to compare native JS against V8-wasm</div>}>
      {(d) => {
        const nb = d().native.bench;
        const wb = d().wasm.bench;
        const col = (label: string, ic: string, bench: typeof nb, err: string | null, extra?: JSX.Element) => (
          <div class="diff-col group">
            <div class="diff-head">
              {icon(ic, 14)}
              <span>{label}</span>
            </div>
            <div class="diff-body">
              <Show when={err}>
                <ErrorBox error={{ name: "Error", message: err! } as SErr} />
              </Show>
              <Show when={bench && !bench.error} fallback={<div class="muted">{bench?.error || "No result"}</div>}>
                <div class="result-block">
                  <div class="result-label">⟶ output</div>
                  <div class="wasm-result v-num">{bench!.output}</div>
                </div>
                <div class="bench">
                  <div class="bench-cell big">
                    <div class="bench-val">{fmtNs(bench!.medianNsPerCall)}</div>
                    <div class="bench-label">median / call</div>
                  </div>
                  <div class="bench-cell">
                    <div class="bench-val">{fmtNs(bench!.minNsPerCall)}</div>
                    <div class="bench-label">min</div>
                  </div>
                  <div class="bench-cell">
                    <div class="bench-val">{Math.round(1e9 / bench!.medianNsPerCall).toLocaleString()}</div>
                    <div class="bench-label">ops / sec</div>
                  </div>
                </div>
                {extra}
              </Show>
            </div>
          </div>
        );
        return (
          <>
            <div class="diff-grid">
              {col("Native JS (sandbox)", "cpu", nb, d().native.result.isError ? d().native.result.error : null)}
              {col(
                "V8-wasm (sandbox)",
                "boxes",
                wb,
                d().wasm.result.isError ? d().wasm.result.stderr || "wasm run failed" : null,
                <div class="bench" style={{ "margin-top": "8px" }}>
                  <div class="bench-cell">
                    <div class="bench-val">{fmtMs(d().wasm.result.instMs)}</div>
                    <div class="bench-label">V8 boot</div>
                  </div>
                </div>,
              )}
            </div>
            <div class={"diff-verdict" + (d().outputsMatch ? " match" : "")}>
              {d().outputsMatch ? icon("check", 14) : icon("diff", 14)}
              <span>
                {d().outputsMatch ? "Outputs match" : "Outputs differ"}
                {d().ratio != null ? `, V8-wasm is ${d().ratio!.toFixed(1)}× slower than native (median/call)` : ""}
              </span>
            </div>
          </>
        );
      }}
    </Show>
  );

  const TestsPanel = () => (
    <Show when={suites().length} fallback={<Spinner label="Reading suites" />}>
      <div class="tests-head">
        <select
          class="st-select"
          name="test-suite"
          aria-label="Test suite"
          value={suite()}
          onChange={(e) => {
            setSuite(e.currentTarget.value);
            loadTests("");
          }}
        >
          <For each={suites()}>
            {(s) => (
              <option value={s.id} disabled={!s.available}>
                {s.label}
                {s.available ? ` (${s.count}${s.count >= 400 ? "+" : ""})` : " — n/a"}
              </option>
            )}
          </For>
        </select>
        <input
          class="test-filter"
          name="test-filter"
          aria-label="Filter tests"
          placeholder="Filter tests"
          onInput={(e) => debounceFilter(e.currentTarget.value)}
        />
      </div>
      <Show when={tests()} fallback={<Spinner label="Loading tests" />}>
        {(t) => (
          <Show when={t().available} fallback={<div class="muted">Suite not checked out</div>}>
            <Show when={t().tests.length} fallback={<div class="muted">No matches</div>}>
              <div class="test-list">
                <For each={t().tests}>
                  {(test) => (
                    <div class="test-row">
                      <span class="test-name">{test.name}</span>
                      <span class="test-size">{fmtBytes(test.size)}</span>
                      <button type="button" class="test-open" onClick={() => openTest(test.name, false)}>
                        Load
                      </button>
                      <button type="button" class="test-run" aria-label={`Run ${test.name}`} onClick={() => openTest(test.name, true)}>
                        {icon("play", 13)}
                      </button>
                    </div>
                  )}
                </For>
                <Show when={t().truncated}>
                  <div class="muted">List truncated, refine the filter</div>
                </Show>
              </div>
            </Show>
          </Show>
        )}
      </Show>
    </Show>
  );

  let filterTimer: number;
  const debounceFilter = (v: string) => {
    clearTimeout(filterTimer);
    filterTimer = window.setTimeout(() => loadTests(v), 200);
  };

  const BuildPanel = () => (
    <Show
      when={builds().length}
      fallback={<Msg kind="warn" title="No wasm build found" body={'Searched out/\nBuild v8_hello_world for target_os="web"'} />}
    >
      <div class="build-select">
        <For each={builds()}>
          {(bld) => (
            <button
              type="button"
              class={"build-card group" + (bld === build() ? " sel" : "")}
              aria-pressed={bld === build()}
              onClick={() => {
                setBuild(bld);
                localStorage.setItem("v8pg.build", bld.id);
              }}
            >
              <div class="bc-id">{bld.id}</div>
              <Kv k="target" v={bld.browser ? "browser (web)" : "node-only"} />
              <Kv k="v8-wasm size" v={fmtBytes(bld.wasmSize)} />
              <Kv k="built" v={`${fmtDate(bld.builtAt)}, ${timeAgo(bld.builtAt)}`} />
              <Kv k="build time" v={bld.buildDurationMs ? (bld.buildDurationMs / 1000).toFixed(1) + " s" : "—"} />
              <Kv k="embedded.wasm" v={fmtBytes(bld.embeddedSize)} />
              <Kv k="snapshot" v={fmtBytes(bld.snapshotSize)} />
              <Kv k="icu" v={fmtBytes(bld.icuSize)} />
              <Kv k="mksnapshot.wasm" v={fmtBytes(bld.mksnapshotSize)} />
              <Kv k="glue" v={fmtBytes(bld.glueSize)} />
            </button>
          )}
        </For>
      </div>
    </Show>
  );

  const Kv = (p: { k: string; v: string }) => (
    <div class="kv">
      <span class="kv-k">{p.k}</span>
      <span class="kv-v">{p.v}</span>
    </div>
  );

  const BuildBanner = () => (
    <Show
      when={build()}
      fallback={
        <>
          {icon("alert", 13)}
          <span class="tone-warn">No V8-wasm build</span>
        </>
      }
    >
      {(b) => (
        <>
          {icon("boxes", 13)}
          <span class="bb-name">v8-wasm</span>
          <span class="bb-size">{fmtBytes(b().wasmSize)}</span>
          <span class="bb-time">{timeAgo(b().builtAt)}</span>
        </>
      )}
    </Show>
  );

  // ---------- render ----------
  return (
    <div class="app">
      <header class="topbar">
        <div class="topbar-brand">
          <span class="brand-mark" aria-hidden="true">
            V8
          </span>
          <span class="brand-title">Playground</span>
        </div>

        <button type="button" class="btn primary sm btn-run" disabled={running()} onClick={() => run()}>
          <Show when={running()} fallback={icon("play-fill", 13)}>
            <span class="spin spin-on-accent" aria-hidden="true" />
          </Show>
          <span>{running() ? "Running" : "Run"}</span>
        </button>

        <select
          class="st-select sample-sel"
          name="v8-sample"
          aria-label="V8 sample"
          value={sample()}
          onChange={(e) => loadSample(e.currentTarget.value)}
        >
          <option value="" disabled>
            V8 sample
          </option>
          <For each={SAMPLES}>{(s) => <option value={s.id}>{s.title}</option>}</For>
        </select>

        <div class="seg sm" role="group" aria-label="Execution engine">
          <For
            each={
              [
                ["host", "Host V8", "cpu"],
                ["wasm", "V8-wasm", "boxes"],
                ["pipeline", "Pipeline", "pipeline"],
                ["diff", "Diff", "diff"],
                ["internals", "Internals", "layers"],
                ["library", "Library", "library"],
              ] as [EngineMode, string, string][]
            }
          >
            {([m, label, ic]) => (
              <Tip
                label={engineTip(m)}
                class={engine() === m ? "is-active" : ""}
                aria-pressed={engine() === m}
                onClick={() => setEngine(m)}
              >
                {icon(ic, 13)}
                <span>{label}</span>
              </Tip>
            )}
          </For>
        </div>

        <div class="toolbar-actions">
          <Tip label="Benchmark (host)" class="btn sm sq ghost" onClick={() => run("bench")}>
            {icon("gauge", 14)}
          </Tip>
          <Tip label="Format code" class="btn sm sq ghost" onClick={() => ed?.format()}>
            {icon("format", 14)}
          </Tip>
          <Tip label="Clear output" class="btn sm sq ghost" onClick={clearOutput}>
            {icon("eraser", 14)}
          </Tip>
          <Tip label="Copy share link" class="btn sm sq ghost" onClick={share}>
            {icon("share", 14)}
          </Tip>
        </div>

        <div class="spacer" />

        <button type="button" class={"build-banner" + (build() ? "" : " is-warn")} onClick={() => onTabChange("build")}>
          <BuildBanner />
        </button>

        <ThemePicker flavor={flavor()} accent={accent()} onFlavorChange={handleFlavorChange} onAccentChange={handleAccentChange} />
      </header>

      <div class="main" ref={mainEl}>
        <div class="editor-pane" style={{ flex: `0 0 ${editorPct()}%` }}>
          <Editor
            initial={loadInitialCode()}
            onReady={onEditorReady}
            onRun={() => run()}
            onError={(e) => setEditorError(String((e as Error)?.message || e))}
          />
        </div>
        <div class="splitter" role="separator" aria-orientation="vertical" aria-label="Resize panes" onMouseDown={startDrag} />
        <div class="output-pane" style={{ flex: `1 1 ${100 - editorPct()}%` }}>
          <div class="tabs-root">
            <div class="libtabs">
              <div class="libtabs-list" role="tablist" aria-label="Output panels">
                <For each={TABS}>
                  {(t, idx) => {
                    const selected = () => tab() === t.id;
                    return (
                      <button
                        type="button"
                        id={`tab-${t.id}`}
                        role="tab"
                        aria-selected={selected()}
                        aria-controls={`panel-${t.id}`}
                        tabIndex={selected() ? 0 : -1}
                        class="libtab"
                        onClick={() => onTabChange(t.id)}
                        onKeyDown={(e) => onTabKeyDown(e, idx())}
                      >
                        {icon(t.icon, 13)}
                        <span>{t.label}</span>
                        <Show when={t.id === "console" && consoleCount() > 0}>
                          <span class="n">{consoleCount()}</span>
                        </Show>
                        <Show when={t.id === "pipeline" && pipelineCount() > 0}>
                          <span class="n">{pipelineCount()}</span>
                        </Show>
                        <Show when={selected()}>
                          <span class="libtab-bar" aria-hidden="true" />
                        </Show>
                      </button>
                    );
                  }}
                </For>
              </div>
            </div>
            <div class="tab-panels">
              <div id="panel-result" role="tabpanel" aria-labelledby="tab-result" class="tab-panel" hidden={tab() !== "result"}>
                <ResultPanel />
              </div>
              <div id="panel-pipeline" role="tabpanel" aria-labelledby="tab-pipeline" class="tab-panel pipe-tab-panel" hidden={tab() !== "pipeline"}>
                <PipelinePanel />
              </div>
              <div id="panel-internals" role="tabpanel" aria-labelledby="tab-internals" class="tab-panel" hidden={tab() !== "internals"}>
                <InternalsPanel />
              </div>
              <div id="panel-console" role="tabpanel" aria-labelledby="tab-console" class="tab-panel" hidden={tab() !== "console"}>
                <ConsolePanel />
              </div>
              <div id="panel-diff" role="tabpanel" aria-labelledby="tab-diff" class="tab-panel" hidden={tab() !== "diff"}>
                <DiffPanel />
              </div>
              <div id="panel-memory" role="tabpanel" aria-labelledby="tab-memory" class="tab-panel" hidden={tab() !== "memory"}>
                <MemoryPanel />
              </div>
              <div id="panel-tests" role="tabpanel" aria-labelledby="tab-tests" class="tab-panel" hidden={tab() !== "tests"}>
                <TestsPanel />
              </div>
              <div id="panel-build" role="tabpanel" aria-labelledby="tab-build" class="tab-panel" hidden={tab() !== "build"}>
                <BuildPanel />
              </div>
            </div>
          </div>
        </div>
      </div>

      <footer class="statusbar">
        <StatusBar />
      </footer>
    </div>
  );

  function clearOutput() {
    setHostRes(null);
    setWasmRes(null);
    setCmp(null);
    setInternals(null);
    setPipelineParsed(null);
    setPipelineMeta(null);
    setShowRawInResult(false);
    setLibRes(null);
    setResultKind("none");
    setFlash(null);
    ed?.clearMarkers();
  }
}

function engineTip(m: EngineMode): string {
  return m === "host"
    ? "Run in this page's V8"
    : m === "wasm"
      ? "Run in our compiled V8→wasm build"
      : m === "pipeline"
        ? "Trace Ignition, Maglev, Turboshaft, and emitted code in V8→wasm"
        : m === "diff"
          ? "Run both and compare"
          : m === "internals"
            ? "Disassemble Ignition bytecode and hidden classes from the real V8→wasm build"
            : "Load @browser-ports/v8-wasm subpaths (ShadowRealm, JSC, SES) and experiment with their API";
}
