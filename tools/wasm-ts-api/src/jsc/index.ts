/**
 * `@browser-ports/v8-wasm/jsc` — JavaScriptCore C-API drop-in backed by full-JIT V8-wasm.
 *
 * Implements the core Apple JavaScriptCore C-API surface (`JSGlobalContextCreate`,
 * `JSEvaluateScript`, `JSValueMake*`, `JSObject*`, `JSString*`) directly over
 * V8-wasm isolates, contexts, and persistent handles.
 *
 * @module
 */

import * as gen from "../gen/v8_api.js";
import {
  HandleScope,
  IsolateScope,
  ContextScope,
  TryCatch,
  Global,
  getBackingStoreBytes,
} from "../runtime.js";
import {
  createIsolate,
  createContext,
  type ManagedIsolate,
  stringFromUtf8Checked,
  stringToUtf8,
  createFunction,
  getTryCatchException,
} from "../index.js";
import { v8Undefined, v8Null, v8True, v8False } from "../realm.js";

/**
 * JavaScriptCore value type tags returned by {@link JSValueGetType}.
 */
export const enum JSType {
  /** The unique `undefined` value. */
  kJSTypeUndefined = 0,
  /** The unique `null` value. */
  kJSTypeNull = 1,
  /** A primitive boolean value (`true` or `false`). */
  kJSTypeBoolean = 2,
  /** A primitive numeric value. */
  kJSTypeNumber = 3,
  /** A primitive string value. */
  kJSTypeString = 4,
  /** A JavaScript object (including functions and arrays). */
  kJSTypeObject = 5,
  /** A primitive symbol value. */
  kJSTypeSymbol = 6,
}

/** Opaque handle representing a JavaScriptCore UTF-8 string reference. */
export interface JSStringRef {
  readonly __brand: "JSStringRef";
  /** Underlying JavaScript string content. */
  value: string;
}

/** Opaque handle representing a global JavaScriptCore execution context backed by a V8 `Context`. */
export interface JSGlobalContextRef {
  readonly __brand: "JSGlobalContextRef";
  /** Owned isolate wrapper when created without a shared isolate (`null` if shared). */
  readonly managed: ManagedIsolate | null;
  /** Backing V8 `Isolate`. */
  readonly isolate: gen.Isolate;
  /** Persistent handle to the backing V8 `Context`. */
  readonly context: Global<gen.Context>;
  /** Set of all boxed {@link JSValueRef} handles owned by this context for cleanup on release. */
  readonly handles: Set<Global<gen.Value>>;
}

/** Opaque handle representing a JavaScript value pinned in a {@link JSGlobalContextRef}. */
export interface JSValueRef {
  readonly __brand: "JSValueRef";
  /** Owning global context. */
  readonly ctx: JSGlobalContextRef;
  /** Underlying V8 persistent `Global<Value>` handle. */
  readonly global: Global<gen.Value>;
}

/** Opaque handle representing a JavaScript object (alias of {@link JSValueRef}). */
export type JSObjectRef = JSValueRef;

/** Out-parameter container used to receive uncaught JS exceptions from JSC API calls. */
export interface JSExceptionBox {
  /** Caught exception value, or `null` if no exception occurred. */
  value: JSValueRef | null;
}

function withCtx<R>(ctx: JSGlobalContextRef, fn: (v8Ctx: gen.Context) => R): R {
  const isoScope = new IsolateScope(ctx.isolate);
  try {
    return HandleScope.run(ctx.isolate, () => {
      const c = ctx.context.get(ctx.isolate);
      const ctxScope = new ContextScope(c);
      try {
        return fn(c);
      } finally {
        ctxScope.dispose();
      }
    });
  } finally {
    isoScope.dispose();
  }
}

function boxValue(ctx: JSGlobalContextRef, local: gen.Value): JSValueRef {
  const g = new Global(ctx.isolate, local, gen.Value);
  ctx.handles.add(g);
  return { __brand: "JSValueRef", ctx, global: g };
}

