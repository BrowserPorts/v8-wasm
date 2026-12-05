#!/usr/bin/env bun
/**
 * Deterministic TypeDoc JSON -> Fumadocs MDX generator for @browser-ports/v8-wasm.
 *
 * Reads `.typedoc/api.json` (produced by `typedoc --options typedoc.json`) and
 * `gen_coverage_report.json`, and emits structured, MDX-safe Fumadocs API reference
 * pages under `content/docs/api/`.
 */

import { mkdirSync, readFileSync, rmSync, writeFileSync, existsSync } from "node:fs";
import { dirname, join, resolve } from "node:path";

// TypeDoc ReflectionKind bitmask constants (typedoc 0.28)
const KIND = {
  Module: 2,
  Namespace: 4,
  Enum: 8,
  EnumMember: 16,
  Variable: 32,
  Function: 64,
  Class: 128,
  Interface: 256,
  Constructor: 512,
  Property: 1024,
  Method: 2048,
  CallSignature: 4096,
  IndexSignature: 8192,
  ConstructorSignature: 16384,
  Parameter: 32768,
  TypeLiteral: 65536,
  TypeParameter: 131072,
  Accessor: 262144,
  GetSignature: 524288,
  SetSignature: 1048576,
  TypeAlias: 2097152,
  Reference: 4194304,
} as const;

interface CommentPart {
  kind: "text" | "code" | "inline-tag";
  text: string;
  tag?: string;
  target?: number | string;
}

interface CommentTag {
  tag: string;
  name?: string;
  content: CommentPart[];
}

interface Comment {
  summary?: CommentPart[];
  blockTags?: CommentTag[];
}

interface TypeNode {
  type: string;
  name?: string;
  value?: unknown;
  operator?: string;
  target?: TypeNode | number | { qualifiedName?: string; packageName?: string };
  elementType?: TypeNode;
  types?: TypeNode[];
  elements?: TypeNode[];
  typeArguments?: TypeNode[];
  declaration?: Reflection;
  queryType?: TypeNode;
  objectType?: TypeNode;
  indexType?: TypeNode;
  checkType?: TypeNode;
  extendsType?: TypeNode;
  trueType?: TypeNode;
  falseType?: TypeNode;
  parameter?: string;
  parameterType?: TypeNode;
  templateType?: TypeNode;
  element?: TypeNode;
  head?: string;
  tail?: [TypeNode, string][];
  asserts?: boolean;
  targetType?: TypeNode;
}

interface Reflection {
  id: number;
  name: string;
  kind: number;
  flags?: {
    isStatic?: boolean;
    isOptional?: boolean;
    isReadonly?: boolean;
    isConst?: boolean;
    isRest?: boolean;
    isAbstract?: boolean;
    isPrivate?: boolean;
    isProtected?: boolean;
  };
  comment?: Comment;
  children?: Reflection[];
  signatures?: Reflection[];
  indexSignature?: Reflection;
  getSignature?: Reflection;
  setSignature?: Reflection;
  parameters?: Reflection[];
  typeParameters?: Reflection[];
  type?: TypeNode;
  extendedTypes?: TypeNode[];
  implementedTypes?: TypeNode[];
  inheritedFrom?: { name?: string };
  overwrites?: { name?: string };
  defaultValue?: string;
  sources?: { fileName: string; line: number; character: number }[];
}

interface CoverageReport {
  total_classes: number;
  total_enums: number;
  bound_methods: number;
  skipped_methods: number;
  total_exports: number;
  coverage_pct: number;
  upstream_docs?: {
    classes_documented: number;
    classes_total: number;
    classes_pct: number;
    enums_documented: number;
    enums_total: number;
    enums_pct: number;
    enum_members_documented: number;
    enum_members_total: number;
    enum_members_pct: number;
    methods_documented: number;
    methods_total: number;
    methods_pct: number;
  };
}

// Parse CLI args
function parseArgs(argv: string[]) {
  const pkgRoot = resolve(dirname(new URL(import.meta.url).pathname), "..");
  let input = join(pkgRoot, ".typedoc", "api.json");
  const docsRoot = process.env.V8_WASM_DOCS_DIR
    ? resolve(process.env.V8_WASM_DOCS_DIR)
    : resolve(pkgRoot, "../../../v8-wasm-docs");
  let out = join(docsRoot, "content", "docs", "api");
  let report = join(pkgRoot, "gen_coverage_report.json");
  for (let i = 2; i < argv.length; i++) {
    if (argv[i] === "--input" && argv[i + 1]) input = resolve(argv[++i]);
    else if (argv[i] === "--out" && argv[i + 1]) out = resolve(argv[++i]);
    else if (argv[i] === "--report" && argv[i + 1]) report = resolve(argv[++i]);
  }
  return { input, out, report };
}

/**
 * Escapes prose text so MDX v3 never interprets `{...}` as JSX expressions or
 * `<Tag>` / `<!-- -->` as JSX/HTML elements.
 */
function escapeMdxText(text: string): string {
  // Remove HTML comments if any leaked from C++ docs
  let out = text.replace(/<!--[\s\S]*?-->/g, "");
  // Escape curly braces (MDX expressions) and angle brackets (MDX JSX tags / <= operators)
  out = out.replace(/\{/g, "\\{").replace(/\}/g, "\\}").replace(/</g, "&lt;");
  return out;
}

/**
 * Renders TypeDoc comment parts cleanly to MDX-safe Markdown.
 * `code` parts already contain backticks or fenced blocks and are emitted verbatim.
 */
function renderCommentParts(parts?: CommentPart[]): string {
  if (!parts || parts.length === 0) return "";
  const chunks: string[] = [];
  for (const p of parts) {
    if (p.kind === "code") {
      chunks.push(p.text);
    } else if (p.kind === "inline-tag") {
      // Render {@link Foo} as `Foo`
      const label = p.text.trim();
      chunks.push(label ? `\`${label}\`` : "");
    } else {
      chunks.push(escapeMdxText(p.text));
    }
  }
  return chunks
    .join("")
    .replace(/\r\n/g, "\n")
    .trim();
}

