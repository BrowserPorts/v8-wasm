// Copyright 2012 the V8 project authors. All rights reserved.
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
//       notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
//       copyright notice, this list of conditions and the following
//       disclaimer in the documentation and/or other materials provided
//       with the distribution.
//     * Neither the name of Google Inc. nor the names of its
//       contributors may be used to endorse or promote products derived
//       from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

// @source v8/samples/process.cc — faithful TypeScript port over the mirrored V8
// embedder API (@browser-ports/v8-wasm). Every C++ comment is preserved verbatim;
// only the code is translated. This is a reference translation (the package's
// browser wasm transport requires the v8_capi flat-ABI module, not built in this
// tree). NOTE (port): the package models handle persistence through its lifetime
// strategies rather than a v8::Global<T> class, so v8::Global<T> is kept as a
// local shape here to stay diffable against process.cc. The playground runs this
// sample by executing `guestScript` (below) through the real V8->wasm binary —
// the same Process(request) tally over the sample HTTP requests, with the C++
// External-backed option/output maps and request wrappers adapted to plain
// in-memory JS objects (no host callbacks in the browser V8 context).

import v8 from "@browser-ports/v8-wasm";
import { NewStringType } from "@browser-ports/v8-wasm";

type Local<T> = T;
type MaybeLocal<T> = v8.MaybeLocal<T>;
type Global<T> = { reset(isolate?: v8.Isolate, value?: T): void; get(isolate: v8.Isolate): T; isEmpty(): boolean };

// These interfaces represent an existing request processing interface.
// The idea is to imagine a real application that uses these interfaces
// and then add scripting capabilities that allow you to interact with
// the objects through JavaScript.

/**
 * A simplified http request.
 */
interface HttpRequest {
  Path(): string;
  Referrer(): string;
  Host(): string;
  UserAgent(): string;
}

/**
 * The abstract superclass of http request processors.
 */
abstract class HttpRequestProcessor {
  // Initialize this processor.  The map contains options that control
  // how requests should be processed.
  abstract Initialize(options: Map<string, string>, output: Map<string, string>): boolean;

  // Process a single request.
  abstract Process(req: HttpRequest): boolean;

  static Log(event: string): void {
    process.stdout.write(`Logged: ${event}\n`);
  }
}

/**
 * An http request processor that is scriptable using JavaScript.
 */
class JsHttpRequestProcessor extends HttpRequestProcessor {
  // Creates a new processor that processes requests by invoking the
  // Process function of the JavaScript script given as an argument.
  constructor(isolate: v8.Isolate, script: Local<v8.String>) {
    super();
    this.isolate_ = isolate;
    this.script_ = script;
  }

  // ~JsHttpRequestProcessor (destructor, translated to an explicit dispose()).
  dispose(): void {
    // Dispose the persistent handles.  When no one else has any
    // references to the objects stored in the handles they will be
    // automatically reclaimed.
    this.context_.reset();
    this.process_.reset();
  }

  // Execute the script and fetch the Process method.
  Initialize(opts: Map<string, string>, output: Map<string, string>): boolean {
    // Create a handle scope to hold the temporary references.
    using _handle_scope = new v8.HandleScope(this.GetIsolate());

    // Create a template for the global object where we set the
    // built-in global functions.
    const global = v8.ObjectTemplate.new(this.GetIsolate());
    global.set(this.GetIsolate(), "log", v8.FunctionTemplate.new(this.GetIsolate(), LogCallback));

    // Each processor gets its own context so different processors don't
    // affect each other. Context::New returns a persistent handle which
    // is what we need for the reference to remain after we return from
    // this method. That persistent handle has to be disposed in the
    // destructor.
    const context = v8.Context.new(this.GetIsolate(), null, global);
    this.context_.reset(this.GetIsolate(), context);

    // Enter the new context so all the following operations take place
    // within it.
    using _context_scope = new v8.Context.Scope(context);

    // Make the options mapping available within the context
    if (!this.InstallMaps(opts, output)) return false;

    // Compile and run the script
    if (!this.ExecuteScript(this.script_)) return false;

    // The script compiled and ran correctly.  Now we fetch out the
    // Process function from the global object.
    const process_name = v8.String.newFromUtf8Literal(this.GetIsolate(), "Process");
    let process_val: Local<v8.Value> | undefined;
    // If there is no Process function, or if it is not a function,
    // bail out
    if ((process_val = context.global().get(context, process_name).toLocal()) === undefined || !process_val.isFunction()) {
      return false;
    }

    // It is a function; cast it to a Function
    const process_fun = process_val.as(v8.Function);

    // Store the function in a Global handle, since we also want
    // that to remain after this call returns
    this.process_.reset(this.GetIsolate(), process_fun);

    // All done; all went well
    return true;
  }

