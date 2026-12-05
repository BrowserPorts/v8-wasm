/**
 * `@browser-ports/v8-wasm/ses` — Hardened JavaScript (SES) `Compartment`,
 * `lockdown`, and `harden` backed by real V8-wasm realms.
 *
 * Because each {@link Compartment} executes in its own V8 `Context` with completely
 * disjoint built-in intrinsics, cross-compartment primordial poisoning is structurally
 * impossible without mutating host prototypes.
 *
 * @module
 */

import { createGuestRealm, type GuestRealm, type GuestRealmOptions } from "../realm.js";

/**
 * SES `lockdown()` configuration options accepted for API compatibility.
 */
export interface LockdownOptions {
  /** Controls stack/error exposure taming mode. */
  errorTaming?: "safe" | "unsafe" | "unsafe-debug";
  /** Controls uncaught error trapping behavior. */
  errorTrapping?: "platform" | "exit" | "abort" | "report" | "none";
  /** Controls legacy `RegExp` static property taming. */
  regExpTaming?: "safe" | "unsafe";
  /** Controls locale-dependent method taming. */
  localeTaming?: "safe" | "unsafe";
  /** Controls `console` taming mode. */
  consoleTaming?: "safe" | "unsafe";
  /** Controls override-mistake mitigation strictness. */
  overrideTaming?: "moderate" | "min" | "severe";
  /** Controls stack trace verbosity. */
  stackFiltering?: "concise" | "verbose";
  /** Controls Node.js `domain` taming mode. */
  domainTaming?: "safe" | "unsafe";
  /** Controls direct/indirect `eval` taming mode. */
  evalTaming?: "safe-eval" | "unsafe-eval" | "no-eval";
}

/**
 * SES `lockdown()` compatibility entrypoint.
 *
 * Intentional no-op: each {@link Compartment} owns a separate V8-wasm `Context`
 * with disjoint intrinsics, so cross-compartment primordial poisoning is structurally
 * impossible.
 *
 * @param _options - Optional SES lockdown options accepted for drop-in compatibility.
 */
export function lockdown(_options?: LockdownOptions): void {}

/**
 * Transitively freezes `value`, its prototype chain, and all reachable own property
 * values and accessor functions (`Object.freeze` graph traversal with cycle handling).
 *
 * Mirrors Hardened JavaScript `harden(value)`.
 *
 * @typeParam T - Type of the value to harden.
 * @param value - Object, function, or primitive to transitively freeze.
 * @returns The same `value` reference after transitive freezing.
 */
export function harden<T>(value: T): T {
  const seen = new WeakSet<object>();
  const freezeNode = (node: unknown): void => {
    if (node === null) return;
    const t = typeof node;
    if (t !== "object" && t !== "function") return;
    const obj = node as object;
    if (seen.has(obj)) return;
    seen.add(obj);
    Object.freeze(obj);
    const proto = Reflect.getPrototypeOf(obj);
    if (proto) freezeNode(proto);
    for (const key of Reflect.ownKeys(obj)) {
      const desc = Object.getOwnPropertyDescriptor(obj, key);
      if (!desc) continue;
      if ("value" in desc) {
        freezeNode(desc.value);
      } else {
        if (desc.get) freezeNode(desc.get);
        if (desc.set) freezeNode(desc.set);
      }
    }
  };
  freezeNode(value);
  return value;
}

/**
 * Configuration options for constructing a Hardened JS {@link Compartment}.
 */
export interface CompartmentOptions extends GuestRealmOptions {
  /** Human-readable diagnostic name for the compartment (defaults to `"<unknown>"`). */
  name?: string;
  /** Ordered pipeline of source transformation functions applied before evaluation. */
  transforms?: readonly ((source: string) => string)[];
}

/**
 * Hardened JavaScript `Compartment` backed by a real V8-wasm {@link GuestRealm}.
 *
 * Each compartment receives its own V8 `Context` with isolated global state and
 * explicitly granted `endowments`.
 *
 * @example
 * ```ts
 * import { Compartment, harden, lockdown } from '@browser-ports/v8-wasm/ses';
 *
 * lockdown();
 * const api = harden({ version: 1, double: (n: number) => n * 2 });
 * using box = new Compartment({ api }, {}, { name: 'plugin-a' });
 * console.log(box.evaluate('api.double(21)')); // 42
 * ```
 */
export class Compartment {
  readonly #realm: GuestRealm;
  readonly #name: string;

  /**
   * Creates a new `Compartment` with explicit global endowments and optional source transforms.
   *
   * @param endowments - Key-value map of globals injected into the compartment's `globalThis`.
   * @param _modules - Reserved module map parameter for SES signature compatibility.
   * @param options - Compartment name, source transforms, and underlying {@link GuestRealmOptions}.
   */
  constructor(
    endowments: Record<string, unknown> = {},
    _modules: Record<string, unknown> = {},
    options: CompartmentOptions = {},
  ) {
    this.#name = options.name ?? "<unknown>";
    const transforms = options.transforms ?? [];
    this.#realm = createGuestRealm({
      isolate: options.isolate,
      compileHook:
        transforms.length > 0
          ? (src) => transforms.reduce((acc, fn) => fn(acc), src)
          : options.compileHook,
    });
    for (const [k, v] of Object.entries(endowments)) {
      this.#realm.defineGlobal(k, v);
    }
  }

  /** Diagnostic name assigned to this compartment. */
  get name(): string {
    return this.#name;
  }

  /** Live `Proxy` view of the compartment's isolated `globalThis` object. */
  get globalThis(): Record<PropertyKey, unknown> {
    return this.#realm.evalInRealm("globalThis") as Record<PropertyKey, unknown>;
  }

  /**
   * Evaluates JavaScript `source` inside this compartment and marshals the result back.
   *
   * @param source - JavaScript source string to evaluate.
   * @returns Marshaled completion value.
   * @throws `TypeError` if `source` is not a string.
   */
  evaluate(source: string): unknown {
    if (typeof source !== "string") {
      throw new TypeError("Compartment.prototype.evaluate: source must be a string");
    }
    return this.#realm.evalInRealm(source);
  }

  /** Disposes the underlying V8-wasm `GuestRealm`. */
  dispose(): void {
    this.#realm.dispose();
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}
