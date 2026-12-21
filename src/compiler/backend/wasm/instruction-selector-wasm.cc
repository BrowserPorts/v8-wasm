// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <limits>
#include <optional>

#include "src/base/logging.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/machine-type.h"
#include "src/compiler/backend/instruction-selector-impl.h"
#include "src/compiler/turboshaft/operations.h"
#include "src/compiler/turboshaft/opmasks.h"
#if V8_ENABLE_WEBASSEMBLY
#include "src/wasm/wasm-opcodes.h"
#endif

namespace v8 {
namespace internal {
namespace compiler {

using turboshaft::AbortCSADcheckOp;
using turboshaft::AtomicRMWOp;
using turboshaft::AtomicWord32PairOp;
using turboshaft::BitcastWord32PairToFloat64Op;
using turboshaft::ChangeOp;
using turboshaft::ComparisonOp;
using turboshaft::MemoryRepresentation;
using turboshaft::Operation;
using turboshaft::OpIndex;
using turboshaft::OptionalOpIndex;
using turboshaft::OverflowCheckedBinopOp;
using turboshaft::ProjectionOp;
using turboshaft::RegisterRepresentation;
using turboshaft::StackPointerGreaterThanOp;
using turboshaft::StackSlotOp;
using turboshaft::SwitchOp;
using turboshaft::Word32PairBinopOp;
using turboshaft::WordRepresentation;
namespace Opmask = turboshaft::Opmask;

class WasmOperandGenerator final : public OperandGenerator {
 public:
  explicit WasmOperandGenerator(InstructionSelector* selector)
      : OperandGenerator(selector) {}

  InstructionOperand UseRegisterOrImmediate(OpIndex node) {
    int32_t constant;
    if (selector()->MatchIntegralWord32Constant(node, &constant)) {
      return UseImmediate(node);
    }
    return UseRegister(node);
  }

  AddressingMode GetEffectiveAddressMemoryOperand(
      OpIndex base, OptionalOpIndex index, int32_t displacement,
      uint8_t element_size_log2, InstructionOperand inputs[],
      size_t* input_count, bool unique = false) {
    inputs[(*input_count)++] =
        unique ? UseUniqueRegister(base) : UseRegister(base);
    if (index.valid()) {
      inputs[(*input_count)++] = unique ? UseUniqueRegister(index.value())
                                        : UseRegister(index.value());
      inputs[(*input_count)++] = TempImmediate(displacement);
      static const AddressingMode kMRnI_modes[] = {kMode_MR1I, kMode_MR2I,
                                                   kMode_MR4I, kMode_MR8I};
      DCHECK_LT(element_size_log2, arraysize(kMRnI_modes));
      return kMRnI_modes[element_size_log2];
    }
    DCHECK_EQ(element_size_log2, 0);
    inputs[(*input_count)++] = TempImmediate(displacement);
    return kMode_MRI;
  }
};

namespace {

void VisitRR(InstructionSelector* selector, ArchOpcode opcode, OpIndex node) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  selector->Emit(opcode, g.DefineAsRegister(node), g.UseRegister(op.input(0)));
}

void VisitRRR(InstructionSelector* selector, ArchOpcode opcode, OpIndex node) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  selector->Emit(opcode, g.DefineAsRegister(node), g.UseRegister(op.input(0)),
                 g.UseRegister(op.input(1)));
}

void VisitRRO(InstructionSelector* selector, ArchOpcode opcode, OpIndex node) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  selector->Emit(opcode, g.DefineAsRegister(node), g.UseRegister(op.input(0)),
                 g.UseRegisterOrImmediate(op.input(1)));
}

void EmitWasmWithContinuation(InstructionSelector* selector,
                              InstructionCode opcode, size_t output_count,
                              InstructionOperand* outputs, size_t input_count,
                              InstructionOperand* inputs,
                              FlagsContinuation* cont) {
  if (!cont->IsSelect()) {
    selector->EmitWithContinuation(opcode, output_count, outputs, input_count,
                                   inputs, cont);
    return;
  }
  WasmOperandGenerator g(selector);
  InstructionOperand all_inputs[6];
  DCHECK_LE(input_count + 2, arraysize(all_inputs));
  for (size_t i = 0; i < input_count; ++i) {
    all_inputs[i] = inputs[i];
  }
  auto use_select_value = [&](OpIndex value) {
    int32_t constant;
    if (selector->MatchIntegralWord32Constant(value, &constant)) {
      return g.UseImmediate(value);
    }
    return g.UseRegisterAtEnd(value);
  };
  all_inputs[input_count++] = use_select_value(cont->true_value());
  all_inputs[input_count++] = use_select_value(cont->false_value());
  selector->EmitWithContinuation(opcode, output_count, outputs, input_count,
                                 all_inputs, cont);
}

void VisitWordCompare(InstructionSelector* selector, OpIndex node,
                      FlagsContinuation* cont) {
  WasmOperandGenerator g(selector);
  const ComparisonOp& cmp = selector->Get(node).Cast<ComparisonOp>();
  InstructionOperand inputs[] = {g.UseRegister(cmp.left()),
                                 g.UseRegisterOrImmediate(cmp.right())};
  EmitWasmWithContinuation(selector, kWasmCmp, 0, nullptr, arraysize(inputs),
                           inputs, cont);
}

void VisitFloatCompare(InstructionSelector* selector, ArchOpcode opcode,
                       OpIndex node, FlagsContinuation* cont) {
  WasmOperandGenerator g(selector);
  const ComparisonOp& cmp = selector->Get(node).Cast<ComparisonOp>();
  InstructionOperand inputs[] = {g.UseRegister(cmp.left()),
                                 g.UseRegister(cmp.right())};
  EmitWasmWithContinuation(selector, opcode, 0, nullptr, arraysize(inputs),
                           inputs, cont);
}

void VisitBinopWithOverflow(InstructionSelector* selector, OpIndex node,
                            ArchOpcode opcode, FlagsContinuation* cont) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  InstructionOperand inputs[] = {g.UseRegister(op.input(0)),
                                 g.UseRegisterOrImmediate(op.input(1))};
  InstructionOperand outputs[] = {g.DefineAsRegister(node)};
  EmitWasmWithContinuation(selector, opcode, arraysize(outputs), outputs,
                           arraysize(inputs), inputs, cont);
}

void VisitBinopWithOverflow(InstructionSelector* selector, OpIndex node,
                            ArchOpcode opcode) {
  OptionalOpIndex ovf = selector->FindProjection(node, 1);
  if (ovf.valid()) {
    FlagsContinuation cont = FlagsContinuation::ForSet(kOverflow, ovf.value());
    return VisitBinopWithOverflow(selector, node, opcode, &cont);
  }
  ArchOpcode plain_op = opcode;
  if (opcode == kWasmI32AddOvf) {
    plain_op = kWasmI32Add;
  } else if (opcode == kWasmI32SubOvf) {
    plain_op = kWasmI32Sub;
  } else if (opcode == kWasmI32MulOvf) {
    plain_op = kWasmI32Mul;
  }
  VisitRRO(selector, plain_op, node);
}

void VisitWord32PairBinop(InstructionSelector* selector, OpIndex node,
                          ArchOpcode opcode) {
  WasmOperandGenerator g(selector);
  const Word32PairBinopOp& op = selector->Cast<Word32PairBinopOp>(node);
  InstructionOperand inputs[] = {
      g.UseRegister(op.left_low()), g.UseRegister(op.left_high()),
      g.UseRegister(op.right_low()), g.UseRegister(op.right_high())};
  OptionalOpIndex projection1 = selector->FindProjection(node, 1);
  if (projection1.valid()) {
    InstructionOperand outputs[] = {g.DefineAsRegister(node),
                                    g.DefineAsRegister(projection1.value())};
    selector->Emit(opcode, arraysize(outputs), outputs, arraysize(inputs),
                   inputs);
  } else {
    InstructionOperand outputs[] = {g.DefineAsRegister(node)};
    selector->Emit(opcode, arraysize(outputs), outputs, arraysize(inputs),
                   inputs);
  }
}

void VisitWord32PairShift(InstructionSelector* selector, OpIndex node,
                          ArchOpcode opcode) {
  WasmOperandGenerator g(selector);
  const Word32PairBinopOp& op = selector->Cast<Word32PairBinopOp>(node);
  InstructionOperand inputs[] = {g.UseRegister(op.left_low()),
                                 g.UseRegister(op.left_high()),
                                 g.UseRegisterOrImmediate(op.right_low())};
  OptionalOpIndex projection1 = selector->FindProjection(node, 1);
  if (projection1.valid()) {
    InstructionOperand outputs[] = {g.DefineAsRegister(node),
                                    g.DefineAsRegister(projection1.value())};
    selector->Emit(opcode, arraysize(outputs), outputs, arraysize(inputs),
                   inputs);
  } else {
    InstructionOperand outputs[] = {g.DefineAsRegister(node)};
    selector->Emit(opcode, arraysize(outputs), outputs, arraysize(inputs),
                   inputs);
  }
}

