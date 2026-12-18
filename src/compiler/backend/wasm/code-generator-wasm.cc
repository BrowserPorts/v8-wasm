// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "src/base/platform/platform.h"
#include "src/builtins/builtins-inl.h"
#include "src/codegen/macro-assembler.h"
#include "src/codegen/optimized-compilation-info.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/codegen/wasm/float32-local-wasm.h"
#include "src/compiler/backend/code-generator-impl.h"
#include "src/compiler/backend/code-generator.h"
#include "src/compiler/backend/gap-resolver.h"
#include "src/compiler/backend/instruction-codes.h"
#include "src/deoptimizer/deoptimizer.h"
#include "src/execution/frame-constants.h"
#include "src/execution/isolate-data.h"
#include "src/numbers/conversions-inl.h"
#include "src/objects/code-inl.h"
#include "src/objects/js-function-inl.h"
#include "src/objects/shared-function-info-inl.h"
#include "src/sandbox/js-dispatch-table-inl.h"

namespace v8 {
namespace internal {
namespace compiler {

#define __ masm()->

struct WasmMemOperand {
  Register base;
  int32_t offset;
};

class WasmOperandConverter final : public InstructionOperandConverter {
 public:
  WasmOperandConverter(CodeGenerator* gen, Instruction* instr)
      : InstructionOperandConverter(gen, instr) {}

  WasmMemOperand ToMemOperand(InstructionOperand* op) const {
    DCHECK(op->IsStackSlot() || op->IsFPStackSlot());
    FrameOffset offset = frame_access_state()->GetFrameOffset(
        AllocatedOperand::cast(op)->index());
    return {offset.from_stack_pointer() ? kStackPointerRegister
                                        : kFramePointerRegister,
            offset.offset()};
  }

  static void PushInt32Constant(MacroAssembler* masm,
                                const Constant& constant) {
    const RelocInfo::Mode rmode = constant.rmode();
    if (RelocInfo::IsNoInfo(rmode)) {
      masm->I32Const(constant.ToInt32());
    } else if (RelocInfo::IsWasmCanonicalSigId(rmode) ||
               RelocInfo::IsWasmCodePointerTableEntry(rmode)) {
      masm->I32ConstPadded(constant.ToInt32(), rmode);
    } else {
      DCHECK(RelocInfo::IsWasmCall(rmode) || RelocInfo::IsWasmStubCall(rmode) ||
             RelocInfo::IsWasmCodePointer(rmode));
      DCHECK_EQ(kSystemPointerSize, kInt32Size);
      masm->PointerConstRelocated(static_cast<Address>(constant.ToInt32()),
                                  rmode);
    }
  }

  void PushInt32Input(MacroAssembler* masm, size_t index) {
    if (instr_->InputAt(index)->IsImmediate()) {
      PushInt32Constant(masm, ToConstant(instr_->InputAt(index)));
    } else {
      masm->PushRegisterLocal(InputRegister(index));
    }
  }

  void PushFloatInput(MacroAssembler* masm, size_t index, bool is_f32) {
    masm->PushDoubleRegisterLocal(InputDoubleRegister(index));
    if (is_f32) EmitFloat32FromLocal(masm);
  }

  void PushFloat32InputAsFloat64(MacroAssembler* masm, size_t index) {
    PushFloatInput(masm, index, true);
    masm->emit_op(WasmByte::kF64PromoteF32);
  }

  void PushInt64FromWord32Pair(MacroAssembler* masm, size_t low_index) {
    PushInt32Input(masm, low_index);
    masm->emit_op(WasmByte::kI64ExtendI32U);
    PushInt32Input(masm, low_index + 1);
    masm->emit_op(WasmByte::kI64ExtendI32U);
    masm->I64Const(32);
    masm->emit_op(WasmByte::kI64Shl);
    masm->emit_op(WasmByte::kI64Or);
  }

  void PopInt32Output(MacroAssembler* masm, size_t index = 0) {
    masm->PopResultToRegister(OutputRegister(index));
  }

  void PopFloatOutput(MacroAssembler* masm, bool is_f32) {
    if (is_f32) EmitFloat32ToLocal(masm);
    masm->PopResultToDoubleRegister(OutputDoubleRegister());
  }

  void PopWord32PairOutputs(MacroAssembler* masm, int projections) {
    if (projections == 1) {
      masm->emit_op(WasmByte::kI32WrapI64);
      PopInt32Output(masm, 0);
      return;
    }
    if (projections == 2) {
      masm->I64Const(32);
      masm->emit_op(WasmByte::kI64ShrU);
      masm->emit_op(WasmByte::kI32WrapI64);
      PopInt32Output(masm, 0);
      return;
    }
    masm->PopResultToRegister(w14, MacroAssembler::kI64Bank);
    size_t output = 0;
    if (projections & 1) {
      masm->PushRegisterLocal(w14, MacroAssembler::kI64Bank);
      masm->emit_op(WasmByte::kI32WrapI64);
      PopInt32Output(masm, output++);
    }
    if (projections & 2) {
      masm->PushRegisterLocal(w14, MacroAssembler::kI64Bank);
      masm->I64Const(32);
      masm->emit_op(WasmByte::kI64ShrU);
      masm->emit_op(WasmByte::kI32WrapI64);
      PopInt32Output(masm, output++);
    }
  }

  uint32_t PushMemoryOperand(MacroAssembler* masm, size_t* first_index) {
    size_t index = *first_index;
    AddressingMode mode = AddressingModeField::decode(instr_->opcode());
    masm->PushRegisterLocal(InputRegister(index++));
    switch (mode) {
      case kMode_MRI:
        break;
      case kMode_MR1I:
      case kMode_MR2I:
      case kMode_MR4I:
      case kMode_MR8I: {
        masm->PushRegisterLocal(InputRegister(index++));
        int scale = mode - kMode_MR1I;
        if (scale != 0) {
          masm->I32Const(scale);
          masm->emit_op(WasmByte::kI32Shl);
        }
        masm->emit_op(WasmByte::kI32Add);
        break;
      }
      default:
        UNREACHABLE();
    }
    int32_t displacement = InputInt32(index++);
    *first_index = index;
    if (displacement >= 0) return static_cast<uint32_t>(displacement);
    masm->I32Const(displacement);
    masm->emit_op(WasmByte::kI32Add);
    return 0;
  }
};

namespace {

bool HasImmediateInput(Instruction* instr, size_t index) {
  return instr->InputAt(index)->IsImmediate();
}

uint32_t AoNumber(InstructionSequence* code, RpoNumber rpo) {
  return static_cast<uint32_t>(
      code->InstructionBlockAt(rpo)->ao_number().ToInt());
}

WasmByte FlagsConditionToI32Compare(FlagsCondition condition) {
  switch (condition) {
    case kEqual:
      return WasmByte::kI32Eq;
    case kNotEqual:
      return WasmByte::kI32Ne;
    case kSignedLessThan:
      return WasmByte::kI32LtS;
    case kSignedGreaterThanOrEqual:
      return WasmByte::kI32GeS;
    case kSignedLessThanOrEqual:
      return WasmByte::kI32LeS;
    case kSignedGreaterThan:
      return WasmByte::kI32GtS;
    case kUnsignedLessThan:
      return WasmByte::kI32LtU;
    case kUnsignedGreaterThanOrEqual:
      return WasmByte::kI32GeU;
    case kUnsignedLessThanOrEqual:
      return WasmByte::kI32LeU;
    case kUnsignedGreaterThan:
      return WasmByte::kI32GtU;
    default:
      UNREACHABLE();
  }
}

void EmitFloatCompare(MacroAssembler* masm, FlagsCondition condition,
                      bool is_f32) {
  switch (condition) {
    case kEqual:
      masm->emit_op(is_f32 ? WasmByte::kF32Eq : WasmByte::kF64Eq);
      return;
    case kNotEqual:
      masm->emit_op(is_f32 ? WasmByte::kF32Ne : WasmByte::kF64Ne);
      return;
    case kFloatLessThan:
      masm->emit_op(is_f32 ? WasmByte::kF32Lt : WasmByte::kF64Lt);
      return;
    case kFloatGreaterThanOrEqualOrUnordered:
      masm->emit_op(is_f32 ? WasmByte::kF32Lt : WasmByte::kF64Lt);
      masm->emit_op(WasmByte::kI32Eqz);
      return;
    case kFloatLessThanOrEqual:
      masm->emit_op(is_f32 ? WasmByte::kF32Le : WasmByte::kF64Le);
      return;
    case kFloatGreaterThanOrUnordered:
      masm->emit_op(is_f32 ? WasmByte::kF32Le : WasmByte::kF64Le);
      masm->emit_op(WasmByte::kI32Eqz);
      return;
    default:
      UNREACHABLE();
  }
}

void PushConditionValue(CodeGenerator* gen, Instruction* instr,
                        FlagsCondition condition, bool needs_bool = false) {
  MacroAssembler* masm = gen->masm();
  WasmOperandConverter i(gen, instr);
  switch (instr->arch_opcode()) {
    case kWasmCmp:
      i.PushInt32Input(masm, 0);
      i.PushInt32Input(masm, 1);
      masm->emit_op(FlagsConditionToI32Compare(condition));
      return;
    case kWasmCmpZero:
      i.PushInt32Input(masm, 0);
      if (condition == kEqual) {
        masm->emit_op(WasmByte::kI32Eqz);
      } else if (condition == kNotEqual && !needs_bool) {
        // Wasm control flow and select consume any non-zero i32 as true.
      } else {
        masm->I32Const(0);
        masm->emit_op(FlagsConditionToI32Compare(condition));
      }
      return;
    case kWasmTst:
      i.PushInt32Input(masm, 0);
      i.PushInt32Input(masm, 1);
      masm->emit_op(WasmByte::kI32And);
      if (condition == kEqual) {
        masm->emit_op(WasmByte::kI32Eqz);
      } else if (condition == kNotEqual && !needs_bool) {
        // Wasm control flow and select consume any non-zero i32 as true.
      } else {
        DCHECK_EQ(condition, kNotEqual);
        masm->I32Const(0);
        masm->emit_op(WasmByte::kI32Ne);
      }
      return;
    case kWasmF32Cmp:
    case kWasmF64Cmp: {
      bool is_f32 = instr->arch_opcode() == kWasmF32Cmp;
      i.PushFloatInput(masm, 0, is_f32);
      i.PushFloatInput(masm, 1, is_f32);
      EmitFloatCompare(masm, condition, is_f32);
      return;
    }
    case kArchStackPointerGreaterThan: {
      const StackCheckKind kind = StackCheckField::decode(instr->opcode());
      uint32_t offset = 0;
      const bool apply_offset =
          gen->ShouldApplyOffsetToStackCheck(instr, &offset);
      if (kind == StackCheckKind::kJSIterationBody &&
          gen->frame_access_state()->has_frame() &&
          gen->frame_access_state()->sp_delta() == 0) {
        const int32_t frame_bytes =
            (gen->frame()->GetTotalFrameSlotCount() -
             StandardFrameConstants::kFixedSlotCountAboveFp) *
                kSystemPointerSize +
            (apply_offset ? static_cast<int32_t>(offset) : 0);
        masm->PushRegisterLocal(kFramePointerRegister);
        if (frame_bytes != 0) {
          masm->I32Const(frame_bytes);
          masm->emit_op(WasmByte::kI32Sub);
        }
      } else {
        masm->PushRegisterLocal(kStackPointerRegister);
        if (apply_offset) {
          masm->I32Const(static_cast<int32_t>(offset));
          masm->emit_op(WasmByte::kI32Sub);
        }
      }
      i.PushInt32Input(masm, 0);
      masm->emit_op(
          FlagsConditionToI32Compare(kStackPointerGreaterThanCondition));
      // Loop back-edge stack checks (kJSIterationBody) cannot grow the host
      // Wasm stack without calling another function (which checks on entry),
      // so skip the imported mutable global read inside hot loops.
      if (kind != StackCheckKind::kJSIterationBody) {
        masm->PushHostStackAvailable();
        masm->emit_op(WasmByte::kI32And);
      }
      if (condition != kStackPointerGreaterThanCondition) {
        DCHECK_EQ(condition,
                  NegateFlagsCondition(kStackPointerGreaterThanCondition));
        masm->emit_op(WasmByte::kI32Eqz);
      }
      return;
    }
    case kWasmI32AddOvf:
    case kWasmI32SubOvf:
    case kWasmI32MulOvf:
      masm->PushRegisterLocal(w14);
      if (condition == kNotOverflow) {
        masm->emit_op(WasmByte::kI32Eqz);
      } else {
        DCHECK_EQ(condition, kOverflow);
      }
      return;
    default:
      UNREACHABLE();
  }
}

void AssembleI32Binop(MacroAssembler* masm, WasmOperandConverter& i,
                      WasmByte op) {
  i.PushInt32Input(masm, 0);
  i.PushInt32Input(masm, 1);
  masm->emit_op(op);
  i.PopInt32Output(masm);
}

void AssembleI32Unop(MacroAssembler* masm, WasmOperandConverter& i,
                     WasmByte op) {
  i.PushInt32Input(masm, 0);
  masm->emit_op(op);
  i.PopInt32Output(masm);
}

void AssembleFloatBinop(MacroAssembler* masm, WasmOperandConverter& i,
                        WasmByte op, bool is_f32) {
  i.PushFloatInput(masm, 0, is_f32);
  i.PushFloatInput(masm, 1, is_f32);
  masm->emit_op(op);
  i.PopFloatOutput(masm, is_f32);
}

void AssembleFloatUnop(MacroAssembler* masm, WasmOperandConverter& i,
                       WasmByte op, bool is_f32) {
  i.PushFloatInput(masm, 0, is_f32);
  masm->emit_op(op);
  i.PopFloatOutput(masm, is_f32);
}

void AssembleInt32ToFloat(MacroAssembler* masm, WasmOperandConverter& i,
                          WasmByte op, bool is_f32) {
  i.PushInt32Input(masm, 0);
  masm->emit_op(op);
  i.PopFloatOutput(masm, is_f32);
}

void AssembleI32MulHigh(MacroAssembler* masm, WasmOperandConverter& i,
                        bool is_signed) {
  WasmByte extend =
      is_signed ? WasmByte::kI64ExtendI32S : WasmByte::kI64ExtendI32U;
  i.PushInt32Input(masm, 0);
  masm->emit_op(extend);
  i.PushInt32Input(masm, 1);
  masm->emit_op(extend);
  masm->emit_op(WasmByte::kI64Mul);
  masm->I64Const(32);
  masm->emit_op(is_signed ? WasmByte::kI64ShrS : WasmByte::kI64ShrU);
  masm->emit_op(WasmByte::kI32WrapI64);
  i.PopInt32Output(masm);
}

void AssembleI32BinopWithOverflow(MacroAssembler* masm, WasmOperandConverter& i,
                                  Instruction* instr, WasmByte op64,
                                  WasmByte op32) {
  Register out = i.OutputRegister();
  DCHECK_NE(out, w14);
  DCHECK_NE(out, w15);
  if ((op32 == WasmByte::kI32Add || op32 == WasmByte::kI32Sub) &&
      instr->InputAt(1)->IsImmediate()) {
    Constant rhs = i.ToConstant(instr->InputAt(1));
    if (rhs.type() == Constant::kInt32) {
      const int32_t c = rhs.ToInt32();
      if (c == 0) {
        i.PushInt32Input(masm, 0);
        masm->PopResultToRegister(out);
        masm->Move(w14, 0);
        return;
      }
      // Compute wrapped result into w15 first (preserving input 0 if out aliases
      // it), then compare against untouched input 0 in pure i32 without
      // negating c (so INT32_MIN works directly under the c < 0 rule).
      i.PushInt32Input(masm, 0);
      masm->I32Const(c);
      masm->emit_op(op32);
      masm->TeeRegisterLocal(w15);
      i.PushInt32Input(masm, 0);
      if (op32 == WasmByte::kI32Add) {
        masm->emit_op(c > 0 ? WasmByte::kI32LtS : WasmByte::kI32GtS);
      } else {
        masm->emit_op(c > 0 ? WasmByte::kI32GtS : WasmByte::kI32LtS);
      }
      masm->PopResultToRegister(w14);
      masm->Move(out, w15);
      return;
    }
  }
  // Pure-i32 signed overflow checks for register-register Add/Sub:
  //   Add: overflow iff ((r ^ a) & (r ^ b)) <s 0
  //   Sub: overflow iff ((a ^ b) & (a ^ r)) <s 0
  // Keep result in w15 until after reading inputs (handles out == a / out == b)
  // and normalize w14 to 0/1 with i32.lt_s 0 for PushConditionValue.
  if (op32 == WasmByte::kI32Add) {
    i.PushInt32Input(masm, 0);
    i.PushInt32Input(masm, 1);
    masm->emit_op(WasmByte::kI32Add);
    masm->TeeRegisterLocal(w15);
    i.PushInt32Input(masm, 0);
    masm->emit_op(WasmByte::kI32Xor);
    masm->PushRegisterLocal(w15);
    i.PushInt32Input(masm, 1);
    masm->emit_op(WasmByte::kI32Xor);
    masm->emit_op(WasmByte::kI32And);
    masm->I32Const(0);
    masm->emit_op(WasmByte::kI32LtS);
    masm->PopResultToRegister(w14);
    masm->Move(out, w15);
    return;
  }
  if (op32 == WasmByte::kI32Sub) {
    i.PushInt32Input(masm, 0);
    i.PushInt32Input(masm, 1);
    masm->emit_op(WasmByte::kI32Sub);
    masm->PopResultToRegister(w15);
    i.PushInt32Input(masm, 0);
    i.PushInt32Input(masm, 1);
    masm->emit_op(WasmByte::kI32Xor);
    i.PushInt32Input(masm, 0);
    masm->PushRegisterLocal(w15);
    masm->emit_op(WasmByte::kI32Xor);
    masm->emit_op(WasmByte::kI32And);
    masm->I32Const(0);
    masm->emit_op(WasmByte::kI32LtS);
    masm->PopResultToRegister(w14);
    masm->Move(out, w15);
    return;
  }
  // Compute the wrapped i32 result into w15 first (so aliasing out with either
  // input preserves inputs for the i64 overflow check), then store the 0/1
  // overflow flag into w14 without touching the lazy 28-local i64 bank.
  i.PushInt32Input(masm, 0);
  i.PushInt32Input(masm, 1);
  masm->emit_op(op32);
  masm->PopResultToRegister(w15);
  i.PushInt32Input(masm, 0);
  masm->emit_op(WasmByte::kI64ExtendI32S);
  i.PushInt32Input(masm, 1);
  masm->emit_op(WasmByte::kI64ExtendI32S);
  masm->emit_op(op64);
  masm->PushRegisterLocal(w15);
  masm->emit_op(WasmByte::kI64ExtendI32S);
  masm->emit_op(WasmByte::kI64Ne);
  masm->PopResultToRegister(w14);
  masm->Move(out, w15);
}

void AssembleI32PairBinop(MacroAssembler* masm, WasmOperandConverter& i,
                          Instruction* instr, WasmByte op) {
  i.PushInt64FromWord32Pair(masm, 0);
  i.PushInt64FromWord32Pair(masm, 2);
  masm->emit_op(op);
  i.PopWord32PairOutputs(masm, instr->OutputCount() == 2 ? 3 : 1);
}

void AssembleI32PairShift(MacroAssembler* masm, WasmOperandConverter& i,
                          Instruction* instr, WasmByte op) {
  i.PushInt64FromWord32Pair(masm, 0);
  i.PushInt32Input(masm, 2);
  masm->emit_op(WasmByte::kI64ExtendI32U);
  masm->emit_op(op);
  i.PopWord32PairOutputs(masm, instr->OutputCount() == 2 ? 3 : 1);
}

void AssembleI32ReverseBytes(MacroAssembler* masm, WasmOperandConverter& i) {
  i.PushInt32Input(masm, 0);
  masm->I32Const(8);
  masm->emit_op(WasmByte::kI32Rotl);
  masm->I32Const(0x00FF00FF);
  masm->emit_op(WasmByte::kI32And);
  i.PushInt32Input(masm, 0);
  masm->I32Const(8);
  masm->emit_op(WasmByte::kI32Rotr);
  masm->I32Const(static_cast<int32_t>(0xFF00FF00));
  masm->emit_op(WasmByte::kI32And);
  masm->emit_op(WasmByte::kI32Or);
  i.PopInt32Output(masm);
}

constexpr uint32_t kSimdMemoryAlignLog2 = 0;

void PushSimdInput(MacroAssembler* masm, WasmOperandConverter& i,
                   Instruction* instr, size_t index) {
  switch (LocationOperand::cast(instr->InputAt(index))->representation()) {
    case MachineRepresentation::kSimd128:
      masm->PushSimd128RegisterLocal(i.InputDoubleRegister(index));
      return;
    case MachineRepresentation::kFloat64:
      i.PushFloatInput(masm, index, false);
      return;
    case MachineRepresentation::kFloat32:
      i.PushFloatInput(masm, index, true);
      return;
    default:
      i.PushInt32Input(masm, index);
      return;
  }
}

void PopSimdOutput(MacroAssembler* masm, WasmOperandConverter& i,
                   Instruction* instr) {
  if (instr->OutputCount() == 0) return;
  switch (LocationOperand::cast(instr->OutputAt(0))->representation()) {
    case MachineRepresentation::kSimd128:
      masm->PopResultToSimd128Register(i.OutputDoubleRegister());
      return;
    case MachineRepresentation::kFloat64:
      i.PopFloatOutput(masm, false);
      return;
    case MachineRepresentation::kFloat32:
      i.PopFloatOutput(masm, true);
      return;
    default:
      i.PopInt32Output(masm);
      return;
  }
}

void Simd128Immediate(WasmOperandConverter& i, size_t first,
                      uint8_t bytes[kSimd128Size]) {
  for (size_t word = 0; word < kSimd128Size / sizeof(uint32_t); ++word) {
    const uint32_t value = i.InputUint32(first + word);
    memcpy(bytes + word * sizeof(uint32_t), &value, sizeof(uint32_t));
  }
}

void AssembleLoad(MacroAssembler* masm, WasmOperandConverter& i, WasmByte op,
                  uint32_t align_log2) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  masm->MemOp(op, align_log2, offset);
  i.PopInt32Output(masm);
}

void AssembleFloatLoad(MacroAssembler* masm, WasmOperandConverter& i,
                       bool is_f32) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  masm->MemOp(is_f32 ? WasmByte::kF32Load : WasmByte::kF64Load, is_f32 ? 2 : 3,
              offset);
  i.PopFloatOutput(masm, is_f32);
}

void AssembleStore(MacroAssembler* masm, WasmOperandConverter& i, WasmByte op,
                   uint32_t align_log2) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  i.PushInt32Input(masm, index);
  masm->MemOp(op, align_log2, offset);
}

void AssembleFloatStore(MacroAssembler* masm, WasmOperandConverter& i,
                        bool is_f32) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  i.PushFloatInput(masm, index, is_f32);
  masm->MemOp(is_f32 ? WasmByte::kF32Store : WasmByte::kF64Store,
              is_f32 ? 2 : 3, offset);
}