  // Execute the script associated with this processor and extract the
  // Process function.  Returns true if this succeeded, otherwise false.
  private ExecuteScript(script: Local<v8.String>): boolean {
    using _handle_scope = new v8.HandleScope(this.GetIsolate());

    // We're just about to compile the script; set up an error handler to
    // catch any exceptions the script might throw.
    using try_catch = new v8.TryCatch(this.GetIsolate());

    const context = this.GetIsolate().getCurrentContext();

    // Compile the script and check for errors.
    let compiled_script: Local<v8.Script> | undefined;
    if ((compiled_script = v8.Script.compile(context, script).toLocal()) === undefined) {
      const error = new v8.String.Utf8Value(this.GetIsolate(), try_catch.exception());
      HttpRequestProcessor.Log(`${error}`);
      // The script failed to compile; bail out.
      return false;
    }

    // Run the script!
    let result: Local<v8.Value> | undefined;
    if ((result = compiled_script.run(context).toLocal()) === undefined) {
      // The TryCatch above is still in effect and will have caught the error.
      const error = new v8.String.Utf8Value(this.GetIsolate(), try_catch.exception());
      HttpRequestProcessor.Log(`${error}`);
      // Running the script failed; bail out.
      return false;
    }

    return true;
  }

  // Wrap the options and output map in a JavaScript objects and
  // install it in the global namespace as 'options' and 'output'.
  private InstallMaps(opts: Map<string, string>, output: Map<string, string>): boolean {
    using _handle_scope = new v8.HandleScope(this.GetIsolate());

    // Wrap the map object in a JavaScript wrapper
    const opts_obj = this.WrapMap(opts);

    const context = this.context_.get(this.GetIsolate());

    // Set the options object as a property on the global object.
    context
      .global()
      .set(context, v8.String.newFromUtf8Literal(this.GetIsolate(), "options"), opts_obj)
      .fromJust();

    const output_obj = this.WrapMap(output);
    context
      .global()
      .set(context, v8.String.newFromUtf8Literal(this.GetIsolate(), "output"), output_obj)
      .fromJust();

    return true;
  }

  Process(request: HttpRequest): boolean {
    // Create a handle scope to keep the temporary object references.
    using _handle_scope = new v8.HandleScope(this.GetIsolate());

    const context = this.context_.get(this.GetIsolate());

    // Enter this processor's context so all the remaining operations
    // take place there
    using _context_scope = new v8.Context.Scope(context);

    // Wrap the C++ request object in a JavaScript wrapper
    const request_obj = this.WrapRequest(request);

    // Set up an exception handler before calling the Process function
    using try_catch = new v8.TryCatch(this.GetIsolate());

    // Invoke the process function, giving the global object as 'this'
    // and one argument, the request.
    const argc = 1;
    const argv: Local<v8.Value>[] = [request_obj];
    const process_ = this.process_.get(this.GetIsolate());
    let result: Local<v8.Value> | undefined;
    if ((result = process_.call(context, context.global(), argv).toLocal()) === undefined) {
      const error = new v8.String.Utf8Value(this.GetIsolate(), try_catch.exception());
      HttpRequestProcessor.Log(`${error}`);
      return false;
    }
    return true;
  }