ArchOpcode AtomicRMWOpcode(const AtomicRMWOp& op, ArchOpcode int8_op,
                           ArchOpcode uint8_op, ArchOpcode int16_op,
                           ArchOpcode uint16_op, ArchOpcode word32_op) {
  if (op.memory_rep == MemoryRepresentation::Int8()) return int8_op;
  if (op.memory_rep == MemoryRepresentation::Uint8()) return uint8_op;
  if (op.memory_rep == MemoryRepresentation::Int16()) return int16_op;
  if (op.memory_rep == MemoryRepresentation::Uint16()) return uint16_op;
  DCHECK(op.memory_rep == MemoryRepresentation::Int32() ||
         op.memory_rep == MemoryRepresentation::Uint32());
  return word32_op;
}

void VisitWord32AtomicBinop(InstructionSelector* selector, OpIndex node,
                            ArchOpcode int8_op, ArchOpcode uint8_op,
                            ArchOpcode int16_op, ArchOpcode uint16_op,
                            ArchOpcode word32_op) {
  WasmOperandGenerator g(selector);
  const AtomicRMWOp& op = selector->Cast<AtomicRMWOp>(node);
  ArchOpcode opcode =
      AtomicRMWOpcode(op, int8_op, uint8_op, int16_op, uint16_op, word32_op);
  InstructionOperand inputs[5];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      op.base(), op.index(), 0, 0, inputs, &input_count);
  if (op.bin_op == AtomicRMWOp::BinOp::kCompareExchange) {
    inputs[input_count++] = g.UseRegister(op.expected().value());
  }
  inputs[input_count++] = g.UseRegister(op.value());
  InstructionOperand outputs[] = {g.DefineAsRegister(node)};
  selector->Emit(opcode | AddressingModeField::encode(mode), arraysize(outputs),
                 outputs, input_count, inputs);
}

void VisitTaggedAtomicRMW(InstructionSelector* selector, OpIndex node,
                          ArchOpcode opcode) {
  WasmOperandGenerator g(selector);
  const AtomicRMWOp& op = selector->Cast<AtomicRMWOp>(node);
  InstructionOperand inputs[5];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      op.base(), op.index(), 0, 0, inputs, &input_count, true);
  if (op.bin_op == AtomicRMWOp::BinOp::kCompareExchange) {
    inputs[input_count++] = g.UseUniqueRegister(op.expected().value());
  }
  inputs[input_count++] = g.UseUniqueRegister(op.value());
  InstructionOperand outputs[] = {g.DefineAsRegister(node)};
  InstructionOperand temps[] = {
      g.TempRegister(WriteBarrierDescriptor::ObjectRegister()),
      g.TempRegister(WriteBarrierDescriptor::SlotAddressRegister())};
  selector->Emit(opcode | AddressingModeField::encode(mode), arraysize(outputs),
                 outputs, input_count, inputs, arraysize(temps), temps);
}

void VisitStoreWithWriteBarrier(InstructionSelector* selector, OpIndex node,
                                std::optional<AtomicMemoryOrder> atomic_order) {
  WasmOperandGenerator g(selector);
  auto store = selector->store_view(node);
  const WriteBarrierKind write_barrier_kind =
      store.stored_rep().write_barrier_kind();
  DCHECK(CanBeTaggedPointer(store.stored_rep().representation()));
  InstructionOperand inputs[4];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      store.base(), store.index(), store.displacement(),
      store.element_size_log2(), inputs, &input_count, true);
  inputs[input_count++] = g.UseUniqueRegister(store.value());
  InstructionCode code;
  if (write_barrier_kind == kSkippedWriteBarrier) {
    code = atomic_order ? kArchAtomicStoreSkippedWriteBarrier |
                              AtomicMemoryOrderField::encode(*atomic_order)
                        : kArchStoreSkippedWriteBarrier;
  } else {
    const RecordWriteMode record_write_mode =
        WriteBarrierKindToRecordWriteMode(write_barrier_kind);
    code = atomic_order
               ? kArchAtomicStoreWithWriteBarrier |
                     AtomicMemoryOrderField::encode(*atomic_order) |
                     AtomicStoreRecordWriteModeField::encode(record_write_mode)
               : kArchStoreWithWriteBarrier |
                     RecordWriteModeField::encode(record_write_mode);
  }
  code |= AddressingModeField::encode(mode);
  InstructionOperand temps[1];
  size_t temp_count = 0;
  const ArchOpcode op = ArchOpcodeField::decode(code);
  if (op == kArchStoreSkippedWriteBarrier ||
      op == kArchAtomicStoreSkippedWriteBarrier) {
    temps[temp_count++] = g.TempRegister();
  }
  selector->Emit(code, 0, nullptr, input_count, inputs, temp_count, temps);
}

void VisitWord32AtomicPair(InstructionSelector* selector, OpIndex node,
                           ArchOpcode opcode) {
  WasmOperandGenerator g(selector);
  const AtomicWord32PairOp& op = selector->Cast<AtomicWord32PairOp>(node);
  InstructionOperand inputs[7];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      op.base(), op.index(), op.offset, 0, inputs, &input_count);
  if (op.kind == AtomicWord32PairOp::Kind::kCompareExchange) {
    inputs[input_count++] = g.UseRegister(op.expected_low().value());
    inputs[input_count++] = g.UseRegister(op.expected_high().value());
  }
  if (op.kind != AtomicWord32PairOp::Kind::kLoad) {
    inputs[input_count++] = g.UseRegister(op.value_low().value());
    inputs[input_count++] = g.UseRegister(op.value_high().value());
  }
  InstructionOperand outputs[2];
  size_t output_count = 0;
  int projections = 0;
  if (op.kind != AtomicWord32PairOp::Kind::kStore) {
    OptionalOpIndex projection0 = selector->FindProjection(node, 0);
    OptionalOpIndex projection1 = selector->FindProjection(node, 1);
    if (projection0.valid()) {
      outputs[output_count++] = g.DefineAsRegister(projection0.value());
      projections |= 1;
    }
    if (projection1.valid()) {
      outputs[output_count++] = g.DefineAsRegister(projection1.value());
      projections |= 2;
    }
  }
  selector->Emit(opcode | AddressingModeField::encode(mode) |
                     MiscField::encode(projections),
                 output_count, outputs, input_count, inputs);
}

}  // namespace

void InstructionSelector::VisitStackSlot(OpIndex node) {
  const StackSlotOp& stack_slot = Cast<StackSlotOp>(node);
  int slot = frame_->AllocateSpillSlot(stack_slot.size, stack_slot.alignment,
                                       stack_slot.is_tagged);
  OperandGenerator g(this);
  Emit(kArchStackSlot, g.DefineAsRegister(node),
       sequence()->AddImmediate(Constant(slot)), 0, nullptr);
}

void InstructionSelector::VisitAbortCSADcheck(OpIndex node) {
  WasmOperandGenerator g(this);
  const AbortCSADcheckOp& op = Cast<AbortCSADcheckOp>(node);
  Emit(kArchAbortCSADcheck, g.NoOutput(), g.UseFixed(op.message(), w1));
}

void InstructionSelector::VisitLoad(OpIndex node) {
  LoadView load = load_view(node);
  LoadRepresentation load_rep = load.loaded_rep();
  ArchOpcode opcode;
  switch (load_rep.representation()) {
    case MachineRepresentation::kFloat32:
      opcode = kWasmF32Load;
      break;
    case MachineRepresentation::kFloat64:
      opcode = kWasmF64Load;
      break;
    case MachineRepresentation::kBit:
    case MachineRepresentation::kWord8:
      opcode = load_rep.IsUnsigned() ? kWasmI32Load8U : kWasmI32Load8S;
      break;
    case MachineRepresentation::kWord16:
      opcode = load_rep.IsUnsigned() ? kWasmI32Load16U : kWasmI32Load16S;
      break;
    case MachineRepresentation::kTaggedSigned:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kWord32:
      opcode = kWasmI32Load;
      break;
    case MachineRepresentation::kSimd128:
      opcode = kWasmS128MemOp;
      break;
    case MachineRepresentation::kCompressedPointer:
    case MachineRepresentation::kCompressed:
    case MachineRepresentation::kSandboxedPointer:
    case MachineRepresentation::kMapWord:
    case MachineRepresentation::kWord64:
    case MachineRepresentation::kNone:
    case MachineRepresentation::kSimd256:
    case MachineRepresentation::kProtectedPointer:
    case MachineRepresentation::kIndirectPointer:
    case MachineRepresentation::kFloat16:
    case MachineRepresentation::kFloat16RawBits:
      UNREACHABLE();
  }
  WasmOperandGenerator g(this);
  InstructionOperand inputs[3];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      load.base(), load.index(), load.displacement(), load.element_size_log2(),
      inputs, &input_count);
  InstructionOperand outputs[] = {g.DefineAsRegister(node)};
  InstructionCode code = opcode | AddressingModeField::encode(mode);
  if (opcode == kWasmS128MemOp) {
    code |= MiscField::encode(Assembler::kSimd128LoadOpcode);
  }
  Emit(code, arraysize(outputs), outputs, input_count, inputs);
}

