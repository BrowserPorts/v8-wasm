/**
 * `@browser-ports/v8-wasm` — Full V8 C++ public API for TypeScript over V8-wasm,
 * plus lifecycle helpers, host callback bridges, Chrome DevTools Protocol inspector
 * bindings, and cross-realm `GuestRealm` / `Membrane` isolation.
 *
 * @module
 */

export * from "./runtime.js";
export * from "./gen/v8_api.js";
export * from "./realm.js";

import {
  V8WasmExports,
  setWasmModule,
  getWasm,
  registerCallback,
  unregisterCallback,
  withUtf8Bytes,
  readStringView,
  MaybeLocal,
  FunctionCallbackInfo,
  TryCatch as CoreTryCatch,
} from "./runtime.js";
import * as gen from "./gen/v8_api.js";

/**
 * Configuration passed to {@link initV8} to load or attach a V8-wasm module.
 */
export interface InitV8Options {
  /** Pre-loaded Emscripten module or modularized factory function `() => Promise<Module>`. */
  module?: V8WasmExports | ((opts?: Record<string, any>) => Promise<V8WasmExports>);
  /** Optional Emscripten module overrides (e.g. `locateFile`, `wasmBinary`). */
  emscriptenOptions?: Record<string, any>;
}

/**
 * Initializes the V8-wasm runtime by instantiating (or attaching) the Emscripten
 * module and registering its linear-memory scratch buffer.
 *
 * Must be awaited once before calling `v8.V8.initialize()`, creating a platform,
 * or allocating isolates and realms.
 *
 * @param options - Module factory or pre-instantiated exports and optional Emscripten overrides.
 * @returns The initialized {@link V8WasmExports} module instance.
 * @throws `Error` if `options.module` is omitted.
 */
export async function initV8(options: InitV8Options): Promise<V8WasmExports> {
  if (!options?.module) {
    throw new Error("initV8 requires { module } pointing to the generated v8_wasm_api ES module factory or instance.");
  }
  const mod =
    typeof options.module === "function"
      ? await options.module(options.emscriptenOptions ?? {})
      : options.module;
  setWasmModule(mod);
  return mod;
}

/**
 * Creates a default V8 `Platform` backed by a background worker thread pool,
 * mirroring `v8::platform::NewDefaultPlatform()`.
 *
 * Pass the returned handle to `v8.V8.initializePlatform(platform)` before calling
 * `v8.V8.initialize()`. Dispose with {@link deletePlatform} after `v8.V8.disposePlatform()`.
 *
 * @param threadPoolSize - Number of worker threads (`0` selects V8's default concurrency).
 * @returns Handle to the allocated `Platform`.
 */
export function createDefaultPlatform(threadPoolSize = 0): gen.Platform {
  return new gen.Platform(getWasm()._v8_api_new_default_platform(threadPoolSize | 0) >>> 0);
}

/**
 * Creates a single-threaded V8 `Platform` with no background worker threads,
 * mirroring `v8::platform::NewSingleThreadedDefaultPlatform()`.
 *
 * Suited for main-thread or dedicated Web Worker embeddings where deterministic
 * foreground pumping via {@link pumpMessageLoop} is preferred.
 *
 * @returns Handle to the allocated single-threaded `Platform`.
 */
export function createSingleThreadedDefaultPlatform(): gen.Platform {
  return new gen.Platform(getWasm()._v8_api_new_single_threaded_default_platform() >>> 0);
}

/**
 * Destroys a `Platform` created by {@link createDefaultPlatform} or
 * {@link createSingleThreadedDefaultPlatform}.
 *
 * Call only after `v8.V8.dispose()` and `v8.V8.disposePlatform()`.
 *
 * @param platform - Platform handle to free.
 */
export function deletePlatform(platform: gen.Platform): void {
  getWasm()._v8_api_delete_platform(platform.ptr);
}

/**
 * Runs pending foreground tasks queued for `isolate` on `platform`,
 * mirroring `v8::platform::PumpMessageLoop()`.
 *
 * @param platform - Active V8 `Platform`.
 * @param isolate - Target `Isolate` whose foreground task queue should be pumped.
 * @param waitForWork - When `true`, blocks until at least one task is available (default `false`).
 * @returns `true` if a task was executed; `false` if the queue was empty.
 */
