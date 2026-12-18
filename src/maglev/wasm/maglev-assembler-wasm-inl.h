// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_MAGLEV_WASM_MAGLEV_ASSEMBLER_WASM_INL_H_
#define V8_MAGLEV_WASM_MAGLEV_ASSEMBLER_WASM_INL_H_

#include <ranges>

#include "src/base/iterator.h"
#include "src/base/numbers/double.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/macro-assembler-inl.h"
#include "src/common/globals.h"
#include "src/compiler/compilation-dependencies.h"
#include "src/maglev/maglev-assembler.h"
#include "src/maglev/maglev-basic-block.h"
#include "src/maglev/maglev-code-gen-state.h"

namespace v8 {
namespace internal {
namespace maglev {

constexpr Condition ConditionForFloat64(Operation operation) {
  return ConditionFor(operation);
}

constexpr Condition ConditionForNaN() { return kOverflow; }

inline int ShiftFromScale(int n) {
  switch (n) {
    case 1:
      return 0;
    case 2:
      return 1;
    case 4:
      return 2;
    case 8:
      return 3;
    default:
      UNREACHABLE();
  }
}

class MaglevAssembler::TemporaryRegisterScope
    : public TemporaryRegisterScopeBase<TemporaryRegisterScope> {
  using Base = TemporaryRegisterScopeBase<TemporaryRegisterScope>;

 public:
  struct SavedData : public Base::SavedData {
    RegList available_scratch_;
    DoubleRegList available_fp_scratch_;
  };

  explicit TemporaryRegisterScope(MaglevAssembler* masm)
      : Base(masm),
        available_scratch_(prev_scope_ ? prev_scope_->available_scratch_
                                       : RegList{w14}),
        available_fp_scratch_(prev_scope_ ? prev_scope_->available_fp_scratch_
                                          : DoubleRegList{kScratchDoubleReg}) {}
  explicit TemporaryRegisterScope(MaglevAssembler* masm,
                                  const SavedData& saved_data)
      : Base(masm, saved_data),
        available_scratch_(saved_data.available_scratch_),
        available_fp_scratch_(saved_data.available_fp_scratch_) {}

  Register AcquireScratch() {
    if (!available_scratch_.is_empty()) {
      Register reg = available_scratch_.PopFirst();
      CHECK(!available_.has(reg));
      return reg;
    }
    return Acquire();
  }
  DoubleRegister AcquireScratchDouble() {
    if (!available_fp_scratch_.is_empty()) {
      DoubleRegister reg = available_fp_scratch_.PopFirst();
      CHECK(!available_double_.has(reg));
      return reg;
    }
    return AcquireDouble();
  }
  void IncludeScratch(Register reg) { available_scratch_.set(reg); }

  SavedData CopyForDefer() {
    return SavedData{
        CopyForDeferBase(),
        available_scratch_,
        available_fp_scratch_,
    };
  }

  void ResetToDefaultImpl() {
    available_scratch_ = RegList{w14};
    available_fp_scratch_ = DoubleRegList{kScratchDoubleReg};
  }

 private:
  RegList available_scratch_;
  DoubleRegList available_fp_scratch_;
};

inline MapCompare::MapCompare(MaglevAssembler* masm, Register object,
                              size_t map_count)
    : masm_(masm), object_(object), map_count_(map_count) {
  map_ = masm_->scratch_register_scope()->Acquire();
  masm_->LoadMap(map_, object_);
  USE(map_count_);
}

void MapCompare::Generate(Handle<Map> map, Condition cond, Label* if_true,
                          Label::Distance distance) {
  MaglevAssembler::TemporaryRegisterScope temps(masm_);
  Register temp = temps.AcquireScratch();
  masm_->Move(temp, map);
  masm_->CompareInt32AndJumpIf(map_, temp, cond, if_true, distance);
}

Register MapCompare::GetMap() { return map_; }

int MapCompare::TemporaryCount(size_t map_count) { return 1; }

namespace detail {

template <typename... Args>
struct PushAllHelper;

template <>
struct PushAllHelper<> {
  static void Push(MaglevAssembler* masm) {}
  static void PushReverse(MaglevAssembler* masm) {}
};

inline void PushInput(MaglevAssembler* masm, ConstInput input) {
  if (input.operand().IsConstant()) {
    MaglevAssembler::TemporaryRegisterScope temps(masm);
    Register scratch = temps.AcquireScratch();
    input.node()->LoadToRegister(masm, scratch);
    masm->Push(scratch);
  } else {
    const compiler::AllocatedOperand& operand =
        compiler::AllocatedOperand::cast(input.operand());
    if (operand.IsRegister()) {
      masm->Push(operand.GetRegister());
    } else {
      DCHECK(operand.IsStackSlot());
      MaglevAssembler::TemporaryRegisterScope temps(masm);
      Register scratch = temps.AcquireScratch();
      masm->LoadWord(scratch, masm->GetStackSlot(operand));
      masm->Push(scratch);
    }
  }
}

template <std::ranges::range Range, typename... Args>
inline void PushIterator(MaglevAssembler* masm, Range range, Args... args) {
  for (auto iter = range.begin(), end = range.end(); iter != end; ++iter) {
    masm->Push(*iter);
  }
  PushAllHelper<Args...>::Push(masm, args...);
}

template <typename T, typename... Args>
inline void PushIteratorReverse(MaglevAssembler* masm,
                                base::iterator_range<T> range, Args... args) {
  PushAllHelper<Args...>::PushReverse(masm, args...);
  for (const auto& item : base::Reversed(range)) {
    masm->Push(item);
  }
}

template <typename... Args>
struct PushAllHelper<Input, Args...> {
  static void Push(MaglevAssembler* masm, Input arg, Args... args) {
    PushInput(masm, arg);
    PushAllHelper<Args...>::Push(masm, args...);
  }
  static void PushReverse(MaglevAssembler* masm, Input arg, Args... args) {
    PushAllHelper<Args...>::PushReverse(masm, args...);
    PushInput(masm, arg);
  }
};

template <typename Arg, typename... Args>
struct PushAllHelper<Arg, Args...> {
  static void Push(MaglevAssembler* masm, Arg arg, Args... args) {
    if constexpr (is_iterator_range<Arg>::value || std::ranges::range<Arg>) {
      PushIterator(masm, arg, args...);
    } else {
      masm->MacroAssembler::Push(arg);
      PushAllHelper<Args...>::Push(masm, args...);
    }
  }
  static void PushReverse(MaglevAssembler* masm, Arg arg, Args... args) {
    if constexpr (is_iterator_range<Arg>::value) {
      PushIteratorReverse(masm, arg, args...);
    } else if constexpr (std::ranges::range<Arg>) {
      PushIteratorReverse(
          masm, base::make_iterator_range(arg.begin(), arg.end()), args...);
    } else {
      PushAllHelper<Args...>::PushReverse(masm, args...);
      masm->Push(arg);
    }
  }
};

template <typename T>
constexpr bool kIsWordSizedPushArg =
    std::is_same_v<std::decay_t<T>, Register> ||
    std::is_same_v<std::decay_t<T>, Tagged<Smi>> ||
    std::is_same_v<std::decay_t<T>, Tagged<TaggedIndex>> ||
    std::is_same_v<std::decay_t<T>, Input> ||
    std::is_same_v<std::decay_t<T>, ConstInput> ||
    std::is_convertible_v<std::decay_t<T>, Handle<HeapObject>>;

inline bool CanBatchPushArg(Register r) { return r != kStackPointerRegister; }
inline bool CanBatchPushArg(Tagged<Smi>) { return true; }
inline bool CanBatchPushArg(Tagged<TaggedIndex>) { return true; }
inline bool CanBatchPushArg(ConstInput input) {
  if (input.operand().IsConstant()) return true;
  const compiler::AllocatedOperand& operand =
      compiler::AllocatedOperand::cast(input.operand());
  return !operand.IsRegister() || operand.GetRegister() != kStackPointerRegister;
}
template <typename U>
inline bool CanBatchPushArg(Handle<U>) {
  return true;
}

inline bool IsDirectW15PushArg(Register r) {
  return r != kStackPointerRegister && r != w15;
}
inline bool IsDirectW15PushArg(Tagged<Smi>) { return true; }
inline bool IsDirectW15PushArg(Tagged<TaggedIndex>) { return true; }
inline bool IsDirectW15PushArg(ConstInput input) {
  if (input.operand().IsConstant()) return false;
  const compiler::AllocatedOperand& operand =
      compiler::AllocatedOperand::cast(input.operand());
  if (operand.IsRegister()) {
    Register r = operand.GetRegister();
    return r != kStackPointerRegister && r != w15;
  }
  DCHECK(operand.IsStackSlot());
  return true;
}
template <typename U>
inline bool IsDirectW15PushArg(Handle<U>) {
  return false;
}

inline void EmitDirectPushValue(MaglevAssembler* masm, Register r) {
  masm->PushRegisterLocal(r);
}
inline void EmitDirectPushValue(MaglevAssembler* masm, Tagged<Smi> smi) {
  masm->I32Const(static_cast<int32_t>(smi.ptr()));
}
inline void EmitDirectPushValue(MaglevAssembler* masm,
                                Tagged<TaggedIndex> value) {
  masm->I32Const(static_cast<int32_t>(value.ptr()));
}
inline void EmitDirectPushValue(MaglevAssembler* masm, ConstInput input) {
  const compiler::AllocatedOperand& operand =
      compiler::AllocatedOperand::cast(input.operand());
  if (operand.IsRegister()) {
    masm->PushRegisterLocal(operand.GetRegister());
  } else {
    DCHECK(operand.IsStackSlot());
    MemOperand slot = masm->GetStackSlot(operand);
    DCHECK(!slot.has_index());
    masm->MemOp(WasmByte::kI32Load, 2,
                masm->PushAddress(slot.base(), slot.offset()));
  }
}
template <typename U>
inline void EmitDirectPushValue(MaglevAssembler*, Handle<U>) {
  UNREACHABLE();
}

inline void StoreBatchedPushArg(MaglevAssembler* masm, uint32_t offset,
                                Register r) {
  masm->PushRegisterLocal(kStackPointerRegister);
  masm->PushRegisterLocal(r);
  masm->MemOp(WasmByte::kI32Store, 2, offset);
}
inline void StoreBatchedPushArg(MaglevAssembler* masm, uint32_t offset,
                                Tagged<Smi> smi) {
  masm->PushRegisterLocal(kStackPointerRegister);
  masm->I32Const(static_cast<int32_t>(smi.ptr()));
  masm->MemOp(WasmByte::kI32Store, 2, offset);
}
inline void StoreBatchedPushArg(MaglevAssembler* masm, uint32_t offset,
                                Tagged<TaggedIndex> value) {
  masm->PushRegisterLocal(kStackPointerRegister);
  masm->I32Const(static_cast<int32_t>(value.ptr()));
  masm->MemOp(WasmByte::kI32Store, 2, offset);
}
template <typename U>
inline void StoreBatchedPushArg(MaglevAssembler* masm, uint32_t offset,
                                Handle<U> object) {
  masm->Move(w15, Handle<HeapObject>(object));
  masm->PushRegisterLocal(kStackPointerRegister);
  masm->PushRegisterLocal(w15);
  masm->MemOp(WasmByte::kI32Store, 2, offset);
}
inline void StoreBatchedPushArg(MaglevAssembler* masm, uint32_t offset,
                                ConstInput input) {
  if (input.operand().IsConstant()) {
    MaglevAssembler::TemporaryRegisterScope temps(masm);
    Register scratch = temps.AcquireScratch();
    input.node()->LoadToRegister(masm, scratch);
    masm->PushRegisterLocal(kStackPointerRegister);
    masm->PushRegisterLocal(scratch);
    masm->MemOp(WasmByte::kI32Store, 2, offset);
  } else {
    const compiler::AllocatedOperand& operand =
        compiler::AllocatedOperand::cast(input.operand());
    if (operand.IsRegister()) {
      masm->PushRegisterLocal(kStackPointerRegister);
      masm->PushRegisterLocal(operand.GetRegister());
      masm->MemOp(WasmByte::kI32Store, 2, offset);
    } else {
      DCHECK(operand.IsStackSlot());
      MemOperand slot = masm->GetStackSlot(operand);
      DCHECK(!slot.has_index());
      masm->PushRegisterLocal(kStackPointerRegister);
      masm->MemOp(WasmByte::kI32Load, 2,
                  masm->PushAddress(slot.base(), slot.offset()));
      masm->MemOp(WasmByte::kI32Store, 2, offset);
    }
  }
}

template <bool kReverse, typename... Args, size_t... Indices>
inline void EmitBatchedPushImpl(MaglevAssembler* masm,
                                std::index_sequence<Indices...>,
                                Args... args) {
  constexpr uint32_t kCount = sizeof...(Args);
  constexpr uint32_t kBytes = kCount * kSystemPointerSize;
  const bool all_direct = (IsDirectW15PushArg(args) && ...);
  if (all_direct) {
    masm->PushRegisterLocal(kStackPointerRegister);
    masm->I32Const(static_cast<int32_t>(kBytes));
    masm->emit_op(WasmByte::kI32Sub);
    masm->TeeRegisterLocal(w15);
    masm->PopResultToRegister(kStackPointerRegister);
    ((masm->PushRegisterLocal(w15), EmitDirectPushValue(masm, args),
      masm->MemOp(
          WasmByte::kI32Store, 2,
          static_cast<uint32_t>((kReverse ? Indices : (kCount - 1 - Indices)) *
                                kSystemPointerSize))),
     ...);
    return;
  }
  masm->SubImm(kStackPointerRegister, kStackPointerRegister,
               static_cast<int32_t>(kBytes));
  (StoreBatchedPushArg(
       masm,
       static_cast<uint32_t>((kReverse ? Indices : (kCount - 1 - Indices)) *
                             kSystemPointerSize),
       args),
   ...);
}

}  // namespace detail

template <typename... T>
void MaglevAssembler::Push(T... vals) {
  if constexpr (sizeof...(T) >= 2 && (detail::kIsWordSizedPushArg<T> && ...)) {
    if ((detail::CanBatchPushArg(vals) && ...)) {
      detail::EmitBatchedPushImpl<false>(
          this, std::make_index_sequence<sizeof...(T)>{}, vals...);
      return;
    }
  }
  detail::PushAllHelper<T...>::Push(this, vals...);
}

template <typename... T>
void MaglevAssembler::PushReverse(T... vals) {
  if constexpr (sizeof...(T) >= 2 && (detail::kIsWordSizedPushArg<T> && ...)) {
    if ((detail::CanBatchPushArg(vals) && ...)) {
      detail::EmitBatchedPushImpl<true>(
          this, std::make_index_sequence<sizeof...(T)>{}, vals...);
      return;
    }
  }
  detail::PushAllHelper<T...>::PushReverse(this, vals...);
}

inline void MaglevAssembler::BindJumpTarget(Label* label) { bind(label); }

inline void MaglevAssembler::BindBlock(BasicBlock* block) {
  if (structured_maglev_active()) {
    BeginStructuredMaglevBlock(block->label());
  }
  bind(block->label());
}

inline Condition MaglevAssembler::TrySmiTagInt32(Register dst, Register src) {
  static_assert(!SmiValuesAre32Bits());
  PushRegisterLocal(src);
  I32Const(1);
  emit_op(WasmByte::kI32Shl);
  PopResultToRegister(w15);
  PushRegisterLocal(w15);
  I32Const(1);
  emit_op(WasmByte::kI32ShrS);
  PushRegisterLocal(src);
  emit_op(WasmByte::kI32Ne);
  PopMaglevFlag();
  Move(dst, w15);
  return kNoOverflow;
}

inline void MaglevAssembler::CheckInt32IsSmi(Register obj, Label* fail,
                                             Register scratch) {
  static_assert(!SmiValuesAre32Bits());
  PushRegisterLocal(obj);
  I32Const(1);
  emit_op(WasmByte::kI32Shl);
  I32Const(1);
  emit_op(WasmByte::kI32ShrS);
  PushRegisterLocal(obj);
  emit_op(WasmByte::kI32Ne);
  BranchIf(fail);
}

inline void MaglevAssembler::SmiAddConstant(Register dst, Register src,
                                            int value, Label* fail,
                                            Label::Distance distance) {
  static_assert(!SmiValuesAre32Bits());
  AssertSmi(src);
  if (value == 0) {
    Move(dst, src);
    return;
  }
  const int32_t smi_imm = static_cast<int32_t>(Smi::FromInt(value).ptr());
  PushRegisterLocal(src);
  I32Const(smi_imm);
  emit_op(WasmByte::kI32Add);
  TeeRegisterLocal(w15);
  PushRegisterLocal(src);
  emit_op(smi_imm > 0 ? WasmByte::kI32LtS : WasmByte::kI32GtS);
  BranchIfUnlikely(fail);
  Move(dst, w15);
}

inline void MaglevAssembler::SmiSubConstant(Register dst, Register src,
                                            int value, Label* fail,
                                            Label::Distance distance) {
  static_assert(!SmiValuesAre32Bits());
  AssertSmi(src);
  if (value == 0) {
    Move(dst, src);
    return;
  }
  const int32_t smi_imm = static_cast<int32_t>(Smi::FromInt(value).ptr());
  PushRegisterLocal(src);
  I32Const(smi_imm);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PushRegisterLocal(src);
  emit_op(smi_imm > 0 ? WasmByte::kI32GtS : WasmByte::kI32LtS);
  BranchIfUnlikely(fail);
  Move(dst, w15);
}

inline void MaglevAssembler::MoveHeapNumber(Register dst, double value) {
  MoveNumber(dst, value);
}

inline Condition MaglevAssembler::IsRootConstant(Input input,
                                                 RootIndex root_index) {
  if (input.operand().IsRegister()) {
    CompareRoot(ToRegister(input), root_index);
  } else {
    DCHECK(input.operand().IsStackSlot());
    TemporaryRegisterScope temps(this);
    Register scratch = temps.AcquireScratch();
    LoadWord(scratch, ToMemOperand(input.operand()));
    CompareRoot(scratch, root_index);
  }
  return kEqual;
}

inline MemOperand MaglevAssembler::StackSlotOperand(StackSlot slot) {
  return MemOperand(kFramePointerRegister, slot.index);
}

inline Register MaglevAssembler::GetFramePointer() {
  return kFramePointerRegister;
}

inline MemOperand MaglevAssembler::GetStackSlot(
    const compiler::AllocatedOperand& operand) {
  return MemOperand(kFramePointerRegister,
                    GetFramePointerOffsetForStackSlot(operand));
}

inline MemOperand MaglevAssembler::ToMemOperand(
    const compiler::InstructionOperand& operand) {
  return GetStackSlot(compiler::AllocatedOperand::cast(operand));
}

inline void MaglevAssembler::BuildTypedArrayDataPointer(Register data_pointer,
                                                        Register object) {
  DCHECK_NE(data_pointer, object);
  LoadWord(data_pointer,
           FieldMemOperand(object, offsetof(JSTypedArray, external_pointer_)));
  if (JSTypedArray::kMaxSizeInHeap == 0) return;
  TemporaryRegisterScope temps(this);
  Register base = temps.AcquireScratch();
  LoadWord(base,
           FieldMemOperand(object, offsetof(JSTypedArray, base_pointer_)));
  Add(data_pointer, data_pointer, base);
}

inline MemOperand MaglevAssembler::TypedArrayElementOperand(
    Register data_pointer, Register index, int element_size) {
  return MemOperand(data_pointer, index, 0, ShiftFromScale(element_size));
}

inline void MaglevAssembler::StoreDataViewElement(Register value,
                                                  Register data_pointer,
                                                  Register index,
                                                  int element_size) {
  MemOperand element_address(data_pointer, index);
  StoreField(element_address, value, element_size);
}

inline void MaglevAssembler::LoadDataViewElement(Register result,
                                                 Register data_pointer,
                                                 Register index,
                                                 int element_size) {
  MemOperand element_address(data_pointer, index);
  LoadSignedField(result, element_address, element_size);
}

inline void MaglevAssembler::LoadTaggedFieldByIndex(Register result,
                                                    Register object,
                                                    Register index, int scale,
                                                    int offset) {
  MemOp(WasmByte::kI32Load, 2,
        PushScaledAddress(object, index, ShiftFromScale(scale),
                          offset - kHeapObjectTag));
  PopResultToRegister(result);
}

inline void MaglevAssembler::LoadBoundedSizeFromObject(Register result,
                                                       Register object,
                                                       int offset) {
  Move(result, FieldMemOperand(object, offset));
}

inline void MaglevAssembler::LoadExternalPointerField(Register result,
                                                      MemOperand operand) {
  Move(result, operand);
}

inline void MaglevAssembler::LoadFixedArrayElement(Register result,
                                                   Register array,
                                                   Register index) {
  if (v8_flags.debug_code) {
    AssertObjectTypeInRange(array, FIRST_FIXED_ARRAY_TYPE,
                            LAST_FIXED_ARRAY_TYPE,
                            AbortReason::kUnexpectedValue);
    CompareInt32AndAssert(index, 0, kUnsignedGreaterThanEqual,
                          AbortReason::kUnexpectedNegativeValue);
  }
  LoadTaggedFieldByIndex(result, array, index, kTaggedSize,
                         OFFSET_OF_DATA_START(FixedArray));
}

inline void MaglevAssembler::LoadFixedArrayElementWithoutDecompressing(
    Register result, Register array, Register index) {
  LoadFixedArrayElement(result, array, index);
}

inline void MaglevAssembler::LoadFixedDoubleArrayElement(DoubleRegister result,
                                                         Register array,
                                                         Register index) {
  if (v8_flags.debug_code) {
    AssertObjectType(array, FIXED_DOUBLE_ARRAY_TYPE,
                     AbortReason::kUnexpectedValue);
    CompareInt32AndAssert(index, 0, kUnsignedGreaterThanEqual,
                          AbortReason::kUnexpectedNegativeValue);
  }
  MemOp(WasmByte::kF64Load, 3,
        PushScaledAddress(array, index, kDoubleSizeLog2,
                          OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag));
  PopResultToDoubleRegister(result);
}

inline void MaglevAssembler::StoreFixedDoubleArrayElement(
    Register array, Register index, DoubleRegister value) {
  const uint32_t memarg_offset = PushScaledAddress(
      array, index, kDoubleSizeLog2,
      OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  PushDoubleRegisterLocal(value);
  MemOp(WasmByte::kF64Store, 3, memarg_offset);
}

inline void MaglevAssembler::LoadSignedField(Register result,
                                             MemOperand operand, int size) {
  if (size == 1) {
    Load(result, operand, WasmByte::kI32Load8S, 0);
  } else if (size == 2) {
    Load(result, operand, WasmByte::kI32Load16S, 1);
  } else {
    DCHECK_EQ(size, 4);
    LoadWord(result, operand);
  }
}

inline void MaglevAssembler::LoadUnsignedField(Register result,
                                               MemOperand operand, int size) {
  if (size == 1) {
    Load(result, operand, WasmByte::kI32Load8U, 0);
  } else if (size == 2) {
    Load(result, operand, WasmByte::kI32Load16U, 1);
  } else {
    DCHECK_EQ(size, 4);
    LoadWord(result, operand);
  }
}

inline void MaglevAssembler::SetSlotAddressForTaggedField(Register slot_reg,
                                                          Register object,
                                                          int offset) {
  AddImm(slot_reg, object, offset - kHeapObjectTag);
}

inline void MaglevAssembler::SetSlotAddressForFixedArrayElement(
    Register slot_reg, Register object, Register index) {
  CalcScaledAddress(slot_reg, object, index, kTaggedSizeLog2);
  AddImm(slot_reg, slot_reg, OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
}

inline void MaglevAssembler::StoreTaggedFieldNoWriteBarrier(Register object,
                                                            int offset,
                                                            Register value) {
  StoreWord(FieldMemOperand(object, offset), value);
}

inline void MaglevAssembler::StoreFixedArrayElementNoWriteBarrier(
    Register array, Register index, Register value) {
  const uint32_t memarg_offset = PushScaledAddress(
      array, index, kTaggedSizeLog2,
      OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  PushRegisterLocal(value);
  MemOp(WasmByte::kI32Store, 2, memarg_offset);
}

inline void MaglevAssembler::StoreTaggedSignedField(Register object, int offset,
                                                    Register value) {
  AssertSmi(value);
  StoreWord(FieldMemOperand(object, offset), value);
}

inline void MaglevAssembler::StoreTaggedSignedField(Register object, int offset,
                                                    Tagged<Smi> value) {
  const uint32_t memarg_offset = PushAddress(object, offset - kHeapObjectTag);
  I32Const(static_cast<int32_t>(value.ptr()));
  MemOp(WasmByte::kI32Store, 2, memarg_offset);
}

inline void MaglevAssembler::StoreInt32Field(Register object, int offset,
                                             int32_t value) {
  const uint32_t memarg_offset = PushAddress(object, offset - kHeapObjectTag);
  I32Const(value);
  MemOp(WasmByte::kI32Store, 2, memarg_offset);
}

inline void MaglevAssembler::StoreField(MemOperand operand, Register value,
                                        int size) {
  DCHECK(size == 1 || size == 2 || size == 4);
  if (size == 1) {
    Store(operand, value, WasmByte::kI32Store8, 0);
  } else if (size == 2) {
    Store(operand, value, WasmByte::kI32Store16, 1);
  } else {
    StoreWord(operand, value);
  }
}

inline void MaglevAssembler::ReverseByteOrder(Register value, int size) {
  if (size == 2) {
    PushRegisterLocal(value);
    I32Const(24);
    emit_op(WasmByte::kI32Shl);
    I32Const(16);
    emit_op(WasmByte::kI32ShrS);
    PushRegisterLocal(value);
    I32Const(8);
    emit_op(WasmByte::kI32ShrU);
    I32Const(0x00ff);
    emit_op(WasmByte::kI32And);
    emit_op(WasmByte::kI32Or);
    PopResultToRegister(value);
  } else if (size == 4) {
    PushRegisterLocal(value);
    I32Const(8);
    emit_op(WasmByte::kI32Rotr);
    I32Const(static_cast<int32_t>(0xff00ff00u));
    emit_op(WasmByte::kI32And);
    PushRegisterLocal(value);
    I32Const(8);
    emit_op(WasmByte::kI32Rotl);
    I32Const(0x00ff00ff);
    emit_op(WasmByte::kI32And);
    emit_op(WasmByte::kI32Or);
    PopResultToRegister(value);
  } else {
    DCHECK_EQ(size, 1);
  }
}

inline void MaglevAssembler::IncrementInt32(Register reg) {
  AddImm(reg, reg, 1);
}

inline void MaglevAssembler::DecrementInt32(Register reg) {
  SubImm(reg, reg, 1);
}

inline void MaglevAssembler::AddInt32(Register reg, int amount) {
  AddImm(reg, reg, amount);
}

inline void MaglevAssembler::AddInt32(Register reg, Register other) {
  Add(reg, reg, other);
}

inline void MaglevAssembler::AddInt32(Register dst, Register src, int amount) {
  AddImm(dst, src, amount);
}

inline void MaglevAssembler::AndInt32(Register reg, int mask) {
  AndInt32(reg, reg, mask);
}

inline void MaglevAssembler::AndInt32(Register dst, Register src, int mask) {
  PushRegisterLocal(src);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  PopResultToRegister(dst);
}

inline void MaglevAssembler::OrInt32(Register reg, int mask) {
  PushRegisterLocal(reg);
  I32Const(mask);
  emit_op(WasmByte::kI32Or);
  PopResultToRegister(reg);
}

inline void MaglevAssembler::AndInt32(Register reg, Register other) {
  Binop(reg, reg, other, WasmByte::kI32And);
}

inline void MaglevAssembler::OrInt32(Register reg, Register other) {
  Binop(reg, reg, other, WasmByte::kI32Or);
}

inline void MaglevAssembler::ShiftLeft(Register reg, int amount) {
  PushRegisterLocal(reg);
  I32Const(amount);
  emit_op(WasmByte::kI32Shl);
  PopResultToRegister(reg);
}

inline void MaglevAssembler::ShiftRightLogical32(Register dst, int32_t value) {
  ShiftRightLogical32(dst, dst, value);
}

inline void MaglevAssembler::ShiftRightLogical32(Register dst, Register src,
                                                 int32_t value) {
  PushRegisterLocal(src);
  I32Const(value);
  emit_op(WasmByte::kI32ShrU);
  PopResultToRegister(dst);
}

inline void MaglevAssembler::SubInt32(Register dst, Register src) {
  Sub(dst, dst, src);
}

inline void MaglevAssembler::SubInt32(Register dst, Register src1,
                                      Register src2) {
  Sub(dst, src1, src2);
}

inline void MaglevAssembler::LoadBitsFromWord32(Register dst, Register src,
                                                int width, int shift) {
  PushRegisterLocal(src);
  if (shift != 0) {
    I32Const(shift);
    emit_op(WasmByte::kI32ShrU);
  }
  if (width < 32) {
    I32Const((1 << width) - 1);
    emit_op(WasmByte::kI32And);
  }
  PopResultToRegister(dst);
}

inline void MaglevAssembler::IncrementAddress(Register reg, int32_t delta) {
  AddImm(reg, reg, delta);
}

inline void MaglevAssembler::LoadAddress(Register dst, MemOperand location) {
  if (!location.has_index()) {
    AddImm(dst, location.base(), location.offset());
    return;
  }
  CalcScaledAddress(dst, location.base(), location.index(), location.shift());
  if (location.offset() != 0) AddImm(dst, dst, location.offset());
}

inline void MaglevAssembler::MakeWeak(Register dst, Register src) {
  PushRegisterLocal(src);
  I32Const(kWeakHeapObjectTag);
  emit_op(WasmByte::kI32Or);
  PopResultToRegister(dst);
}

inline void MaglevAssembler::EmitEnterExitFrame(int extra_slots,
                                                StackFrame::Type frame_type,
                                                Register scratch) {
  EnterFrame(frame_type);
  if (extra_slots > 0) {
    AllocateStackSpace(extra_slots * kSystemPointerSize);
  }
}

inline void MaglevAssembler::Move(StackSlot dst, Register src) {
  StoreWord(StackSlotOperand(dst), src);
}
inline void MaglevAssembler::Move(StackSlot dst, DoubleRegister src) {
  StoreFp(StackSlotOperand(dst), src, WasmByte::kF64Store, 3);
}
inline void MaglevAssembler::Move(Register dst, StackSlot src) {
  LoadWord(dst, StackSlotOperand(src));
}
inline void MaglevAssembler::Move(DoubleRegister dst, StackSlot src) {
  LoadFp(dst, StackSlotOperand(src), WasmByte::kF64Load, 3);
}
inline void MaglevAssembler::Move(MemOperand dst, Register src) {
  StoreWord(dst, src);
}
inline void MaglevAssembler::Move(Register dst, MemOperand src) {
  LoadWord(dst, src);
}
inline void MaglevAssembler::Move(DoubleRegister dst, DoubleRegister src) {
  MacroAssembler::Move(dst, src);
}
inline void MaglevAssembler::Move(Register dst, Tagged<Smi> src) {
  MacroAssembler::Move(dst, src);
}
inline void MaglevAssembler::Move(Register dst, ExternalReference src) {
  MacroAssembler::Move(dst, src);
}
inline void MaglevAssembler::Move(Register dst, Register src) {
  MacroAssembler::Move(dst, src);
}
inline void MaglevAssembler::Move(Register dst, Tagged<TaggedIndex> i) {
  MacroAssembler::Move(dst, static_cast<int32_t>(i.ptr()));
}
inline void MaglevAssembler::Move(Register dst, int32_t i) {
  MacroAssembler::Move(dst, i);
}
inline void MaglevAssembler::Move(Register dst, uint32_t i) {
  MacroAssembler::Move(dst, static_cast<int32_t>(i));
}
inline void MaglevAssembler::Move(Register dst, intptr_t p) {
  if constexpr (kSystemPointerSize == kInt64Size) {
    MacroAssembler::Move(dst, static_cast<int64_t>(p));
  } else {
    MacroAssembler::Move(dst, static_cast<int32_t>(p));
  }
}
inline void MaglevAssembler::Move(DoubleRegister dst, double n) {
  LoadDoubleLiteral(dst, base::Double(n));
}
inline void MaglevAssembler::Move(DoubleRegister dst, Float64 n) {
  LoadDoubleLiteral(dst, base::Double(n.get_bits()));
}
inline void MaglevAssembler::Move(Register dst, Handle<HeapObject> obj) {
  MacroAssembler::Move(dst, obj);
}
inline void MaglevAssembler::MoveTagged(Register dst, Handle<HeapObject> obj) {
  Move(dst, obj);
}

inline void MaglevAssembler::LoadInt32(Register dst, MemOperand src) {
  LoadWord(dst, src);
}

inline void MaglevAssembler::StoreInt32(MemOperand dst, Register src) {
  StoreWord(dst, src);
}

inline void MaglevAssembler::LoadFloat32(DoubleRegister dst, MemOperand src) {
  const uint32_t memarg_offset =
      src.has_index() ? PushScaledAddress(src.base(), src.index(), src.shift(),
                                          src.offset())
                      : PushAddress(src.base(), src.offset());
  MemOp(WasmByte::kF32Load, 2, memarg_offset);
  emit_op(WasmByte::kF64PromoteF32);
  PopResultToDoubleRegister(dst);
}

inline void MaglevAssembler::StoreFloat32(MemOperand dst, DoubleRegister src) {
  const uint32_t memarg_offset =
      dst.has_index() ? PushScaledAddress(dst.base(), dst.index(), dst.shift(),
                                          dst.offset())
                      : PushAddress(dst.base(), dst.offset());
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kF32DemoteF64);
  MemOp(WasmByte::kF32Store, 2, memarg_offset);
}

inline void MaglevAssembler::LoadFloat64(DoubleRegister dst, MemOperand src) {
  LoadFp(dst, src, WasmByte::kF64Load, 3);
}

inline void MaglevAssembler::StoreFloat64(MemOperand dst, DoubleRegister src) {
  StoreFp(dst, src, WasmByte::kF64Store, 3);
}

inline void MaglevAssembler::LoadUnalignedFloat64(DoubleRegister dst,
                                                  Register base,
                                                  Register index) {
  LoadFp(dst, MemOperand(base, index), WasmByte::kF64Load, 0);
}

inline void MaglevAssembler::LoadUnalignedFloat64AndReverseByteOrder(
    DoubleRegister dst, Register base, Register index) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  Load(scratch, MemOperand(base, index, 0), WasmByte::kI32Load, 0);
  ReverseByteOrder(scratch, 4);
  PushRegisterLocal(scratch);
  emit_op(WasmByte::kI64ExtendI32U);
  I64Const(32);
  emit_op(WasmByte::kI64Shl);
  Load(scratch, MemOperand(base, index, 4), WasmByte::kI32Load, 0);
  ReverseByteOrder(scratch, 4);
  PushRegisterLocal(scratch);
  emit_op(WasmByte::kI64ExtendI32U);
  emit_op(WasmByte::kI64Or);
  emit_op(WasmByte::kF64ReinterpretI64);
  PopResultToDoubleRegister(dst);
}

inline void MaglevAssembler::StoreUnalignedFloat64(Register base,
                                                   Register index,
                                                   DoubleRegister src) {
  StoreFp(MemOperand(base, index), src, WasmByte::kF64Store, 0);
}

inline void MaglevAssembler::ReverseByteOrderAndStoreUnalignedFloat64(
    Register base, Register index, DoubleRegister src) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  Float64ExtractHighWord32(scratch, src);
  ReverseByteOrder(scratch, 4);
  Store(MemOperand(base, index, 0), scratch, WasmByte::kI32Store, 0);
  Float64ExtractLowWord32(scratch, src);
  ReverseByteOrder(scratch, 4);
  Store(MemOperand(base, index, 4), scratch, WasmByte::kI32Store, 0);
}

inline void MaglevAssembler::SignExtend32To64Bits(Register dst, Register src) {}

inline void MaglevAssembler::NegateInt32(Register val) {
  I32Const(0);
  PushRegisterLocal(val);
  emit_op(WasmByte::kI32Sub);
  PopResultToRegister(val);
}

inline void MaglevAssembler::ToUint8Clamped(Register result,
                                            DoubleRegister value, Label* min,
                                            Label* max, Label* done) {
  PushDoubleRegisterLocal(value);
  F64Const(0.0);
  emit_op(WasmByte::kF64Le);
  PushDoubleRegisterLocal(value);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Ne);
  emit_op(WasmByte::kI32Or);
  BranchIf(min);
  PushDoubleRegisterLocal(value);
  F64Const(255.0);
  emit_op(WasmByte::kF64Ge);
  BranchIf(max);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64NearestInt);
  emit_op(WasmNumericOpcode::kI32TruncSatF64S);
  PopResultToRegister(result);
  Jump(done);
}

template <typename NodeT>
inline void MaglevAssembler::DeoptIfBufferNotValid(Register array,
                                                   Register scratch,
                                                   TypedArrayAccessMode mode,
                                                   NodeT* node) {
  LoadTaggedField(scratch, array, offsetof(JSArrayBufferView, buffer_));
  LoadWord(scratch,
           FieldMemOperand(scratch, offsetof(JSArrayBuffer, bit_field_)));
  TestInt32AndJumpIfAnySet(
      scratch, JSArrayBuffer::NotValidMask(mode),
      GetDeoptLabel(node, DeoptimizeReason::kArrayBufferWasDetached));
}

inline void MaglevAssembler::LoadByte(Register dst, MemOperand src) {
  Load(dst, src, WasmByte::kI32Load8U, 0);
}

inline Condition MaglevAssembler::IsCallableAndNotUndetectable(
    Register map, Register scratch) {
  Load(scratch, FieldMemOperand(map, offsetof(Map, bit_field_)),
       WasmByte::kI32Load8U, 0);
  AndInt32(scratch, Map::Bits1::IsUndetectableBit::kMask |
                        Map::Bits1::IsCallableBit::kMask);
  SetMaglevFlag(kEqual, scratch, Operand(Map::Bits1::IsCallableBit::kMask));
  return kNotEqual;
}

inline Condition MaglevAssembler::IsNotCallableNorUndetactable(
    Register map, Register scratch) {
  Load(scratch, FieldMemOperand(map, offsetof(Map, bit_field_)),
       WasmByte::kI32Load8U, 0);
  AndInt32(scratch, Map::Bits1::IsUndetectableBit::kMask |
                        Map::Bits1::IsCallableBit::kMask);
  SetMaglevFlag(kEqual, scratch, Operand(0));
  return kNotEqual;
}

inline void MaglevAssembler::LoadInstanceType(Register instance_type,
                                              Register heap_object) {
  LoadMap(instance_type, heap_object);
  Load(instance_type,
       FieldMemOperand(instance_type, offsetof(Map, instance_type_)),
       WasmByte::kI32Load16U, 1);
}

inline void MaglevAssembler::JumpIfObjectType(Register heap_object,
                                              InstanceType type, Label* target,
                                              Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  CompareInt32AndJumpIf(scratch, static_cast<int32_t>(type), kEqual, target,
                        distance);
}

inline void MaglevAssembler::JumpIfNotObjectType(Register heap_object,
                                                 InstanceType type,
                                                 Label* target,
                                                 Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  CompareInt32AndJumpIf(scratch, static_cast<int32_t>(type), kNotEqual, target,
                        distance);
}

inline void MaglevAssembler::AssertObjectType(Register heap_object,
                                              InstanceType type,
                                              AbortReason reason) {
  if (!v8_flags.debug_code) return;
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  AssertNotSmi(heap_object);
  LoadInstanceType(scratch, heap_object);
  CompareInt32AndAssert(scratch, static_cast<int32_t>(type), kEqual, reason);
}

inline void MaglevAssembler::BranchOnObjectType(
    Register heap_object, InstanceType type, Label* if_true,
    Label::Distance true_distance, bool fallthrough_when_true, Label* if_false,
    Label::Distance false_distance, bool fallthrough_when_false) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  CompareInt32AndBranch(scratch, static_cast<int32_t>(type), kEqual, if_true,
                        true_distance, fallthrough_when_true, if_false,
                        false_distance, fallthrough_when_false);
}