void InstructionSelector::VisitStore(OpIndex node) {
  WasmOperandGenerator g(this);
  StoreView store = store_view(node);
  WriteBarrierKind write_barrier_kind = store.stored_rep().write_barrier_kind();
  MachineRepresentation rep = store.stored_rep().representation();
  InstructionOperand inputs[4];
  size_t input_count = 0;

  if (write_barrier_kind != kNoWriteBarrier &&
      !v8_flags.disable_write_barriers) {
    return VisitStoreWithWriteBarrier(this, node, std::nullopt);
  }

  ArchOpcode opcode;
  switch (rep) {
    case MachineRepresentation::kFloat32:
      opcode = kWasmF32Store;
      break;
    case MachineRepresentation::kFloat64:
      opcode = kWasmF64Store;
      break;
    case MachineRepresentation::kBit:
    case MachineRepresentation::kWord8:
      opcode = kWasmI32Store8;
      break;
    case MachineRepresentation::kWord16:
      opcode = kWasmI32Store16;
      break;
    case MachineRepresentation::kTaggedSigned:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kWord32:
      opcode = kWasmI32Store;
      break;
    case MachineRepresentation::kSimd128:
      opcode = kWasmS128MemOp;
      break;
    case MachineRepresentation::kCompressedPointer:
    case MachineRepresentation::kCompressed:
    case MachineRepresentation::kSandboxedPointer:
    case MachineRepresentation::kMapWord:
    case MachineRepresentation::kWord64:
    case MachineRepresentation::kNone:
    case MachineRepresentation::kSimd256:
    case MachineRepresentation::kProtectedPointer:
    case MachineRepresentation::kIndirectPointer:
    case MachineRepresentation::kFloat16:
    case MachineRepresentation::kFloat16RawBits:
      UNREACHABLE();
  }
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      store.base(), store.index(), store.displacement(),
      store.element_size_log2(), inputs, &input_count);
  inputs[input_count++] = g.UseRegister(store.value());
  InstructionCode code = opcode | AddressingModeField::encode(mode);
  if (opcode == kWasmS128MemOp) {
    code |= MiscField::encode(Assembler::kSimd128StoreOpcode);
  }
  Emit(code, 0, nullptr, input_count, inputs);
}

#define RR_OP_LIST(V)                                  \
  V(Word32Clz, kWasmI32Clz)                            \
  V(Word32Ctz, kWasmI32Ctz)                            \
  V(Word32Popcnt, kWasmI32Popcnt)                      \
  V(SignExtendWord8ToInt32, kWasmI32Extend8S)          \
  V(SignExtendWord16ToInt32, kWasmI32Extend16S)        \
  V(Float32Abs, kWasmF32Abs)                           \
  V(Float32Neg, kWasmF32Neg)                           \
  V(Float32Sqrt, kWasmF32Sqrt)                         \
  V(Float32RoundUp, kWasmF32Ceil)                      \
  V(Float32RoundDown, kWasmF32Floor)                   \
  V(Float32RoundTruncate, kWasmF32Trunc)               \
  V(Float32RoundTiesEven, kWasmF32Nearest)             \
  V(Float64Abs, kWasmF64Abs)                           \
  V(Float64Neg, kWasmF64Neg)                           \
  V(Float64Sqrt, kWasmF64Sqrt)                         \
  V(Float64RoundUp, kWasmF64Ceil)                      \
  V(Float64RoundDown, kWasmF64Floor)                   \
  V(Float64RoundTruncate, kWasmF64Trunc)               \
  V(Float64RoundTiesEven, kWasmF64Nearest)             \
  V(Float64SilenceNaN, kWasmF64SilenceNaN)             \
  V(ChangeFloat32ToFloat64, kWasmF64PromoteF32)        \
  V(TruncateFloat64ToFloat32, kWasmF32DemoteF64)       \
  V(RoundInt32ToFloat32, kWasmF32ConvertI32S)          \
  V(RoundUint32ToFloat32, kWasmF32ConvertI32U)         \
  V(ChangeInt32ToFloat64, kWasmF64ConvertI32S)         \
  V(ChangeUint32ToFloat64, kWasmF64ConvertI32U)        \
  V(ChangeFloat64ToInt32, kWasmI32TruncF64S)           \
  V(RoundFloat64ToInt32, kWasmI32TruncF64S)            \
  V(ChangeFloat64ToUint32, kWasmI32TruncF64U)          \
  V(TruncateFloat64ToUint32, kWasmI32TruncF64U)        \
  V(TruncateFloat64ToWord32, kArchTruncateDoubleToI)   \
  V(Word32ReverseBytes, kWasmI32ReverseBytes)          \
  V(BitcastFloat32ToInt32, kWasmI32ReinterpretF32)     \
  V(BitcastInt32ToFloat32, kWasmF32ReinterpretI32)     \
  V(Float64ExtractLowWord32, kWasmF64ExtractLowWord32) \
  V(Float64ExtractHighWord32, kWasmF64ExtractHighWord32)

#define RRR_OP_LIST(V)               \
  V(Int32MulHigh, kWasmI32MulHighS)  \
  V(Uint32MulHigh, kWasmI32MulHighU) \
  V(Float32Add, kWasmF32Add)         \
  V(Float32Sub, kWasmF32Sub)         \
  V(Float32Mul, kWasmF32Mul)         \
  V(Float32Div, kWasmF32Div)         \
  V(Float32Min, kWasmF32Min)         \
  V(Float32Max, kWasmF32Max)         \
  V(Float64Add, kWasmF64Add)         \
  V(Float64Sub, kWasmF64Sub)         \
  V(Float64Mul, kWasmF64Mul)         \
  V(Float64Div, kWasmF64Div)         \
  V(Float64Min, kWasmF64Min)         \
  V(Float64Max, kWasmF64Max)

#define RRO_OP_LIST(V)       \
  V(Word32And, kWasmI32And)  \
  V(Word32Or, kWasmI32Or)    \
  V(Word32Xor, kWasmI32Xor)  \
  V(Word32Shl, kWasmI32Shl)  \
  V(Word32Shr, kWasmI32ShrU) \
  V(Word32Sar, kWasmI32ShrS) \
  V(Word32Rol, kWasmI32Rotl) \
  V(Word32Ror, kWasmI32Rotr) \
  V(Int32Add, kWasmI32Add)   \
  V(Int32Sub, kWasmI32Sub)   \
  V(Int32Mul, kWasmI32Mul)   \
  V(Int32Div, kWasmI32DivS)  \
  V(Uint32Div, kWasmI32DivU) \
  V(Int32Mod, kWasmI32RemS)  \
  V(Uint32Mod, kWasmI32RemU)

#define RR_VISITOR(Name, opcode)                        \
  void InstructionSelector::Visit##Name(OpIndex node) { \
    VisitRR(this, opcode, node);                        \
  }
RR_OP_LIST(RR_VISITOR)
#undef RR_VISITOR
#undef RR_OP_LIST

#define RRR_VISITOR(Name, opcode)                       \
  void InstructionSelector::Visit##Name(OpIndex node) { \
    VisitRRR(this, opcode, node);                       \
  }
RRR_OP_LIST(RRR_VISITOR)
#undef RRR_VISITOR
#undef RRR_OP_LIST

#define RRO_VISITOR(Name, opcode)                       \
  void InstructionSelector::Visit##Name(OpIndex node) { \
    VisitRRO(this, opcode, node);                       \
  }
RRO_OP_LIST(RRO_VISITOR)
#undef RRO_VISITOR
#undef RRO_OP_LIST