/**
 * Creates a new global JavaScript execution context backed by a fresh V8 `Context`
 * (and a dedicated V8 `Isolate` unless `sharedIsolate` is supplied).
 *
 * Release with {@link JSGlobalContextRelease} when done.
 *
 * @param sharedIsolate - Optional existing V8 `Isolate` to share across contexts.
 * @returns Newly allocated {@link JSGlobalContextRef}.
 */
export function JSGlobalContextCreate(sharedIsolate?: gen.Isolate | null): JSGlobalContextRef {
  const managed = sharedIsolate ? null : createIsolate();
  const isolate = sharedIsolate ?? managed!.isolate;
  const isoScope = new IsolateScope(isolate);
  let context: Global<gen.Context>;
  try {
    context = HandleScope.run(isolate, () => {
      const c = createContext(isolate);
      return new Global(isolate, c, gen.Context);
    });
  } finally {
    isoScope.dispose();
  }
  return {
    __brand: "JSGlobalContextRef",
    managed,
    isolate,
    context,
    handles: new Set(),
  };
}

/**
 * Releases a {@link JSGlobalContextRef}, resetting all boxed {@link JSValueRef} handles,
 * releasing the backing V8 `Context`, and disposing the `Isolate` if owned.
 *
 * @param ctx - Global context to destroy.
 */
export function JSGlobalContextRelease(ctx: JSGlobalContextRef): void {
  for (const h of ctx.handles) h.reset();
  ctx.handles.clear();
  ctx.context.reset();
  ctx.managed?.dispose();
}

/**
 * Returns the global object (`globalThis`) of `ctx`.
 *
 * @param ctx - Target global context.
 */
export function JSContextGetGlobalObject(ctx: JSGlobalContextRef): JSObjectRef {
  return withCtx(ctx, (c) => boxValue(ctx, c.global()));
}

/**
 * Creates a {@link JSStringRef} from a UTF-8 JavaScript string.
 *
 * @param str - Input string.
 */
export function JSStringCreateWithUTF8CString(str: string): JSStringRef {
  return { __brand: "JSStringRef", value: str };
}

/**
 * Extracts the host JavaScript string from a {@link JSStringRef}.
 *
 * @param ref - String reference to read.
 */
export function JSStringGetUTF8CString(ref: JSStringRef): string {
  return ref.value;
}

/**
 * Returns the UTF-16 code-unit length of a {@link JSStringRef}.
 *
 * @param ref - String reference to measure.
 */
export function JSStringGetLength(ref: JSStringRef): number {
  return ref.value.length;
}

/**
 * Releases a {@link JSStringRef} (no-op in TypeScript; provided for C-API source compatibility).
 *
 * @param _ref - String reference to release.
 */
export function JSStringRelease(_ref: JSStringRef): void {}

/**
 * Compiles and evaluates a JavaScript `script` inside `ctx`.
 *
 * If compilation or execution throws, stores the exception in `exception.value` (when
 * provided) and returns `null`.
 *
 * @param ctx - Execution context.
 * @param script - Source code as a {@link JSStringRef}.
 * @param _thisObject - Reserved `this` binding parameter (optional).
 * @param _sourceURL - Reserved source URL parameter (optional).
 * @param _startingLineNumber - Reserved starting line number (optional).
 * @param exception - Optional {@link JSExceptionBox} populated on error.
 * @returns Completion value handle, or `null` if an exception was thrown.
 */
export function JSEvaluateScript(
  ctx: JSGlobalContextRef,
  script: JSStringRef,
  _thisObject: JSObjectRef | null = null,
  _sourceURL: JSStringRef | null = null,
  _startingLineNumber = 0,
  exception: JSExceptionBox | null = null,
): JSValueRef | null {
  return withCtx(ctx, (c) => {
    const tc = new TryCatch(ctx.isolate);
    try {
      const src = stringFromUtf8Checked(ctx.isolate, script.value);
      const compiled = gen.Script.compile(c, src);
      if (compiled.isEmpty()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return null;
      }
      const res = compiled.toLocalChecked().run(c);
      if (res.isEmpty()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return null;
      }
      return boxValue(ctx, res.toLocalChecked());
    } finally {
      tc.dispose();
    }
  });
}