export function pumpMessageLoop(
  platform: gen.Platform,
  isolate: gen.Isolate,
  waitForWork = false,
): boolean {
  return getWasm()._v8_api_pump_message_loop(platform.ptr, isolate.ptr, waitForWork ? 1 : 0) !== 0;
}

/**
 * Runs pending idle tasks for `isolate` up to the given time budget,
 * mirroring `v8::platform::RunIdleTasks()`.
 *
 * @param platform - Active V8 `Platform`.
 * @param isolate - Target `Isolate`.
 * @param idleTimeSeconds - Maximum idle time budget in seconds.
 */
export function runIdleTasks(
  platform: gen.Platform,
  isolate: gen.Isolate,
  idleTimeSeconds: number,
): void {
  getWasm()._v8_api_run_idle_tasks(platform.ptr, isolate.ptr, idleTimeSeconds);
}

/**
 * Notifies `platform` that `isolate` is shutting down so queued background work
 * for that isolate can be cancelled, mirroring `v8::platform::NotifyIsolateShutdown()`.
 *
 * @param platform - Active V8 `Platform`.
 * @param isolate - `Isolate` being shut down.
 */
export function notifyIsolateShutdown(platform: gen.Platform, isolate: gen.Isolate): void {
  getWasm()._v8_api_notify_isolate_shutdown(platform.ptr, isolate.ptr);
}

/**
 * Options for {@link createIsolate}.
 */
export interface CreateIsolateOptions {
  /** Custom `ArrayBuffer.Allocator` to attach to the isolate. If omitted, a default allocator is created and owned by the returned {@link ManagedIsolate}. */
  arrayBufferAllocator?: gen.ArrayBufferAllocator;
}

/**
 * Lifecycle wrapper returned by {@link createIsolate} that owns a `v8.Isolate` and
 * (when auto-created) its `ArrayBufferAllocator`. Supports `using` disposal.
 */
export interface ManagedIsolate {
  /** The allocated V8 `Isolate` handle. */
  isolate: gen.Isolate;
  /** The `ArrayBufferAllocator` configured on the isolate. */
  allocator: gen.ArrayBufferAllocator;
  /** Disposes the `Isolate` and frees the default `ArrayBufferAllocator` (if owned). Idempotent. */
  dispose(): void;
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void;
}

/**
 * Allocates and initializes a new V8 `Isolate` with a default (or caller-supplied)
 * `ArrayBufferAllocator`, mirroring `v8::Isolate::New(create_params)`.
 *
 * @param options - Optional isolate creation parameters.
 * @returns A {@link ManagedIsolate} owning the isolate lifecycle.
 */
export function createIsolate(options: CreateIsolateOptions = {}): ManagedIsolate {
  const w = getWasm();
  const ownsAllocator = !options.arrayBufferAllocator;
  const allocator =
    options.arrayBufferAllocator ??
    new gen.ArrayBufferAllocator(w._v8_api_array_buffer_allocator_new_default() >>> 0);
  const paramsPtr = w._v8_api_create_params_new() >>> 0;
  try {
    w._v8_api_create_params_set_allocator(paramsPtr, allocator.ptr);
    const isoPtr = w._v8_api_isolate_new(paramsPtr) >>> 0;
    const isolate = new gen.Isolate(isoPtr);
    let disposed = false;
    const dispose = () => {
      if (disposed) return;
      disposed = true;
      w._v8_api_isolate_dispose(isolate.ptr);
      if (ownsAllocator) {
        w._v8_api_array_buffer_allocator_delete(allocator.ptr);
      }
    };
    return {
      isolate,
      allocator,
      dispose,
      [Symbol.dispose]: dispose,
    };
  } finally {
    w._v8_api_create_params_delete(paramsPtr);
  }
}

/**
 * Allocates a V8 `String` from a host JavaScript string via UTF-8 encoding,
 * mirroring `v8::String::NewFromUtf8()`.
 *
 * Must be called inside an active {@link HandleScope} on `isolate`.
 *
 * @param isolate - Target V8 `Isolate`.
 * @param text - Host string to copy into V8.
 * @param type - String allocation type (`NewStringType.kNormal` or `NewStringType.kInternalized`).
 * @returns `MaybeLocal<V8String>` (empty if allocation fails or exceeds max string length).
 */
