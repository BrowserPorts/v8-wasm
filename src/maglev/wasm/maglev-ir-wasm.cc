// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/base/logging.h"
#include "src/codegen/wasm/assembler-wasm.h"
#include "src/codegen/wasm/register-wasm.h"
#include "src/maglev/maglev-assembler-inl.h"
#include "src/maglev/maglev-graph-processor.h"
#include "src/maglev/maglev-graph.h"
#include "src/maglev/maglev-ir-inl.h"
#include "src/maglev/maglev-ir.h"
#include "src/maglev/wasm/maglev-assembler-wasm-inl.h"

namespace v8 {
namespace internal {
namespace maglev {

#define __ masm->

void Int32NegateWithOverflow::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32NegateWithOverflow::GenerateCode(MaglevAssembler* masm,
                                           const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  DCHECK_REGLIST_EMPTY(RegList{out} &
                       GetGeneralRegistersUsedAsInputs(eager_deopt_info()));
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  __ PushRegisterLocal(value);
  __ I32Const(1);
  __ emit_op(WasmByte::kI32Shl);
  __ emit_op(WasmByte::kI32Eqz);
  __ BranchIfUnlikely(deopt);
  __ I32Const(0);
  __ PushRegisterLocal(value);
  __ emit_op(WasmByte::kI32Sub);
  __ PopResultToRegister(out);
}

void Int32AbsWithOverflow::GenerateCode(MaglevAssembler* masm,
                                        const ProcessingState& state) {
  Register out = ToRegister(result());
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  __ PushRegisterLocal(out);
  __ I32Const(kMinInt);
  __ emit_op(WasmByte::kI32Eq);
  __ BranchIfUnlikely(deopt);
  __ PushRegisterLocal(out);
  __ I32Const(0);
  __ PushRegisterLocal(out);
  __ emit_op(WasmByte::kI32Sub);
  __ PushRegisterLocal(out);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32GeS);
  __ emit_op(WasmByte::kSelect);
  __ PopResultToRegister(out);
}

void Int32Increment::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32Increment::GenerateCode(MaglevAssembler* masm,
                                  const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  __ AddImm(out, value, 1);
}

void Int32Decrement::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32Decrement::GenerateCode(MaglevAssembler* masm,
                                  const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  __ SubImm(out, value, 1);
}

void Int32IncrementWithOverflow::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32IncrementWithOverflow::GenerateCode(MaglevAssembler* masm,
                                              const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  DCHECK_REGLIST_EMPTY(RegList{out} &
                       GetGeneralRegistersUsedAsInputs(eager_deopt_info()));
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  __ PushRegisterLocal(value);
  __ I32Const(kMaxInt);
  __ emit_op(WasmByte::kI32Eq);
  __ BranchIfUnlikely(deopt);
  __ AddImm(out, value, 1);
}

void Int32DecrementWithOverflow::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32DecrementWithOverflow::GenerateCode(MaglevAssembler* masm,
                                              const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  DCHECK_REGLIST_EMPTY(RegList{out} &
                       GetGeneralRegistersUsedAsInputs(eager_deopt_info()));
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  __ PushRegisterLocal(value);
  __ I32Const(kMinInt);
  __ emit_op(WasmByte::kI32Eq);
  __ BranchIfUnlikely(deopt);
  __ SubImm(out, value, 1);
}

int BuiltinStringFromCharCode::MaxCallStackArgs() const {
  return AllocateDescriptor::GetStackParameterCount();
}

void BuiltinStringFromCharCode::SetValueLocationConstraints() {
  if (CharCodeInput().node()->Is<Int32Constant>()) {
    UseAny(CharCodeInput());
  } else {
    UseAndClobberRegister(CharCodeInput());
  }
  set_temporaries_needed(1);
  DefineAsRegister(this);
}

void BuiltinStringFromCharCode::GenerateCode(MaglevAssembler* masm,
                                             const ProcessingState& state) {
  MaglevAssembler::TemporaryRegisterScope temps(masm);
  Register scratch = temps.Acquire();
  Register result_string = ToRegister(result());
  if (Int32Constant* constant =
          CharCodeInput().node()->TryCast<Int32Constant>()) {
    uint32_t char_code = constant->value() & 0xFFFF;
    if (char_code <= String::kMaxOneByteCharCode) {
      __ LoadSingleCharacterString(result_string, char_code);
    } else {
      DCHECK_NE(scratch, result_string);
      __ AllocateTwoByteString(register_snapshot(), result_string, 1);
      __ Move(scratch, char_code);
      __ Store(FieldMemOperand(result_string,
                               OFFSET_OF_DATA_START(SeqTwoByteString)),
               scratch, WasmByte::kI32Store16, 1);
    }
  } else {
    __ StringFromCharCode(register_snapshot(), nullptr, result_string,
                          ToRegister(CharCodeInput()), scratch,
                          MaglevAssembler::CharCodeMaskMode::kMustApplyMask);
  }
}

void InlinedAllocation::SetValueLocationConstraints() {
  UseRegister(AllocationBlockInput());
  if (offset() == 0) {
    DefineSameAsFirst(this);
  } else {
    DefineAsRegister(this);
  }
}

void InlinedAllocation::GenerateCode(MaglevAssembler* masm,
                                     const ProcessingState& state) {
  if (offset() != 0) {
    __ AddImm(ToRegister(result()), ToRegister(AllocationBlockInput()),
              offset());
  }
}

void ArgumentsLength::SetValueLocationConstraints() { DefineAsRegister(this); }

void ArgumentsLength::GenerateCode(MaglevAssembler* masm,
                                   const ProcessingState& state) {
  Register argc = ToRegister(result());
  __ LoadWord(argc, MemOperand(kFramePointerRegister,
                               StandardFrameConstants::kArgCOffset));
  __ SubImm(argc, argc, 1);
}

void RestLength::SetValueLocationConstraints() { DefineAsRegister(this); }

void RestLength::GenerateCode(MaglevAssembler* masm,
                              const ProcessingState& state) {
  Register length = ToRegister(result());
  __ LoadWord(length, MemOperand(kFramePointerRegister,
                                 StandardFrameConstants::kArgCOffset));
  __ SubImm(length, length, formal_parameter_count() + 1);
  __ PushRegisterLocal(length);
  __ I32Const(0);
  __ PushRegisterLocal(length);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32GeS);
  __ emit_op(WasmByte::kSelect);
  __ PopResultToRegister(length);
  __ UncheckedSmiTagInt32(length);
}

int CheckedObjectToIndex::MaxCallStackArgs() const { return 0; }

void CheckedIntPtrToInt32::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineSameAsFirst(this);
}