void AssembleAtomicLoad(MacroAssembler* masm, WasmOperandConverter& i,
                        WasmAtomicOpcode op, uint32_t align_log2,
                        std::optional<WasmByte> sign_extend) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  masm->AtomicMemOp(op, align_log2, offset);
  if (sign_extend) masm->emit_op(*sign_extend);
  i.PopInt32Output(masm);
}

void AssembleAtomicStore(MacroAssembler* masm, WasmOperandConverter& i,
                         WasmAtomicOpcode op, uint32_t align_log2) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  i.PushInt32Input(masm, index);
  masm->AtomicMemOp(op, align_log2, offset);
}

void AssembleAtomicRMW(MacroAssembler* masm, WasmOperandConverter& i,
                       WasmAtomicOpcode op, uint32_t align_log2,
                       std::optional<WasmByte> sign_extend,
                       bool compare_exchange) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  if (compare_exchange) {
    i.PushInt32Input(masm, index++);
    if (align_log2 < 2) {
      masm->I32Const(align_log2 == 0 ? 0xFF : 0xFFFF);
      masm->emit_op(WasmByte::kI32And);
    }
  }
  i.PushInt32Input(masm, index);
  masm->AtomicMemOp(op, align_log2, offset);
  if (sign_extend) masm->emit_op(*sign_extend);
  i.PopInt32Output(masm);
}

void AssembleAtomicPair(MacroAssembler* masm, WasmOperandConverter& i,
                        Instruction* instr, WasmAtomicOpcode op, bool has_value,
                        bool compare_exchange, bool has_result) {
  size_t index = 0;
  uint32_t offset = i.PushMemoryOperand(masm, &index);
  if (compare_exchange) {
    i.PushInt64FromWord32Pair(masm, index);
    index += 2;
  }
  if (has_value) i.PushInt64FromWord32Pair(masm, index);
  masm->AtomicMemOp(op, 3, offset);
  if (has_result) {
    i.PopWord32PairOutputs(masm, MiscField::decode(instr->opcode()));
  }
}

void LoadFloat(MacroAssembler* masm, DoubleRegister dst, WasmMemOperand src,
               MachineRepresentation rep) {
  if (rep == MachineRepresentation::kFloat32) {
    masm->LoadFp(dst, src.base, src.offset, WasmByte::kF32Load, 2, true);
  } else if (rep == MachineRepresentation::kSimd128) {
    masm->LoadSimd128(dst, src.base, src.offset);
  } else {
    DCHECK_EQ(rep, MachineRepresentation::kFloat64);
    masm->LoadFp(dst, src.base, src.offset, WasmByte::kF64Load, 3);
  }
}

void StoreFloat(MacroAssembler* masm, WasmMemOperand dst, DoubleRegister src,
                MachineRepresentation rep) {
  if (rep == MachineRepresentation::kFloat32) {
    masm->StoreFp(dst.base, dst.offset, src, WasmByte::kF32Store, 2, true);
  } else if (rep == MachineRepresentation::kSimd128) {
    masm->StoreSimd128(dst.base, dst.offset, src);
  } else {
    DCHECK_EQ(rep, MachineRepresentation::kFloat64);
    masm->StoreFp(dst.base, dst.offset, src, WasmByte::kF64Store, 3);
  }
}

void CopySlot(MacroAssembler* masm, WasmMemOperand dst, WasmMemOperand src,
              MachineRepresentation rep) {
  if (rep == MachineRepresentation::kSimd128) {
    for (int half = 0; half < kSimd128Size; half += kDoubleSize) {
      CopySlot(masm, {dst.base, dst.offset + half},
               {src.base, src.offset + half}, MachineRepresentation::kFloat64);
    }
    return;
  }
  const uint32_t dst_offset = masm->PushPointerAddress(dst.base, dst.offset);
  const uint32_t src_offset = masm->PushPointerAddress(src.base, src.offset);
  if (rep == MachineRepresentation::kFloat64) {
    masm->MemOp(WasmByte::kI64Load, 3, src_offset);
    masm->MemOp(WasmByte::kI64Store, 3, dst_offset);
  } else {
    masm->MemOp(WasmByte::kI32Load, 2, src_offset);
    masm->MemOp(WasmByte::kI32Store, 2, dst_offset);
  }
}

void SwapSlot(MacroAssembler* masm, WasmMemOperand src, WasmMemOperand dst,
              MachineRepresentation rep) {
  if (rep == MachineRepresentation::kSimd128) {
    for (int half = 0; half < kSimd128Size; half += kDoubleSize) {
      SwapSlot(masm, {src.base, src.offset + half},
               {dst.base, dst.offset + half}, MachineRepresentation::kFloat64);
    }
    return;
  }
  const WasmByte load_op = rep == MachineRepresentation::kFloat64
                               ? WasmByte::kI64Load
                               : WasmByte::kI32Load;
  const WasmByte store_op = rep == MachineRepresentation::kFloat64
                                ? WasmByte::kI64Store
                                : WasmByte::kI32Store;
  const uint32_t align_log2 = rep == MachineRepresentation::kFloat64 ? 3 : 2;
  const uint32_t dst_store_off = masm->PushPointerAddress(dst.base, dst.offset);
  const uint32_t src_load_off = masm->PushPointerAddress(src.base, src.offset);
  masm->MemOp(load_op, align_log2, src_load_off);
  const uint32_t src_store_off = masm->PushPointerAddress(src.base, src.offset);
  const uint32_t dst_load_off = masm->PushPointerAddress(dst.base, dst.offset);
  masm->MemOp(load_op, align_log2, dst_load_off);
  masm->MemOp(store_op, align_log2, src_store_off);
  masm->MemOp(store_op, align_log2, dst_store_off);
}

void MoveSimd128Register(MacroAssembler* masm, DoubleRegister dst,
                         DoubleRegister src) {
  if (dst == src) return;
  masm->PushSimd128RegisterLocal(src);
  masm->PopResultToSimd128Register(dst);
}

void LoadEntryFromBuiltinIndex(MacroAssembler* masm, Register builtin_index,
                               Register target) {
  static_assert(kSmiTagSize == 1 && kSmiShiftSize == 0);
  masm->PushRegisterLocal(builtin_index);
  masm->I32Const(kSystemPointerSizeLog2 - kSmiTagSize);
  masm->emit_op(WasmByte::kI32Shl);
  masm->PushRegisterLocal(kRootRegister);
  masm->emit_op(WasmByte::kI32Add);
  masm->PopResultToRegister(target);
  masm->LoadWord(target, target, IsolateData::builtin_entry_table_offset());
}

void LoadCodeEntrypoint(MacroAssembler* masm, Register code_object,
                        Register target) {
  masm->Load(target, code_object, Code::kBuiltinIdOffset - kHeapObjectTag,
             WasmByte::kI32Load16S, 1);
#ifndef V8_JITLESS
  masm->PushRegisterLocal(target);
  masm->I32Const(0);
  masm->emit_op(WasmByte::kI32LtS);
  masm->If();
  masm->LoadSystemPointer(target, code_object,
                          Code::kInstructionStartOffset - kHeapObjectTag);
  masm->Else();
#endif
  masm->PushRegisterLocal(target);
  masm->I32Const(kSystemPointerSizeLog2);
  masm->emit_op(WasmByte::kI32Shl);
  masm->PushRegisterLocal(kRootRegister);
  masm->emit_op(WasmByte::kI32Add);
  masm->PopResultToRegister(target);
  masm->LoadWord(target, target, IsolateData::builtin_entry_table_offset());
#ifndef V8_JITLESS
  masm->End();
#endif
}

#if V8_ENABLE_WEBASSEMBLY
bool IsWasmStubCall(const Constant& constant) {
  return constant.rmode() == RelocInfo::WASM_STUB_CALL;
}

void LoadWasmStubEntry(MacroAssembler* masm, Address builtin, Register target) {
  masm->Move(target, builtin, RelocInfo::WASM_STUB_CALL);
  masm->LoadSystemPointer(target, target, 0);
}