function renderComment(comment?: Comment, indent = ""): string {
  if (!comment) return "";
  const blocks: string[] = [];
  const summary = renderCommentParts(comment.summary);
  if (summary) blocks.push(summary);

  for (const tag of comment.blockTags ?? []) {
    const body = renderCommentParts(tag.content);
    if (!body) continue;
    if (tag.tag === "@remarks") {
      blocks.push(body);
    } else if (tag.tag === "@returns") {
      blocks.push(`**Returns:** ${body}`);
    } else if (tag.tag === "@throws") {
      blocks.push(`**Throws:** ${body}`);
    } else if (tag.tag === "@example") {
      blocks.push(`**Example:**\n\n${body}`);
    } else if (tag.tag === "@deprecated") {
      blocks.push(`**Deprecated:** ${body}`);
    }
  }

  const joined = blocks.join("\n\n").trim();
  if (!indent || !joined) return joined;
  return joined
    .split("\n")
    .map((line) => (line.trim() ? `${indent}${line}` : ""))
    .join("\n");
}

function renderType(t?: TypeNode): string {
  if (!t) return "unknown";
  switch (t.type) {
    case "intrinsic":
      return t.name ?? "unknown";
    case "literal":
      if (t.value === null) return "null";
      if (typeof t.value === "string") return JSON.stringify(t.value);
      return String(t.value);
    case "reference": {
      const name = t.name ?? "unknown";
      if (t.typeArguments && t.typeArguments.length > 0) {
        return `${name}<${t.typeArguments.map(renderType).join(", ")}>`;
      }
      return name;
    }
    case "array": {
      const el = renderType(t.elementType);
      const needsParen = t.elementType?.type === "union" || t.elementType?.type === "intersection";
      return needsParen ? `(${el})[]` : `${el}[]`;
    }
    case "union":
      return (t.types ?? []).map(renderType).join(" | ");
    case "intersection":
      return (t.types ?? []).map(renderType).join(" & ");
    case "tuple":
      return `[${(t.elements ?? []).map(renderType).join(", ")}]`;
    case "namedTupleMember":
      return `${t.name}${t.element ? `: ${renderType(t.element)}` : ""}`;
    case "optional":
      return `${renderType(t.elementType)}?`;
    case "rest":
      return `...${renderType(t.elementType)}`;
    case "typeOperator":
      return `${t.operator} ${renderType(t.target as TypeNode)}`;
    case "indexedAccess":
      return `${renderType(t.objectType)}[${renderType(t.indexType)}]`;
    case "query":
      return `typeof ${renderType(t.queryType)}`;
    case "predicate":
      return `${t.asserts ? "asserts " : ""}${t.name}${t.targetType ? ` is ${renderType(t.targetType)}` : ""}`;
    case "conditional":
      return `${renderType(t.checkType)} extends ${renderType(t.extendsType)} ? ${renderType(t.trueType)} : ${renderType(t.falseType)}`;
    case "mapped":
      return `{ [${t.parameter} in ${renderType(t.parameterType)}]: ${renderType(t.templateType)} }`;
    case "templateLiteral": {
      const parts = [t.head ?? ""];
      for (const [ty, lit] of t.tail ?? []) {
        parts.push(`\${${renderType(ty)}}${lit}`);
      }
      return `\`${parts.join("")}\``;
    }
    case "reflection": {
      const decl = t.declaration;
      if (!decl) return "object";
      if (decl.signatures && decl.signatures.length > 0) {
        const sig = decl.signatures[0];
        const params = formatParams(sig.parameters);
        const ret = renderType(sig.type);
        return `(${params}) => ${ret}`;
      }
      if (decl.children && decl.children.length > 0) {
        if (decl.children.length > 8) return `{ /* ${decl.children.length} members */ }`;
        const fields = decl.children.map((ch) => {
          const opt = ch.flags?.isOptional ? "?" : "";
          const ro = ch.flags?.isReadonly ? "readonly " : "";
          if (ch.kind === KIND.Method && ch.signatures?.[0]) {
            const s = ch.signatures[0];
            return `${ch.name}${opt}(${formatParams(s.parameters)}): ${renderType(s.type)}`;
          }
          return `${ro}${ch.name}${opt}: ${renderType(ch.type)}`;
        });
        return `{ ${fields.join("; ")} }`;
      }
      if (decl.indexSignature) {
        return "Record<string, any>";
      }
      return "{}";
    }
    case "unknown":
      return t.name ?? "unknown";
    default:
      return t.name ?? "unknown";
  }
}

function formatTypeParams(tps?: Reflection[]): string {
  if (!tps || tps.length === 0) return "";
  const items = tps.map((tp) => {
    const ext = tp.type ? ` extends ${renderType(tp.type)}` : "";
    return `${tp.name}${ext}`;
  });
  return `<${items.join(", ")}>`;
}

function formatParams(params?: Reflection[]): string {
  if (!params || params.length === 0) return "";
  return params
    .map((p) => {
      const rest = p.flags?.isRest ? "..." : "";
      const opt = p.flags?.isOptional || p.defaultValue !== undefined ? "?" : "";
      const ty = renderType(p.type);
      return `${rest}${p.name}${opt}: ${ty}`;
    })
    .join(", ");
}

function formatSignatureLine(
  name: string,
  sig: Reflection,
  prefix = "",
  isConstructor = false,
): string {
  const tps = formatTypeParams(sig.typeParameters);
  const params = formatParams(sig.parameters);
  if (isConstructor) {
    return `new ${name}${tps}(${params})`;
  }
  const ret = renderType(sig.type);
  return `${prefix}${name}${tps}(${params}): ${ret}`;
}

function renderParamDocs(params?: Reflection[], indent = ""): string {
  if (!params || params.length === 0) return "";
  const lines: string[] = [];
  for (const p of params) {
    const desc = renderCommentParts(p.comment?.summary);
    if (desc) {
      lines.push(`${indent}- \`${p.name}\` (\`${renderType(p.type)}\`) — ${desc}`);
    }
  }
  return lines.join("\n");
}

function extractHeaderName(cls: Reflection): string {
  const txt = (cls.comment?.summary ?? []).map((p) => p.text).join("");
  const m = txt.match(/\(`([^)]+\.h)`\)/);
  return m ? m[1] : "";
}

function extractSourceFile(r: Reflection): string {
  return r.sources?.[0]?.fileName ?? "";
}

function slugify(s: string): string {
  return s.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-|-$/g, "");
}

function yamlString(s: string): string {
  return JSON.stringify(s);
}

function frontmatter(title: string, description: string, icon?: string): string {
  const lines = [
    "---",
    `title: ${yamlString(title)}`,
    `description: ${yamlString(description)}`,
  ];
  if (icon) lines.push(`icon: ${icon}`);
  lines.push("---", "");
  return lines.join("\n");
}