/**
 * Checks whether `script` parses with valid JavaScript syntax in `ctx` without executing it.
 *
 * @param ctx - Execution context.
 * @param script - Source code to parse.
 * @param _sourceURL - Reserved source URL parameter (optional).
 * @param _startingLineNumber - Reserved starting line number (optional).
 * @param exception - Optional {@link JSExceptionBox} populated on syntax error.
 * @returns `true` if `script` compiled without syntax errors; `false` otherwise.
 */
export function JSCheckScriptSyntax(
  ctx: JSGlobalContextRef,
  script: JSStringRef,
  _sourceURL: JSStringRef | null = null,
  _startingLineNumber = 0,
  exception: JSExceptionBox | null = null,
): boolean {
  return withCtx(ctx, (c) => {
    const tc = new TryCatch(ctx.isolate);
    try {
      const src = stringFromUtf8Checked(ctx.isolate, script.value);
      const compiled = gen.Script.compile(c, src);
      if (compiled.isEmpty()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return false;
      }
      return true;
    } finally {
      tc.dispose();
    }
  });
}

/**
 * Advises the backing V8 isolate to perform garbage collection (`lowMemoryNotification()`).
 *
 * @param ctx - Target global context.
 */
export function JSGarbageCollect(ctx: JSGlobalContextRef): void {
  ctx.isolate.lowMemoryNotification();
}

/** Creates a {@link JSValueRef} representing JavaScript `undefined`. */
export function JSValueMakeUndefined(ctx: JSGlobalContextRef): JSValueRef {
  return withCtx(ctx, () => boxValue(ctx, v8Undefined(ctx.isolate)));
}

/** Creates a {@link JSValueRef} representing JavaScript `null`. */
export function JSValueMakeNull(ctx: JSGlobalContextRef): JSValueRef {
  return withCtx(ctx, () => boxValue(ctx, v8Null(ctx.isolate)));
}

/** Creates a {@link JSValueRef} representing a JavaScript boolean primitive. */
export function JSValueMakeBoolean(ctx: JSGlobalContextRef, value: boolean): JSValueRef {
  return withCtx(ctx, () => boxValue(ctx, value ? v8True(ctx.isolate) : v8False(ctx.isolate)));
}

/** Creates a {@link JSValueRef} representing an IEEE-754 double-precision number. */
export function JSValueMakeNumber(ctx: JSGlobalContextRef, value: number): JSValueRef {
  return withCtx(ctx, () => boxValue(ctx, gen.V8Number.newNumber(ctx.isolate, value)));
}

/** Creates a {@link JSValueRef} representing a JavaScript string primitive from `str`. */
export function JSValueMakeString(ctx: JSGlobalContextRef, str: JSStringRef): JSValueRef {
  return withCtx(ctx, () => boxValue(ctx, stringFromUtf8Checked(ctx.isolate, str.value)));
}

/** Returns the {@link JSType} tag of `val`. */
export function JSValueGetType(ctx: JSGlobalContextRef, val: JSValueRef): JSType {
  return withCtx(ctx, () => {
    const v = val.global.get(ctx.isolate);
    if (v.isUndefined()) return JSType.kJSTypeUndefined;
    if (v.isNull()) return JSType.kJSTypeNull;
    if (v.isBoolean()) return JSType.kJSTypeBoolean;
    if (v.isNumber()) return JSType.kJSTypeNumber;
    if (v.isString()) return JSType.kJSTypeString;
    if (v.isSymbol()) return JSType.kJSTypeSymbol;
    return JSType.kJSTypeObject;
  });
}

/** Returns `true` if `val` is `undefined`. */
export function JSValueIsUndefined(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeUndefined;
}
/** Returns `true` if `val` is `null`. */
export function JSValueIsNull(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeNull;
}
/** Returns `true` if `val` is a boolean primitive. */
export function JSValueIsBoolean(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeBoolean;
}
/** Returns `true` if `val` is a number primitive. */
export function JSValueIsNumber(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeNumber;
}
/** Returns `true` if `val` is a string primitive. */
export function JSValueIsString(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeString;
}
/** Returns `true` if `val` is an object (including functions and arrays). */
export function JSValueIsObject(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return JSValueGetType(ctx, val) === JSType.kJSTypeObject;
}

