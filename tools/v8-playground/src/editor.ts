// Monaco editor, fully resolved + bundled by Vite (workers via ?worker, no CDN).
// Syntax highlighting comes from Shiki TextMate grammars themed with all 4
// Catppuccin flavours, bridged into Monaco via @shikijs/monaco.
// The TypeScript language service still drives diagnostics and completions.
import * as monaco from "monaco-editor";
import { shikiToMonaco } from "@shikijs/monaco";
import { createHighlighterCore } from "shiki/core";
import { createJavaScriptRegexEngine } from "shiki/engine/javascript";
import langJavascript from "@shikijs/langs/javascript";
import langTypescript from "@shikijs/langs/typescript";
import langJson from "@shikijs/langs/json";
import themeMocha from "@shikijs/themes/catppuccin-mocha";
import themeMacchiato from "@shikijs/themes/catppuccin-macchiato";
import themeFrappe from "@shikijs/themes/catppuccin-frappe";
import themeLatte from "@shikijs/themes/catppuccin-latte";
import editorWorker from "monaco-editor/esm/vs/editor/editor.worker?worker";
import tsWorker from "monaco-editor/esm/vs/language/typescript/ts.worker?worker";
import jsonWorker from "monaco-editor/esm/vs/language/json/json.worker?worker";
import { shikiTheme, onFlavorChange } from "./theme";
import type { SErr } from "./lib/types";

(globalThis as typeof globalThis & { MonacoEnvironment?: monaco.Environment }).MonacoEnvironment = {
  getWorker(_id, label) {
    if (label === "json") return new jsonWorker();
    if (label === "typescript" || label === "javascript") return new tsWorker();
    return new editorWorker();
  },
};

interface TsContribution {
  javascriptDefaults: {
    setDiagnosticsOptions(o: { noSemanticValidation?: boolean; noSyntaxValidation?: boolean; noSuggestionDiagnostics?: boolean }): void;
  };
}

export interface EditorHandle {
  editor: monaco.editor.IStandaloneCodeEditor;
  getValue(): string;
  setValue(v: string): void;
  setMarkers(errors: SErr[]): void;
  clearMarkers(): void;
  format(): void;
  onRun(cb: () => void): void;
  layout(): void;
}

const OWNER = "v8pg";

export async function createEditor(el: HTMLElement, initial: string): Promise<EditorHandle> {
  const highlighter = await createHighlighterCore({
    themes: [themeMocha, themeMacchiato, themeFrappe, themeLatte],
    langs: [langJavascript, langTypescript, langJson],
    engine: createJavaScriptRegexEngine(),
  });

  for (const id of ["javascript", "typescript", "json"]) monaco.languages.register({ id });
  shikiToMonaco(highlighter, monaco);

  // monaco-editor 0.55 deprecated the aggregated `languages.typescript` barrel
  // (typed as a `{ deprecated: true }` stub) though it still works at runtime.
  // Keep syntax diagnostics; drop semantic ones so legitimate playground code
  // (top-level await, runtime-injected globals) is not flagged.
  const tsLanguages = (monaco.languages as unknown as { typescript?: TsContribution }).typescript;
  tsLanguages?.javascriptDefaults.setDiagnosticsOptions({ noSemanticValidation: true, noSyntaxValidation: false, noSuggestionDiagnostics: true });

  const model = monaco.editor.createModel(initial, "javascript", monaco.Uri.file("playground.js"));
  const editor = monaco.editor.create(el, {
    model,
    theme: shikiTheme(),
    automaticLayout: true,
    fontSize: 13,
    lineHeight: 20,
    fontFamily: '"Ioskeley Mono", ui-monospace, SFMono-Regular, Menlo, monospace',
    fontLigatures: true,
    minimap: { enabled: false },
    lineNumbers: "on",
    wordWrap: "off",
    padding: { top: 14, bottom: 14 },
    scrollBeyondLastLine: false,
    smoothScrolling: true,
    cursorBlinking: "smooth",
    cursorSmoothCaretAnimation: "on",
    renderLineHighlight: "all",
    roundedSelection: true,
    scrollbar: { verticalScrollbarSize: 10, horizontalScrollbarSize: 10, useShadows: false },
    fixedOverflowWidgets: true,
    overviewRulerBorder: false,
    guides: { indentation: false },
    bracketPairColorization: { enabled: true },
  });

  onFlavorChange((f) => monaco.editor.setTheme(shikiTheme(f)));

  let runCb: (() => void) | null = null;
  editor.addCommand(monaco.KeyMod.CtrlCmd | monaco.KeyCode.Enter, () => runCb?.());

  return {
    editor,
    getValue: () => editor.getValue(),
    setValue: (v) => editor.setValue(v),
    setMarkers(errors) {
      monaco.editor.setModelMarkers(
        model,
        OWNER,
        errors
          .filter((e) => e.line)
          .map((e) => ({
            severity: monaco.MarkerSeverity.Error,
            message: `${e.name}: ${e.message}`,
            startLineNumber: e.line!,
            startColumn: e.column || 1,
            endLineNumber: e.line!,
            endColumn: (e.column || 1) + 1,
          })),
      );
    },
    clearMarkers() {
      monaco.editor.setModelMarkers(model, OWNER, []);
    },
    format() {
      editor.getAction("editor.action.formatDocument")?.run();
    },
    onRun(cb) {
      runCb = cb;
    },
    layout() {
      editor.layout();
    },
  };
}