inline void MaglevAssembler::JumpIfObjectTypeInRange(Register heap_object,
                                                     InstanceType lower_limit,
                                                     InstanceType higher_limit,
                                                     Label* target,
                                                     Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  if (lower_limit != 0) SubImm(scratch, scratch, lower_limit);
  CompareInt32AndJumpIf(scratch, higher_limit - lower_limit,
                        kUnsignedLessThanEqual, target, distance);
}

inline void MaglevAssembler::JumpIfObjectTypeNotInRange(
    Register heap_object, InstanceType lower_limit, InstanceType higher_limit,
    Label* target, Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  if (lower_limit != 0) SubImm(scratch, scratch, lower_limit);
  CompareInt32AndJumpIf(scratch, higher_limit - lower_limit,
                        kUnsignedGreaterThan, target, distance);
}

inline void MaglevAssembler::AssertObjectTypeInRange(Register heap_object,
                                                     InstanceType lower_limit,
                                                     InstanceType higher_limit,
                                                     AbortReason reason) {
  if (!v8_flags.debug_code) return;
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  AssertNotSmi(heap_object);
  LoadInstanceType(scratch, heap_object);
  if (lower_limit != 0) SubImm(scratch, scratch, lower_limit);
  CompareInt32AndAssert(scratch, higher_limit - lower_limit,
                        kUnsignedLessThanEqual, reason);
}

