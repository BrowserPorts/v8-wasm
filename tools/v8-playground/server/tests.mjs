// Read-only access to V8's in-tree conformance suites (mjsunit, message, intl)
// plus test262 when its DEPS data tree is checked out. Used to evaluate the same
// program under native V8 and the wasm V8 build and diff the outcomes.
import { readdir, stat, readFile } from "node:fs/promises";
import { existsSync } from "node:fs";
import { join, relative, sep } from "node:path";

const MAX_FILE = 512 * 1024;

const SUITES = {
  mjsunit: { dir: ["test", "mjsunit"], harness: ["test", "mjsunit", "mjsunit.js"], label: "mjsunit" },
  intl: { dir: ["test", "intl"], harness: ["test", "intl", "assert.js"], label: "intl" },
  message: { dir: ["test", "message"], harness: null, label: "message" },
  test262: { dir: ["test", "test262", "data", "test"], harness: null, label: "test262" },
};

export async function suiteInfo(v8Root) {
  const out = [];
  for (const [id, cfg] of Object.entries(SUITES)) {
    const dir = join(v8Root, ...cfg.dir);
    const available = existsSync(dir);
    let count = 0;
    if (available) count = await countJs(dir, 4000);
    out.push({ id, label: cfg.label, available, count, dir });
  }
  return out;
}

async function countJs(dir, cap) {
  let n = 0;
  const stack = [dir];
  while (stack.length && n < cap) {
    const cur = stack.pop();
    let ents;
    try {
      ents = await readdir(cur, { withFileTypes: true });
    } catch {
      continue;
    }
    for (const e of ents) {
      if (e.isDirectory()) stack.push(join(cur, e.name));
      else if (e.name.endsWith(".js") && !e.name.endsWith("_FIXTURE.js")) n++;
      if (n >= cap) break;
    }
  }
  return n;
}

export async function listTests(v8Root, suite, { filter = "", limit = 400 } = {}) {
  const cfg = SUITES[suite];
  if (!cfg) return { error: "unknown suite" };
  const root = join(v8Root, ...cfg.dir);
  if (!existsSync(root)) return { available: false, tests: [] };
  const f = filter.toLowerCase();
  const tests = [];
  const stack = [root];
  while (stack.length && tests.length < limit) {
    const cur = stack.pop();
    let ents;
    try {
      ents = await readdir(cur, { withFileTypes: true });
    } catch {
      continue;
    }
    ents.sort((a, b) => (a.name < b.name ? -1 : 1));
    for (const e of ents) {
      const full = join(cur, e.name);
      if (e.isDirectory()) {
        if (["FIXTURES", "intl402"].includes(e.name) && suite !== "test262") continue;
        stack.push(full);
      } else if (e.name.endsWith(".js") && !e.name.endsWith("_FIXTURE.js")) {
        const rel = relative(root, full).split(sep).join("/");
        if (!f || rel.toLowerCase().includes(f)) {
          let size = 0;
          try {
            size = (await stat(full)).size;
          } catch {}
          tests.push({ name: rel, size });
        }
      }
      if (tests.length >= limit) break;
    }
  }
  tests.sort((a, b) => (a.name < b.name ? -1 : 1));
  return { available: true, tests, truncated: tests.length >= limit };
}

function safeJoin(root, rel) {
  const full = join(root, rel);
  if (!full.startsWith(root)) return null;
  return full;
}

export async function readTest(v8Root, suite, name) {
  const cfg = SUITES[suite];
  if (!cfg) return { error: "unknown suite" };
  const root = join(v8Root, ...cfg.dir);
  const full = safeJoin(root, name);
  if (!full || !existsSync(full)) return { error: "not found" };
  const st = await stat(full);
  if (st.size > MAX_FILE) return { error: "file too large", size: st.size };
  const code = await readFile(full, "utf8");
  return { name, code, size: st.size, flags: parseTestFlags(suite, code) };
}

// Pull the d8/test-runner flags a test asks for so we can mirror them natively.
function parseTestFlags(suite, code) {
  const flags = new Set();
  // mjsunit/message: // Flags: --foo --bar
  const m = code.match(/\/\/\s*Flags:\s*(.+)/i);
  if (m) for (const tok of m[1].split(/\s+/)) if (tok.startsWith("--")) flags.add(tok);
  if (/%[A-Z]/.test(code)) flags.add("--allow-natives-syntax");
  return [...flags];
}

// Assemble a runnable program: d8 shims + suite harness + the test body.
export async function assembleProgram(v8Root, suite, name) {
  const t = await readTest(v8Root, suite, name);
  if (t.error) return t;
  const cfg = SUITES[suite];
  let harness = "";
  if (cfg.harness) {
    const hp = join(v8Root, ...cfg.harness);
    if (existsSync(hp)) harness = await readFile(hp, "utf8");
  }
  const shim = D8_SHIM;
  const program = `${shim}\n${harness}\n//# --- test body: ${name} ---\n${t.code}\n`;
  return { name, suite, flags: t.flags, program, harnessBytes: harness.length, testBytes: t.code.length };
}

// Minimal d8 surface so in-tree tests run under node V8 without a real d8.
const D8_SHIM = `(function(g){
  if (typeof g.print !== 'function') g.print = (...a)=>console.log(...a);
  if (typeof g.printErr !== 'function') g.printErr = (...a)=>console.error(...a);
  if (typeof g.write !== 'function') g.write = (...a)=>console.log(...a);
  if (typeof g.read !== 'function') g.read = ()=>{ throw new Error('read() unsupported in playground'); };
  if (typeof g.readbuffer !== 'function') g.readbuffer = ()=>{ throw new Error('readbuffer() unsupported'); };
  if (typeof g.load !== 'function') g.load = ()=>{};
  if (typeof g.quit !== 'function') g.quit = (c)=>{ if (typeof process!=='undefined') process.exit(c||0); };
  if (typeof g.gc !== 'function') g.gc = ()=>{ try { globalThis.gc && globalThis.gc(); } catch(e){} };
  if (typeof g.version !== 'function') g.version = ()=> (typeof process!=='undefined'? process.versions.v8 : 'unknown');
  if (typeof g.d8 === 'undefined') g.d8 = { file:{ execute:()=>{} }, test:{}, log:{ getAndStop:()=>'' } };
  if (typeof g.testRunner === 'undefined') g.testRunner = { quit:(c)=>g.quit(c) };
})(globalThis);`;