export function stringFromUtf8(
  isolate: gen.Isolate,
  text: string,
  type: gen.NewStringType = gen.NewStringType.kNormal,
): MaybeLocal<gen.V8String> {
  return withUtf8Bytes(text, (ptr, len) => {
    const bits = getWasm()._v8_api_string_new_from_utf8(isolate.ptr, ptr, len, type) >>> 0;
    return new MaybeLocal(bits, gen.V8String);
  });
}

/**
 * Convenience wrapper around {@link stringFromUtf8} that unwraps via `.toLocalChecked()`.
 *
 * @param isolate - Target V8 `Isolate`.
 * @param text - Host string to copy into V8.
 * @param type - String allocation type (default `NewStringType.kNormal`).
 * @returns Non-empty `V8String` handle.
 */
export function stringFromUtf8Checked(
  isolate: gen.Isolate,
  text: string,
  type: gen.NewStringType = gen.NewStringType.kNormal,
): gen.V8String {
  return stringFromUtf8(isolate, text, type).toLocalChecked();
}

/**
 * Copies a V8 `String` out of V8-wasm linear memory into a host JavaScript string
 * using UTF-8 encoding, using the shared scratch buffer for short strings.
 *
 * @param isolate - Owning V8 `Isolate`.
 * @param str - V8 string handle to decode.
 * @returns Decoded host JavaScript string.
 */
export function stringToUtf8(isolate: gen.Isolate, str: gen.V8String): string {
  const w = getWasm();
  const len = w._v8_api_string_utf8_length(str.ptr, isolate.ptr) >>> 0;
  if (len === 0) return "";
  const scratchSize = w._v8_api_scratch_size() >>> 0;
  if (len <= scratchSize) {
    const sp = w._v8_api_scratch_ptr() >>> 0;
    const written = w._v8_api_string_write_utf8(str.ptr, isolate.ptr, sp, len) >>> 0;
    return readStringView(sp, written, true);
  }
  const buf = w._v8_api_alloc(len) >>> 0;
  try {
    const written = w._v8_api_string_write_utf8(str.ptr, isolate.ptr, buf, len) >>> 0;
    return readStringView(buf, written, true);
  } finally {
    w._v8_api_free(buf);
  }
}

/**
 * Strongly typed wrapper around {@link FunctionCallbackInfo} passed to host
 * functions created with {@link createFunction} and {@link createFunctionTemplate}.
 */
export interface TypedFunctionCallbackInfo {
  /** Underlying raw {@link FunctionCallbackInfo} pointer wrapper. */
  readonly raw: FunctionCallbackInfo;
  /** Number of JavaScript arguments passed to the call. */
  length(): number;
  /** Returns the `index`-th argument as a `Value` (or `undefined` if out of bounds). */
  get(index: number): gen.Value;
  /** Returns the `this` receiver object for the invocation. */
  thisObject(): gen.V8Object;
  /** Returns `new.target` (or `undefined` for non-constructor calls). */
  newTarget(): gen.Value;
  /** Returns `true` if invoked via `new`. */
  isConstructCall(): boolean;
  /** Returns the calling V8 `Isolate`. */
  getIsolate(): gen.Isolate;
  /** Returns the {@link ReturnValue} handle used to set the JS return value. */
  getReturnValue(): ReturnType<FunctionCallbackInfo["getReturnValue"]>;
}

/**
 * Callback signature for host TypeScript functions exposed into V8 via
 * {@link createFunction} or {@link createFunctionTemplate}.
 *
 * Any exception thrown by the callback is automatically caught and rethrown into V8
 * as a `v8.Exception.error(...)`.
 */
export type HostFunctionCallback = (info: TypedFunctionCallbackInfo) => void;