/** Converts `val` to a boolean using ECMAScript `ToBoolean`. */
export function JSValueToBoolean(ctx: JSGlobalContextRef, val: JSValueRef): boolean {
  return withCtx(ctx, () => val.global.get(ctx.isolate).booleanValue(ctx.isolate));
}

/**
 * Converts `val` to a number using ECMAScript `ToNumber`.
 *
 * Returns `NaN` and populates `exception.value` (if provided) when conversion throws.
 */
export function JSValueToNumber(
  ctx: JSGlobalContextRef,
  val: JSValueRef,
  exception: JSExceptionBox | null = null,
): number {
  return withCtx(ctx, (c) => {
    const tc = new TryCatch(ctx.isolate);
    try {
      const m = val.global.get(ctx.isolate).numberValue(c);
      if (m.isNothing()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return NaN;
      }
      return m.fromJust();
    } finally {
      tc.dispose();
    }
  });
}

/**
 * Converts `val` to a {@link JSStringRef} copy using ECMAScript `ToString`.
 *
 * Returns `null` and populates `exception.value` (if provided) when conversion throws.
 */
export function JSValueToStringCopy(
  ctx: JSGlobalContextRef,
  val: JSValueRef,
  exception: JSExceptionBox | null = null,
): JSStringRef | null {
  return withCtx(ctx, (c) => {
    const tc = new TryCatch(ctx.isolate);
    try {
      const s = val.global.get(ctx.isolate).toString(c);
      if (s.isEmpty()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return null;
      }
      return JSStringCreateWithUTF8CString(stringToUtf8(ctx.isolate, s.toLocalChecked()));
    } finally {
      tc.dispose();
    }
  });
}

/** Creates a new empty plain JavaScript object (`{}`) in `ctx`. */
export function JSObjectMake(ctx: JSGlobalContextRef): JSObjectRef {
  return withCtx(ctx, () => boxValue(ctx, gen.V8Object.newObject(ctx.isolate)));
}

/**
 * Creates a new JavaScript `Array` in `ctx` initialized with `elements`.
 *
 * @param ctx - Target global context.
 * @param elements - Initial element values (default empty).
 */
export function JSObjectMakeArray(
  ctx: JSGlobalContextRef,
  elements: readonly JSValueRef[] = [],
): JSObjectRef {
  return withCtx(ctx, (c) => {
    const arr = gen.V8Array.new(ctx.isolate, elements.length);
    for (let i = 0; i < elements.length; i++) {
      arr.set3(c, i, elements[i].global.get(ctx.isolate));
    }
    return boxValue(ctx, arr);
  });
}

/**
 * Host callback invoked when a function created by
 * {@link JSObjectMakeFunctionWithCallback} is called from guest JavaScript.
 */
export type JSObjectCallAsFunctionCallback = (
  ctx: JSGlobalContextRef,
  thisObject: JSObjectRef,
  args: JSValueRef[],
) => JSValueRef;

/**
 * Creates a JavaScript function object backed by a host TypeScript callback.
 *
 * @param ctx - Target global context.
 * @param _name - Optional function name reference.
 * @param callback - Host callback receiving `(ctx, thisObject, args)` and returning a {@link JSValueRef}.
 */
export function JSObjectMakeFunctionWithCallback(
  ctx: JSGlobalContextRef,
  _name: JSStringRef | null,
  callback: JSObjectCallAsFunctionCallback,
): JSObjectRef {
  return withCtx(ctx, (c) => {
    const fn = createFunction(c, ctx.isolate, (info) => {
      const thisObj = boxValue(ctx, info.thisObject());
      const args: JSValueRef[] = [];
      for (let i = 0; i < info.length(); i++) {
        args.push(boxValue(ctx, info.get(i)));
      }
      const res = callback(ctx, thisObj, args);
      info.getReturnValue().set(res.global.get(ctx.isolate));
    }).toLocalChecked();
    return boxValue(ctx, fn);
  });
}

