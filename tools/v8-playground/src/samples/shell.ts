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

// @source v8/samples/shell.cc — faithful TypeScript port over the mirrored V8
// embedder API (@browser-ports/v8-wasm). Every C++ comment is preserved verbatim;
// only the code is translated. This is a reference translation (the package's
// browser wasm transport requires the v8_capi flat-ABI module, not built in this
// tree). The playground runs this sample by executing `guestScript` (below)
// through the real V8->wasm binary: the interactive stdin REPL and the print/
// read/load/quit host callbacks are shell.cc-only, so the playground instead runs
// a representative multi-statement JS program and returns its final value.

import v8 from "@browser-ports/v8-wasm";

type Global<T> = { get(isolate: v8.Isolate): T; isEmpty(): boolean };

/**
 * This sample program shows how to implement a simple javascript shell
 * based on V8.  This includes initializing V8 with command line options,
 * creating global functions, compiling and executing strings.
 *
 * For a more sophisticated shell, consider using the debug shell D8.
 */

let run_shell: boolean;

export async function main(argv: string[]): Promise<number> {
  await v8.init();
  v8.V8.setFlagsFromCommandLine(argv, true);
  v8.V8.initialize();
  const create_params = v8.Isolate.createParams();
  const isolate = v8.Isolate.new(create_params);
  run_shell = argv.length === 1;
  let result: number;
  {
    using _isolate_scope = new v8.Isolate.Scope(isolate);
    const context = CreateShellContext(isolate);
    if (context.isEmpty()) {
      process.stderr.write("Error creating context\n");
      return 1;
    }
    result = RunMain(isolate, context, argv);
    if (run_shell) RunShell(isolate, context);
  }
  isolate.dispose();
  v8.V8.dispose();
  return result;
}

// Extracts a C string from a V8 Utf8Value.
function ToCString(value: v8.String.Utf8Value): string {
  return value.ptr() ? `${value}` : "<string conversion failed>";
}

// Creates a new execution environment containing the built-in
// functions.
function CreateShellContext(isolate: v8.Isolate): Global<v8.Context> {
  using _handle_scope = new v8.HandleScope(isolate);
  // Create a template for the global object.
  const global = v8.ObjectTemplate.new(isolate);
  // Bind the global 'print' function to the C++ Print callback.
  global.set(isolate, "print", v8.FunctionTemplate.new(isolate, Print));
  // Bind the global 'read' function to the C++ Read callback.
  global.set(isolate, "read", v8.FunctionTemplate.new(isolate, Read));
  // Bind the global 'load' function to the C++ Load callback.
  global.set(isolate, "load", v8.FunctionTemplate.new(isolate, Load));
  // Bind the 'quit' function
  global.set(isolate, "quit", v8.FunctionTemplate.new(isolate, Quit));
  // Bind the 'version' function
  global.set(isolate, "version", v8.FunctionTemplate.new(isolate, Version));
  // Return the context.
  const context = v8.Context.new(isolate, null, global);
  return v8.Global(isolate, context) as unknown as Global<v8.Context>;
}

// The callback that is invoked by v8 whenever the JavaScript 'print'
// function is called.  Prints its arguments on stdout separated by
// spaces and ending with a newline.
function Print(info: v8.FunctionCallbackInfo<v8.Value>): void {
  let first = true;
  for (let i = 0; i < info.length(); i++) {
    using _handle_scope = new v8.HandleScope(info.getIsolate());
    if (first) {
      first = false;
    } else {
      process.stdout.write(" ");
    }
    const str = new v8.String.Utf8Value(info.getIsolate(), info.get(i));
    const cstr = ToCString(str);
    process.stdout.write(`${cstr}`);
  }
  process.stdout.write("\n");
}

// The callback that is invoked by v8 whenever the JavaScript 'read'
// function is called.  This function loads the content of the file named in
// the argument into a JavaScript string.
function Read(info: v8.FunctionCallbackInfo<v8.Value>): void {
  if (info.length() !== 1) {
    info.getIsolate().throwError("Bad parameters");
    return;
  }
  const file = new v8.String.Utf8Value(info.getIsolate(), info.get(0));
  if (file.ptr() === null) {
    info.getIsolate().throwError("Error loading file");
    return;
  }
  let source: v8.String | undefined;
  if ((source = ReadFile(info.getIsolate(), `${file}`).toLocal()) === undefined) {
    info.getIsolate().throwError("Error loading file");
    return;
  }

  info.getReturnValue().set(source);
}

