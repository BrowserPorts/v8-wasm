/**
 * Core TypeScript runtime for `@browser-ports/v8-wasm` (V8 C++ public API over V8-wasm).
 *
 * Provides linear-memory marshaling, handle wrappers (`WasmHandle`, `SharedHandle`,
 * `MaybeLocal`, `Maybe`, `Global`), strict LIFO RAII scopes (`HandleScope`,
 * `EscapableHandleScope`, `SealHandleScope`, `IsolateScope`, `ContextScope`,
 * `Locker`, `Unlocker`, `TryCatch`), and callback bridges (`FunctionCallbackInfo`,
 * `ReturnValue`).
 *
 * @module
 */

/**
 * Interface representing the instantiated Emscripten Wasm module exports
 * produced by the V8-wasm API build (`v8_wasm_api.mjs`).
 */
export interface V8WasmExports {
  /** Underlying WebAssembly linear memory, if exposed separately from typed views. */
  memory?: WebAssembly.Memory;
  /** Unsigned 8-bit view over the Wasm linear memory heap. */
  HEAPU8: Uint8Array;
  /** Unsigned 32-bit view over the Wasm linear memory heap. */
  HEAPU32: Uint32Array;
  /** Dynamically bound `_v8_api_*` and `_v8_gen_*` Wasm export functions and Emscripten helpers (such as `FS`). */
  [fn: string]: any;
}

let activeWasm: V8WasmExports | null = null;
let scratchPtr = 0;
let scratchSize = 0;
let nextCallbackId = 1;

const textEncoder = new TextEncoder();
const textDecoder = new TextDecoder("utf-8");
const utf16Decoder = new TextDecoder("utf-16le");

function getCallbackMap(): Map<number, any> {
  const g = globalThis as any;
  if (!g.__v8WasmApiCallbacks) {
    g.__v8WasmApiCallbacks = new Map<number, any>();
  }
  return g.__v8WasmApiCallbacks;
}

/**
 * Registers a host JavaScript callback object or function in the global bridge table
 * and returns a numeric handle ID that can be passed across the Wasm ABI boundary.
 *
 * @param cb - Host callback function or handler object to register.
 * @returns Unique positive callback ID.
 */
export function registerCallback(cb: any): number {
  const id = nextCallbackId++;
  getCallbackMap().set(id, cb);
  return id;
}

/**
 * Removes a previously registered host callback ID from the global bridge table,
 * allowing its closure to be garbage collected.
 *
 * @param id - Callback ID returned by {@link registerCallback}.
 */
export function unregisterCallback(id: number): void {
  getCallbackMap().delete(id);
}

/**
 * Installs the active V8-wasm module instance and caches the shared linear-memory
 * scratch buffer pointer and byte capacity.
 *
 * @param mod - Instantiated V8-wasm Emscripten module exports.
 */
export function setWasmModule(mod: V8WasmExports): void {
  activeWasm = mod;
  scratchPtr = mod._v8_api_scratch_ptr() >>> 0;
  scratchSize = mod._v8_api_scratch_size() >>> 0;
  getCallbackMap();
}

/**
 * Returns the currently active V8-wasm module exports.
 *
 * @returns The active {@link V8WasmExports} instance.
 * @throws `Error` if {@link initV8} or {@link setWasmModule} has not been called yet.
 */
export function getWasm(): V8WasmExports {
  if (!activeWasm) {
    throw new Error("V8 Wasm runtime is not initialized. Call await initV8(...) first.");
  }
  return activeWasm;
}

function heapU8(): Uint8Array {
  const w = getWasm();
  return w.HEAPU8 ?? new Uint8Array(w.memory!.buffer);
}

function heapU32(): Uint32Array {
  const w = getWasm();
  return w.HEAPU32 ?? new Uint32Array(w.memory!.buffer);
}

/**
 * Encodes a JavaScript string as a null-terminated UTF-8 C string in Wasm linear
 * memory for the duration of `fn`, using the reusable scratch buffer when it fits
 * and falling back to temporary heap allocation otherwise.
 *
 * Passing `null` or `undefined` forwards a null pointer (`0`).
 *
 * @param str - String to encode, or `null`/`undefined` for a null pointer.
 * @param fn - Callback receiving the Wasm linear-memory pointer to the UTF-8 buffer.
 * @returns The value returned by `fn`.
 */