/**
 * Classifies a generated V8 class into one of four cohesive API reference categories
 * based on its upstream V8 C++ header file.
 */
type V8GroupId =
  | "v8-primitives"
  | "v8-objects"
  | "v8-scripts-wasm"
  | "v8-isolates-platform"
  | "v8-templates"
  | "v8-inspector-profiler";

const HEADER_GROUPS: Record<string, V8GroupId> = {
  // Data, Value, Primitives, Exceptions & Messages
  "v8-data.h": "v8-primitives",
  "v8-value.h": "v8-primitives",
  "v8-primitive.h": "v8-primitives",
  "v8-primitive-object.h": "v8-primitives",
  "v8-date.h": "v8-primitives",
  "v8-regexp.h": "v8-primitives",
  "v8-external.h": "v8-primitives",
  "v8-exception.h": "v8-primitives",
  "v8-message.h": "v8-primitives",

  // Objects, Functions, Containers, Promises, Buffers & Serialization
  "v8-object.h": "v8-objects",
  "v8-function.h": "v8-objects",
  "v8-container.h": "v8-objects",
  "v8-promise.h": "v8-objects",
  "v8-proxy.h": "v8-objects",
  "v8-json.h": "v8-objects",
  "v8-array-buffer.h": "v8-objects",
  "v8-typed-array.h": "v8-objects",
  "v8-value-serializer.h": "v8-objects",

  // Scripts, Modules, Compilation & WebAssembly
  "v8-script.h": "v8-scripts-wasm",
  "v8-wasm.h": "v8-scripts-wasm",
  "v8-extension.h": "v8-scripts-wasm",
  "v8-source-location.h": "v8-scripts-wasm",

  // Initialization, Isolate, Context, Microtasks, Platform & Snapshots
  "v8-initialization.h": "v8-isolates-platform",
  "v8-isolate.h": "v8-isolates-platform",
  "v8-context.h": "v8-isolates-platform",
  "v8-microtask-queue.h": "v8-isolates-platform",
  "v8-platform.h": "v8-isolates-platform",
  "v8-snapshot.h": "v8-isolates-platform",
  "v8-embedder-heap.h": "v8-isolates-platform",
  "v8-embedder-state-scope.h": "v8-isolates-platform",
  "v8-handle-base.h": "v8-isolates-platform",
  "v8-local-handle.h": "v8-isolates-platform",
  "v8-persistent-handle.h": "v8-isolates-platform",
  "v8-sandbox.h": "v8-isolates-platform",
  "v8-unwinder.h": "v8-isolates-platform",

  // Templates & Callbacks
  "v8-template.h": "v8-templates",
  "v8-callbacks.h": "v8-templates",

  // Inspector, Debug, Profiler, Metrics & Statistics
  "v8-inspector.h": "v8-inspector-profiler",
  "v8-debug.h": "v8-inspector-profiler",
  "v8-profiler.h": "v8-inspector-profiler",
  "v8-metrics.h": "v8-inspector-profiler",
  "v8-statistics.h": "v8-inspector-profiler",
};

function classifyV8Class(cls: Reflection): V8GroupId {
  const hdr = extractHeaderName(cls);
  if (hdr && HEADER_GROUPS[hdr]) return HEADER_GROUPS[hdr];
  // SharedHandle subclasses (*Shared) belong in isolates-platform
  return "v8-isolates-platform";
}

/**
 * Renders a class section.
 * - `compact=true`: used for generated V8 C++ mirror pages (renders methods as clean
 *   bold inline-code entries so the right-hand TOC lists classes cleanly and Shiki
 *   build times stay fast).
 * - `compact=false`: used for Core and Compatibility Subpath pages (renders fenced TS
 *   signatures and rich parameter/return lists).
 */
function renderClass(cls: Reflection, headingLevel: "##" | "###", compact: boolean): string {
  const out: string[] = [];
  const tps = formatTypeParams(cls.typeParameters);
  const ext =
    cls.extendedTypes && cls.extendedTypes.length > 0
      ? cls.extendedTypes.map(renderType).join(", ")
      : "";

  out.push(`${headingLevel} ${cls.name}`);
  out.push("");
  if (tps || ext) {
    const decl = `class ${cls.name}${tps}${ext ? ` extends ${ext}` : ""}`;
    out.push(`*\`${decl}\`*`);
    out.push("");
  }

  const clsDoc = renderComment(cls.comment);
  if (clsDoc) {
    out.push(clsDoc);
    out.push("");
  }

  const ownChildren = (cls.children ?? []).filter((ch) => {
    if (ch.flags?.isPrivate || ch.flags?.isProtected) return false;
    if (ch.inheritedFrom) return false;
    // Skip inherited WasmHandle constructor on generated classes
    if (compact && ch.kind === KIND.Constructor && extractSourceFile(ch) === "runtime.ts") {
      return false;
    }
    return true;
  });

  const ctors = ownChildren.filter((c) => c.kind === KIND.Constructor);
  const props = ownChildren.filter(
    (c) => c.kind === KIND.Property || c.kind === KIND.Accessor,
  );
  const methods = ownChildren.filter((c) => c.kind === KIND.Method);
  const staticMethods = methods.filter((m) => m.flags?.isStatic);
  const instanceMethods = methods.filter((m) => !m.flags?.isStatic);

  // Constructors
  if (ctors.length > 0) {
    for (const c of ctors) {
      for (const sig of c.signatures ?? []) {
        const line = formatSignatureLine(cls.name, sig, "", true);
        if (compact) {
          out.push(`- **\`${line}\`**`);
        } else {
          out.push("```ts");
          out.push(line);
          out.push("```");
        }
        const doc = renderComment(sig.comment, compact ? "  " : "");
        if (doc) out.push("", doc);
        const pdoc = renderParamDocs(sig.parameters, compact ? "  " : "");
        if (pdoc) out.push("", pdoc);
        out.push("");
      }
    }
  }

  // Properties & Accessors
  if (props.length > 0) {
    if (!compact) {
      out.push("**Properties**", "");
    }
    for (const p of props) {
      const ro = p.flags?.isReadonly || (p.kind === KIND.Accessor && !p.setSignature) ? "readonly " : "";
      const st = p.flags?.isStatic ? "static " : "";
      const opt = p.flags?.isOptional ? "?" : "";
      const ty =
        p.kind === KIND.Accessor
          ? renderType(p.getSignature?.type ?? p.setSignature?.parameters?.[0]?.type)
          : renderType(p.type);
      const comment = p.comment ?? p.getSignature?.comment;
      const doc = renderComment(comment, "  ");
      out.push(`- **\`${st}${ro}${p.name}${opt}: ${ty}\`**`);
      if (doc) out.push("", doc);
      out.push("");
    }
  }

  // Methods
  const emitMethodList = (label: string, list: Reflection[]) => {
    if (list.length === 0) return;
    if (compact) {
      out.push(`**${label}**`, "");
    } else {
      out.push(`**${label}**`, "");
    }
    for (const m of list) {
      const prefix = m.flags?.isStatic ? "static " : "";
      for (const sig of m.signatures ?? []) {
        const line = formatSignatureLine(m.name, sig, prefix, false);
        const doc = renderComment(sig.comment, "  ");
        const pdoc = renderParamDocs(sig.parameters, "  ");
        out.push(`- **\`${line}\`**`);
        if (doc) out.push("", doc);
        if (pdoc) out.push("", pdoc);
        out.push("");
      }
    }
  };

  emitMethodList("Static Methods", staticMethods);
  emitMethodList("Methods", instanceMethods);

  return out.join("\n").trimEnd() + "\n";
}