inline void MaglevAssembler::BranchOnObjectTypeInRange(
    Register heap_object, InstanceType lower_limit, InstanceType higher_limit,
    Label* if_true, Label::Distance true_distance, bool fallthrough_when_true,
    Label* if_false, Label::Distance false_distance,
    bool fallthrough_when_false) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  if (lower_limit != 0) SubImm(scratch, scratch, lower_limit);
  CompareInt32AndBranch(scratch, higher_limit - lower_limit,
                        kUnsignedLessThanEqual, if_true, true_distance,
                        fallthrough_when_true, if_false, false_distance,
                        fallthrough_when_false);
}

inline void MaglevAssembler::JumpIfJSAnyIsNotPrimitive(
    Register heap_object, Label* target, Label::Distance distance) {
  static_assert(LAST_JS_RECEIVER_TYPE == LAST_TYPE);
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  LoadInstanceType(scratch, heap_object);
  CompareInt32AndJumpIf(scratch, static_cast<int32_t>(FIRST_JS_RECEIVER_TYPE),
                        kUnsignedGreaterThanEqual, target, distance);
}

inline void MaglevAssembler::CompareMapWithRoot(Register object,
                                                RootIndex index,
                                                Register scratch) {
  LoadMap(scratch, object);
  CompareRoot(scratch, index);
}

