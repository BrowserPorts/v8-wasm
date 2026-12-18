// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_BASELINE_WASM_BASELINE_COMPILER_WASM_INL_H_
#define V8_BASELINE_WASM_BASELINE_COMPILER_WASM_INL_H_

#include "src/base/logging.h"
#include "src/baseline/baseline-compiler.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"

namespace v8 {
namespace internal {
namespace baseline {

#define __ basm_.

constexpr BuiltinCallJumpMode kFallbackBuiltinCallJumpModeForBaseline =
    BuiltinCallJumpMode::kIndirect;

void BaselineCompiler::Prologue() {
  __ masm() -> BeginBaselineDispatch();
  __ masm() -> EnterBaselineFrame();
  DCHECK_EQ(kJSFunctionRegister, kJavaScriptCallTargetRegister);
  int max_frame_size = bytecode_->max_frame_size();
  CallBuiltin<Builtin::kBaselineOutOfLinePrologue>(
      kContextRegister, kJSFunctionRegister, kJavaScriptCallArgCountRegister,
      max_frame_size, kJavaScriptCallNewTargetRegister, bytecode_);
  __ masm()->GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ masm()->PopResultToRegister(kJavaScriptCallNewTargetRegister);
  PrologueFillFrame();
}

void BaselineCompiler::PrologueFillFrame() {
  interpreter::Register new_target_or_generator_register =
      bytecode_->incoming_new_target_or_generator_register();
  if (v8_flags.debug_code) {
    __ masm() -> LoadRoot(w15, RootIndex::kUndefinedValue);
    __ masm() -> PushCondition(kNotEqual, kInterpreterAccumulatorRegister,
                               Operand(w15));
    __ masm() -> If();
    __ masm() -> Abort(AbortReason::kUnexpectedValue);
    __ masm() -> End();
  }
  const int register_count = bytecode_->register_count();
  if (register_count == 0) return;
  const int new_target_index = new_target_or_generator_register.index();
  const bool has_new_target = new_target_index != kMaxInt;
  __ masm()->PushRegisterLocal(kStackPointerRegister);
  __ masm()->I32Const(register_count * kSystemPointerSize);
  __ masm()->emit_op(WasmByte::kI32Sub);
  __ masm()->TeeRegisterLocal(w15);
  __ masm()->PopResultToRegister(kStackPointerRegister);
  const int new_target_offset =
      has_new_target ? (register_count - 1 - new_target_index) *
                           kSystemPointerSize
                     : -1;
  if (register_count <= 16) {
    for (int i = 0; i < register_count; ++i) {
      const int offset = (register_count - 1 - i) * kSystemPointerSize;
      __ masm()->StoreWord(
          w15, offset,
          has_new_target && i == new_target_index
              ? kJavaScriptCallNewTargetRegister
              : kInterpreterAccumulatorRegister);
    }
  } else {
    __ masm()->AddImm(w14, w15, register_count * kSystemPointerSize);
    __ masm()->Loop();
    __ masm()->StoreWord(w15, 0, kInterpreterAccumulatorRegister);
    __ masm()->AddImm(w15, w15, kSystemPointerSize);
    __ masm()->PushRegisterLocal(w15);
    __ masm()->PushRegisterLocal(w14);
    __ masm()->emit_op(WasmByte::kI32LtU);
    __ masm()->BrIf(0);
    __ masm()->End();
    if (has_new_target) {
      DCHECK_LE(new_target_index, register_count);
      __ masm()->StoreWord(kStackPointerRegister, new_target_offset,
                           kJavaScriptCallNewTargetRegister);
    }
  }
}

void BaselineCompiler::VerifyFrameSize() {
  BaselineAssembler::ScratchRegisterScope temps(&basm_);
  Register scratch = temps.AcquireScratch();
  __ masm() -> AddImm(scratch, kStackPointerRegister,
                      InterpreterFrameConstants::kFixedFrameSizeFromFp +
                          bytecode_->frame_size());
  __ masm()
      -> PushCondition(kNotEqual, scratch, Operand(kFramePointerRegister));
  __ masm() -> If();
  __ masm() -> Abort(AbortReason::kUnexpectedStackPointer);
  __ masm() -> End();
}

#undef __

}
}
}

#endif
