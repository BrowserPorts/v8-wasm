// Collapsible DevTools-style renderer for a serialized value tree (SNode).
import { createSignal, For, Show, type JSX } from "solid-js";
import type { SNode, SEntry } from "../lib/types";

function summary(node: SNode): string {
  switch (node.t) {
    case "array":
      return `${node.ctor ? node.ctor + " " : ""}(${node.len})`;
    case "typedarray":
      return `${node.ctor}(${node.len})`;
    case "object":
      return node.ctor && node.ctor !== "Object" ? node.ctor : "Object";
    case "map":
      return `Map(${node.len})`;
    case "set":
      return `Set(${node.len})`;
    case "error":
      return node.v;
    default:
      return "";
  }
}

function inlinePreview(node: SNode, budget = 72): string {
  switch (node.t) {
    case "null":
      return "null";
    case "undefined":
      return "undefined";
    case "number":
    case "boolean":
    case "bigint":
      return node.v;
    case "string": {
      if (node.len != null && node.len > 40) return JSON.stringify(node.v.slice(0, 40)) + ` +${node.len - 40}`;
      return JSON.stringify(node.v);
    }
    case "symbol":
      return node.v;
    case "function":
      return `ƒ ${node.v}()`;
    case "class":
      return `class ${node.v}`;
    case "regexp":
    case "date":
      return node.v;
    case "circular":
      return "[Circular]";
    case "promise":
      return "Promise";
    case "truncated":
      return node.preview || "object";
    case "error":
      return node.v;
    case "array":
    case "typedarray": {
      const parts = node.entries.filter((e) => e.value).map((e) => inlinePreview(e.value as SNode, 18));
      const s = `[${parts.join(", ")}]`;
      return s.length > budget ? summary(node) : s;
    }
    case "set": {
      const parts = node.entries.map((e) => inlinePreview(e.value as SNode, 16));
      return `Set(${node.len}) {${parts.slice(0, 5).join(", ")}${node.len > 5 ? `, +${node.len - 5}` : ""}}`;
    }
    case "map": {
      const parts = node.entries.map((e) => `${inlinePreview(e.key as SNode, 12)} => ${inlinePreview(e.value as SNode, 12)}`);
      return `Map(${node.len}) {${parts.slice(0, 4).join(", ")}${node.len > 4 ? `, +${node.len - 4}` : ""}}`;
    }
    case "object": {
      const parts = node.entries
        .filter((e) => e.k && !e.more && e.value)
        .slice(0, 6)
        .map((e) => `${e.k}: ${inlinePreview(e.value as SNode, 16)}`);
      const s = `{${parts.join(", ")}}`;
      const prefix = node.ctor && node.ctor !== "Object" ? node.ctor + " " : "";
      return s.length > budget ? summary(node) : prefix + s;
    }
  }
}

function valueClass(node: SNode): string {
  switch (node.t) {
    case "number":
    case "bigint":
      return "v-num";
    case "string":
      return "v-str";
    case "boolean":
      return "v-bool";
    case "null":
    case "undefined":
      return "v-nul";
    case "function":
    case "class":
      return "v-fn";
    case "symbol":
      return "v-sym";
    case "regexp":
      return "v-re";
    case "error":
      return "v-err";
    default:
      return "v-obj";
  }
}

function entriesOf(node: SNode): SEntry[] {
  return "entries" in node && node.entries ? node.entries : [];
}

function isExpandable(node: SNode): boolean {
  return (node.t === "array" || node.t === "object" || node.t === "map" || node.t === "set" || node.t === "typedarray" || node.t === "error") && entriesOf(node).length > 0;
}

function EntryLabel(props: { entry: SEntry }) {
  const e = props.entry;
  if (e.key) return <span class="ins-key">{inlinePreview(e.key)}</span>;
  return (
    <span class={"ins-key" + (e.accessor === "get" ? " ins-getter" : "") + (e.enumerable === false ? " ins-nonenum" : "")}>{e.k}</span>
  );
}

export function Inspector(props: { node: SNode; label?: JSX.Element; depth?: number }) {
  const depth = props.depth ?? 0;
  const expandable = isExpandable(props.node);
  const [open, setOpen] = createSignal(depth === 0 && expandable);
  return (
    <div class="ins-node">
      <div class="ins-head" style={{ cursor: expandable ? "pointer" : "default" }} onClick={() => expandable && setOpen(!open())}>
        <span class="ins-twisty">{expandable ? (open() ? "▾" : "▸") : ""}</span>
        <Show when={props.label}>
          {props.label}
          <span class="ins-colon">: </span>
        </Show>
        <span class={valueClass(props.node)}>{inlinePreview(props.node)}</span>
      </div>
      <Show when={expandable && open()}>
        <div class="ins-kids">
          <For each={entriesOf(props.node)}>
            {(e) =>
              e.more != null ? (
                <div class="ins-more">+{e.more} more</div>
              ) : (
                <Inspector node={e.value as SNode} label={<EntryLabel entry={e} />} depth={depth + 1} />
              )
            }
          </For>
          <Show when={props.node.t === "error" && props.node.preview}>
            <pre class="ins-stack">{(props.node as Extract<SNode, { t: "error" }>).preview}</pre>
          </Show>
        </div>
      </Show>
    </div>
  );
}

export function ConsoleArg(props: { node: SNode }) {
  return (
    <Show when={props.node.t === "string"} fallback={<Inspector node={props.node} />}>
      <span class="v-str-bare">{(props.node as Extract<SNode, { t: "string" }>).v}</span>
    </Show>
  );
}