inline void MaglevAssembler::CompareInstanceType(Register map,
                                                 InstanceType instance_type) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  Load(scratch, FieldMemOperand(map, offsetof(Map, instance_type_)),
       WasmByte::kI32Load16U, 1);
  SetMaglevFlag(kNotEqual, scratch,
                Operand(static_cast<int32_t>(instance_type)));
}

inline Condition MaglevAssembler::CompareInstanceTypeRange(
    Register map, Register instance_type_out, InstanceType lower_limit,
    InstanceType higher_limit) {
  Load(instance_type_out, FieldMemOperand(map, offsetof(Map, instance_type_)),
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(instance_type_out);
  if (lower_limit != 0) {
    I32Const(static_cast<int32_t>(lower_limit));
    emit_op(WasmByte::kI32Sub);
  }
  I32Const(static_cast<int32_t>(higher_limit - lower_limit));
  emit_op(WasmByte::kI32LeU);
  PopMaglevFlag();
  return kNotEqual;
}

inline void MaglevAssembler::CompareInstanceTypeAndJumpIf(
    Register map, InstanceType type, Condition cond, Label* target,
    Label::Distance distance) {
  MemOp(WasmByte::kI32Load16U, 1,
        PushAddress(map, offsetof(Map, instance_type_) - kHeapObjectTag));
  I32Const(static_cast<int32_t>(type));
  switch (cond) {
    case kEqual:
      emit_op(WasmByte::kI32Eq);
      break;
    case kNotEqual:
      emit_op(WasmByte::kI32Ne);
      break;
    case kLessThan:
      emit_op(WasmByte::kI32LtS);
      break;
    case kLessThanEqual:
      emit_op(WasmByte::kI32LeS);
      break;
    case kGreaterThan:
      emit_op(WasmByte::kI32GtS);
      break;
    case kGreaterThanEqual:
      emit_op(WasmByte::kI32GeS);
      break;
    case kUnsignedLessThan:
      emit_op(WasmByte::kI32LtU);
      break;
    case kUnsignedLessThanEqual:
      emit_op(WasmByte::kI32LeU);
      break;
    case kUnsignedGreaterThan:
      emit_op(WasmByte::kI32GtU);
      break;
    case kUnsignedGreaterThanEqual:
      emit_op(WasmByte::kI32GeU);
      break;
    default:
      UNREACHABLE();
  }
  BranchIf(target);
}

template <typename NodeT>
inline void MaglevAssembler::CompareInstanceTypeRangeAndEagerDeoptIf(
    Register map, Register instance_type_out, InstanceType lower_limit,
    InstanceType higher_limit, Condition cond, DeoptimizeReason reason,
    NodeT* node) {
  Load(instance_type_out, FieldMemOperand(map, offsetof(Map, instance_type_)),
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(instance_type_out);
  if (lower_limit != 0) {
    I32Const(static_cast<int32_t>(lower_limit));
    emit_op(WasmByte::kI32Sub);
  }
  I32Const(static_cast<int32_t>(higher_limit - lower_limit));
  switch (cond) {
    case kUnsignedLessThanEqual:
      emit_op(WasmByte::kI32LeU);
      break;
    case kUnsignedGreaterThan:
      emit_op(WasmByte::kI32GtU);
      break;
    default:
      UNREACHABLE();
  }
  BranchIfUnlikely(GetDeoptLabel(node, reason));
}

template <typename NodeT>
inline void MaglevAssembler::CompareRootAndEmitEagerDeoptIf(
    Register reg, RootIndex index, Condition cond, DeoptimizeReason reason,
    NodeT* node) {
  LoadRoot(w15, index);
  PushCondition(cond, reg, Operand(w15));
  BranchIfUnlikely(GetDeoptLabel(node, reason));
}

template <typename NodeT>
inline void MaglevAssembler::CompareMapWithRootAndEmitEagerDeoptIf(
    Register reg, RootIndex index, Register scratch, Condition cond,
    DeoptimizeReason reason, NodeT* node) {
  LoadMap(scratch, reg);
  CompareRootAndEmitEagerDeoptIf(scratch, index, cond, reason, node);
}

template <typename NodeT>
inline void MaglevAssembler::CompareTaggedRootAndEmitEagerDeoptIf(
    Register reg, RootIndex index, Condition cond, DeoptimizeReason reason,
    NodeT* node) {
  CompareRootAndEmitEagerDeoptIf(reg, index, cond, reason, node);
}

template <typename NodeT>
inline void MaglevAssembler::CompareUInt32AndEmitEagerDeoptIf(
    Register reg, int imm, Condition cond, DeoptimizeReason reason,
    NodeT* node) {
  PushCondition(cond, reg, Operand(imm));
  BranchIfUnlikely(GetDeoptLabel(node, reason));
}

inline void MaglevAssembler::CompareFloat64AndJumpIf(
    DoubleRegister src1, DoubleRegister src2, Condition cond, Label* target,
    Label* nan_failed, Label::Distance distance) {
  // When NaN branches to the same target as the comparison, IEEE-754 ordered
  // compares negated with i32.eqz (or f64.ne directly) handle NaN natively in
  // 1 FP compare instead of 3 compares + 2 i32.or ops.
  if (nan_failed == target && cond != kEqual) {
    PushDoubleRegisterLocal(src1);
    PushDoubleRegisterLocal(src2);
    switch (cond) {
      case kNotEqual:
        emit_op(WasmByte::kF64Ne);
        break;
      case kLessThan:
      case kUnsignedLessThan:
        emit_op(WasmByte::kF64Ge);
        emit_op(WasmByte::kI32Eqz);
        break;
      case kGreaterThanEqual:
      case kUnsignedGreaterThanEqual:
        emit_op(WasmByte::kF64Lt);
        emit_op(WasmByte::kI32Eqz);
        break;
      case kLessThanEqual:
      case kUnsignedLessThanEqual:
        emit_op(WasmByte::kF64Gt);
        emit_op(WasmByte::kI32Eqz);
        break;
      case kGreaterThan:
      case kUnsignedGreaterThan:
        emit_op(WasmByte::kF64Le);
        emit_op(WasmByte::kI32Eqz);
        break;
      default:
        UNREACHABLE();
    }
    BranchIf(target);
    return;
  }
  PushDoubleRegisterLocal(src1);
  PushDoubleRegisterLocal(src1);
  emit_op(WasmByte::kF64Ne);
  PushDoubleRegisterLocal(src2);
  PushDoubleRegisterLocal(src2);
  emit_op(WasmByte::kF64Ne);
  emit_op(WasmByte::kI32Or);
  if (nan_failed != target) {
    BranchIf(nan_failed);
  }
  PushDoubleRegisterLocal(src1);
  PushDoubleRegisterLocal(src2);
  switch (cond) {
    case kEqual:
      emit_op(WasmByte::kF64Eq);
      break;
    case kNotEqual:
      emit_op(WasmByte::kF64Ne);
      break;
    case kLessThan:
    case kUnsignedLessThan:
      emit_op(WasmByte::kF64Lt);
      break;
    case kGreaterThanEqual:
    case kUnsignedGreaterThanEqual:
      emit_op(WasmByte::kF64Ge);
      break;
    case kLessThanEqual:
    case kUnsignedLessThanEqual:
      emit_op(WasmByte::kF64Le);
      break;
    case kGreaterThan:
    case kUnsignedGreaterThan:
      emit_op(WasmByte::kF64Gt);
      break;
    default:
      UNREACHABLE();
  }
  if (nan_failed == target) {
    emit_op(WasmByte::kI32Or);
  }
  BranchIf(target);
}

inline void MaglevAssembler::CompareFloat64AndBranch(
    DoubleRegister src1, DoubleRegister src2, Condition cond,
    BasicBlock* if_true, BasicBlock* if_false, BasicBlock* next_block,
    BasicBlock* nan_failed) {
  const bool nan_handled_natively =
      (cond != kNotEqual && nan_failed == if_false) ||
      (cond == kNotEqual && nan_failed == if_true);
  if (!nan_handled_natively) {
    PushDoubleRegisterLocal(src1);
    PushDoubleRegisterLocal(src1);
    emit_op(WasmByte::kF64Ne);
    PushDoubleRegisterLocal(src2);
    PushDoubleRegisterLocal(src2);
    emit_op(WasmByte::kF64Ne);
    emit_op(WasmByte::kI32Or);
    BranchIf(nan_failed->label());
  }
  PushDoubleRegisterLocal(src1);
  PushDoubleRegisterLocal(src2);
  switch (cond) {
    case kEqual:
      emit_op(WasmByte::kF64Eq);
      break;
    case kNotEqual:
      emit_op(WasmByte::kF64Ne);
      break;
    case kLessThan:
    case kUnsignedLessThan:
      emit_op(WasmByte::kF64Lt);
      break;
    case kGreaterThanEqual:
    case kUnsignedGreaterThanEqual:
      emit_op(WasmByte::kF64Ge);
      break;
    case kLessThanEqual:
    case kUnsignedLessThanEqual:
      emit_op(WasmByte::kF64Le);
      break;
    case kGreaterThan:
    case kUnsignedGreaterThan:
      emit_op(WasmByte::kF64Gt);
      break;
    default:
      UNREACHABLE();
  }
  if (if_false == next_block) {
    BranchIf(if_true->label());
  } else if (if_true == next_block) {
    emit_op(WasmByte::kI32Eqz);
    BranchIf(if_false->label());
  } else {
    BranchIf(if_true->label());
    jmp(if_false->label());
  }
}

inline void MaglevAssembler::PrepareCallCFunction(int num_reg_arguments,
                                                  int num_double_registers) {
  MacroAssembler::PrepareCallCFunction(num_reg_arguments, num_double_registers);
}

inline void MaglevAssembler::CallSelf() {
  DCHECK(code_gen_state()->entry_label()->is_bound());
  ComputeCodeStartAddress(w15);
  const int return_address = PublishReturnAddress();
  CallSelfEntry(w15);
  PopResultToRegister(kReturnRegister0);
  BindReturnAddress(return_address);
}

inline void MaglevAssembler::CallJSDispatchEntry(
    JSDispatchHandle dispatch_handle, uint16_t argument_count) {
  Register code = kJavaScriptCallCodeStartRegister;
  Register dispatch_handle_register = w15;
  I32ConstPadded(static_cast<int32_t>(dispatch_handle.value()),
                 RelocInfo::JS_DISPATCH_HANDLE);
  PopResultToRegister(dispatch_handle_register);
  static_assert(!JSDispatchTable::kSupportsCompaction);
  LoadEntrypointFromJSDispatchTable(code, dispatch_handle_register);
  CHECK_EQ(argument_count,
           isolate()->js_dispatch_table().GetParameterCount(dispatch_handle));
  const int return_address = PublishReturnAddress();
  CallEntryFast(code, /*js_call=*/true);
  PopResultToRegister(kReturnRegister0);
  BindReturnAddress(return_address);
}

inline void MaglevAssembler::Jump(Label* target, Label::Distance) {
  DCHECK(!IsDeoptLabel(target));
  jmp(target);
}

inline void MaglevAssembler::JumpToDeopt(Label* target) {
  DCHECK(IsDeoptLabel(target));
  jmp(target);
}

inline void MaglevAssembler::EmitEagerDeoptStress(Label* target) {}

inline void MaglevAssembler::JumpIf(Condition cond, Label* target,
                                    Label::Distance) {
  PushMaglevFlagCondition(cond);
  BranchIf(target);
}

inline void MaglevAssembler::JumpIfRoot(Register with, RootIndex index,
                                        Label* if_equal,
                                        Label::Distance distance) {
  MacroAssembler::JumpIfRoot(with, index, if_equal);
}

inline void MaglevAssembler::JumpIfNotRoot(Register with, RootIndex index,
                                           Label* if_not_equal,
                                           Label::Distance distance) {
  MacroAssembler::JumpIfNotRoot(with, index, if_not_equal);
}

inline void MaglevAssembler::JumpIfSmi(Register src, Label* on_smi,
                                       Label::Distance distance) {
  MacroAssembler::JumpIfSmi(src, on_smi);
}

inline void MaglevAssembler::JumpIfNotSmi(Register src, Label* on_smi,
                                          Label::Distance distance) {
  MacroAssembler::JumpIfNotSmi(src, on_smi);
}

inline void MaglevAssembler::JumpIfByte(Condition cc, Register value,
                                        int32_t byte, Label* target,
                                        Label::Distance) {
  CompareAndBranch(cc, value, Operand(byte), target);
}

inline void MaglevAssembler::Float64SilenceNan(DoubleRegister value) {
  Float64SilenceNaN(value, value);
}

inline void MaglevAssembler::Float64ExtractHighWord32(Register dst,
                                                      DoubleRegister src) {
  MacroAssembler::Float64ExtractHighWord32(dst, src);
}

#ifdef V8_ENABLE_UNDEFINED_DOUBLE
inline void MaglevAssembler::JumpIfUndefinedNan(DoubleRegister value,
                                                Register scratch, Label* target,
                                                Label::Distance distance) {
  PushDoubleRegisterLocal(value);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Ne);
  RecordBranchHint(false);
  If();
  Float64ExtractHighWord32(scratch, value);
  CompareInt32AndJumpIf(scratch, kUndefinedNanUpper32, kEqual, target);
  End();
}

inline void MaglevAssembler::JumpIfUndefinedNan(MemOperand operand,
                                                Label* target,
                                                Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register upper_bits = temps.AcquireScratch();
  LoadWord(upper_bits,
           MemOperand(operand.base(), operand.index(),
                      operand.offset() + (kDoubleSize / 2), operand.shift()));
  CompareInt32AndJumpIf(upper_bits, kUndefinedNanUpper32, kEqual, target,
                        distance);
}

inline void MaglevAssembler::JumpIfNotUndefinedNan(DoubleRegister value,
                                                   Register scratch,
                                                   Label* target,
                                                   Label::Distance distance) {
  JumpIfNotNan(value, target, distance);
  Float64ExtractHighWord32(scratch, value);
  CompareInt32AndJumpIf(scratch, kUndefinedNanUpper32, kNotEqual, target,
                        distance);
}
#endif

inline void MaglevAssembler::JumpIfHoleNan(DoubleRegister value,
                                           Register scratch, Label* target,
                                           Label::Distance distance) {
  PushDoubleRegisterLocal(value);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Ne);
  RecordBranchHint(false);
  If();
  Float64ExtractHighWord32(scratch, value);
  CompareInt32AndJumpIf(scratch, kHoleNanUpper32, kEqual, target);
  End();
}