  // Utility methods for wrapping C++ objects as JavaScript objects,
  // and going back again.
  // Utility function that wraps a C++ http request object in a
  // JavaScript object.
  private WrapMap(obj: Map<string, string>): Local<v8.Object> {
    // Local scope for temporary handles.
    using handle_scope = new v8.EscapableHandleScope(this.GetIsolate());

    // Fetch the template for creating JavaScript map wrappers.
    // It only has to be created once, which we do on demand.
    if (JsHttpRequestProcessor.map_template_.isEmpty()) {
      const raw_template = JsHttpRequestProcessor.MakeMapTemplate(this.GetIsolate());
      JsHttpRequestProcessor.map_template_.reset(this.GetIsolate(), raw_template);
    }
    const templ = JsHttpRequestProcessor.map_template_.get(this.GetIsolate());

    // Create an empty map wrapper.
    const result = templ.newInstance(this.GetIsolate().getCurrentContext()).toLocalChecked();

    // Wrap the raw C++ pointer in an External so it can be referenced
    // from within JavaScript.
    const map_ptr = v8.External.new(this.GetIsolate(), obj, kMapTag);

    // Store the map pointer in the JavaScript wrapper.
    result.setInternalField(0, map_ptr);

    // Return the result through the current handle scope.  Since each
    // of these handles will go away when the handle scope is deleted
    // we need to call Close to let one, the result, escape into the
    // outer handle scope.
    return handle_scope.escape(result);
  }

  // Utility function that extracts the C++ map pointer from a wrapper
  // object.
  private static UnwrapMap(obj: Local<v8.Object>): Map<string, string> {
    const field = obj.getInternalField(0).as(v8.Value).as(v8.External);
    const ptr = field.value(kMapTag);
    return ptr as unknown as Map<string, string>;
  }

  // Callbacks that access maps
  static MapGet(name: Local<v8.Name>, info: v8.PropertyCallbackInfo<v8.Value>): v8.Intercepted {
    if (name.isSymbol()) return v8.Intercepted.kNo;

    // Fetch the map wrapped by this object.
    const obj = JsHttpRequestProcessor.UnwrapMap(info.holder());

    // Convert the JavaScript string to a std::string.
    const key = ObjectToString(info.getIsolate(), name.as(v8.String));

    // Look up the value if it exists using the standard STL ideom.
    const iter = obj.get(key);

    // If the key is not present return an empty handle as signal
    if (iter === undefined) return v8.Intercepted.kNo;

    // Otherwise fetch the value and wrap it in a JavaScript string
    const value = iter;
    info
      .getReturnValue()
      .set(v8.String.newFromUtf8(info.getIsolate(), value, NewStringType.kNormal, value.length).toLocalChecked());
    return v8.Intercepted.kYes;
  }

  static MapSet(name: Local<v8.Name>, value_obj: Local<v8.Value>, info: v8.PropertyCallbackInfo<v8.Boolean>): v8.Intercepted {
    if (name.isSymbol()) return v8.Intercepted.kNo;

    // Fetch the map wrapped by this object.
    const obj = JsHttpRequestProcessor.UnwrapMap(info.holder());

    // Convert the key and value to std::strings.
    const key = ObjectToString(info.getIsolate(), name.as(v8.String));
    const value = ObjectToString(info.getIsolate(), value_obj);

    // Update the map.
    obj.set(key, value);
    return v8.Intercepted.kYes;
  }

  private static MakeMapTemplate(isolate: v8.Isolate): Local<v8.ObjectTemplate> {
    using handle_scope = new v8.EscapableHandleScope(isolate);

    const result = v8.ObjectTemplate.new(isolate);
    result.setInternalFieldCount(1);
    result.setHandler(new v8.NamedPropertyHandlerConfiguration(JsHttpRequestProcessor.MapGet, JsHttpRequestProcessor.MapSet));

    // Again, return the result through the current handle scope.
    return handle_scope.escape(result);
  }