export function withUtf8Z<R>(str: string | null | undefined, fn: (ptr: number) => R): R {
  if (str == null) return fn(0);
  const encoded = textEncoder.encode(str);
  const need = encoded.length + 1;
  const w = getWasm();
  if (need <= scratchSize) {
    const u8 = heapU8();
    u8.set(encoded, scratchPtr);
    u8[scratchPtr + encoded.length] = 0;
    return fn(scratchPtr);
  }
  const ptr = w._v8_api_alloc(need) >>> 0;
  try {
    const u8 = heapU8();
    u8.set(encoded, ptr);
    u8[ptr + encoded.length] = 0;
    return fn(ptr);
  } finally {
    w._v8_api_free(ptr);
  }
}

/**
 * Encodes a JavaScript string as UTF-8 bytes in Wasm linear memory for the duration
 * of `fn`, passing both the byte pointer and exact byte length.
 *
 * Uses the reusable scratch buffer when the encoded bytes fit; otherwise allocates
 * and frees a temporary linear-memory buffer automatically.
 *
 * @param str - String to encode.
 * @param fn - Callback receiving `(ptr, byteLength)` in Wasm linear memory.
 * @returns The value returned by `fn`.
 */
export function withUtf8Bytes<R>(str: string, fn: (ptr: number, len: number) => R): R {
  const encoded = textEncoder.encode(str);
  const w = getWasm();
  if (encoded.length <= scratchSize) {
    heapU8().set(encoded, scratchPtr);
    return fn(scratchPtr, encoded.length);
  }
  const ptr = w._v8_api_alloc(encoded.length) >>> 0;
  try {
    heapU8().set(encoded, ptr);
    return fn(ptr, encoded.length);
  } finally {
    w._v8_api_free(ptr);
  }
}

/**
 * Reads a null-terminated UTF-8 C string from Wasm linear memory.
 *
 * @param ptr - Linear-memory pointer to the start of the string, or `0`.
 * @returns Decoded JavaScript string, or `null` if `ptr` is `0`.
 */
export function readUtf8Z(ptr: number): string | null {
  ptr = ptr >>> 0;
  if (ptr === 0) return null;
  const u8 = heapU8();
  let end = ptr;
  while (u8[end] !== 0) end++;
  // Copy slice because SharedArrayBuffer cannot be passed directly to TextDecoder.decode().
  return textDecoder.decode(u8.slice(ptr, end));
}

/**
 * Decodes a length-delimited UTF-8 or UTF-16LE string slice from Wasm linear memory
 * (used for V8 strings and `v8_inspector.StringView` buffers).
 *
 * @param ptr - Linear-memory pointer to the character buffer.
 * @param len - Number of bytes (when `isUtf8` is `true`) or UTF-16 code units (when `false`).
 * @param isUtf8 - `true` for UTF-8 bytes; `false` for UTF-16LE code units.
 * @returns Decoded JavaScript string (empty string if `ptr === 0` or `len === 0`).
 */
export function readStringView(ptr: number, len: number, isUtf8: boolean): string {
  ptr = ptr >>> 0;
  if (ptr === 0 || len === 0) return "";
  const u8 = heapU8();
  if (isUtf8) {
    return textDecoder.decode(u8.slice(ptr, ptr + len));
  }
  return utf16Decoder.decode(u8.slice(ptr, ptr + len * 2));
}

/**
 * Temporarily packs an array of {@link WasmHandle} pointers into a contiguous
 * `uint32_t[]` array in Wasm linear memory (matching `v8::Local<T>*` argument arrays)
 * for the duration of `fn`.
 *
 * @param handles - Handles to pack into Wasm memory.
 * @param fn - Callback receiving the base pointer (`0` if `handles` is empty).
 * @returns The value returned by `fn`.
 */
export function withLocalArray<R>(handles: readonly WasmHandle[], fn: (ptr: number) => R): R {
  if (!handles || handles.length === 0) return fn(0);
  const bytes = handles.length * 4;
  const w = getWasm();
  const ptr = w._v8_api_alloc(bytes) >>> 0;
  try {
    const u32 = heapU32();
    const base = ptr >>> 2;
    for (let i = 0; i < handles.length; i++) {
      u32[base + i] = handles[i].ptr >>> 0;
    }
    return fn(ptr);
  } finally {
    w._v8_api_free(ptr);
  }
}