inline void MaglevAssembler::JumpIfHoleNan(MemOperand operand, Label* target,
                                           Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register upper_bits = temps.AcquireScratch();
  LoadWord(upper_bits,
           MemOperand(operand.base(), operand.index(),
                      operand.offset() + (kDoubleSize / 2), operand.shift()));
  CompareInt32AndJumpIf(upper_bits, kHoleNanUpper32, kEqual, target, distance);
}

inline void MaglevAssembler::JumpIfNotHoleNan(DoubleRegister value,
                                              Register scratch, Label* target,
                                              Label::Distance distance) {
  JumpIfNotNan(value, target, distance);
  Float64ExtractHighWord32(scratch, value);
  CompareInt32AndJumpIf(scratch, kHoleNanUpper32, kNotEqual, target, distance);
}

inline void MaglevAssembler::JumpIfNotHoleNan(MemOperand operand, Label* target,
                                              Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register upper_bits = temps.AcquireScratch();
  LoadWord(upper_bits,
           MemOperand(operand.base(), operand.index(),
                      operand.offset() + (kDoubleSize / 2), operand.shift()));
  CompareInt32AndJumpIf(upper_bits, kHoleNanUpper32, kNotEqual, target,
                        distance);
}

inline void MaglevAssembler::JumpIfNan(DoubleRegister value, Label* target,
                                       Label::Distance distance) {
  PushDoubleRegisterLocal(value);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Ne);
  BranchIf(target);
}