function renderFunction(fn: Reflection, headingLevel: "##" | "###"): string {
  const out: string[] = [];
  out.push(`${headingLevel} ${fn.name}`);
  out.push("");
  for (const sig of fn.signatures ?? []) {
    out.push("```ts");
    out.push(`function ${formatSignatureLine(fn.name, sig)}`);
    out.push("```");
    out.push("");
    const doc = renderComment(sig.comment);
    if (doc) {
      out.push(doc);
      out.push("");
    }
    const pdoc = renderParamDocs(sig.parameters);
    if (pdoc) {
      out.push("**Parameters**", "", pdoc, "");
    }
  }
  return out.join("\n").trimEnd() + "\n";
}

function renderInterface(iface: Reflection, headingLevel: "##" | "###"): string {
  const out: string[] = [];
  const tps = formatTypeParams(iface.typeParameters);
  const ext =
    iface.extendedTypes && iface.extendedTypes.length > 0
      ? ` extends ${iface.extendedTypes.map(renderType).join(", ")}`
      : "";
  out.push(`${headingLevel} ${iface.name}`);
  out.push("");
  const doc = renderComment(iface.comment);
  if (doc) {
    out.push(doc);
    out.push("");
  }
  out.push("```ts");
  out.push(`interface ${iface.name}${tps}${ext} {`);
  for (const ch of iface.children ?? []) {
    const ro = ch.flags?.isReadonly ? "readonly " : "";
    const opt = ch.flags?.isOptional ? "?" : "";
    if (ch.kind === KIND.Method && ch.signatures?.[0]) {
      out.push(`  ${formatSignatureLine(ch.name + opt, ch.signatures[0])};`);
    } else {
      out.push(`  ${ro}${ch.name}${opt}: ${renderType(ch.type)};`);
    }
  }
  out.push("}");
  out.push("```");
  out.push("");

  const memberDocs: string[] = [];
  for (const ch of iface.children ?? []) {
    const c = ch.comment ?? ch.signatures?.[0]?.comment;
    const d = renderComment(c, "  ");
    if (d) {
      memberDocs.push(`- \`${ch.name}\` — ${d.replace(/^  /, "")}`);
    }
  }
  if (memberDocs.length > 0) {
    out.push(memberDocs.join("\n"), "");
  }
  return out.join("\n").trimEnd() + "\n";
}

function renderTypeAlias(ta: Reflection, headingLevel: "##" | "###"): string {
  const out: string[] = [];
  const tps = formatTypeParams(ta.typeParameters);
  out.push(`${headingLevel} ${ta.name}`);
  out.push("");
  out.push("```ts");
  out.push(`type ${ta.name}${tps} = ${renderType(ta.type)};`);
  out.push("```");
  out.push("");
  const doc = renderComment(ta.comment);
  if (doc) {
    out.push(doc);
    out.push("");
  }
  return out.join("\n").trimEnd() + "\n";
}

function renderVariable(v: Reflection, headingLevel: "##" | "###"): string {
  const out: string[] = [];
  out.push(`${headingLevel} ${v.name}`);
  out.push("");
  out.push("```ts");
  out.push(`const ${v.name}: ${renderType(v.type)};`);
  out.push("```");
  out.push("");
  const doc = renderComment(v.comment);
  if (doc) {
    out.push(doc);
    out.push("");
  }
  return out.join("\n").trimEnd() + "\n";
}

function renderEnum(en: Reflection, headingLevel: "##" | "###"): string {
  const out: string[] = [];
  out.push(`${headingLevel} ${en.name}`);
  out.push("");
  const doc = renderComment(en.comment);
  if (doc) {
    out.push(doc);
    out.push("");
  }
  const members = (en.children ?? []).filter((c) => c.kind === KIND.EnumMember);
  if (members.length > 0) {
    out.push("| Member | Value | Description |");
    out.push("| --- | --- | --- |");
    for (const m of members) {
      const val = m.type ? renderType(m.type) : "";
      const rawDesc = renderComment(m.comment)
        .replace(/\n+/g, " ")
        .replace(/\|/g, "\\|");
      out.push(`| \`${m.name}\` | \`${val}\` | ${rawDesc || "—"} |`);
    }
    out.push("");
  }
  return out.join("\n").trimEnd() + "\n";
}