void CheckedIntPtrToInt32::GenerateCode(MaglevAssembler* masm,
                                        const ProcessingState& state) {}

void CheckFloat64SameValue::SetValueLocationConstraints() {
  UseRegister(ValueInput());
}

void CheckFloat64SameValue::GenerateCode(MaglevAssembler* masm,
                                         const ProcessingState& state) {
  Label* fail = __ GetDeoptLabel(this, deoptimize_reason());
  DoubleRegister target = ToDoubleRegister(ValueInput());
  if (value().is_nan()) {
    __ PushDoubleRegisterLocal(target);
    __ PushDoubleRegisterLocal(target);
    __ emit_op(WasmByte::kF64Eq);
    __ BranchIfUnlikely(fail);
  } else if (value().get_scalar() == 0) {
    __ PushDoubleRegisterLocal(target);
    __ emit_op(WasmByte::kI64ReinterpretF64);
    __ I64Const(static_cast<int64_t>(value().get_bits()));
    __ emit_op(WasmByte::kI64Ne);
    __ BranchIfUnlikely(fail);
  } else {
    __ PushDoubleRegisterLocal(target);
    __ F64Const(value().get_scalar());
    __ emit_op(WasmByte::kF64Ne);
    __ BranchIfUnlikely(fail);
  }
}

void Int32Add::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  if (RightInput().node()->Is<Int32Constant>()) {
    UseAny(RightInput());
  } else {
    UseRegister(RightInput());
  }
  DefineAsRegister(this);
}

void Int32Add::GenerateCode(MaglevAssembler* masm,
                            const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register out = ToRegister(result());
  if (Int32Constant* constant = RightInput().node()->TryCast<Int32Constant>()) {
    __ AddImm(out, left, constant->value());
  } else {
    Register right = ToRegister(RightInput());
    __ Add(out, left, right);
  }
}

void Int32Subtract::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  if (RightInput().node()->Is<Int32Constant>()) {
    UseAny(RightInput());
  } else {
    UseRegister(RightInput());
  }
  DefineAsRegister(this);
}

void Int32Subtract::GenerateCode(MaglevAssembler* masm,
                                 const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register out = ToRegister(result());
  if (Int32Constant* constant = RightInput().node()->TryCast<Int32Constant>()) {
    __ SubImm(out, left, constant->value());
  } else {
    Register right = ToRegister(RightInput());
    __ Sub(out, left, right);
  }
}

void Int32Multiply::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  if (RightInput().node()->Is<Int32Constant>()) {
    UseAny(RightInput());
  } else {
    UseRegister(RightInput());
  }
  DefineAsRegister(this);
}

void Int32Multiply::GenerateCode(MaglevAssembler* masm,
                                 const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register out = ToRegister(result());
  if (Int32Constant* constant = RightInput().node()->TryCast<Int32Constant>()) {
    __ PushRegisterLocal(left);
    __ I32Const(constant->value());
    __ emit_op(WasmByte::kI32Mul);
    __ PopResultToRegister(out);
  } else {
    Register right = ToRegister(RightInput());
    __ Binop(out, left, right, WasmByte::kI32Mul);
  }
}