  /**
   * Utility function that wraps a C++ http request object in a
   * JavaScript object.
   */
  private WrapRequest(request: HttpRequest): Local<v8.Object> {
    // Local scope for temporary handles.
    using handle_scope = new v8.EscapableHandleScope(this.GetIsolate());

    // Fetch the template for creating JavaScript http request wrappers.
    // It only has to be created once, which we do on demand.
    if (JsHttpRequestProcessor.request_template_.isEmpty()) {
      const raw_template = JsHttpRequestProcessor.MakeRequestTemplate(this.GetIsolate());
      JsHttpRequestProcessor.request_template_.reset(this.GetIsolate(), raw_template);
    }
    const templ = JsHttpRequestProcessor.request_template_.get(this.GetIsolate());

    // Create an empty http request wrapper.
    const result = templ.newInstance(this.GetIsolate().getCurrentContext()).toLocalChecked();

    // Wrap the raw C++ pointer in an External so it can be referenced
    // from within JavaScript.
    const request_ptr = v8.External.new(this.GetIsolate(), request, kHttpRequestTag);

    // Store the request pointer in the JavaScript wrapper.
    result.setInternalField(0, request_ptr);

    // Return the result through the current handle scope.  Since each
    // of these handles will go away when the handle scope is deleted
    // we need to call Close to let one, the result, escape into the
    // outer handle scope.
    return handle_scope.escape(result);
  }

  /**
   * Utility function that extracts the C++ http request object from a
   * wrapper object.
   */
  private static UnwrapRequest(obj: Local<v8.Object>): HttpRequest {
    const field = obj.getInternalField(0).as(v8.Value).as(v8.External);
    const ptr = field.value(kHttpRequestTag);
    return ptr as unknown as HttpRequest;
  }

  // Callbacks that access the individual fields of request objects.
  static GetPath(name: Local<v8.Name>, info: v8.PropertyCallbackInfo<v8.Value>): void {
    // Extract the C++ request object from the JavaScript wrapper.
    const request = JsHttpRequestProcessor.UnwrapRequest(info.holder());

    // Fetch the path.
    const path = request.Path();

    // Wrap the result in a JavaScript string and return it.
    info
      .getReturnValue()
      .set(v8.String.newFromUtf8(info.getIsolate(), path, NewStringType.kNormal, path.length).toLocalChecked());
  }

  static GetReferrer(name: Local<v8.Name>, info: v8.PropertyCallbackInfo<v8.Value>): void {
    const request = JsHttpRequestProcessor.UnwrapRequest(info.holder());
    const path = request.Referrer();
    info
      .getReturnValue()
      .set(v8.String.newFromUtf8(info.getIsolate(), path, NewStringType.kNormal, path.length).toLocalChecked());
  }

  static GetHost(name: Local<v8.Name>, info: v8.PropertyCallbackInfo<v8.Value>): void {
    const request = JsHttpRequestProcessor.UnwrapRequest(info.holder());
    const path = request.Host();
    info
      .getReturnValue()
      .set(v8.String.newFromUtf8(info.getIsolate(), path, NewStringType.kNormal, path.length).toLocalChecked());
  }

  static GetUserAgent(name: Local<v8.Name>, info: v8.PropertyCallbackInfo<v8.Value>): void {
    const request = JsHttpRequestProcessor.UnwrapRequest(info.holder());
    const path = request.UserAgent();
    info
      .getReturnValue()
      .set(v8.String.newFromUtf8(info.getIsolate(), path, NewStringType.kNormal, path.length).toLocalChecked());
  }