/**
 * Base wrapper for every V8 C++ object pointer or `Local<T>` indirect handle
 * represented as a 32-bit unsigned address in V8-wasm linear memory.
 */
export class WasmHandle {
  /** Raw unsigned 32-bit pointer or handle bits in V8-wasm linear memory. */
  readonly ptr: number;
  /**
   * Constructs a handle wrapper around a raw 32-bit Wasm pointer.
   *
   * @param ptr - Linear-memory pointer or handle bits (`0` represents null/empty).
   */
  constructor(ptr: number) {
    this.ptr = ptr >>> 0;
  }
  /**
   * Wraps a raw 32-bit pointer as a `WasmHandle`.
   *
   * @param ptr - Linear-memory pointer or handle bits.
   */
  static fromPtr(ptr: number): WasmHandle {
    return new WasmHandle(ptr);
  }
  /** Returns `true` if the underlying pointer is null (`0`). */
  isNull(): boolean {
    return this.ptr === 0;
  }
  /**
   * Reinterprets this handle as a more specific `WasmHandle` subclass without
   * performing a runtime type check (caller should verify with V8 `is*()` predicates first).
   *
   * @param ctor - Target `WasmHandle` subclass constructor (e.g., `v8.String`, `v8.Object`).
   * @returns A new wrapper instance pointing to the same underlying V8 handle.
   */
  as<T extends WasmHandle>(ctor: new (ptr: number) => T): T {
    return new ctor(this.ptr);
  }
}

/**
 * Base class for heap-allocated `std.shared_ptr<T>` handles exported across V8-wasm
 * (such as `BackingStoreShared`). Must be disposed explicitly or via `using` to
 * release the underlying C++ reference count.
 */
