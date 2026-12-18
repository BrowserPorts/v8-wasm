// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_BASELINE_WASM_BASELINE_ASSEMBLER_WASM_INL_H_
#define V8_BASELINE_WASM_BASELINE_ASSEMBLER_WASM_INL_H_

#include <array>

#include "src/baseline/baseline-assembler.h"
#include "src/codegen/interface-descriptors.h"
#include "src/codegen/wasm/assembler-wasm-inl.h"
#include "src/objects/literal-objects-inl.h"

namespace v8 {
namespace internal {
namespace baseline {

class BaselineAssembler::ScratchRegisterScope {
 public:
  explicit ScratchRegisterScope(BaselineAssembler* assembler)
      : assembler_(assembler),
        prev_scope_(assembler->scratch_register_scope_),
        next_index_(prev_scope_ ? prev_scope_->next_index_ : 0) {
    assembler_->scratch_register_scope_ = this;
  }
  ~ScratchRegisterScope() { assembler_->scratch_register_scope_ = prev_scope_; }

  Register AcquireScratch() {
    static constexpr std::array<Register, 6> kScratchPool = {w6,  w7,  w8,
                                                             w14, w10, w5};
    DCHECK_LT(next_index_, kScratchPool.size());
    return kScratchPool[next_index_++];
  }

