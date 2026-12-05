import assert from "node:assert/strict";
import {
  initV8,
  v8,
  createDefaultPlatform,
  deletePlatform,
  createIsolate,
  createContext,
  HandleScope,
  EscapableHandleScope,
  IsolateScope,
  ContextScope,
  TryCatch,
  Global,
  stringFromUtf8Checked,
  stringToUtf8,
  createFunctionTemplate,
  getTryCatchException,
  getBackingStoreBytes,
  InspectorBridge,
  serializeHeapSnapshot,
} from "../dist/index.js";
import { ShadowRealm } from "../dist/shadowrealm-polyfill/index.js";
import { Compartment, lockdown, harden } from "../dist/ses/index.js";
import {
  JSGlobalContextCreate,
  JSGlobalContextRelease,
  JSStringCreateWithUTF8CString,
  JSEvaluateScript,
  JSValueToNumber,
  JSObjectMakeFunctionWithCallback,
  JSContextGetGlobalObject,
  JSObjectSetProperty,
  JSValueMakeNumber,
} from "../dist/jsc/index.js";
import { RealmSandbox } from "../dist/realm-sandbox/index.js";

export async function runV8ApiTestSuite(wasmModuleFactory, options = {}) {
  const results = [];
  const test = (name, fn) => {
    try {
      fn();
      console.log(`PASS: ${name}`);
      results.push({ name, status: "PASS" });
    } catch (err) {
      console.error(`FAIL: ${name}:`, err);
      throw err;
    }
  };

  const mod = await initV8({
    module: wasmModuleFactory,
    emscriptenOptions: options.emscriptenOptions ?? {},
  });

  if (options.icuData) {
    mod.FS.writeFile("/icudtl.dat", options.icuData);
    v8.V8.initializeICU("/icudtl.dat");
  }
  if (options.snapshotBlob) {
    mod.FS.writeFile("/snapshot_blob.bin", options.snapshotBlob);
    v8.V8.initializeExternalStartupDataFromFile("/snapshot_blob.bin");
  }

  const platform = createDefaultPlatform(2);
  v8.V8.initializePlatform(platform);
  v8.V8.initialize();

  const managed = createIsolate();
  const isolate = managed.isolate;

  try {
    const isoScope = new IsolateScope(isolate);
    try {
      test("1. Basic Script.compile & run + UTF-8 string roundtrip", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          try {
            const src = stringFromUtf8Checked(isolate, "'hello ' + (20 + 22)");
            const script = v8.Script.compile(ctx, src).toLocalChecked();
            const val = script.run(ctx).toLocalChecked();
            const str = val.toString(ctx).toLocalChecked();
            assert.equal(stringToUtf8(isolate, str), "hello 42");
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("2. EscapableHandleScope & strict LIFO enforcement", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          try {
            const esc = new EscapableHandleScope(isolate);
            const inner = stringFromUtf8Checked(isolate, "escaped-value");
            const escaped = esc.escape(inner, v8.String);
            esc.dispose();
            assert.equal(stringToUtf8(isolate, escaped), "escaped-value");

            const s1 = new HandleScope(isolate);
            const s2 = new HandleScope(isolate);
            assert.throws(() => s1.dispose(), RangeError);
            s2.dispose();
            s1.dispose();
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("3. TryCatch captures JS exceptions and messages", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          try {
            const tc = new TryCatch(isolate);
            try {
              const src = stringFromUtf8Checked(isolate, "throw new TypeError('boom-from-guest')");
              const script = v8.Script.compile(ctx, src).toLocalChecked();
              const res = script.run(ctx);
              assert.equal(res.isEmpty(), true);
              assert.equal(tc.hasCaught(), true);
              const exStr = getTryCatchException(tc).toString(ctx).toLocalChecked();
              assert.match(stringToUtf8(isolate, exStr), /boom-from-guest/);
            } finally {
              tc.dispose();
            }
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("4. ObjectTemplate & FunctionTemplate host callbacks + error propagation", () => {
        HandleScope.run(isolate, () => {
          const globalTpl = v8.ObjectTemplate.new(isolate);
          globalTpl.set(
            stringFromUtf8Checked(isolate, "hostAdd"),
            createFunctionTemplate(isolate, (info) => {
              const ctx = info.getIsolate().getCurrentContext();
              const a = info.get(0).numberValue(ctx).fromMaybe(0);
              const b = info.get(1).numberValue(ctx).fromMaybe(0);
              info.getReturnValue().setNumber(a + b);
            }),
            v8.PropertyAttribute.None,
          );
          globalTpl.set(
            stringFromUtf8Checked(isolate, "hostFail"),
            createFunctionTemplate(isolate, () => {
              throw new Error("host-error-42");
            }),
            v8.PropertyAttribute.None,
          );

          const ctx = createContext(isolate, globalTpl);
          const ctxScope = new ContextScope(ctx);
          try {
            const s1 = v8.Script.compile(
              ctx,
              stringFromUtf8Checked(isolate, "hostAdd(19, 23)"),
            ).toLocalChecked();
            assert.equal(s1.run(ctx).toLocalChecked().int32Value(ctx).fromJust(), 42);

            const s2 = v8.Script.compile(
              ctx,
              stringFromUtf8Checked(isolate, "(() => { try { hostFail(); } catch (e) { return e.message; } })()"),
            ).toLocalChecked();
            const msg = s2.run(ctx).toLocalChecked().toString(ctx).toLocalChecked();
            assert.equal(stringToUtf8(isolate, msg), "host-error-42");
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("5. Global<T> handle persists across HandleScope exit", () => {
        let persistent;
        HandleScope.run(isolate, () => {
          const s = stringFromUtf8Checked(isolate, "persisted-across-scopes");
          persistent = new Global(isolate, s, v8.String);
        });
        HandleScope.run(isolate, () => {
          const local = persistent.get(isolate);
          assert.equal(stringToUtf8(isolate, local), "persisted-across-scopes");
        });
        persistent.reset();
        assert.equal(persistent.isEmpty(), true);
      });

      test("6. Zero-copy ArrayBuffer & BackingStore shared view", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          try {
            const ab = v8.ArrayBuffer.new(isolate, 16, v8.BackingStoreInitializationMode.kZeroInitialized);
            const bs = ab.getBackingStore();
            try {
              const hostBytes = getBackingStoreBytes(bs);
              hostBytes[0] = 0xde;
              hostBytes[1] = 0xad;
              hostBytes[2] = 0xbe;
              hostBytes[3] = 0xef;
              ctx.global().set(ctx, stringFromUtf8Checked(isolate, "sharedBuf"), ab);
              const script = v8.Script.compile(
                ctx,
                stringFromUtf8Checked(
                  isolate,
                  "const u = new Uint8Array(sharedBuf); u[4] = 99; (u[0] << 8) | u[1];",
                ),
              ).toLocalChecked();
              const val = script.run(ctx).toLocalChecked().int32Value(ctx).fromJust();
              assert.equal(val, 0xdead);
              assert.equal(hostBytes[4], 99);
            } finally {
              bs.dispose();
            }
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("7. V8Inspector Chrome DevTools Protocol session", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          const responses = [];
          const insp = new InspectorBridge(isolate);
          try {
            insp.contextCreated(ctx, 1, "main");
            const sess = insp.connect(1, {
              sendResponse(callId, message) {
                responses.push({ callId, message: JSON.parse(message) });
              },
              sendNotification() {},
            });
            try {
              sess.dispatchProtocolMessage(JSON.stringify({ id: 1, method: "Runtime.enable" }));
              sess.dispatchProtocolMessage(
                JSON.stringify({
                  id: 2,
                  method: "Runtime.evaluate",
                  params: { expression: "6 * 7" },
                }),
              );
              const evalResp = responses.find((r) => r.callId === 2);
              assert.ok(evalResp, "Expected CDP Runtime.evaluate response");
              assert.equal(evalResp.message.result.result.value, 42);
            } finally {
              sess.dispose();
            }
          } finally {
            insp.dispose();
            ctxScope.dispose();
          }
        });
      });

      test("8. HeapProfiler snapshot serialization", () => {
        HandleScope.run(isolate, () => {
          const ctx = createContext(isolate);
          const ctxScope = new ContextScope(ctx);
          try {
            const profiler = isolate.getHeapProfiler();
            assert.ok(profiler);
            const snap = profiler.takeHeapSnapshot();
            assert.ok(snap);
            const json = serializeHeapSnapshot(snap);
            assert.ok(json.startsWith("{"), "Expected JSON heap snapshot");
            assert.ok(json.includes("snapshot"));
            snap.delete();
          } finally {
            ctxScope.dispose();
          }
        });
      });

      test("9. Subpath /shadowrealm-polyfill: TC39 ShadowRealm over V8-wasm", () => {
        const sr = new ShadowRealm({ isolate });
        try {
          assert.equal(sr.evaluate("20 + 22"), 42);
          const add = sr.evaluate("(a, b) => a + b");
          assert.equal(typeof add, "function");
          assert.equal(add(17, 25), 42);
          assert.throws(() => sr.evaluate("({ notPrimitive: 1 })"), TypeError);
        } finally {
          sr.dispose();
        }
      });

      test("10. Subpath /ses: Compartment + lockdown + harden over V8-wasm", () => {
        lockdown();
        const frozen = harden({ nested: { x: 1 } });
        assert.equal(Object.isFrozen(frozen.nested), true);
        const comp = new Compartment({ answer: 40, bump: (n) => n + 2 }, {}, { isolate });
        try {
          assert.equal(comp.evaluate("bump(answer)"), 42);
          assert.equal(comp.globalThis.answer, 40);
        } finally {
          comp.dispose();
        }
      });

      test("11. Subpath /jsc: JavaScriptCore C-API drop-in over V8-wasm", () => {
        const jscCtx = JSGlobalContextCreate(isolate);
        try {
          const globalObj = JSContextGetGlobalObject(jscCtx);
          const cb = JSObjectMakeFunctionWithCallback(jscCtx, null, (c, _this, args) => {
            const a = JSValueToNumber(c, args[0]);
            const b = JSValueToNumber(c, args[1]);
            return JSValueMakeNumber(c, a * b);
          });
          JSObjectSetProperty(jscCtx, globalObj, JSStringCreateWithUTF8CString("mul"), cb);
          const val = JSEvaluateScript(jscCtx, JSStringCreateWithUTF8CString("mul(6, 7)"));
          assert.ok(val);
          assert.equal(JSValueToNumber(jscCtx, val), 42);
        } finally {
          JSGlobalContextRelease(jscCtx);
        }
      });

      test("12. Subpath /realm-sandbox: shared realm multi-script execution", () => {
        const sb = new RealmSandbox({ isolate, globals: { base: 30 } });
        try {
          sb.runScript("var shared = base + 12;");
          assert.equal(sb.runScript("shared"), 42);
        } finally {
          sb.dispose();
        }
      });
    } finally {
      isoScope.dispose();
    }
  } finally {
    managed.dispose();
    v8.V8.dispose();
    v8.V8.disposePlatform();
    deletePlatform(platform);
  }

  return results;
}