inline void MaglevAssembler::JumpIfNotNan(DoubleRegister value, Label* target,
                                          Label::Distance distance) {
  PushDoubleRegisterLocal(value);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Eq);
  BranchIf(target);
}

inline void MaglevAssembler::CompareInt32AndJumpIf(Register r1, Register r2,
                                                   Condition cond,
                                                   Label* target,
                                                   Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(r2), target);
}

inline void MaglevAssembler::CompareIntPtrAndJumpIf(Register r1, Register r2,
                                                    Condition cond,
                                                    Label* target,
                                                    Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(r2), target);
}

inline void MaglevAssembler::CompareIntPtrAndJumpIf(Register r1, int32_t value,
                                                    Condition cond,
                                                    Label* target,
                                                    Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(value), target);
}

inline void MaglevAssembler::CompareInt32AndJumpIf(Register r1, int32_t value,
                                                   Condition cond,
                                                   Label* target,
                                                   Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(value), target);
}

inline void MaglevAssembler::CompareInt32AndAssert(Register r1, Register r2,
                                                   Condition cond,
                                                   AbortReason reason) {
  if (!v8_flags.debug_code) return;
  PushCondition(NegateCondition(cond), r1, Operand(r2));
  RecordBranchHint(false);
  If();
  Abort(reason);
  End();
}

