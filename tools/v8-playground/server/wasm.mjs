// Read-only discovery of full-JIT V8-wasm browser builds (out/*/wasm/d8_web.{mjs,wasm}
// and out/*/wasm/v8_wasm_api.{mjs,wasm}).
import { readdir, stat } from "node:fs/promises";
import { existsSync } from "node:fs";
import { join } from "node:path";

export const ASSET_MIME = {
  "d8_web.mjs": "text/javascript; charset=utf-8",
  "d8_web.wasm": "application/wasm",
  "v8_wasm_api.mjs": "text/javascript; charset=utf-8",
  "v8_wasm_api.wasm": "application/wasm",
  "d8.cjs": "text/javascript; charset=utf-8",
  "d8.wasm": "application/wasm",
  "snapshot_blob.bin": "application/octet-stream",
  "icudtl.dat": "application/octet-stream",
};

export async function discoverBuilds(outRoot) {
  if (!existsSync(outRoot)) return [];
  let dirs;
  try {
    dirs = await readdir(outRoot, { withFileTypes: true });
  } catch {
    return [];
  }
  const builds = [];
  for (const d of dirs) {
    if (!d.isDirectory()) continue;
    const wasmDir = join(outRoot, d.name, "wasm");
    const dir = existsSync(wasmDir) ? wasmDir : join(outRoot, d.name);

    const hasD8Web = existsSync(join(dir, "d8_web.mjs")) && existsSync(join(dir, "d8_web.wasm"));
    const hasApiWeb = existsSync(join(dir, "v8_wasm_api.mjs")) && existsSync(join(dir, "v8_wasm_api.wasm"));
    const hasD8Node = existsSync(join(dir, "d8.cjs")) && existsSync(join(dir, "d8.wasm"));
    if (!hasD8Web && !hasApiWeb && !hasD8Node) continue;

    const browser = hasD8Web || hasApiWeb;
    const glueFile = hasD8Web ? "d8_web.mjs" : hasApiWeb ? "v8_wasm_api.mjs" : "d8.cjs";
    const wasmFile = hasD8Web ? "d8_web.wasm" : hasApiWeb ? "v8_wasm_api.wasm" : "d8.wasm";

    let wasmStat;
    try {
      wasmStat = await stat(join(dir, wasmFile));
    } catch {
      continue;
    }

    const info = {
      id: d.name,
      browser,
      hasApi: hasApiWeb,
      glueFile,
      wasmFile,
      wasmSize: wasmStat.size,
      builtAt: wasmStat.mtimeMs,
      hasEmbedded: false,
      hasIcu: existsSync(join(dir, "icudtl.dat")),
      hasSnapshot: existsSync(join(dir, "snapshot_blob.bin")),
    };
    for (const [rel, key] of [
      ["snapshot_blob.bin", "snapshotSize"],
      ["icudtl.dat", "icuSize"],
      ["mksnapshot.wasm", "mksnapshotSize"],
      [glueFile, "glueSize"],
    ]) {
      try {
        info[key] = (await stat(join(dir, rel))).size;
      } catch {}
    }
    builds.push(info);
  }
  builds.sort((a, b) => Number(b.browser) - Number(a.browser) || b.builtAt - a.builtAt);
  return builds;
}

export function assetPath(outRoot, buildId, file) {
  if (!Object.prototype.hasOwnProperty.call(ASSET_MIME, file)) return null;
  if (buildId.includes("/") || buildId.includes("..") || file.includes("..")) return null;
  const wasmDirPath = join(outRoot, buildId, "wasm", file);
  if (existsSync(wasmDirPath)) return wasmDirPath;
  const directPath = join(outRoot, buildId, file);
  if (existsSync(directPath)) return directPath;
  return null;
}
