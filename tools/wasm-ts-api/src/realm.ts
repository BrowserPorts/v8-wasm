/**
 * Cross-realm `GuestRealm` and bidirectional `Membrane` over `@browser-ports/v8-wasm`.
 *
 * Each `GuestRealm` owns a real V8 `Context` (and optional dedicated `Isolate`)
 * with completely separate built-in intrinsics and a live `Proxy` membrane boundary.
 *
 * @module
 */

import * as gen from "./gen/v8_api.js";
import {
  getWasm,
  HandleScope,
  IsolateScope,
  ContextScope,
  TryCatch,
  Global,
  getBackingStoreBytes,
} from "./runtime.js";
import {
  createIsolate,
  createContext,
  type ManagedIsolate,
  stringFromUtf8Checked,
  stringToUtf8,
  createFunction,
  getTryCatchException,
} from "./index.js";

/** Script compilation mode for {@link GuestRealm.evalInRealm} and {@link GuestRealm.runScript}. */
export type CompileType = "classic" | "module";

/**
 * Optional source transformation hook invoked before guest JavaScript is compiled.
 *
 * @param source - Original JavaScript source text.
 * @param type - Compilation mode (`"classic"` or `"module"`).
 * @param next - Pass-through callback returning transformed source.
 * @returns Final source text compiled by V8.
 */
export type CompileHook = (
  source: string,
  type: CompileType,
  next: (source: string) => string,
) => string;

/**
 * Compilation metadata passed to {@link GuestRealm.evalInRealm} and {@link GuestRealm.runScript}.
 */
export interface ScriptOpts {
  /** Source URL attached via `v8.ScriptOrigin` for stack traces and DevTools. */
  url?: string;
  /** Compilation mode (`"classic"` by default, or `"module"`). */
  type?: CompileType;
}

/**
 * Configuration options for constructing a {@link GuestRealm}.
 */
export interface GuestRealmOptions {
  /** Reuse an existing `Isolate` instead of creating a new dedicated `Isolate`. */
  isolate?: gen.Isolate;
  /** Optional source transform hook invoked before compilation. */
  compileHook?: CompileHook;
}

/**
 * Returns the V8 `undefined` primitive singleton for `isolate`, mirroring `v8::Undefined(isolate)`.
 */
export function v8Undefined(isolate: gen.Isolate): gen.Primitive {
  return new gen.Primitive(getWasm()._v8_api_undefined(isolate.ptr) >>> 0);
}

/**
 * Returns the V8 `null` primitive singleton for `isolate`, mirroring `v8::Null(isolate)`.
 */
export function v8Null(isolate: gen.Isolate): gen.Primitive {
  return new gen.Primitive(getWasm()._v8_api_null(isolate.ptr) >>> 0);
}

/**
 * Returns the V8 `true` boolean singleton for `isolate`, mirroring `v8::True(isolate)`.
 */
export function v8True(isolate: gen.Isolate): gen.V8Boolean {
  return new gen.V8Boolean(getWasm()._v8_api_true(isolate.ptr) >>> 0);
}

/**
 * Returns the V8 `false` boolean singleton for `isolate`, mirroring `v8::False(isolate)`.
 */
export function v8False(isolate: gen.Isolate): gen.V8Boolean {
  return new gen.V8Boolean(getWasm()._v8_api_false(isolate.ptr) >>> 0);
}

/**
 * Bidirectional membrane marshaling values across the host JS and V8-wasm realm boundary.
 *
 * - Primitives (`undefined`, `null`, `boolean`, `number`, `string`, `bigint`, `symbol`) cross by value.
 * - `ArrayBuffer` and `ArrayBufferView` instances are copied cleanly across linear memory.
 * - Host functions are wrapped as V8 callbacks; guest functions become callable host functions.
 * - Guest objects are exposed to the host as live `Proxy` objects (`get`, `set`, `has`,
 *   `deleteProperty`, `ownKeys`, `getOwnPropertyDescriptor`).
 */
export class Membrane {
  private readonly guestHandles = new Set<Global<gen.Value>>();
  private readonly hostToGuestProxy = new WeakMap<object, Global<gen.V8Object>>();