void Int32MultiplyOverflownBits::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Int32MultiplyOverflownBits::GenerateCode(MaglevAssembler* masm,
                                              const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register right = ToRegister(RightInput());
  Register out = ToRegister(result());
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI64ExtendI32S);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI64ExtendI32S);
  __ emit_op(WasmByte::kI64Mul);
  __ I64Const(32);
  __ emit_op(WasmByte::kI64ShrU);
  __ emit_op(WasmByte::kI32WrapI64);
  __ PopResultToRegister(out);
}

void Int32Divide::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Int32Divide::GenerateCode(MaglevAssembler* masm,
                               const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register right = ToRegister(RightInput());
  Register out = ToRegister(result());
  __ PushRegisterLocal(right);
  __ I32Const(1);
  __ emit_op(WasmByte::kI32Add);
  __ I32Const(1);
  __ emit_op(WasmByte::kI32LeU);
  __ RecordBranchHint(false);
  __ If();
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Eqz);
  __ If();
  __ Move(out, 0);
  __ Else();
  __ I32Const(0);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI32Sub);
  __ PopResultToRegister(out);
  __ End();
  __ Else();
  __ Binop(out, left, right, WasmByte::kI32DivS);
  __ End();
}

void Int32AddWithOverflow::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  if (RightInput().node()->Is<Int32Constant>()) {
    UseAny(RightInput());
  } else {
    UseRegister(RightInput());
  }
  DefineAsRegister(this);
}

void Int32AddWithOverflow::GenerateCode(MaglevAssembler* masm,
                                        const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register out = ToRegister(result());
  DCHECK_REGLIST_EMPTY(RegList{out} &
                       GetGeneralRegistersUsedAsInputs(eager_deopt_info()));
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  if (Int32Constant* constant = RightInput().node()->TryCast<Int32Constant>()) {
    const int32_t c = constant->value();
    if (c == 0) {
      __ Move(out, left);
      return;
    }
    __ PushRegisterLocal(left);
    __ I32Const(c);
    __ emit_op(WasmByte::kI32Add);
    __ TeeRegisterLocal(w15);
    __ PushRegisterLocal(left);
    __ emit_op(c > 0 ? WasmByte::kI32LtS : WasmByte::kI32GtS);
    __ BranchIfUnlikely(deopt);
    __ Move(out, w15);
    return;
  }
  Register right = ToRegister(RightInput());
  __ PushRegisterLocal(left);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Add);
  __ TeeRegisterLocal(w15);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI32Xor);
  __ PushRegisterLocal(w15);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Xor);
  __ emit_op(WasmByte::kI32And);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LtS);
  __ BranchIfUnlikely(deopt);
  __ Move(out, w15);
}

void Int32SubtractWithOverflow::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  if (RightInput().node()->Is<Int32Constant>()) {
    UseAny(RightInput());
  } else {
    UseRegister(RightInput());
  }
  DefineAsRegister(this);
}

void Int32SubtractWithOverflow::GenerateCode(MaglevAssembler* masm,
                                             const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register out = ToRegister(result());
  DCHECK_REGLIST_EMPTY(RegList{out} &
                       GetGeneralRegistersUsedAsInputs(eager_deopt_info()));
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  if (Int32Constant* constant = RightInput().node()->TryCast<Int32Constant>()) {
    const int32_t c = constant->value();
    if (c == 0) {
      __ Move(out, left);
      return;
    }
    __ PushRegisterLocal(left);
    __ I32Const(c);
    __ emit_op(WasmByte::kI32Sub);
    __ TeeRegisterLocal(w15);
    __ PushRegisterLocal(left);
    __ emit_op(c > 0 ? WasmByte::kI32GtS : WasmByte::kI32LtS);
    __ BranchIfUnlikely(deopt);
    __ Move(out, w15);
    return;
  }
  Register right = ToRegister(RightInput());
  __ PushRegisterLocal(left);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Sub);
  __ TeeRegisterLocal(w15);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI32Xor);
  __ PushRegisterLocal(left);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Xor);
  __ emit_op(WasmByte::kI32And);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LtS);
  __ BranchIfUnlikely(deopt);
  __ Move(out, w15);
}

void Int32MultiplyWithOverflow::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Int32MultiplyWithOverflow::GenerateCode(MaglevAssembler* masm,
                                             const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register right = ToRegister(RightInput());
  Register out = ToRegister(result());
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOverflow);
  __ PushRegisterLocal(left);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Mul);
  __ PopResultToRegister(w15);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI64ExtendI32S);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI64ExtendI32S);
  __ emit_op(WasmByte::kI64Mul);
  __ PushRegisterLocal(w15);
  __ emit_op(WasmByte::kI64ExtendI32S);
  __ emit_op(WasmByte::kI64Ne);
  __ BranchIfUnlikely(deopt);
  __ PushRegisterLocal(w15);
  __ emit_op(WasmByte::kI32Eqz);
  __ RecordBranchHint(false);
  __ If();
  __ PushRegisterLocal(left);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Or);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LtS);
  __ BranchIfUnlikely(deopt);
  __ End();
  __ Move(out, w15);
}

