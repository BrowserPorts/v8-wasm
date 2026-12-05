import { fileURLToPath } from "node:url";
import { defineConfig, type PluginOption } from "vite";
import solid from "vite-plugin-solid";
import Icons from "unplugin-icons/vite";
import { compression } from "vite-plugin-compression2";
import { visualizer } from "rollup-plugin-visualizer";
import Inspect from "vite-plugin-inspect";
import v8Playground from "./vite-plugin-v8";

const COOP_COEP_HEADERS = {
  "Cross-Origin-Opener-Policy": "same-origin",
  "Cross-Origin-Embedder-Policy": "require-corp",
  "Cross-Origin-Resource-Policy": "cross-origin",
};

const isReleaseBundle = process.env.V8_PG_RELEASE_BUNDLE === "1";

export default defineConfig({
  plugins: [
    solid(),
    Icons({ compiler: "solid", autoInstall: false }) as PluginOption,
    v8Playground(),
    ...(isReleaseBundle
      ? [
          Inspect(),
          compression({ algorithms: ["gzip", "brotliCompress"], exclude: [/\.(br|gz)$/], threshold: 1024 }),
          visualizer({ filename: "dist/stats.html", gzipSize: true, brotliSize: true, template: "treemap" }),
        ]
      : []),
  ],
  resolve: {
    alias: [
      {
        find: "@ferrochrome/v8/shadowrealm-polyfill",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/shadowrealm-polyfill/index.ts", import.meta.url)),
      },
      {
        find: "@ferrochrome/v8/jsc",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/jsc/index.ts", import.meta.url)),
      },
      {
        find: "@ferrochrome/v8/ses",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/ses/index.ts", import.meta.url)),
      },
      {
        find: "@ferrochrome/v8/realm-sandbox",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/realm-sandbox/index.ts", import.meta.url)),
      },
      {
        find: "@ferrochrome/v8",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/index.ts", import.meta.url)),
      },
      // Compatibility aliases for salvaged playground subpaths.
      {
        find: "@browser-ports/v8-wasm/shadowrealm-polyfill",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/shadowrealm-polyfill/index.ts", import.meta.url)),
      },
      {
        find: "@browser-ports/v8-wasm/jsc",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/jsc/index.ts", import.meta.url)),
      },
      {
        find: "@browser-ports/v8-wasm/ses",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/ses/index.ts", import.meta.url)),
      },
      {
        find: "@browser-ports/v8-wasm",
        replacement: fileURLToPath(new URL("../wasm-ts-api/src/index.ts", import.meta.url)),
      },
    ],
  },
  server: {
    port: 5190,
    host: true,
    headers: COOP_COEP_HEADERS,
    fs: { allow: [".", "..", "../..", "../../.."] },
  },
  preview: {
    headers: COOP_COEP_HEADERS,
  },
  worker: {
    format: "es",
  },
  build: {
    target: "esnext",
    minify: true,
    sourcemap: false,
    chunkSizeWarningLimit: 4096,
    rollupOptions: {
      output: {
        manualChunks(id) {
          if (id.includes("monaco-editor")) return "monaco";
          if (id.includes("shiki") || id.includes("@shikijs")) return "shiki";
          if (id.includes("solid-js")) return "solid";
          return undefined;
        },
      },
    },
  },
});