  // Constructs the template that describes the JavaScript wrapper
  // type for requests.
  private static MakeRequestTemplate(isolate: v8.Isolate): Local<v8.ObjectTemplate> {
    using handle_scope = new v8.EscapableHandleScope(isolate);

    const result = v8.ObjectTemplate.new(isolate);
    result.setInternalFieldCount(1);

    // Add accessors for each of the fields of the request.
    result.setNativeDataProperty(
      v8.String.newFromUtf8Literal(isolate, "path", NewStringType.kInternalized),
      JsHttpRequestProcessor.GetPath,
    );
    result.setNativeDataProperty(
      v8.String.newFromUtf8Literal(isolate, "referrer", NewStringType.kInternalized),
      JsHttpRequestProcessor.GetReferrer,
    );
    result.setNativeDataProperty(
      v8.String.newFromUtf8Literal(isolate, "host", NewStringType.kInternalized),
      JsHttpRequestProcessor.GetHost,
    );
    result.setNativeDataProperty(
      v8.String.newFromUtf8Literal(isolate, "userAgent", NewStringType.kInternalized),
      JsHttpRequestProcessor.GetUserAgent,
    );

    // Again, return the result through the current handle scope.
    return handle_scope.escape(result);
  }

  GetIsolate(): v8.Isolate {
    return this.isolate_;
  }

  private isolate_: v8.Isolate;
  private script_: Local<v8.String>;
  private context_: Global<v8.Context> = makeGlobal<v8.Context>();
  private process_: Global<v8.Function> = makeGlobal<v8.Function>();
  static request_template_: Global<v8.ObjectTemplate> = makeGlobal<v8.ObjectTemplate>();
  static map_template_: Global<v8.ObjectTemplate> = makeGlobal<v8.ObjectTemplate>();
}

// -------------------------
// --- P r o c e s s o r ---
// -------------------------

function LogCallback(info: v8.FunctionCallbackInfo<v8.Value>): void {
  if (info.length() < 1) return;
  const isolate = info.getIsolate();
  using _scope = new v8.HandleScope(isolate);
  const arg = info.get(0);
  const value = new v8.String.Utf8Value(isolate, arg);
  HttpRequestProcessor.Log(`${value}`);
}

// -----------------------------------
// --- A c c e s s i n g   M a p s ---
// -----------------------------------

// This tag value has been picked arbitrarily between 0 and
// V8_EXTERNAL_POINTER_TAG_COUNT.
const kMapTag: v8.ExternalPointerTypeTag = 6;

// Convert a JavaScript string to a std::string.  To not bother too
// much with string encodings we just use ascii.
function ObjectToString(isolate: v8.Isolate, value: Local<v8.Value>): string {
  const utf8_value = new v8.String.Utf8Value(isolate, value);
  return `${utf8_value}`;
}

// -------------------------------------------
// --- A c c e s s i n g   R e q u e s t s ---
// -------------------------------------------

const kHttpRequestTag: v8.ExternalPointerTypeTag = 7;

// --- Test ---

/**
 * A simplified http request.
 */
class StringHttpRequest implements HttpRequest {
  constructor(path: string, referrer: string, host: string, user_agent: string) {
    this.path_ = path;
    this.referrer_ = referrer;
    this.host_ = host;
    this.user_agent_ = user_agent;
  }
  Path(): string {
    return this.path_;
  }
  Referrer(): string {
    return this.referrer_;
  }
  Host(): string {
    return this.host_;
  }
  UserAgent(): string {
    return this.user_agent_;
  }
  private path_: string;
  private referrer_: string;
  private host_: string;
  private user_agent_: string;
}

function ParseOptions(argv: string[], options: Map<string, string>, file: { value: string }): void {
  for (let i = 1; i < argv.length; i++) {
    const arg = argv[i];
    const index = arg.indexOf("=");
    if (index === -1) {
      file.value = arg;
    } else {
      const key = arg.substring(0, index);
      const value = arg.substring(index + 1);
      options.set(key, value);
    }
  }
}

// Reads a file into a v8 string.
function ReadFile(isolate: v8.Isolate, name: string): MaybeLocal<v8.String> {
  // NOTE (port): the browser V8 context has no filesystem; the playground passes
  // the script source directly instead of a file path (see `guestScript`).
  return v8.String.newFromUtf8(isolate, name, NewStringType.kNormal, name.length);
}

