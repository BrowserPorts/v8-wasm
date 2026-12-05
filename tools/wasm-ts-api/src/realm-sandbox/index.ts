/**
 * `@browser-ports/v8-wasm/realm-sandbox` — Page-level script execution sandbox
 * backed by a shared V8-wasm {@link GuestRealm}.
 *
 * Intercepts neutralized guest `<script>` elements (both existing and dynamically
 * added via `MutationObserver`) and optionally routes `globalThis.eval` into the
 * isolated V8-wasm realm.
 *
 * @module
 */

import { createGuestRealm, type GuestRealm, type GuestRealmOptions, type ScriptOpts } from "../realm.js";

/**
 * Configuration options for {@link RealmSandbox} and {@link sandboxDocument}.
 */
export interface RealmSandboxOptions extends GuestRealmOptions {
  /** Initial globals/endowments to inject into the shared guest realm. */
  globals?: Record<string, unknown>;
  /** Sweep and execute existing neutralized guest `<script>` tags on install (default `true`). */
  runExisting?: boolean;
  /** Intercept `globalThis.eval` while installed and route string arguments to the guest realm (default `true`). */
  interceptEval?: boolean;
}

/**
 * Custom MIME type identifying neutralized `<script>` elements executed by {@link RealmSandbox}.
 */
export const GUEST_SCRIPT_TYPE: string = "application/x-ferrochrome-v8-guest";

/**
 * Document-level script execution sandbox backed by a single {@link GuestRealm}.
 *
 * When installed via {@link install} (or {@link sandboxDocument}), sweeps existing
 * `<script>` tags with `type === GUEST_SCRIPT_TYPE`, watches for newly appended
 * guest `<script>` tags with a `MutationObserver`, and optionally intercepts
 * `globalThis.eval`.
 */
export class RealmSandbox {
  /** Underlying isolated V8-wasm {@link GuestRealm}. */
  readonly realm: GuestRealm;
  private observer: MutationObserver | null = null;
  private origEval: typeof globalThis.eval | null = null;
  private installed = false;

  /**
   * Constructs a `RealmSandbox` and injects any configured `options.globals`.
   *
   * @param options - Sandbox globals, interception flags, and {@link GuestRealmOptions}.
   */
  constructor(private readonly options: RealmSandboxOptions = {}) {
    this.realm = createGuestRealm(options);
    if (options.globals) {
      for (const [k, v] of Object.entries(options.globals)) {
        this.realm.defineGlobal(k, v);
      }
    }
  }

  /**
   * Executes a JavaScript script string directly inside the sandbox's {@link GuestRealm}.
   *
   * @param source - JavaScript source text to run.
   * @param opts - Optional script URL and compilation type.
   */
  runScript(source: string, opts?: ScriptOpts): unknown {
    return this.realm.runScript(source, opts);
  }

  /**
   * Activates `eval` interception (unless `options.interceptEval === false`),
   * sweeps existing guest `<script>` tags (unless `options.runExisting === false`),
   * and attaches a `MutationObserver` to `doc` (or global `document`).
   *
   * Idempotent if already installed.
   *
   * @param doc - Target DOM `Document` to observe (defaults to `globalThis.document`).
   */
  install(doc?: Document): void {
    if (this.installed) return;
    this.installed = true;

    const targetDoc = doc ?? (typeof document !== "undefined" ? document : undefined);
    if (this.options.interceptEval !== false && typeof globalThis.eval === "function") {
      this.origEval = globalThis.eval;
      const realm = this.realm;
      (globalThis as any).eval = (src: unknown) =>
        typeof src === "string" ? realm.evalInRealm(src) : src;
    }

    if (!targetDoc) return;

    const runScriptElement = (el: HTMLScriptElement) => {
      if (el.type !== GUEST_SCRIPT_TYPE) return;
      const code = el.textContent ?? "";
      if (code.trim().length > 0) {
        this.realm.runScript(code, { url: el.getAttribute("data-src") ?? undefined });
      }
    };

    if (this.options.runExisting !== false) {
      for (const el of Array.from(targetDoc.querySelectorAll(`script[type="${GUEST_SCRIPT_TYPE}"]`))) {
        runScriptElement(el as HTMLScriptElement);
      }
    }

    if (typeof MutationObserver !== "undefined" && targetDoc.documentElement) {
      this.observer = new MutationObserver((records) => {
        for (const rec of records) {
          for (const node of Array.from(rec.addedNodes)) {
            if (node.nodeType === 1 && (node as Element).tagName === "SCRIPT") {
              runScriptElement(node as HTMLScriptElement);
            }
          }
        }
      });
      this.observer.observe(targetDoc.documentElement, { childList: true, subtree: true });
    }
  }

  /** Disconnects the `MutationObserver` and restores the original `globalThis.eval`. */
  uninstall(): void {
    if (!this.installed) return;
    this.installed = false;
    this.observer?.disconnect();
    this.observer = null;
    if (this.origEval) {
      (globalThis as any).eval = this.origEval;
      this.origEval = null;
    }
  }

  /** Uninstalls DOM/eval hooks and disposes the underlying {@link GuestRealm}. */
  dispose(): void {
    this.uninstall();
    this.realm.dispose();
  }

  /** Disposable protocol hook for `using` declarations. */
  [Symbol.dispose](): void {
    this.dispose();
  }
}

/**
 * Convenience helper that constructs a {@link RealmSandbox} and immediately installs
 * it on `doc` (or global `document`).
 *
 * @param options - Sandbox configuration options.
 * @param doc - Optional target DOM `Document`.
 * @returns The installed {@link RealmSandbox} instance.
 */
export function sandboxDocument(options?: RealmSandboxOptions, doc?: Document): RealmSandbox {
  const sb = new RealmSandbox(options);
  sb.install(doc);
  return sb;
}