#define UNIMPLEMENTED_OP_LIST(V)     \
  V(TrappingLoad)                    \
  V(TrappingStore)                   \
  V(Uint64Add128)                    \
  V(Uint64Sub128)                    \
  V(TruncateFloat64ToFloat16RawBits) \
  V(ChangeFloat16RawBitsToFloat64)

#define UNREACHABLE_OP_LIST(V) \
  V(UnalignedLoad)             \
  V(UnalignedStore)            \
  V(Word64ReverseBytes)        \
  V(Int32AbsWithOverflow)      \
  V(Int64AbsWithOverflow)

#define UNIMPLEMENTED_VISITOR(Name) \
  void InstructionSelector::Visit##Name(OpIndex node) { UNIMPLEMENTED(); }
UNIMPLEMENTED_OP_LIST(UNIMPLEMENTED_VISITOR)
#undef UNIMPLEMENTED_OP_LIST

#define UNREACHABLE_VISITOR(Name) \
  void InstructionSelector::Visit##Name(OpIndex node) { UNREACHABLE(); }
UNREACHABLE_OP_LIST(UNREACHABLE_VISITOR)
#undef UNREACHABLE_VISITOR
#undef UNREACHABLE_OP_LIST

void InstructionSelector::VisitWord64MulWide(OpIndex node, bool is_signed) {
  UNIMPLEMENTED();
}

void InstructionSelector::VisitInt32AddWithOverflow(OpIndex node) {
  VisitBinopWithOverflow(this, node, kWasmI32AddOvf);
}

void InstructionSelector::VisitInt32SubWithOverflow(OpIndex node) {
  VisitBinopWithOverflow(this, node, kWasmI32SubOvf);
}

void InstructionSelector::VisitInt32MulWithOverflow(OpIndex node) {
  VisitBinopWithOverflow(this, node, kWasmI32MulOvf);
}

void InstructionSelector::VisitInt32PairAdd(OpIndex node) {
  VisitWord32PairBinop(this, node, kWasmI32PairAdd);
}

void InstructionSelector::VisitInt32PairSub(OpIndex node) {
  VisitWord32PairBinop(this, node, kWasmI32PairSub);
}

void InstructionSelector::VisitInt32PairMul(OpIndex node) {
  if (FindProjection(node, 1).valid()) {
    return VisitWord32PairBinop(this, node, kWasmI32PairMul);
  }
  WasmOperandGenerator g(this);
  const Word32PairBinopOp& op = Cast<Word32PairBinopOp>(node);
  Emit(kWasmI32Mul, g.DefineAsRegister(node), g.UseRegister(op.left_low()),
       g.UseRegisterOrImmediate(op.right_low()));
}

void InstructionSelector::VisitWord32PairShl(OpIndex node) {
  VisitWord32PairShift(this, node, kWasmI32PairShl);
}

void InstructionSelector::VisitWord32PairShr(OpIndex node) {
  VisitWord32PairShift(this, node, kWasmI32PairShr);
}

void InstructionSelector::VisitWord32PairSar(OpIndex node) {
  VisitWord32PairShift(this, node, kWasmI32PairSar);
}

void InstructionSelector::VisitFloat64Mod(OpIndex node) {
  WasmOperandGenerator g(this);
  const Operation& op = this->Get(node);
  Emit(kWasmF64Mod, g.DefineAsFixed(node, d0), g.UseFixed(op.input(0), d0),
       g.UseFixed(op.input(1), d1))
      ->MarkAsCall();
}

void InstructionSelector::VisitFloat64Ieee754Binop(OpIndex node,
                                                   InstructionCode opcode) {
  WasmOperandGenerator g(this);
  const Operation& op = this->Get(node);
  Emit(opcode, g.DefineAsFixed(node, d0), g.UseFixed(op.input(0), d0),
       g.UseFixed(op.input(1), d1))
      ->MarkAsCall();
}

void InstructionSelector::VisitFloat64Ieee754Unop(OpIndex node,
                                                  InstructionCode opcode) {
  WasmOperandGenerator g(this);
  const Operation& op = this->Get(node);
  Emit(opcode, g.DefineAsFixed(node, d0), g.UseFixed(op.input(0), d0))
      ->MarkAsCall();
}

void InstructionSelector::VisitTruncateFloat32ToInt32(OpIndex node) {
  WasmOperandGenerator g(this);
  const Operation& op = this->Get(node);
  InstructionCode opcode = kWasmI32TruncF32S;
  if (op.Is<Opmask::kTruncateFloat32ToInt32OverflowToMin>()) {
    opcode |= MiscField::encode(true);
  }
  Emit(opcode, g.DefineAsRegister(node),
       g.UseRegister(Cast<ChangeOp>(node).input()));
}

void InstructionSelector::VisitTruncateFloat32ToUint32(OpIndex node) {
  WasmOperandGenerator g(this);
  const ChangeOp& change = Cast<ChangeOp>(node);
  InstructionCode opcode = kWasmI32TruncF32U;
  if (change.Is<Opmask::kTruncateFloat32ToUint32OverflowToMin>()) {
    opcode |= MiscField::encode(true);
  }
  Emit(opcode, g.DefineAsRegister(node), g.UseRegister(change.input()));
}

void InstructionSelector::VisitBitcastWord32PairToFloat64(OpIndex node) {
  WasmOperandGenerator g(this);
  const BitcastWord32PairToFloat64Op& op =
      Cast<BitcastWord32PairToFloat64Op>(node);
  Emit(kWasmF64FromWord32Pair, g.DefineAsRegister(node),
       g.UseRegister(op.low_word32()), g.UseRegister(op.high_word32()));
}

void InstructionSelector::VisitStackPointerGreaterThan(
    OpIndex node, FlagsContinuation* cont) {
  const StackPointerGreaterThanOp& op = Cast<StackPointerGreaterThanOp>(node);
  InstructionCode opcode =
      kArchStackPointerGreaterThan |
      StackCheckField::encode(static_cast<StackCheckKind>(op.kind));
  WasmOperandGenerator g(this);
  InstructionOperand inputs[] = {g.UseRegister(op.stack_limit())};
  EmitWasmWithContinuation(this, opcode, 0, nullptr, arraysize(inputs), inputs,
                           cont);
}

void InstructionSelector::VisitWordCompareZero(OpIndex user, OpIndex value,
                                               FlagsContinuation* cont) {
  ConsumeEqualZero(&user, &value, cont);

  const Operation& value_op = Get(value);
  if (CanCover(user, value)) {
    if (const ComparisonOp* comparison = value_op.TryCast<ComparisonOp>()) {
      switch (comparison->rep.MapTaggedToWord().value()) {
        case RegisterRepresentation::Word32():
          cont->OverwriteAndNegateIfEqual(
              GetComparisonFlagCondition(*comparison));
          return VisitWordCompare(this, value, cont);
        case RegisterRepresentation::Float32():
        case RegisterRepresentation::Float64(): {
          ArchOpcode opcode =
              comparison->rep == RegisterRepresentation::Float32()
                  ? kWasmF32Cmp
                  : kWasmF64Cmp;
          switch (comparison->kind) {
            case ComparisonOp::Kind::kEqual:
              cont->OverwriteAndNegateIfEqual(kEqual);
              return VisitFloatCompare(this, opcode, value, cont);
            case ComparisonOp::Kind::kSignedLessThan:
              cont->OverwriteAndNegateIfEqual(kFloatLessThan);
              return VisitFloatCompare(this, opcode, value, cont);
            case ComparisonOp::Kind::kSignedLessThanOrEqual:
              cont->OverwriteAndNegateIfEqual(kFloatLessThanOrEqual);
              return VisitFloatCompare(this, opcode, value, cont);
            default:
              UNREACHABLE();
          }
        }
        default:
          break;
      }
    } else if (const ProjectionOp* projection =
                   value_op.TryCast<ProjectionOp>()) {
      if (projection->index == 1u) {
        OpIndex node = projection->input();
        if (const OverflowCheckedBinopOp* binop =
                TryCast<OverflowCheckedBinopOp>(node);
            binop && CanDoBranchIfOverflowFusion(node)) {
          DCHECK(binop->rep == WordRepresentation::Word32());
          cont->OverwriteAndNegateIfEqual(kOverflow);
          switch (binop->kind) {
            case OverflowCheckedBinopOp::Kind::kSignedAdd:
              return VisitBinopWithOverflow(this, node, kWasmI32AddOvf, cont);
            case OverflowCheckedBinopOp::Kind::kSignedSub:
              return VisitBinopWithOverflow(this, node, kWasmI32SubOvf, cont);
            case OverflowCheckedBinopOp::Kind::kSignedMul:
              return VisitBinopWithOverflow(this, node, kWasmI32MulOvf, cont);
          }
        }
      }
    } else if (value_op.Is<StackPointerGreaterThanOp>()) {
      cont->OverwriteAndNegateIfEqual(kStackPointerGreaterThanCondition);
      return VisitStackPointerGreaterThan(value, cont);
    } else if (const turboshaft::WordBinopOp* and_op =
                   value_op.TryCast<Opmask::kWord32BitwiseAnd>();
               and_op &&
               (cont->condition() == kEqual ||
                cont->condition() == kNotEqual)) {
      WasmOperandGenerator g(this);
      OpIndex left = and_op->left();
      OpIndex right = and_op->right();
      int32_t imm;
      if (MatchIntegralWord32Constant(left, &imm) &&
          !MatchIntegralWord32Constant(right, &imm)) {
        std::swap(left, right);
      }
      InstructionOperand inputs[] = {
          g.UseRegister(left),
          g.UseRegisterOrImmediate(right),
      };
      return EmitWasmWithContinuation(this, kWasmTst, 0, nullptr,
                                      arraysize(inputs), inputs, cont);
    }
  }

  WasmOperandGenerator g(this);
  InstructionOperand inputs[] = {g.UseRegister(value)};
  EmitWasmWithContinuation(this, kWasmCmpZero, 0, nullptr, arraysize(inputs),
                           inputs, cont);
}