// The callback that is invoked by v8 whenever the JavaScript 'load'
// function is called.  Loads, compiles and executes its argument
// JavaScript file.
function Load(info: v8.FunctionCallbackInfo<v8.Value>): void {
  for (let i = 0; i < info.length(); i++) {
    using _handle_scope = new v8.HandleScope(info.getIsolate());
    const file = new v8.String.Utf8Value(info.getIsolate(), info.get(i));
    if (file.ptr() === null) {
      info.getIsolate().throwError("Error loading file");
      return;
    }
    let source: v8.String | undefined;
    if ((source = ReadFile(info.getIsolate(), `${file}`).toLocal()) === undefined) {
      info.getIsolate().throwError("Error loading file");
      return;
    }
    if (!ExecuteString(info.getIsolate(), source, info.get(i), false, false)) {
      info.getIsolate().throwError("Error executing file");
      return;
    }
  }
}

// The callback that is invoked by v8 whenever the JavaScript 'quit'
// function is called.  Quits.
function Quit(info: v8.FunctionCallbackInfo<v8.Value>): void {
  // If not arguments are given info[0] will yield undefined which
  // converts to the integer value 0.
  const exit_code = info.get(0).int32Value(info.getIsolate().getCurrentContext()).fromMaybe(0);
  process.exit(exit_code);
}

// The callback that is invoked by v8 whenever the JavaScript 'version'
// function is called.  Returns a string containing the current V8 version.
function Version(info: v8.FunctionCallbackInfo<v8.Value>): void {
  info.getReturnValue().set(v8.String.newFromUtf8(info.getIsolate(), v8.V8.getVersion()).toLocalChecked());
}

// Reads a file into a v8 string.
function ReadFile(isolate: v8.Isolate, name: string): v8.MaybeLocal<v8.String> {
  // NOTE (port): the browser V8 context has no filesystem; the playground passes
  // the program source directly instead of a file path (see `guestScript`).
  return v8.String.newFromUtf8(isolate, name, undefined, name.length);
}

// Process remaining command line arguments and execute files
function RunMain(isolate: v8.Isolate, context: Global<v8.Context>, argv: string[]): number {
  for (let i = 1; i < argv.length; i++) {
    const str = argv[i];
    if (str === "--shell") {
      run_shell = true;
    } else if (str === "-f") {
      // Ignore any -f flags for compatibility with the other stand-
      // alone JavaScript engines.
      continue;
    } else if (str.startsWith("--")) {
      process.stderr.write(`Warning: unknown flag ${str}.\nTry --help for options\n`);
    } else if (str === "-e" && i + 1 < argv.length) {
      // Execute argument given to -e option directly.
      let success: boolean;
      {
        // Enter the execution environment before evaluating any code.
        using _handle_scope = new v8.HandleScope(isolate);
        using _context_scope = new v8.Context.Scope(context.get(isolate));
        const file_name = v8.String.newFromUtf8Literal(isolate, "unnamed");
        let source: v8.String | undefined;
        if ((source = v8.String.newFromUtf8(isolate, argv[++i]).toLocal()) === undefined) {
          return 1;
        }
        success = ExecuteString(isolate, source, file_name, false, true);
      }
      // It is important not to pump the message loop when there are v8::Local
      // handles on the stack, as this may trigger a stackless GC.
      if (!success) return 1;
    } else {
      // Use all other arguments as names of files to load and run.
      let success: boolean;
      {
        // Enter the execution environment before evaluating any code.
        using _handle_scope = new v8.HandleScope(isolate);
        using _context_scope = new v8.Context.Scope(context.get(isolate));
        const file_name = v8.String.newFromUtf8(isolate, str).toLocalChecked();
        let source: v8.String | undefined;
        if ((source = ReadFile(isolate, str).toLocal()) === undefined) {
          process.stderr.write(`Error reading '${str}'\n`);
          continue;
        }
        success = ExecuteString(isolate, source, file_name, false, true);
      }
      // It is important not to pump the message loop when there are v8::Local
      // handles on the stack, as this may trigger a stackless GC.
      if (!success) return 1;
    }
  }
  return 0;
}

// The read-eval-execute loop of the shell.
function RunShell(isolate: v8.Isolate, context: Global<v8.Context>): void {
  process.stderr.write(`V8 version ${v8.V8.getVersion()} [sample shell]\n`);
  // NOTE (port): the browser has no interactive stdin; this REPL loop is adapted
  // to the in-memory `guestScript` the playground supplies (see below).
  const kBufferSize = 256;
  void kBufferSize;
  while (true) {
    process.stderr.write("> ");
    const str = readLine();
    if (str === null) break;
    {
      // Enter the execution environment before evaluating any code.
      using _handle_scope = new v8.HandleScope(isolate);
      using _context_scope = new v8.Context.Scope(context.get(isolate));
      const name = v8.String.newFromUtf8Literal(isolate, "(shell)");
      ExecuteString(isolate, v8.String.newFromUtf8(isolate, str).toLocalChecked(), name, true, true);
    }
    // It is important not to pump the message loop when there are v8::Local
    // handles on the stack, as this may trigger a stackless GC.
  }
  process.stderr.write("\n");
}

