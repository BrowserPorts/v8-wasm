// Parser for V8's low-level map log (`--log-maps [--log-maps-details]`).
//
// V8's Logger::MapEvent writes one line per Map (hidden class) event to its
// logfile (not stdout); the sandbox reads that MEMFS file back after the run. The
// lines this parses are produced by the REAL engine as it creates and transitions
// hidden classes while running the guest JS:
//
//   map,<type>,<time>,<from>,<to>,<pc>,<line>,<column>,<reason>,<name>
//   map-create,<time>,<addr>
//   map-details,<time>,<addr>,<Map dump with literal \n separators>
//
// A "Transition" event with a property <name> and a source <line>:<column> is the
// exact moment an object gained a shape — e.g. `this.x=x` creates the edge
// map(from) --x--> map(to). Chaining those edges reconstructs the hidden-class
// transition tree. `map-details` carries each Map's instance type, elements kind,
// instance size, in-object property count, back pointer, prototype, constructor
// and own-descriptor count — the real structure of the hidden class.

export interface MapTransition {
  /** MapEvent type: "InitialMap" | "Transition" | "ReplaceDescriptors" | "SlowToFast" | "Normalize" | ... */
  type: string;
  time: number;
  /** Source map address, or "0x00000000" for a root (InitialMap). */
  from: string;
  /** Resulting map address. */
  to: string;
  pc: string;
  line: number;
  column: number;
  /** Descriptor-copy reason, e.g. "CopyAddDescriptor", "OptimizeAsPrototype". */
  reason: string;
  /** Property (or symbol) name added by this transition, when any. */
  name: string;
}

export interface MapDetails {
  address: string;
  time: number;
  instanceType?: string;
  instanceSize?: number;
  inobjectProperties?: number;
  elementsKind?: string;
  backPointer?: string;
  prototype?: string;
  constructor?: string;
  ownDescriptors?: number;
  raw: string;
}

export interface MapNode {
  address: string;
  details?: MapDetails;
  /** Incoming transition (the edge that produced this map), if known. */
  incoming?: MapTransition;
  /** Outgoing transitions to child maps. */
  out: MapTransition[];
}

export interface ParsedMaps {
  transitions: MapTransition[];
  details: Map<string, MapDetails>;
  nodes: Map<string, MapNode>;
  /** Root maps (created via InitialMap or first seen without a parent). */
  roots: string[];
}

const NONE = "0x00000000";

function normAddr(a: string): string {
  // V8 prints addresses inconsistently zero-padded ("0x02d15621" vs "0x2d15621");
  // canonicalize to lowercase without leading zeros so from/to/addr keys match.
  const hex = a.replace(/^0x/, "").replace(/^0+/, "") || "0";
  return "0x" + hex.toLowerCase();
}