 private:
  BaselineAssembler* assembler_;
  ScratchRegisterScope* prev_scope_;
  size_t next_index_;
};

void BaselineAssembler::CodeEntry() const { masm_->EmitJsFunctionPrologue(); }

namespace detail {

#ifdef DEBUG
inline bool Clobbers(Register target, MemOperand op) {
  return op.base() == target || (op.has_index() && op.index() == target);
}
#endif

}

#define __ masm_->

MemOperand BaselineAssembler::RegisterFrameOperand(
    interpreter::Register interpreter_register) {
  return MemOperand(kFramePointerRegister,
                    interpreter_register.ToOperand() * kSystemPointerSize);
}

void BaselineAssembler::RegisterFrameAddress(
    interpreter::Register interpreter_register, Register rscratch) {
  __ AddImm(rscratch, kFramePointerRegister,
            interpreter_register.ToOperand() * kSystemPointerSize);
}

MemOperand BaselineAssembler::FeedbackVectorOperand() {
  return MemOperand(kFramePointerRegister,
                    BaselineFrameConstants::kFeedbackVectorFromFp);
}

MemOperand BaselineAssembler::FeedbackCellOperand() {
  return MemOperand(kFramePointerRegister,
                    BaselineFrameConstants::kFeedbackCellFromFp);
}

void BaselineAssembler::Bind(Label* label) { __ bind(label); }

void BaselineAssembler::JumpTarget() {
  Label target;
  __ bind(&target);
}

void BaselineAssembler::Jump(Label* target, Label::Distance distance) {
  __ jmp(target);
}

void BaselineAssembler::JumpIfRoot(Register value, RootIndex index,
                                   Label* target, Label::Distance) {
  __ LoadRoot(w15, index);
  __ CompareAndBranch(kEqual, value, Operand(w15), target);
}

void BaselineAssembler::JumpIfNotRoot(Register value, RootIndex index,
                                      Label* target, Label::Distance) {
  __ LoadRoot(w15, index);
  __ CompareAndBranch(kNotEqual, value, Operand(w15), target);
}

void BaselineAssembler::JumpIfSmi(Register value, Label* target,
                                  Label::Distance) {
  __ CheckSmi(value);
  __ BranchIf(target);
}

void BaselineAssembler::JumpIfNotSmi(Register value, Label* target,
                                     Label::Distance) {
  __ PushRegisterLocal(value);
  __ I32Const(kSmiTagMask);
  __ emit_op(WasmByte::kI32And);
  __ BranchIf(target);
}

void BaselineAssembler::JumpIfImmediate(Condition cc, Register left, int right,
                                        Label* target,
                                        Label::Distance distance) {
  JumpIf(cc, left, Operand(right), target, distance);
}

void BaselineAssembler::TestAndBranch(Register value, int mask, Condition cc,
                                      Label* target, Label::Distance) {
  DCHECK(cc == kZero || cc == kNotZero);
  __ PushRegisterLocal(value);
  __ I32Const(mask);
  __ emit_op(WasmByte::kI32And);
  if (cc == kZero) __ emit_op(WasmByte::kI32Eqz);
  __ BranchIf(target);
}

void BaselineAssembler::JumpIf(Condition cc, Register lhs, const Operand& rhs,
                               Label* target, Label::Distance) {
  __ CompareAndBranch(cc, lhs, rhs, target);
}

void BaselineAssembler::JumpIfObjectTypeFast(Condition cc, Register object,
                                             InstanceType instance_type,
                                             Label* target,
                                             Label::Distance distance) {
  ScratchRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  JumpIfObjectType(cc, object, instance_type, scratch, target, distance);
}

void BaselineAssembler::JumpIfObjectType(Condition cc, Register object,
                                         InstanceType instance_type,
                                         Register map, Label* target,
                                         Label::Distance) {
  ScratchRegisterScope temps(this);
  Register type = temps.AcquireScratch();
  __ LoadMap(map, object);
  __ Load(type, map, offsetof(Map, instance_type_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
  JumpIf(cc, type, Operand(static_cast<int32_t>(instance_type)), target);
}

void BaselineAssembler::JumpIfInstanceType(Condition cc, Register map,
                                           InstanceType instance_type,
                                           Label* target, Label::Distance) {
  ScratchRegisterScope temps(this);
  Register type = temps.AcquireScratch();
  if (v8_flags.debug_code) {
    __ AssertMap(map);
  }
  __ Load(type, map, offsetof(Map, instance_type_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
  JumpIf(cc, type, Operand(static_cast<int32_t>(instance_type)), target);
}

void BaselineAssembler::JumpIfPointer(Condition cc, Register value,
                                      MemOperand operand, Label* target,
                                      Label::Distance) {
  ScratchRegisterScope temps(this);
  Register tmp = temps.AcquireScratch();
  __ LoadWord(tmp, operand);
  JumpIf(cc, value, Operand(tmp), target);
}

void BaselineAssembler::JumpIfSmi(Condition cc, Register value, Tagged<Smi> smi,
                                  Label* target, Label::Distance) {
  __ AssertSmi(value);
  JumpIf(cc, value, Operand(smi), target);
}

void BaselineAssembler::JumpIfSmi(Condition cc, Register lhs, Register rhs,
                                  Label* target, Label::Distance) {
  __ AssertSmi(lhs);
  __ AssertSmi(rhs);
  JumpIf(cc, lhs, Operand(rhs), target);
}

void BaselineAssembler::JumpIfTagged(Condition cc, Register value,
                                     MemOperand operand, Label* target,
                                     Label::Distance) {
  ScratchRegisterScope temps(this);
  Register tmp = temps.AcquireScratch();
  __ LoadWord(tmp, operand);
  JumpIf(cc, value, Operand(tmp), target);
}

void BaselineAssembler::JumpIfTagged(Condition cc, MemOperand operand,
                                     Register value, Label* target,
                                     Label::Distance) {
  ScratchRegisterScope temps(this);
  Register tmp = temps.AcquireScratch();
  __ LoadWord(tmp, operand);
  JumpIf(cc, tmp, Operand(value), target);
}

void BaselineAssembler::JumpIfByte(Condition cc, Register value, int32_t byte,
                                   Label* target, Label::Distance) {
  JumpIf(cc, value, Operand(byte), target);
}

void BaselineAssembler::Move(interpreter::Register output, Register source) {
  Move(RegisterFrameOperand(output), source);
}

void BaselineAssembler::Move(Register output, Tagged<TaggedIndex> value) {
  __ Move(output, static_cast<int32_t>(value.ptr()));
}

void BaselineAssembler::Move(MemOperand output, Register source) {
  __ StoreWord(output, source);
}

void BaselineAssembler::Move(Register output, ExternalReference reference) {
  __ LoadAddress(output, reference);
}

void BaselineAssembler::Move(Register output, Handle<HeapObject> value) {
  __ Move(output, value);
}

void BaselineAssembler::Move(Register output, int32_t value) {
  __ Move(output, value);
}

void BaselineAssembler::MoveMaybeSmi(Register output, Register source) {
  __ Move(output, source);
}

void BaselineAssembler::MoveSmi(Register output, Register source) {
  __ Move(output, source);
}

void BaselineAssembler::CallBuiltin(Builtin builtin) {
  __ PushBuiltinArgs(builtin);
  __ CallBuiltin(builtin);
  __ PopResultToRegister(kReturnRegister0);
  if (Builtins::CallInterfaceDescriptorFor(builtin).GetReturnCount() > 1) {
    __ GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
    __ PopResultToRegister(kReturnRegister1);
  }
}

void BaselineAssembler::TailCallBuiltin(Builtin builtin) {
  __ ReleaseHostFrame();
  __ PushBuiltinArgs(builtin);
  __ TailCallBuiltin(builtin);
}

namespace detail {

template <typename Arg>
inline Register ToRegister(BaselineAssembler* basm,
                           BaselineAssembler::ScratchRegisterScope* scope,
                           Arg arg) {
  Register reg = scope->AcquireScratch();
  basm->Move(reg, arg);
  return reg;
}

inline Register ToRegister(BaselineAssembler* basm,
                           BaselineAssembler::ScratchRegisterScope* scope,
                           Register reg) {
  return reg;
}

template <typename... Args>
struct PushAllHelper;

template <>
struct PushAllHelper<> {
  static int Push(BaselineAssembler* basm) { return 0; }
  static int PushReverse(BaselineAssembler* basm) { return 0; }
};

template <typename Arg>
struct PushAllHelper<Arg> {
  static int Push(BaselineAssembler* basm, Arg arg) {
    BaselineAssembler::ScratchRegisterScope scope(basm);
    basm->masm()->PushWord(ToRegister(basm, &scope, arg));
    return 1;
  }
  static int PushReverse(BaselineAssembler* basm, Arg arg) {
    return Push(basm, arg);
  }
};

template <typename Arg, typename... Args>
struct PushAllHelper<Arg, Args...> {
  static int Push(BaselineAssembler* basm, Arg arg, Args... args) {
    PushAllHelper<Arg>::Push(basm, arg);
    return 1 + PushAllHelper<Args...>::Push(basm, args...);
  }
  static int PushReverse(BaselineAssembler* basm, Arg arg, Args... args) {
    int nargs = PushAllHelper<Args...>::PushReverse(basm, args...);
    PushAllHelper<Arg>::Push(basm, arg);
    return nargs + 1;
  }
};

template <>
struct PushAllHelper<interpreter::RegisterList> {
  static int Push(BaselineAssembler* basm, interpreter::RegisterList list) {
    const int count = list.register_count();
    if (count == 0) return 0;
    MacroAssembler* masm = basm->masm();
    masm->Move(w15, kStackPointerRegister);
    masm->SubImm(w15, w15, count * kSystemPointerSize);
    masm->Move(kStackPointerRegister, w15);
    for (int reg_index = 0; reg_index < count; ++reg_index) {
      masm->LoadWord(w14, basm->RegisterFrameOperand(list[reg_index]));
      masm->StoreWord(w15, (count - 1 - reg_index) * kSystemPointerSize, w14);
    }
    return count;
  }
  static int PushReverse(BaselineAssembler* basm,
                         interpreter::RegisterList list) {
    const int count = list.register_count();
    if (count == 0) return 0;
    MacroAssembler* masm = basm->masm();
    masm->Move(w15, kStackPointerRegister);
    masm->SubImm(w15, w15, count * kSystemPointerSize);
    masm->Move(kStackPointerRegister, w15);
    for (int reg_index = 0; reg_index < count; ++reg_index) {
      masm->LoadWord(w14, basm->RegisterFrameOperand(list[reg_index]));
      masm->StoreWord(w15, reg_index * kSystemPointerSize, w14);
    }
    return count;
  }
};

template <typename... T>
struct PopAllHelper;

template <>
struct PopAllHelper<> {
  static void Pop(BaselineAssembler* basm) {}
};

template <>
struct PopAllHelper<Register> {
  static void Pop(BaselineAssembler* basm, Register reg) {
    basm->masm()->PopWord(reg);
  }
};

template <typename... T>
struct PopAllHelper<Register, T...> {
  static void Pop(BaselineAssembler* basm, Register reg, T... tail) {
    PopAllHelper<Register>::Pop(basm, reg);
    PopAllHelper<T...>::Pop(basm, tail...);
  }
};

}

template <typename... T>
int BaselineAssembler::Push(T... vals) {
  return detail::PushAllHelper<T...>::Push(this, vals...);
}

template <typename... T>
void BaselineAssembler::PushReverse(T... vals) {
  detail::PushAllHelper<T...>::PushReverse(this, vals...);
}

template <typename... T>
void BaselineAssembler::Pop(T... registers) {
  detail::PopAllHelper<T...>::Pop(this, registers...);
}

void BaselineAssembler::LoadTaggedField(Register output, Register source,
                                        int offset) {
  __ LoadTaggedField(output, source, offset);
}

void BaselineAssembler::LoadTaggedSignedField(Register output, Register source,
                                              int offset) {
  __ LoadTaggedField(output, source, offset);
}

void BaselineAssembler::LoadTaggedSignedFieldAndUntag(Register output,
                                                      Register source,
                                                      int offset) {
  LoadTaggedSignedField(output, source, offset);
  SmiUntag(output);
}

void BaselineAssembler::LoadWord16FieldZeroExtend(Register output,
                                                  Register source, int offset) {
  __ Load(output, source, offset - kHeapObjectTag, WasmByte::kI32Load16U, 1);
}

void BaselineAssembler::LoadWord8Field(Register output, Register source,
                                       int offset) {
  __ Load(output, source, offset - kHeapObjectTag, WasmByte::kI32Load8U, 0);
}

void BaselineAssembler::StoreTaggedSignedField(Register target, int offset,
                                               Tagged<Smi> value) {
  const uint32_t memarg_offset =
      masm_->PushAddress(target, offset - kHeapObjectTag);
  masm_->I32Const(static_cast<int32_t>(value.ptr()));
  masm_->MemOp(WasmByte::kI32Store, 2, memarg_offset);
}

void BaselineAssembler::StoreTaggedFieldWithWriteBarrier(Register target,
                                                         int offset,
                                                         Register value) {
  DCHECK(!AreAliased(target, value));
  __ EmitRecordWriteField(target, offset, value);
}

void BaselineAssembler::StoreTaggedFieldNoWriteBarrier(Register target,
                                                       int offset,
                                                       Register value) {
  __ StoreWord(target, offset - kHeapObjectTag, value);
}

void BaselineAssembler::TryLoadOptimizedOsrCode(Register scratch_and_result,
                                                Register feedback_vector,
                                                FeedbackSlot slot,
                                                Label* on_result,
                                                Label::Distance) {
  Label fallthrough;
  LoadTaggedField(scratch_and_result, feedback_vector,
                  FeedbackVector::OffsetOfElementAt(slot.ToInt()));
  __ LoadWeakValue(scratch_and_result, scratch_and_result, &fallthrough);
  {
    ScratchRegisterScope temps(this);
    __ LoadTaggedField(scratch_and_result, scratch_and_result,
                       offsetof(CodeWrapper, code_));
    Register scratch = temps.AcquireScratch();
    __ TestCodeIsMarkedForDeoptimization(scratch_and_result, scratch);
    __ emit_op(WasmByte::kI32Eqz);
    __ BranchIf(on_result);
    __ Move(scratch, static_cast<int32_t>(kClearedWeakHeapObjectLower32));
    StoreTaggedFieldNoWriteBarrier(
        feedback_vector, FeedbackVector::OffsetOfElementAt(slot.ToInt()),
        scratch);
  }
  __ bind(&fallthrough);
  Move(scratch_and_result, 0);
}

void BaselineAssembler::AddToInterruptBudgetAndJumpIfNotExceeded(
    int32_t weight, Label* skip_interrupt_label) {
  ScratchRegisterScope scratch_scope(this);
  Register feedback_cell = scratch_scope.AcquireScratch();
  LoadFeedbackCell(feedback_cell);
  Register interrupt_budget = scratch_scope.AcquireScratch();
  __ LoadWord(interrupt_budget, feedback_cell,
              offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag);
  __ AddImm(interrupt_budget, interrupt_budget, weight);
  __ StoreWord(feedback_cell,
               offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag,
               interrupt_budget);
  if (skip_interrupt_label) {
    DCHECK_LT(weight, 0);
    __ CompareAndBranch(kGreaterThanEqual, interrupt_budget, Operand(0),
                        skip_interrupt_label);
  }
}

void BaselineAssembler::AddToInterruptBudgetAndJumpIfNotExceeded(
    Register weight, Label* skip_interrupt_label) {
  ScratchRegisterScope scratch_scope(this);
  Register feedback_cell = scratch_scope.AcquireScratch();
  LoadFeedbackCell(feedback_cell);
  Register interrupt_budget = scratch_scope.AcquireScratch();
  __ LoadWord(interrupt_budget, feedback_cell,
              offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag);
  __ Add(interrupt_budget, interrupt_budget, weight);
  __ StoreWord(feedback_cell,
               offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag,
               interrupt_budget);
  if (skip_interrupt_label) {
    __ CompareAndBranch(kGreaterThanEqual, interrupt_budget, Operand(0),
                        skip_interrupt_label);
  }
}

void BaselineAssembler::LdaContextSlotNoCell(Register context, uint32_t index,
                                             uint32_t depth,
                                             CompressionMode compression_mode,
                                             Register output) {
  for (; depth > 0; --depth) {
    LoadTaggedField(context, context, Context::kPreviousOffset);
  }
  LoadTaggedField(output, context, Context::OffsetOfElementAt(index));
}

void BaselineAssembler::StaContextSlotNoCell(Register context, Register value,
                                             uint32_t index, uint32_t depth) {
  for (; depth > 0; --depth) {
    LoadTaggedField(context, context, Context::kPreviousOffset);
  }
  StoreTaggedFieldWithWriteBarrier(context, Context::OffsetOfElementAt(index),
                                   value);
}

void BaselineAssembler::LdaModuleVariable(Register context, int cell_index,
                                          uint32_t depth) {
  for (; depth > 0; --depth) {
    LoadTaggedField(context, context, Context::kPreviousOffset);
  }
  LoadTaggedField(context, context, Context::kExtensionOffset);
  if (cell_index > 0) {
    LoadTaggedField(context, context,
                    offsetof(SourceTextModule, regular_exports_));
    cell_index -= 1;
  } else {
    LoadTaggedField(context, context,
                    offsetof(SourceTextModule, regular_imports_));
    cell_index = -cell_index - 1;
  }
  LoadFixedArrayElement(context, context, cell_index);
  LoadTaggedField(kInterpreterAccumulatorRegister, context,
                  offsetof(Cell, maybe_value_));
}

void BaselineAssembler::StaModuleVariable(Register context, Register value,
                                          int cell_index, uint32_t depth) {
  for (; depth > 0; --depth) {
    LoadTaggedField(context, context, Context::kPreviousOffset);
  }
  LoadTaggedField(context, context, Context::kExtensionOffset);
  LoadTaggedField(context, context,
                  offsetof(SourceTextModule, regular_exports_));
  cell_index -= 1;
  LoadFixedArrayElement(context, context, cell_index);
  StoreTaggedFieldWithWriteBarrier(context, offsetof(Cell, maybe_value_),
                                   value);
}

void BaselineAssembler::IncrementSmi(MemOperand lhs) {
  ScratchRegisterScope temps(this);
  Register tmp = temps.AcquireScratch();
  __ LoadWord(tmp, lhs);
  __ AddImm(tmp, tmp, static_cast<int32_t>(Smi::FromInt(1).ptr()));
  __ StoreWord(lhs, tmp);
}

void BaselineAssembler::Word32And(Register output, Register lhs, int rhs) {
  __ PushRegisterLocal(lhs);
  __ I32Const(rhs);
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(output);
}

void BaselineAssembler::Switch(Register reg, int case_value_base,
                               Label** labels, int num_labels) {
  __ Switch(no_reg, reg, case_value_base, labels, num_labels);
}

#undef __

#define __ basm.

void BaselineAssembler::EmitReturn(MacroAssembler* masm) {
  BaselineAssembler basm(masm);

  Register weight = BaselineLeaveFrameDescriptor::WeightRegister();
  Register params_size = BaselineLeaveFrameDescriptor::ParamsSizeRegister();

  {
    ScratchRegisterScope scratch_scope(&basm);
    Register feedback_cell = scratch_scope.AcquireScratch();
    __ LoadFeedbackCell(feedback_cell);
    Register interrupt_budget = scratch_scope.AcquireScratch();
    masm->LoadWord(interrupt_budget, feedback_cell,
                   offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag);
    masm->Add(interrupt_budget, interrupt_budget, weight);
    masm->StoreWord(feedback_cell,
                    offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag,
                    interrupt_budget);
    masm->PushCondition(kLessThan, interrupt_budget, Operand(0));
    masm->RecordBranchHint(false);
    masm->If();
    masm->SmiTag(params_size);
    __ Push(params_size, kInterpreterAccumulatorRegister);
    __ LoadContext(kContextRegister);
    __ LoadFunction(kJSFunctionRegister);
    __ Push(kJSFunctionRegister);
    __ CallRuntime(Runtime::kBytecodeBudgetInterrupt_Sparkplug, 1);
    __ Pop(kInterpreterAccumulatorRegister, params_size);
    masm->SmiUntag(params_size);
    masm->End();
  }

  ScratchRegisterScope temps(&basm);
  Register actual_params_size = temps.AcquireScratch();
  __ Move(actual_params_size, MemOperand(kFramePointerRegister,
                                         StandardFrameConstants::kArgCOffset));
  masm->PushCondition(kLessThan, params_size, Operand(actual_params_size));
  masm->If();
  masm->Move(params_size, actual_params_size);
  masm->End();

  DCHECK_NE(params_size, w15);
  masm->PublishCallerPCFromFrame();
  masm->Move(w15, kFramePointerRegister);
  masm->LoadWord(kFramePointerRegister, w15, 0);
  masm->PushRegisterLocal(w15);
  masm->I32Const(kSystemPointerSize + kPCOnStackSize);
  masm->emit_op(WasmByte::kI32Add);
  masm->PushRegisterLocal(params_size);
  masm->I32Const(kSystemPointerSizeLog2);
  masm->emit_op(WasmByte::kI32Shl);
  masm->emit_op(WasmByte::kI32Add);
  masm->PopResultToRegister(kStackPointerRegister);
  masm->PushRegisterLocal(kReturnRegister0);
}

#undef __

inline void EnsureAccumulatorPreservedScope::AssertEqualToAccumulator(
    Register reg) {
  assembler_->masm()->PushCondition(kNotEqual, reg,
                                    Operand(kInterpreterAccumulatorRegister));
  assembler_->masm()->If();
  assembler_->masm()->Abort(AbortReason::kAccumulatorClobbered);
  assembler_->masm()->End();
}

}
}
}

#endif