void Int32DivideWithOverflow::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Int32DivideWithOverflow::GenerateCode(MaglevAssembler* masm,
                                           const ProcessingState& state) {
  Register left = ToRegister(LeftInput());
  Register right = ToRegister(RightInput());
  Register out = ToRegister(result());
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kNotInt32);
  __ PushRegisterLocal(right);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LeS);
  __ RecordBranchHint(false);
  __ If();
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Eqz);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI32Eqz);
  __ emit_op(WasmByte::kI32Or);
  __ PushRegisterLocal(left);
  __ I32Const(kMinInt);
  __ emit_op(WasmByte::kI32Eq);
  __ PushRegisterLocal(right);
  __ I32Const(-1);
  __ emit_op(WasmByte::kI32Eq);
  __ emit_op(WasmByte::kI32And);
  __ emit_op(WasmByte::kI32Or);
  __ BranchIfUnlikely(deopt);
  __ End();
  __ Binop(w15, left, right, WasmByte::kI32DivS);
  __ PushRegisterLocal(w15);
  __ PushRegisterLocal(right);
  __ emit_op(WasmByte::kI32Mul);
  __ PushRegisterLocal(left);
  __ emit_op(WasmByte::kI32Ne);
  __ BranchIfUnlikely(deopt);
  __ Move(out, w15);
}

void Int32ModulusWithOverflow::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Int32ModulusWithOverflow::GenerateCode(MaglevAssembler* masm,
                                            const ProcessingState& state) {
  Register lhs = ToRegister(LeftInput());
  Register rhs = ToRegister(RightInput());
  Register out = ToRegister(result());
  static constexpr DeoptimizeReason deopt_reason =
      DeoptimizeReason::kDivisionByZero;
  Label* deopt = __ GetDeoptLabel(this, deopt_reason);
  if (lhs == rhs) {
    __ PushRegisterLocal(lhs);
    __ I32Const(0);
    __ emit_op(WasmByte::kI32LeS);
    __ BranchIfUnlikely(deopt);
    __ Move(out, 0);
    return;
  }
  __ PushRegisterLocal(rhs);
  __ emit_op(WasmByte::kI32Eqz);
  __ BranchIfUnlikely(deopt);
  __ PushRegisterLocal(lhs);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32GeS);
  __ PushRegisterLocal(rhs);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32GtS);
  __ emit_op(WasmByte::kI32And);
  __ PushRegisterLocal(rhs);
  __ PushRegisterLocal(rhs);
  __ I32Const(1);
  __ emit_op(WasmByte::kI32Sub);
  __ emit_op(WasmByte::kI32And);
  __ emit_op(WasmByte::kI32Eqz);
  __ emit_op(WasmByte::kI32And);
  __ If();
  __ PushRegisterLocal(lhs);
  __ PushRegisterLocal(rhs);
  __ I32Const(1);
  __ emit_op(WasmByte::kI32Sub);
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(out);
  __ Else();
  __ Binop(w15, lhs, rhs, WasmByte::kI32RemS);
  __ PushRegisterLocal(w15);
  __ emit_op(WasmByte::kI32Eqz);
  __ PushRegisterLocal(lhs);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LtS);
  __ emit_op(WasmByte::kI32And);
  __ BranchIfUnlikely(deopt);
  __ Move(out, w15);
  __ End();
}

#define DEF_BITWISE_BINOP(Instruction, opcode)                   \
  void Instruction::SetValueLocationConstraints() {              \
    UseRegister(LeftInput());                                    \
    if (RightInput().node()->Is<Int32Constant>()) {              \
      UseAny(RightInput());                                      \
    } else {                                                     \
      UseRegister(RightInput());                                 \
    }                                                            \
    DefineAsRegister(this);                                      \
  }                                                              \
                                                                 \
  void Instruction::GenerateCode(MaglevAssembler* masm,          \
                                 const ProcessingState& state) { \
    Register left = ToRegister(LeftInput());                     \
    Register out = ToRegister(result());                         \
    if (Int32Constant* constant =                                \
            RightInput().node()->TryCast<Int32Constant>()) {     \
      __ PushRegisterLocal(left);                                \
      __ I32Const(constant->value());                            \
      __ emit_op(WasmByte::opcode);                              \
      __ PopResultToRegister(out);                               \
    } else {                                                     \
      Register right = ToRegister(RightInput());                 \
      __ Binop(out, left, right, WasmByte::opcode);              \
    }                                                            \
  }
DEF_BITWISE_BINOP(Int32BitwiseAnd, kI32And)
DEF_BITWISE_BINOP(Int32BitwiseOr, kI32Or)
DEF_BITWISE_BINOP(Int32BitwiseXor, kI32Xor)
#undef DEF_BITWISE_BINOP