inline void MaglevAssembler::CompareInt32AndAssert(Register r1, int32_t value,
                                                   Condition cond,
                                                   AbortReason reason) {
  if (!v8_flags.debug_code) return;
  PushCondition(NegateCondition(cond), r1, Operand(value));
  RecordBranchHint(false);
  If();
  Abort(reason);
  End();
}

inline void MaglevAssembler::CompareInt32AndBranch(
    Register r1, int32_t value, Condition cond, Label* if_true,
    Label::Distance true_distance, bool fallthrough_when_true, Label* if_false,
    Label::Distance false_distance, bool fallthrough_when_false) {
  if (fallthrough_when_false) {
    CompareAndBranch(cond, r1, Operand(value), if_true);
  } else if (fallthrough_when_true) {
    CompareAndBranch(NegateCondition(cond), r1, Operand(value), if_false);
  } else {
    CompareAndBranch(cond, r1, Operand(value), if_true);
    jmp(if_false);
  }
}

inline void MaglevAssembler::CompareInt32AndBranch(
    Register r1, Register r2, Condition cond, Label* if_true,
    Label::Distance true_distance, bool fallthrough_when_true, Label* if_false,
    Label::Distance false_distance, bool fallthrough_when_false) {
  if (fallthrough_when_false) {
    CompareAndBranch(cond, r1, Operand(r2), if_true);
  } else if (fallthrough_when_true) {
    CompareAndBranch(NegateCondition(cond), r1, Operand(r2), if_false);
  } else {
    CompareAndBranch(cond, r1, Operand(r2), if_true);
    jmp(if_false);
  }
}

inline void MaglevAssembler::CompareIntPtrAndBranch(
    Register r1, int32_t value, Condition cond, Label* if_true,
    Label::Distance true_distance, bool fallthrough_when_true, Label* if_false,
    Label::Distance false_distance, bool fallthrough_when_false) {
  if (fallthrough_when_false) {
    CompareAndBranch(cond, r1, Operand(value), if_true);
  } else if (fallthrough_when_true) {
    CompareAndBranch(NegateCondition(cond), r1, Operand(value), if_false);
  } else {
    CompareAndBranch(cond, r1, Operand(value), if_true);
    jmp(if_false);
  }
}

inline void MaglevAssembler::CompareSmiAndJumpIf(Register r1, Tagged<Smi> value,
                                                 Condition cond, Label* target,
                                                 Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(value), target);
}

inline void MaglevAssembler::CompareSmiAndAssert(Register r1, Tagged<Smi> value,
                                                 Condition cond,
                                                 AbortReason reason) {
  if (!v8_flags.debug_code) return;
  AssertSmi(r1);
  PushCondition(NegateCondition(cond), r1, Operand(value));
  RecordBranchHint(false);
  If();
  Abort(reason);
  End();
}

inline void MaglevAssembler::CompareByteAndJumpIf(MemOperand left, int8_t right,
                                                  Condition cond,
                                                  Register scratch,
                                                  Label* target,
                                                  Label::Distance distance) {
  LoadByte(scratch, left);
  CompareAndBranch(cond, scratch, Operand(static_cast<int32_t>(right)), target);
}

inline void MaglevAssembler::CompareTaggedAndJumpIf(Register r1,
                                                    Tagged<Smi> value,
                                                    Condition cond,
                                                    Label* target,
                                                    Label::Distance distance) {
  CompareAndBranch(cond, r1, Operand(value), target);
}

inline void MaglevAssembler::CompareTaggedAndJumpIf(Register reg,
                                                    Handle<HeapObject> obj,
                                                    Condition cond,
                                                    Label* target,
                                                    Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  Move(scratch, obj);
  CompareAndBranch(cond, reg, Operand(scratch), target);
}