function wrapFunctionCallback(cb: HostFunctionCallback): number {
  return registerCallback((infoPtr: number) => {
    const raw = new FunctionCallbackInfo(infoPtr);
    const typed: TypedFunctionCallbackInfo = {
      raw,
      length: () => raw.length(),
      get: (i: number) => new gen.Value(raw.getPtr(i)),
      thisObject: () => new gen.V8Object(raw.thisPtr()),
      newTarget: () => new gen.Value(raw.newTargetPtr()),
      isConstructCall: () => raw.isConstructCall(),
      getIsolate: () => new gen.Isolate(raw.isolatePtr()),
      getReturnValue: () => raw.getReturnValue(),
    };
    try {
      cb(typed);
    } catch (err) {
      const iso = typed.getIsolate();
      const msg = stringFromUtf8Checked(iso, err instanceof Error ? err.message : String(err));
      iso.throwException(gen.Exception.error(msg));
    }
  });
}

/**
 * Creates a fresh V8 execution `Context` (realm with its own built-in intrinsics),
 * mirroring `v8::Context::New()`.
 *
 * Must be called inside an active {@link HandleScope} on `isolate`.
 *
 * @param isolate - Target V8 `Isolate`.
 * @param globalTemplate - Optional `ObjectTemplate` describing the context's global object.
 * @param globalObject - Optional existing global object to reuse.
 * @returns Newly created `Context` local handle.
 */
export function createContext(
  isolate: gen.Isolate,
  globalTemplate?: gen.ObjectTemplate,
  globalObject?: gen.Value,
): gen.Context {
  const ptr =
    getWasm()._v8_api_context_new(
      isolate.ptr,
      globalTemplate ? globalTemplate.ptr : 0,
      globalObject ? globalObject.ptr : 0,
    ) >>> 0;
  return new gen.Context(ptr);
}

/**
 * Creates a V8 `FunctionTemplate` bound to an optional host TypeScript callback,
 * mirroring `v8::FunctionTemplate::New()`.
 *
 * @param isolate - Target V8 `Isolate`.
 * @param callback - Optional host function invoked when instantiated functions are called.
 * @param signature - Optional `Signature` enforcing receiver type checks.
 * @param length - Reported `Function.prototype.length` value (default `0`).
 * @returns `FunctionTemplate` local handle.
 */
export function createFunctionTemplate(
  isolate: gen.Isolate,
  callback?: HostFunctionCallback,
  signature?: gen.Signature,
  length = 0,
): gen.FunctionTemplate {
  const cbId = callback ? wrapFunctionCallback(callback) : 0;
  const bits =
    getWasm()._v8_api_function_template_new_cb(
      isolate.ptr,
      cbId,
      signature ? signature.ptr : 0,
      length | 0,
    ) >>> 0;
  return new gen.FunctionTemplate(bits);
}

/**
 * Creates a V8 JavaScript `Function` directly inside `context` backed by a host
 * TypeScript callback, mirroring `v8::Function::New()`.
 *
 * @param context - Creation `Context`.
 * @param isolate - Owning V8 `Isolate`.
 * @param callback - Host callback invoked when JavaScript calls the function.
 * @param length - Reported `Function.prototype.length` value (default `0`).
 * @returns `MaybeLocal<V8Function>` local handle.
 */
export function createFunction(
  context: gen.Context,
  isolate: gen.Isolate,
  callback: HostFunctionCallback,
  length = 0,
): MaybeLocal<gen.V8Function> {
  const cbId = wrapFunctionCallback(callback);
  const bits =
    getWasm()._v8_api_function_new_cb(context.ptr, isolate.ptr, cbId, length | 0) >>> 0;
  return new MaybeLocal(bits, gen.V8Function);
}

/**
 * Returns the caught JavaScript exception from a {@link TryCatch} block as a typed `Value`.
 *
 * @param tc - Active `TryCatch` instance with `tc.hasCaught() === true`.
 */
export function getTryCatchException(tc: CoreTryCatch): gen.Value {
  return new gen.Value(tc.exceptionPtr());
}

/**
 * Returns the diagnostic `Message` (source line, column, resource name, stack frames)
 * associated with a caught exception in `tc`.
 *
 * @param tc - Active `TryCatch` instance.
 */
export function getTryCatchMessage(tc: CoreTryCatch): gen.Message {
  return new gen.Message(tc.messagePtr());
}

