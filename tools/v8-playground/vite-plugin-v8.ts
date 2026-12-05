// Read-only Vite middleware: serves the wasm V8 build artifacts to the browser,
// reports build metadata (size / build time), and exposes the in-tree test
// corpus. No guest code executes server-side — the browser instantiates the
// wasm; the only server-side compute is read-only decoding of embedded.wasm
// function bodies for the /v8api/wasmfn disassembly endpoint.
import type { Plugin } from "vite";
import { createReadStream } from "node:fs";
import { dirname, join } from "node:path";
import { fileURLToPath } from "node:url";
import { discoverBuilds, assetPath, ASSET_MIME } from "./server/wasm.mjs";
import { suiteInfo, listTests, assembleProgram, readTest } from "./server/tests.mjs";
import { handlerIndex } from "./server/handlers.mjs";
import { disassembleFunction } from "./server/disasm.mjs";

const __dir = dirname(fileURLToPath(import.meta.url));
const v8Root = dirname(dirname(__dir));
const srcRoot = dirname(v8Root);
const outRoot = process.env.V8_WASM_OUT_ROOT || join(srcRoot, "shadow", "src", "out");

function json(res: any, body: unknown, status = 200) {
  const s = JSON.stringify(body);
  res.statusCode = status;
  res.setHeader("content-type", "application/json; charset=utf-8");
  res.setHeader("cache-control", "no-store");
  res.end(s);
}

async function handle(req: any, res: any, next: () => void) {
  const url = new URL(req.url, "http://localhost");
  const p = url.pathname;
  try {
    if (p === "/v8api/builds") {
      const builds = await discoverBuilds(outRoot);
      return json(res, { outRoot, builds });
    }
    if (p === "/v8api/handlers") {
      const build = url.searchParams.get("build") || "";
      const idx = await handlerIndex(outRoot, build);
      if (!idx) return json(res, { error: "no embedded.wasm.names for build " + build }, 404);
      return json(res, idx);
    }
    if (p === "/v8api/wasmfn") {
      const build = url.searchParams.get("build") || "";
      const index = Number(url.searchParams.get("index"));
      const limit = Math.min(20000, Math.max(1, Number(url.searchParams.get("limit") || 4000)));
      const dis = await disassembleFunction(outRoot, build, index, limit);
      return json(res, dis, "error" in dis ? 404 : 200);
    }
    if (p === "/v8api/suites") {
      return json(res, { suites: await suiteInfo(v8Root) });
    }
    if (p === "/v8api/tests") {
      const suite = url.searchParams.get("suite") || "mjsunit";
      const filter = url.searchParams.get("filter") || "";
      const limit = Number(url.searchParams.get("limit") || 400);
      return json(res, await listTests(v8Root, suite, { filter, limit }));
    }
    if (p === "/v8api/test") {
      const suite = url.searchParams.get("suite") || "mjsunit";
      const name = url.searchParams.get("name") || "";
      const raw = url.searchParams.get("raw") === "1";
      return json(res, raw ? await readTest(v8Root, suite, name) : await assembleProgram(v8Root, suite, name));
    }
    if (p.startsWith("/v8wasm/")) {
      const parts = p.slice("/v8wasm/".length).split("/");
      const buildId = parts.shift() || "";
      const file = parts.join("/");
      const full = assetPath(outRoot, buildId, file);
      if (!full) {
        res.statusCode = 404;
        return res.end("not found");
      }
      res.setHeader("content-type", (ASSET_MIME as Record<string, string>)[file] || "application/octet-stream");
      res.setHeader("cache-control", "no-store");
      res.setHeader("cross-origin-opener-policy", "same-origin");
      res.setHeader("cross-origin-embedder-policy", "require-corp");
      res.setHeader("cross-origin-resource-policy", "cross-origin");
      res.setHeader("access-control-allow-origin", "*");
      return createReadStream(full).pipe(res);
    }
  } catch (e: any) {
    return json(res, { error: String(e?.stack || e) }, 500);
  }
  next();
}

export default function v8Playground(): Plugin {
  return {
    name: "v8-playground",
    configureServer(server) {
      server.middlewares.use((req, res, next) => {
        if (req.url && (req.url.startsWith("/v8api/") || req.url.startsWith("/v8wasm/"))) {
          handle(req, res, next);
        } else next();
      });
    },
    configurePreviewServer(server) {
      server.middlewares.use((req, res, next) => {
        if (req.url && (req.url.startsWith("/v8api/") || req.url.startsWith("/v8wasm/"))) {
          handle(req, res, next);
        } else next();
      });
    },
  };
}