#define DEF_SHIFT_BINOP(Instruction, opcode)                     \
  void Instruction::SetValueLocationConstraints() {              \
    UseRegister(LeftInput());                                    \
    if (RightInput().node()->Is<Int32Constant>()) {              \
      UseAny(RightInput());                                      \
    } else {                                                     \
      UseRegister(RightInput());                                 \
    }                                                            \
    DefineAsRegister(this);                                      \
  }                                                              \
  void Instruction::GenerateCode(MaglevAssembler* masm,          \
                                 const ProcessingState& state) { \
    Register left = ToRegister(LeftInput());                     \
    Register out = ToRegister(result());                         \
    if (Int32Constant* constant =                                \
            RightInput().node()->TryCast<Int32Constant>()) {     \
      uint32_t shift = constant->value() & 31;                   \
      if (shift == 0) {                                          \
        __ Move(out, left);                                      \
      } else {                                                   \
        __ PushRegisterLocal(left);                              \
        __ I32Const(static_cast<int32_t>(shift));                \
        __ emit_op(WasmByte::opcode);                            \
        __ PopResultToRegister(out);                             \
      }                                                          \
    } else {                                                     \
      Register right = ToRegister(RightInput());                 \
      __ Binop(out, left, right, WasmByte::opcode);              \
    }                                                            \
  }
DEF_SHIFT_BINOP(Int32ShiftLeft, kI32Shl)
DEF_SHIFT_BINOP(Int32ShiftRight, kI32ShrS)
DEF_SHIFT_BINOP(Int32ShiftRightLogical, kI32ShrU)
#undef DEF_SHIFT_BINOP

void Int32BitwiseNot::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Int32BitwiseNot::GenerateCode(MaglevAssembler* masm,
                                   const ProcessingState& state) {
  Register value = ToRegister(ValueInput());
  Register out = ToRegister(result());
  __ PushRegisterLocal(value);
  __ I32Const(-1);
  __ emit_op(WasmByte::kI32Xor);
  __ PopResultToRegister(out);
}

void Float64Add::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Float64Add::GenerateCode(MaglevAssembler* masm,
                              const ProcessingState& state) {
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Add);
}

void Float64Subtract::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Float64Subtract::GenerateCode(MaglevAssembler* masm,
                                   const ProcessingState& state) {
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Sub);
}

void Float64Multiply::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Float64Multiply::GenerateCode(MaglevAssembler* masm,
                                   const ProcessingState& state) {
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Mul);
}

void Float64Divide::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  DefineAsRegister(this);
}

void Float64Divide::GenerateCode(MaglevAssembler* masm,
                                 const ProcessingState& state) {
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Div);
}

int Float64Modulus::MaxCallStackArgs() const { return 0; }

void Float64Modulus::SetValueLocationConstraints() {
  UseFixed(LeftInput(), d0);
  UseFixed(RightInput(), d1);
  DefineSameAsFirst(this);
}

void Float64Modulus::GenerateCode(MaglevAssembler* masm,
                                  const ProcessingState& state) {
  DCHECK_EQ(ToDoubleRegister(LeftInput()), d0);
  DCHECK_EQ(ToDoubleRegister(RightInput()), d1);
  DCHECK_EQ(ToDoubleRegister(result()), d0);
  AllowExternalCallThatCantCauseGC scope(masm);
  __ PrepareCallCFunction(0, 2);
  __ CallCFunction(ExternalReference::mod_two_doubles_operation(), 0, 2);
}