/**
 * Returns the formatted stack trace `Value` for a caught exception in `tc`,
 * mirroring `v8::TryCatch::StackTrace(context)`.
 *
 * @param tc - Active `TryCatch` instance.
 * @param ctx - `Context` used to format the stack trace.
 */
export function getTryCatchStackTrace(tc: CoreTryCatch, ctx: gen.Context): MaybeLocal<gen.Value> {
  return new MaybeLocal(tc.stackTracePtr(ctx), gen.Value);
}

/**
 * Host receiver callbacks for a Chrome DevTools Protocol (CDP) inspector channel,
 * mirroring `v8_inspector::V8Inspector::Channel`.
 */
export interface InspectorChannelHandlers {
  /** Called by V8 with the JSON-encoded CDP response for command `callId`. */
  sendResponse(callId: number, message: string): void;
  /** Called by V8 with a JSON-encoded asynchronous CDP notification event. */
  sendNotification(message: string): void;
  /** Optional hook called when V8 flushes buffered protocol notifications. */
  flushProtocolNotifications?(): void;
}

/**
 * Host callbacks implementing `v8_inspector::V8InspectorClient` pause-loop hooks.
 */
export interface InspectorClientHandlers {
  /** Called when V8 pauses on a breakpoint or `debugger` statement in `contextGroupId`. */
  runMessageLoopOnPause?(contextGroupId: number): void;
  /** Called when V8 resumes execution from a paused state. */
  quitMessageLoopOnPause?(): void;
}

/**
 * High-level TypeScript bridge for V8's built-in Chrome DevTools Protocol (CDP)
 * inspector (`v8_inspector.V8Inspector` + `V8InspectorClient`).
 *
 * Supports registering contexts, opening protocol sessions, dispatching CDP JSON
 * commands (`Runtime.enable`, `Debugger.enable`, `Profiler.start`, etc.), and
 * clean disposal via `using`.
 */
export class InspectorBridge {
  /** Underlying generated `V8Inspector` handle. */
  readonly inspector: gen.V8Inspector;
  private readonly clientPtr: number;
  private readonly clientCbId: number;
  private disposed = false;

  /**
   * Attaches a `V8Inspector` instance to `isolate`.
   *
   * @param isolate - Target V8 `Isolate` to inspect.
   * @param clientHandlers - Optional pause-loop hooks for breakpoint handling.
   */
  constructor(isolate: gen.Isolate, clientHandlers: InspectorClientHandlers = {}) {
    const w = getWasm();
    this.clientCbId = registerCallback(clientHandlers);
    this.clientPtr = w._v8_api_inspector_client_new(isolate.ptr, this.clientCbId) >>> 0;
    const inspPtr = w._v8_api_inspector_create(isolate.ptr, this.clientPtr) >>> 0;
    this.inspector = new gen.V8Inspector(inspPtr);
  }

  /**
   * Notifies the inspector that a new `Context` is available for inspection,
   * mirroring `v8_inspector::V8Inspector::contextCreated()`.
   *
   * @param context - V8 `Context` handle to register.
   * @param contextGroupId - Positive integer identifying the execution context group.
   * @param name - Human-readable context name shown in DevTools.
   */
  contextCreated(context: gen.Context, contextGroupId: number, name: string): void {
    withUtf8Bytes(name, (ptr, len) => {
      getWasm()._v8_api_inspector_context_created(
        this.inspector.ptr,
        context.ptr,
        contextGroupId | 0,
        ptr,
        len,
      );
    });
  }

