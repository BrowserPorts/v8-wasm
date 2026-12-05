/**
 * `@browser-ports/v8-wasm/shadowrealm-polyfill` — TC39 `ShadowRealm` implementation
 * backed by a real V8-wasm `Isolate` and `Context`.
 *
 * Enforces the TC39 callable-boundary contract: only primitive values and wrapped
 * functions may cross the realm boundary, and guest exceptions are surfaced in the
 * caller realm as `TypeError` instances.
 *
 * @module
 */

import { createGuestRealm, type GuestRealm, type GuestRealmOptions } from "../realm.js";

/**
 * JavaScript primitive values allowed to cross the TC39 `ShadowRealm` boundary
 * directly by value.
 */
export type ShadowRealmPrimitive =
  | undefined
  | null
  | boolean
  | number
  | string
  | bigint
  | symbol;

/**
 * Callable wrapper returned when a function crosses the `ShadowRealm` boundary.
 *
 * All arguments and return values are validated against the callable boundary
 * (`TypeError` is thrown if a non-callable object is passed or returned), and
 * exceptions thrown inside the wrapped function are converted to caller-realm
 * `TypeError` instances.
 */
export type ShadowRealmWrappedFunction = (
  ...args: unknown[]
) => ShadowRealmPrimitive | ShadowRealmWrappedFunction;

function describeThrown(thrown: unknown): string {
  if (typeof thrown === "string") return thrown;
  if (typeof thrown === "number" || typeof thrown === "boolean" || typeof thrown === "bigint") {
    return String(thrown);
  }
  if (typeof thrown === "object" && thrown !== null) {
    const e = thrown as { name?: unknown; message?: unknown };
    if (typeof e.name === "string" && typeof e.message === "string") {
      return `${e.name}: ${e.message}`;
    }
    if (typeof e.message === "string") return e.message;
  }
  return "ShadowRealm evaluation threw a non-inspectable value";
}

function toCallerRealmTypeError(context: string, thrown: unknown): TypeError {
  return new TypeError(`${context}: ${describeThrown(thrown)}`);
}

function getWrappedValue(
  context: string,
  value: unknown,
): ShadowRealmPrimitive | ShadowRealmWrappedFunction {
  if (typeof value === "function") {
    const fn = value as (...args: unknown[]) => unknown;
    return (...args: unknown[]) => {
      for (const a of args) {
        if (typeof a === "object" && a !== null) {
          throw new TypeError(`${context}: argument is not primitive or callable`);
        }
      }
      let result: unknown;
      try {
        result = Reflect.apply(fn, undefined, args);
      } catch (thrown) {
        throw toCallerRealmTypeError(context, thrown);
      }
      return getWrappedValue(context, result);
    };
  }
  if (typeof value === "object" && value !== null) {
    throw new TypeError(`${context}: result is not primitive or callable (not transferable)`);
  }
  return value as ShadowRealmPrimitive;
}

/**
 * TC39 `ShadowRealm` backed by an isolated V8-wasm {@link GuestRealm}.
 *
 * Each `ShadowRealm` owns an independent global environment and disjoint set of
 * ECMAScript built-ins. Values crossing {@link evaluate} or wrapped function calls
 * are strictly restricted to primitives and {@link ShadowRealmWrappedFunction}
 * callables.
 *
 * @example
 * ```ts
 * import { ShadowRealm } from '@browser-ports/v8-wasm/shadowrealm-polyfill';
 *
 * using realm = new ShadowRealm();
 * const sum = realm.evaluate('(a, b) => a + b') as (a: number, b: number) => number;
 * console.log(sum(19, 23)); // 42
 * ```
 */
export class ShadowRealm {
  readonly #realm: GuestRealm;

  /**
   * Creates a new `ShadowRealm` with its own V8 `Context` (and dedicated `Isolate`
   * unless `options.isolate` is provided).
   *
   * @param options - Optional underlying {@link GuestRealmOptions}.
   */
  constructor(options?: GuestRealmOptions) {
    this.#realm = createGuestRealm(options);
  }

  /**
   * Evaluates `sourceText` synchronously inside this `ShadowRealm` and returns the
   * completion value after passing it through the TC39 callable boundary.
   *
   * @param sourceText - JavaScript source code to evaluate.
   * @returns A {@link ShadowRealmPrimitive} or {@link ShadowRealmWrappedFunction}.
   * @throws `TypeError` if `sourceText` is not a string, if evaluation throws, or if
   * the completion value is a non-callable object.
   */
  evaluate(sourceText: string): ShadowRealmPrimitive | ShadowRealmWrappedFunction {
    if (typeof sourceText !== "string") {
      throw new TypeError("ShadowRealm.prototype.evaluate: sourceText must be a string");
    }
    let completion: unknown;
    try {
      completion = this.#realm.evalInRealm(sourceText);
    } catch (thrown) {
      throw toCallerRealmTypeError("ShadowRealm.prototype.evaluate", thrown);
    }
    return getWrappedValue("ShadowRealm.prototype.evaluate", completion);
  }

  /**
   * TC39 `ShadowRealm.prototype.importValue(specifier, bindingName)` entrypoint.
   *
   * Validates that `specifier` and `bindingName` are strings and rejects with a
   * `TypeError` when no host module resolver is configured.
   *
   * @param specifier - Module specifier string.
   * @param bindingName - Exported binding name to retrieve.
   * @returns A promise that rejects with `TypeError` unless a host resolver is configured.
   */
  importValue(
    specifier: string,
    bindingName: string,
  ): Promise<ShadowRealmPrimitive | ShadowRealmWrappedFunction> {
    if (typeof specifier !== "string" || typeof bindingName !== "string") {
      return Promise.reject(
        new TypeError("ShadowRealm.prototype.importValue: specifier and bindingName must be strings"),
      );
    }
    return Promise.reject(
      new TypeError("ShadowRealm.prototype.importValue: host module resolver is not configured"),
    );
  }

  /** Disposes the underlying V8-wasm `GuestRealm` and releases all handles. */
  dispose(): void {
    this.#realm.dispose();
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}