void Float64Negate::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Float64Negate::GenerateCode(MaglevAssembler* masm,
                                 const ProcessingState& state) {
  DoubleRegister value = ToDoubleRegister(ValueInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ UnopFp(out, value, WasmByte::kF64Neg);
}

void Float64Abs::GenerateCode(MaglevAssembler* masm,
                              const ProcessingState& state) {
  DoubleRegister in = ToDoubleRegister(ValueInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ UnopFp(out, in, WasmByte::kF64Abs);
}

void Float64RoundToFloat32::GenerateCode(MaglevAssembler* masm,
                                         const ProcessingState& state) {
  DoubleRegister input = ToDoubleRegister(ValueInput());
  DoubleRegister out = ToDoubleRegister(this->result());
  __ PushDoubleRegisterLocal(input);
  __ emit_op(WasmByte::kF32DemoteF64);
  __ emit_op(WasmByte::kF64PromoteF32);
  __ PopResultToDoubleRegister(out);
}

void Float64Round::GenerateCode(MaglevAssembler* masm,
                                const ProcessingState& state) {
  DoubleRegister in = ToDoubleRegister(ValueInput());
  DoubleRegister out = ToDoubleRegister(result());
  if (kind_ == Kind::kNearest) {
    MaglevAssembler::TemporaryRegisterScope temps(masm);
    DoubleRegister temp = temps.AcquireDouble();
    __ Move(temp, in);
    __ UnopFp(out, in, WasmByte::kF64NearestInt);
    __ PushDoubleRegisterLocal(out);
    __ F64Const(1.0);
    __ emit_op(WasmByte::kF64Add);
    __ PushDoubleRegisterLocal(out);
    __ PushDoubleRegisterLocal(temp);
    __ PushDoubleRegisterLocal(out);
    __ emit_op(WasmByte::kF64Sub);
    __ F64Const(0.5);
    __ emit_op(WasmByte::kF64Eq);
    __ emit_op(WasmByte::kSelect);
    __ PopResultToDoubleRegister(out);
  } else if (kind_ == Kind::kCeil) {
    __ UnopFp(out, in, WasmByte::kF64Ceil);
  } else if (kind_ == Kind::kFloor) {
    __ UnopFp(out, in, WasmByte::kF64Floor);
  } else if (kind_ == Kind::kTrunc) {
    __ UnopFp(out, in, WasmByte::kF64Trunc);
  } else {
    UNREACHABLE();
  }
}

int Float64Exponentiate::MaxCallStackArgs() const { return 0; }

void Float64Exponentiate::SetValueLocationConstraints() {
  UseFixed(LeftInput(), d0);
  UseFixed(RightInput(), d1);
  DefineSameAsFirst(this);
}

void Float64Exponentiate::GenerateCode(MaglevAssembler* masm,
                                       const ProcessingState& state) {
  DCHECK_EQ(ToDoubleRegister(LeftInput()), d0);
  DCHECK_EQ(ToDoubleRegister(RightInput()), d1);
  DCHECK_EQ(ToDoubleRegister(result()), d0);
  AllowExternalCallThatCantCauseGC scope(masm);
  __ PrepareCallCFunction(0, 2);
  __ CallCFunction(ExternalReference::ieee754_pow_function(), 0, 2);
}

void Float64Min::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  if (LeftInput().node() == RightInput().node()) {
    DefineSameAsFirst(this);
  } else {
    DefineAsRegister(this);
  }
}

void Float64Min::GenerateCode(MaglevAssembler* masm,
                              const ProcessingState& state) {
  if (LeftInput().node() == RightInput().node()) {
    DCHECK_EQ(ToDoubleRegister(result()), ToDoubleRegister(LeftInput()));
    return;
  }
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Min);
}

void Float64Max::SetValueLocationConstraints() {
  UseRegister(LeftInput());
  UseRegister(RightInput());
  if (LeftInput().node() == RightInput().node()) {
    DefineSameAsFirst(this);
  } else {
    DefineAsRegister(this);
  }
}

void Float64Max::GenerateCode(MaglevAssembler* masm,
                              const ProcessingState& state) {
  if (LeftInput().node() == RightInput().node()) {
    DCHECK_EQ(ToDoubleRegister(result()), ToDoubleRegister(LeftInput()));
    return;
  }
  DoubleRegister left = ToDoubleRegister(LeftInput());
  DoubleRegister right = ToDoubleRegister(RightInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ BinopFp(out, left, right, WasmByte::kF64Max);
}

int Float64Ieee754Unary::MaxCallStackArgs() const { return 0; }

void Float64Ieee754Unary::SetValueLocationConstraints() {
  UseFixed(ValueInput(), d0);
  DefineSameAsFirst(this);
}

void Float64Ieee754Unary::GenerateCode(MaglevAssembler* masm,
                                       const ProcessingState& state) {
  DCHECK_EQ(ToDoubleRegister(ValueInput()), d0);
  DCHECK_EQ(ToDoubleRegister(result()), d0);
  AllowExternalCallThatCantCauseGC scope(masm);
  __ PrepareCallCFunction(0, 1);
  __ CallCFunction(ieee_function_ref(), 0, 1);
}

int Float64Ieee754Binary::MaxCallStackArgs() const { return 0; }

void Float64Ieee754Binary::SetValueLocationConstraints() {
  UseFixed(LeftInput(), d0);
  UseFixed(RightInput(), d1);
  DefineSameAsFirst(this);
}

void Float64Ieee754Binary::GenerateCode(MaglevAssembler* masm,
                                        const ProcessingState& state) {
  DCHECK_EQ(ToDoubleRegister(LeftInput()), d0);
  DCHECK_EQ(ToDoubleRegister(RightInput()), d1);
  DCHECK_EQ(ToDoubleRegister(result()), d0);
  AllowExternalCallThatCantCauseGC scope(masm);
  __ PrepareCallCFunction(0, 2);
  __ CallCFunction(ieee_function_ref(), 0, 2);
}

void Float64Sqrt::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void Float64Sqrt::GenerateCode(MaglevAssembler* masm,
                               const ProcessingState& state) {
  DoubleRegister value = ToDoubleRegister(ValueInput());
  DoubleRegister out = ToDoubleRegister(result());
  __ UnopFp(out, value, WasmByte::kF64Sqrt);
}

void LoadTypedArrayLength::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void LoadTypedArrayLength::GenerateCode(MaglevAssembler* masm,
                                        const ProcessingState& state) {
  Register object = ToRegister(ValueInput());
  Register result_register = ToRegister(result());
  if (v8_flags.debug_code) {
    __ AssertObjectType(object, JS_TYPED_ARRAY_TYPE,
                        AbortReason::kUnexpectedValue);
  }
  int shift_size = ElementsKindToShiftSize(elements_kind_);
  if (shift_size > 0) {
    DCHECK(shift_size == 1 || shift_size == 2 || shift_size == 3);
    __ MemOp(WasmByte::kI32Load, 2,
             __ PushAddress(object, offsetof(JSArrayBufferView,
                                             raw_byte_length_) -
                                        kHeapObjectTag));
    __ I32Const(shift_size);
    __ emit_op(WasmByte::kI32ShrU);
    __ PopResultToRegister(result_register);
  } else {
    __ LoadBoundedSizeFromObject(
        result_register, object,
        offsetof(JSArrayBufferView, raw_byte_length_));
  }
}

int CheckJSDataViewBounds::MaxCallStackArgs() const { return 1; }

void CheckJSDataViewBounds::SetValueLocationConstraints() {
  UseRegister(IndexInput());
  UseRegister(ByteLengthInput());
}

void CheckJSDataViewBounds::GenerateCode(MaglevAssembler* masm,
                                         const ProcessingState& state) {
  Register index = ToRegister(IndexInput());
  Register byte_length = ToRegister(ByteLengthInput());
  Label* deopt = __ GetDeoptLabel(this, DeoptimizeReason::kOutOfBounds);

  Register limit = byte_length;
  int element_size = compiler::ExternalArrayElementSize(element_type_);
  if (element_size > 1) {
    limit = w15;
    __ PushRegisterLocal(byte_length);
    __ I32Const(element_size - 1);
    __ emit_op(WasmByte::kI32Sub);
    __ TeeRegisterLocal(limit);
    __ I32Const(0);
    __ emit_op(WasmByte::kI32LtS);
    __ BranchIfUnlikely(deopt);
  }
  __ PushRegisterLocal(index);
  __ PushRegisterLocal(limit);
  __ emit_op(WasmByte::kI32GeU);
  __ BranchIfUnlikely(deopt);
}

void ChangeFloat64ToHoleyFloat64::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineAsRegister(this);
}