void LoadWasmCallTarget(MacroAssembler* masm, const Constant& constant,
                        Register target) {
  const Address address = static_cast<Address>(
      constant.type() == Constant::kInt64 ? constant.ToInt64()
                                          : constant.ToInt32());
  if (IsWasmStubCall(constant)) {
    LoadWasmStubEntry(masm, address, target);
  } else {
    masm->Move(target, address, constant.rmode());
  }
}

void AssembleWasmTrap(CodeGenerator* gen, Instruction* instr) {
  MacroAssembler* masm = gen->masm();
  WasmOperandConverter i(gen, instr);
  const Address trap_id =
      static_cast<Address>(i.InputInt32(instr->InputCount() - 1));
  gen->AssembleSourcePosition(instr);
  LoadWasmStubEntry(masm, trap_id, w15);
  masm->PushUniformBuiltinArgs();
  masm->CallBuiltinEntry(w15);
  gen->RecordSafepoint(gen->zone()->New<ReferenceMap>(gen->zone()));
  masm->Trap();
}
#endif

uint32_t FPReturnGlobalIndex(DoubleRegister reg) {
  if (reg == d0) return wasm_builtin_abi::kFPReturn0GlobalIndex;
  if (reg == d1) return wasm_builtin_abi::kFPReturn1GlobalIndex;
  UNIMPLEMENTED();
}

void AssembleCallResults(MacroAssembler* masm, Instruction* instr) {
  masm->PopResultToRegister(kReturnRegister0);
  for (size_t index = 0; index < instr->OutputCount(); ++index) {
    LocationOperand* output = LocationOperand::cast(instr->OutputAt(index));
    if (output->IsFPRegister()) {
      DoubleRegister reg = output->GetDoubleRegister();
      masm->GlobalGet(FPReturnGlobalIndex(reg));
      masm->PopResultToDoubleRegister(reg);
    } else if (output->GetRegister() == kReturnRegister1) {
      masm->GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
      masm->PopResultToRegister(kReturnRegister1);
    } else if (output->GetRegister() != kReturnRegister0) {
      UNIMPLEMENTED();
    }
  }
}

void AssembleReturnValues(MacroAssembler* masm,
                          const CallDescriptor* call_descriptor) {
  for (size_t index = 0; index < call_descriptor->ReturnCount(); ++index) {
    LinkageLocation location = call_descriptor->GetReturnLocation(index);
    if (!location.IsRegister()) continue;
    if (IsFloatingPoint(location.GetType().representation())) {
      DoubleRegister reg = DoubleRegister::from_code(location.AsRegister());
      masm->PushDoubleRegisterLocal(reg);
      masm->GlobalSet(FPReturnGlobalIndex(reg));
    } else if (Register::from_code(location.AsRegister()) == kReturnRegister1) {
      masm->PushRegisterLocal(kReturnRegister1);
      masm->GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
    } else if (Register::from_code(location.AsRegister()) != kReturnRegister0) {
      UNIMPLEMENTED();
    }
  }
  masm->PushRegisterLocal(kReturnRegister0);
  masm->Return();
}

int DeoptimizationExitSize(DeoptimizeKind kind) {
  return kind == DeoptimizeKind::kEager ? Deoptimizer::kEagerDeoptExitSize
                                        : Deoptimizer::kLazyDeoptExitSize;
}

uint32_t Simd128DeoptRegisterMask(Instruction* instr) {
  uint32_t mask = 0;
  for (size_t index = 0; index < instr->InputCount(); ++index) {
    InstructionOperand* input = instr->InputAt(index);
    if (!input->IsAllocated()) continue;
    LocationOperand* loc = LocationOperand::cast(input);
    if (loc->IsSimd128Register()) {
      mask |= 1u << loc->register_code();
    }
  }
  return mask;
}

void AssembleDeoptimizationEntryCall(MacroAssembler* masm,
                                     DeoptimizationExit* exit,
                                     const CallDescriptor* call_descriptor,
                                     uint32_t simd128_mask = 0) {
  if (masm->options().is_wasm) {
    if (simd128_mask != 0) {
      for (int code = 0; code < kNumDoubleRegs; ++code) {
        if ((simd128_mask & (1u << code)) == 0) continue;
        masm->StoreSimd128(
            kStackPointerRegister,
            -wasm_builtin_abi::kDeoptSimd128SaveBase + code * kSimd128Size,
            DoubleRegister::from_code(code));
      }
    }
    masm->Move(w14, static_cast<int32_t>(simd128_mask));
  }
  if (masm->deopt_stubs_active()) {
    masm->PublishDeoptExitAddress(exit->label(),
                                  DeoptimizationExitSize(exit->kind()));
    masm->BranchToDeoptStub(exit->kind());
    return;
  }
  masm->CallDeoptimizationEntry(
      Deoptimizer::GetDeoptimizationEntry(exit->kind()), exit->label(),
      DeoptimizationExitSize(exit->kind()));
  masm->ReleaseHostFrame();
  AssembleReturnValues(masm, call_descriptor);
}

uint32_t CCallTypeIndex(int num_gp, int num_fp,
                        MachineRepresentation return_rep) {
  const int max_arity = static_cast<int>(wasm_builtin_abi::kMaxCCallArity);
  if (num_fp == 0 && return_rep == MachineRepresentation::kNone) {
    if (num_gp <= max_arity) {
      return wasm_builtin_abi::I32VoidCallTypeIndex(num_gp);
    }
  } else if (num_fp == 0 && !IsFloatingPoint(return_rep)) {
    if (num_gp <= max_arity) return wasm_builtin_abi::I32CallTypeIndex(num_gp);
    if (num_gp == max_arity + 1) {
      return wasm_builtin_abi::kWideI32CallTypeIndex;
    }
  } else if (num_gp == 0 && return_rep == MachineRepresentation::kFloat64 &&
             num_fp <= max_arity) {
    return wasm_builtin_abi::F64CallTypeIndex(num_fp);
  }
  UNIMPLEMENTED();
}

int AssembleCallCFunction(
    MacroAssembler* masm, Register function,
    base::Vector<const Register> gp_arguments, int num_fp,
    MachineRepresentation return_rep,
    SetIsolateDataSlots set_isolate_data_slots = SetIsolateDataSlots::kYes,
    int num_stack_arguments = 0) {
  const uint32_t type_index = CCallTypeIndex(
      static_cast<int>(gp_arguments.size()) + num_stack_arguments, num_fp,
      return_rep);
  int caller_pc = -1;
  if (set_isolate_data_slots == SetIsolateDataSlots::kYes) {
    caller_pc = masm->PushCodeAddress(0);
    masm->PopResultToRegister(w14);
    masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_pc_offset(),
                    w14);
    masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_fp_offset(),
                    kFramePointerRegister);
  }
  masm->PushRegisterLocal(kStackPointerRegister);
  masm->TeeRegisterLocal(w14);
  masm->I32Const(-base::OS::ActivationFrameAlignment());
  masm->emit_op(WasmByte::kI32And);
  masm->PopResultToRegister(kStackPointerRegister);
  for (Register argument : gp_arguments) {
    masm->PushRegisterLocal(argument);
  }
  for (int index = 0; index < num_stack_arguments; ++index) {
    masm->PushRegisterLocal(w14);
    masm->MemOp(WasmByte::kI32Load, 2, index * kSystemPointerSize);
  }
  for (int index = 0; index < num_fp; ++index) {
    masm->PushDoubleRegisterLocal(DoubleRegister::from_code(index));
  }
  masm->PushRegisterLocal(function);
  masm->CallCFunction(type_index);
  const int pc_offset = masm->pc_offset();
  if (caller_pc >= 0) masm->PatchCodeAddress(caller_pc, pc_offset);
  if (return_rep == MachineRepresentation::kFloat64) {
    masm->PopResultToDoubleRegister(kFPReturnRegister0);
  } else if (return_rep != MachineRepresentation::kNone) {
    masm->PopResultToRegister(kReturnRegister0);
  }
  masm->Move(kStackPointerRegister, w14);
  if (num_stack_arguments != 0) {
    masm->AddImm(kStackPointerRegister, kStackPointerRegister,
                 num_stack_arguments * kSystemPointerSize);
  }
  if (set_isolate_data_slots == SetIsolateDataSlots::kYes) {
    masm->Move(w14, 0);
    masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_fp_offset(),
                    w14);
  }
  return pc_offset;
}

int AssembleCallCodeEntry(MacroAssembler* masm, Register entry) {
  DCHECK_NE(entry, w14);
  const int caller_pc = masm->PushCodeAddress(0);
  masm->PopResultToRegister(w14);
  masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_pc_offset(),
                  w14);
  masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_fp_offset(),
                  kFramePointerRegister);
  masm->PushUniformBuiltinArgs();
  masm->Call(entry);
  const int pc_offset = masm->pc_offset();
  masm->PatchCodeAddress(caller_pc, pc_offset);
  masm->PopResultToRegister(kReturnRegister0);
  masm->Move(w14, 0);
  masm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_fp_offset(),
                  w14);
  return pc_offset;
}

void AssembleBinarySearchSwitchRange(MacroAssembler* masm,
                                     InstructionSequence* code, Register input,
                                     RpoNumber def_block,
                                     std::pair<int32_t, RpoNumber>* begin,
                                     std::pair<int32_t, RpoNumber>* end) {
  if (end - begin < CodeGenerator::kBinarySearchSwitchMinimalCases) {
    for (; begin != end; ++begin) {
      masm->PushRegisterLocal(input);
      masm->I32Const(begin->first);
      masm->emit_op(WasmByte::kI32Eq);
      masm->If();
      masm->BranchToBlock(AoNumber(code, begin->second));
      masm->End();
    }
    masm->BranchToBlock(AoNumber(code, def_block));
    return;
  }
  auto middle = begin + (end - begin) / 2;
  masm->PushRegisterLocal(input);
  masm->I32Const(middle->first);
  masm->emit_op(WasmByte::kI32LtS);
  masm->If();
  AssembleBinarySearchSwitchRange(masm, code, input, def_block, begin, middle);
  masm->End();
  AssembleBinarySearchSwitchRange(masm, code, input, def_block, middle, end);
}

void AdjustStackPointerForTailCall(MacroAssembler* masm,
                                   FrameAccessState* state,
                                   int new_slot_above_sp,
                                   bool allow_shrinkage = true) {
  int current_sp_offset = state->GetSPToFPSlotCount() +
                          StandardFrameConstants::kFixedSlotCountAboveFp;
  int stack_slot_delta = new_slot_above_sp - current_sp_offset;
  if (stack_slot_delta > 0) {
    masm->SubImm(kStackPointerRegister, kStackPointerRegister,
                 stack_slot_delta * kSystemPointerSize);
    state->IncreaseSPDelta(stack_slot_delta);
  } else if (allow_shrinkage && stack_slot_delta < 0) {
    masm->AddImm(kStackPointerRegister, kStackPointerRegister,
                 -stack_slot_delta * kSystemPointerSize);
    state->IncreaseSPDelta(stack_slot_delta);
  }
}

}  // namespace

#define I32_BINOP_LIST(V)   \
  V(kWasmI32Add, kI32Add)   \
  V(kWasmI32Sub, kI32Sub)   \
  V(kWasmI32Mul, kI32Mul)   \
  V(kWasmI32DivS, kI32DivS) \
  V(kWasmI32DivU, kI32DivU) \
  V(kWasmI32RemS, kI32RemS) \
  V(kWasmI32RemU, kI32RemU) \
  V(kWasmI32And, kI32And)   \
  V(kWasmI32Or, kI32Or)     \
  V(kWasmI32Xor, kI32Xor)   \
  V(kWasmI32Shl, kI32Shl)   \
  V(kWasmI32ShrS, kI32ShrS) \
  V(kWasmI32ShrU, kI32ShrU) \
  V(kWasmI32Rotl, kI32Rotl) \
  V(kWasmI32Rotr, kI32Rotr)

#define I32_UNOP_LIST(V)            \
  V(kWasmI32Clz, kI32Clz)           \
  V(kWasmI32Ctz, kI32Ctz)           \
  V(kWasmI32Popcnt, kI32Popcnt)     \
  V(kWasmI32Extend8S, kI32Extend8S) \
  V(kWasmI32Extend16S, kI32Extend16S)

#define FLOAT_BINOP_LIST(V)      \
  V(kWasmF32Add, kF32Add, true)  \
  V(kWasmF32Sub, kF32Sub, true)  \
  V(kWasmF32Mul, kF32Mul, true)  \
  V(kWasmF32Div, kF32Div, true)  \
  V(kWasmF32Min, kF32Min, true)  \
  V(kWasmF32Max, kF32Max, true)  \
  V(kWasmF64Add, kF64Add, false) \
  V(kWasmF64Sub, kF64Sub, false) \
  V(kWasmF64Mul, kF64Mul, false) \
  V(kWasmF64Div, kF64Div, false) \
  V(kWasmF64Min, kF64Min, false) \
  V(kWasmF64Max, kF64Max, false)

#define FLOAT_UNOP_LIST(V)                 \
  V(kWasmF32Abs, kF32Abs, true)            \
  V(kWasmF32Neg, kF32Neg, true)            \
  V(kWasmF32Sqrt, kF32Sqrt, true)          \
  V(kWasmF32Ceil, kF32Ceil, true)          \
  V(kWasmF32Floor, kF32Floor, true)        \
  V(kWasmF32Trunc, kF32Trunc, true)        \
  V(kWasmF32Nearest, kF32NearestInt, true) \
  V(kWasmF64Abs, kF64Abs, false)           \
  V(kWasmF64Neg, kF64Neg, false)           \
  V(kWasmF64Sqrt, kF64Sqrt, false)         \
  V(kWasmF64Ceil, kF64Ceil, false)         \
  V(kWasmF64Floor, kF64Floor, false)       \
  V(kWasmF64Trunc, kF64Trunc, false)       \
  V(kWasmF64Nearest, kF64NearestInt, false)

#define LOAD_LIST(V)                 \
  V(kWasmI32Load, kI32Load, 2)       \
  V(kWasmI32Load8S, kI32Load8S, 0)   \
  V(kWasmI32Load8U, kI32Load8U, 0)   \
  V(kWasmI32Load16S, kI32Load16S, 1) \
  V(kWasmI32Load16U, kI32Load16U, 1)

#define STORE_LIST(V)              \
  V(kWasmI32Store, kI32Store, 2)   \
  V(kWasmI32Store8, kI32Store8, 0) \
  V(kWasmI32Store16, kI32Store16, 1)

#define IEEE754_LIST(V) \
  V(Acos, acos, 1)      \
  V(Acosh, acosh, 1)    \
  V(Asin, asin, 1)      \
  V(Asinh, asinh, 1)    \
  V(Atan, atan, 1)      \
  V(Atanh, atanh, 1)    \
  V(Atan2, atan2, 2)    \
  V(Cbrt, cbrt, 1)      \
  V(Cos, cos, 1)        \
  V(Cosh, cosh, 1)      \
  V(Exp, exp, 1)        \
  V(Expm1, expm1, 1)    \
  V(Log, log, 1)        \
  V(Log1p, log1p, 1)    \
  V(Log10, log10, 1)    \
  V(Log2, log2, 1)      \
  V(Pow, pow, 2)        \
  V(Sin, sin, 1)        \
  V(Sinh, sinh, 1)      \
  V(Tan, tan, 1)        \
  V(Tanh, tanh, 1)

void CodeGenerator::AssembleDeconstructFrame() {
  __ LeaveFrame(StackFrame::MANUAL);
}