function generateAll() {
  const { input, out: outDir, report: reportPath } = parseArgs(process.argv);
  const typedoc: Reflection = JSON.parse(readFileSync(input, "utf-8"));
  const report: CoverageReport | null = existsSync(reportPath)
    ? JSON.parse(readFileSync(reportPath, "utf-8"))
    : null;

  const modules = typedoc.children ?? [];
  const byMod = new Map<string, Reflection>();
  for (const m of modules) byMod.set(m.name, m);

  const indexMod = byMod.get("index");
  if (!indexMod) {
    throw new Error(`Could not find 'index' module in TypeDoc JSON at ${input}`);
  }

  // Partition index module into handwritten core vs generated V8 C++ mirror
  const indexChildren = indexMod.children ?? [];
  const coreClasses: Reflection[] = [];
  const v8Classes: Reflection[] = [];
  const v8Enums: Reflection[] = [];
  const coreFunctions: Reflection[] = [];
  const coreInterfaces: Reflection[] = [];
  const coreTypeAliases: Reflection[] = [];
  let v8NamespaceVar: Reflection | undefined;

  for (const ch of indexChildren) {
    const src = extractSourceFile(ch);
    const isGen = src.includes("gen/v8_api.ts");
    if (ch.kind === KIND.Class) {
      if (isGen) v8Classes.push(ch);
      else coreClasses.push(ch);
    } else if (ch.kind === KIND.Enum) {
      v8Enums.push(ch);
    } else if (ch.kind === KIND.Function) {
      coreFunctions.push(ch);
    } else if (ch.kind === KIND.Interface) {
      coreInterfaces.push(ch);
    } else if (ch.kind === KIND.TypeAlias) {
      coreTypeAliases.push(ch);
    } else if (ch.kind === KIND.Variable && ch.name === "v8") {
      v8NamespaceVar = ch;
    }
  }

  // Group generated V8 classes into 6 cohesive pages
  const v8Groups: Record<V8GroupId, Reflection[]> = {
    "v8-primitives": [],
    "v8-objects": [],
    "v8-scripts-wasm": [],
    "v8-isolates-platform": [],
    "v8-templates": [],
    "v8-inspector-profiler": [],
  };
  for (const cls of v8Classes) {
    v8Groups[classifyV8Class(cls)].push(cls);
  }
  for (const key of Object.keys(v8Groups) as V8GroupId[]) {
    v8Groups[key].sort((a, b) => a.name.localeCompare(b.name));
  }
  v8Enums.sort((a, b) => a.name.localeCompare(b.name));

  // Count total generated methods (excluding inherited and fromPtr)
  const countMethods = (list: Reflection[]) =>
    list.reduce(
      (sum, c) =>
        sum +
        (c.children ?? []).filter(
          (ch) => ch.kind === KIND.Method && !ch.inheritedFrom && ch.name !== "fromPtr",
        ).length,
      0,
    );

  // Clean & recreate output directory
  rmSync(outDir, { recursive: true, force: true });
  mkdirSync(outDir, { recursive: true });

  const writtenFiles: string[] = [];
  const writePage = (filename: string, content: string) => {
    const full = join(outDir, filename);
    writeFileSync(full, content, "utf-8");
    writtenFiles.push(full);
  };

  // 1. meta.json
  const metaJson = {
    title: "API Reference",
    icon: "Code2",
    defaultOpen: false,
    pages: [
      "index",
      "core",
      "---V8 C++ Mirror---",
      "v8-primitives",
      "v8-objects",
      "v8-scripts-wasm",
      "v8-isolates-platform",
      "v8-templates",
      "v8-inspector-profiler",
      "v8-enums",
      "---Compatibility Subpaths---",
      "shadowrealm-polyfill",
      "ses",
      "jsc",
      "realm-sandbox",
    ],
  };
  writePage("meta.json", JSON.stringify(metaJson, null, 2) + "\n");

  // 2. index.mdx (API Reference Overview)
  const totalV8Classes = report?.total_classes ?? v8Classes.length;
  const totalV8Enums = report?.total_enums ?? v8Enums.length;
  const totalBoundMethods = report?.bound_methods ?? countMethods(v8Classes);
  const totalWasmExports = report?.total_exports ?? 1142;
  const coveragePct = report?.coverage_pct ?? 76.2;

  const indexMd = [
    frontmatter(
      "API Reference",
      "TypeDoc-generated reference for @browser-ports/v8-wasm, V8 C++ mirror bindings, GuestRealm membrane, and compatibility subpaths",
      "Code2",
    ),
    "`@browser-ports/v8-wasm` exposes V8's C++ public API directly to TypeScript over V8-wasm, alongside high-level realm isolation primitives (`GuestRealm`, `Membrane`), Chrome DevTools Protocol (`InspectorBridge`), and four drop-in compatibility subpaths.",
    "",
    `The generated TypeScript binding surface covers **${totalV8Classes} V8 C++ classes**, **${totalV8Enums} enums**, **${totalBoundMethods.toLocaleString()} bound methods**, and **${totalWasmExports.toLocaleString()} Wasm exports** (${coveragePct}% of the upstream V8 public header surface), documented directly from upstream V8 C++ headers via TypeDoc.`,
    "",
    "## Package Entry Points",
    "",
    "| Import Path | Reference | Exports | Purpose |",
    "| --- | --- | --- | --- |",
    `| \`@browser-ports/v8-wasm\` | [Core Runtime & Realms](/docs/api/core) | ${coreClasses.length} classes, ${coreFunctions.length} functions, ${coreInterfaces.length} interfaces, \`v8\` namespace | Initialization, platforms, isolates, RAII scopes, \`GuestRealm\`, \`Membrane\`, \`InspectorBridge\` |`,
    `| \`@browser-ports/v8-wasm\` (V8 Mirror) | [Primitives & Values](/docs/api/v8-primitives) · [Objects & Buffers](/docs/api/v8-objects) · [Scripts & Wasm](/docs/api/v8-scripts-wasm) · [Isolates & Platform](/docs/api/v8-isolates-platform) · [Templates](/docs/api/v8-templates) · [Inspector & Profiler](/docs/api/v8-inspector-profiler) · [Enums](/docs/api/v8-enums) | ${totalV8Classes} classes, ${totalV8Enums} enums, ${totalBoundMethods.toLocaleString()} methods | Full generated V8 C++ public API mirror |`,
    `| \`@browser-ports/v8-wasm/shadowrealm-polyfill\` | [ShadowRealm](/docs/api/shadowrealm-polyfill) | ${(byMod.get("shadowrealm-polyfill")?.children ?? []).length} exports | TC39 \`ShadowRealm\` backed by a real V8-wasm Isolate and Context |`,
    `| \`@browser-ports/v8-wasm/ses\` | [SES / Hardened JS](/docs/api/ses) | ${(byMod.get("ses")?.children ?? []).length} exports | \`Compartment\`, \`harden\`, and \`lockdown\` with disjoint V8 realms |`,
    `| \`@browser-ports/v8-wasm/jsc\` | [JavaScriptCore C-API](/docs/api/jsc) | ${(byMod.get("jsc")?.children ?? []).length} exports | Drop-in JSC C-API (\`JSGlobalContext*\`, \`JSEvaluateScript\`, \`JSValue*\`, \`JSObject*\`) |`,
    `| \`@browser-ports/v8-wasm/realm-sandbox\` | [Realm Sandbox](/docs/api/realm-sandbox) | ${(byMod.get("realm-sandbox")?.children ?? []).length} exports | Page-level guest \`<script>\` and \`eval\` sandbox |`,
    "",
    "## V8 C++ Mirror Reference Groups",
    "",
    "| Section | Classes / Enums | Bound Methods | Upstream V8 Headers |",
    "| --- | --- | --- | --- |",
    `| [V8 Primitives, Values & Exceptions](/docs/api/v8-primitives) | ${v8Groups["v8-primitives"].length} classes | ${countMethods(v8Groups["v8-primitives"])} | \`v8-data.h\`, \`v8-value.h\`, \`v8-primitive.h\`, \`v8-primitive-object.h\`, \`v8-date.h\`, \`v8-regexp.h\`, \`v8-external.h\`, \`v8-exception.h\`, \`v8-message.h\` |`,
    `| [V8 Objects, Containers & Buffers](/docs/api/v8-objects) | ${v8Groups["v8-objects"].length} classes | ${countMethods(v8Groups["v8-objects"])} | \`v8-object.h\`, \`v8-function.h\`, \`v8-container.h\`, \`v8-promise.h\`, \`v8-proxy.h\`, \`v8-json.h\`, \`v8-array-buffer.h\`, \`v8-typed-array.h\`, \`v8-value-serializer.h\` |`,
    `| [V8 Scripts, Modules & Wasm](/docs/api/v8-scripts-wasm) | ${v8Groups["v8-scripts-wasm"].length} classes | ${countMethods(v8Groups["v8-scripts-wasm"])} | \`v8-script.h\`, \`v8-wasm.h\`, \`v8-extension.h\`, \`v8-source-location.h\` |`,
    `| [V8 Isolates, Contexts & Platform](/docs/api/v8-isolates-platform) | ${v8Groups["v8-isolates-platform"].length} classes | ${countMethods(v8Groups["v8-isolates-platform"])} | \`v8-initialization.h\`, \`v8-isolate.h\`, \`v8-context.h\`, \`v8-microtask-queue.h\`, \`v8-platform.h\`, \`v8-snapshot.h\` |`,
    `| [V8 Templates & Callbacks](/docs/api/v8-templates) | ${v8Groups["v8-templates"].length} classes | ${countMethods(v8Groups["v8-templates"])} | \`v8-template.h\`, \`v8-callbacks.h\` |`,
    `| [V8 Inspector, Profiler & Metrics](/docs/api/v8-inspector-profiler) | ${v8Groups["v8-inspector-profiler"].length} classes | ${countMethods(v8Groups["v8-inspector-profiler"])} | \`v8-inspector.h\`, \`v8-debug.h\`, \`v8-profiler.h\`, \`v8-metrics.h\`, \`v8-statistics.h\` |`,
    `| [V8 Enumerations](/docs/api/v8-enums) | ${v8Enums.length} enums | — | All public V8 and \`v8_inspector\` enums |`,
    "",
    "## Initialization & Lifecycle Quickstart",
    "",
    "Call `initV8` once with the modularized Emscripten factory (or a pre-instantiated `V8WasmExports` object) before initializing V8, creating platforms, or allocating isolates and realms.",
    "",
    "```ts",
    "import {",
    "  initV8,",
    "  v8,",
    "  createSingleThreadedDefaultPlatform,",
    "  deletePlatform,",
    "  createIsolate,",
    "  createContext,",
    "  IsolateScope,",
    "  HandleScope,",
    "  ContextScope,",
    "  TryCatch,",
    "  stringFromUtf8Checked,",
    "  stringToUtf8,",
    "  getTryCatchException,",
    "  notifyIsolateShutdown,",
    "} from '@browser-ports/v8-wasm';",
    "import createV8Module from './v8_wasm_api.mjs';",
    "",
    "await initV8({",
    "  module: createV8Module,",
    "  emscriptenOptions: { locateFile: (path: string) => `/wasm/${path}` },",
    "});",
    "",
    "const platform = createSingleThreadedDefaultPlatform();",
    "v8.V8.initializePlatform(platform);",
    "v8.V8.initialize();",
    "",
    "using managed = createIsolate();",
    "const { isolate } = managed;",
    "using isoScope = new IsolateScope(isolate);",
    "",
    "HandleScope.run(isolate, () => {",
    "  const ctx = createContext(isolate);",
    "  using ctxScope = new ContextScope(ctx);",
    "  using tc = new TryCatch(isolate);",
    "",
    "  const src = stringFromUtf8Checked(isolate, '20 + 22');",
    "  const script = v8.Script.compile(ctx, src).toLocalChecked();",
    "  const res = script.run(ctx);",
    "  if (res.isEmpty() && tc.hasCaught()) {",
    "    throw new Error(stringToUtf8(isolate, getTryCatchException(tc).toString(ctx).toLocalChecked()));",
    "  }",
    "  console.log(res.toLocalChecked().numberValue(ctx).fromJust()); // 42",
    "});",
    "",
    "notifyIsolateShutdown(platform, isolate);",
    "deletePlatform(platform);",
    "```",
    "",
    "## The `v8` Namespace",
    "",
    "To prevent collisions with JavaScript built-in globals, generated classes whose names collide with JS globals are exported at top level with a `V8` prefix (`V8Object`, `V8String`, `V8Function`, `V8Array`, `V8Number`, `V8Boolean`, `V8Symbol`, `V8BigInt`, `V8Date`, `V8RegExp`, `V8Map`, `V8Set`, `V8Promise`, `V8Proxy`, `V8ArrayBuffer`, `V8SharedArrayBuffer`, `V8DataView`, `V8JSON`) and exposed under their exact upstream C++ names on the `v8` namespace object (`v8.Object`, `v8.String`, `v8.Function`, `v8.Script`, `v8.Isolate`, etc.).",
    "",
  ].join("\n");
  writePage("index.mdx", indexMd);

  // 3. core.mdx (Handwritten Runtime, Lifecycle, Scopes, Realms, InspectorBridge)
  const lifecycleFnNames = new Set([
    "initV8",
    "createDefaultPlatform",
    "createSingleThreadedDefaultPlatform",
    "deletePlatform",
    "pumpMessageLoop",
    "runIdleTasks",
    "notifyIsolateShutdown",
    "createIsolate",
    "createContext",
  ]);
  const stringAndCbFnNames = new Set([
    "stringFromUtf8",
    "stringFromUtf8Checked",
    "stringToUtf8",
    "createFunctionTemplate",
    "createFunction",
    "getTryCatchException",
    "getTryCatchMessage",
    "getTryCatchStackTrace",
    "serializeHeapSnapshot",
    "getBackingStoreBytes",
    "v8Undefined",
    "v8Null",
    "v8True",
    "v8False",
    "createGuestRealm",
  ]);
  const scopeClassNames = new Set([
    "HandleScope",
    "EscapableHandleScope",
    "SealHandleScope",
    "IsolateScope",
    "ContextScope",
    "Locker",
    "Unlocker",
    "TryCatch",
  ]);
  const handleClassNames = new Set([
    "WasmHandle",
    "SharedHandle",
    "MaybeLocal",
    "Maybe",
    "Global",
    "FunctionCallbackInfo",
    "ReturnValue",
  ]);
  const realmAndInspClassNames = new Set([
    "GuestRealm",
    "Membrane",
    "InspectorBridge",
    "InspectorSessionBridge",
  ]);

  const coreOut: string[] = [
    frontmatter(
      "Core Runtime & Realms",
      "Initialization, platform & isolate lifecycle, LIFO RAII scopes, handles, GuestRealm, Membrane, and CDP InspectorBridge",
    ),
    "Core APIs exported from `@browser-ports/v8-wasm` for bootstrapping V8-wasm, managing isolates and RAII scopes, marshaling strings and backing stores, isolating guest realms, and connecting to the Chrome DevTools Protocol inspector.",
    "",
    "## Initialization & Lifecycle",
    "",
  ];
  for (const fn of coreFunctions.filter((f) => lifecycleFnNames.has(f.name))) {
    coreOut.push(renderFunction(fn, "###"));
  }

  coreOut.push("## Strings, Callbacks, Exceptions & Helpers", "");
  for (const fn of coreFunctions.filter((f) => stringAndCbFnNames.has(f.name))) {
    coreOut.push(renderFunction(fn, "###"));
  }

  coreOut.push("## RAII Scopes (Strict LIFO)", "");
  coreOut.push(
    "All V8 scope wrappers enforce strict LIFO disposal order (throwing `RangeError` if exited out of order) and implement `[Symbol.dispose]()` for TypeScript `using` declarations.",
    "",
  );
  for (const cls of coreClasses.filter((c) => scopeClassNames.has(c.name))) {
    coreOut.push(renderClass(cls, "###", false));
  }

  coreOut.push("## Handles, Maybe & Callbacks", "");
  for (const cls of coreClasses.filter((c) => handleClassNames.has(c.name))) {
    coreOut.push(renderClass(cls, "###", false));
  }

  coreOut.push("## GuestRealm, Membrane & InspectorBridge", "");
  for (const cls of coreClasses.filter((c) => realmAndInspClassNames.has(c.name))) {
    coreOut.push(renderClass(cls, "###", false));
  }

  const remainingCoreClasses = coreClasses.filter(
    (c) =>
      !scopeClassNames.has(c.name) &&
      !handleClassNames.has(c.name) &&
      !realmAndInspClassNames.has(c.name),
  );
  for (const cls of remainingCoreClasses) {
    coreOut.push(renderClass(cls, "###", false));
  }

  const lowLevelFns = coreFunctions.filter(
    (f) => !lifecycleFnNames.has(f.name) && !stringAndCbFnNames.has(f.name),
  );
  if (lowLevelFns.length > 0) {
    coreOut.push("## Low-Level Wasm Memory & Bridge Helpers", "");
    for (const fn of lowLevelFns) {
      coreOut.push(renderFunction(fn, "###"));
    }
  }

  if (coreInterfaces.length > 0 || coreTypeAliases.length > 0) {
    coreOut.push("## Interfaces & Types", "");
    for (const iface of coreInterfaces) {
      coreOut.push(renderInterface(iface, "###"));
    }
    for (const ta of coreTypeAliases) {
      coreOut.push(renderTypeAlias(ta, "###"));
    }
  }

  if (v8NamespaceVar) {
    coreOut.push("## `v8` Namespace Export", "");
    coreOut.push(
      renderComment(v8NamespaceVar.comment) ||
        "Idiomatic `v8` namespace matching V8's C++ class names with zero JS global collisions.",
      "",
      "Re-exports every generated V8 class and enum, mapping JS-global collisions (`V8Object` -> `v8.Object`, `V8String` -> `v8.String`, `V8Function` -> `v8.Function`, `V8Array` -> `v8.Array`, `V8Number` -> `v8.Number`, `V8Boolean` -> `v8.Boolean`, `V8Symbol` -> `v8.Symbol`, `V8BigInt` -> `v8.BigInt`, `V8Date` -> `v8.Date`, `V8RegExp` -> `v8.RegExp`, `V8Map` -> `v8.Map`, `V8Set` -> `v8.Set`, `V8Promise` -> `v8.Promise`, `V8Proxy` -> `v8.Proxy`, `V8ArrayBuffer` -> `v8.ArrayBuffer`, `V8SharedArrayBuffer` -> `v8.SharedArrayBuffer`, `V8DataView` -> `v8.DataView`, `V8JSON` -> `v8.JSON`).",
      "",
    );
  }
  writePage("core.mdx", coreOut.join("\n"));

  // 4. V8 C++ Mirror Group Pages (6 class pages + 1 enums page)
  const groupMeta: Record<V8GroupId, { title: string; description: string; intro: string }> = {
    "v8-primitives": {
      title: "V8 Primitives, Values & Exceptions",
      description:
        "V8 Data, Value, Primitives, Strings, Symbols, Numbers, BigInt, Date, RegExp, External, Exceptions, and Messages",
      intro:
        "Generated TypeScript bindings for V8 `Data`, `Value`, primitive types, boxed primitive objects, `Date`, `RegExp`, `External`, `Exception`, and `Message`, documented from upstream V8 C++ headers.",
    },
    "v8-objects": {
      title: "V8 Objects, Containers & Buffers",
      description:
        "V8 Object, Function, Array, Map, Set, Promise, Proxy, JSON, ArrayBuffer, TypedArrays, and ValueSerializer",
      intro:
        "Generated TypeScript bindings for V8 objects, functions, arrays, ES collections, promises, proxies, binary buffers (`ArrayBuffer`, `SharedArrayBuffer`, `DataView`, TypedArrays), and structured serialization.",
    },
    "v8-scripts-wasm": {
      title: "V8 Scripts, Modules & Wasm",
      description:
        "V8 Script, UnboundScript, Module, ScriptCompiler, ScriptOrigin, Extensions, and WebAssembly module/memory handles",
      intro:
        "Generated TypeScript bindings for compiling and running classic scripts, ES modules, compile hints, extensions, and WebAssembly objects inside V8.",
    },
    "v8-isolates-platform": {
      title: "V8 Isolates, Contexts & Platform",
      description:
        "V8 initialization, Isolate, Context, MicrotaskQueue, Platform, TaskRunner, StartupData, SnapshotCreator, and SharedHandle types",
      intro:
        "Generated TypeScript bindings for V8 process initialization, `Isolate`, `Context`, `MicrotaskQueue`, platform task runners, startup snapshots, and reference-counted `SharedHandle` wrappers.",
    },
    "v8-templates": {
      title: "V8 Templates & Callbacks",
      description:
        "V8 Template, ObjectTemplate, FunctionTemplate, Signature, and property/interceptor callback configurations",
      intro:
        "Generated TypeScript bindings for defining host-backed object shapes, prototypes, function templates, accessors, and interceptors in V8.",
    },
    "v8-inspector-profiler": {
      title: "V8 Inspector, Profiler & Metrics",
      description:
        "V8 Chrome DevTools Protocol Inspector, CpuProfiler, HeapProfiler, HeapSnapshot, AllocationProfile, Metrics, and HeapStatistics",
      intro:
        "Generated TypeScript bindings for V8's built-in Chrome DevTools Protocol inspector (`v8_inspector`), CPU and heap profilers, heap snapshots, recorder metrics, and heap/code statistics.",
    },
  };

  for (const gid of Object.keys(groupMeta) as V8GroupId[]) {
    const meta = groupMeta[gid];
    const list = v8Groups[gid];
    const lines: string[] = [
      frontmatter(meta.title, meta.description),
      meta.intro,
      "",
      `Contains **${list.length} classes** and **${countMethods(list)} bound methods**. Inherited \`WasmHandle\` base methods (\`ptr\`, \`isNull()\`, \`as()\`) are documented on [Core Runtime & Realms](/docs/api/core#wasmhandle).`,
      "",
    ];
    for (const cls of list) {
      lines.push(renderClass(cls, "##", true));
    }
    writePage(`${gid}.mdx`, lines.join("\n"));
  }

  // 5. v8-enums.mdx
  const enumsOut: string[] = [
    frontmatter(
      "V8 Enumerations",
      `All ${v8Enums.length} V8 and v8_inspector TypeScript enums generated from upstream V8 C++ headers`,
    ),
    `All **${v8Enums.length} enumerations** exported by \`@browser-ports/v8-wasm\` (and available on the \`v8\` namespace), generated directly from upstream V8 C++ headers.`,
    "",
  ];
  for (const en of v8Enums) {
    enumsOut.push(renderEnum(en, "##"));
  }
  writePage("v8-enums.mdx", enumsOut.join("\n"));

  // 6. Compatibility Subpath Pages
  const subpathConfigs: {
    modName: string;
    fileName: string;
    importPath: string;
    title: string;
    description: string;
  }[] = [
    {
      modName: "shadowrealm-polyfill",
      fileName: "shadowrealm-polyfill.mdx",
      importPath: "@browser-ports/v8-wasm/shadowrealm-polyfill",
      title: "ShadowRealm Polyfill",
      description: "TC39 ShadowRealm implementation backed by a real V8-wasm Isolate and Context",
    },
    {
      modName: "ses",
      fileName: "ses.mdx",
      importPath: "@browser-ports/v8-wasm/ses",
      title: "SES / Hardened JS",
      description: "Hardened JavaScript Compartment, harden, and lockdown backed by disjoint V8-wasm realms",
    },
    {
      modName: "jsc",
      fileName: "jsc.mdx",
      importPath: "@browser-ports/v8-wasm/jsc",
      title: "JavaScriptCore C-API",
      description: "Drop-in TypeScript port of Apple's JavaScriptCore C-API backed by full-JIT V8-wasm",
    },
    {
      modName: "realm-sandbox",
      fileName: "realm-sandbox.mdx",
      importPath: "@browser-ports/v8-wasm/realm-sandbox",
      title: "Realm Sandbox",
      description: "Page-level guest script and eval execution sandbox backed by V8-wasm GuestRealm",
    },
  ];

  for (const cfg of subpathConfigs) {
    const mod = byMod.get(cfg.modName);
    if (!mod) {
      throw new Error(`Missing subpath module '${cfg.modName}' in TypeDoc JSON`);
    }
    const lines: string[] = [
      frontmatter(cfg.title, cfg.description),
      `Import path: \`${cfg.importPath}\``,
      "",
    ];
    const modDoc = renderComment(mod.comment);
    if (modDoc) {
      lines.push(modDoc, "");
    }

    const ch = mod.children ?? [];
    const classes = ch.filter((c) => c.kind === KIND.Class);
    const enums = ch.filter((c) => c.kind === KIND.Enum);
    const fns = ch.filter((c) => c.kind === KIND.Function);
    const vars = ch.filter((c) => c.kind === KIND.Variable);
    const ifaces = ch.filter((c) => c.kind === KIND.Interface);
    const types = ch.filter((c) => c.kind === KIND.TypeAlias);

    for (const c of classes) lines.push(renderClass(c, "##", false));
    if (fns.length > 0) {
      lines.push("## Functions", "");
      for (const f of fns) lines.push(renderFunction(f, "###"));
    }
    if (vars.length > 0) {
      lines.push("## Constants", "");
      for (const v of vars) lines.push(renderVariable(v, "###"));
    }
    if (enums.length > 0) {
      lines.push("## Enumerations", "");
      for (const e of enums) lines.push(renderEnum(e, "###"));
    }
    if (ifaces.length > 0 || types.length > 0) {
      lines.push("## Interfaces & Types", "");
      for (const i of ifaces) lines.push(renderInterface(i, "###"));
      for (const t of types) lines.push(renderTypeAlias(t, "###"));
    }

    writePage(cfg.fileName, lines.join("\n"));
  }

  console.log(
    JSON.stringify(
      {
        status: "ok",
        outDir,
        pagesGenerated: writtenFiles.length,
        files: writtenFiles.map((f) => f.replace(outDir + "/", "")),
        counts: {
          coreClasses: coreClasses.length,
          coreFunctions: coreFunctions.length,
          v8Classes: v8Classes.length,
          v8Enums: v8Enums.length,
          v8BoundMethods: countMethods(v8Classes),
          subpaths: subpathConfigs.length,
        },
      },
      null,
      2,
    ),
  );
}

generateAll();