export class SharedHandle extends WasmHandle {
  private disposed = false;
  /** Releases the underlying C++ `std.shared_ptr` reference. Safe to call multiple times. */
  dispose(): void {
    if (!this.disposed && this.ptr !== 0) {
      this.disposed = true;
      getWasm()._v8_api_backing_store_dispose(this.ptr);
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Wrapper around a V8 `Local<T>` that may or may not be empty, mirroring C++ `v8::MaybeLocal<T>`.
 *
 * V8 API functions that can fail or throw a JavaScript exception return a `MaybeLocal<T>`
 * to force callers to check for emptiness before accessing the handle.
 *
 * @typeParam T - The concrete `WasmHandle` subclass carried when non-empty.
 */
export class MaybeLocal<T extends WasmHandle> {
  /** Raw handle bits (`0` when empty). */
  readonly ptr: number;
  private readonly ctor: new (ptr: number) => T;

  /**
   * Creates a `MaybeLocal<T>` from raw handle bits and the target handle constructor.
   *
   * @param ptr - Raw handle bits (`0` for empty).
   * @param ctor - Constructor used to materialize the typed handle when non-empty.
   */
  constructor(ptr: number, ctor: new (ptr: number) => T) {
    this.ptr = ptr >>> 0;
    this.ctor = ctor;
  }

  /** Returns `true` if this `MaybeLocal` is empty (e.g., an exception was thrown). */
  isEmpty(): boolean {
    return this.ptr === 0;
  }

  /**
   * Converts this `MaybeLocal<T>` to `T` if non-empty, or `null` if empty.
   */
  toLocal(): T | null {
    return this.ptr === 0 ? null : new this.ctor(this.ptr);
  }

  /**
   * Extracts the underlying `T` handle, throwing an `Error` if this `MaybeLocal` is empty.
   *
   * Mirrors C++ `v8::MaybeLocal<T>::ToLocalChecked()`.
   *
   * @throws `Error` when `isEmpty()` is `true`.
   */
  toLocalChecked(): T {
    if (this.ptr === 0) {
      throw new Error("V8 MaybeLocal::ToLocalChecked() called on empty MaybeLocal");
    }
    return new this.ctor(this.ptr);
  }

  /**
   * Returns the contained handle if non-empty, otherwise returns `defaultValue`.
   *
   * @param defaultValue - Fallback handle returned when empty.
   */
  fromMaybe(defaultValue: T): T {
    return this.ptr === 0 ? defaultValue : new this.ctor(this.ptr);
  }
}

/**
 * Represents a primitive or enum result that may or may not hold a value,
 * mirroring C++ `v8::Maybe<T>`.
 *
 * A `Maybe<T>` is either `Just(value)` or `Nothing` (typically indicating that
 * a JavaScript exception occurred inside V8).
 *
 * @typeParam T - Value type carried in the `Just` state.
 */
export class Maybe<T> {
  private readonly hasVal: boolean;
  private readonly val: T | undefined;

  private constructor(hasVal: boolean, val?: T) {
    this.hasVal = hasVal;
    this.val = val;
  }

  /** Constructs a present `Maybe<T>` containing `value`. */
  static just<T>(value: T): Maybe<T> {
    return new Maybe<T>(true, value);
  }

  /** Constructs an empty (`Nothing`) `Maybe<T>`. */
  static nothing<T>(): Maybe<T> {
    return new Maybe<T>(false);
  }

  /** Returns `true` if this `Maybe` holds a value. */
  isJust(): boolean {
    return this.hasVal;
  }

  /** Returns `true` if this `Maybe` is empty (`Nothing`). */
  isNothing(): boolean {
    return !this.hasVal;
  }

  /**
   * Returns the contained value, throwing an `Error` if this `Maybe` is `Nothing`.
   *
   * Mirrors C++ `v8::Maybe<T>::FromJust()`.
   *
   * @throws `Error` when `isNothing()` is `true`.
   */
  fromJust(): T {
    if (!this.hasVal) {
      throw new Error("V8 Maybe::FromJust() called on Nothing");
    }
    return this.val as T;
  }

  /** Alias for {@link fromJust}, mirroring C++ `v8::Maybe<T>::ToChecked()`. */
  toChecked(): T {
    return this.fromJust();
  }

  /**
   * Returns the contained value if `isJust()`, otherwise returns `defaultValue`.
   *
   * @param defaultValue - Fallback value returned when `Nothing`.
   */
  fromMaybe(defaultValue: T): T {
    return this.hasVal ? (this.val as T) : defaultValue;
  }
}

function assertLifo(ok: number, name: string): void {
  if (ok === 0) {
    throw new RangeError(`${name} disposed out of LIFO order`);
  }
}

/**
 * Stack-disciplined container for V8 local handles, mirroring C++ `v8::HandleScope`.
 *
 * All `Local` handles created while a `HandleScope` is active are bulk-released
 * when `dispose()` is called. Scopes must be disposed in strict LIFO order or a
 * `RangeError` is thrown.
 *
 * @example
 * ```ts
 * HandleScope.run(isolate, () => {
 *   const s = stringFromUtf8Checked(isolate, 'hello');
 *   // `s` is automatically reclaimed when the callback exits.
 * });
 * ```
 */
export class HandleScope {
  private scopeId: number;
  /** Enters a new `HandleScope` for `isolate`. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_handle_enter(isolate.ptr) >>> 0;
  }
  /**
   * Exits this `HandleScope` and frees all local handles allocated within it.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_handle_exit(this.scopeId), "HandleScope");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
  /**
   * Executes `fn` inside a freshly created `HandleScope` and guarantees LIFO disposal
   * in a `finally` block.
   *
   * @param isolate - Active V8 `Isolate`.
   * @param fn - Callback executed within the handle scope.
   * @returns The value returned by `fn`.
   */
  static run<R>(isolate: WasmHandle, fn: (scope: HandleScope) => R): R {
    const s = new HandleScope(isolate);
    try {
      return fn(s);
    } finally {
      s.dispose();
    }
  }
}

/**
 * A `HandleScope` that can promote a single local handle into the enclosing
 * `HandleScope` via {@link escape}, mirroring C++ `v8::EscapableHandleScope`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class EscapableHandleScope {
  private scopeId: number;
  /** Enters a new `EscapableHandleScope` for `isolate`. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_escapable_enter(isolate.ptr) >>> 0;
  }
  /**
   * Promotes `value` into the enclosing handle scope so it remains valid after
   * this scope is disposed. Can be called at most once per `EscapableHandleScope`.
   *
   * @param value - Local handle created inside this scope.
   * @param ctor - Optional target handle constructor (defaults to `value.constructor`).
   * @returns Escaped handle owned by the outer handle scope.
   */
  escape<T extends WasmHandle>(value: T, ctor?: new (ptr: number) => T): T {
    const escaped = getWasm()._v8_api_scope_escapable_escape(this.scopeId, value.ptr) >>> 0;
    const C = ctor ?? (value.constructor as new (ptr: number) => T);
    return new C(escaped);
  }
  /**
   * Exits this `EscapableHandleScope`, freeing all non-escaped handles.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_escapable_exit(this.scopeId), "EscapableHandleScope");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Debug/safety scope that forbids allocating any new local handles while active,
 * mirroring C++ `v8::SealHandleScope`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class SealHandleScope {
  private scopeId: number;
  /** Enters a `SealHandleScope` for `isolate`. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_seal_enter(isolate.ptr) >>> 0;
  }
  /**
   * Exits this `SealHandleScope`.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_seal_exit(this.scopeId), "SealHandleScope");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Enters a V8 `Isolate` on the current thread and exits it on disposal,
 * mirroring C++ `v8::Isolate::Scope`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class IsolateScope {
  private scopeId: number;
  /** Enters `isolate` as the current isolate. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_isolate_enter(isolate.ptr) >>> 0;
  }
  /**
   * Exits the entered isolate.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_isolate_exit(this.scopeId), "IsolateScope");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Enters a V8 `Context` for JavaScript execution and exits it on disposal,
 * mirroring C++ `v8::Context::Scope`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class ContextScope {
  private scopeId: number;
  /** Enters `context` as the current execution context. */
  constructor(context: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_context_enter(context.ptr) >>> 0;
  }
  /**
   * Exits the entered context.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_context_exit(this.scopeId), "ContextScope");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Acquires the V8 isolate lock for the current thread when sharing a single `Isolate`
 * across multiple threads, mirroring C++ `v8::Locker`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class Locker {
  private scopeId: number;
  /** Locks `isolate` for exclusive access on the current thread. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_locker_enter(isolate.ptr) >>> 0;
  }
  /**
   * Releases the isolate lock.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_locker_exit(this.scopeId), "Locker");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Temporarily releases a held {@link Locker} on the current thread and re-acquires
 * it upon disposal, mirroring C++ `v8::Unlocker`.
 *
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class Unlocker {
  private scopeId: number;
  /** Temporarily unlocks `isolate` on the current thread. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_scope_unlocker_enter(isolate.ptr) >>> 0;
  }
  /**
   * Re-acquires the isolate lock.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_scope_unlocker_exit(this.scopeId), "Unlocker");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * External exception handler that catches JavaScript exceptions thrown by V8 API
 * calls within its lifetime, mirroring C++ `v8::TryCatch`.
 *
 * Use {@link getTryCatchException}, {@link getTryCatchMessage}, and
 * {@link getTryCatchStackTrace} from the package root for typed V8 handles.
 * Must be disposed in strict LIFO order (`RangeError` otherwise).
 */
export class TryCatch {
  private scopeId: number;
  /** Creates and activates a new `TryCatch` handler for `isolate`. */
  constructor(isolate: WasmHandle) {
    this.scopeId = getWasm()._v8_api_try_catch_enter(isolate.ptr) >>> 0;
  }
  /** Returns `true` if an exception has been caught by this `TryCatch` block. */
  hasCaught(): boolean {
    return getWasm()._v8_api_try_catch_has_caught(this.scopeId) !== 0;
  }
  /**
   * Returns `true` if execution can safely continue in V8 (returns `false` for
   * uncatchable exceptions such as `Isolate.terminateExecution()`).
   */
  canContinue(): boolean {
    return getWasm()._v8_api_try_catch_can_continue(this.scopeId) !== 0;
  }
  /** Returns `true` if execution was terminated via `Isolate.terminateExecution()`. */
  hasTerminated(): boolean {
    return getWasm()._v8_api_try_catch_has_terminated(this.scopeId) !== 0;
  }
  /** Returns the raw handle pointer to the caught exception `Value` (`0` if none). */
  exceptionPtr(): number {
    return getWasm()._v8_api_try_catch_exception(this.scopeId) >>> 0;
  }
  /**
   * Returns the raw `MaybeLocal<Value>` handle pointer to the exception's stack trace
   * string in `context` (`0` if unavailable).
   */
  stackTracePtr(context: WasmHandle): number {
    return getWasm()._v8_api_try_catch_stack_trace(this.scopeId, context.ptr) >>> 0;
  }
  /** Returns the raw handle pointer to the associated `v8.Message` (`0` if none). */
  messagePtr(): number {
    return getWasm()._v8_api_try_catch_message(this.scopeId) >>> 0;
  }
  /** Clears any caught exception state so this `TryCatch` can be reused. */
  reset(): void {
    getWasm()._v8_api_try_catch_reset(this.scopeId);
  }
  /** Rethrows the caught exception to an outer `TryCatch` handler, returning the raw handle pointer. */
  reThrowPtr(): number {
    return getWasm()._v8_api_try_catch_rethrow(this.scopeId) >>> 0;
  }
  /**
   * Controls whether caught exceptions are also reported to the isolate's message
   * listeners (verbose mode).
   */
  setVerbose(value: boolean): void {
    getWasm()._v8_api_try_catch_set_verbose(this.scopeId, value ? 1 : 0);
  }
  /** Controls whether a `v8.Message` object is captured for caught exceptions. */
  setCaptureMessage(value: boolean): void {
    getWasm()._v8_api_try_catch_set_capture_message(this.scopeId, value ? 1 : 0);
  }
  /**
   * Exits and destroys this `TryCatch` handler.
   *
   * @throws `RangeError` if disposed out of LIFO order.
   */
  dispose(): void {
    if (this.scopeId !== 0) {
      assertLifo(getWasm()._v8_api_try_catch_exit(this.scopeId), "TryCatch");
      this.scopeId = 0;
    }
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Persistent handle that keeps a V8 heap object alive across `HandleScope` boundaries,
 * mirroring C++ `v8::Global<T>`.
 *
 * Call {@link reset} or {@link dispose} (or use `using`) when the handle is no longer
 * needed so V8 can reclaim the object. Supports weak references with finalizer callbacks
 * via {@link setWeak}.
 *
 * @typeParam T - The `WasmHandle` subclass held persistently.
 */
export class Global<T extends WasmHandle> {
  private globalId: number;
  private weakCbId = 0;
  private readonly ctor: new (ptr: number) => T;

  /**
   * Promotes a `Local` handle into a persistent `Global<T>` handle.
   *
   * @param isolate - Owning V8 `Isolate`.
   * @param local - Local handle to persist.
   * @param ctor - Optional constructor for {@link get} (defaults to `local.constructor`).
   */
  constructor(isolate: WasmHandle, local: T, ctor?: new (ptr: number) => T) {
    this.ctor = ctor ?? (local.constructor as new (ptr: number) => T);
    this.globalId = getWasm()._v8_api_global_new(isolate.ptr, local.ptr) >>> 0;
  }
  /**
   * Materializes a fresh `Local` handle in the currently active `HandleScope`.
   *
   * @param isolate - Owning V8 `Isolate`.
   */
  get(isolate: WasmHandle): T {
    return new this.ctor(getWasm()._v8_api_global_get(this.globalId, isolate.ptr) >>> 0);
  }
  /** Returns `true` if this persistent handle has been reset or is empty. */
  isEmpty(): boolean {
    return this.globalId === 0 || getWasm()._v8_api_global_is_empty(this.globalId) !== 0;
  }
  /**
   * Marks this persistent handle as weak so V8's garbage collector may reclaim the
   * referenced object when no strong references remain, invoking `callback` upon collection.
   *
   * @param callback - Finalizer invoked when the referent is collected.
   * @param type - Optional `WeakCallbackType` enum value (default `0`).
   */
  setWeak(callback: () => void, type = 0): void {
    if (this.weakCbId) unregisterCallback(this.weakCbId);
    this.weakCbId = registerCallback(() => {
      callback();
      unregisterCallback(this.weakCbId);
      this.weakCbId = 0;
    });
    getWasm()._v8_api_global_set_weak(this.globalId, this.weakCbId, type);
  }
  /** Restores this handle from weak back to strong and unregisters any weak callback. */
  clearWeak(): void {
    if (this.weakCbId) {
      unregisterCallback(this.weakCbId);
      this.weakCbId = 0;
    }
    getWasm()._v8_api_global_clear_weak(this.globalId);
  }
  /** Returns `true` if this handle is currently weak. */
  isWeak(): boolean {
    return getWasm()._v8_api_global_is_weak(this.globalId) !== 0;
  }
  /** Releases the persistent handle and any registered weak callback. Safe to call repeatedly. */
  reset(): void {
    if (this.weakCbId) {
      unregisterCallback(this.weakCbId);
      this.weakCbId = 0;
    }
    if (this.globalId !== 0) {
      const id = this.globalId;
      this.globalId = 0;
      getWasm()._v8_api_global_reset(id);
    }
  }
  /** Alias for {@link reset}. */
  dispose(): void {
    this.reset();
  }
  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.reset();
  }
}

/**
 * Setter for the return value of a host callback invoked by V8,
 * mirroring C++ `v8::ReturnValue<v8::Value>`.
 */
export class ReturnValue {
  constructor(private readonly infoPtr: number) {}
  /** Sets the callback return value to a V8 `Value` handle. */
  set(value: WasmHandle): void {
    getWasm()._v8_api_fci_return_set(this.infoPtr, value.ptr);
  }
  /** Sets the callback return value to a JavaScript boolean primitive. */
  setBoolean(value: boolean): void {
    getWasm()._v8_api_fci_return_set_bool(this.infoPtr, value ? 1 : 0);
  }
  /** Sets the callback return value to a 32-bit signed integer. */
  setInt32(value: number): void {
    getWasm()._v8_api_fci_return_set_i32(this.infoPtr, value | 0);
  }
  /** Sets the callback return value to an IEEE-754 double-precision number. */
  setNumber(value: number): void {
    getWasm()._v8_api_fci_return_set_f64(this.infoPtr, value);
  }
  /** Sets the callback return value to JavaScript `undefined`. */
  setUndefined(): void {
    getWasm()._v8_api_fci_return_set_undefined(this.infoPtr);
  }
  /** Sets the callback return value to JavaScript `null`. */
  setNull(): void {
    getWasm()._v8_api_fci_return_set_null(this.infoPtr);
  }
}

/**
 * Low-level view of the arguments and receiver passed to a host callback from V8,
 * mirroring C++ `v8::FunctionCallbackInfo<v8::Value>`.
 *
 * Most callers use the typed wrapper {@link TypedFunctionCallbackInfo} delivered to
 * {@link createFunction} and {@link createFunctionTemplate}.
 */
export class FunctionCallbackInfo {
  /** Linear-memory pointer to the C++ `v8::FunctionCallbackInfo<v8::Value>` struct. */
  constructor(readonly ptr: number) {}
  /** Returns the number of arguments passed by JavaScript. */
  length(): number {
    return getWasm()._v8_api_fci_length(this.ptr);
  }
  /** Returns the raw `Local<Value>` handle pointer for argument `index` (or `undefined` if out of range). */
  getPtr(index: number): number {
    return getWasm()._v8_api_fci_get(this.ptr, index) >>> 0;
  }
  /** Returns the raw `Local<Object>` handle pointer for the `this` receiver. */
  thisPtr(): number {
    return getWasm()._v8_api_fci_this(this.ptr) >>> 0;
  }
  /** Returns the raw `Local<Value>` handle pointer for `new.target`. */
  newTargetPtr(): number {
    return getWasm()._v8_api_fci_new_target(this.ptr) >>> 0;
  }
  /** Returns `true` if the function was invoked as a constructor (`new fn(...)`). */
  isConstructCall(): boolean {
    return getWasm()._v8_api_fci_is_construct_call(this.ptr) !== 0;
  }
  /** Returns the raw pointer to the calling `v8::Isolate`. */
  isolatePtr(): number {
    return getWasm()._v8_api_fci_isolate(this.ptr) >>> 0;
  }
  /** Returns the {@link ReturnValue} object used to set the callback's JS return value. */
  getReturnValue(): ReturnValue {
    return new ReturnValue(this.ptr);
  }
}

/**
 * Returns a zero-copy `Uint8Array` subarray directly over V8-wasm linear memory for a
 * `BackingStoreShared` handle obtained from `v8.ArrayBuffer.getBackingStore()`.
 *
 * The returned view remains valid only until `bsShared.dispose()` is called and until
 * Wasm linear memory grows.
 *
 * @param bsShared - Shared handle to a V8 `BackingStore`.
 * @returns Live `Uint8Array` view over the backing store's bytes in linear memory.
 */
export function getBackingStoreBytes(bsShared: SharedHandle): Uint8Array {
  const w = getWasm();
  const dataPtr = w._v8_api_backing_store_data(bsShared.ptr) >>> 0;
  const byteLen = w._v8_api_backing_store_byte_length(bsShared.ptr) >>> 0;
  return heapU8().subarray(dataPtr, dataPtr + byteLen);
}