void ChangeFloat64ToHoleyFloat64::GenerateCode(MaglevAssembler* masm,
                                               const ProcessingState& state) {
  __ Float64SilenceNaN(ToDoubleRegister(result()),
                       ToDoubleRegister(ValueInput()));
}

void Float64ToSilencedFloat64::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineSameAsFirst(this);
}

void Float64ToSilencedFloat64::GenerateCode(MaglevAssembler* masm,
                                            const ProcessingState& state) {
  __ Float64SilenceNaN(ToDoubleRegister(this->result()),
                       ToDoubleRegister(ValueInput()));
}

void UnsafeFloat64ToHoleyFloat64::SetValueLocationConstraints() {
  UseRegister(ValueInput());
  DefineSameAsFirst(this);
}

void UnsafeFloat64ToHoleyFloat64::GenerateCode(MaglevAssembler* masm,
                                               const ProcessingState& state) {}

namespace {

enum class ReduceInterruptBudgetType { kLoop, kReturn };

void HandleInterruptsAndTiering(MaglevAssembler* masm, ZoneLabelRef done,
                                Node* node, ReduceInterruptBudgetType type,
                                Register scratch0) {
  if (v8_flags.verify_write_barriers) {
    __ ResetLastYoungAllocation();
  }
  if (type == ReduceInterruptBudgetType::kLoop) {
    SaveRegisterStateForCall save_register_state(masm,
                                                 node->register_snapshot());
    Register function = scratch0;
    __ LoadWord(function, MemOperand(kFramePointerRegister,
                                     StandardFrameConstants::kFunctionOffset));
    __ Push(function);
    __ Push(Smi::FromInt(
        node->Cast<ReduceInterruptBudgetForLoop>()->osr_offset().ToInt()));
    __ Move(kContextRegister, masm->native_context().object());
    __ CallRuntime(Runtime::kBytecodeBudgetLoopInterrupt_Maglev, 2);
    save_register_state.DefineSafepointWithLazyDeopt(node->lazy_deopt_info());
  } else {
    DCHECK_EQ(type, ReduceInterruptBudgetType::kReturn);
    SaveRegisterStateForCall save_register_state(masm,
                                                 node->register_snapshot());
    Register function = scratch0;
    __ LoadWord(function, MemOperand(kFramePointerRegister,
                                     StandardFrameConstants::kFunctionOffset));
    __ Push(function);
    __ Move(kContextRegister, masm->native_context().object());
    __ CallRuntime(Runtime::kBytecodeBudgetInterrupt_Maglev, 1);
    save_register_state.DefineSafepoint();
  }
  __ Jump(*done);
}

void GenerateReduceInterruptBudget(MaglevAssembler* masm, Node* node,
                                   Register feedback_cell,
                                   ReduceInterruptBudgetType type, int amount) {
  MaglevAssembler::TemporaryRegisterScope temps(masm);
  Register budget = temps.Acquire();
  __ LoadWord(budget,
              FieldMemOperand(feedback_cell,
                              offsetof(FeedbackCell, interrupt_budget_)));
  __ SubImm(budget, budget, amount);
  __ StoreWord(
      FieldMemOperand(feedback_cell, offsetof(FeedbackCell, interrupt_budget_)),
      budget);
  if (__ structured_maglev_active()) {
    __ PushRegisterLocal(budget);
    __ I32Const(0);
    __ emit_op(WasmByte::kI32LtS);
    __ RecordBranchHint(false);
    __ If();
    if (v8_flags.verify_write_barriers) {
      __ ResetLastYoungAllocation();
    }
    if (type == ReduceInterruptBudgetType::kLoop) {
      SaveRegisterStateForCall save_register_state(masm,
                                                   node->register_snapshot());
      Register function = budget;
      __ LoadWord(function, MemOperand(kFramePointerRegister,
                                       StandardFrameConstants::kFunctionOffset));
      __ Push(function);
      __ Push(Smi::FromInt(
          node->Cast<ReduceInterruptBudgetForLoop>()->osr_offset().ToInt()));
      __ Move(kContextRegister, masm->native_context().object());
      __ CallRuntime(Runtime::kBytecodeBudgetLoopInterrupt_Maglev, 2);
      save_register_state.DefineSafepointWithLazyDeopt(node->lazy_deopt_info());
    } else {
      DCHECK_EQ(type, ReduceInterruptBudgetType::kReturn);
      SaveRegisterStateForCall save_register_state(masm,
                                                   node->register_snapshot());
      Register function = budget;
      __ LoadWord(function, MemOperand(kFramePointerRegister,
                                       StandardFrameConstants::kFunctionOffset));
      __ Push(function);
      __ Move(kContextRegister, masm->native_context().object());
      __ CallRuntime(Runtime::kBytecodeBudgetInterrupt_Maglev, 1);
      save_register_state.DefineSafepoint();
    }
    __ End();
    return;
  }
  ZoneLabelRef done(masm);
  __ SetMaglevFlag(kLessThan, budget, Operand(0));
  __ JumpToDeferredIf(kNotEqual, HandleInterruptsAndTiering, done, node, type,
                      budget);
  __ bind(*done);
}

}