  /**
   * Opens a new CDP {@link InspectorSessionBridge} attached to `contextGroupId`,
   * mirroring `v8_inspector::V8Inspector::connect()`.
   *
   * @param contextGroupId - Context group ID previously passed to {@link contextCreated}.
   * @param handlers - Callbacks receiving CDP responses and notifications.
   * @param trustLevel - Client trust level (defaults to `V8InspectorClientTrustLevel.kFullyTrusted`).
   * @returns A disposable {@link InspectorSessionBridge}.
   */
  connect(
    contextGroupId: number,
    handlers: InspectorChannelHandlers,
    trustLevel: gen.V8InspectorClientTrustLevel = gen.V8InspectorClientTrustLevel.kFullyTrusted,
  ): InspectorSessionBridge {
    const w = getWasm();
    const chCbId = registerCallback({
      sendResponse(callId: number, ptr: number, len: number, isUtf8: number) {
        handlers.sendResponse(callId, readStringView(ptr, len, isUtf8 !== 0));
      },
      sendNotification(ptr: number, len: number, isUtf8: number) {
        handlers.sendNotification(readStringView(ptr, len, isUtf8 !== 0));
      },
      flushProtocolNotifications() {
        handlers.flushProtocolNotifications?.();
      },
    });
    const chPtr = w._v8_api_inspector_channel_new(chCbId) >>> 0;
    const sessPtr = w._v8_api_inspector_connect(
      this.inspector.ptr,
      contextGroupId | 0,
      chPtr,
      trustLevel,
    ) >>> 0;
    return new InspectorSessionBridge(sessPtr, chPtr, chCbId);
  }

  /** Destroys the underlying `V8Inspector`, its client, and unregisters host callbacks. */
  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    const w = getWasm();
    w._v8_api_inspector_delete(this.inspector.ptr);
    w._v8_api_inspector_client_delete(this.clientPtr);
    unregisterCallback(this.clientCbId);
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Active Chrome DevTools Protocol session returned by {@link InspectorBridge.connect}.
 *
 * Wraps `v8_inspector.V8InspectorSession` and its associated `V8Inspector.Channel`.
 */
export class InspectorSessionBridge {
  /** Underlying generated `V8InspectorSession` handle. */
  readonly session: gen.V8InspectorSession;
  private disposed = false;

  constructor(
    sessionPtr: number,
    private readonly channelPtr: number,
    private readonly channelCbId: number,
  ) {
    this.session = new gen.V8InspectorSession(sessionPtr);
  }

  /**
   * Sends a JSON-encoded CDP command (e.g. `{"id":1,"method":"Runtime.enable"}`)
   * to the V8 inspector session.
   *
   * @param jsonMessage - Serialized JSON CDP request payload.
   */
  dispatchProtocolMessage(jsonMessage: string): void {
    withUtf8Bytes(jsonMessage, (ptr, len) => {
      getWasm()._v8_api_inspector_session_dispatch(this.session.ptr, ptr, len);
    });
  }

  /** Closes the CDP session, destroys its channel, and unregisters host callbacks. */
  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    const w = getWasm();
    w._v8_api_inspector_session_delete(this.session.ptr);
    w._v8_api_inspector_channel_delete(this.channelPtr);
    unregisterCallback(this.channelCbId);
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Serializes a V8 `HeapSnapshot` (obtained from `isolate.getHeapProfiler().takeHeapSnapshot()`)
 * into a Chrome DevTools-compatible `.heapsnapshot` JSON string.
 *
 * @param snapshot - `HeapSnapshot` handle to serialize.
 * @returns Complete JSON heap snapshot payload.
 */
export function serializeHeapSnapshot(snapshot: gen.HeapSnapshot): string {
  const chunks: string[] = [];
  const cbId = registerCallback((ptr: number, size: number) => {
    chunks.push(readStringView(ptr, size, true));
  });
  try {
    getWasm()._v8_api_heap_snapshot_serialize(snapshot.ptr, cbId);
    return chunks.join("");
  } finally {
    unregisterCallback(cbId);
  }
}

/**
 * Idiomatic `v8` namespace matching V8's C++ class names with zero JS global collisions.
 */
export const v8 = {
  ...gen,
  String: gen.V8String,
  Object: gen.V8Object,
  Function: gen.V8Function,
  Array: gen.V8Array,
  Number: gen.V8Number,
  Boolean: gen.V8Boolean,
  Symbol: gen.V8Symbol,
  BigInt: gen.V8BigInt,
  Date: gen.V8Date,
  RegExp: gen.V8RegExp,
  Map: gen.V8Map,
  Set: gen.V8Set,
  Promise: gen.V8Promise,
  Proxy: gen.V8Proxy,
  ArrayBuffer: gen.V8ArrayBuffer,
  SharedArrayBuffer: gen.V8SharedArrayBuffer,
  DataView: gen.V8DataView,
  JSON: gen.V8JSON,
} as const;
