# v8-playground

A self-contained, in-browser playground for executing JavaScript and inspecting
the results. Two engines, diffable side by side:

- **Host V8** — the page's own V8, run in a fresh worker per execution.
- **V8-wasm** — our compiled `target_os="web"` V8 build, instantiated client-side.

Nothing executes server-side: Vite serves the wasm artifacts and the in-tree
test corpus read-only; the browser does all the work.

## Stack

- **SolidJS** + **Kobalte** (`@kobalte/core`, headless tabs/tooltip).
- **monaco-editor** + **Shiki** (`@shikijs/monaco`), themed with **Catppuccin**
  (`catppuccin-mocha` dark / `catppuccin-latte` light, switched live alongside
  the UI palette from `@catppuccin/palette`).
- **Vite** with: a custom plugin (`vite-plugin-v8.ts`) for build artifacts +
  build metadata + test corpus, `vite-plugin-solid`, gzip/brotli precompression,
  `rollup-plugin-visualizer` (`dist/stats.html`), and dev `vite-plugin-inspect`.
- **Bun** as the package manager / dev runtime.

## Run

```
bun install
bun run dev      # http://localhost:5190
bun run build    # minified, pre-compressed; treemap in dist/stats.html
```

## Features

Result inspector (collapsible tree), console capture (levels / groups / timers /
count / table), exception markers in the gutter, execution timing, V8 heap stats
(`performance.memory`), benchmark mode (warm + optimize + sampled ops/sec), the
in-tree conformance suites (mjsunit / intl / message; test262 when checked out)
loadable + runnable, share-via-URL, and the wasm build's size + build time.

## On the V8-wasm engine

The playground points the V8-wasm engine at the newest
`out/*/v8_hello_world.{js,wasm}` it finds and reports its size / build time. The
current sample is compiled `-sNODERAWFS=1` and loads `gen/v8/embedded.wasm`,
`snapshot_blob.bin`, and `icudtl.dat` through Node's filesystem, so it is
**node-only** and fails closed in the browser with an explanatory message. A
browser-targeted build (`-sENVIRONMENT=web` with those blobs fetched or embedded)
is required to run it in-page; the loader and code-input forwarding (`V8PG_SOURCE`)
are already wired for when that build exists.