void InstructionSelector::VisitSwitch(OpIndex node, const SwitchInfo& sw) {
  WasmOperandGenerator g(this);
  const SwitchOp& op = Cast<SwitchOp>(node);
  InstructionOperand value_operand = g.UseRegister(op.input());

  if (enable_switch_jump_table_) {
    static const size_t kMaxTableSwitchValueRange = 2 << 16;
    size_t table_space_cost = 4 + sw.value_range();
    size_t table_time_cost = 3;
    size_t lookup_space_cost = 3 + 2 * sw.case_count();
    size_t lookup_time_cost = sw.case_count();
    if (sw.case_count() > 0 &&
        table_space_cost + 3 * table_time_cost <=
            lookup_space_cost + 3 * lookup_time_cost &&
        sw.min_value() > std::numeric_limits<int32_t>::min() &&
        sw.value_range() <= kMaxTableSwitchValueRange) {
      InstructionOperand index_operand = value_operand;
      if (sw.min_value()) {
        index_operand = g.TempRegister();
        Emit(kWasmI32Sub, index_operand, value_operand,
             g.TempImmediate(sw.min_value()));
      }
      return EmitTableSwitch(sw, index_operand);
    }
  }

  return EmitBinarySearchSwitch(sw, value_operand);
}

void InstructionSelector::VisitWord32Equal(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kEqual, node);
  const ComparisonOp& equal = Cast<ComparisonOp>(node);
  if (MatchIntegralZero(equal.right())) {
    return VisitWordCompareZero(node, equal.left(), &cont);
  }
  VisitWordCompare(this, node, &cont);
}

void InstructionSelector::VisitInt32LessThan(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kSignedLessThan, node);
  VisitWordCompare(this, node, &cont);
}

void InstructionSelector::VisitInt32LessThanOrEqual(OpIndex node) {
  FlagsContinuation cont =
      FlagsContinuation::ForSet(kSignedLessThanOrEqual, node);
  VisitWordCompare(this, node, &cont);
}

void InstructionSelector::VisitUint32LessThan(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kUnsignedLessThan, node);
  VisitWordCompare(this, node, &cont);
}

void InstructionSelector::VisitUint32LessThanOrEqual(OpIndex node) {
  FlagsContinuation cont =
      FlagsContinuation::ForSet(kUnsignedLessThanOrEqual, node);
  VisitWordCompare(this, node, &cont);
}

void InstructionSelector::VisitFloat32Equal(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kEqual, node);
  VisitFloatCompare(this, kWasmF32Cmp, node, &cont);
}

void InstructionSelector::VisitFloat32LessThan(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kFloatLessThan, node);
  VisitFloatCompare(this, kWasmF32Cmp, node, &cont);
}

void InstructionSelector::VisitFloat32LessThanOrEqual(OpIndex node) {
  FlagsContinuation cont =
      FlagsContinuation::ForSet(kFloatLessThanOrEqual, node);
  VisitFloatCompare(this, kWasmF32Cmp, node, &cont);
}

void InstructionSelector::VisitFloat64Equal(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kEqual, node);
  VisitFloatCompare(this, kWasmF64Cmp, node, &cont);
}

void InstructionSelector::VisitFloat64LessThan(OpIndex node) {
  FlagsContinuation cont = FlagsContinuation::ForSet(kFloatLessThan, node);
  VisitFloatCompare(this, kWasmF64Cmp, node, &cont);
}

void InstructionSelector::VisitFloat64LessThanOrEqual(OpIndex node) {
  FlagsContinuation cont =
      FlagsContinuation::ForSet(kFloatLessThanOrEqual, node);
  VisitFloatCompare(this, kWasmF64Cmp, node, &cont);
}

void InstructionSelector::VisitWord32AtomicLoad(OpIndex node) {
  WasmOperandGenerator g(this);
  LoadView load = load_view(node);
  LoadRepresentation load_rep = load.loaded_rep();
  ArchOpcode opcode;
  switch (load_rep.representation()) {
    case MachineRepresentation::kWord8:
      opcode = load_rep.IsSigned() ? kAtomicLoadInt8 : kAtomicLoadUint8;
      break;
    case MachineRepresentation::kWord16:
      opcode = load_rep.IsSigned() ? kAtomicLoadInt16 : kAtomicLoadUint16;
      break;
    case MachineRepresentation::kTaggedSigned:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kWord32:
      opcode = kAtomicLoadWord32;
      break;
    default:
      UNREACHABLE();
  }
  InstructionOperand inputs[3];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      load.base(), load.index(), load.displacement(), load.element_size_log2(),
      inputs, &input_count);
  InstructionOperand outputs[] = {g.DefineAsRegister(node)};
  Emit(opcode | AddressingModeField::encode(mode), arraysize(outputs), outputs,
       input_count, inputs);
}

void InstructionSelector::VisitWord32AtomicStore(OpIndex node) {
  WasmOperandGenerator g(this);
  StoreView store = store_view(node);
  if (store.stored_rep().write_barrier_kind() != kNoWriteBarrier &&
      !v8_flags.disable_write_barriers) {
    return VisitStoreWithWriteBarrier(this, node, store.memory_order().value());
  }
  ArchOpcode opcode;
  switch (store.stored_rep().representation()) {
    case MachineRepresentation::kWord8:
      opcode = kAtomicStoreWord8;
      break;
    case MachineRepresentation::kWord16:
      opcode = kAtomicStoreWord16;
      break;
    case MachineRepresentation::kTaggedSigned:
    case MachineRepresentation::kTaggedPointer:
    case MachineRepresentation::kTagged:
    case MachineRepresentation::kWord32:
      opcode = kAtomicStoreWord32;
      break;
    default:
      UNREACHABLE();
  }
  InstructionOperand inputs[4];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      store.base(), store.index(), store.displacement(),
      store.element_size_log2(), inputs, &input_count);
  inputs[input_count++] = g.UseRegister(store.value());
  Emit(opcode | AddressingModeField::encode(mode), 0, nullptr, input_count,
       inputs);
}

void InstructionSelector::VisitMemoryBarrier(OpIndex node) {
  WasmOperandGenerator g(this);
  Emit(kWasmAtomicFence, g.NoOutput());
}

void InstructionSelector::VisitTaggedAtomicExchange(OpIndex node) {
  VisitTaggedAtomicRMW(this, node, kAtomicExchangeWithWriteBarrier);
}

void InstructionSelector::VisitTaggedAtomicCompareExchange(OpIndex node) {
  VisitTaggedAtomicRMW(this, node, kAtomicCompareExchangeWithWriteBarrier);
}

void InstructionSelector::VisitWord32AtomicExchange(OpIndex node) {
  VisitWord32AtomicBinop(this, node, kAtomicExchangeInt8, kAtomicExchangeUint8,
                         kAtomicExchangeInt16, kAtomicExchangeUint16,
                         kAtomicExchangeWord32);
}

void InstructionSelector::VisitWord32AtomicCompareExchange(OpIndex node) {
  VisitWord32AtomicBinop(
      this, node, kAtomicCompareExchangeInt8, kAtomicCompareExchangeUint8,
      kAtomicCompareExchangeInt16, kAtomicCompareExchangeUint16,
      kAtomicCompareExchangeWord32);
}