  /**
   * Creates a `Membrane` bound to a specific V8 `Isolate` and persistent `Context`.
   *
   * @param isolate - Owning V8 `Isolate`.
   * @param contextGlobal - Persistent handle to the guest `Context`.
   */
  constructor(
    private readonly isolate: gen.Isolate,
    private readonly contextGlobal: Global<gen.Context>,
  ) {}

  private withContext<R>(fn: (ctx: gen.Context) => R): R {
    const isoScope = new IsolateScope(this.isolate);
    try {
      return HandleScope.run(this.isolate, () => {
        const ctx = this.contextGlobal.get(this.isolate);
        const ctxScope = new ContextScope(ctx);
        try {
          return fn(ctx);
        } finally {
          ctxScope.dispose();
        }
      });
    } finally {
      isoScope.dispose();
    }
  }

  /**
   * Marshals a host JavaScript value into a guest V8 `Value` handle.
   *
   * Must be called inside an active {@link HandleScope} and {@link ContextScope}.
   *
   * @param ctx - Active guest V8 `Context`.
   * @param value - Host value to marshal into the guest realm.
   * @returns Guest V8 `Value` handle.
   */
  toGuest(ctx: gen.Context, value: unknown): gen.Value {
    const iso = this.isolate;
    if (value === undefined) return v8Undefined(iso);
    if (value === null) return v8Null(iso);
    switch (typeof value) {
      case "boolean":
        return value ? v8True(iso) : v8False(iso);
      case "number":
        return gen.V8Number.newNumber(iso, value);
      case "string":
        return stringFromUtf8Checked(iso, value);
      case "bigint":
        return gen.V8BigInt.new(iso, value);
      case "symbol": {
        const key = Symbol.keyFor(value);
        const desc = stringFromUtf8Checked(iso, value.description ?? "");
        return key !== undefined ? gen.V8Symbol.for(iso, desc) : gen.V8Symbol.new(iso, desc);
      }
      case "function": {
        const hostFn = value as (...args: unknown[]) => unknown;
        const fn = createFunction(ctx, iso, (info) => {
          const callCtx = info.getIsolate().getCurrentContext();
          const args: unknown[] = [];
          for (let i = 0; i < info.length(); i++) {
            args.push(this.toHost(callCtx, info.get(i)));
          }
          const res = Reflect.apply(hostFn, undefined, args);
          info.getReturnValue().set(this.toGuest(callCtx, res));
        }).toLocalChecked();
        return fn;
      }
      case "object": {
        const obj = value as object;
        const cached = this.hostToGuestProxy.get(obj);
        if (cached && !cached.isEmpty()) {
          return cached.get(iso);
        }
        if (Array.isArray(obj)) {
          const arr = gen.V8Array.new(iso, obj.length);
          for (let i = 0; i < obj.length; i++) {
            arr.set3(ctx, i, this.toGuest(ctx, obj[i]));
          }
          return arr;
        }
        if (obj instanceof ArrayBuffer) {
          const ab = gen.V8ArrayBuffer.new(
            iso,
            obj.byteLength,
            gen.BackingStoreInitializationMode.kZeroInitialized,
          );
          const bs = ab.getBackingStore();
          try {
            getBackingStoreBytes(bs).set(new Uint8Array(obj));
          } finally {
            bs.dispose();
          }
          return ab;
        }
        if (ArrayBuffer.isView(obj)) {
          const view = new Uint8Array(obj.buffer, obj.byteOffset, obj.byteLength);
          const ab = gen.V8ArrayBuffer.new(
            iso,
            view.byteLength,
            gen.BackingStoreInitializationMode.kZeroInitialized,
          );
          const bs = ab.getBackingStore();
          try {
            getBackingStoreBytes(bs).set(view);
          } finally {
            bs.dispose();
          }
          return gen.V8Uint8Array.new(ab, 0, view.byteLength);
        }
        if (obj instanceof Date) {
          return gen.V8Date.new(ctx, obj.getTime()).toLocalChecked();
        }
        if (obj instanceof Error) {
          const msg = stringFromUtf8Checked(iso, obj.message);
          return gen.Exception.error(msg);
        }
        // Plain or host object: create a guest mirror object with live property/method wrappers.
        const gObj = gen.V8Object.newObject(iso);
        const persistent = new Global(iso, gObj, gen.V8Object);
        this.hostToGuestProxy.set(obj, persistent);
        this.guestHandles.add(persistent as unknown as Global<gen.Value>);
        for (const key of Object.keys(obj)) {
          const v = (obj as Record<string, unknown>)[key];
          gObj.set(ctx, stringFromUtf8Checked(iso, key), this.toGuest(ctx, v));
        }
        return gObj;
      }
      default:
        return v8Undefined(iso);
    }
  }

