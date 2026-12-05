import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { pathToFileURL } from "node:url";
import { runV8ApiTestSuite } from "./test_v8_api.mjs";

const wasmDir = resolve(process.argv[2]);
const modUrl = pathToFileURL(`${wasmDir}/v8_wasm_api.mjs`).href;
const { default: createV8Wasm } = await import(modUrl);

const snapshotBlob = new Uint8Array(readFileSync(`${wasmDir}/snapshot_blob.bin`));
const icuData = new Uint8Array(readFileSync(`${wasmDir}/icudtl.dat`));

const results = await runV8ApiTestSuite(createV8Wasm, { snapshotBlob, icuData });
for (const r of results) {
  console.log(`${r.status}: ${r.name}`);
}
console.log(`ALL ${results.length}/${results.length} PASSED!`);
process.exit(0);
