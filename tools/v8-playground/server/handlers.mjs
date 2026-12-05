// Read-only parse of a build's embedded.wasm builtin-name map
// (gen/v8/embedded.wasm.names). Each line is "<index> <status> <BuiltinName>";
// the interpreter's Ignition bytecode handlers are the builtins whose name ends
// in "Handler" (e.g. "LdarHandler", "AddHandler", "ShortStarHandler"). Those are
// real functions inside gen/v8/embedded.wasm — the wasm code the jitless engine
// tail-dispatches to for each bytecode. Returning the name->index map lets the
// playground draw the true "Ignition bytecode -> wasm interpreter handler"
// pipeline edge from the actual build artifact, not a guess.
import { readFile, stat } from "node:fs/promises";
import { existsSync } from "node:fs";
import { join } from "node:path";

const LINE = /^(\d+)\s+\S+\s+(\S+)\s*$/;

export async function handlerIndex(outRoot, buildId) {
  if (buildId.includes("/") || buildId.includes("..")) return null;
  const namesPath = join(outRoot, buildId, "gen", "v8", "embedded.wasm.names");
  if (!existsSync(namesPath)) return null;
  const txt = await readFile(namesPath, "utf8");
  const handlers = {};
  let totalBuiltins = 0;
  let handlerCount = 0;
  for (const line of txt.split("\n")) {
    const m = LINE.exec(line);
    if (!m) continue;
    totalBuiltins++;
    const idx = Number(m[1]);
    const name = m[2];
    if (name.endsWith("Handler")) {
      handlers[name] = idx;
      handlerCount++;
    }
  }
  let embeddedSize = null;
  try {
    embeddedSize = (await stat(join(outRoot, buildId, "gen", "v8", "embedded.wasm"))).size;
  } catch {}
  return {
    build: buildId,
    namesPath,
    totalBuiltins,
    handlerCount,
    embeddedSize,
    handlers,
  };
}