void CodeGenerator::AssemblePrepareTailCall() {
  if (frame_access_state()->has_frame()) {
    __ ReleaseHostFrame();
    __ PublishCallerPCFromFrame();
    __ LoadWord(kFramePointerRegister, kFramePointerRegister,
                StandardFrameConstants::kCallerFPOffset);
  }
  frame_access_state()->SetFrameAccessToSP();
}

void CodeGenerator::AssembleTailCallBeforeGap(Instruction* instr,
                                              int first_unused_slot_offset) {
  AdjustStackPointerForTailCall(masm(), frame_access_state(),
                                first_unused_slot_offset, false);
}

void CodeGenerator::AssembleTailCallAfterGap(Instruction* instr,
                                             int first_unused_slot_offset) {
  AdjustStackPointerForTailCall(masm(), frame_access_state(),
                                first_unused_slot_offset);
}

void CodeGenerator::AssembleCodeStartRegisterCheck() {}

void CodeGenerator::AssembleDispatchHandleRegisterCheck() {}

void CodeGenerator::AssertNotDeoptimized() { __ AssertNotDeoptimized(); }

void CodeGenerator::AssembleBlockEntry(const InstructionBlock* block) {
  if (block == instructions()->ao_blocks().front()) {
    uint32_t block_count = 0;
    for (const InstructionBlock* b : instructions()->ao_blocks()) {
      if (!b->omitted_by_jump_threading()) ++block_count;
    }
    std::vector<std::pair<uint32_t, uint32_t>> edges;
    for (const InstructionBlock* b : instructions()->ao_blocks()) {
      if (b->omitted_by_jump_threading()) continue;
      const uint32_t from = static_cast<uint32_t>(b->ao_number().ToInt());
      for (RpoNumber succ : b->successors()) {
        if (instructions()
                ->InstructionBlockAt(succ)
                ->omitted_by_jump_threading()) {
          continue;
        }
        edges.emplace_back(from, AoNumber(instructions(), succ));
      }
      for (int idx = b->code_start(); idx < b->code_end(); ++idx) {
        const Instruction* ins = instructions()->InstructionAt(idx);
        for (size_t k = 0; k < ins->InputCount(); ++k) {
          const InstructionOperand* op = ins->InputAt(k);
          if (!op->IsImmediate()) continue;
          const ImmediateOperand* imm = ImmediateOperand::cast(op);
          if (imm->type() != ImmediateOperand::INDEXED_RPO) continue;
          const RpoNumber target =
              instructions()->GetImmediate(imm).ToRpoNumber();
          edges.emplace_back(from, AoNumber(instructions(), target));
        }
      }
    }
    if (__ control_depth() == 0) {
      if (info()->code_kind() == CodeKind::BYTECODE_HANDLER) {
        __ EmitBytecodeHandlerPrologue();
      } else if (info()->code_kind() == CodeKind::BUILTIN &&
                 MacroAssembler::IsPureFp1Builtin(info()->builtin())) {
        __ EmitPureFp1BuiltinPrologue();
      } else if (info()->code_kind() == CodeKind::BUILTIN &&
                 MacroAssembler::IsFp1Builtin(info()->builtin())) {
        __ EmitFp1BuiltinPrologue(
            MacroAssembler::Fp1BuiltinParamRegister(info()->builtin()));
      } else if (info()->code_kind() == CodeKind::BUILTIN &&
                 MacroAssembler::IsWriteBarrierBuiltin(info()->builtin())) {
        __ EmitWriteBarrierPrologue();
      } else {
        __ EmitUniformPrologue();
      }
    }
#ifndef V8_JITLESS
    if (info()->IsOptimizing()) {
      __ BeginRestartFrameCatch();
      __ BeginDeoptStubs();
    }
#endif
    __ BeginBlockGraph(block_count, edges);
  }
  if (!block->omitted_by_jump_threading()) {
    __ BeginBlockBody(static_cast<uint32_t>(block->ao_number().ToInt()));
  }
}