/** Reads property `propertyName` from `obj` (returning `undefined` if absent). */
export function JSObjectGetProperty(
  ctx: JSGlobalContextRef,
  obj: JSObjectRef,
  propertyName: JSStringRef,
): JSValueRef {
  return withCtx(ctx, (c) => {
    const o = obj.global.get(ctx.isolate).as(gen.V8Object);
    const v = o.get(c, stringFromUtf8Checked(ctx.isolate, propertyName.value));
    return boxValue(ctx, v.isEmpty() ? v8Undefined(ctx.isolate) : v.toLocalChecked());
  });
}

/** Assigns `value` to property `propertyName` on `obj`. */
export function JSObjectSetProperty(
  ctx: JSGlobalContextRef,
  obj: JSObjectRef,
  propertyName: JSStringRef,
  value: JSValueRef,
): void {
  withCtx(ctx, (c) => {
    const o = obj.global.get(ctx.isolate).as(gen.V8Object);
    o.set(c, stringFromUtf8Checked(ctx.isolate, propertyName.value), value.global.get(ctx.isolate));
  });
}

/** Returns `true` if `obj` has property `propertyName` (including its prototype chain). */
export function JSObjectHasProperty(
  ctx: JSGlobalContextRef,
  obj: JSObjectRef,
  propertyName: JSStringRef,
): boolean {
  return withCtx(ctx, (c) => {
    const o = obj.global.get(ctx.isolate).as(gen.V8Object);
    return o.has(c, stringFromUtf8Checked(ctx.isolate, propertyName.value)).fromMaybe(false);
  });
}

/** Deletes property `propertyName` from `obj`, returning `true` on success. */
export function JSObjectDeleteProperty(
  ctx: JSGlobalContextRef,
  obj: JSObjectRef,
  propertyName: JSStringRef,
): boolean {
  return withCtx(ctx, (c) => {
    const o = obj.global.get(ctx.isolate).as(gen.V8Object);
    return o.delete(c, stringFromUtf8Checked(ctx.isolate, propertyName.value)).fromMaybe(false);
  });
}

/**
 * Invokes `fnObj` as a function with receiver `thisObject` and arguments `args`.
 *
 * Returns `null` and populates `exception.value` (if provided) when invocation throws.
 */
export function JSObjectCallAsFunction(
  ctx: JSGlobalContextRef,
  fnObj: JSObjectRef,
  thisObject: JSObjectRef | null,
  args: readonly JSValueRef[] = [],
  exception: JSExceptionBox | null = null,
): JSValueRef | null {
  return withCtx(ctx, (c) => {
    const tc = new TryCatch(ctx.isolate);
    try {
      const fn = fnObj.global.get(ctx.isolate).as(gen.V8Function);
      const recv = thisObject ? thisObject.global.get(ctx.isolate) : v8Undefined(ctx.isolate);
      const v8Args = args.map((a) => a.global.get(ctx.isolate));
      const res = fn.call(ctx.isolate, c, recv, v8Args.length, v8Args);
      if (res.isEmpty()) {
        if (exception && tc.hasCaught()) exception.value = boxValue(ctx, getTryCatchException(tc));
        return null;
      }
      return boxValue(ctx, res.toLocalChecked());
    } finally {
      tc.dispose();
    }
  });
}

/**
 * Allocates a zero-initialized `Uint8Array` of `length` bytes inside `ctx` and
 * returns both the guest object handle and a zero-copy host `Uint8Array` view over
 * its backing store in V8-wasm linear memory.
 *
 * Call `disposeBackingStore()` when finished reading or writing `bytes`.
 *
 * @param ctx - Target global context.
 * @param length - Byte length of the typed array.
 */
export function JSObjectMakeTypedArray(
  ctx: JSGlobalContextRef,
  length: number,
): { ref: JSObjectRef; bytes: Uint8Array; disposeBackingStore: () => void } {
  return withCtx(ctx, () => {
    const ab = gen.V8ArrayBuffer.new(
      ctx.isolate,
      length,
      gen.BackingStoreInitializationMode.kZeroInitialized,
    );
    const bs = ab.getBackingStore();
    const ta = gen.V8Uint8Array.new(ab, 0, length);
    return {
      ref: boxValue(ctx, ta),
      bytes: getBackingStoreBytes(bs),
      disposeBackingStore: () => bs.dispose(),
    };
  });
}