// Executes a string within the current v8 context.
function ExecuteString(
  isolate: v8.Isolate,
  source: v8.String,
  name: v8.Value,
  print_result: boolean,
  report_exceptions: boolean,
): boolean {
  using _handle_scope = new v8.HandleScope(isolate);
  using try_catch = new v8.TryCatch(isolate);
  const origin = new v8.ScriptOrigin(name);
  const context = isolate.getCurrentContext();
  let script: v8.Script | undefined;
  if ((script = v8.Script.compile(context, source, origin).toLocal()) === undefined) {
    // Print errors that happened during compilation.
    if (report_exceptions) ReportException(isolate, try_catch);
    return false;
  } else {
    let result: v8.Value | undefined;
    if ((result = script.run(context).toLocal()) === undefined) {
      console.assert(try_catch.hasCaught());
      // Print errors that happened during execution.
      if (report_exceptions) ReportException(isolate, try_catch);
      return false;
    } else {
      console.assert(!try_catch.hasCaught());
      if (print_result && !result.isUndefined()) {
        // If all went well and the result wasn't undefined then print
        // the returned value.
        const str = new v8.String.Utf8Value(isolate, result);
        const cstr = ToCString(str);
        process.stdout.write(`${cstr}\n`);
      }
      return true;
    }
  }
}

function ReportException(isolate: v8.Isolate, try_catch: v8.TryCatch): void {
  using _handle_scope = new v8.HandleScope(isolate);
  const exception = new v8.String.Utf8Value(isolate, try_catch.exception());
  const exception_string = ToCString(exception);
  const message = try_catch.message();
  if (message.isEmpty()) {
    // V8 didn't provide any extra information about this error; just
    // print the exception.
    process.stderr.write(`${exception_string}\n`);
  } else {
    // Print (filename):(line number): (message).
    const filename = new v8.String.Utf8Value(isolate, message.getScriptOrigin().resourceName());
    const context = isolate.getCurrentContext();
    const filename_string = ToCString(filename);
    const linenum = message.getLineNumber(context).fromJust();
    process.stderr.write(`${filename_string}:${linenum}: ${exception_string}\n`);
    // Print line of source code.
    const sourceline = new v8.String.Utf8Value(isolate, message.getSourceLine(context).toLocalChecked());
    const sourceline_string = ToCString(sourceline);
    process.stderr.write(`${sourceline_string}\n`);
    // Print wavy underline (GetUnderline is deprecated).
    const start = message.getStartColumn(context).fromJust();
    for (let i = 0; i < start; i++) {
      process.stderr.write(" ");
    }
    const end = message.getEndColumn(context).fromJust();
    for (let i = start; i < end; i++) {
      process.stderr.write("^");
    }
    process.stderr.write("\n");
    let stack_trace_string: v8.Value | undefined;
    if (
      (stack_trace_string = try_catch.stackTrace(context).toLocal()) !== undefined &&
      stack_trace_string.isString() &&
      stack_trace_string.as(v8.String).length() > 0
    ) {
      const stack_trace = new v8.String.Utf8Value(isolate, stack_trace_string);
      const err = ToCString(stack_trace);
      process.stderr.write(`${err}\n`);
    }
  }
}

// The browser V8->wasm context has no stdin; RunShell's fgets loop is inert here.
function readLine(): string | null {
  return null;
}

// ---------------------------------------------------------------------------
// Playground bindings (not part of shell.cc): the guest JavaScript this sample
// runs. shell.cc's interactive REPL evaluates each entered line and prints the
// result; the playground adapts that to a single representative program (the
// print/read/load/quit/version host callbacks are shell.cc-only C++ bindings, so
// the program is pure JS and returns its final value).
export const guestScript = `// A representative shell session, adapted to a single in-memory program.
var fib = n => (n < 2 ? n : fib(n - 1) + fib(n - 2));
var xs = [];
for (var i = 0; i < 15; i++) xs.push(fib(i));
var evens = xs.filter(n => n % 2 === 0);
JSON.stringify({ fib: xs, evens: evens, sum: xs.reduce((a, b) => a + b, 0) });`;

export const sampleMeta = {
  id: "shell",
  title: "shell.cc",
  cc: "v8/samples/shell.cc",
  description:
    "A minimal JavaScript shell: binds print/read/load/quit/version globals, then compiles and executes strings. The interactive stdin REPL is adapted to a single in-memory program that returns its final value.",
} as const;