  /**
   * Marshals a guest V8 `Value` handle to a host JavaScript value
   * (primitives by value, `ArrayBuffer` by copy, functions as callable wrappers,
   * and objects as live `Proxy` instances).
   *
   * @param ctx - Active guest V8 `Context`.
   * @param val - Guest V8 `Value` handle to marshal.
   * @returns Marshaled host value.
   */
  toHost(ctx: gen.Context, val: gen.Value): unknown {
    if (val.isNull()) return null;
    if (val.isUndefined()) return undefined;
    if (val.isBoolean()) return val.booleanValue(this.isolate);
    if (val.isNumber()) return val.numberValue(ctx).fromMaybe(NaN);
    if (val.isString()) return stringToUtf8(this.isolate, val.as(gen.V8String));
    if (val.isBigInt()) return val.integerValue(ctx).fromMaybe(0n);
    if (val.isSymbol()) {
      const desc = val.as(gen.V8Symbol).description(this.isolate);
      const s = desc.isString() ? stringToUtf8(this.isolate, desc.as(gen.V8String)) : undefined;
      return Symbol(s);
    }
    if (val.isArrayBuffer()) {
      const ab = val.as(gen.V8ArrayBuffer);
      const bs = ab.getBackingStore();
      try {
        const bytes = getBackingStoreBytes(bs);
        const copy = new Uint8Array(bytes.length);
        copy.set(bytes);
        return copy.buffer;
      } finally {
        bs.dispose();
      }
    }
    if (val.isFunction()) {
      const fnGlobal = new Global(this.isolate, val.as(gen.V8Function), gen.V8Function);
      this.guestHandles.add(fnGlobal as unknown as Global<gen.Value>);
      return this.wrapGuestFunction(fnGlobal);
    }
    if (val.isObject()) {
      const objGlobal = new Global(this.isolate, val.as(gen.V8Object), gen.V8Object);
      this.guestHandles.add(objGlobal as unknown as Global<gen.Value>);
      return this.wrapGuestObject(objGlobal);
    }
    return undefined;
  }

  private wrapGuestFunction(fnGlobal: Global<gen.V8Function>): (...args: unknown[]) => unknown {
    const membrane = this;
    const target = function (this: unknown, ...args: unknown[]): unknown {
      return membrane.withContext((ctx) => {
        const tc = new TryCatch(membrane.isolate);
        try {
          const fn = fnGlobal.get(membrane.isolate);
          const guestArgs = args.map((a) => membrane.toGuest(ctx, a));
          const recv = v8Undefined(membrane.isolate);
          const maybeRes = fn.call(membrane.isolate, ctx, recv, guestArgs.length, guestArgs);
          if (maybeRes.isEmpty()) {
            throw membrane.extractThrown(ctx, tc);
          }
          return membrane.toHost(ctx, maybeRes.toLocalChecked());
        } finally {
          tc.dispose();
        }
      });
    };
    return target;
  }