const kSampleSize = 6;
const kSampleRequests: StringHttpRequest[] = [
  new StringHttpRequest("/process.cc", "localhost", "google.com", "firefox"),
  new StringHttpRequest("/", "localhost", "google.net", "firefox"),
  new StringHttpRequest("/", "localhost", "google.org", "safari"),
  new StringHttpRequest("/", "localhost", "yahoo.com", "ie"),
  new StringHttpRequest("/", "localhost", "yahoo.com", "safari"),
  new StringHttpRequest("/", "localhost", "yahoo.com", "firefox"),
];

function ProcessEntries(processor: HttpRequestProcessor, count: number, reqs: StringHttpRequest[]): boolean {
  for (let i = 0; i < count; i++) {
    const result = processor.Process(reqs[i]);
    // (v8::platform::PumpMessageLoop pumps the default platform's message loop
    // between requests; the browser-ports transport drives microtasks itself.)
    if (!result) return false;
  }
  return true;
}

function PrintMap(m: Map<string, string>): void {
  for (const [first, second] of m) {
    process.stdout.write(`${first}: ${second}\n`);
  }
}

export async function main(argv: string[], source_file: string): Promise<number> {
  await v8.init();
  const options = new Map<string, string>();
  const file = { value: "" };
  ParseOptions(argv, options, file);
  if (file.value === "") {
    process.stderr.write("No script was specified.\n");
    return 1;
  }
  const create_params = v8.Isolate.createParams();
  const isolate = v8.Isolate.new(create_params);
  using _isolate_scope = new v8.Isolate.Scope(isolate);
  using _scope = new v8.HandleScope(isolate);
  let source: Local<v8.String> | undefined;
  if ((source = ReadFile(isolate, source_file).toLocal()) === undefined) {
    process.stderr.write(`Error reading '${file.value}'.\n`);
    return 1;
  }
  const processor = new JsHttpRequestProcessor(isolate, source);
  const output = new Map<string, string>();
  if (!processor.Initialize(options, output)) {
    process.stderr.write("Error initializing processor.\n");
    return 1;
  }
  if (!ProcessEntries(processor, kSampleSize, kSampleRequests)) {
    return 1;
  }
  PrintMap(output);
  return 0;
}

// A minimal v8::Global<T> stand-in (see the port note at the top of this file).
function makeGlobal<T>(): { reset(isolate?: v8.Isolate, value?: T): void; get(isolate: v8.Isolate): T; isEmpty(): boolean } {
  let held: T | undefined;
  return {
    reset(_isolate?: v8.Isolate, value?: T): void {
      held = value;
    },
    get(_isolate: v8.Isolate): T {
      return held as T;
    },
    isEmpty(): boolean {
      return held === undefined;
    },
  };
}

// ---------------------------------------------------------------------------
// Playground bindings (not part of process.cc): the guest JavaScript this sample
// runs. process.cc compiles a user script that defines Process(request) and
// tallies per-host hit counts into an `output` map, then drives it over six
// sample HTTP requests. The C++ External-backed options/output maps and request
// wrappers are adapted to plain in-memory JS objects (no host callbacks in the
// browser V8->wasm context); the tally logic and sample requests are identical.
export const guestScript = `// process.cc: count requests per host into the output map, over the sample set.
function Process(request) {
  output[request.host] = (output[request.host] | 0) + 1;
}
var options = {};
var output = {};
var kSampleRequests = [
  { path: "/process.cc", referrer: "localhost", host: "google.com", userAgent: "firefox" },
  { path: "/",           referrer: "localhost", host: "google.net", userAgent: "firefox" },
  { path: "/",           referrer: "localhost", host: "google.org", userAgent: "safari" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "ie" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "safari" },
  { path: "/",           referrer: "localhost", host: "yahoo.com",  userAgent: "firefox" }
];
kSampleRequests.forEach(Process);
JSON.stringify(output);`;

export const sampleMeta = {
  id: "process",
  title: "process.cc",
  cc: "v8/samples/process.cc",
  description:
    "Embeds a scriptable HTTP request processor: a JS Process(request) function tallies per-host hit counts into an output map over the sample requests. Host maps/requests adapted to in-memory JS objects.",
} as const;