#define VISIT_ATOMIC_BINOP(op)                                                \
  void InstructionSelector::VisitWord32Atomic##op(OpIndex node) {             \
    VisitWord32AtomicBinop(this, node, kAtomic##op##Int8, kAtomic##op##Uint8, \
                           kAtomic##op##Int16, kAtomic##op##Uint16,           \
                           kAtomic##op##Word32);                              \
  }
VISIT_ATOMIC_BINOP(Add)
VISIT_ATOMIC_BINOP(Sub)
VISIT_ATOMIC_BINOP(And)
VISIT_ATOMIC_BINOP(Or)
VISIT_ATOMIC_BINOP(Xor)
#undef VISIT_ATOMIC_BINOP

void InstructionSelector::VisitWord32AtomicPairLoad(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairLoad);
}

void InstructionSelector::VisitWord32AtomicPairStore(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairStore);
}

void InstructionSelector::VisitWord32AtomicPairAdd(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairAdd);
}

void InstructionSelector::VisitWord32AtomicPairSub(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairSub);
}

void InstructionSelector::VisitWord32AtomicPairAnd(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairAnd);
}

void InstructionSelector::VisitWord32AtomicPairOr(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairOr);
}

void InstructionSelector::VisitWord32AtomicPairXor(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairXor);
}

void InstructionSelector::VisitWord32AtomicPairExchange(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairExchange);
}

void InstructionSelector::VisitWord32AtomicPairCompareExchange(OpIndex node) {
  VisitWord32AtomicPair(this, node, kWasmI32AtomicPairCompareExchange);
}

#if V8_ENABLE_WEBASSEMBLY
void InstructionSelector::VisitSetStackPointer(OpIndex node) {
  OperandGenerator g(this);
  auto input = g.UseRegister(Cast<turboshaft::SetStackPointerOp>(node).value());
  Emit(kArchSetStackPointer, 0, nullptr, 1, &input);
}

void InstructionSelector::VisitSimd128ReverseBytes(OpIndex node) {
  UNREACHABLE();
}

namespace {

constexpr uint32_t SimdOpcodeIndex(wasm::WasmOpcode opcode) {
  return opcode > 0xffff ? (opcode & 0xfff) : (opcode & 0xff);
}

InstructionCode SimdCode(ArchOpcode arch_opcode, uint32_t index) {
  DCHECK(MiscField::is_valid(index));
  return arch_opcode | MiscField::encode(index);
}

void VisitSimd(InstructionSelector* selector, OpIndex node,
               wasm::WasmOpcode opcode,
               std::initializer_list<int> input_order = {}) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  InstructionOperand inputs[3];
  size_t input_count = 0;
  if (input_order.size() == 0) {
    for (OpIndex input : op.inputs()) {
      inputs[input_count++] = g.UseRegister(input);
    }
  } else {
    for (int index : input_order) {
      inputs[input_count++] = g.UseRegister(op.input(index));
    }
  }
  InstructionOperand output = g.DefineAsRegister(node);
  selector->Emit(SimdCode(kWasmSimd, SimdOpcodeIndex(opcode)), 1, &output,
                 input_count, inputs);
}

void VisitSimdLane(InstructionSelector* selector, OpIndex node,
                   wasm::WasmOpcode opcode, uint8_t lane) {
  WasmOperandGenerator g(selector);
  const Operation& op = selector->Get(node);
  InstructionOperand inputs[3];
  size_t input_count = 0;
  for (OpIndex input : op.inputs()) {
    inputs[input_count++] = g.UseRegister(input);
  }
  inputs[input_count++] = g.UseImmediate(lane);
  InstructionOperand output = g.DefineAsRegister(node);
  selector->Emit(SimdCode(kWasmSimdLane, SimdOpcodeIndex(opcode)), 1, &output,
                 input_count, inputs);
}

void VisitSimdMemory(InstructionSelector* selector, OpIndex node,
                     uint32_t opcode_index, OpIndex base, OpIndex index,
                     int offset, OptionalOpIndex value,
                     std::optional<uint8_t> lane) {
  WasmOperandGenerator g(selector);
  InstructionOperand inputs[6];
  size_t input_count = 0;
  AddressingMode mode = g.GetEffectiveAddressMemoryOperand(
      base, index, offset, 0, inputs, &input_count);
  if (value.valid()) inputs[input_count++] = g.UseRegister(value.value());
  if (lane.has_value()) inputs[input_count++] = g.UseImmediate(*lane);
  const InstructionCode code =
      SimdCode(lane.has_value() ? kWasmS128MemLaneOp : kWasmS128MemOp,
               opcode_index) |
      AddressingModeField::encode(mode);
  if (selector->Get(node).outputs_rep().empty()) {
    selector->Emit(code, 0, nullptr, input_count, inputs);
  } else {
    InstructionOperand output = g.DefineAsRegister(node);
    selector->Emit(code, 1, &output, input_count, inputs);
  }
}

}  // namespace