  private wrapGuestObject(objGlobal: Global<gen.V8Object>): Record<PropertyKey, unknown> {
    const membrane = this;
    return new Proxy(Object.create(null) as Record<PropertyKey, unknown>, {
      get(_target, prop) {
        if (prop === Symbol.toStringTag) return "V8GuestObject";
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const key = membrane.toGuest(ctx, prop);
          const maybe = obj.get(ctx, key);
          return maybe.isEmpty() ? undefined : membrane.toHost(ctx, maybe.toLocalChecked());
        });
      },
      set(_target, prop, value) {
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const key = membrane.toGuest(ctx, prop);
          return obj.set(ctx, key, membrane.toGuest(ctx, value)).fromMaybe(false);
        });
      },
      has(_target, prop) {
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const key = membrane.toGuest(ctx, prop);
          return obj.has(ctx, key).fromMaybe(false);
        });
      },
      deleteProperty(_target, prop) {
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const key = membrane.toGuest(ctx, prop);
          return obj.delete(ctx, key).fromMaybe(false);
        });
      },
      ownKeys() {
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const maybeArr = obj.getOwnPropertyNames(ctx);
          if (maybeArr.isEmpty()) return [];
          const arr = maybeArr.toLocalChecked();
          const len = arr.length();
          const keys: string[] = [];
          for (let i = 0; i < len; i++) {
            const k = arr.get3(ctx, i);
            if (!k.isEmpty()) {
              const s = k.toLocalChecked().toString(ctx);
              if (!s.isEmpty()) keys.push(stringToUtf8(membrane.isolate, s.toLocalChecked()));
            }
          }
          return keys;
        });
      },
      getOwnPropertyDescriptor(_target, prop) {
        return membrane.withContext((ctx) => {
          const obj = objGlobal.get(membrane.isolate);
          const key = membrane.toGuest(ctx, prop);
          if (!obj.has(ctx, key).fromMaybe(false)) return undefined;
          const val = obj.get(ctx, key);
          return {
            configurable: true,
            enumerable: true,
            writable: true,
            value: val.isEmpty() ? undefined : membrane.toHost(ctx, val.toLocalChecked()),
          };
        });
      },
    });
  }

  /**
   * Converts a caught V8 exception from `tc` into a host `Error` (preserving `name`
   * and `message` for guest error objects) or marshaled primitive.
   *
   * @param ctx - Active guest `Context`.
   * @param tc - `TryCatch` block that captured the exception.
   */
  extractThrown(ctx: gen.Context, tc: TryCatch): unknown {
    if (!tc.hasCaught()) return new Error("Guest execution failed without exception");
    const ex = getTryCatchException(tc);
    if (ex.isObject()) {
      const obj = ex.as(gen.V8Object);
      const nameVal = obj.get(ctx, stringFromUtf8Checked(this.isolate, "name"));
      const msgVal = obj.get(ctx, stringFromUtf8Checked(this.isolate, "message"));
      const name =
        !nameVal.isEmpty() && nameVal.toLocalChecked().isString()
          ? stringToUtf8(this.isolate, nameVal.toLocalChecked().as(gen.V8String))
          : "Error";
      const msg =
        !msgVal.isEmpty() && msgVal.toLocalChecked().isString()
          ? stringToUtf8(this.isolate, msgVal.toLocalChecked().as(gen.V8String))
          : stringToUtf8(this.isolate, ex.toString(ctx).toLocalChecked());
      const err = new Error(msg);
      err.name = name;
      return err;
    }
    return this.toHost(ctx, ex);
  }

  /** Resets all persistent V8 handles retained by this membrane. */
  dispose(): void {
    for (const h of this.guestHandles) {
      h.reset();
    }
    this.guestHandles.clear();
  }
}

/**
 * High-level isolated JavaScript realm backed by a real V8-wasm `Context` (and an
 * optional dedicated `Isolate`) paired with a bidirectional {@link Membrane}.
 *
 * Each `GuestRealm` has completely disjoint built-in prototypes (`Object`, `Array`,
 * `Function`, etc.) and supports deterministic cleanup via `dispose()` or `using`.
 */
export class GuestRealm {
  /** V8 `Isolate` hosting this realm (either owned or shared via `options.isolate`). */
  readonly isolate: gen.Isolate;
  /** Bidirectional {@link Membrane} marshaling values in and out of this realm. */
  readonly membrane: Membrane;
  private readonly managedIsolate: ManagedIsolate | null;
  private readonly contextGlobal: Global<gen.Context>;
  private readonly compileHook?: CompileHook;
  private disposed = false;

  /**
   * Constructs a new `GuestRealm`, creating a fresh V8 `Context` (and a dedicated
   * `Isolate` unless `options.isolate` is provided).
   *
   * @param options - Optional shared isolate and pre-compile source hook.
   */
  constructor(options: GuestRealmOptions = {}) {
    if (options.isolate) {
      this.managedIsolate = null;
      this.isolate = options.isolate;
    } else {
      this.managedIsolate = createIsolate();
      this.isolate = this.managedIsolate.isolate;
    }
    this.compileHook = options.compileHook;

    const isoScope = new IsolateScope(this.isolate);
    try {
      this.contextGlobal = HandleScope.run(this.isolate, () => {
        const ctx = createContext(this.isolate);
        return new Global(this.isolate, ctx, gen.Context);
      });
    } finally {
      isoScope.dispose();
    }
    this.membrane = new Membrane(this.isolate, this.contextGlobal);
  }