function parseDetails(time: number, address: string, body: string): MapDetails {
  const d: MapDetails = { address: normAddr(address), time, raw: body, constructor: undefined };
  const fields = body.split("\\n");
  for (const f of fields) {
    let m: RegExpMatchArray | null;
    if ((m = /- type:\s*(\S+)/.exec(f))) d.instanceType = m[1];
    else if ((m = /- instance size:\s*(\d+)/.exec(f))) d.instanceSize = Number(m[1]);
    else if ((m = /- inobject properties:\s*(\d+)/.exec(f))) d.inobjectProperties = Number(m[1]);
    else if ((m = /- elements kind:\s*(\S+)/.exec(f))) d.elementsKind = m[1];
    else if ((m = /- back pointer:\s*(0x[0-9a-f]+)/.exec(f))) d.backPointer = normAddr(m[1]);
    else if ((m = /- prototype:\s*(0x[0-9a-f]+)/.exec(f))) d.prototype = m[1];
    else if ((m = /- constructor:\s*0x[0-9a-f]+\s*<([^>]*)>/.exec(f))) d.constructor = m[1];
    else if ((m = /- instance descriptors \(own\) #(\d+):/.exec(f))) d.ownDescriptors = Number(m[1]);
  }
  return d;
}

export function parseMapLog(logText: string): ParsedMaps {
  const transitions: MapTransition[] = [];
  const details = new Map<string, MapDetails>();

  for (const raw of logText.split("\n")) {
    if (raw.startsWith("map,")) {
      // Split into 10 fields; the trailing <name> may contain spaces/quotes but no
      // comma, so a limited split keeps it intact.
      const parts = raw.split(",");
      if (parts.length < 10) continue;
      transitions.push({
        type: parts[1],
        time: Number(parts[2]),
        from: normAddr(parts[3]),
        to: normAddr(parts[4]),
        pc: parts[5],
        line: Number(parts[6]),
        column: Number(parts[7]),
        reason: parts[8],
        name: parts.slice(9).join(","),
      });
    } else if (raw.startsWith("map-details,")) {
      const first = raw.indexOf(",");
      const second = raw.indexOf(",", first + 1);
      const third = raw.indexOf(",", second + 1);
      if (third < 0) continue;
      const time = Number(raw.slice(first + 1, second));
      const addr = raw.slice(second + 1, third);
      const body = raw.slice(third + 1);
      const d = parseDetails(time, addr, body);
      details.set(d.address, d);
    }
  }

  // Build the node/edge graph.
  const nodes = new Map<string, MapNode>();
  const ensure = (addr: string): MapNode => {
    let n = nodes.get(addr);
    if (!n) {
      n = { address: addr, out: [], details: details.get(addr) };
      nodes.set(addr, n);
    } else if (!n.details) {
      n.details = details.get(addr);
    }
    return n;
  };
  for (const t of transitions) {
    const to = ensure(t.to);
    to.incoming = t;
    if (t.from !== NONE && t.from !== "0x0") {
      const from = ensure(t.from);
      from.out.push(t);
    }
  }
  // Attach details for maps that only appeared in map-details.
  for (const [addr, d] of details) {
    const n = ensure(addr);
    if (!n.details) n.details = d;
  }

  const roots: string[] = [];
  for (const [addr, n] of nodes) {
    if (!n.incoming || n.incoming.from === NONE || n.incoming.from === "0x0" || !nodes.has(n.incoming.from)) {
      roots.push(addr);
    }
  }

  return { transitions, details, nodes, roots };
}

/**
 * Select the transitions that added a real named property (the hidden-class
 * story users care about): a "Transition" event whose name is a plain identifier
 * or symbol and which carries a source position. These are the `obj.field = ...`
 * shape changes.
 */
export function propertyTransitions(p: ParsedMaps): MapTransition[] {
  return p.transitions.filter(
    (t) => t.type === "Transition" && t.name !== "" && (t.line > 0 || t.column > 0),
  );
}

/**
 * Group property transitions into hidden-class chains keyed by the JS constructor
 * that owns them (read from the resulting map's details), so the view can show
 * "Point: {} -> {x} -> {x,y} -> {x,y,z}".
 */
export interface HiddenClassChain {
  ctor: string;
  instanceType: string;
  steps: { name: string; from: string; to: string; line: number; column: number; details?: MapDetails }[];
}

/**
 * The constructor tag V8 prints is like "JSFunction Point (sfi = 0x...)" or
 * "JSFunction Object"; extract the JS constructor name ("Point" / "Object").
 */
export function constructorName(tag: string | undefined): string {
  if (!tag) return "Object";
  const m = /^JSFunction\s+(\S+)/.exec(tag);
  if (m) return m[1];
  return tag.split(" ")[0] || "Object";
}

export function hiddenClassChains(p: ParsedMaps): HiddenClassChain[] {
  const byCtor = new Map<string, HiddenClassChain>();
  for (const t of propertyTransitions(p)) {
    const toNode = p.nodes.get(t.to);
    const det = toNode?.details;
    if (!det || det.instanceType !== "JS_OBJECT_TYPE") continue;
    const ctor = constructorName(det.constructor);
    let chain = byCtor.get(ctor);
    if (!chain) {
      chain = { ctor, instanceType: det.instanceType, steps: [] };
      byCtor.set(ctor, chain);
    }
    chain.steps.push({ name: t.name, from: t.from, to: t.to, line: t.line, column: t.column, details: det });
  }
  // User-defined constructors (the interesting hidden-class story) before the
  // global object's own "Object" chain.
  return [...byCtor.values()].sort((a, b) => Number(a.ctor === "Object") - Number(b.ctor === "Object"));
}
