// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/execution/wasm/wasm-builtin-dispatch.h"

#include <utility>

#include "src/builtins/builtins-inl.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/codegen/wasm/code-dispatch-wasm.h"
#include "src/execution/isolate.h"
#include "src/snapshot/embedded/embedded-data.h"

namespace v8 {
namespace internal {

namespace {

template <size_t>
using GpParameter = intptr_t;
template <size_t>
using FpParameter = double;

template <size_t... GpIndex, size_t... FpIndex>
intptr_t CallUniformBuiltin(
    Address function,
    const std::array<intptr_t, V8_WASM_UNIFORM_GP_PARAMETER_COUNT>& gp,
    std::index_sequence<GpIndex...>, std::index_sequence<FpIndex...>) {
  using UniformBuiltin =
      intptr_t (*)(GpParameter<GpIndex>..., FpParameter<FpIndex>...);
  return reinterpret_cast<UniformBuiltin>(function)(gp[GpIndex]...,
                                                    FpParameter<FpIndex>{}...);
}

}  // namespace

Address WasmBuiltinDispatch::CallImpl(Isolate* isolate, Address entry,
                                      size_t argc, const intptr_t* argv) {
  DCHECK_LE(argc, static_cast<size_t>(V8_WASM_STACK_POINTER_PARAMETER));
  const Builtin builtin =
      OffHeapInstructionStream::TryLookupCode(isolate, entry);
  if (!Builtins::IsBuiltinId(builtin)) {
    return CodeDispatch::Call(entry, argc, argv);
  }
  CHECK(Builtins::KindOf(builtin) != Builtins::BCH &&
        Builtins::KindOf(builtin) != Builtins::BCH_TSA &&
        builtin != Builtin::kIllegalHandler);
#ifndef V8_JITLESS
  CodeDispatch::EnterThread();
#endif
  std::array<intptr_t, V8_WASM_UNIFORM_GP_PARAMETER_COUNT> gp{};
  for (size_t index = 0; index < argc; ++index) gp[index] = argv[index];
  const intptr_t result = CallUniformBuiltin(
      Builtins::EntryOf(builtin, isolate), gp,
      std::make_index_sequence<V8_WASM_UNIFORM_GP_PARAMETER_COUNT>(),
      std::make_index_sequence<V8_WASM_UNIFORM_FP_PARAMETER_COUNT>());
  return static_cast<Address>(result);
}

}  // namespace internal
}  // namespace v8