  /**
   * Compiles and executes `source` inside the guest V8 realm and marshals the
   * completion value back across the {@link Membrane}.
   *
   * Guest syntax and runtime exceptions are extracted and rethrown in the host realm.
   *
   * @param source - JavaScript source text to compile and evaluate.
   * @param opts - Optional script URL and compilation mode.
   * @returns Marshaled result (primitive by value, guest function wrapper, or live `Proxy`).
   */
  evalInRealm(source: string, opts: ScriptOpts = {}): unknown {
    const transformed = this.compileHook
      ? this.compileHook(source, opts.type ?? "classic", (s) => s)
      : source;

    const isoScope = new IsolateScope(this.isolate);
    try {
      return HandleScope.run(this.isolate, () => {
        const ctx = this.contextGlobal.get(this.isolate);
        const ctxScope = new ContextScope(ctx);
        const tc = new TryCatch(this.isolate);
        try {
          const src = stringFromUtf8Checked(this.isolate, transformed);
          let originPtr = 0;
          if (opts.url) {
            const urlVal = stringFromUtf8Checked(this.isolate, opts.url);
            originPtr = getWasm()._v8_api_script_origin_new(
              urlVal.ptr,
              0,
              0,
              0,
              -1,
              0,
              0,
              0,
              opts.type === "module" ? 1 : 0,
            ) >>> 0;
          }
          try {
            const compiled = originPtr
              ? gen.Script.compile(ctx, src, new gen.ScriptOrigin(originPtr))
              : gen.Script.compile(ctx, src);
            if (compiled.isEmpty()) {
              throw this.membrane.extractThrown(ctx, tc);
            }
            const res = compiled.toLocalChecked().run(ctx);
            if (res.isEmpty()) {
              throw this.membrane.extractThrown(ctx, tc);
            }
            return this.membrane.toHost(ctx, res.toLocalChecked());
          } finally {
            if (originPtr) getWasm()._v8_api_script_origin_delete(originPtr);
          }
        } finally {
          tc.dispose();
          ctxScope.dispose();
        }
      });
    } finally {
      isoScope.dispose();
    }
  }

  /**
   * Alias for {@link evalInRealm}.
   *
   * @param source - JavaScript source text to compile and evaluate.
   * @param opts - Optional script URL and compilation mode.
   */
  runScript(source: string, opts: ScriptOpts = {}): unknown {
    return this.evalInRealm(source, opts);
  }

  /**
   * Defines a property on the guest realm's `globalThis` object, marshaling `value`
   * across the {@link Membrane} into V8.
   *
   * @param name - Global property name in the guest realm.
   * @param value - Host value (primitive, function, object, `ArrayBuffer`, etc.) to expose.
   */
  defineGlobal(name: string, value: unknown): void {
    const isoScope = new IsolateScope(this.isolate);
    try {
      HandleScope.run(this.isolate, () => {
        const ctx = this.contextGlobal.get(this.isolate);
        const ctxScope = new ContextScope(ctx);
        try {
          ctx.global().set(
            ctx,
            stringFromUtf8Checked(this.isolate, name),
            this.membrane.toGuest(ctx, value),
          );
        } finally {
          ctxScope.dispose();
        }
      });
    } finally {
      isoScope.dispose();
    }
  }

  /** Disposes the membrane, releases the guest `Context`, and disposes the `Isolate` if owned. */
  dispose(): void {
    if (this.disposed) return;
    this.disposed = true;
    this.membrane.dispose();
    this.contextGlobal.reset();
    this.managedIsolate?.dispose();
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Factory helper that creates a new {@link GuestRealm}.
 *
 * @param options - Optional shared `Isolate` and pre-compile source transform hook.
 */
export function createGuestRealm(options: GuestRealmOptions = {}): GuestRealm {
  return new GuestRealm(options);
}
