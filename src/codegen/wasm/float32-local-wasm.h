// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_FLOAT32_LOCAL_WASM_H_
#define V8_CODEGEN_WASM_FLOAT32_LOCAL_WASM_H_

#include "src/codegen/wasm/assembler-wasm.h"

namespace v8::internal {

inline void EmitFloat32FromLocal(Assembler* assm) {
  assm->emit_op(WasmByte::kI64ReinterpretF64);
  assm->emit_op(WasmByte::kI32WrapI64);
  assm->emit_op(WasmByte::kF32ReinterpretI32);
}

inline void EmitFloat32ToLocal(Assembler* assm) {
  assm->emit_op(WasmByte::kI32ReinterpretF32);
  assm->emit_op(WasmByte::kI64ExtendI32U);
  assm->emit_op(WasmByte::kF64ReinterpretI64);
}

}  // namespace v8::internal

#endif  // V8_CODEGEN_WASM_FLOAT32_LOCAL_WASM_H_
