// Registry of the ported V8 C++ samples selectable in the playground. Each entry
// pairs a faithful TypeScript port of a v8/samples/*.cc file (loaded as raw text
// for display — the port modules are never executed here, so the mirrored-V8
// embedder API they import is not pulled into the app bundle) with the guest
// JavaScript that sample compiles and runs through V8, plus display metadata.
// The playground executes `guestScript` through the real V8->wasm binary inside a
// sandboxed iframe (see src/sandbox.ts). The `guestScript` strings below are the
// authoritative copies the playground runs; each port file repeats its own for
// standalone readability.
import helloWorldPort from "./hello_world.ts?raw";
import processPort from "./process.ts?raw";
import shellPort from "./shell.ts?raw";
import { JIT_TIERUP_GUEST } from "./jit_tierup";

export interface V8Sample {
  /** Stable id used by the selector. */
  id: string;
  /** Display title (the source .cc file name). */
  title: string;
  /** Chromium-relative path of the C++ source that was ported. */
  cc: string;
  /** One-line description of what the sample does. */
  description: string;
  /** The guest JavaScript this sample compiles and runs through V8. */
  guestScript: string;
  /** The faithful TypeScript port source, for display. */
  portSource: string;
}

// The iconic V8 embedding: compile a source string and read the result.
const helloWorldGuest = `'Hello' + ', World!'`;

// process.cc: a JS Process(request) tallies per-host hit counts into an output
// map over the six sample HTTP requests (host maps/requests adapted to in-memory
// JS objects — no host callbacks in the browser V8 context).
const processGuest = `// process.cc: count requests per host into the output map, over the sample set.
function Process(request) {
  output[request.host] = (output[request.host] | 0) + 1;
}
var options = {};
var output = {};
var kSampleRequests = [
  { path: "/process.cc", referrer: "localhost", host: "google.com", userAgent: "firefox" },
  { path: "/",           referrer: "localhost", host: "google.net", userAgent: "firefox" },
  { path: "/",           referrer: "localhost", host: "google.org", userAgent: "safari" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "ie" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "safari" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "firefox" }
];
kSampleRequests.forEach(Process);
JSON.stringify(output);`;

// shell.cc's interactive REPL, adapted to a single representative program that
// returns its final value (print/read/load/quit/version are shell.cc-only C++
// bindings, so the program is pure JS).
const shellGuest = `// A representative shell session, adapted to a single in-memory program.
var fib = n => (n < 2 ? n : fib(n - 1) + fib(n - 2));
var xs = [];
for (var i = 0; i < 15; i++) xs.push(fib(i));
var evens = xs.filter(n => n % 2 === 0);
JSON.stringify({ fib: xs, evens: evens, sum: xs.reduce((a, b) => a + b, 0) });`;

export const SAMPLES: readonly V8Sample[] = [
  {
    id: "hello-world",
    title: "hello-world.cc",
    cc: "v8/samples/hello-world.cc",
    description:
      "The canonical V8 embedding: create an Isolate + Context, compile a source string, run it, and read the result.",
    guestScript: helloWorldGuest,
    portSource: helloWorldPort,
  },
  {
    id: "process",
    title: "process.cc",
    cc: "v8/samples/process.cc",
    description:
      "Embeds a scriptable HTTP request processor: a JS Process(request) tallies per-host hit counts into an output map over the sample requests.",
    guestScript: processGuest,
    portSource: processPort,
  },
  {
    id: "shell",
    title: "shell.cc",
    cc: "v8/samples/shell.cc",
    description:
      "A minimal JavaScript shell: binds print/read/load/quit/version globals, then compiles and executes strings. REPL adapted to a single in-memory program.",
    guestScript: shellGuest,
    portSource: shellPort,
  },
  {
    id: "jit-tierup",
    title: "JIT Tier-Up & Deopt",
    cc: "v8-playground/jit-tierup",
    description:
      "Hot numeric loop that tiers Ignition to Maglev to TurboFan and triggers a shape-change speculative deopt",
    guestScript: JIT_TIERUP_GUEST,
    portSource: JIT_TIERUP_GUEST,
  },
];

export function sampleById(id: string): V8Sample | undefined {
  return SAMPLES.find((s) => s.id === id);
}
