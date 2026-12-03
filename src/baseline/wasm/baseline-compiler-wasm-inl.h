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
  __ masm() -> GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ masm() -> PopResultToRegister(kJavaScriptCallNewTargetRegister);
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
  int register_count = bytecode_->register_count();
  const int kLoopUnrollSize = 8;
  const int new_target_index = new_target_or_generator_register.index();
  const bool has_new_target = new_target_index != kMaxInt;
  if (has_new_target) {
    DCHECK_LE(new_target_index, register_count);
    for (int i = 0; i < new_target_index; i++) {
      __ Push(kInterpreterAccumulatorRegister);
    }
    __ Push(kJavaScriptCallNewTargetRegister);
    register_count -= new_target_index + 1;
  }
  if (register_count < 2 * kLoopUnrollSize) {
    for (int i = 0; i < register_count; ++i) {
      __ Push(kInterpreterAccumulatorRegister);
    }
  } else {
    int first_registers = register_count % kLoopUnrollSize;
    for (int i = 0; i < first_registers; ++i) {
      __ Push(kInterpreterAccumulatorRegister);
    }
    BaselineAssembler::ScratchRegisterScope temps(&basm_);
    Register scratch = temps.AcquireScratch();
    __ Move(scratch, register_count / kLoopUnrollSize);
    DCHECK_GT(register_count / kLoopUnrollSize, 0);
    Label loop;
    __ Bind(&loop);
    for (int i = 0; i < kLoopUnrollSize; ++i) {
      __ Push(kInterpreterAccumulatorRegister);
    }
    __ masm() -> SubImm(scratch, scratch, 1);
    __ masm() -> CompareAndBranch(kGreaterThan, scratch, Operand(0), &loop);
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