#define SIMD_PLAIN_LIST(V)       \
  V(F32x4Abs)                    \
  V(F32x4Add)                    \
  V(F32x4Ceil)                   \
  V(F32x4DemoteF64x2Zero)        \
  V(F32x4Div)                    \
  V(F32x4Eq)                     \
  V(F32x4Floor)                  \
  V(F32x4Ge)                     \
  V(F32x4Gt)                     \
  V(F32x4Le)                     \
  V(F32x4Lt)                     \
  V(F32x4Max)                    \
  V(F32x4Min)                    \
  V(F32x4Mul)                    \
  V(F32x4Ne)                     \
  V(F32x4NearestInt)             \
  V(F32x4Neg)                    \
  V(F32x4Pmax)                   \
  V(F32x4Pmin)                   \
  V(F32x4Qfma)                   \
  V(F32x4Qfms)                   \
  V(F32x4RelaxedMax)             \
  V(F32x4RelaxedMin)             \
  V(F32x4SConvertI32x4)          \
  V(F32x4Splat)                  \
  V(F32x4Sqrt)                   \
  V(F32x4Sub)                    \
  V(F32x4Trunc)                  \
  V(F32x4UConvertI32x4)          \
  V(F64x2Abs)                    \
  V(F64x2Add)                    \
  V(F64x2Ceil)                   \
  V(F64x2ConvertLowI32x4S)       \
  V(F64x2ConvertLowI32x4U)       \
  V(F64x2Div)                    \
  V(F64x2Eq)                     \
  V(F64x2Floor)                  \
  V(F64x2Le)                     \
  V(F64x2Lt)                     \
  V(F64x2Max)                    \
  V(F64x2Min)                    \
  V(F64x2Mul)                    \
  V(F64x2Ne)                     \
  V(F64x2NearestInt)             \
  V(F64x2Neg)                    \
  V(F64x2Pmax)                   \
  V(F64x2Pmin)                   \
  V(F64x2PromoteLowF32x4)        \
  V(F64x2Qfma)                   \
  V(F64x2Qfms)                   \
  V(F64x2RelaxedMax)             \
  V(F64x2RelaxedMin)             \
  V(F64x2Splat)                  \
  V(F64x2Sqrt)                   \
  V(F64x2Sub)                    \
  V(F64x2Trunc)                  \
  V(I16x8Abs)                    \
  V(I16x8Add)                    \
  V(I16x8AddSatS)                \
  V(I16x8AddSatU)                \
  V(I16x8AllTrue)                \
  V(I16x8BitMask)                \
  V(I16x8DotI8x16I7x16S)         \
  V(I16x8Eq)                     \
  V(I16x8ExtAddPairwiseI8x16S)   \
  V(I16x8ExtAddPairwiseI8x16U)   \
  V(I16x8ExtMulHighI8x16S)       \
  V(I16x8ExtMulHighI8x16U)       \
  V(I16x8ExtMulLowI8x16S)        \
  V(I16x8ExtMulLowI8x16U)        \
  V(I16x8GeS)                    \
  V(I16x8GeU)                    \
  V(I16x8GtS)                    \
  V(I16x8GtU)                    \
  V(I16x8LeS)                    \
  V(I16x8LeU)                    \
  V(I16x8LtS)                    \
  V(I16x8LtU)                    \
  V(I16x8MaxS)                   \
  V(I16x8MaxU)                   \
  V(I16x8MinS)                   \
  V(I16x8MinU)                   \
  V(I16x8Mul)                    \
  V(I16x8Ne)                     \
  V(I16x8Neg)                    \
  V(I16x8Q15MulRSatS)            \
  V(I16x8RelaxedQ15MulRS)        \
  V(I16x8RoundingAverageU)       \
  V(I16x8SConvertI32x4)          \
  V(I16x8SConvertI8x16High)      \
  V(I16x8SConvertI8x16Low)       \
  V(I16x8Shl)                    \
  V(I16x8ShrS)                   \
  V(I16x8ShrU)                   \
  V(I16x8Splat)                  \
  V(I16x8Sub)                    \
  V(I16x8SubSatS)                \
  V(I16x8SubSatU)                \
  V(I16x8UConvertI32x4)          \
  V(I16x8UConvertI8x16High)      \
  V(I16x8UConvertI8x16Low)       \
  V(I32x4Abs)                    \
  V(I32x4Add)                    \
  V(I32x4AllTrue)                \
  V(I32x4BitMask)                \
  V(I32x4DotI16x8S)              \
  V(I32x4DotI8x16I7x16AddS)      \
  V(I32x4Eq)                     \
  V(I32x4ExtAddPairwiseI16x8S)   \
  V(I32x4ExtAddPairwiseI16x8U)   \
  V(I32x4ExtMulHighI16x8S)       \
  V(I32x4ExtMulHighI16x8U)       \
  V(I32x4ExtMulLowI16x8S)        \
  V(I32x4ExtMulLowI16x8U)        \
  V(I32x4GeS)                    \
  V(I32x4GeU)                    \
  V(I32x4GtS)                    \
  V(I32x4GtU)                    \
  V(I32x4LeS)                    \
  V(I32x4LeU)                    \
  V(I32x4LtS)                    \
  V(I32x4LtU)                    \
  V(I32x4MaxS)                   \
  V(I32x4MaxU)                   \
  V(I32x4MinS)                   \
  V(I32x4MinU)                   \
  V(I32x4Mul)                    \
  V(I32x4Ne)                     \
  V(I32x4Neg)                    \
  V(I32x4RelaxedTruncF32x4S)     \
  V(I32x4RelaxedTruncF32x4U)     \
  V(I32x4RelaxedTruncF64x2SZero) \
  V(I32x4RelaxedTruncF64x2UZero) \
  V(I32x4SConvertF32x4)          \
  V(I32x4SConvertI16x8High)      \
  V(I32x4SConvertI16x8Low)       \
  V(I32x4Shl)                    \
  V(I32x4ShrS)                   \
  V(I32x4ShrU)                   \
  V(I32x4Splat)                  \
  V(I32x4Sub)                    \
  V(I32x4TruncSatF64x2SZero)     \
  V(I32x4TruncSatF64x2UZero)     \
  V(I32x4UConvertF32x4)          \
  V(I32x4UConvertI16x8High)      \
  V(I32x4UConvertI16x8Low)       \
  V(I64x2Abs)                    \
  V(I64x2Add)                    \
  V(I64x2AllTrue)                \
  V(I64x2BitMask)                \
  V(I64x2Eq)                     \
  V(I64x2ExtMulHighI32x4S)       \
  V(I64x2ExtMulHighI32x4U)       \
  V(I64x2ExtMulLowI32x4S)        \
  V(I64x2ExtMulLowI32x4U)        \
  V(I64x2GeS)                    \
  V(I64x2GtS)                    \
  V(I64x2Mul)                    \
  V(I64x2Ne)                     \
  V(I64x2Neg)                    \
  V(I64x2SConvertI32x4High)      \
  V(I64x2SConvertI32x4Low)       \
  V(I64x2Shl)                    \
  V(I64x2ShrS)                   \
  V(I64x2ShrU)                   \
  V(I64x2Sub)                    \
  V(I64x2UConvertI32x4High)      \
  V(I64x2UConvertI32x4Low)       \
  V(I8x16Abs)                    \
  V(I8x16Add)                    \
  V(I8x16AddSatS)                \
  V(I8x16AddSatU)                \
  V(I8x16AllTrue)                \
  V(I8x16BitMask)                \
  V(I8x16Eq)                     \
  V(I8x16GeS)                    \
  V(I8x16GeU)                    \
  V(I8x16GtS)                    \
  V(I8x16GtU)                    \
  V(I8x16LeS)                    \
  V(I8x16LeU)                    \
  V(I8x16LtS)                    \
  V(I8x16LtU)                    \
  V(I8x16MaxS)                   \
  V(I8x16MaxU)                   \
  V(I8x16MinS)                   \
  V(I8x16MinU)                   \
  V(I8x16Ne)                     \
  V(I8x16Neg)                    \
  V(I8x16Popcnt)                 \
  V(I8x16RoundingAverageU)       \
  V(I8x16SConvertI16x8)          \
  V(I8x16Shl)                    \
  V(I8x16ShrS)                   \
  V(I8x16ShrU)                   \
  V(I8x16Splat)                  \
  V(I8x16Sub)                    \
  V(I8x16SubSatS)                \
  V(I8x16SubSatU)                \
  V(I8x16Swizzle)                \
  V(I8x16UConvertI16x8)          \
  V(S128And)                     \
  V(S128AndNot)                  \
  V(S128Not)                     \
  V(S128Or)                      \
  V(S128Xor)                     \
  V(V128AnyTrue)

#define SIMD_PLAIN_VISITOR(Name)                        \
  void InstructionSelector::Visit##Name(OpIndex node) { \
    VisitSimd(this, node, wasm::kExpr##Name);           \
  }
SIMD_PLAIN_LIST(SIMD_PLAIN_VISITOR)
#undef SIMD_PLAIN_VISITOR
#undef SIMD_PLAIN_LIST

#define SIMD_MASK_LIST(V)   \
  V(S128Select)             \
  V(I8x16RelaxedLaneSelect) \
  V(I16x8RelaxedLaneSelect) \
  V(I32x4RelaxedLaneSelect) \
  V(I64x2RelaxedLaneSelect)

#define SIMD_MASK_VISITOR(Name)                          \
  void InstructionSelector::Visit##Name(OpIndex node) {  \
    VisitSimd(this, node, wasm::kExpr##Name, {1, 2, 0}); \
  }
SIMD_MASK_LIST(SIMD_MASK_VISITOR)
#undef SIMD_MASK_VISITOR
#undef SIMD_MASK_LIST

#define SIMD_EXTRACT_LANE_LIST(V) \
  V(F32x4ExtractLane)             \
  V(F64x2ExtractLane)             \
  V(I16x8ExtractLaneS)            \
  V(I16x8ExtractLaneU)            \
  V(I32x4ExtractLane)             \
  V(I8x16ExtractLaneS)            \
  V(I8x16ExtractLaneU)

#define SIMD_EXTRACT_LANE_VISITOR(Name)                               \
  void InstructionSelector::Visit##Name(OpIndex node) {               \
    VisitSimdLane(this, node, wasm::kExpr##Name,                      \
                  Cast<turboshaft::Simd128ExtractLaneOp>(node).lane); \
  }
SIMD_EXTRACT_LANE_LIST(SIMD_EXTRACT_LANE_VISITOR)
#undef SIMD_EXTRACT_LANE_VISITOR
#undef SIMD_EXTRACT_LANE_LIST

#define SIMD_REPLACE_LANE_LIST(V) \
  V(F32x4ReplaceLane)             \
  V(F64x2ReplaceLane)             \
  V(I16x8ReplaceLane)             \
  V(I32x4ReplaceLane)             \
  V(I8x16ReplaceLane)

#define SIMD_REPLACE_LANE_VISITOR(Name)                               \
  void InstructionSelector::Visit##Name(OpIndex node) {               \
    VisitSimdLane(this, node, wasm::kExpr##Name,                      \
                  Cast<turboshaft::Simd128ReplaceLaneOp>(node).lane); \
  }
SIMD_REPLACE_LANE_LIST(SIMD_REPLACE_LANE_VISITOR)
#undef SIMD_REPLACE_LANE_VISITOR
#undef SIMD_REPLACE_LANE_LIST

void InstructionSelector::VisitS128Const(OpIndex node) {
  WasmOperandGenerator g(this);
  uint32_t words[kSimd128Size / sizeof(uint32_t)];
  memcpy(words, Cast<turboshaft::Simd128ConstantOp>(node).value, kSimd128Size);
  InstructionOperand output = g.DefineAsRegister(node);
  InstructionOperand inputs[] = {
      g.UseImmediate(words[0]), g.UseImmediate(words[1]),
      g.UseImmediate(words[2]), g.UseImmediate(words[3])};
  Emit(kWasmS128Const, 1, &output, arraysize(inputs), inputs);
}