CodeGenerator::CodeGenResult CodeGenerator::AssembleArchInstruction(
    Instruction* instr) {
  WasmOperandConverter i(this, instr);
  InstructionCode opcode = instr->opcode();
  ArchOpcode arch_opcode = ArchOpcodeField::decode(opcode);

  bool lazy_deopt_on_throw = false;
  auto begin_call = [&]() {
    __ set_records_call_return_address(
        info()->IsOptimizing() &&
        instr->HasCallDescriptorFlag(CallDescriptor::kNeedsFrameState));
    if (!instr->HasCallDescriptorFlag(CallDescriptor::kHasExceptionHandler)) {
      return RpoNumber::Invalid();
    }
    DCHECK(!instr->HasCallDescriptorFlag(CallDescriptor::kHasEffectHandler));
    Constant handler = i.ToConstant(instr->InputAt(instr->InputCount() - 1));
    if (handler.type() != Constant::kRpoNumber) {
      DCHECK_EQ(kLazyDeoptOnThrowSentinel, handler.ToInt32());
      lazy_deopt_on_throw = true;
    }
    __ SaveHostStackUsed();
    __ Block();
    __ Block();
    __ TryTable(WasmValType::kVoid, MacroAssembler::CatchKind::kCatch,
                wasm_builtin_abi::kExceptionTagIndex, 0);
    return lazy_deopt_on_throw ? RpoNumber::FromInt(0) : handler.ToRpoNumber();
  };

  auto lazy_throw_deopt = [&](Register exception) {
    DCHECK(!AreAliased(exception, w14, w15));
    DeoptimizationExit* exit = deoptimization_exits_.back();
    DCHECK(exit->kind() == DeoptimizeKind::kLazy ||
           exit->kind() == DeoptimizeKind::kLazyAfterFastCall);
    __ Move(kInterpreterAccumulatorRegister, exception);
#ifdef V8_JITLESS
    UNREACHABLE();
#else
    __ LoadAddress(
        w14, ExternalReference::address_of_deoptimizer_lazy_throw(isolate()));
    __ Move(w15, 1);
    __ Store(w14, 0, w15, WasmByte::kI32Store8, 0);
#endif
    if (masm()->options().is_wasm) __ Move(w14, 0);
    if (masm()->deopt_stubs_active()) {
      __ PublishDeoptExitAddress(exit->label(),
                                 Deoptimizer::kLazyDeoptExitSize);
      __ BranchToDeoptStub(DeoptimizeKind::kLazy);
      return;
    }
    __ CallDeoptimizationEntry(Builtin::kDeoptimizationEntry_Lazy,
                               exit->label(), Deoptimizer::kLazyDeoptExitSize);
    __ ReleaseHostFrame();
    AssembleReturnValues(masm(), linkage()->GetIncomingDescriptor());
  };

  auto end_call = [&](RpoNumber handler) {
    __ set_records_call_return_address(false);
    if (!handler.IsValid()) return;
    __ End();
    __ Br(1);
    __ End();
    __ SubImm(kStackPointerRegister, kFramePointerRegister,
              (frame()->GetTotalFrameSlotCount() -
               StandardFrameConstants::kFixedSlotCountAboveFp) *
                  kSystemPointerSize);
    __ RestoreHostStackUsed();
    bool wasm_function = false;
#if V8_ENABLE_WEBASSEMBLY
    wasm_function = info()->IsWasm();
    if (wasm_function) {
      __ LoadAddress(kCArgRegs[0], ExternalReference::isolate_address());
      __ LoadAddress(w15, ExternalReference::wasm_exception_is_catchable());
      const int pc_offset =
          AssembleCallCFunction(masm(), w15, base::VectorOf(kCArgRegs, 1), 0,
                                MachineRepresentation::kWord32);
      RecordSafepoint(instr->reference_map(), pc_offset);
      __ PushRegisterLocal(kReturnRegister0);
      __ emit_op(WasmByte::kI32Eqz);
      __ If();
      __ Throw(wasm_builtin_abi::kExceptionTagIndex);
      __ End();
    }
#endif
    __ LoadAddress(w15, ExternalReference::Create(IsolateFieldId::kException));
    __ LoadWord(kReturnRegister0, w15, 0);
    if (!wasm_function) {
      __ PushRegisterLocal(kReturnRegister0);
      __ LoadRoot(w14, RootIndex::kTerminationException);
      __ PushRegisterLocal(w14);
      __ emit_op(WasmByte::kI32Eq);
      __ If();
      __ Throw(wasm_builtin_abi::kExceptionTagIndex);
      __ End();
    }
    __ LoadRoot(w14, RootIndex::kTheHoleValue);
    __ StoreWord(w15, 0, w14);
    if (lazy_deopt_on_throw) {
      lazy_throw_deopt(kReturnRegister0);
    } else {
      if (instr->HasCallDescriptorFlag(CallDescriptor::kNeedsFrameState)) {
        __ PushCodeIsMarkedForDeoptimization();
        __ RecordBranchHint(false);
        __ If();
        lazy_throw_deopt(kReturnRegister0);
        __ End();
      }
      __ BranchToBlock(AoNumber(instructions(), handler));
    }
    __ End();
  };

  auto lazy_deopt_check = [&]() {
    if (!instr->HasCallDescriptorFlag(CallDescriptor::kNeedsFrameState)) {
      return;
    }
    DeoptimizationExit* exit = deoptimization_exits_.back();
    DCHECK(exit->kind() == DeoptimizeKind::kLazy ||
           exit->kind() == DeoptimizeKind::kLazyAfterFastCall);
    __ PushCodeIsMarkedForDeoptimization();
    __ RecordBranchHint(false);
    __ If();
    if (exit->kind() == DeoptimizeKind::kLazyAfterFastCall &&
        instr->HasCallDescriptorFlag(CallDescriptor::kHasExceptionHandler)) {
      __ LoadAddress(w15,
                     ExternalReference::Create(IsolateFieldId::kException));
      __ LoadWord(kInterpreterAccumulatorRegister, w15, 0);
      __ LoadRoot(w14, RootIndex::kTheHoleValue);
      __ PushRegisterLocal(kInterpreterAccumulatorRegister);
      __ PushRegisterLocal(w14);
      __ emit_op(WasmByte::kI32Ne);
      __ RecordBranchHint(false);
      __ If();
      __ PushRegisterLocal(kInterpreterAccumulatorRegister);
      __ LoadRoot(w14, RootIndex::kTerminationException);
      __ PushRegisterLocal(w14);
      __ emit_op(WasmByte::kI32Eq);
      __ RecordBranchHint(false);
      __ If();
      __ Throw(wasm_builtin_abi::kExceptionTagIndex);
      __ End();
      __ LoadRoot(w14, RootIndex::kTheHoleValue);
      __ StoreWord(w15, 0, w14);
      lazy_throw_deopt(kInterpreterAccumulatorRegister);
      __ End();
    }
    AssembleDeoptimizationEntryCall(masm(), exit,
                                    linkage()->GetIncomingDescriptor());
    __ End();
  };

  auto builtin_target = [&]() {
    Builtin builtin = Builtin::kNoBuiltinId;
    CHECK(isolate()->builtins()->IsBuiltinHandle(i.InputCode(0), &builtin));
    return builtin;
  };

  switch (arch_opcode) {
    case kArchCallCodeObject: {
      RpoNumber handler = begin_call();
      if (HasImmediateInput(instr, 0)) {
        Builtin builtin = builtin_target();
        __ PushBuiltinArgs(builtin);
        __ CallBuiltin(builtin);
      } else {
        LoadCodeEntrypoint(masm(), i.InputRegister(0), w15);
        const auto fp_abi = static_cast<wasm_builtin_abi::FpBuiltinAbi>(
            AddressingModeField::decode(instr->opcode()));
        switch (fp_abi) {
          case wasm_builtin_abi::FpBuiltinAbi::kPureD0: {
            __ PushPureFp1BuiltinArgs(d0);
            const int return_address = __ PublishReturnAddress();
            __ PushRegisterLocal(w15);
            __ Assembler::CallIndirect(
                wasm_builtin_abi::kPureFp1BuiltinTypeIndex,
                wasm_builtin_abi::kFunctionTableIndex);
            __ BindReturnAddress(return_address);
            break;
          }
          case wasm_builtin_abi::FpBuiltinAbi::kGeneralD0:
          case wasm_builtin_abi::FpBuiltinAbi::kGeneralD1: {
            const DoubleRegister fp_reg =
                fp_abi == wasm_builtin_abi::FpBuiltinAbi::kGeneralD1 ? d1 : d0;
            __ PushUniformBuiltinArgs();
            __ PushDoubleRegisterLocal(fp_reg);
            const int return_address = __ PublishReturnAddress();
            __ PushRegisterLocal(w15);
            __ Assembler::CallIndirect(wasm_builtin_abi::kFp1BuiltinTypeIndex,
                                       wasm_builtin_abi::kFunctionTableIndex);
            __ BindReturnAddress(return_address);
            break;
          }
          case wasm_builtin_abi::FpBuiltinAbi::kNone: {
            const int return_address = __ PublishReturnAddress();
            __ CallEntryFast(w15);
            __ BindReturnAddress(return_address);
            break;
          }
        }
      }
      RecordCallPosition(instr);
      AssembleCallResults(masm(), instr);
      end_call(handler);
      lazy_deopt_check();
      frame_access_state()->ClearSPDelta();
      break;
    }
    case kArchCallBuiltinPointer: {
      DCHECK(!HasImmediateInput(instr, 0));
      RpoNumber handler = begin_call();
      LoadEntryFromBuiltinIndex(masm(), i.InputRegister(0), w15);
      const auto fp_abi = static_cast<wasm_builtin_abi::FpBuiltinAbi>(
          AddressingModeField::decode(instr->opcode()));
      switch (fp_abi) {
        case wasm_builtin_abi::FpBuiltinAbi::kPureD0: {
          __ PushPureFp1BuiltinArgs(d0);
          const int return_address = __ PublishReturnAddress();
          __ PushRegisterLocal(w15);
          __ Assembler::CallIndirect(
              wasm_builtin_abi::kPureFp1BuiltinTypeIndex,
              wasm_builtin_abi::kFunctionTableIndex);
          __ BindReturnAddress(return_address);
          break;
        }
        case wasm_builtin_abi::FpBuiltinAbi::kGeneralD0:
        case wasm_builtin_abi::FpBuiltinAbi::kGeneralD1: {
          const DoubleRegister fp_reg =
              fp_abi == wasm_builtin_abi::FpBuiltinAbi::kGeneralD1 ? d1 : d0;
          __ PushUniformBuiltinArgs();
          __ PushDoubleRegisterLocal(fp_reg);
          const int return_address = __ PublishReturnAddress();
          __ PushRegisterLocal(w15);
          __ Assembler::CallIndirect(wasm_builtin_abi::kFp1BuiltinTypeIndex,
                                     wasm_builtin_abi::kFunctionTableIndex);
          __ BindReturnAddress(return_address);
          break;
        }
        case wasm_builtin_abi::FpBuiltinAbi::kNone: {
          __ PushUniformBuiltinArgs();
          __ CallBuiltinEntry(w15);
          break;
        }
      }
      RecordCallPosition(instr);
      AssembleCallResults(masm(), instr);
      end_call(handler);
      lazy_deopt_check();
      frame_access_state()->ClearSPDelta();
      break;
    }
    case kArchTailCallCodeObject: {
      if (HasImmediateInput(instr, 0)) {
        Builtin builtin = builtin_target();
        __ PushBuiltinArgs(builtin);
        __ TailCallBuiltin(builtin);
      } else {
        LoadCodeEntrypoint(masm(), i.InputRegister(0), w15);
        const auto fp_abi = static_cast<wasm_builtin_abi::FpBuiltinAbi>(
            AddressingModeField::decode(instr->opcode()));
        switch (fp_abi) {
          case wasm_builtin_abi::FpBuiltinAbi::kPureD0:
            __ PushPureFp1BuiltinArgs(d0);
            __ PushRegisterLocal(w15);
            __ Assembler::ReturnCallIndirect(
                wasm_builtin_abi::kPureFp1BuiltinTypeIndex,
                wasm_builtin_abi::kFunctionTableIndex);
            break;
          case wasm_builtin_abi::FpBuiltinAbi::kGeneralD0:
          case wasm_builtin_abi::FpBuiltinAbi::kGeneralD1: {
            const DoubleRegister fp_reg =
                fp_abi == wasm_builtin_abi::FpBuiltinAbi::kGeneralD1 ? d1 : d0;
            __ PushUniformBuiltinArgs();
            __ PushDoubleRegisterLocal(fp_reg);
            __ PushRegisterLocal(w15);
            __ Assembler::ReturnCallIndirect(
                wasm_builtin_abi::kFp1BuiltinTypeIndex,
                wasm_builtin_abi::kFunctionTableIndex);
            break;
          }
          case wasm_builtin_abi::FpBuiltinAbi::kNone:
            __ TailCallEntryFast(w15);
            break;
        }
      }
      frame_access_state()->ClearSPDelta();
      frame_access_state()->SetFrameAccessToDefault();
      break;
    }
    case kArchTailCallAddress: {
      CHECK(!HasImmediateInput(instr, 0));
      if (info()->code_kind() == CodeKind::BYTECODE_HANDLER) {
        __ PushBytecodeHandlerArgs();
        __ TailCallBytecodeHandlerEntry(i.InputRegister(0));
      } else {
        __ PushUniformBuiltinArgs();
        __ TailCallBuiltinEntry(i.InputRegister(0));
      }
      frame_access_state()->ClearSPDelta();
      frame_access_state()->SetFrameAccessToDefault();
      break;
    }
#if V8_ENABLE_WEBASSEMBLY
    case kArchCallWasmFunction:
    case kArchCallWasmFunctionIndirect: {
      RpoNumber handler = begin_call();
      Register target = w15;
      bool builtin_entry = false;
      Builtin stub_builtin = Builtin::kNoBuiltinId;
      if (HasImmediateInput(instr, 0)) {
        DCHECK_EQ(arch_opcode, kArchCallWasmFunction);
        const Constant constant = i.ToConstant(instr->InputAt(0));
        LoadWasmCallTarget(masm(), constant, target);
        builtin_entry = IsWasmStubCall(constant);
        if (builtin_entry) {
          const Address address = static_cast<Address>(
              constant.type() == Constant::kInt64 ? constant.ToInt64()
                                                  : constant.ToInt32());
          stub_builtin = Builtins::FromInt(static_cast<int>(address));
        }
      } else if (arch_opcode == kArchCallWasmFunctionIndirect) {
        __ LoadWasmCodePointerEntrypoint(target, i.InputRegister(0));
      } else {
        target = i.InputRegister(0);
      }
      if (builtin_entry) {
        __ PushBuiltinArgs(stub_builtin);
        const int return_address = __ PublishReturnAddress();
        __ PushRegisterLocal(target);
        __ Assembler::CallIndirect(MacroAssembler::BuiltinTypeIndex(stub_builtin),
                        wasm_builtin_abi::kFunctionTableIndex);
        __ BindReturnAddress(return_address);
      } else {
        const int return_address = __ PublishReturnAddress();
        __ CallEntryFast(target);
        __ BindReturnAddress(return_address);
      }
      RecordCallPosition(instr);
      AssembleCallResults(masm(), instr);
      end_call(handler);
      lazy_deopt_check();
      frame_access_state()->ClearSPDelta();
      break;
    }
    case kArchTailCallWasm:
    case kArchTailCallWasmIndirect: {
      Register target = w15;
      bool builtin_entry = false;
      Builtin stub_builtin = Builtin::kNoBuiltinId;
      if (HasImmediateInput(instr, 0)) {
        DCHECK_EQ(arch_opcode, kArchTailCallWasm);
        const Constant constant = i.ToConstant(instr->InputAt(0));
        LoadWasmCallTarget(masm(), constant, target);
        builtin_entry = IsWasmStubCall(constant);
        if (builtin_entry) {
          const Address address = static_cast<Address>(
              constant.type() == Constant::kInt64 ? constant.ToInt64()
                                                  : constant.ToInt32());
          stub_builtin = Builtins::FromInt(static_cast<int>(address));
        }
      } else if (arch_opcode == kArchTailCallWasmIndirect) {
        __ LoadWasmCodePointerEntrypoint(target, i.InputRegister(0));
      } else {
        target = i.InputRegister(0);
      }
      if (builtin_entry) {
        __ PushBuiltinArgs(stub_builtin);
        __ PushRegisterLocal(target);
        __ Assembler::ReturnCallIndirect(MacroAssembler::BuiltinTypeIndex(stub_builtin),
                              wasm_builtin_abi::kFunctionTableIndex);
      } else {
        __ TailCallEntryFast(target);
      }
      frame_access_state()->ClearSPDelta();
      frame_access_state()->SetFrameAccessToDefault();
      break;
    }
#endif
    case kArchCallCFunction: {
      uint32_t param_counts = i.InputUint32(instr->InputCount() - 1);
      int const num_gp_parameters = ParamField::decode(param_counts);
      int const num_fp_parameters = FPParamField::decode(param_counts);
      if (instr->OutputCount() > 1) UNIMPLEMENTED();
      MachineRepresentation return_rep =
          instr->OutputCount() == 0 ||
                  CCallVoidResultField::decode(param_counts)
              ? MachineRepresentation::kNone
              : LocationOperand::cast(instr->OutputAt(0))->representation();
      Register function = w15;
      if (HasImmediateInput(instr, 0)) {
        __ LoadAddress(function, i.InputExternalReference(0));
      } else {
        function = i.InputRegister(0);
      }
      if (CCallCodeEntryField::decode(param_counts)) {
        DCHECK_EQ(0, num_fp_parameters);
        DCHECK_GE(static_cast<int>(arraysize(kCArgRegs)), num_gp_parameters);
        DCHECK(!CCallVoidResultField::decode(param_counts));
        const int pc_offset = AssembleCallCodeEntry(masm(), function);
        RecordSafepoint(instr->reference_map(), pc_offset);
        frame_access_state()->SetFrameAccessToDefault();
        frame_access_state()->ClearSPDelta();
        break;
      }
      SetIsolateDataSlots set_isolate_data_slots = SetIsolateDataSlots::kYes;
      int calling_pc = -1;
#if V8_ENABLE_WEBASSEMBLY
      if (linkage()->GetIncomingDescriptor()->IsWasmCapiFunction()) {
        calling_pc = __ PushCodeAddress(0);
        __ PopResultToRegister(w14);
        __ StoreWord(kFramePointerRegister,
                     WasmExitFrameConstants::kCallingPCOffset, w14);
        set_isolate_data_slots = SetIsolateDataSlots::kNo;
      }
#endif
      const int num_register_parameters =
          std::min(num_gp_parameters, static_cast<int>(arraysize(kCArgRegs)));
      __ set_records_call_return_address(
          info()->IsOptimizing() &&
          instr->HasCallDescriptorFlag(CallDescriptor::kNeedsFrameState));
      int pc_offset = AssembleCallCFunction(
          masm(), function, base::VectorOf(kCArgRegs, num_register_parameters),
          num_fp_parameters, return_rep, set_isolate_data_slots,
          num_gp_parameters - num_register_parameters);
      __ set_records_call_return_address(false);
      if (calling_pc >= 0) __ PatchCodeAddress(calling_pc, pc_offset);
      RecordSafepoint(instr->reference_map(), pc_offset);
      if (instr->HasCallDescriptorFlag(CallDescriptor::kHasExceptionHandler)) {
        handlers_.push_back({nullptr, pc_offset});
      }
      if (instr->HasCallDescriptorFlag(CallDescriptor::kNeedsFrameState)) {
        RecordDeoptInfo(instr, pc_offset);
        lazy_deopt_check();
      }
      frame_access_state()->SetFrameAccessToDefault();
      frame_access_state()->ClearSPDelta();
      break;
    }
    case kArchPrepareCallCFunction:
    case kArchSaveCallerRegisters:
    case kArchRestoreCallerRegisters:
      break;
    case kArchPrepareTailCall:
      AssemblePrepareTailCall();
      break;
    case kArchJmp:
      AssembleArchJump(i.InputRpo(0));
      break;
    case kArchBinarySearchSwitch:
      AssembleArchBinarySearchSwitch(instr);
      break;
    case kArchTableSwitch:
      AssembleArchTableSwitch(instr);
      break;
    case kArchAbortCSADcheck:
      DCHECK(i.InputRegister(0) == w1);
      __ PushUniformBuiltinArgs();
      __ CallBuiltin(Builtin::kAbortCSADcheck);
      __ emit_op(WasmByte::kDrop);
      __ Trap();
      break;
    case kArchDebugBreak:
      __ DebugBreak();
      break;
#if V8_ENABLE_WEBASSEMBLY
    case kArchTrap:
      AssembleWasmTrap(this, instr);
      break;
#endif
    case kArchComment:
    case kArchNop:
    case kArchPause:
      break;
    case kArchRet:
      AssembleReturn(instr->InputAt(0));
      break;
    case kArchFramePointer:
      __ Move(i.OutputRegister(), kFramePointerRegister);
      break;
    case kArchParentFramePointer:
      if (frame_access_state()->has_frame()) {
        __ LoadWord(i.OutputRegister(), kFramePointerRegister, 0);
      } else {
        __ Move(i.OutputRegister(), kFramePointerRegister);
      }
      break;
    case kArchRootPointer:
      __ Move(i.OutputRegister(), kRootRegister);
      break;
#if V8_ENABLE_WEBASSEMBLY
    case kArchStackPointer:
      __ Move(i.OutputRegister(), kStackPointerRegister);
      break;
    case kArchSetStackPointer:
      __ Move(kStackPointerRegister, i.InputRegister(0));
      break;
#endif
    case kArchStackSlot: {
      FrameOffset offset =
          frame_access_state()->GetFrameOffset(i.InputInt32(0));
      Register base = offset.from_stack_pointer() ? kStackPointerRegister
                                                  : kFramePointerRegister;
      __ AddImm(i.OutputRegister(), base, offset.offset());
      break;
    }
    case kArchStackCheckOffset:
      __ Move(i.OutputRegister(), Smi::FromInt(GetStackCheckOffset()));
      break;
    case kArchStackPointerGreaterThan:
      break;
    case kArchTruncateDoubleToI:
      __ TruncateDoubleToI(i.OutputRegister(), i.InputDoubleRegister(0));
      break;
    case kArchStoreWithWriteBarrier:
    case kArchAtomicStoreWithWriteBarrier: {
      RecordWriteMode mode =
          arch_opcode == kArchStoreWithWriteBarrier
              ? RecordWriteModeField::decode(opcode)
              : AtomicStoreRecordWriteModeField::decode(opcode);
      size_t index = 0;
      Register object = i.InputRegister(index);
      uint32_t offset = i.PushMemoryOperand(masm(), &index);
      if (offset != 0) {
        __ I32Const(static_cast<int32_t>(offset));
        __ emit_op(WasmByte::kI32Add);
      }
      __ PopResultToRegister(w15);
      Register value = i.InputRegister(index);
      if (arch_opcode == kArchAtomicStoreWithWriteBarrier) {
        static_assert(kTaggedSize == kInt32Size);
        __ PushRegisterLocal(w15);
        __ PushRegisterLocal(value);
        __ AtomicMemOp(WasmAtomicOpcode::kI32AtomicStore, 2, 0);
      } else {
        __ StoreWord(w15, 0, value);
      }
      __ EmitRecordWriteSlot(object, w15, value,
                             mode == RecordWriteMode::kValueIsEphemeronKey
                                 ? Builtin::kEphemeronKeyBarrierIgnoreFP
                                 : Builtin::kRecordWriteIgnoreFP);
      break;
    }
    case kArchDeoptimize: {
      DeoptimizationExit* exit =
          BuildTranslation(instr, -1, 0, 0, OutputFrameStateCombine::Ignore());
      AssembleDeoptimizationEntryCall(masm(), exit,
                                      linkage()->GetIncomingDescriptor(),
                                      Simd128DeoptRegisterMask(instr));
      break;
    }
    case kArchStoreSkippedWriteBarrier:
    case kArchAtomicStoreSkippedWriteBarrier: {
      DCHECK(v8_flags.verify_write_barriers);
      Register object = i.InputRegister(0);
      Register value = i.InputRegister(instr->InputCount() - 1);
      __ Block();
      __ PushRegisterLocal(value);
      __ I32Const(kSmiTagMask);
      __ emit_op(WasmByte::kI32And);
      __ emit_op(WasmByte::kI32Eqz);
      __ BrIf(0);
      __ PreCheckSkippedWriteBarrier(object, value, i.TempRegister(0), 0u);
      __ LoadAddress(w15, ExternalReference::verify_skipped_write_barrier());
      const Register arguments[] = {object, value};
      __ GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
      AssembleCallCFunction(masm(), w15, base::VectorOf(arguments), 0,
                            MachineRepresentation::kNone);
      __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
      __ End();
      if (arch_opcode == kArchAtomicStoreSkippedWriteBarrier) {
        AssembleAtomicStore(masm(), i, WasmAtomicOpcode::kI32AtomicStore, 2);
      } else {
        AssembleStore(masm(), i, WasmByte::kI32Store, 2);
      }
      break;
    }
    case kArchCallJSFunction: {
      RpoNumber handler = begin_call();
      const uint32_t num_arguments =
          i.InputUint32(instr->JSCallArgumentCountInputIndex());
      if (HasImmediateInput(instr, 0)) {
        Handle<HeapObject> constant =
            i.ToConstant(instr->InputAt(0)).ToHeapObject();
        __ Move(kJavaScriptCallTargetRegister, constant);
        if (Handle<JSFunction> function; TryCast(constant, &function)) {
          if (function->shared()->HasBuiltinId()) {
            Builtin builtin = function->shared()->builtin_id();
            if (Builtins::IsCompatibleJSBuiltin(builtin, num_arguments)) {
              __ PushUniformBuiltinArgs();
              __ CallBuiltin(builtin);
            } else {
              __ Abort(AbortReason::kJSSignatureMismatch);
            }
          } else {
            JSDispatchHandle dispatch_handle = function->dispatch_handle();
            const uint16_t expected =
                isolate()->js_dispatch_table().GetParameterCount(
                    dispatch_handle);
            if (num_arguments >= expected) {
              __ RecordJSDispatchHandle(dispatch_handle, expected);
              __ CallJSDispatchEntry(dispatch_handle, expected);
            } else {
              __ Abort(AbortReason::kJSSignatureMismatch);
            }
          }
        } else {
          __ CallJSFunction(kJavaScriptCallTargetRegister, num_arguments);
        }
      } else {
        Register function = i.InputRegister(0);
        if (v8_flags.debug_code) {
          __ LoadTaggedField(w15, function, offsetof(JSFunction, context_));
          __ PushRegisterLocal(kContextRegister);
          __ PushRegisterLocal(w15);
          __ emit_op(WasmByte::kI32Ne);
          __ If();
          __ Abort(AbortReason::kWrongFunctionContext);
          __ End();
        }
        __ CallJSFunction(function, num_arguments);
      }
      RecordCallPosition(instr);
      AssembleCallResults(masm(), instr);
      end_call(handler);
      lazy_deopt_check();
      frame_access_state()->ClearSPDelta();
      break;
    }
#define IEEE754_CASE(Name, name, argument_count)                         \
  case kIeee754Float64##Name:                                            \
    __ LoadAddress(w15, ExternalReference::ieee754_##name##_function()); \
    AssembleCallCFunction(masm(), w15, {}, argument_count,               \
                          MachineRepresentation::kFloat64,               \
                          SetIsolateDataSlots::kNo);                     \
    break;
      IEEE754_LIST(IEEE754_CASE)
#undef IEEE754_CASE
    case kWasmF64Mod:
      __ LoadAddress(w15, ExternalReference::mod_two_doubles_operation());
      AssembleCallCFunction(masm(), w15, {}, 2,
                            MachineRepresentation::kFloat64,
                            SetIsolateDataSlots::kNo);
      break;
#define I32_BINOP_CASE(arch_opcode, op)        \
  case arch_opcode:                            \
    AssembleI32Binop(masm(), i, WasmByte::op); \
    break;
      I32_BINOP_LIST(I32_BINOP_CASE)
#undef I32_BINOP_CASE
#define I32_UNOP_CASE(arch_opcode, op)        \
  case arch_opcode:                           \
    AssembleI32Unop(masm(), i, WasmByte::op); \
    break;
      I32_UNOP_LIST(I32_UNOP_CASE)
#undef I32_UNOP_CASE
#define FLOAT_BINOP_CASE(arch_opcode, op, is_f32)        \
  case arch_opcode:                                      \
    AssembleFloatBinop(masm(), i, WasmByte::op, is_f32); \
    break;
      FLOAT_BINOP_LIST(FLOAT_BINOP_CASE)
#undef FLOAT_BINOP_CASE
#define FLOAT_UNOP_CASE(arch_opcode, op, is_f32)        \
  case arch_opcode:                                     \
    AssembleFloatUnop(masm(), i, WasmByte::op, is_f32); \
    break;
      FLOAT_UNOP_LIST(FLOAT_UNOP_CASE)
#undef FLOAT_UNOP_CASE
    case kWasmI32MulHighS:
      AssembleI32MulHigh(masm(), i, true);
      break;
    case kWasmI32MulHighU:
      AssembleI32MulHigh(masm(), i, false);
      break;
    case kWasmI32AddOvf:
      AssembleI32BinopWithOverflow(masm(), i, instr, WasmByte::kI64Add,
                                   WasmByte::kI32Add);
      break;
    case kWasmI32SubOvf:
      AssembleI32BinopWithOverflow(masm(), i, instr, WasmByte::kI64Sub,
                                   WasmByte::kI32Sub);
      break;
    case kWasmI32MulOvf:
      AssembleI32BinopWithOverflow(masm(), i, instr, WasmByte::kI64Mul,
                                   WasmByte::kI32Mul);
      break;
    case kWasmI32PairAdd:
      AssembleI32PairBinop(masm(), i, instr, WasmByte::kI64Add);
      break;
    case kWasmI32PairSub:
      AssembleI32PairBinop(masm(), i, instr, WasmByte::kI64Sub);
      break;
    case kWasmI32PairMul:
      AssembleI32PairBinop(masm(), i, instr, WasmByte::kI64Mul);
      break;
    case kWasmI32PairShl:
      AssembleI32PairShift(masm(), i, instr, WasmByte::kI64Shl);
      break;
    case kWasmI32PairShr:
      AssembleI32PairShift(masm(), i, instr, WasmByte::kI64ShrU);
      break;
    case kWasmI32PairSar:
      AssembleI32PairShift(masm(), i, instr, WasmByte::kI64ShrS);
      break;
    case kWasmI32ReverseBytes:
      AssembleI32ReverseBytes(masm(), i);
      break;
    case kWasmCmp:
    case kWasmCmpZero:
    case kWasmTst:
    case kWasmF32Cmp:
    case kWasmF64Cmp:
      break;
    case kWasmF64SilenceNaN:
      __ Float64SilenceNaN(i.OutputDoubleRegister(), i.InputDoubleRegister(0));
      break;
    case kWasmF32DemoteF64:
      i.PushFloatInput(masm(), 0, false);
      __ emit_op(WasmByte::kF32DemoteF64);
      i.PopFloatOutput(masm(), true);
      break;
    case kWasmF64PromoteF32:
      i.PushFloatInput(masm(), 0, true);
      __ emit_op(WasmByte::kF64PromoteF32);
      i.PopFloatOutput(masm(), false);
      break;
    case kWasmF32ConvertI32S:
      AssembleInt32ToFloat(masm(), i, WasmByte::kF32ConvertI32S, true);
      break;
    case kWasmF32ConvertI32U:
      AssembleInt32ToFloat(masm(), i, WasmByte::kF32ConvertI32U, true);
      break;
    case kWasmF64ConvertI32S:
      AssembleInt32ToFloat(masm(), i, WasmByte::kF64ConvertI32S, false);
      break;
    case kWasmF64ConvertI32U:
      AssembleInt32ToFloat(masm(), i, WasmByte::kF64ConvertI32U, false);
      break;
    case kWasmI32TruncF32S:
      if (MiscField::decode(opcode)) {
        i.PushFloat32InputAsFloat64(masm(), 0);
        __ PopResultToDoubleRegister(kScratchDoubleReg);
        __ PushDoubleRegisterLocal(kScratchDoubleReg);
        __ emit_op(WasmNumericOpcode::kI32TruncSatF64S);
        __ I32Const(std::numeric_limits<int32_t>::min());
        __ PushDoubleRegisterLocal(kScratchDoubleReg);
        __ F64Const(-2147483648.0);
        __ emit_op(WasmByte::kF64Ge);
        __ PushDoubleRegisterLocal(kScratchDoubleReg);
        __ F64Const(2147483648.0);
        __ emit_op(WasmByte::kF64Lt);
        __ emit_op(WasmByte::kI32And);
        __ emit_op(WasmByte::kSelect);
      } else {
        i.PushFloatInput(masm(), 0, true);
        __ emit_op(WasmNumericOpcode::kI32TruncSatF32S);
      }
      i.PopInt32Output(masm());
      break;
    case kWasmI32TruncF32U:
      i.PushFloatInput(masm(), 0, true);
      __ emit_op(WasmNumericOpcode::kI32TruncSatF32U);
      i.PopInt32Output(masm());
      if (MiscField::decode(opcode)) {
        __ PushRegisterLocal(i.OutputRegister());
        __ PushRegisterLocal(i.OutputRegister());
        __ I32Const(-1);
        __ emit_op(WasmByte::kI32Eq);
        __ emit_op(WasmByte::kI32Add);
        i.PopInt32Output(masm());
      }
      break;
    case kWasmI32TruncF64S:
      i.PushFloatInput(masm(), 0, false);
      __ emit_op(WasmNumericOpcode::kI32TruncSatF64S);
      i.PopInt32Output(masm());
      break;
    case kWasmI32TruncF64U:
      i.PushFloatInput(masm(), 0, false);
      __ emit_op(WasmNumericOpcode::kI32TruncSatF64U);
      i.PopInt32Output(masm());
      break;
    case kWasmI32ReinterpretF32:
      __ PushDoubleRegisterLocal(i.InputDoubleRegister(0));
      __ emit_op(WasmByte::kI64ReinterpretF64);
      __ emit_op(WasmByte::kI32WrapI64);
      i.PopInt32Output(masm());
      break;
    case kWasmF32ReinterpretI32:
      i.PushInt32Input(masm(), 0);
      __ emit_op(WasmByte::kI64ExtendI32U);
      __ emit_op(WasmByte::kF64ReinterpretI64);
      __ PopResultToDoubleRegister(i.OutputDoubleRegister());
      break;
    case kWasmF64ExtractLowWord32:
      i.PushFloatInput(masm(), 0, false);
      __ emit_op(WasmByte::kI64ReinterpretF64);
      __ emit_op(WasmByte::kI32WrapI64);
      i.PopInt32Output(masm());
      break;
    case kWasmF64ExtractHighWord32:
      i.PushFloatInput(masm(), 0, false);
      __ emit_op(WasmByte::kI64ReinterpretF64);
      __ I64Const(32);
      __ emit_op(WasmByte::kI64ShrU);
      __ emit_op(WasmByte::kI32WrapI64);
      i.PopInt32Output(masm());
      break;
    case kWasmF64FromWord32Pair:
      i.PushInt64FromWord32Pair(masm(), 0);
      __ emit_op(WasmByte::kF64ReinterpretI64);
      i.PopFloatOutput(masm(), false);
      break;
    case kWasmSimd:
      for (size_t index = 0; index < instr->InputCount(); ++index) {
        PushSimdInput(masm(), i, instr, index);
      }
      __ SimdOp(MiscField::decode(opcode));
      PopSimdOutput(masm(), i, instr);
      break;
    case kWasmSimdLane: {
      const size_t lane_index = instr->InputCount() - 1;
      for (size_t index = 0; index < lane_index; ++index) {
        PushSimdInput(masm(), i, instr, index);
      }
      __ SimdLaneOp(MiscField::decode(opcode),
                    static_cast<uint8_t>(i.InputInt32(lane_index)));
      PopSimdOutput(masm(), i, instr);
      break;
    }
    case kWasmS128Const: {
      uint8_t bytes[kSimd128Size];
      Simd128Immediate(i, 0, bytes);
      __ V128Const(bytes);
      PopSimdOutput(masm(), i, instr);
      break;
    }
    case kWasmI8x16Shuffle: {
      uint8_t lanes[kSimd128Size];
      Simd128Immediate(i, 2, lanes);
      PushSimdInput(masm(), i, instr, 0);
      PushSimdInput(masm(), i, instr, 1);
      __ SimdShuffle(lanes);
      PopSimdOutput(masm(), i, instr);
      break;
    }
    case kWasmS128MemOp:
    case kWasmS128MemLaneOp: {
      const bool lane = arch_opcode == kWasmS128MemLaneOp;
      size_t index = 0;
      const uint32_t offset = i.PushMemoryOperand(masm(), &index);
      const size_t value_end = instr->InputCount() - (lane ? 1 : 0);
      for (; index < value_end; ++index) {
        PushSimdInput(masm(), i, instr, index);
      }
      if (lane) {
        __ SimdMemLaneOp(MiscField::decode(opcode), kSimdMemoryAlignLog2,
                         offset, static_cast<uint8_t>(i.InputInt32(value_end)));
      } else {
        __ SimdMemOp(MiscField::decode(opcode), kSimdMemoryAlignLog2, offset);
      }
      PopSimdOutput(masm(), i, instr);
      break;
    }
#define LOAD_CASE(arch_opcode, op, align_log2)         \
  case arch_opcode:                                    \
    AssembleLoad(masm(), i, WasmByte::op, align_log2); \
    break;
      LOAD_LIST(LOAD_CASE)
#undef LOAD_CASE
#define STORE_CASE(arch_opcode, op, align_log2)         \
  case arch_opcode:                                     \
    AssembleStore(masm(), i, WasmByte::op, align_log2); \
    break;
      STORE_LIST(STORE_CASE)
#undef STORE_CASE
    case kWasmF32Load:
      AssembleFloatLoad(masm(), i, true);
      break;
    case kWasmF64Load:
      AssembleFloatLoad(masm(), i, false);
      break;
    case kWasmF32Store:
      AssembleFloatStore(masm(), i, true);
      break;
    case kWasmF64Store:
      AssembleFloatStore(masm(), i, false);
      break;
    case kAtomicLoadInt8:
      AssembleAtomicLoad(masm(), i, WasmAtomicOpcode::kI32AtomicLoad8U, 0,
                         WasmByte::kI32Extend8S);
      break;
    case kAtomicLoadUint8:
      AssembleAtomicLoad(masm(), i, WasmAtomicOpcode::kI32AtomicLoad8U, 0, {});
      break;
    case kAtomicLoadInt16:
      AssembleAtomicLoad(masm(), i, WasmAtomicOpcode::kI32AtomicLoad16U, 1,
                         WasmByte::kI32Extend16S);
      break;
    case kAtomicLoadUint16:
      AssembleAtomicLoad(masm(), i, WasmAtomicOpcode::kI32AtomicLoad16U, 1, {});
      break;
    case kAtomicLoadWord32:
      AssembleAtomicLoad(masm(), i, WasmAtomicOpcode::kI32AtomicLoad, 2, {});
      break;
    case kAtomicStoreWord8:
      AssembleAtomicStore(masm(), i, WasmAtomicOpcode::kI32AtomicStore8U, 0);
      break;
    case kAtomicStoreWord16:
      AssembleAtomicStore(masm(), i, WasmAtomicOpcode::kI32AtomicStore16U, 1);
      break;
    case kAtomicStoreWord32:
      AssembleAtomicStore(masm(), i, WasmAtomicOpcode::kI32AtomicStore, 2);
      break;
#define ATOMIC_RMW_CASES(Op, compare_exchange)                                 \
  case kAtomic##Op##Int8:                                                      \
    AssembleAtomicRMW(masm(), i, WasmAtomicOpcode::kI32Atomic##Op##8U, 0,      \
                      WasmByte::kI32Extend8S, compare_exchange);               \
    break;                                                                     \
  case kAtomic##Op##Uint8:                                                     \
    AssembleAtomicRMW(masm(), i, WasmAtomicOpcode::kI32Atomic##Op##8U, 0, {},  \
                      compare_exchange);                                       \
    break;                                                                     \
  case kAtomic##Op##Int16:                                                     \
    AssembleAtomicRMW(masm(), i, WasmAtomicOpcode::kI32Atomic##Op##16U, 1,     \
                      WasmByte::kI32Extend16S, compare_exchange);              \
    break;                                                                     \
  case kAtomic##Op##Uint16:                                                    \
    AssembleAtomicRMW(masm(), i, WasmAtomicOpcode::kI32Atomic##Op##16U, 1, {}, \
                      compare_exchange);                                       \
    break;                                                                     \
  case kAtomic##Op##Word32:                                                    \
    AssembleAtomicRMW(masm(), i, WasmAtomicOpcode::kI32Atomic##Op, 2, {},      \
                      compare_exchange);                                       \
    break;
      ATOMIC_RMW_CASES(Add, false)
      ATOMIC_RMW_CASES(Sub, false)
      ATOMIC_RMW_CASES(And, false)
      ATOMIC_RMW_CASES(Or, false)
      ATOMIC_RMW_CASES(Xor, false)
      ATOMIC_RMW_CASES(Exchange, false)
      ATOMIC_RMW_CASES(CompareExchange, true)
#undef ATOMIC_RMW_CASES
    case kWasmI32AtomicPairLoad:
      AssembleAtomicPair(masm(), i, instr, WasmAtomicOpcode::kI64AtomicLoad,
                         false, false, true);
      break;
    case kWasmI32AtomicPairStore:
      AssembleAtomicPair(masm(), i, instr, WasmAtomicOpcode::kI64AtomicStore,
                         true, false, false);
      break;
    case kWasmI32AtomicPairCompareExchange:
      AssembleAtomicPair(masm(), i, instr,
                         WasmAtomicOpcode::kI64AtomicCompareExchange, true,
                         true, true);
      break;
#define ATOMIC_PAIR_RMW_CASE(Op)                                           \
  case kWasmI32AtomicPair##Op:                                             \
    AssembleAtomicPair(masm(), i, instr, WasmAtomicOpcode::kI64Atomic##Op, \
                       true, false, true);                                 \
    break;
      ATOMIC_PAIR_RMW_CASE(Add)
      ATOMIC_PAIR_RMW_CASE(Sub)
      ATOMIC_PAIR_RMW_CASE(And)
      ATOMIC_PAIR_RMW_CASE(Or)
      ATOMIC_PAIR_RMW_CASE(Xor)
      ATOMIC_PAIR_RMW_CASE(Exchange)
#undef ATOMIC_PAIR_RMW_CASE
    case kWasmAtomicFence:
      __ AtomicFence();
      break;
    case kAtomicExchangeWithWriteBarrier:
    case kAtomicCompareExchangeWithWriteBarrier: {
      static_assert(kTaggedSize == kInt32Size);
      const bool compare_exchange =
          arch_opcode == kAtomicCompareExchangeWithWriteBarrier;
      size_t index = 0;
      Register object = i.InputRegister(index);
      uint32_t offset = i.PushMemoryOperand(masm(), &index);
      if (offset != 0) {
        __ I32Const(static_cast<int32_t>(offset));
        __ emit_op(WasmByte::kI32Add);
      }
      __ PopResultToRegister(w15);
      __ PushRegisterLocal(w15);
      Register expected = no_reg;
      if (compare_exchange) {
        expected = i.InputRegister(index++);
        __ PushRegisterLocal(expected);
      }
      Register value = i.InputRegister(index);
      __ PushRegisterLocal(value);
      __ AtomicMemOp(compare_exchange
                         ? WasmAtomicOpcode::kI32AtomicCompareExchange
                         : WasmAtomicOpcode::kI32AtomicExchange,
                     2, 0);
      __ PopResultToRegister(w14);
      if (compare_exchange) {
        __ PushRegisterLocal(w14);
        __ PushRegisterLocal(expected);
        __ emit_op(WasmByte::kI32Eq);
        __ If();
      }
      __ EmitRecordWriteSlot(object, w15, value, Builtin::kRecordWriteIgnoreFP);
      if (compare_exchange) __ End();
      __ Move(i.OutputRegister(), w14);
      break;
    }
    case kWasmClaim: {
      int count = i.InputInt32(0);
      __ PushRegisterLocal(kStackPointerRegister);
      __ I32Const(count * kSystemPointerSize);
      __ emit_op(WasmByte::kI32Sub);
      __ TeeTurboFanSpLocal();
      __ PopResultToRegister(kStackPointerRegister);
      frame_access_state()->IncreaseSPDelta(count);
      break;
    }
    case kWasmPeek: {
      int reverse_slot = i.InputInt32(0);
      int offset =
          FrameSlotToFPOffset(frame()->GetTotalFrameSlotCount() - reverse_slot);
      if (instr->OutputAt(0)->IsFPRegister()) {
        LoadFloat(masm(), i.OutputDoubleRegister(),
                  {kFramePointerRegister, offset},
                  LocationOperand::cast(instr->OutputAt(0))->representation());
      } else {
        __ LoadWord(i.OutputRegister(), kFramePointerRegister, offset);
      }
      break;
    }
    case kWasmPoke: {
      DCHECK_GT(frame_access_state()->sp_delta(), 0);
      int32_t offset = i.InputInt32(1) * kSystemPointerSize;
      DCHECK_GE(offset, 0);
      if (instr->InputAt(0)->IsFPRegister()) {
        MachineRepresentation rep =
            LocationOperand::cast(instr->InputAt(0))->representation();
        __ PushTurboFanSpLocal();
        if (rep == MachineRepresentation::kFloat32) {
          __ PushDoubleRegisterLocal(i.InputDoubleRegister(0));
          EmitFloat32FromLocal(masm());
          __ MemOp(WasmByte::kF32Store, 2, static_cast<uint32_t>(offset));
        } else if (rep == MachineRepresentation::kFloat64) {
          __ PushDoubleRegisterLocal(i.InputDoubleRegister(0));
          __ MemOp(WasmByte::kF64Store, 3, static_cast<uint32_t>(offset));
        } else if (rep == MachineRepresentation::kSimd128) {
          __ PushSimd128RegisterLocal(i.InputDoubleRegister(0));
          __ SimdMemOp(MacroAssembler::kSimd128StoreOpcode, 0,
                       static_cast<uint32_t>(offset));
        } else {
          UNREACHABLE();
        }
      } else {
        __ PushTurboFanSpLocal();
        i.PushInt32Input(masm(), 0);
        __ MemOp(WasmByte::kI32Store, 2, static_cast<uint32_t>(offset));
      }
      break;
    }
    default:
      UNREACHABLE();
  }
  return kSuccess;
}

#undef I32_BINOP_LIST
#undef I32_UNOP_LIST
#undef FLOAT_BINOP_LIST
#undef FLOAT_UNOP_LIST
#undef LOAD_LIST
#undef STORE_LIST
#undef IEEE754_LIST

void CodeGenerator::AssembleArchBranch(Instruction* instr, BranchInfo* branch) {
  WasmOperandConverter i(this, instr);
  RpoNumber true_rpo =
      i.InputRpo(instr->InputCount() - kBranchEndOffsetOfTrueBlock);
  RpoNumber false_rpo =
      i.InputRpo(instr->InputCount() - kBranchEndOffsetOfFalseBlock);
  if (branch->true_label != GetLabel(true_rpo)) std::swap(true_rpo, false_rpo);
  const bool true_deferred =
      instructions()->InstructionBlockAt(true_rpo)->IsDeferred();
  const bool false_deferred =
      instructions()->InstructionBlockAt(false_rpo)->IsDeferred();
  std::optional<bool> true_hint;
  if (true_deferred != false_deferred) {
    true_hint = !true_deferred;
  }
  PushConditionValue(this, instr, branch->condition);
  if (branch->fallthru) {
    __ BranchIfToBlock(AoNumber(instructions(), true_rpo), true_hint);
  } else {
    __ BranchToBlockIfElse(AoNumber(instructions(), true_rpo),
                           AoNumber(instructions(), false_rpo), true_hint);
  }
}

void CodeGenerator::AssembleArchConditionalBranch(Instruction* instr,
                                                  BranchInfo* branch) {
  UNREACHABLE();
}

void CodeGenerator::AssembleArchDeoptBranch(Instruction* instr,
                                            BranchInfo* branch) {
  DCHECK(branch->fallthru);
  DeoptimizationExit* exit = deoptimization_exits_.back();
  DCHECK_EQ(exit->label(), branch->true_label);
  PushConditionValue(this, instr, branch->condition);
  __ RecordBranchHint(false);
  __ If();
  AssembleDeoptimizationEntryCall(masm(), exit,
                                  linkage()->GetIncomingDescriptor(),
                                  Simd128DeoptRegisterMask(instr));
  __ End();
}

void CodeGenerator::AssembleArchJumpRegardlessOfAssemblyOrder(
    RpoNumber target) {
  __ BranchToBlock(AoNumber(instructions(), target));
}

#if V8_ENABLE_WEBASSEMBLY
void CodeGenerator::AssembleArchTrap(Instruction* instr,
                                     FlagsCondition condition) {
  PushConditionValue(this, instr, condition);
  __ RecordBranchHint(false);
  __ If();
  AssembleWasmTrap(this, instr);
  __ End();
}

void CodeGenerator::AssembleArchConditionalTrap(Instruction* instr,
                                                FlagsCondition condition) {
  UNIMPLEMENTED();
}
#endif

void CodeGenerator::AssembleArchBoolean(Instruction* instr,
                                        FlagsCondition condition) {
  WasmOperandConverter i(this, instr);
  PushConditionValue(this, instr, condition, /*needs_bool=*/true);
  __ PopResultToRegister(i.OutputRegister(instr->OutputCount() - 1));
}

void CodeGenerator::AssembleArchSelect(Instruction* instr,
                                       FlagsCondition condition) {
  WasmOperandConverter i(this, instr);
  size_t output_index = instr->OutputCount() - 1;
  MachineRepresentation rep =
      LocationOperand::cast(instr->OutputAt(output_index))->representation();
  DCHECK_GE(instr->InputCount(), 2u);
  size_t true_value_index = instr->InputCount() - 2;
  size_t false_value_index = instr->InputCount() - 1;
  if (rep == MachineRepresentation::kFloat32 ||
      rep == MachineRepresentation::kFloat64) {
    // Both f32 and f64 values live in the f64 double-register bank; selecting
    // the raw f64 local directly preserves f32 bit patterns without
    // f32<->f64 reinterprets.
    __ PushDoubleRegisterLocal(i.InputDoubleRegister(true_value_index));
    __ PushDoubleRegisterLocal(i.InputDoubleRegister(false_value_index));
    PushConditionValue(this, instr, condition);
    __ emit_op(WasmByte::kSelect);
    __ PopResultToDoubleRegister(i.OutputDoubleRegister(output_index));
  } else {
    InstructionOperand* true_op = instr->InputAt(true_value_index);
    InstructionOperand* false_op = instr->InputAt(false_value_index);
    if (true_op->IsImmediate() && false_op->IsImmediate()) {
      Constant true_const = i.ToConstant(true_op);
      Constant false_const = i.ToConstant(false_op);
      if (true_const.type() == Constant::kInt32 &&
          false_const.type() == Constant::kInt32) {
        const int32_t t = true_const.ToInt32();
        const int32_t f = false_const.ToInt32();
        if (t == 1 && f == 0) {
          PushConditionValue(this, instr, condition, /*needs_bool=*/true);
          __ PopResultToRegister(i.OutputRegister(output_index));
          return;
        }
        if (t == 0 && f == 1) {
          PushConditionValue(this, instr, condition, /*needs_bool=*/true);
          __ emit_op(WasmByte::kI32Eqz);
          __ PopResultToRegister(i.OutputRegister(output_index));
          return;
        }
      }
    }
    i.PushInt32Input(masm(), true_value_index);
    i.PushInt32Input(masm(), false_value_index);
    PushConditionValue(this, instr, condition);
    __ emit_op(WasmByte::kSelect);
    __ PopResultToRegister(i.OutputRegister(output_index));
  }
}

void CodeGenerator::AssembleArchBinarySearchSwitch(Instruction* instr) {
  WasmOperandConverter i(this, instr);
  Register input = i.InputRegister(0);
  std::vector<std::pair<int32_t, RpoNumber>> cases;
  for (size_t index = 2; index < instr->InputCount(); index += 2) {
    cases.push_back({i.InputInt32(index + 0), i.InputRpo(index + 1)});
  }
  AssembleBinarySearchSwitchRange(masm(), instructions(), input, i.InputRpo(1),
                                  cases.data(), cases.data() + cases.size());
}

void CodeGenerator::AssembleArchTableSwitch(Instruction* instr) {
  WasmOperandConverter i(this, instr);
  Register input = i.InputRegister(0);
  size_t const case_count = instr->InputCount() - 2;
  if (__ structured_cfg_active()) {
    const uint32_t default_depth =
        __ StructuredBranchDepth(AoNumber(instructions(), i.InputRpo(1)));
    std::vector<uint32_t> depths(case_count);
    for (size_t index = 0; index < case_count; ++index) {
      depths[index] = __ StructuredBranchDepth(
          AoNumber(instructions(), i.InputRpo(index + 2)));
    }
    __ PushRegisterLocal(input);
    __ BrTable(base::VectorOf(depths), default_depth);
    return;
  }
  std::vector<uint32_t> depth_of_block(instructions()->InstructionBlockCount(),
                                       std::numeric_limits<uint32_t>::max());
  std::vector<RpoNumber> targets;
  auto depth_of = [&](RpoNumber target) {
    uint32_t& depth = depth_of_block[target.ToSize()];
    if (depth == std::numeric_limits<uint32_t>::max()) {
      depth = static_cast<uint32_t>(targets.size());
      targets.push_back(target);
    }
    return depth;
  };
  uint32_t default_depth = depth_of(i.InputRpo(1));
  std::vector<uint32_t> depths(case_count);
  for (size_t index = 0; index < case_count; ++index) {
    depths[index] = depth_of(i.InputRpo(index + 2));
  }
  for (size_t k = 0; k < targets.size(); ++k) __ Block();
  __ PushRegisterLocal(input);
  __ BrTable(base::VectorOf(depths), default_depth);
  for (RpoNumber target : targets) {
    __ End();
    __ BranchToBlock(AoNumber(instructions(), target));
  }
}

void CodeGenerator::FinishFrame(Frame* frame) {}

void CodeGenerator::AssembleConstructFrame() {
  auto call_descriptor = linkage()->GetIncomingDescriptor();
  int required_slots =
      frame()->GetTotalFrameSlotCount() - frame()->GetFixedSlotCount();
  if (frame_access_state()->has_frame()) {
    if (call_descriptor->IsJSFunctionCall()) {
      if (info()->is_osr()) {
#ifndef V8_JITLESS
        if (info()->IsOptimizing()) {
          __ RestoreHostStackUsed();
        } else {
          __ ChargeHostFrame();
        }
#else
        __ ChargeHostFrame();
#endif
      } else {
        // Fuse Prologue() and required_slots SP adjustment into one SP update,
        // and reuse kHostStackLocal from BeginRestartFrameCatch when optimizing.
        static_assert(kPCOnStackSize == kSystemPointerSize);
        const int extra_bytes =
            required_slots > 0 ? required_slots * kSystemPointerSize : 0;
        const int total_sp_delta =
            4 * kSystemPointerSize + kPCOnStackSize + extra_bytes;
        __ PushRegisterLocal(kStackPointerRegister);
        __ I32Const(total_sp_delta);
        __ emit_op(WasmByte::kI32Sub);
        __ TeeRegisterLocal(w15);
        __ PopResultToRegister(kStackPointerRegister);
        __ PushRegisterLocal(w15);
        __ GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
        __ MemOp(WasmByte::kI32Store, 2, extra_bytes + 4 * kSystemPointerSize);
        __ StoreWord(w15, extra_bytes + 3 * kSystemPointerSize,
                     kFramePointerRegister);
        __ AddImm(kFramePointerRegister, w15,
                  extra_bytes + 3 * kSystemPointerSize);
        __ StoreWord(w15, extra_bytes + 2 * kSystemPointerSize,
                     kContextRegister);
        __ StoreWord(w15, extra_bytes + kSystemPointerSize,
                     kJSFunctionRegister);
        __ StoreWord(w15, extra_bytes, kJavaScriptCallArgCountRegister);
#ifndef V8_JITLESS
        if (info()->IsOptimizing()) {
          __ RestoreHostStackUsed();
        } else {
          __ ChargeHostFrame();
        }
#else
        __ ChargeHostFrame();
#endif
        return;
      }
    } else if (call_descriptor->IsCFunctionCall()) {
      __ PushCommonFrame();
#if V8_ENABLE_WEBASSEMBLY
      if (info()->GetOutputStackFrameType() == StackFrame::C_WASM_ENTRY) {
        __ PushImm32(static_cast<int32_t>(
            StackFrame::TypeToMarker(StackFrame::C_WASM_ENTRY)));
        __ SubImm(kStackPointerRegister, kStackPointerRegister,
                  kSystemPointerSize);
      }
#endif
    } else {
      const StackFrame::Type type = info()->GetOutputStackFrameType();
      __ EnterFrame(type);
#if V8_ENABLE_WEBASSEMBLY
      if (type != StackFrame::WASM &&
          (call_descriptor->IsAnyWasmFunctionCall() ||
           call_descriptor->IsWasmImportWrapper() ||
           call_descriptor->IsWasmCapiFunction())) {
        __ PushWord(kWasmImplicitArgRegister);
      }
      if (call_descriptor->IsWasmCapiFunction()) {
        __ SubImm(kStackPointerRegister, kStackPointerRegister,
                  kSystemPointerSize);
      }
#endif
    }
  }
  if (info()->is_osr()) {
    osr_pc_offset_ = __ pc_offset();
    required_slots -= static_cast<int>(osr_helper()->UnoptimizedFrameSlots());
  }
  if (required_slots > 0) {
    DCHECK(frame_access_state()->has_frame());
    __ SubImm(kStackPointerRegister, kStackPointerRegister,
              required_slots * kSystemPointerSize);
  }
}

void CodeGenerator::AssembleReturn(InstructionOperand* additional_pop_count) {
  auto call_descriptor = linkage()->GetIncomingDescriptor();
  WasmOperandConverter g(this, nullptr);
  const int parameter_slots =
      static_cast<int>(call_descriptor->ParameterSlotCount());
  if (parameter_slots != 0 && additional_pop_count->IsImmediate()) {
    DCHECK_EQ(g.ToConstant(additional_pop_count).ToInt32(), 0);
  }
  const bool drop_jsargs = frame_access_state()->has_frame() &&
                           call_descriptor->IsJSFunctionCall() &&
                           parameter_slots != 0;
  if (frame_access_state()->has_frame()) {
    if (drop_jsargs) {
      __ LoadWord(w14, kFramePointerRegister,
                  StandardFrameConstants::kArgCOffset);
    }
    // Fuse LeaveFrame + argument drop into a single SP global write while
    // preserving ReleaseHostFrame -> PublishCallerPCFromFrame ordering.
    __ ReleaseHostFrame();
    __ PublishCallerPCFromFrame();
    __ Move(w15, kFramePointerRegister);
    __ LoadWord(kFramePointerRegister, w15, 0);
    constexpr int kFrameExitBytes = kSystemPointerSize + kPCOnStackSize;
    if (drop_jsargs) {
      __ PushRegisterLocal(w15);
      __ PushRegisterLocal(w14);
      __ I32Const(parameter_slots);
      __ PushRegisterLocal(w14);
      __ I32Const(parameter_slots);
      __ emit_op(WasmByte::kI32GtU);
      __ emit_op(WasmByte::kSelect);
      __ I32Const(kSystemPointerSizeLog2);
      __ emit_op(WasmByte::kI32Shl);
      __ emit_op(WasmByte::kI32Add);
      __ I32Const(kFrameExitBytes);
      __ emit_op(WasmByte::kI32Add);
      __ PopResultToRegister(kStackPointerRegister);
    } else if (additional_pop_count->IsImmediate()) {
      int drop = parameter_slots + g.ToConstant(additional_pop_count).ToInt32();
      __ AddImm(kStackPointerRegister, w15,
                kFrameExitBytes + drop * kSystemPointerSize);
    } else {
      Register pop_reg = g.ToRegister(additional_pop_count);
      DCHECK_NE(pop_reg, w15);
      DCHECK_NE(pop_reg, kFramePointerRegister);
      __ PushRegisterLocal(w15);
      __ PushRegisterLocal(pop_reg);
      __ I32Const(kSystemPointerSizeLog2);
      __ emit_op(WasmByte::kI32Shl);
      __ emit_op(WasmByte::kI32Add);
      __ I32Const(kFrameExitBytes + parameter_slots * kSystemPointerSize);
      __ emit_op(WasmByte::kI32Add);
      __ PopResultToRegister(kStackPointerRegister);
    }
  } else if (additional_pop_count->IsImmediate()) {
    int drop = parameter_slots + g.ToConstant(additional_pop_count).ToInt32();
    if (drop != 0) {
      __ AddImm(kStackPointerRegister, kStackPointerRegister,
                drop * kSystemPointerSize);
    }
  } else {
    __ PushRegisterLocal(kStackPointerRegister);
    __ PushRegisterLocal(g.ToRegister(additional_pop_count));
    __ I32Const(kSystemPointerSizeLog2);
    __ emit_op(WasmByte::kI32Shl);
    __ emit_op(WasmByte::kI32Add);
    if (parameter_slots != 0) {
      __ I32Const(parameter_slots * kSystemPointerSize);
      __ emit_op(WasmByte::kI32Add);
    }
    __ PopResultToRegister(kStackPointerRegister);
  }
  if (info()->code_kind() == CodeKind::BUILTIN &&
      MacroAssembler::IsWriteBarrierBuiltin(info()->builtin())) {
    __ Return();
    return;
  }
  AssembleReturnValues(masm(), call_descriptor);
}

void CodeGenerator::FinishCode() {
  __ FinishBlockGraph();
#ifndef V8_JITLESS
  if (info()->IsOptimizing()) {
    static constexpr DeoptimizeKind kDeoptKinds[] = {
        DeoptimizeKind::kEager,
        DeoptimizeKind::kLazy,
        DeoptimizeKind::kLazyAfterFastCall,
    };
    bool ended_with_return = false;
    for (DeoptimizeKind kind : kDeoptKinds) {
      const bool used = __ EndDeoptStub(kind);
      if (used) {
        const Builtin target = Deoptimizer::GetDeoptimizationEntry(kind);
        if (linkage()->GetIncomingDescriptor()->IsJSFunctionCall() &&
            !__ options().is_wasm) {
          __ SpillNonParamRegistersForDeopt();
          __ ReleaseHostFrame();
          __ PushUniformBuiltinArgs();
          __ TailCallBuiltin(target);
        } else {
          __ CallDeoptimizationEntryPublished(target);
          __ ReleaseHostFrame();
          AssembleReturnValues(masm(), linkage()->GetIncomingDescriptor());
        }
      }
      ended_with_return = used;
    }
    if (!ended_with_return) __ Trap();
    __ End();
    __ End();
    __ LoadRoot(kInterpreterAccumulatorRegister,
                RootIndex::kTerminationException);
    __ LoadWord(w14, kRootRegister,
                IsolateData::GetOffset(IsolateFieldId::kException));
    __ PushRegisterLocal(w14);
    __ PushRegisterLocal(kInterpreterAccumulatorRegister);
    __ emit_op(WasmByte::kI32Ne);
    __ BrIf(0);
    __ LoadAddress(kCArgRegs[0], ExternalReference::isolate_address());
    __ Move(kCArgRegs[1], kFramePointerRegister);
    __ LoadCallReturnAddress(kCArgRegs[2]);
    __ LoadAddress(w15,
                   ExternalReference::restart_frame_lazy_deopt_exit_function());
    AssembleCallCFunction(masm(), w15, base::VectorOf(kCArgRegs, 3), 0,
                          MachineRepresentation::kWord32,
                          SetIsolateDataSlots::kNo);
    __ PushRegisterLocal(kReturnRegister0);
    __ emit_op(WasmByte::kI32Eqz);
    __ BrIf(0);
    __ emit_op(WasmByte::kDrop);
    __ Move(w14, kReturnRegister0);
    __ LoadRoot(kInterpreterAccumulatorRegister,
                RootIndex::kTerminationException);
    __ SubImm(kStackPointerRegister, kFramePointerRegister,
              (frame()->GetTotalFrameSlotCount() -
               StandardFrameConstants::kFixedSlotCountAboveFp) *
                  kSystemPointerSize);
    __ RestoreHostStackUsed();
    __ CallDeoptimizationEntry(Builtin::kDeoptimizationEntry_Lazy, w14,
                               {kRootRegister, kFramePointerRegister,
                                kInterpreterAccumulatorRegister});
    __ ReleaseHostFrame();
    AssembleReturnValues(masm(), linkage()->GetIncomingDescriptor());
    __ End();
    __ ThrowRef();
  }
#endif
  __ FinishUniformBody();
  __ End();
}

void CodeGenerator::PrepareForDeoptimizationExits(
    ZoneDeque<DeoptimizationExit*>* exits) {}

AllocatedOperand CodeGenerator::Push(InstructionOperand* source) {
  UNREACHABLE();
}

void CodeGenerator::Pop(InstructionOperand* dest, MachineRepresentation rep) {
  UNREACHABLE();
}

void CodeGenerator::PopTempStackSlots() {}

void CodeGenerator::MoveToTempLocation(InstructionOperand* source,
                                       MachineRepresentation rep) {
  AllocatedOperand scratch(
      LocationOperand::REGISTER, rep,
      IsFloatingPoint(rep) ? kScratchDoubleReg.code() : w14.code());
  AssembleMove(source, &scratch);
}

void CodeGenerator::MoveTempLocationTo(InstructionOperand* dest,
                                       MachineRepresentation rep) {
  AllocatedOperand scratch(
      LocationOperand::REGISTER, rep,
      IsFloatingPoint(rep) ? kScratchDoubleReg.code() : w14.code());
  AssembleMove(&scratch, dest);
}

void CodeGenerator::SetPendingMove(MoveOperands* move) {}

void CodeGenerator::AssembleMove(InstructionOperand* source,
                                 InstructionOperand* destination) {
  WasmOperandConverter g(this, nullptr);
  if (source->IsRegister()) {
    Register src = g.ToRegister(source);
    if (destination->IsRegister()) {
      __ Move(g.ToRegister(destination), src);
    } else {
      WasmMemOperand dst = g.ToMemOperand(destination);
      __ StoreWord(dst.base, dst.offset, src);
    }
  } else if (source->IsStackSlot()) {
    WasmMemOperand src = g.ToMemOperand(source);
    if (destination->IsRegister()) {
      __ LoadWord(g.ToRegister(destination), src.base, src.offset);
    } else {
      CopySlot(masm(), g.ToMemOperand(destination), src,
               MachineRepresentation::kWord32);
    }
  } else if (source->IsSimd128Register()) {
    DoubleRegister src = g.ToDoubleRegister(source);
    if (destination->IsSimd128Register()) {
      MoveSimd128Register(masm(), g.ToDoubleRegister(destination), src);
    } else {
      WasmMemOperand dst = g.ToMemOperand(destination);
      __ StoreSimd128(dst.base, dst.offset, src);
    }
  } else if (source->IsFPRegister()) {
    DoubleRegister src = g.ToDoubleRegister(source);
    if (destination->IsFPRegister()) {
      __ Move(g.ToDoubleRegister(destination), src);
    } else {
      StoreFloat(masm(), g.ToMemOperand(destination), src,
                 LocationOperand::cast(destination)->representation());
    }
  } else if (source->IsFPStackSlot()) {
    WasmMemOperand src = g.ToMemOperand(source);
    MachineRepresentation rep = LocationOperand::cast(source)->representation();
    if (destination->IsFPRegister()) {
      LoadFloat(masm(), g.ToDoubleRegister(destination), src, rep);
    } else {
      CopySlot(masm(), g.ToMemOperand(destination), src, rep);
    }
  } else if (source->IsConstant()) {
    Constant src = g.ToConstant(source);
    if (destination->IsRegister() || destination->IsStackSlot()) {
      Register dst =
          destination->IsRegister() ? g.ToRegister(destination) : w15;
      switch (src.type()) {
        case Constant::kInt32:
          g.PushInt32Constant(masm(), src);
          __ PopResultToRegister(dst);
          break;
        case Constant::kExternalReference:
          __ LoadAddress(dst, src.ToExternalReference());
          break;
        case Constant::kHeapObject: {
          Handle<HeapObject> src_object = src.ToHeapObject();
          RootIndex index;
          if (IsMaterializableFromRoot(src_object, &index)) {
            __ LoadRoot(dst, index);
          } else {
            __ Move(dst, src_object);
          }
          break;
        }
        case Constant::kFloat32:
        case Constant::kFloat64: {
          __ MoveNumber(dst, src.type() == Constant::kFloat32
                                 ? src.ToFloat32()
                                 : src.ToFloat64().value());
          break;
        }
        case Constant::kInt64:
        case Constant::kCompressedHeapObject:
        case Constant::kRpoNumber:
          UNREACHABLE();
      }
      if (destination->IsStackSlot()) {
        WasmMemOperand slot = g.ToMemOperand(destination);
        __ StoreWord(slot.base, slot.offset, w15);
      }
    } else if (destination->IsFPRegister()) {
      DoubleRegister dst = g.ToDoubleRegister(destination);
      if (src.type() == Constant::kFloat32) {
        __ MoveFloat(dst, src.ToFloat32());
      } else {
        DCHECK_EQ(src.type(), Constant::kFloat64);
        __ MoveDouble(dst, src.ToFloat64().value());
      }
    } else {
      DCHECK(destination->IsFPStackSlot());
      WasmMemOperand slot = g.ToMemOperand(destination);
      const uint32_t memarg_offset =
          masm()->PushPointerAddress(slot.base, slot.offset);
      if (src.type() == Constant::kFloat32) {
        __ I32Const(static_cast<int32_t>(src.ToFloat32AsInt()));
        __ MemOp(WasmByte::kI32Store, 2, memarg_offset);
      } else {
        DCHECK_EQ(src.type(), Constant::kFloat64);
        __ I64Const(static_cast<int64_t>(src.ToFloat64().AsUint64()));
        __ MemOp(WasmByte::kI64Store, 3, memarg_offset);
      }
    }
  } else {
    UNREACHABLE();
  }
}

void CodeGenerator::AssembleSwap(InstructionOperand* source,
                                 InstructionOperand* destination) {
  WasmOperandConverter g(this, nullptr);
  if (source->IsRegister()) {
    Register src = g.ToRegister(source);
    __ Move(w14, src);
    if (destination->IsRegister()) {
      Register dst = g.ToRegister(destination);
      __ Move(src, dst);
      __ Move(dst, w14);
    } else {
      WasmMemOperand dst = g.ToMemOperand(destination);
      __ LoadWord(src, dst.base, dst.offset);
      __ StoreWord(dst.base, dst.offset, w14);
    }
  } else if (source->IsSimd128Register()) {
    DoubleRegister src = g.ToDoubleRegister(source);
    MoveSimd128Register(masm(), kScratchDoubleReg, src);
    if (destination->IsSimd128Register()) {
      DoubleRegister dst = g.ToDoubleRegister(destination);
      MoveSimd128Register(masm(), src, dst);
      MoveSimd128Register(masm(), dst, kScratchDoubleReg);
    } else {
      WasmMemOperand dst = g.ToMemOperand(destination);
      __ LoadSimd128(src, dst.base, dst.offset);
      __ StoreSimd128(dst.base, dst.offset, kScratchDoubleReg);
    }
  } else if (source->IsFPRegister()) {
    DoubleRegister src = g.ToDoubleRegister(source);
    __ Move(kScratchDoubleReg, src);
    if (destination->IsFPRegister()) {
      DoubleRegister dst = g.ToDoubleRegister(destination);
      __ Move(src, dst);
      __ Move(dst, kScratchDoubleReg);
    } else {
      WasmMemOperand dst = g.ToMemOperand(destination);
      MachineRepresentation rep =
          LocationOperand::cast(destination)->representation();
      LoadFloat(masm(), src, dst, rep);
      StoreFloat(masm(), dst, kScratchDoubleReg, rep);
    }
  } else {
    DCHECK(source->IsAnyStackSlot() && destination->IsAnyStackSlot());
    WasmMemOperand src = g.ToMemOperand(source);
    WasmMemOperand dst = g.ToMemOperand(destination);
    MachineRepresentation rep = LocationOperand::cast(source)->representation();
    SwapSlot(masm(), src, dst, rep);
  }
}

void CodeGenerator::AssembleJumpTable(base::Vector<Label*> targets) {
  UNREACHABLE();
}

#undef __

}  // namespace compiler
}  // namespace internal
}  // namespace v8