inline void MaglevAssembler::CompareTaggedAndJumpIf(Register src1,
                                                    Register src2,
                                                    Condition cond,
                                                    Label* target,
                                                    Label::Distance distance) {
  CompareAndBranch(cond, src1, Operand(src2), target);
}

inline void MaglevAssembler::CompareDoubleAndJumpIfZeroOrNaN(
    DoubleRegister reg, Label* target, Label::Distance distance) {
  PushDoubleRegisterLocal(reg);
  F64Const(0.0);
  emit_op(WasmByte::kF64Eq);
  PushDoubleRegisterLocal(reg);
  PushDoubleRegisterLocal(reg);
  emit_op(WasmByte::kF64Ne);
  emit_op(WasmByte::kI32Or);
  BranchIf(target);
}

inline void MaglevAssembler::CompareDoubleAndJumpIfZeroOrNaN(
    MemOperand operand, Label* target, Label::Distance distance) {
  TemporaryRegisterScope temps(this);
  DoubleRegister value_double = temps.AcquireScratchDouble();
  LoadFloat64(value_double, operand);
  CompareDoubleAndJumpIfZeroOrNaN(value_double, target, distance);
}

inline void MaglevAssembler::TestInt32AndJumpIfAnySet(
    Register r1, int32_t mask, Label* target, Label::Distance distance) {
  PushRegisterLocal(r1);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  BranchIf(target);
}

inline void MaglevAssembler::TestInt32AndJumpIfAnySet(
    MemOperand operand, int32_t mask, Label* target, Label::Distance distance) {
  const uint32_t memarg_offset =
      operand.has_index()
          ? PushScaledAddress(operand.base(), operand.index(), operand.shift(),
                              operand.offset())
          : PushAddress(operand.base(), operand.offset());
  MemOp(WasmByte::kI32Load, 2, memarg_offset);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  BranchIf(target);
}

inline void MaglevAssembler::TestUint8AndJumpIfAnySet(
    MemOperand operand, uint8_t mask, Label* target, Label::Distance distance) {
  const uint32_t memarg_offset =
      operand.has_index()
          ? PushScaledAddress(operand.base(), operand.index(), operand.shift(),
                              operand.offset())
          : PushAddress(operand.base(), operand.offset());
  MemOp(WasmByte::kI32Load8U, 0, memarg_offset);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  BranchIf(target);
}

inline void MaglevAssembler::TestInt32AndJumpIfAllClear(
    Register r1, int32_t mask, Label* target, Label::Distance distance) {
  PushRegisterLocal(r1);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  emit_op(WasmByte::kI32Eqz);
  BranchIf(target);
}

inline void MaglevAssembler::TestInt32AndJumpIfAllClear(
    MemOperand operand, int32_t mask, Label* target, Label::Distance distance) {
  const uint32_t memarg_offset =
      operand.has_index()
          ? PushScaledAddress(operand.base(), operand.index(), operand.shift(),
                              operand.offset())
          : PushAddress(operand.base(), operand.offset());
  MemOp(WasmByte::kI32Load, 2, memarg_offset);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  emit_op(WasmByte::kI32Eqz);
  BranchIf(target);
}

inline void MaglevAssembler::TestUint8AndJumpIfAllClear(
    MemOperand operand, uint8_t mask, Label* target, Label::Distance distance) {
  const uint32_t memarg_offset =
      operand.has_index()
          ? PushScaledAddress(operand.base(), operand.index(), operand.shift(),
                              operand.offset())
          : PushAddress(operand.base(), operand.offset());
  MemOp(WasmByte::kI32Load8U, 0, memarg_offset);
  I32Const(mask);
  emit_op(WasmByte::kI32And);
  emit_op(WasmByte::kI32Eqz);
  BranchIf(target);
}

inline void MaglevAssembler::LoadContextCellState(Register state,
                                                  Register cell) {
  LoadWord(state, FieldMemOperand(cell, offsetof(ContextCell, state_)));
}

inline void MaglevAssembler::LoadContextCellInt32Value(Register value,
                                                       Register cell) {
  AssertContextCellState(cell, ContextCell::kInt32);
  LoadWord(value, FieldMemOperand(cell, offsetof(ContextCell, double_value_)));
}

inline void MaglevAssembler::LoadContextCellFloat64Value(DoubleRegister value,
                                                         Register cell) {
  AssertContextCellState(cell, ContextCell::kFloat64);
  LoadFloat64(value,
              FieldMemOperand(cell, offsetof(ContextCell, double_value_)));
}

inline void MaglevAssembler::StoreContextCellInt32Value(Register cell,
                                                        Register value) {
  StoreWord(FieldMemOperand(cell, offsetof(ContextCell, double_value_)), value);
}

inline void MaglevAssembler::StoreContextCellFloat64Value(
    Register cell, DoubleRegister value) {
  StoreFloat64(FieldMemOperand(cell, offsetof(ContextCell, double_value_)),
               value);
}

inline void MaglevAssembler::LoadHeapNumberValue(DoubleRegister result,
                                                 Register heap_number) {
  LoadFloat64(result,
              FieldMemOperand(heap_number, offsetof(HeapNumber, value_)));
}

inline void MaglevAssembler::Int32ToDouble(DoubleRegister result,
                                           Register src) {
  ConvertIntToFp(result, src, WasmByte::kF64ConvertI32S);
}

inline void MaglevAssembler::IntPtrToDouble(DoubleRegister result,
                                            Register src) {
  Int32ToDouble(result, src);
}

inline void MaglevAssembler::Uint32ToDouble(DoubleRegister result,
                                            Register src) {
  ConvertIntToFp(result, src, WasmByte::kF64ConvertI32U);
}

inline void MaglevAssembler::Pop(Register dst) { PopWord(dst); }

inline void MaglevAssembler::AssertStackSizeCorrect() {
  if (v8_flags.slow_debug_code) {
    TemporaryRegisterScope temps(this);
    Register scratch = temps.AcquireScratch();
    AddImm(scratch, kStackPointerRegister,
           code_gen_state()->stack_slots() * kSystemPointerSize +
               StandardFrameConstants::kFixedFrameSizeFromFp);
    CompareInt32AndAssert(scratch, kFramePointerRegister, kEqual,
                          AbortReason::kStackAccessBelowStackPointer);
  }
}

inline Condition MaglevAssembler::FunctionEntryStackCheck(
    int stack_check_offset) {
  TemporaryRegisterScope temps(this);
  Register interrupt_stack_limit = temps.AcquireScratch();
  LoadStackLimit(interrupt_stack_limit, StackLimitKind::kInterruptStackLimit);
  PushRegisterLocal(kStackPointerRegister);
  PushRegisterLocal(interrupt_stack_limit);
  PointerFromI32();
  emit_op(kWasmPointerOps.greater_equal_unsigned);
  if (stack_check_offset > kStackLimitSlackForDeoptimizationInBytes) {
    PushRegisterLocal(kStackPointerRegister);
    PushRegisterLocal(interrupt_stack_limit);
    PointerFromI32();
    emit_op(kWasmPointerOps.sub);
    PointerConst(static_cast<Address>(stack_check_offset));
    emit_op(kWasmPointerOps.greater_equal_unsigned);
    emit_op(WasmByte::kI32And);
  }
  PushHostStackAvailable();
  emit_op(WasmByte::kI32And);
  PopMaglevFlag();
  return kNotEqual;
}

inline void MaglevAssembler::FinishCode() {
  const int total_slots =
      code_gen_state()->stack_slots() + StandardFrameConstants::kFixedSlotCount;
  if (structured_maglev_active()) {
    FinishMaglevStructuredCode(total_slots);
  } else {
    FinishMaglevCode(total_slots);
  }
}

template <typename NodeT>
inline void MaglevAssembler::EmitEagerDeoptIfNotEqual(DeoptimizeReason reason,
                                                      NodeT* node) {
  EmitEagerDeoptIf(kNotEqual, reason, node);
}

template <>
inline void MaglevAssembler::MoveRepr(MachineRepresentation repr, Register dst,
                                      Register src) {
  Move(dst, src);
}

template <>
inline void MaglevAssembler::MoveRepr(MachineRepresentation repr, Register dst,
                                      MemOperand src) {
  switch (repr) {
    case MachineRepresentation::kWord32:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTaggedSigned:
      return LoadWord(dst, src);
    default:
      UNREACHABLE();
  }
}

template <>
inline void MaglevAssembler::MoveRepr(MachineRepresentation repr,
                                      MemOperand dst, Register src) {
  switch (repr) {
    case MachineRepresentation::kWord32:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTaggedSigned:
      return StoreWord(dst, src);
    default:
      UNREACHABLE();
  }
}

template <>
inline void MaglevAssembler::MoveRepr(MachineRepresentation repr,
                                      MemOperand dst, MemOperand src) {
  TemporaryRegisterScope temps(this);
  Register scratch = temps.AcquireScratch();
  MoveRepr(repr, scratch, src);
  MoveRepr(repr, dst, scratch);
}

inline void MaglevAssembler::MaybeEmitPlaceHolderForDeopt() {}

inline void MaglevAssembler::LoadTaggedFieldWithoutDecompressing(
    Register result, Register object, int offset) {
  LoadTaggedField(result, object, offset);
}

}
}
}

#endif