void InstructionSelector::VisitS128Zero(OpIndex node) {
  WasmOperandGenerator g(this);
  InstructionOperand output = g.DefineAsRegister(node);
  InstructionOperand inputs[] = {g.UseImmediate(0), g.UseImmediate(0),
                                 g.UseImmediate(0), g.UseImmediate(0)};
  Emit(kWasmS128Const, 1, &output, arraysize(inputs), inputs);
}

void InstructionSelector::VisitI8x16Shuffle(OpIndex node) {
  WasmOperandGenerator g(this);
  const turboshaft::Simd128ShuffleOp& shuffle =
      Cast<turboshaft::Simd128ShuffleOp>(node);
  DCHECK_EQ(shuffle.kind, turboshaft::Simd128ShuffleOp::Kind::kI8x16);
  uint32_t words[kSimd128Size / sizeof(uint32_t)];
  memcpy(words, shuffle.shuffle, kSimd128Size);
  InstructionOperand output = g.DefineAsRegister(node);
  InstructionOperand inputs[] = {
      g.UseRegister(shuffle.left()), g.UseRegister(shuffle.right()),
      g.UseImmediate(words[0]),      g.UseImmediate(words[1]),
      g.UseImmediate(words[2]),      g.UseImmediate(words[3])};
  Emit(kWasmI8x16Shuffle, 1, &output, arraysize(inputs), inputs);
}

void InstructionSelector::VisitLoadTransform(OpIndex node) {
  using Transform = turboshaft::Simd128LoadTransformOp::TransformKind;
  const turboshaft::Simd128LoadTransformOp& op =
      Cast<turboshaft::Simd128LoadTransformOp>(node);
  wasm::WasmOpcode opcode;
  switch (op.transform_kind) {
#define TRANSFORM_CASE(Kind)            \
  case Transform::k##Kind:              \
    opcode = wasm::kExprS128Load##Kind; \
    break;
    FOREACH_SIMD_128_LOAD_TRANSFORM_OPCODE(TRANSFORM_CASE)
#undef TRANSFORM_CASE
  }
  VisitSimdMemory(this, node, SimdOpcodeIndex(opcode), op.base(), op.index(),
                  op.offset, OptionalOpIndex::Nullopt(), std::nullopt);
}

void InstructionSelector::VisitLoadLane(OpIndex node) {
  const turboshaft::Simd128LaneMemoryOp& op =
      Cast<turboshaft::Simd128LaneMemoryOp>(node);
  VisitSimdMemory(this, node,
                  SimdOpcodeIndex(wasm::kExprS128Load8Lane) +
                      static_cast<uint32_t>(op.lane_kind),
                  op.base(), op.index(), op.offset, op.value(), op.lane);
}

void InstructionSelector::VisitStoreLane(OpIndex node) {
  const turboshaft::Simd128LaneMemoryOp& op =
      Cast<turboshaft::Simd128LaneMemoryOp>(node);
  VisitSimdMemory(this, node,
                  SimdOpcodeIndex(wasm::kExprS128Store8Lane) +
                      static_cast<uint32_t>(op.lane_kind),
                  op.base(), op.index(), op.offset, op.value(), op.lane);
}

#define SIMD_UNIMPLEMENTED_LIST(V) \
  V(F16x8Abs)                      \
  V(F16x8Add)                      \
  V(F16x8Ceil)                     \
  V(F16x8DemoteF32x4Zero)          \
  V(F16x8DemoteF64x2Zero)          \
  V(F16x8Div)                      \
  V(F16x8Eq)                       \
  V(F16x8ExtractLane)              \
  V(F16x8Floor)                    \
  V(F16x8Ge)                       \
  V(F16x8Gt)                       \
  V(F16x8Le)                       \
  V(F16x8Lt)                       \
  V(F16x8Max)                      \
  V(F16x8Min)                      \
  V(F16x8Mul)                      \
  V(F16x8Ne)                       \
  V(F16x8NearestInt)               \
  V(F16x8Neg)                      \
  V(F16x8Pmax)                     \
  V(F16x8Pmin)                     \
  V(F16x8Qfma)                     \
  V(F16x8Qfms)                     \
  V(F16x8ReplaceLane)              \
  V(F16x8SConvertI16x8)            \
  V(F16x8Splat)                    \
  V(F16x8Sqrt)                     \
  V(F16x8Sub)                      \
  V(F16x8Trunc)                    \
  V(F16x8UConvertI16x8)            \
  V(F32x4PromoteLowF16x8)          \
  V(I16x8SConvertF16x8)            \
  V(I16x8UConvertF16x8)

SIMD_UNIMPLEMENTED_LIST(UNIMPLEMENTED_VISITOR)
#undef SIMD_UNIMPLEMENTED_LIST
#endif
#undef UNIMPLEMENTED_VISITOR

void InstructionSelector::EmitMoveParamToFPR(OpIndex node, int index) {}

void InstructionSelector::EmitMoveFPRToParam(InstructionOperand* op,
                                             LinkageLocation location) {}

void InstructionSelector::EmitPrepareArguments(
    ZoneVector<PushParameter>* arguments, const CallDescriptor* call_descriptor,
    OpIndex node) {
  WasmOperandGenerator g(this);
#ifdef DEBUG
  if (call_descriptor->IsCFunctionCall()) {
    for (size_t index = 0; index < call_descriptor->ParameterCount(); ++index) {
      const MachineRepresentation rep =
          call_descriptor->GetParameterType(index).representation();
      DCHECK_IMPLIES(IsFloatingPoint(rep),
                     rep == MachineRepresentation::kFloat64);
    }
  }
#endif
  int claim_count = static_cast<int>(arguments->size());
  if (claim_count > 0) {
    Emit(kWasmClaim, g.NoOutput(), g.TempImmediate(claim_count));
  }
  for (int slot = claim_count - 1; slot >= 0; --slot) {
    PushParameter input = (*arguments)[slot];
    if (!input.node.valid()) continue;
    Emit(kWasmPoke, g.NoOutput(), g.UseRegisterOrImmediate(input.node),
         g.TempImmediate(slot));
  }
}

void InstructionSelector::EmitPrepareResults(
    ZoneVector<PushParameter>* results, const CallDescriptor* call_descriptor,
    OpIndex node) {
  WasmOperandGenerator g(this);
  for (PushParameter output : *results) {
    if (!output.location.IsCallerFrameSlot()) continue;
    if (!output.node.valid()) continue;
    DCHECK(!call_descriptor->IsCFunctionCall());
    if (output.location.GetType() == MachineType::Float32()) {
      MarkAsFloat32(output.node);
    } else if (output.location.GetType() == MachineType::Float64()) {
      MarkAsFloat64(output.node);
    } else if (output.location.GetType() == MachineType::Simd128()) {
      MarkAsSimd128(output.node);
    }
    int offset = call_descriptor->GetOffsetToReturns();
    int reverse_slot = -output.location.GetLocation() - offset;
    Emit(kWasmPeek, g.DefineAsRegister(output.node),
         g.UseImmediate(reverse_slot));
  }
}

bool InstructionSelector::IsTailCallAddressImmediate() { return true; }

void InstructionSelector::AddOutputToSelectContinuation(OperandGenerator* g,
                                                        int first_input_index,
                                                        OpIndex node) {
  continuation_outputs_.push_back(g->DefineAsRegister(node));
}

MachineOperatorBuilder::Flags
InstructionSelector::SupportedMachineOperatorFlags() {
  return MachineOperatorBuilder::kFloat32RoundDown |
         MachineOperatorBuilder::kFloat64RoundDown |
         MachineOperatorBuilder::kFloat32RoundUp |
         MachineOperatorBuilder::kFloat64RoundUp |
         MachineOperatorBuilder::kFloat32RoundTruncate |
         MachineOperatorBuilder::kFloat64RoundTruncate |
         MachineOperatorBuilder::kFloat32RoundTiesEven |
         MachineOperatorBuilder::kFloat64RoundTiesEven |
         MachineOperatorBuilder::kFloat64MinMax |
         MachineOperatorBuilder::kWord32Select |
         MachineOperatorBuilder::kFloat32Select |
         MachineOperatorBuilder::kFloat64Select |
         MachineOperatorBuilder::kWord32ShiftIsSafe |
         MachineOperatorBuilder::kSatConversionIsSafe |
         MachineOperatorBuilder::kWord32Ctz |
         MachineOperatorBuilder::kWord32Popcnt |
         MachineOperatorBuilder::kWord32Rol;
}

MachineOperatorBuilder::AlignmentRequirements
InstructionSelector::AlignmentRequirements() {
  return MachineOperatorBuilder::AlignmentRequirements::
      FullUnalignedAccessSupport();
}

}  // namespace compiler
}  // namespace internal
}  // namespace v8