void ReduceInterruptBudgetForLoop::SetValueLocationConstraints() {
  UseRegister(FeedbackCellInput());
  set_temporaries_needed(try_osr() ? 3 : 1);
}

void ReduceInterruptBudgetForLoop::GenerateCode(MaglevAssembler* masm,
                                                const ProcessingState& state) {
  GenerateReduceInterruptBudget(masm, this, ToRegister(FeedbackCellInput()),
                                ReduceInterruptBudgetType::kLoop, amount());
  if (try_osr()) {
    masm->TryOnStackReplacement(this, feedback_slot());
  }
}

int ReduceInterruptBudgetForReturn::MaxCallStackArgs() const { return 1; }

void ReduceInterruptBudgetForReturn::SetValueLocationConstraints() {
  UseRegister(FeedbackCellInput());
  set_temporaries_needed(1);
}

void ReduceInterruptBudgetForReturn::GenerateCode(
    MaglevAssembler* masm, const ProcessingState& state) {
  GenerateReduceInterruptBudget(masm, this, ToRegister(FeedbackCellInput()),
                                ReduceInterruptBudgetType::kReturn, amount());
}

void Return::SetValueLocationConstraints() {
  UseFixed(ValueInput(), kReturnRegister0);
}

void Return::GenerateCode(MaglevAssembler* masm, const ProcessingState& state) {
  DCHECK_EQ(ToRegister(ValueInput()), kReturnRegister0);

  int formal_params_size =
      masm->compilation_info()->toplevel_compilation_unit()->parameter_count();

  Register actual_params_size = w4;

  __ LoadWord(
      actual_params_size,
      MemOperand(kFramePointerRegister, StandardFrameConstants::kArgCOffset));

  // Fuse LeaveFrame(StackFrame::MAGLEV) and DropArguments into one SP update.
  __ ReleaseHostFrame();
  __ PublishCallerPCFromFrame();
  __ Move(w15, kFramePointerRegister);
  __ LoadWord(kFramePointerRegister, w15, 0);

  __ PushRegisterLocal(w15);
  __ I32Const(formal_params_size);
  __ PushRegisterLocal(actual_params_size);
  __ I32Const(formal_params_size);
  __ PushRegisterLocal(actual_params_size);
  __ emit_op(WasmByte::kI32GeS);
  __ emit_op(WasmByte::kSelect);
  __ I32Const(kSystemPointerSizeLog2);
  __ emit_op(WasmByte::kI32Shl);
  __ emit_op(WasmByte::kI32Add);
  __ I32Const(kSystemPointerSize + kPCOnStackSize);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(kStackPointerRegister);

  __ Ret();
}

#undef __

}
}
}
