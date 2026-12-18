// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_WASM_BASELINE_WASM_LIFTOFF_ASSEMBLER_WASM_INL_H_
#define V8_WASM_BASELINE_WASM_LIFTOFF_ASSEMBLER_WASM_INL_H_

#include <algorithm>
#include <limits>

#include "src/codegen/assembler.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/codegen/wasm/float32-local-wasm.h"
#include "src/compiler/linkage.h"
#include "src/deoptimizer/frame-description.h"
#include "src/heap/memory-chunk.h"
#include "src/wasm/baseline/liftoff-assembler.h"
#include "src/wasm/baseline/liftoff-register.h"
#include "src/wasm/value-type.h"
#include "src/wasm/wasm-code-pointer-table.h"
#include "src/wasm/wasm-linkage.h"
#include "src/wasm/wasm-objects.h"
#include "src/wasm/wasm-opcodes.h"

namespace v8::internal::wasm {

namespace liftoff {

constexpr Register kScratchGp = w15;
constexpr Register kScratchI64 = w14;
static_assert(!kLiftoffAssemblerGpCacheRegs.has(kScratchGp));
static_assert(!kLiftoffAssemblerGpCacheRegs.has(kScratchI64));

constexpr uint32_t kFrameSlotAlignLog2 = 2;
constexpr uint32_t kHeapFieldAlignLog2 = 2;
constexpr uint32_t kGuestMemoryAlignLog2 = 0;

constexpr uint32_t SimdIndex(WasmOpcode opcode) {
  return opcode > 0xffff ? (opcode & 0xfff) : (opcode & 0xff);
}

inline void PushI64(LiftoffAssembler* assm, LiftoffRegister reg) {
  assm->PushRegisterLocal(reg.low_gp());
  assm->emit_op(WasmByte::kI64ExtendI32U);
  assm->PushRegisterLocal(reg.high_gp());
  assm->emit_op(WasmByte::kI64ExtendI32U);
  assm->I64Const(32);
  assm->emit_op(WasmByte::kI64Shl);
  assm->emit_op(WasmByte::kI64Or);
}

inline void PopI64(LiftoffAssembler* assm, LiftoffRegister reg) {
  assm->PopResultToRegister(kScratchI64, MacroAssembler::kI64Bank);
  assm->PushRegisterLocal(kScratchI64, MacroAssembler::kI64Bank);
  assm->emit_op(WasmByte::kI32WrapI64);
  assm->PopResultToRegister(reg.low_gp());
  assm->PushRegisterLocal(kScratchI64, MacroAssembler::kI64Bank);
  assm->I64Const(32);
  assm->emit_op(WasmByte::kI64ShrU);
  assm->emit_op(WasmByte::kI32WrapI64);
  assm->PopResultToRegister(reg.high_gp());
}

inline void PushF32(LiftoffAssembler* assm, DoubleRegister reg) {
  assm->PushDoubleRegisterLocal(reg);
  EmitFloat32FromLocal(assm);
}

inline void PopF32(LiftoffAssembler* assm, DoubleRegister reg) {
  EmitFloat32ToLocal(assm);
  assm->PopResultToDoubleRegister(reg);
}

inline void PushF32Bits(LiftoffAssembler* assm, DoubleRegister reg) {
  assm->PushDoubleRegisterLocal(reg);
  assm->emit_op(WasmByte::kI64ReinterpretF64);
}

inline void PushValue(LiftoffAssembler* assm, LiftoffRegister reg,
                      ValueKind kind) {
  switch (kind) {
    case kI32:
    case kRef:
    case kRefNull:
      assm->PushRegisterLocal(reg.gp());
      return;
    case kI64:
      PushI64(assm, reg);
      return;
    case kF32:
      PushF32(assm, reg.fp());
      return;
    case kF64:
      assm->PushDoubleRegisterLocal(reg.fp());
      return;
    case kS128:
      assm->PushSimd128RegisterLocal(reg.fp());
      return;
    default:
      UNREACHABLE();
  }
}

inline void PopValue(LiftoffAssembler* assm, LiftoffRegister reg,
                     ValueKind kind) {
  switch (kind) {
    case kI32:
    case kRef:
    case kRefNull:
      assm->PopResultToRegister(reg.gp());
      return;
    case kI64:
      PopI64(assm, reg);
      return;
    case kF32:
      PopF32(assm, reg.fp());
      return;
    case kF64:
      assm->PopResultToDoubleRegister(reg.fp());
      return;
    case kS128:
      assm->PopResultToSimd128Register(reg.fp());
      return;
    default:
      UNREACHABLE();
  }
}

inline void PushPointerOffset(LiftoffAssembler* assm, intptr_t offset) {
  assm->PointerConst(static_cast<Address>(offset));
}

inline uint32_t PushBaseAndOffset(LiftoffAssembler* assm, Register base,
                                  int32_t offset) {
  assm->PushRegisterLocal(base);
  if (offset >= 0) return static_cast<uint32_t>(offset);
  PushPointerOffset(assm, offset);
  assm->emit_op(kWasmPointerOps.add);
  return 0;
}

inline uint32_t PushMemoryAddress(LiftoffAssembler* assm, Register base,
                                  Register offset_reg, uintptr_t offset_imm,
                                  int offset_shift = 0) {
  assm->PushRegisterLocal(base);
  if (offset_reg != no_reg) {
    assm->PushRegisterLocal(offset_reg);
    assm->PointerFromI32();
    if (offset_shift != 0) {
      PushPointerOffset(assm, offset_shift);
      assm->emit_op(kWasmPointerOps.shl);
    }
    assm->emit_op(kWasmPointerOps.add);
  }
  if (offset_imm <= static_cast<uintptr_t>(kMaxInt)) {
    return static_cast<uint32_t>(offset_imm);
  }
  assm->PointerConst(static_cast<Address>(offset_imm));
  assm->emit_op(kWasmPointerOps.add);
  return 0;
}

inline void StoreToMemory(LiftoffAssembler* assm, Register base, int32_t offset,
                          LiftoffRegister src, ValueKind kind,
                          uint32_t align_log2) {
  const uint32_t memarg = PushBaseAndOffset(assm, base, offset);
  switch (kind) {
    case kI16:
      assm->PushRegisterLocal(src.gp());
      assm->MemOp(WasmByte::kI32Store16, std::min<uint32_t>(align_log2, 1),
                  memarg);
      return;
    case kI32:
    case kRef:
    case kRefNull:
      assm->PushRegisterLocal(src.gp());
      assm->MemOp(WasmByte::kI32Store, align_log2, memarg);
      return;
    case kI64:
      PushI64(assm, src);
      assm->MemOp(WasmByte::kI64Store, align_log2, memarg);
      return;
    case kF32:
      PushF32Bits(assm, src.fp());
      assm->MemOp(WasmByte::kI64Store32, align_log2, memarg);
      return;
    case kF64:
      assm->PushDoubleRegisterLocal(src.fp());
      assm->MemOp(WasmByte::kF64Store, align_log2, memarg);
      return;
    case kS128:
      assm->PushSimd128RegisterLocal(src.fp());
      assm->SimdMemOp(SimdIndex(kExprS128StoreMem), align_log2, memarg);
      return;
    default:
      UNREACHABLE();
  }
}

inline void LoadFromMemory(LiftoffAssembler* assm, LiftoffRegister dst,
                           Register base, int32_t offset, ValueKind kind,
                           uint32_t align_log2) {
  const uint32_t memarg = PushBaseAndOffset(assm, base, offset);
  switch (kind) {
    case kI16:
      assm->MemOp(WasmByte::kI32Load16U, std::min<uint32_t>(align_log2, 1),
                  memarg);
      assm->PopResultToRegister(dst.gp());
      return;
    case kI32:
    case kRef:
    case kRefNull:
      assm->MemOp(WasmByte::kI32Load, align_log2, memarg);
      assm->PopResultToRegister(dst.gp());
      return;
    case kI64:
      assm->MemOp(WasmByte::kI64Load, align_log2, memarg);
      PopI64(assm, dst);
      return;
    case kF32:
      assm->MemOp(WasmByte::kI64Load32U, align_log2, memarg);
      assm->emit_op(WasmByte::kF64ReinterpretI64);
      assm->PopResultToDoubleRegister(dst.fp());
      return;
    case kF64:
      assm->MemOp(WasmByte::kF64Load, align_log2, memarg);
      assm->PopResultToDoubleRegister(dst.fp());
      return;
    case kS128:
      assm->SimdMemOp(SimdIndex(kExprS128LoadMem), align_log2, memarg);
      assm->PopResultToSimd128Register(dst.fp());
      return;
    default:
      UNREACHABLE();
  }
}

inline void StoreFrameSlot(LiftoffAssembler* assm, int offset,
                           LiftoffRegister src, ValueKind kind) {
  StoreToMemory(assm, kFramePointerRegister, -offset, src, kind,
                kFrameSlotAlignLog2);
}

inline void LoadFrameSlot(LiftoffAssembler* assm, LiftoffRegister dst,
                          int offset, ValueKind kind) {
  LoadFromMemory(assm, dst, kFramePointerRegister, -offset, kind,
                 kFrameSlotAlignLog2);
}

inline void CopyWord(LiftoffAssembler* assm, Register dst_base,
                     int32_t dst_offset, Register src_base,
                     int32_t src_offset) {
  const uint32_t dst_memarg = PushBaseAndOffset(assm, dst_base, dst_offset);
  const uint32_t src_memarg = PushBaseAndOffset(assm, src_base, src_offset);
  assm->PointerLoad(src_memarg);
  assm->PointerStore(dst_memarg);
}

inline WasmByte I32CompareOp(Condition cond) {
  switch (cond) {
    case kEqual:
      return WasmByte::kI32Eq;
    case kNotEqual:
      return WasmByte::kI32Ne;
    case kLessThan:
      return WasmByte::kI32LtS;
    case kLessThanEqual:
      return WasmByte::kI32LeS;
    case kGreaterThan:
      return WasmByte::kI32GtS;
    case kGreaterThanEqual:
      return WasmByte::kI32GeS;
    case kUnsignedLessThan:
      return WasmByte::kI32LtU;
    case kUnsignedLessThanEqual:
      return WasmByte::kI32LeU;
    case kUnsignedGreaterThan:
      return WasmByte::kI32GtU;
    case kUnsignedGreaterThanEqual:
      return WasmByte::kI32GeU;
    case kOverflow:
    case kNoOverflow:
      UNREACHABLE();
  }
  UNREACHABLE();
}

inline WasmByte I64CompareOp(Condition cond) {
  switch (cond) {
    case kEqual:
      return WasmByte::kI64Eq;
    case kNotEqual:
      return WasmByte::kI64Ne;
    case kLessThan:
      return WasmByte::kI64LtS;
    case kLessThanEqual:
      return WasmByte::kI64LeS;
    case kGreaterThan:
      return WasmByte::kI64GtS;
    case kGreaterThanEqual:
      return WasmByte::kI64GeS;
    case kUnsignedLessThan:
      return WasmByte::kI64LtU;
    case kUnsignedLessThanEqual:
      return WasmByte::kI64LeU;
    case kUnsignedGreaterThan:
      return WasmByte::kI64GtU;
    case kUnsignedGreaterThanEqual:
      return WasmByte::kI64GeU;
    case kOverflow:
    case kNoOverflow:
      UNREACHABLE();
  }
  UNREACHABLE();
}

inline WasmByte FloatCompareOp(Condition cond, bool is_f32) {
  switch (cond) {
    case kEqual:
      return is_f32 ? WasmByte::kF32Eq : WasmByte::kF64Eq;
    case kNotEqual:
      return is_f32 ? WasmByte::kF32Ne : WasmByte::kF64Ne;
    case kLessThan:
    case kUnsignedLessThan:
      return is_f32 ? WasmByte::kF32Lt : WasmByte::kF64Lt;
    case kLessThanEqual:
    case kUnsignedLessThanEqual:
      return is_f32 ? WasmByte::kF32Le : WasmByte::kF64Le;
    case kGreaterThan:
    case kUnsignedGreaterThan:
      return is_f32 ? WasmByte::kF32Gt : WasmByte::kF64Gt;
    case kGreaterThanEqual:
    case kUnsignedGreaterThanEqual:
      return is_f32 ? WasmByte::kF32Ge : WasmByte::kF64Ge;
    case kOverflow:
    case kNoOverflow:
      UNREACHABLE();
  }
  UNREACHABLE();
}

inline void EmitI32Binop(LiftoffAssembler* assm, WasmByte op, Register dst,
                         Register lhs, Register rhs) {
  assm->PushRegisterLocal(lhs);
  assm->PushRegisterLocal(rhs);
  assm->emit_op(op);
  assm->PopResultToRegister(dst);
}

inline void EmitI32BinopImm(LiftoffAssembler* assm, WasmByte op, Register dst,
                            Register lhs, int32_t imm) {
  assm->PushRegisterLocal(lhs);
  assm->I32Const(imm);
  assm->emit_op(op);
  assm->PopResultToRegister(dst);
}

inline void EmitI32Unop(LiftoffAssembler* assm, WasmByte op, Register dst,
                        Register src) {
  assm->PushRegisterLocal(src);
  assm->emit_op(op);
  assm->PopResultToRegister(dst);
}

inline void EmitI64Binop(LiftoffAssembler* assm, WasmByte op,
                         LiftoffRegister dst, LiftoffRegister lhs,
                         LiftoffRegister rhs) {
  PushI64(assm, lhs);
  PushI64(assm, rhs);
  assm->emit_op(op);
  PopI64(assm, dst);
}

inline void EmitI64BinopImm(LiftoffAssembler* assm, WasmByte op,
                            LiftoffRegister dst, LiftoffRegister lhs,
                            int64_t imm) {
  PushI64(assm, lhs);
  assm->I64Const(imm);
  assm->emit_op(op);
  PopI64(assm, dst);
}

inline void EmitI64Shift(LiftoffAssembler* assm, WasmByte op,
                         LiftoffRegister dst, LiftoffRegister src,
                         Register amount) {
  PushI64(assm, src);
  assm->PushRegisterLocal(amount);
  assm->emit_op(WasmByte::kI64ExtendI32U);
  assm->emit_op(op);
  PopI64(assm, dst);
}

inline void EmitF32Binop(LiftoffAssembler* assm, WasmByte op,
                         DoubleRegister dst, DoubleRegister lhs,
                         DoubleRegister rhs) {
  PushF32(assm, lhs);
  PushF32(assm, rhs);
  assm->emit_op(op);
  PopF32(assm, dst);
}

inline void EmitF32Unop(LiftoffAssembler* assm, WasmByte op, DoubleRegister dst,
                        DoubleRegister src) {
  PushF32(assm, src);
  assm->emit_op(op);
  PopF32(assm, dst);
}

inline void EmitF64Binop(LiftoffAssembler* assm, WasmByte op,
                         DoubleRegister dst, DoubleRegister lhs,
                         DoubleRegister rhs) {
  assm->PushDoubleRegisterLocal(lhs);
  assm->PushDoubleRegisterLocal(rhs);
  assm->emit_op(op);
  assm->PopResultToDoubleRegister(dst);
}

inline void EmitF64Unop(LiftoffAssembler* assm, WasmByte op, DoubleRegister dst,
                        DoubleRegister src) {
  assm->PushDoubleRegisterLocal(src);
  assm->emit_op(op);
  assm->PopResultToDoubleRegister(dst);
}

inline void BranchIfZero(LiftoffAssembler* assm, Label* label) {
  assm->emit_op(WasmByte::kI32Eqz);
  assm->BranchIfUnlikely(label);
}

inline void BranchIfI64Zero(LiftoffAssembler* assm, LiftoffRegister value,
                            Label* label) {
  assm->PushRegisterLocal(value.low_gp());
  assm->PushRegisterLocal(value.high_gp());
  assm->emit_op(WasmByte::kI32Or);
  BranchIfZero(assm, label);
}

inline void EmitSimdUnop(LiftoffAssembler* assm, WasmOpcode opcode,
                         LiftoffRegister dst, LiftoffRegister src) {
  assm->PushSimd128RegisterLocal(src.fp());
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToSimd128Register(dst.fp());
}

inline void EmitSimdBinop(LiftoffAssembler* assm, WasmOpcode opcode,
                          LiftoffRegister dst, LiftoffRegister lhs,
                          LiftoffRegister rhs) {
  assm->PushSimd128RegisterLocal(lhs.fp());
  assm->PushSimd128RegisterLocal(rhs.fp());
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToSimd128Register(dst.fp());
}

inline void EmitSimdTernop(LiftoffAssembler* assm, WasmOpcode opcode,
                           LiftoffRegister dst, LiftoffRegister a,
                           LiftoffRegister b, LiftoffRegister c) {
  assm->PushSimd128RegisterLocal(a.fp());
  assm->PushSimd128RegisterLocal(b.fp());
  assm->PushSimd128RegisterLocal(c.fp());
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToSimd128Register(dst.fp());
}

inline void EmitSimdShift(LiftoffAssembler* assm, WasmOpcode opcode,
                          LiftoffRegister dst, LiftoffRegister lhs,
                          LiftoffRegister amount) {
  assm->PushSimd128RegisterLocal(lhs.fp());
  assm->PushRegisterLocal(amount.gp());
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToSimd128Register(dst.fp());
}

inline void EmitSimdShiftImm(LiftoffAssembler* assm, WasmOpcode opcode,
                             LiftoffRegister dst, LiftoffRegister lhs,
                             int32_t amount) {
  assm->PushSimd128RegisterLocal(lhs.fp());
  assm->I32Const(amount);
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToSimd128Register(dst.fp());
}

inline void EmitSimdToI32(LiftoffAssembler* assm, WasmOpcode opcode,
                          LiftoffRegister dst, LiftoffRegister src) {
  assm->PushSimd128RegisterLocal(src.fp());
  assm->SimdOp(SimdIndex(opcode));
  assm->PopResultToRegister(dst.gp());
}

inline void EmitStubCall(LiftoffAssembler* assm, Builtin builtin) {
  assm->PointerConstRelocated(static_cast<Address>(builtin),
                              RelocInfo::WASM_STUB_CALL);
  assm->PointerLoad(0);
  assm->PointerToI32();
}

inline void CallStubPreservingRegisters(
    LiftoffAssembler* assm, Builtin builtin,
    std::initializer_list<std::pair<Register, Register>> arguments) {
  const int return_address = assm->PublishReturnAddress();
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    if (code == V8_WASM_STACK_POINTER_PARAMETER) {
      assm->PointerConst(kNullAddress);
      continue;
    }
    const Register parameter_register = Register::from_code(code);
    Register source = parameter_register;
    for (const auto& [parameter, value] : arguments) {
      if (parameter == parameter_register) {
        source = value;
        break;
      }
    }
    assm->PushRegisterLocal(source);
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    assm->PushDoubleRegisterLocal(DoubleRegister::from_code(code));
  }
  EmitStubCall(assm, builtin);
  assm->CallUniformIndirect(return_address);
  assm->emit_op(WasmByte::kDrop);
  assm->BindReturnAddress(return_address);
}

struct ReturnRegisterMask {
  bool gp0 = true;
  bool gp1 = true;
  bool fp0 = true;
  bool fp1 = true;

  static ReturnRegisterMask FromDescriptor(
      const compiler::CallDescriptor* descriptor) {
    if (descriptor == nullptr) return {};
    ReturnRegisterMask mask{false, false, false, false};
    for (size_t i = 0; i < descriptor->ReturnCount(); ++i) {
      LinkageLocation loc = descriptor->GetReturnLocation(i);
      if (!loc.IsRegister()) continue;
      if (IsFloatingPoint(loc.GetType().representation())) {
        DoubleRegister reg = DoubleRegister::from_code(loc.AsRegister());
        if (reg == kFpReturnRegisters[0]) {
          mask.fp0 = true;
        } else if (reg == kFpReturnRegisters[1]) {
          mask.fp1 = true;
        }
      } else {
        Register reg = Register::from_code(loc.AsRegister());
        if (reg == kReturnRegister0) {
          mask.gp0 = true;
        } else if (reg == kReturnRegister1) {
          mask.gp1 = true;
        }
      }
    }
    return mask;
  }
  static ReturnRegisterMask FromInterfaceDescriptor(Builtin builtin) {
    if (!Builtins::IsBuiltinId(builtin) || Builtins::HasJSLinkage(builtin) ||
        Builtins::KindOf(builtin) == Builtins::CPP) {
      return {};
    }
    const CallInterfaceDescriptor descriptor =
        Builtins::CallInterfaceDescriptorFor(builtin);
    ReturnRegisterMask mask{false, false, false, false};
    for (int i = 0; i < descriptor.GetReturnCount(); ++i) {
      MachineRepresentation rep = descriptor.GetReturnType(i).representation();
      if (IsFloatingPoint(rep)) {
        DoubleRegister reg = descriptor.GetDoubleRegisterReturn(i);
        if (reg == kFpReturnRegisters[0]) {
          mask.fp0 = true;
        } else if (reg == kFpReturnRegisters[1]) {
          mask.fp1 = true;
        } else {
          return {};
        }
      } else {
        Register reg = descriptor.GetRegisterReturn(i);
        if (reg == kReturnRegister0) {
          mask.gp0 = true;
        } else if (reg == kReturnRegister1) {
          mask.gp1 = true;
        } else {
          return {};
        }
        if (rep == MachineRepresentation::kWord64) {
          mask.gp0 = true;
          mask.gp1 = true;
        }
      }
    }
    return mask;
  }
};

inline void MaterializeCallResultsWithMask(LiftoffAssembler* assm,
                                           ReturnRegisterMask mask) {
  if (mask.gp0) {
    assm->PopResultToRegister(kReturnRegister0);
  } else {
    assm->emit_op(WasmByte::kDrop);
  }
  if (mask.gp1) {
    assm->GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
    assm->PopResultToRegister(kReturnRegister1);
  }
  if (mask.fp0) {
    assm->GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
    assm->PopResultToDoubleRegister(kFpReturnRegisters[0]);
  }
  if (mask.fp1) {
    assm->GlobalGet(wasm_builtin_abi::kFPReturn1GlobalIndex);
    assm->PopResultToDoubleRegister(kFpReturnRegisters[1]);
  }
}

inline void MaterializeCallResults(
    LiftoffAssembler* assm,
    const compiler::CallDescriptor* descriptor = nullptr) {
  MaterializeCallResultsWithMask(
      assm, ReturnRegisterMask::FromDescriptor(descriptor));
}

inline void CallWriteBarrierStub(LiftoffAssembler* assm, Builtin builtin,
                                 Register object, Register slot) {
  DCHECK(MacroAssembler::IsWriteBarrierBuiltin(builtin));
  assm->GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  const int return_address = assm->PublishReturnAddress();
  assm->PushWriteBarrierArgs(object, slot);
  EmitStubCall(assm, builtin);
  assm->Assembler::CallIndirect(wasm_builtin_abi::kWriteBarrierTypeIndex,
                     wasm_builtin_abi::kFunctionTableIndex);
  assm->BindReturnAddress(return_address);
  assm->GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
}

inline void CallCodeOnStack(
    LiftoffAssembler* assm, int return_address,
    const compiler::CallDescriptor* descriptor = nullptr) {
  assm->PopResultToRegister(kScratchGp);
  assm->CallEntryFast(kScratchGp);
  MaterializeCallResults(assm, descriptor);
  assm->BindReturnAddress(return_address);
}

inline void TailCallCodeOnStack(LiftoffAssembler* assm) {
  assm->PopResultToRegister(kScratchGp);
  assm->TailCallEntryFast(kScratchGp);
}

inline void CallBuiltinOnStack(LiftoffAssembler* assm, Builtin builtin,
                               int return_address) {
  DCHECK(!MacroAssembler::IsWriteBarrierBuiltin(builtin));
  EmitStubCall(assm, builtin);
  assm->PopResultToRegister(kScratchGp);
  assm->PushBuiltinArgs(builtin);
  assm->PushRegisterLocal(kScratchGp);
  assm->Assembler::CallIndirect(MacroAssembler::BuiltinTypeIndex(builtin),
                     wasm_builtin_abi::kFunctionTableIndex);
  MaterializeCallResultsWithMask(
      assm, ReturnRegisterMask::FromInterfaceDescriptor(builtin));
  assm->BindReturnAddress(return_address);
}

inline void PushCodePointerTableEntry(LiftoffAssembler* assm,
                                      Register code_pointer) {
  static_assert(!V8_ENABLE_SANDBOX_BOOL);
  static_assert(sizeof(WasmCodePointerTableEntry) == kSystemPointerSize);
  assm->LoadAddress(kScratchGp, ExternalReference::wasm_code_pointer_table());
  assm->PushRegisterLocal(kScratchGp);
  assm->PushRegisterLocal(code_pointer);
  assm->PointerFromI32();
  PushPointerOffset(assm, kSystemPointerSizeLog2);
  assm->emit_op(kWasmPointerOps.shl);
  assm->emit_op(kWasmPointerOps.add);
  assm->PointerLoad(0);
}

inline uint32_t CCallTypeIndex(int num_args, ValueKind return_kind) {
  DCHECK_LE(num_args, static_cast<int>(wasm_builtin_abi::kMaxCCallArity));
  switch (return_kind) {
    case kVoid:
      return wasm_builtin_abi::I32VoidCallTypeIndex(num_args);
    case kI32:
      return wasm_builtin_abi::I32CallTypeIndex(num_args);
    default:
      UNREACHABLE();
  }
}

inline void PrepareCCall(LiftoffAssembler* assm, SetIsolateDataSlots set_slots,
                         int* fast_c_call_pc) {
  if (set_slots == SetIsolateDataSlots::kYes) {
    assm->PushRegisterLocal(kRootRegister);
    *fast_c_call_pc = assm->PushCodeAddress(0);
    assm->PointerStore(
        static_cast<uint32_t>(IsolateData::fast_c_call_caller_pc_offset()));
    assm->StoreWord(kRootRegister, IsolateData::fast_c_call_caller_fp_offset(),
                    kFramePointerRegister);
  }
  assm->PushRegisterLocal(kStackPointerRegister);
  assm->TeeRegisterLocal(kScratchI64);
  PushPointerOffset(assm, -base::OS::ActivationFrameAlignment());
  assm->emit_op(kWasmPointerOps.bit_and);
  assm->PopResultToRegister(kStackPointerRegister);
}

inline void FinishCCall(LiftoffAssembler* assm, SetIsolateDataSlots set_slots,
                        int fast_c_call_pc) {
  if (set_slots == SetIsolateDataSlots::kNo) {
    assm->MacroAssembler::Move(kStackPointerRegister, kScratchI64);
    return;
  }
  assm->PatchCodeAddress(fast_c_call_pc, assm->pc_offset());
  assm->MacroAssembler::Move(kStackPointerRegister, kScratchI64);
  assm->PushRegisterLocal(kRootRegister);
  assm->PointerConst(kNullAddress);
  assm->PointerStore(
      static_cast<uint32_t>(IsolateData::fast_c_call_caller_fp_offset()));
}

inline void CallCFunctionOnStack(
    LiftoffAssembler* assm, ExternalReference function, uint32_t type_index,
    SetIsolateDataSlots set_slots = SetIsolateDataSlots::kYes) {
  assm->LoadAddress(kScratchGp, function);
  int fast_c_call_pc = -1;
  PrepareCCall(assm, set_slots, &fast_c_call_pc);
  assm->PushRegisterLocal(kScratchGp);
  assm->CallCFunction(type_index);
  FinishCCall(assm, set_slots, fast_c_call_pc);
}

inline void CallVerifySkippedWriteBarrier(LiftoffAssembler* assm,
                                          Register object, Register value) {
  assm->PushRegisterLocal(object);
  assm->PushRegisterLocal(value);
  CallCFunctionOnStack(assm, ExternalReference::verify_skipped_write_barrier(),
                       wasm_builtin_abi::I32VoidCallTypeIndex(2),
                       SetIsolateDataSlots::kNo);
}

}  // namespace liftoff

void LiftoffAssembler::CodeEntry() {
  EmitWasmCodePrologue();
  ReadResumeSegmentToState();
  PushStateLocal();
  emit_op(WasmByte::kI32Eqz);
  If();
}

int LiftoffAssembler::PrepareStackFrame() {
  Else();
  ChargeHostFrame();
  if (v8_flags.wasm_deopt) {
    PushRegisterLocal(liftoff::kScratchGp);
    If();
    for (int code = 0; code < kNumDoubleRegs; ++code) {
      const DoubleRegister reg = DoubleRegister::from_code(code);
      if (!kLiftoffAssemblerFpCacheRegs.has(reg)) continue;
      LoadSimd128(reg, liftoff::kScratchGp,
                  FrameDescription::simd128_registers_offset() +
                      code * kSimd128Size);
    }
    End();
  }
  End();
  SaveHostStackUsed();
  BeginWasmCodeDispatch();
  return ReserveStackFrame();
}

void LiftoffAssembler::CallFrameSetupStub(int declared_function_index) {
  static_assert(std::find(std::begin(wasm::kGpParamRegisters),
                          std::end(wasm::kGpParamRegisters),
                          kLiftoffFrameSetupFunctionReg) ==
                std::end(wasm::kGpParamRegisters));
  static_assert(WasmLiftoffSetupFrameConstants::kNumberOfSavedGpParamRegs + 1 ==
                arraysize(wasm::kGpParamRegisters));
  static_assert(wasm::kGpParamRegisters[0] == kWasmImplicitArgRegister);

  EnterFrame(StackFrame::WASM_LIFTOFF_SETUP);
  const int calling_pc = PushCodeAddress(0);
  PopResultToRegister(liftoff::kScratchGp);
  PushWord(liftoff::kScratchGp);
  for (Register reg : wasm::kGpParamRegisters) PushWord(reg);

  MacroAssembler::Move(kLiftoffFrameSetupFunctionReg,
                       static_cast<int32_t>(declared_function_index));
  const int return_address = PublishReturnAddress();
  PushUniformBuiltinArgs();
  liftoff::EmitStubCall(this, Builtin::kWasmLiftoffFrameSetup);
  CallUniformIndirect(return_address);
  PopResultToRegister(liftoff::kScratchGp);
  BindReturnAddress(return_address);
  PatchCodeAddress(calling_pc, pc_offset());

  LoadFullPointer(kWasmImplicitArgRegister, kFramePointerRegister,
                  WasmLiftoffSetupFrameConstants::kInstanceSpillOffset);
  for (int i = 0; i < WasmLiftoffSetupFrameConstants::kNumberOfSavedGpParamRegs;
       ++i) {
    LoadFullPointer(wasm::kGpParamRegisters[i + 1], kFramePointerRegister,
                    WasmLiftoffSetupFrameConstants::kParameterSpillsOffset[i]);
  }
  const uint32_t marker_memarg = liftoff::PushBaseAndOffset(
      this, kFramePointerRegister, TypedFrameConstants::kFrameTypeOffset);
  liftoff::PushPointerOffset(this, StackFrame::TypeToMarker(StackFrame::WASM));
  PointerStore(marker_memarg);
  Spill(WasmLiftoffFrameConstants::kInstanceDataOffset,
        LiftoffRegister(kWasmImplicitArgRegister), kRef);
  RecordUsedSpillOffset(WasmLiftoffFrameConstants::kFeedbackVectorOffset);
  const uint32_t feedback_memarg = liftoff::PushBaseAndOffset(
      this, kFramePointerRegister,
      -WasmLiftoffFrameConstants::kFeedbackVectorOffset);
  PushRegisterLocal(liftoff::kScratchGp);
  MemOp(WasmByte::kI32Store, liftoff::kFrameSlotAlignLog2, feedback_memarg);
  SubImm(kStackPointerRegister, kFramePointerRegister,
         WasmLiftoffFrameConstants::kFeedbackVectorOffset);
}

void LiftoffAssembler::PrepareTailCall(int num_callee_stack_params,
                                       int stack_param_delta) {
  ReleaseHostFrame();
  PublishCallerPCFromFrame();
  LoadFullPointer(liftoff::kScratchGp, kFramePointerRegister,
                  CommonFrameConstants::kCallerFPOffset);
  PushRegisterLocal(kStackPointerRegister);
  PopResultToRegister(liftoff::kScratchI64);
  const int slot_count = num_callee_stack_params;
  for (int i = slot_count - 1; i >= 0; --i) {
    liftoff::CopyWord(this, kFramePointerRegister,
                      (i - stack_param_delta) * kSystemPointerSize +
                          CommonFrameConstants::kFixedFrameSizeAboveFp,
                      liftoff::kScratchI64, i * kSystemPointerSize);
  }
  AddImm(kStackPointerRegister, kFramePointerRegister,
         CommonFrameConstants::kFixedFrameSizeAboveFp -
             stack_param_delta * kSystemPointerSize);
  MacroAssembler::Move(kFramePointerRegister, liftoff::kScratchGp);
}

void LiftoffAssembler::AlignFrameSize() {}

void LiftoffAssembler::PatchPrepareStackFrame(
    int offset, SafepointTableBuilder* safepoint_table_builder,
    bool feedback_vector_slot, size_t stack_param_slots) {
  int frame_size = GetTotalFrameSize() - 2 * kSystemPointerSize;
  if (feedback_vector_slot) frame_size -= kSystemPointerSize;
  DCHECK_EQ(0, frame_size % kSystemPointerSize);

  const int max_stack_space =
      frame_size + max_pushed_argument_slots_ * kSystemPointerSize;
  const bool needs_check = max_stack_space >= 3 * KB;
  PatchStackFrame(offset, frame_size, needs_check);

  bind(stack_frame_check_label());
  if (!needs_check) {
    Trap();
    return;
  }

  RecordComment("OOL: stack check for large frame");
  Label continuation;
  if (max_stack_space < v8_flags.stack_size * 1024) {
    LoadSystemPointer(liftoff::kScratchGp, kRootRegister,
                      IsolateData::real_jslimit_offset());
    MacroAssembler::Move(liftoff::kScratchI64, kStackPointerRegister);
    PushRegisterLocal(liftoff::kScratchI64);
    PushRegisterLocal(liftoff::kScratchGp);
    emit_op(kSystemPointerSize == kInt64Size ? WasmByte::kI64GtU
                                             : WasmByte::kI32GtU);
    PushRegisterLocal(liftoff::kScratchI64);
    PushRegisterLocal(liftoff::kScratchGp);
    emit_op(kWasmPointerOps.sub);
    liftoff::PushPointerOffset(this, max_stack_space);
    emit_op(kWasmPointerOps.greater_equal_unsigned);
    emit_op(WasmByte::kI32And);
    PushHostStackAvailable();
    emit_op(WasmByte::kI32And);
    BranchIf(&continuation);
  }

  if (v8_flags.wasm_growable_stacks) {
    LiftoffRegList regs_to_save;
    regs_to_save.set(WasmHandleStackOverflowDescriptor::GapRegister());
    regs_to_save.set(WasmHandleStackOverflowDescriptor::FrameBaseRegister());
    for (auto reg : kGpParamRegisters) regs_to_save.set(reg);
    for (auto reg : kFpParamRegisters) regs_to_save.set(reg);
    PushRegisters(regs_to_save);
    MacroAssembler::Move(WasmHandleStackOverflowDescriptor::GapRegister(),
                         max_stack_space);
    AddImm(WasmHandleStackOverflowDescriptor::FrameBaseRegister(),
           kFramePointerRegister,
           static_cast<int32_t>(stack_param_slots * kSystemPointerSize +
                                CommonFrameConstants::kFixedFrameSizeAboveFp));
    CallBuiltin(Builtin::kWasmHandleStackOverflow);
    safepoint_table_builder->DefineSafepoint(this);
    PopRegisters(regs_to_save);
  } else {
    CallBuiltin(Builtin::kWasmStackOverflow);
    safepoint_table_builder->DefineSafepoint(this);
    AssertUnreachable(AbortReason::kUnexpectedReturnFromWasmTrap);
  }

  bind(&continuation);
  SubImm(kStackPointerRegister, kStackPointerRegister, frame_size);
  jmp(stack_frame_done_label());
}

void LiftoffAssembler::FinishCode() {
  EndWasmCodeDispatch();
  if (!has_call_site_handlers()) {
    Throw(wasm_builtin_abi::kExceptionTagIndex);
  } else {
    PushCallSiteHandler();
    emit_op(WasmByte::kI32Eqz);
    If();
    Throw(wasm_builtin_abi::kExceptionTagIndex);
    End();

    SubImm(kStackPointerRegister, kFramePointerRegister, GetTotalFrameSize());
    RestoreHostStackUsed();
    LoadAddress(liftoff::kScratchGp, ExternalReference::isolate_address());
    PushRegisterLocal(liftoff::kScratchGp);
    liftoff::CallCFunctionOnStack(
        this, ExternalReference::wasm_exception_is_catchable(),
        wasm_builtin_abi::I32CallTypeIndex(1));
    emit_op(WasmByte::kI32Eqz);
    If();
    Throw(wasm_builtin_abi::kExceptionTagIndex);
    End();

    const int32_t exception_offset =
        IsolateData::GetOffset(IsolateFieldId::kException);
    LoadFullPointer(kReturnRegister0, kRootRegister, exception_offset);
    LoadFullPointer(liftoff::kScratchGp, kRootRegister,
                    IsolateData::root_slot_offset(RootIndex::kTheHoleValue));
    StoreRootRelative(exception_offset, liftoff::kScratchGp);
    ReenterWasmCodeDispatch();
  }
  FinishWasmCodeBody();
}

void LiftoffAssembler::AbortCompilation() {
  AbortedCodeGeneration();
  stack_frame_check_label()->Unuse();
}

constexpr int LiftoffAssembler::StaticStackFrameSize() {
  return WasmLiftoffFrameConstants::kFeedbackVectorOffset;
}

int LiftoffAssembler::SlotSizeForType(ValueKind kind) {
  return value_kind_full_size(kind);
}

bool LiftoffAssembler::NeedsAlignment(ValueKind kind) {
  return is_reference(kind);
}

void LiftoffAssembler::CheckTierUp(int declared_func_index, int budget_used,
                                   Label* ool_label,
                                   const FreezeCacheState& frozen) {
  Register instance_data = cache_state_.cached_instance_data;
  if (instance_data == no_reg) {
    instance_data = liftoff::kScratchGp;
    LoadInstanceDataFromFrame(instance_data);
  }
  LoadFromInstance(liftoff::kScratchGp, instance_data,
                   WasmTrustedInstanceData::kTieringBudgetArrayOffset,
                   kSystemPointerSize);
  const int32_t array_offset = kInt32Size * declared_func_index;
  PushRegisterLocal(liftoff::kScratchGp);
  PushRegisterLocal(liftoff::kScratchGp);
  MemOp(WasmByte::kI32Load, 2, static_cast<uint32_t>(array_offset));
  I32Const(budget_used);
  emit_op(WasmByte::kI32Sub);
  PopResultToRegister(liftoff::kScratchI64);
  PushRegisterLocal(liftoff::kScratchI64);
  MemOp(WasmByte::kI32Store, 2, static_cast<uint32_t>(array_offset));
  PushRegisterLocal(liftoff::kScratchI64);
  I32Const(0);
  emit_op(WasmByte::kI32LtS);
  BranchIfUnlikely(ool_label);
}

Register LiftoffAssembler::LoadOldFramePointer() {
  if (!v8_flags.wasm_growable_stacks) {
    return kFramePointerRegister;
  }
  LiftoffRegister old_fp = GetUnusedRegister(RegClass::kGpReg, {});
  FreezeCacheState frozen(*this);
  LoadWord(liftoff::kScratchGp, kFramePointerRegister,
           TypedFrameConstants::kFrameTypeOffset);
  PushRegisterLocal(liftoff::kScratchGp);
  I32Const(StackFrame::TypeToMarker(StackFrame::WASM_SEGMENT_START));
  emit_op(WasmByte::kI32Eq);
  If();
  LiftoffRegList regs_to_save = cache_state()->used_registers;
  PushRegisters(regs_to_save);
  LoadAddress(liftoff::kScratchGp, ExternalReference::isolate_address());
  PushRegisterLocal(liftoff::kScratchGp);
  liftoff::CallCFunctionOnStack(this, ExternalReference::wasm_load_old_fp(),
                                wasm_builtin_abi::I32CallTypeIndex(1));
  PopResultToRegister(kReturnRegister0);
  if (old_fp.gp() != kReturnRegister0) {
    MacroAssembler::Move(old_fp.gp(), kReturnRegister0);
  }
  PopRegisters(regs_to_save);
  Else();
  MacroAssembler::Move(old_fp.gp(), kFramePointerRegister);
  End();
  return old_fp.gp();
}

void LiftoffAssembler::CheckStackShrink() {
  LiftoffRegList regs_to_save;
  for (auto reg : kGpReturnRegisters) regs_to_save.set(reg);
  for (auto reg : kFpReturnRegisters) regs_to_save.set(reg);
  LoadWord(liftoff::kScratchGp, kFramePointerRegister,
           TypedFrameConstants::kFrameTypeOffset);
  PushRegisterLocal(liftoff::kScratchGp);
  I32Const(StackFrame::TypeToMarker(StackFrame::WASM_SEGMENT_START));
  emit_op(WasmByte::kI32Eq);
  If();
  PushRegisters(regs_to_save);
  LoadAddress(liftoff::kScratchGp, ExternalReference::isolate_address());
  PushRegisterLocal(liftoff::kScratchGp);
  liftoff::CallCFunctionOnStack(this, ExternalReference::wasm_shrink_stack(),
                                wasm_builtin_abi::I32CallTypeIndex(1));
  PopResultToRegister(kFramePointerRegister);
  PopRegisters(regs_to_save);
  End();
}

void LiftoffAssembler::LoadConstant(LiftoffRegister reg, WasmValue value) {
  switch (value.type().kind()) {
    case kI32:
      MacroAssembler::Move(reg.gp(), value.to_i32());
      break;
    case kI64: {
      const int64_t i64 = value.to_i64();
      MacroAssembler::Move(reg.low_gp(), static_cast<int32_t>(i64));
      MacroAssembler::Move(reg.high_gp(), static_cast<int32_t>(i64 >> 32));
      break;
    }
    case kF32:
      I64Const(static_cast<int64_t>(value.to_f32_boxed().get_bits()));
      emit_op(WasmByte::kF64ReinterpretI64);
      PopResultToDoubleRegister(reg.fp());
      break;
    case kF64:
      I64Const(static_cast<int64_t>(value.to_f64_boxed().get_bits()));
      emit_op(WasmByte::kF64ReinterpretI64);
      PopResultToDoubleRegister(reg.fp());
      break;
    default:
      UNREACHABLE();
  }
}

void LiftoffAssembler::PrepareDebugTrap(MessageTemplate message) {
  PushImm32(
      static_cast<int32_t>(Smi::FromInt(static_cast<int>(message)).ptr()));
}

void LiftoffAssembler::LoadInstanceDataFromFrame(Register dst) {
  LoadFullPointer(dst, kFramePointerRegister,
                  -WasmLiftoffFrameConstants::kInstanceDataOffset);
}

void LiftoffAssembler::LoadTrustedPointer(Register dst, Register src_addr,
                                          int offset, IndirectPointerTag tag) {
  static_assert(!V8_ENABLE_SANDBOX_BOOL);
  static_assert(!COMPRESS_POINTERS_BOOL);
  LoadFullPointer(dst, src_addr, offset);
}

void LiftoffAssembler::LoadFromInstance(Register dst, Register instance,
                                        int offset, int size) {
  DCHECK_LE(0, offset);
  if (size == 1) {
    Load(LiftoffRegister(dst), instance, no_reg, offset - kHeapObjectTag,
         LoadType::kI32Load8U);
  } else if (size == kSystemPointerSize) {
    LoadFullPointer(dst, instance, offset - kHeapObjectTag);
  } else {
    DCHECK_EQ(kInt32Size, size);
    Load(LiftoffRegister(dst), instance, no_reg, offset - kHeapObjectTag,
         LoadType::kI32Load);
  }
}

void LiftoffAssembler::LoadTaggedPointerFromInstance(Register dst,
                                                     Register instance,
                                                     int offset) {
  static_assert(kTaggedSize == kSystemPointerSize);
  LoadTaggedPointer(dst, instance, no_reg, offset - kHeapObjectTag);
}

void LiftoffAssembler::ResetOSRTarget() {}

void LiftoffAssembler::LoadTaggedPointer(Register dst, Register src_addr,
                                         Register offset_reg,
                                         int32_t offset_imm,
                                         uint32_t* trapping_load_pc,
                                         bool needs_shift) {
  DCHECK_GE(offset_imm, 0);
  static_assert(kTaggedSize == kInt32Size);
  const uint32_t memarg = liftoff::PushMemoryAddress(
      this, src_addr, offset_reg, static_cast<uint32_t>(offset_imm),
      needs_shift ? kTaggedSizeLog2 : 0);
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  MemOp(WasmByte::kI32Load, liftoff::kHeapFieldAlignLog2, memarg);
  PopResultToRegister(dst);
}

void LiftoffAssembler::AtomicLoadTaggedPointer(Register dst, Register src_addr,
                                               Register offset_reg,
                                               int32_t offset_imm,
                                               AtomicMemoryOrder memory_order,
                                               uint32_t* trapping_load_pc,
                                               bool needs_shift) {
  DCHECK_GE(offset_imm, 0);
  const uint32_t memarg = liftoff::PushMemoryAddress(
      this, src_addr, offset_reg, static_cast<uint32_t>(offset_imm),
      needs_shift ? kTaggedSizeLog2 : 0);
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  AtomicMemOp(WasmAtomicOpcode::kI32AtomicLoad, 2, memarg);
  PopResultToRegister(dst);
}

void LiftoffAssembler::LoadProtectedPointer(Register dst, Register src_addr,
                                            int32_t field_offset) {
  static_assert(!V8_ENABLE_SANDBOX_BOOL);
  LoadTaggedPointer(dst, src_addr, no_reg, field_offset - kHeapObjectTag);
}

void LiftoffAssembler::LoadFullPointer(Register dst, Register src_addr,
                                       int32_t offset_imm) {
  const uint32_t memarg =
      liftoff::PushBaseAndOffset(this, src_addr, offset_imm);
  PointerLoad(memarg);
  PopResultToRegister(dst);
}

void LiftoffAssembler::EmitWriteBarrier(Register target_object,
                                        MemOperand store_location,
                                        Register stored_value,
                                        LiftoffRegList pinned) {
  PushRegisterLocal(stored_value);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  If();
  PushPageFlags(
      stored_value,
      static_cast<int>(MemoryChunk::kPointersToHereAreInterestingMask));
  If();
  PushPageFlags(
      target_object,
      static_cast<int>(MemoryChunk::kPointersFromHereAreInterestingMask));
  RecordBranchHint(false);
  If();
  const uint32_t memarg = liftoff::PushMemoryAddress(
      this, store_location.base(), store_location.index(),
      static_cast<uint32_t>(store_location.offset()));
  liftoff::PushPointerOffset(this, memarg);
  emit_op(kWasmPointerOps.add);
  PopResultToRegister(liftoff::kScratchGp);
  static_assert(WriteBarrierDescriptor::ObjectRegister() !=
                liftoff::kScratchGp);
  static_assert(WriteBarrierDescriptor::SlotAddressRegister() !=
                liftoff::kScratchGp);
  liftoff::CallWriteBarrierStub(this, Builtin::kRecordWriteIgnoreFP,
                                target_object, liftoff::kScratchGp);
  End();
  End();
  End();
}

void LiftoffAssembler::StoreTaggedPointer(
    Register dst_addr, Register offset_reg, int32_t offset_imm, Register src,
    LiftoffRegList pinned, uint32_t* trapping_store_pc,
    compiler::WriteBarrierKind write_barrier) {
  DCHECK_GE(offset_imm, 0);
  static_assert(kTaggedSize == kInt32Size);
  const uint32_t memarg = liftoff::PushMemoryAddress(
      this, dst_addr, offset_reg, static_cast<uint32_t>(offset_imm));
  PushRegisterLocal(src);
  if (trapping_store_pc) *trapping_store_pc = pc_offset();
  MemOp(WasmByte::kI32Store, liftoff::kHeapFieldAlignLog2, memarg);

  if (v8_flags.disable_write_barriers) return;

  if (write_barrier == compiler::kNoWriteBarrier) {
    if (v8_flags.verify_write_barriers) {
      liftoff::CallVerifySkippedWriteBarrier(this, dst_addr, src);
    }
    return;
  }

  EmitWriteBarrier(dst_addr, MemOperand(dst_addr, offset_reg, offset_imm), src,
                   pinned);
}

void LiftoffAssembler::AtomicStoreTaggedPointer(
    Register dst_addr, Register offset_reg, int32_t offset_imm, Register src,
    LiftoffRegList pinned, AtomicMemoryOrder memory_order,
    uint32_t* trapping_store_pc) {
  DCHECK_GE(offset_imm, 0);
  const uint32_t memarg = liftoff::PushMemoryAddress(
      this, dst_addr, offset_reg, static_cast<uint32_t>(offset_imm));
  PushRegisterLocal(src);
  if (trapping_store_pc) *trapping_store_pc = pc_offset();
  AtomicMemOp(WasmAtomicOpcode::kI32AtomicStore, 2, memarg);
  if (v8_flags.disable_write_barriers) return;
  EmitWriteBarrier(dst_addr, MemOperand(dst_addr, offset_reg, offset_imm), src,
                   pinned);
}

void LiftoffAssembler::IncrementSmi(LiftoffRegister dst, int offset) {
  const uint32_t memarg = liftoff::PushBaseAndOffset(this, dst.gp(), offset);
  const uint32_t load_memarg =
      liftoff::PushBaseAndOffset(this, dst.gp(), offset);
  MemOp(WasmByte::kI32Load, liftoff::kHeapFieldAlignLog2, load_memarg);
  I32Const(static_cast<int32_t>(Smi::FromInt(1).ptr()));
  emit_op(WasmByte::kI32Add);
  MemOp(WasmByte::kI32Store, liftoff::kHeapFieldAlignLog2, memarg);
}

void LiftoffAssembler::DecrementMaxSteps(int32_t* max_steps_ptr,
                                         MaxStepsVariant steps,
                                         Label* trap_label,
                                         LiftoffRegList pinned) {
  const Address counter_address = reinterpret_cast<Address>(max_steps_ptr);
  if (auto* steps_const = std::get_if<int32_t>(&steps)) {
    PointerConst(counter_address);
    PointerConst(counter_address);
    MemOp(WasmByte::kI32Load, 2, 0);
    I32Const(*steps_const);
    emit_op(WasmByte::kI32Sub);
    PopResultToRegister(liftoff::kScratchGp);
    PushRegisterLocal(liftoff::kScratchGp);
    MemOp(WasmByte::kI32Store, 2, 0);
    PushRegisterLocal(liftoff::kScratchGp);
    I32Const(0);
    emit_op(WasmByte::kI32LtS);
    BranchIf(trap_label);
    return;
  }

  LiftoffRegister reg = std::get<LiftoffRegister>(steps);
  if (reg.is_gp_pair()) {
    PushRegisterLocal(reg.high_gp());
    If();
    PointerConst(counter_address);
    I32Const(-1);
    MemOp(WasmByte::kI32Store, 2, 0);
    End();
    PushRegisterLocal(reg.high_gp());
    BranchIf(trap_label);
    reg = reg.low();
  }

  PointerConst(counter_address);
  MemOp(WasmByte::kI32Load, 2, 0);
  PopResultToRegister(liftoff::kScratchI64);
  PointerConst(counter_address);
  PushRegisterLocal(liftoff::kScratchI64);
  PushRegisterLocal(reg.gp());
  emit_op(WasmByte::kI32Sub);
  PopResultToRegister(liftoff::kScratchGp);
  PushRegisterLocal(liftoff::kScratchGp);
  MemOp(WasmByte::kI32Store, 2, 0);
  PushRegisterLocal(liftoff::kScratchGp);
  I32Const(0);
  emit_op(WasmByte::kI32LtS);
  BranchIf(trap_label);
  PushRegisterLocal(reg.gp());
  PushRegisterLocal(liftoff::kScratchI64);
  emit_op(WasmByte::kI32GtU);
  If();
  PointerConst(counter_address);
  I32Const(-1);
  MemOp(WasmByte::kI32Store, 2, 0);
  jmp(trap_label);
  End();
}

void LiftoffAssembler::Load(LiftoffRegister dst, Register src_addr,
                            Register offset_reg, uintptr_t offset_imm,
                            LoadType type, uint32_t* trapping_load_pc,
                            bool is_load_mem, bool i64_offset,
                            bool needs_shift) {
  DCHECK_EQ(type.value_type() == kWasmI64, dst.is_gp_pair());
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, src_addr, offset_reg, offset_imm,
                                 needs_shift ? type.size_log_2() : 0);
  const uint32_t align =
      is_load_mem
          ? liftoff::kGuestMemoryAlignLog2
          : std::min<uint32_t>(type.size_log_2(), liftoff::kHeapFieldAlignLog2);
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  switch (type.value()) {
    case LoadType::kI32Load8U:
      MemOp(WasmByte::kI32Load8U, align, memarg);
      PopResultToRegister(dst.gp());
      break;
    case LoadType::kI32Load8S:
      MemOp(WasmByte::kI32Load8S, align, memarg);
      PopResultToRegister(dst.gp());
      break;
    case LoadType::kI32Load16U:
      MemOp(WasmByte::kI32Load16U, align, memarg);
      PopResultToRegister(dst.gp());
      break;
    case LoadType::kI32Load16S:
      MemOp(WasmByte::kI32Load16S, align, memarg);
      PopResultToRegister(dst.gp());
      break;
    case LoadType::kI32Load:
      MemOp(WasmByte::kI32Load, align, memarg);
      PopResultToRegister(dst.gp());
      break;
    case LoadType::kI64Load8U:
      MemOp(WasmByte::kI64Load8U, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load8S:
      MemOp(WasmByte::kI64Load8S, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load16U:
      MemOp(WasmByte::kI64Load16U, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load16S:
      MemOp(WasmByte::kI64Load16S, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load32U:
      MemOp(WasmByte::kI64Load32U, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load32S:
      MemOp(WasmByte::kI64Load32S, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kI64Load:
      MemOp(WasmByte::kI64Load, align, memarg);
      liftoff::PopI64(this, dst);
      break;
    case LoadType::kF32Load:
      MemOp(WasmByte::kI64Load32U, align, memarg);
      emit_op(WasmByte::kF64ReinterpretI64);
      PopResultToDoubleRegister(dst.fp());
      break;
    case LoadType::kF64Load:
      MemOp(WasmByte::kF64Load, align, memarg);
      PopResultToDoubleRegister(dst.fp());
      break;
    case LoadType::kS128Load:
      SimdMemOp(liftoff::SimdIndex(kExprS128LoadMem), align, memarg);
      PopResultToSimd128Register(dst.fp());
      break;
    case LoadType::kF32LoadF16:
      UNREACHABLE();
  }
}

void LiftoffAssembler::Store(Register dst_addr, Register offset_reg,
                             uintptr_t offset_imm, LiftoffRegister src,
                             StoreType type, LiftoffRegList pinned,
                             uint32_t* trapping_store_pc, bool is_store_mem,
                             bool i64_offset) {
  DCHECK_EQ(type.value_type() == kWasmI64, src.is_gp_pair());
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst_addr, offset_reg, offset_imm);
  const uint32_t align =
      is_store_mem
          ? liftoff::kGuestMemoryAlignLog2
          : std::min<uint32_t>(type.size_log_2(), liftoff::kHeapFieldAlignLog2);
  switch (type.value()) {
    case StoreType::kI32Store8:
      PushRegisterLocal(src.gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store8, align, memarg);
      break;
    case StoreType::kI32Store16:
      PushRegisterLocal(src.gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store16, align, memarg);
      break;
    case StoreType::kI32Store:
      PushRegisterLocal(src.gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store, align, memarg);
      break;
    case StoreType::kI64Store8:
      PushRegisterLocal(src.low_gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store8, align, memarg);
      break;
    case StoreType::kI64Store16:
      PushRegisterLocal(src.low_gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store16, align, memarg);
      break;
    case StoreType::kI64Store32:
      PushRegisterLocal(src.low_gp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI32Store, align, memarg);
      break;
    case StoreType::kI64Store:
      liftoff::PushI64(this, src);
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI64Store, align, memarg);
      break;
    case StoreType::kF32Store:
      liftoff::PushF32Bits(this, src.fp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kI64Store32, align, memarg);
      break;
    case StoreType::kF64Store:
      PushDoubleRegisterLocal(src.fp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      MemOp(WasmByte::kF64Store, align, memarg);
      break;
    case StoreType::kS128Store:
      PushSimd128RegisterLocal(src.fp());
      if (trapping_store_pc) *trapping_store_pc = pc_offset();
      SimdMemOp(liftoff::SimdIndex(kExprS128StoreMem), align, memarg);
      break;
    case StoreType::kF32StoreF16:
      UNREACHABLE();
  }
}

namespace liftoff {

inline WasmAtomicOpcode AtomicLoadOpcode(LoadType type) {
  switch (type.value()) {
    case LoadType::kI32Load8U:
    case LoadType::kI32Load8S:
    case LoadType::kI64Load8U:
    case LoadType::kI64Load8S:
      return WasmAtomicOpcode::kI32AtomicLoad8U;
    case LoadType::kI32Load16U:
    case LoadType::kI32Load16S:
    case LoadType::kI64Load16U:
    case LoadType::kI64Load16S:
      return WasmAtomicOpcode::kI32AtomicLoad16U;
    case LoadType::kI32Load:
    case LoadType::kI64Load32U:
    case LoadType::kI64Load32S:
      return WasmAtomicOpcode::kI32AtomicLoad;
    case LoadType::kI64Load:
      return WasmAtomicOpcode::kI64AtomicLoad;
    default:
      UNREACHABLE();
  }
}

inline WasmAtomicOpcode AtomicStoreOpcode(StoreType type) {
  switch (type.value()) {
    case StoreType::kI32Store8:
    case StoreType::kI64Store8:
      return WasmAtomicOpcode::kI32AtomicStore8U;
    case StoreType::kI32Store16:
    case StoreType::kI64Store16:
      return WasmAtomicOpcode::kI32AtomicStore16U;
    case StoreType::kI32Store:
    case StoreType::kI64Store32:
      return WasmAtomicOpcode::kI32AtomicStore;
    case StoreType::kI64Store:
      return WasmAtomicOpcode::kI64AtomicStore;
    default:
      UNREACHABLE();
  }
}

enum class AtomicRmw : uint8_t {
  kAdd = 0x1e,
  kSub = 0x25,
  kAnd = 0x2c,
  kOr = 0x33,
  kXor = 0x3a,
  kExchange = 0x41,
  kCompareExchange = 0x48,
};

inline WasmAtomicOpcode AtomicRmwOpcode(AtomicRmw op, StoreType type) {
  uint8_t base = static_cast<uint8_t>(op);
  switch (type.value()) {
    case StoreType::kI32Store:
    case StoreType::kI64Store32:
      return static_cast<WasmAtomicOpcode>(base);
    case StoreType::kI64Store:
      return static_cast<WasmAtomicOpcode>(base + 1);
    case StoreType::kI32Store8:
    case StoreType::kI64Store8:
      return static_cast<WasmAtomicOpcode>(base + 2);
    case StoreType::kI32Store16:
    case StoreType::kI64Store16:
      return static_cast<WasmAtomicOpcode>(base + 3);
    default:
      UNREACHABLE();
  }
}

inline uint32_t AtomicAlignLog2(StoreType type) { return type.size_log_2(); }

inline void PushAtomicOperand(LiftoffAssembler* assm, LiftoffRegister value,
                              StoreType type) {
  if (type.value() == StoreType::kI64Store) {
    PushI64(assm, value);
  } else {
    assm->PushRegisterLocal(value.is_gp_pair() ? value.low_gp() : value.gp());
  }
}

inline void PopAtomicResult(LiftoffAssembler* assm, LiftoffRegister result,
                            StoreType type) {
  if (type.value() == StoreType::kI64Store) {
    PopI64(assm, result);
    return;
  }
  if (result.is_gp_pair()) {
    assm->PopResultToRegister(result.low_gp());
    assm->MacroAssembler::Move(result.high_gp(), 0);
  } else {
    assm->PopResultToRegister(result.gp());
  }
}

inline void AtomicBinop(LiftoffAssembler* assm, AtomicRmw op, Register dst_addr,
                        Register offset_reg, uintptr_t offset_imm,
                        LiftoffRegister value, LiftoffRegister result,
                        StoreType type, uint32_t* trapping_load_pc) {
  const uint32_t memarg =
      PushMemoryAddress(assm, dst_addr, offset_reg, offset_imm);
  PushAtomicOperand(assm, value, type);
  if (trapping_load_pc) *trapping_load_pc = assm->pc_offset();
  assm->AtomicMemOp(AtomicRmwOpcode(op, type), AtomicAlignLog2(type), memarg);
  PopAtomicResult(assm, result, type);
}

}  // namespace liftoff

void LiftoffAssembler::AtomicLoad(LiftoffRegister dst, Register src_addr,
                                  Register offset_reg, uintptr_t offset_imm,
                                  LoadType type, uint32_t* trapping_load_pc,
                                  AtomicMemoryOrder memory_order,
                                  LiftoffRegList pinned, bool i64_offset,
                                  Endianness endianness) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, src_addr, offset_reg, offset_imm);
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  AtomicMemOp(liftoff::AtomicLoadOpcode(type), type.size_log_2(), memarg);
  bool is_signed = true;
  switch (type.value()) {
    case LoadType::kI32Load8S:
    case LoadType::kI64Load8S:
      emit_op(WasmByte::kI32Extend8S);
      break;
    case LoadType::kI32Load16S:
    case LoadType::kI64Load16S:
      emit_op(WasmByte::kI32Extend16S);
      break;
    case LoadType::kI64Load32S:
      break;
    default:
      is_signed = false;
      break;
  }
  if (type.value() == LoadType::kI64Load) {
    liftoff::PopI64(this, dst);
  } else if (dst.is_gp_pair()) {
    PopResultToRegister(dst.low_gp());
    if (is_signed) {
      PushRegisterLocal(dst.low_gp());
      I32Const(31);
      emit_op(WasmByte::kI32ShrS);
      PopResultToRegister(dst.high_gp());
    } else {
      MacroAssembler::Move(dst.high_gp(), 0);
    }
  } else {
    PopResultToRegister(dst.gp());
  }
}

void LiftoffAssembler::AtomicStore(Register dst_addr, Register offset_reg,
                                   uintptr_t offset_imm, LiftoffRegister src,
                                   StoreType type, uint32_t* trapping_store_pc,
                                   AtomicMemoryOrder memory_order,
                                   LiftoffRegList pinned, bool i64_offset,
                                   Endianness endianness) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst_addr, offset_reg, offset_imm);
  liftoff::PushAtomicOperand(this, src, type);
  if (trapping_store_pc) *trapping_store_pc = pc_offset();
  AtomicMemOp(liftoff::AtomicStoreOpcode(type), type.size_log_2(), memarg);
}

void LiftoffAssembler::AtomicAdd(Register dst_addr, Register offset_reg,
                                 uintptr_t offset_imm, LiftoffRegister value,
                                 LiftoffRegister result, StoreType type,
                                 uint32_t* trapping_load_pc, bool i64_offset,
                                 Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kAdd, dst_addr, offset_reg,
                       offset_imm, value, result, type, trapping_load_pc);
}

void LiftoffAssembler::AtomicSub(Register dst_addr, Register offset_reg,
                                 uintptr_t offset_imm, LiftoffRegister value,
                                 LiftoffRegister result, StoreType type,
                                 uint32_t* trapping_load_pc, bool i64_offset,
                                 Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kSub, dst_addr, offset_reg,
                       offset_imm, value, result, type, trapping_load_pc);
}

void LiftoffAssembler::AtomicAnd(Register dst_addr, Register offset_reg,
                                 uintptr_t offset_imm, LiftoffRegister value,
                                 LiftoffRegister result, StoreType type,
                                 uint32_t* trapping_load_pc, bool i64_offset,
                                 Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kAnd, dst_addr, offset_reg,
                       offset_imm, value, result, type, trapping_load_pc);
}

void LiftoffAssembler::AtomicOr(Register dst_addr, Register offset_reg,
                                uintptr_t offset_imm, LiftoffRegister value,
                                LiftoffRegister result, StoreType type,
                                uint32_t* trapping_load_pc, bool i64_offset,
                                Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kOr, dst_addr, offset_reg,
                       offset_imm, value, result, type, trapping_load_pc);
}

void LiftoffAssembler::AtomicXor(Register dst_addr, Register offset_reg,
                                 uintptr_t offset_imm, LiftoffRegister value,
                                 LiftoffRegister result, StoreType type,
                                 uint32_t* trapping_load_pc, bool i64_offset,
                                 Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kXor, dst_addr, offset_reg,
                       offset_imm, value, result, type, trapping_load_pc);
}

void LiftoffAssembler::AtomicExchange(Register dst_addr, Register offset_reg,
                                      uintptr_t offset_imm,
                                      LiftoffRegister value,
                                      LiftoffRegister result, StoreType type,
                                      uint32_t* trapping_load_pc,
                                      bool i64_offset, Endianness endianness) {
  liftoff::AtomicBinop(this, liftoff::AtomicRmw::kExchange, dst_addr,
                       offset_reg, offset_imm, value, result, type,
                       trapping_load_pc);
}

void LiftoffAssembler::AtomicExchangeTaggedPointer(
    Register dst_addr, Register offset_reg, uintptr_t offset_imm,
    LiftoffRegister value, LiftoffRegister result, uint32_t* trapping_load_pc,
    LiftoffRegList pinned) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst_addr, offset_reg, offset_imm);
  PushRegisterLocal(value.gp());
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  AtomicMemOp(WasmAtomicOpcode::kI32AtomicExchange, 2, memarg);
  PopResultToRegister(result.gp());
  if (v8_flags.disable_write_barriers) return;
  EmitWriteBarrier(
      dst_addr,
      MemOperand(dst_addr, offset_reg, static_cast<int32_t>(offset_imm)),
      value.gp(), pinned);
}

void LiftoffAssembler::AtomicCompareExchange(
    Register dst_addr, Register offset_reg, uintptr_t offset_imm,
    LiftoffRegister expected, LiftoffRegister new_value, LiftoffRegister result,
    StoreType type, uint32_t* trapping_load_pc, bool i64_offset,
    Endianness endianness) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst_addr, offset_reg, offset_imm);
  liftoff::PushAtomicOperand(this, expected, type);
  liftoff::PushAtomicOperand(this, new_value, type);
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  AtomicMemOp(
      liftoff::AtomicRmwOpcode(liftoff::AtomicRmw::kCompareExchange, type),
      liftoff::AtomicAlignLog2(type), memarg);
  liftoff::PopAtomicResult(this, result, type);
}

void LiftoffAssembler::AtomicCompareExchangeTaggedPointer(
    Register dst_addr, Register offset_reg, uintptr_t offset_imm,
    LiftoffRegister expected, LiftoffRegister new_value, LiftoffRegister result,
    uint32_t* trapping_load_pc, LiftoffRegList pinned) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst_addr, offset_reg, offset_imm);
  PushRegisterLocal(expected.gp());
  PushRegisterLocal(new_value.gp());
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  AtomicMemOp(WasmAtomicOpcode::kI32AtomicCompareExchange, 2, memarg);
  PopResultToRegister(liftoff::kScratchI64);
  if (!v8_flags.disable_write_barriers) {
    PushRegisterLocal(liftoff::kScratchI64);
    PushRegisterLocal(expected.gp());
    emit_op(WasmByte::kI32Eq);
    If();
    EmitWriteBarrier(
        dst_addr,
        MemOperand(dst_addr, offset_reg, static_cast<int32_t>(offset_imm)),
        new_value.gp(), pinned);
    End();
  }
  MacroAssembler::Move(result.gp(), liftoff::kScratchI64);
}

void LiftoffAssembler::AtomicFence(AtomicMemoryOrder order) {
  Assembler::AtomicFence();
}

void LiftoffAssembler::Pause() { nop(); }

void LiftoffAssembler::LoadCallerFrameSlot(LiftoffRegister dst,
                                           uint32_t caller_slot_idx,
                                           ValueKind kind) {
  liftoff::LoadFromMemory(
      this, dst, kFramePointerRegister,
      static_cast<int32_t>(kSystemPointerSize * (caller_slot_idx + 1)), kind,
      liftoff::kFrameSlotAlignLog2);
}

void LiftoffAssembler::LoadReturnStackSlot(LiftoffRegister reg, int offset,
                                           ValueKind kind) {
  liftoff::LoadFromMemory(this, reg, kStackPointerRegister, offset, kind,
                          liftoff::kFrameSlotAlignLog2);
}

void LiftoffAssembler::StoreCallerFrameSlot(LiftoffRegister src,
                                            uint32_t caller_slot_idx,
                                            ValueKind kind,
                                            Register frame_pointer) {
  liftoff::StoreToMemory(
      this, frame_pointer,
      static_cast<int32_t>(kSystemPointerSize * (caller_slot_idx + 1)), src,
      kind, liftoff::kFrameSlotAlignLog2);
}

void LiftoffAssembler::MoveStackValue(uint32_t dst_offset, uint32_t src_offset,
                                      ValueKind kind) {
  DCHECK_EQ(0, SlotSizeForType(kind) % kSystemPointerSize);
  int words = SlotSizeForType(kind) / kSystemPointerSize;
  DCHECK_LE(1, words);
  if (src_offset < dst_offset) {
    do {
      liftoff::CopyWord(
          this, kFramePointerRegister, -static_cast<int32_t>(dst_offset),
          kFramePointerRegister, -static_cast<int32_t>(src_offset));
      dst_offset -= kSystemPointerSize;
      src_offset -= kSystemPointerSize;
    } while (--words);
  } else {
    while (words--) {
      liftoff::CopyWord(
          this, kFramePointerRegister,
          -static_cast<int32_t>(dst_offset - words * kSystemPointerSize),
          kFramePointerRegister,
          -static_cast<int32_t>(src_offset - words * kSystemPointerSize));
    }
  }
}

template <>
inline void LiftoffAssembler::Move(Register dst, Register src, ValueKind kind) {
  DCHECK_NE(dst, src);
  DCHECK(kI32 == kind || is_reference(kind));
  MacroAssembler::Move(dst, src);
}

template <>
inline void LiftoffAssembler::Move(DoubleRegister dst, DoubleRegister src,
                                   ValueKind kind) {
  DCHECK_NE(dst, src);
  if (kind == kS128) {
    PushSimd128RegisterLocal(src);
    PopResultToSimd128Register(dst);
  } else {
    DCHECK(kind == kF32 || kind == kF64);
    MacroAssembler::Move(dst, src);
  }
}

void LiftoffAssembler::Spill(int offset, LiftoffRegister reg, ValueKind kind) {
  RecordUsedSpillOffset(offset);
  liftoff::StoreFrameSlot(this, offset, reg, kind);
}

void LiftoffAssembler::Spill(int offset, WasmValue value) {
  RecordUsedSpillOffset(offset);
  const uint32_t memarg =
      liftoff::PushBaseAndOffset(this, kFramePointerRegister, -offset);
  switch (value.type().kind()) {
    case kI32:
      I32Const(value.to_i32());
      MemOp(WasmByte::kI32Store, liftoff::kFrameSlotAlignLog2, memarg);
      break;
    case kI64:
      I64Const(value.to_i64());
      MemOp(WasmByte::kI64Store, liftoff::kFrameSlotAlignLog2, memarg);
      break;
    default:
      UNREACHABLE();
  }
}

void LiftoffAssembler::Fill(LiftoffRegister reg, int offset, ValueKind kind) {
  liftoff::LoadFrameSlot(this, reg, offset, kind);
}

void LiftoffAssembler::FillI64Half(Register reg, int offset, RegPairHalf half) {
  const int32_t half_offset =
      half == kLowWord ? 0 : LiftoffAssembler::kStackSlotSize / 2;
  const Register base =
      offset > 0 ? kFramePointerRegister : kStackPointerRegister;
  LoadWord(reg, base, -offset + half_offset);
}

void LiftoffAssembler::FillStackSlotsWithZero(int start, int size) {
  DCHECK_LT(0, size);
  DCHECK_EQ(0, size % 4);
  RecordUsedSpillOffset(start + size);
  if (size <= 12) {
    for (int offset = 4; offset <= size; offset += 4) {
      const uint32_t memarg = liftoff::PushBaseAndOffset(
          this, kFramePointerRegister, -(start + offset));
      I32Const(0);
      MemOp(WasmByte::kI32Store, liftoff::kFrameSlotAlignLog2, memarg);
    }
    return;
  }
  AddImm(liftoff::kScratchGp, kFramePointerRegister, -(start + size));
  PushRegisterLocal(liftoff::kScratchGp);
  I32Const(0);
  liftoff::PushPointerOffset(this, size);
  MemoryFill();
}

void LiftoffAssembler::LoadSpillAddress(Register dst, int offset,
                                        ValueKind kind) {
  AddImm(dst, kFramePointerRegister, -offset);
}

void LiftoffAssembler::emit_i32_add(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_addi(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Add, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_sub(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_subi(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Sub, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_mul(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_muli(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Mul, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_divs(Register dst, Register lhs, Register rhs,
                                     Label* trap_div_by_zero,
                                     Label* trap_div_unrepresentable) {
  PushRegisterLocal(rhs);
  liftoff::BranchIfZero(this, trap_div_by_zero);
  PushRegisterLocal(lhs);
  I32Const(kMinInt);
  emit_op(WasmByte::kI32Eq);
  PushRegisterLocal(rhs);
  I32Const(-1);
  emit_op(WasmByte::kI32Eq);
  emit_op(WasmByte::kI32And);
  BranchIfUnlikely(trap_div_unrepresentable);
  liftoff::EmitI32Binop(this, WasmByte::kI32DivS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_divu(Register dst, Register lhs, Register rhs,
                                     Label* trap_div_by_zero) {
  PushRegisterLocal(rhs);
  liftoff::BranchIfZero(this, trap_div_by_zero);
  liftoff::EmitI32Binop(this, WasmByte::kI32DivU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_rems(Register dst, Register lhs, Register rhs,
                                     Label* trap_rem_by_zero) {
  PushRegisterLocal(rhs);
  liftoff::BranchIfZero(this, trap_rem_by_zero);
  liftoff::EmitI32Binop(this, WasmByte::kI32RemS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_remu(Register dst, Register lhs, Register rhs,
                                     Label* trap_rem_by_zero) {
  PushRegisterLocal(rhs);
  liftoff::BranchIfZero(this, trap_rem_by_zero);
  liftoff::EmitI32Binop(this, WasmByte::kI32RemU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_and(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32And, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_andi(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32And, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_or(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Or, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_ori(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Or, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_xor(Register dst, Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Xor, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32_xori(Register dst, Register lhs, int32_t imm) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Xor, dst, lhs, imm);
}

void LiftoffAssembler::emit_i32_shl(Register dst, Register src,
                                    Register amount) {
  liftoff::EmitI32Binop(this, WasmByte::kI32Shl, dst, src, amount);
}

void LiftoffAssembler::emit_i32_shli(Register dst, Register src,
                                     int32_t amount) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32Shl, dst, src, amount & 31);
}

void LiftoffAssembler::emit_i32_sar(Register dst, Register src,
                                    Register amount) {
  liftoff::EmitI32Binop(this, WasmByte::kI32ShrS, dst, src, amount);
}

void LiftoffAssembler::emit_i32_sari(Register dst, Register src,
                                     int32_t amount) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32ShrS, dst, src, amount & 31);
}

void LiftoffAssembler::emit_i32_shr(Register dst, Register src,
                                    Register amount) {
  liftoff::EmitI32Binop(this, WasmByte::kI32ShrU, dst, src, amount);
}

void LiftoffAssembler::emit_i32_shri(Register dst, Register src,
                                     int32_t amount) {
  liftoff::EmitI32BinopImm(this, WasmByte::kI32ShrU, dst, src, amount & 31);
}

void LiftoffAssembler::emit_i32_clz(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Clz, dst, src);
}

void LiftoffAssembler::emit_i32_ctz(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Ctz, dst, src);
}

bool LiftoffAssembler::emit_i32_popcnt(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Popcnt, dst, src);
  return true;
}

void LiftoffAssembler::emit_i64_add(LiftoffRegister dst, LiftoffRegister lhs,
                                    LiftoffRegister rhs) {
  liftoff::EmitI64Binop(this, WasmByte::kI64Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64_addi(LiftoffRegister dst, LiftoffRegister lhs,
                                     int64_t imm) {
  liftoff::EmitI64BinopImm(this, WasmByte::kI64Add, dst, lhs, imm);
}

void LiftoffAssembler::emit_i64_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                    LiftoffRegister rhs) {
  liftoff::EmitI64Binop(this, WasmByte::kI64Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                    LiftoffRegister rhs) {
  liftoff::EmitI64Binop(this, WasmByte::kI64Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64_muli(LiftoffRegister dst, LiftoffRegister lhs,
                                     int32_t imm) {
  liftoff::EmitI64BinopImm(this, WasmByte::kI64Mul, dst, lhs, imm);
}

bool LiftoffAssembler::emit_i64_divs(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs,
                                     Label* trap_div_by_zero,
                                     Label* trap_div_unrepresentable) {
  liftoff::BranchIfI64Zero(this, rhs, trap_div_by_zero);
  PushRegisterLocal(lhs.high_gp());
  I32Const(kMinInt);
  emit_op(WasmByte::kI32Xor);
  PushRegisterLocal(lhs.low_gp());
  emit_op(WasmByte::kI32Or);
  emit_op(WasmByte::kI32Eqz);
  PushRegisterLocal(rhs.low_gp());
  PushRegisterLocal(rhs.high_gp());
  emit_op(WasmByte::kI32And);
  I32Const(-1);
  emit_op(WasmByte::kI32Eq);
  emit_op(WasmByte::kI32And);
  BranchIfUnlikely(trap_div_unrepresentable);
  liftoff::EmitI64Binop(this, WasmByte::kI64DivS, dst, lhs, rhs);
  return true;
}

bool LiftoffAssembler::emit_i64_divu(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs,
                                     Label* trap_div_by_zero) {
  liftoff::BranchIfI64Zero(this, rhs, trap_div_by_zero);
  liftoff::EmitI64Binop(this, WasmByte::kI64DivU, dst, lhs, rhs);
  return true;
}

bool LiftoffAssembler::emit_i64_rems(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs,
                                     Label* trap_rem_by_zero) {
  liftoff::BranchIfI64Zero(this, rhs, trap_rem_by_zero);
  liftoff::EmitI64Binop(this, WasmByte::kI64RemS, dst, lhs, rhs);
  return true;
}

bool LiftoffAssembler::emit_i64_remu(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs,
                                     Label* trap_rem_by_zero) {
  liftoff::BranchIfI64Zero(this, rhs, trap_rem_by_zero);
  liftoff::EmitI64Binop(this, WasmByte::kI64RemU, dst, lhs, rhs);
  return true;
}

void LiftoffAssembler::emit_i64_shl(LiftoffRegister dst, LiftoffRegister src,
                                    Register amount) {
  liftoff::EmitI64Shift(this, WasmByte::kI64Shl, dst, src, amount);
}

void LiftoffAssembler::emit_i64_shli(LiftoffRegister dst, LiftoffRegister src,
                                     int32_t amount) {
  const int32_t shift = amount & 63;
  if (shift == 0) {
    if (dst.low_gp() != src.low_gp() || dst.high_gp() != src.high_gp()) {
      PushRegisterLocal(src.low_gp());
      PushRegisterLocal(src.high_gp());
      PopResultToRegister(dst.high_gp());
      PopResultToRegister(dst.low_gp());
    }
    return;
  }
  if (shift >= 32) {
    PushRegisterLocal(src.low_gp());
    if (shift > 32) {
      I32Const(shift - 32);
      emit_op(WasmByte::kI32Shl);
    }
    PopResultToRegister(dst.high_gp());
    MacroAssembler::Move(dst.low_gp(), 0);
    return;
  }
  liftoff::EmitI64BinopImm(this, WasmByte::kI64Shl, dst, src, shift);
}

void LiftoffAssembler::emit_i64_sar(LiftoffRegister dst, LiftoffRegister src,
                                    Register amount) {
  liftoff::EmitI64Shift(this, WasmByte::kI64ShrS, dst, src, amount);
}

void LiftoffAssembler::emit_i64_sari(LiftoffRegister dst, LiftoffRegister src,
                                     int32_t amount) {
  const int32_t shift = amount & 63;
  if (shift == 0) {
    if (dst.low_gp() != src.low_gp() || dst.high_gp() != src.high_gp()) {
      PushRegisterLocal(src.low_gp());
      PushRegisterLocal(src.high_gp());
      PopResultToRegister(dst.high_gp());
      PopResultToRegister(dst.low_gp());
    }
    return;
  }
  if (shift >= 32) {
    PushRegisterLocal(src.high_gp());
    if (shift > 32) {
      I32Const(shift - 32);
      emit_op(WasmByte::kI32ShrS);
    }
    PushRegisterLocal(src.high_gp());
    I32Const(31);
    emit_op(WasmByte::kI32ShrS);
    PopResultToRegister(dst.high_gp());
    PopResultToRegister(dst.low_gp());
    return;
  }
  liftoff::EmitI64BinopImm(this, WasmByte::kI64ShrS, dst, src, shift);
}

void LiftoffAssembler::emit_i64_shr(LiftoffRegister dst, LiftoffRegister src,
                                    Register amount) {
  liftoff::EmitI64Shift(this, WasmByte::kI64ShrU, dst, src, amount);
}

void LiftoffAssembler::emit_i64_shri(LiftoffRegister dst, LiftoffRegister src,
                                     int32_t amount) {
  const int32_t shift = amount & 63;
  if (shift == 0) {
    if (dst.low_gp() != src.low_gp() || dst.high_gp() != src.high_gp()) {
      PushRegisterLocal(src.low_gp());
      PushRegisterLocal(src.high_gp());
      PopResultToRegister(dst.high_gp());
      PopResultToRegister(dst.low_gp());
    }
    return;
  }
  if (shift >= 32) {
    PushRegisterLocal(src.high_gp());
    if (shift > 32) {
      I32Const(shift - 32);
      emit_op(WasmByte::kI32ShrU);
    }
    PopResultToRegister(dst.low_gp());
    MacroAssembler::Move(dst.high_gp(), 0);
    return;
  }
  liftoff::EmitI64BinopImm(this, WasmByte::kI64ShrU, dst, src, shift);
}

void LiftoffAssembler::emit_i64_rol(LiftoffRegister dst, LiftoffRegister src,
                                    Register amount) {
  liftoff::EmitI64Shift(this, WasmByte::kI64Rotl, dst, src, amount);
}

void LiftoffAssembler::emit_i64_roli(LiftoffRegister dst, LiftoffRegister src,
                                     int32_t amount) {
  liftoff::EmitI64BinopImm(this, WasmByte::kI64Rotl, dst, src, amount & 63);
}

void LiftoffAssembler::emit_i64_ror(LiftoffRegister dst, LiftoffRegister src,
                                    Register amount) {
  liftoff::EmitI64Shift(this, WasmByte::kI64Rotr, dst, src, amount);
}

void LiftoffAssembler::emit_i64_rori(LiftoffRegister dst, LiftoffRegister src,
                                     int32_t amount) {
  liftoff::EmitI64BinopImm(this, WasmByte::kI64Rotr, dst, src, amount & 63);
}

void LiftoffAssembler::emit_i64_clz(LiftoffRegister dst, LiftoffRegister src) {
  liftoff::PushI64(this, src);
  emit_op(WasmByte::kI64Clz);
  emit_op(WasmByte::kI32WrapI64);
  PopResultToRegister(dst.low_gp());
  MacroAssembler::Move(dst.high_gp(), 0);
}

void LiftoffAssembler::emit_i64_ctz(LiftoffRegister dst, LiftoffRegister src) {
  liftoff::PushI64(this, src);
  emit_op(WasmByte::kI64Ctz);
  emit_op(WasmByte::kI32WrapI64);
  PopResultToRegister(dst.low_gp());
  MacroAssembler::Move(dst.high_gp(), 0);
}

bool LiftoffAssembler::emit_i64_popcnt(LiftoffRegister dst,
                                       LiftoffRegister src) {
  PushRegisterLocal(src.low_gp());
  emit_op(WasmByte::kI32Popcnt);
  PushRegisterLocal(src.high_gp());
  emit_op(WasmByte::kI32Popcnt);
  emit_op(WasmByte::kI32Add);
  PopResultToRegister(dst.low_gp());
  MacroAssembler::Move(dst.high_gp(), 0);
  return true;
}

void LiftoffAssembler::emit_f32_add(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_sub(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_mul(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_div(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Div, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_min(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Min, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_max(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF32Binop(this, WasmByte::kF32Max, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32_copysign(DoubleRegister dst, DoubleRegister lhs,
                                         DoubleRegister rhs) {
  liftoff::PushF32Bits(this, lhs);
  I64Const(0x7fffffff);
  emit_op(WasmByte::kI64And);
  liftoff::PushF32Bits(this, rhs);
  I64Const(0x80000000);
  emit_op(WasmByte::kI64And);
  emit_op(WasmByte::kI64Or);
  emit_op(WasmByte::kF64ReinterpretI64);
  PopResultToDoubleRegister(dst);
}

void LiftoffAssembler::emit_f32_abs(DoubleRegister dst, DoubleRegister src) {
  liftoff::PushF32Bits(this, src);
  I64Const(0x7fffffff);
  emit_op(WasmByte::kI64And);
  emit_op(WasmByte::kF64ReinterpretI64);
  PopResultToDoubleRegister(dst);
}

void LiftoffAssembler::emit_f32_neg(DoubleRegister dst, DoubleRegister src) {
  liftoff::PushF32Bits(this, src);
  emit_op(WasmByte::kI32WrapI64);
  I32Const(kMinInt);
  emit_op(WasmByte::kI32Xor);
  emit_op(WasmByte::kI64ExtendI32U);
  emit_op(WasmByte::kF64ReinterpretI64);
  PopResultToDoubleRegister(dst);
}

bool LiftoffAssembler::emit_f32_ceil(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF32Unop(this, WasmByte::kF32Ceil, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32_floor(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF32Unop(this, WasmByte::kF32Floor, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32_trunc(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF32Unop(this, WasmByte::kF32Trunc, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32_nearest_int(DoubleRegister dst,
                                            DoubleRegister src) {
  liftoff::EmitF32Unop(this, WasmByte::kF32NearestInt, dst, src);
  return true;
}

void LiftoffAssembler::emit_f32_sqrt(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF32Unop(this, WasmByte::kF32Sqrt, dst, src);
}

void LiftoffAssembler::emit_f64_add(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_sub(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_mul(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_div(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Div, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_min(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Min, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_max(DoubleRegister dst, DoubleRegister lhs,
                                    DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Max, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_copysign(DoubleRegister dst, DoubleRegister lhs,
                                         DoubleRegister rhs) {
  liftoff::EmitF64Binop(this, WasmByte::kF64Copysign, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64_abs(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Abs, dst, src);
}

void LiftoffAssembler::emit_f64_neg(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Neg, dst, src);
}

bool LiftoffAssembler::emit_f64_ceil(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Ceil, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64_floor(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Floor, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64_trunc(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Trunc, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64_nearest_int(DoubleRegister dst,
                                            DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64NearestInt, dst, src);
  return true;
}

void LiftoffAssembler::emit_f64_sqrt(DoubleRegister dst, DoubleRegister src) {
  liftoff::EmitF64Unop(this, WasmByte::kF64Sqrt, dst, src);
}

namespace liftoff {

inline void PushFloat(LiftoffAssembler* assm, DoubleRegister reg, bool is_f32) {
  if (is_f32) {
    PushF32(assm, reg);
  } else {
    assm->PushDoubleRegisterLocal(reg);
  }
}

inline void EmitTruncationCheck(LiftoffAssembler* assm, DoubleRegister src,
                                bool src_is_f32, double lower_bound,
                                bool lower_inclusive, double upper_bound,
                                Label* trap) {
  PushFloat(assm, src, src_is_f32);
  if (src_is_f32) {
    assm->F32Const(static_cast<float>(lower_bound));
    assm->emit_op(lower_inclusive ? WasmByte::kF32Ge : WasmByte::kF32Gt);
  } else {
    assm->F64Const(lower_bound);
    assm->emit_op(lower_inclusive ? WasmByte::kF64Ge : WasmByte::kF64Gt);
  }
  PushFloat(assm, src, src_is_f32);
  if (src_is_f32) {
    assm->F32Const(static_cast<float>(upper_bound));
    assm->emit_op(WasmByte::kF32Lt);
  } else {
    assm->F64Const(upper_bound);
    assm->emit_op(WasmByte::kF64Lt);
  }
  assm->emit_op(WasmByte::kI32And);
  BranchIfZero(assm, trap);
}

}  // namespace liftoff

bool LiftoffAssembler::emit_type_conversion(WasmOpcode opcode,
                                            LiftoffRegister dst,
                                            LiftoffRegister src, Label* trap) {
  constexpr double kTwo31 = 2147483648.0;
  constexpr double kTwo32 = 4294967296.0;
  constexpr double kTwo63 = 9223372036854775808.0;
  constexpr double kTwo64 = 18446744073709551616.0;
  switch (opcode) {
    case kExprI32ConvertI64:
      if (dst.gp() != src.low_gp()) {
        MacroAssembler::Move(dst.gp(), src.low_gp());
      }
      return true;
    case kExprI32SConvertF32:
      liftoff::EmitTruncationCheck(this, src.fp(), true, -kTwo31, true, kTwo31,
                                   trap);
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF32S);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32UConvertF32:
      liftoff::EmitTruncationCheck(this, src.fp(), true, -1.0, false, kTwo32,
                                   trap);
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF32U);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32SConvertF64:
      liftoff::EmitTruncationCheck(this, src.fp(), false, -kTwo31 - 1.0, false,
                                   kTwo31, trap);
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF64S);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32UConvertF64:
      liftoff::EmitTruncationCheck(this, src.fp(), false, -1.0, false, kTwo32,
                                   trap);
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF64U);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32SConvertSatF32:
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF32S);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32UConvertSatF32:
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF32U);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32SConvertSatF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF64S);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32UConvertSatF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI32TruncSatF64U);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI32ReinterpretF32:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmByte::kI64ReinterpretF64);
      emit_op(WasmByte::kI32WrapI64);
      PopResultToRegister(dst.gp());
      return true;
    case kExprI64SConvertI32:
      PushRegisterLocal(src.gp());
      PushRegisterLocal(src.gp());
      I32Const(31);
      emit_op(WasmByte::kI32ShrS);
      PopResultToRegister(dst.high_gp());
      PopResultToRegister(dst.low_gp());
      return true;
    case kExprI64UConvertI32:
      if (dst.low_gp() != src.gp()) {
        MacroAssembler::Move(dst.low_gp(), src.gp());
      }
      MacroAssembler::Move(dst.high_gp(), 0);
      return true;
    case kExprI64ReinterpretF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmByte::kI64ReinterpretF64);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64SConvertF32:
      liftoff::EmitTruncationCheck(this, src.fp(), true, -kTwo63, true, kTwo63,
                                   trap);
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF32S);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64UConvertF32:
      liftoff::EmitTruncationCheck(this, src.fp(), true, -1.0, false, kTwo64,
                                   trap);
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF32U);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64SConvertF64:
      liftoff::EmitTruncationCheck(this, src.fp(), false, -kTwo63, true, kTwo63,
                                   trap);
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF64S);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64UConvertF64:
      liftoff::EmitTruncationCheck(this, src.fp(), false, -1.0, false, kTwo64,
                                   trap);
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF64U);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64SConvertSatF32:
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF32S);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64UConvertSatF32:
      liftoff::PushF32(this, src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF32U);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64SConvertSatF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF64S);
      liftoff::PopI64(this, dst);
      return true;
    case kExprI64UConvertSatF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmNumericOpcode::kI64TruncSatF64U);
      liftoff::PopI64(this, dst);
      return true;
    case kExprF32SConvertI32:
      PushRegisterLocal(src.gp());
      emit_op(WasmByte::kF32ConvertI32S);
      liftoff::PopF32(this, dst.fp());
      return true;
    case kExprF32UConvertI32:
      PushRegisterLocal(src.gp());
      emit_op(WasmByte::kF32ConvertI32U);
      liftoff::PopF32(this, dst.fp());
      return true;
    case kExprF32SConvertI64:
      liftoff::PushI64(this, src);
      emit_op(WasmByte::kF32ConvertI64S);
      liftoff::PopF32(this, dst.fp());
      return true;
    case kExprF32UConvertI64:
      liftoff::PushI64(this, src);
      emit_op(WasmByte::kF32ConvertI64U);
      liftoff::PopF32(this, dst.fp());
      return true;
    case kExprF32ConvertF64:
      PushDoubleRegisterLocal(src.fp());
      emit_op(WasmByte::kF32DemoteF64);
      liftoff::PopF32(this, dst.fp());
      return true;
    case kExprF32ReinterpretI32:
      PushRegisterLocal(src.gp());
      emit_op(WasmByte::kI64ExtendI32U);
      emit_op(WasmByte::kF64ReinterpretI64);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64SConvertI32:
      PushRegisterLocal(src.gp());
      emit_op(WasmByte::kF64ConvertI32S);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64UConvertI32:
      PushRegisterLocal(src.gp());
      emit_op(WasmByte::kF64ConvertI32U);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64SConvertI64:
      liftoff::PushI64(this, src);
      emit_op(WasmByte::kF64ConvertI64S);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64UConvertI64:
      liftoff::PushI64(this, src);
      emit_op(WasmByte::kF64ConvertI64U);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64ConvertF32:
      liftoff::PushF32(this, src.fp());
      emit_op(WasmByte::kF64PromoteF32);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kExprF64ReinterpretI64:
      liftoff::PushI64(this, src);
      emit_op(WasmByte::kF64ReinterpretI64);
      PopResultToDoubleRegister(dst.fp());
      return true;
    default:
      UNREACHABLE();
  }
}

void LiftoffAssembler::emit_i32_signextend_i8(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Extend8S, dst, src);
}

void LiftoffAssembler::emit_i32_signextend_i16(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Extend16S, dst, src);
}

void LiftoffAssembler::emit_i64_signextend_i8(LiftoffRegister dst,
                                              LiftoffRegister src) {
  PushRegisterLocal(src.low_gp());
  emit_op(WasmByte::kI32Extend8S);
  PopResultToRegister(dst.low_gp());
  PushRegisterLocal(dst.low_gp());
  I32Const(31);
  emit_op(WasmByte::kI32ShrS);
  PopResultToRegister(dst.high_gp());
}

void LiftoffAssembler::emit_i64_signextend_i16(LiftoffRegister dst,
                                               LiftoffRegister src) {
  PushRegisterLocal(src.low_gp());
  emit_op(WasmByte::kI32Extend16S);
  PopResultToRegister(dst.low_gp());
  PushRegisterLocal(dst.low_gp());
  I32Const(31);
  emit_op(WasmByte::kI32ShrS);
  PopResultToRegister(dst.high_gp());
}

void LiftoffAssembler::emit_i64_signextend_i32(LiftoffRegister dst,
                                               LiftoffRegister src) {
  PushRegisterLocal(src.low_gp());
  PushRegisterLocal(src.low_gp());
  I32Const(31);
  emit_op(WasmByte::kI32ShrS);
  PopResultToRegister(dst.high_gp());
  PopResultToRegister(dst.low_gp());
}

void LiftoffAssembler::emit_jump(Label* label) { jmp(label); }

void LiftoffAssembler::emit_cond_jump(Condition cond, Label* label,
                                      ValueKind kind, Register lhs,
                                      Register rhs,
                                      const FreezeCacheState& frozen) {
  PushRegisterLocal(lhs);
  if (rhs == no_reg) {
    DCHECK_EQ(kind, kI32);
    DCHECK(cond == kEqual || cond == kNotEqual);
    if (cond == kEqual) emit_op(WasmByte::kI32Eqz);
  } else {
    DCHECK(kind == kI32 || kind == kRef || kind == kRefNull);
    DCHECK_IMPLIES(is_reference(kind), cond == kEqual || cond == kNotEqual);
    PushRegisterLocal(rhs);
    emit_op(liftoff::I32CompareOp(cond));
  }
  BranchIf(label);
}

void LiftoffAssembler::emit_i32_cond_jumpi(Condition cond, Label* label,
                                           Register lhs, int imm,
                                           const FreezeCacheState& frozen) {
  PushRegisterLocal(lhs);
  I32Const(imm);
  emit_op(liftoff::I32CompareOp(cond));
  BranchIf(label);
}

void LiftoffAssembler::emit_i32_eqz(Register dst, Register src) {
  liftoff::EmitI32Unop(this, WasmByte::kI32Eqz, dst, src);
}

void LiftoffAssembler::emit_i32_set_cond(Condition cond, Register dst,
                                         Register lhs, Register rhs) {
  liftoff::EmitI32Binop(this, liftoff::I32CompareOp(cond), dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64_eqz(Register dst, LiftoffRegister src) {
  PushRegisterLocal(src.low_gp());
  PushRegisterLocal(src.high_gp());
  emit_op(WasmByte::kI32Or);
  emit_op(WasmByte::kI32Eqz);
  PopResultToRegister(dst);
}

void LiftoffAssembler::emit_i64_set_cond(Condition cond, Register dst,
                                         LiftoffRegister lhs,
                                         LiftoffRegister rhs) {
  if (cond == kEqual || cond == kNotEqual) {
    PushRegisterLocal(lhs.low_gp());
    PushRegisterLocal(rhs.low_gp());
    emit_op(WasmByte::kI32Xor);
    PushRegisterLocal(lhs.high_gp());
    PushRegisterLocal(rhs.high_gp());
    emit_op(WasmByte::kI32Xor);
    emit_op(WasmByte::kI32Or);
    if (cond == kEqual) {
      emit_op(WasmByte::kI32Eqz);
    } else {
      I32Const(0);
      emit_op(WasmByte::kI32Ne);
    }
    PopResultToRegister(dst);
    return;
  }
  liftoff::PushI64(this, lhs);
  liftoff::PushI64(this, rhs);
  emit_op(liftoff::I64CompareOp(cond));
  PopResultToRegister(dst);
}

void LiftoffAssembler::emit_f32_set_cond(Condition cond, Register dst,
                                         DoubleRegister lhs,
                                         DoubleRegister rhs) {
  liftoff::PushF32(this, lhs);
  liftoff::PushF32(this, rhs);
  emit_op(liftoff::FloatCompareOp(cond, true));
  PopResultToRegister(dst);
}

void LiftoffAssembler::emit_f64_set_cond(Condition cond, Register dst,
                                         DoubleRegister lhs,
                                         DoubleRegister rhs) {
  PushDoubleRegisterLocal(lhs);
  PushDoubleRegisterLocal(rhs);
  emit_op(liftoff::FloatCompareOp(cond, false));
  PopResultToRegister(dst);
}

bool LiftoffAssembler::emit_select(LiftoffRegister dst, Register condition,
                                   LiftoffRegister true_value,
                                   LiftoffRegister false_value,
                                   ValueKind kind) {
  switch (kind) {
    case kI32:
    case kRef:
    case kRefNull:
      PushRegisterLocal(true_value.gp());
      PushRegisterLocal(false_value.gp());
      PushRegisterLocal(condition);
      emit_op(WasmByte::kSelect);
      PopResultToRegister(dst.gp());
      return true;
    case kI64:
      PushRegisterLocal(true_value.low_gp());
      PushRegisterLocal(false_value.low_gp());
      PushRegisterLocal(condition);
      emit_op(WasmByte::kSelect);
      PushRegisterLocal(true_value.high_gp());
      PushRegisterLocal(false_value.high_gp());
      PushRegisterLocal(condition);
      emit_op(WasmByte::kSelect);
      PopResultToRegister(dst.high_gp());
      PopResultToRegister(dst.low_gp());
      return true;
    case kF32:
    case kF64:
      PushDoubleRegisterLocal(true_value.fp());
      PushDoubleRegisterLocal(false_value.fp());
      PushRegisterLocal(condition);
      emit_op(WasmByte::kSelect);
      PopResultToDoubleRegister(dst.fp());
      return true;
    case kS128:
      PushSimd128RegisterLocal(true_value.fp());
      PushSimd128RegisterLocal(false_value.fp());
      PushRegisterLocal(condition);
      emit_op(WasmByte::kSelect);
      PopResultToSimd128Register(dst.fp());
      return true;
    default:
      UNREACHABLE();
  }
}

void LiftoffAssembler::emit_smi_check(Register obj, Label* target,
                                      SmiCheckMode mode,
                                      const FreezeCacheState& frozen) {
  PushRegisterLocal(obj);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  if (mode == kJumpOnSmi) emit_op(WasmByte::kI32Eqz);
  BranchIf(target);
}

void LiftoffAssembler::emit_inc_i32_at(Address address) {
  PointerConst(address);
  PointerConst(address);
  MemOp(WasmByte::kI32Load, 2, 0);
  I32Const(1);
  emit_op(WasmByte::kI32Add);
  MemOp(WasmByte::kI32Store, 2, 0);
}

void LiftoffAssembler::StackCheck(Label* ool_code) {
  PushRegisterLocal(kStackPointerRegister);
  LoadWord(liftoff::kScratchGp, kRootRegister, IsolateData::jslimit_offset());
  PushRegisterLocal(liftoff::kScratchGp);
  emit_op(kWasmPointerOps.less_equal_unsigned);
  PushHostStackAvailable();
  emit_op(WasmByte::kI32Eqz);
  emit_op(WasmByte::kI32Or);
  BranchIfUnlikely(ool_code);
}

void LiftoffAssembler::AssertUnreachable(AbortReason reason) {
  if (v8_flags.debug_code) Abort(reason);
  Trap();
}

void LiftoffAssembler::PushRegisters(LiftoffRegList regs) {
  LiftoffRegList gp_regs = regs & kGpCacheRegList;
  LiftoffRegList fp_regs = regs & kFpCacheRegList;
  const int num_gp_regs = gp_regs.GetNumRegsSet();
  const int num_fp_regs = fp_regs.GetNumRegsSet();
  const int fp_slot_size =
      uses_simd128_registers() ? (kDoubleSize + kSimd128Size) : kDoubleSize;
  const int total_bytes =
      num_gp_regs * kSystemPointerSize + num_fp_regs * fp_slot_size;
  if (total_bytes == 0) return;
  SubImm(kStackPointerRegister, kStackPointerRegister, total_bytes);
  int gp_offset = total_bytes;
  while (!gp_regs.is_empty()) {
    LiftoffRegister reg = gp_regs.GetFirstRegSet();
    gp_offset -= kSystemPointerSize;
    StoreWord(kStackPointerRegister, gp_offset, reg.gp());
    gp_regs.clear(reg);
  }
  int fp_offset = 0;
  while (!fp_regs.is_empty()) {
    LiftoffRegister reg = fp_regs.GetFirstRegSet();
    liftoff::StoreToMemory(this, kStackPointerRegister, fp_offset, reg, kF64,
                           liftoff::kFrameSlotAlignLog2);
    if (fp_slot_size != kDoubleSize) {
      liftoff::StoreToMemory(this, kStackPointerRegister,
                             fp_offset + kDoubleSize, reg, kS128,
                             liftoff::kFrameSlotAlignLog2);
    }
    fp_regs.clear(reg);
    fp_offset += fp_slot_size;
  }
}

void LiftoffAssembler::PopRegisters(LiftoffRegList regs) {
  LiftoffRegList gp_regs = regs & kGpCacheRegList;
  LiftoffRegList fp_regs = regs & kFpCacheRegList;
  const int num_gp_regs = gp_regs.GetNumRegsSet();
  const int num_fp_regs = fp_regs.GetNumRegsSet();
  const int fp_slot_size =
      uses_simd128_registers() ? (kDoubleSize + kSimd128Size) : kDoubleSize;
  const int total_bytes =
      num_gp_regs * kSystemPointerSize + num_fp_regs * fp_slot_size;
  if (total_bytes == 0) return;
  int fp_offset = 0;
  while (!fp_regs.is_empty()) {
    LiftoffRegister reg = fp_regs.GetFirstRegSet();
    liftoff::LoadFromMemory(this, reg, kStackPointerRegister, fp_offset, kF64,
                            liftoff::kFrameSlotAlignLog2);
    if (fp_slot_size != kDoubleSize) {
      liftoff::LoadFromMemory(this, reg, kStackPointerRegister,
                              fp_offset + kDoubleSize, kS128,
                              liftoff::kFrameSlotAlignLog2);
    }
    fp_regs.clear(reg);
    fp_offset += fp_slot_size;
  }
  int gp_offset = total_bytes;
  while (!gp_regs.is_empty()) {
    LiftoffRegister reg = gp_regs.GetFirstRegSet();
    gp_offset -= kSystemPointerSize;
    LoadWord(reg.gp(), kStackPointerRegister, gp_offset);
    gp_regs.clear(reg);
  }
  AddImm(kStackPointerRegister, kStackPointerRegister, total_bytes);
}

void LiftoffAssembler::RecordSpillsInSafepoint(
    SafepointTableBuilder::Safepoint& safepoint, LiftoffRegList all_spills,
    LiftoffRegList ref_spills, int spill_offset) {
  LiftoffRegList fp_spills = all_spills & kFpCacheRegList;
  const int fp_slot_size =
      uses_simd128_registers() ? (kDoubleSize + kSimd128Size) : kDoubleSize;
  int spill_space_size = fp_spills.GetNumRegsSet() * fp_slot_size;
  LiftoffRegList gp_spills = all_spills & kGpCacheRegList;
  while (!gp_spills.is_empty()) {
    LiftoffRegister reg = gp_spills.GetFirstRegSet();
    if (ref_spills.has(reg)) {
      safepoint.DefineTaggedStackSlot(spill_offset);
    }
    gp_spills.clear(reg);
    ++spill_offset;
    spill_space_size += kSystemPointerSize;
  }
  RecordOolSpillSpaceSize(spill_space_size);
}

void LiftoffAssembler::DropStackSlotsAndRet(uint32_t num_stack_slots) {
  if (num_stack_slots != 0) {
    AddImm(kStackPointerRegister, kStackPointerRegister,
           static_cast<int32_t>(num_stack_slots * kSystemPointerSize));
  }
  const liftoff::ReturnRegisterMask mask =
      liftoff::ReturnRegisterMask::FromDescriptor(function_descriptor_);
  if (mask.gp1) {
    PushRegisterLocal(kReturnRegister1);
    GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  }
  if (mask.fp0) {
    PushDoubleRegisterLocal(kFpReturnRegisters[0]);
    GlobalSet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  }
  if (mask.fp1) {
    PushDoubleRegisterLocal(kFpReturnRegisters[1]);
    GlobalSet(wasm_builtin_abi::kFPReturn1GlobalIndex);
  }
  if (mask.gp0) {
    PushRegisterLocal(kReturnRegister0);
  } else {
    PointerConst(0);
  }
  Return();
}

void LiftoffAssembler::CallCWithStackBuffer(
    const std::initializer_list<VarState> args, const LiftoffRegister* rets,
    ValueKind return_kind, ValueKind out_argument_kind, int stack_bytes,
    ExternalReference ext_ref) {
  SubImm(kStackPointerRegister, kStackPointerRegister, stack_bytes);

  int arg_offset = 0;
  for (const VarState& arg : args) {
    if (arg.is_reg()) {
      liftoff::StoreToMemory(this, kStackPointerRegister, arg_offset, arg.reg(),
                             arg.kind(), liftoff::kFrameSlotAlignLog2);
    } else if (arg.is_const()) {
      DCHECK_EQ(kI32, arg.kind());
      PushRegisterLocal(kStackPointerRegister);
      I32Const(arg.i32_const());
      MemOp(WasmByte::kI32Store, liftoff::kFrameSlotAlignLog2,
            static_cast<uint32_t>(arg_offset));
    } else {
      for (int word = 0; word < value_kind_size(arg.kind());
           word += kSystemPointerSize) {
        liftoff::CopyWord(this, kStackPointerRegister, arg_offset + word,
                          kFramePointerRegister, -arg.offset() + word);
      }
    }
    arg_offset += value_kind_size(arg.kind());
  }
  DCHECK_LE(arg_offset, stack_bytes);

  PushRegisterLocal(kStackPointerRegister);
  liftoff::CallCFunctionOnStack(this, ext_ref,
                                liftoff::CCallTypeIndex(1, return_kind));

  const LiftoffRegister* next_result_reg = rets;
  if (return_kind != kVoid) {
    DCHECK_EQ(kI32, return_kind);
    PopResultToRegister(next_result_reg->gp());
    ++next_result_reg;
  }
  if (out_argument_kind != kVoid) {
    liftoff::LoadFromMemory(this, *next_result_reg, kStackPointerRegister, 0,
                            out_argument_kind, liftoff::kFrameSlotAlignLog2);
  }
  AddImm(kStackPointerRegister, kStackPointerRegister, stack_bytes);
}

void LiftoffAssembler::CallC(const std::initializer_list<VarState> args,
                             ValueKind return_kind, ExternalReference ext_ref) {
  int num_args = 0;
  for (const VarState& arg : args) {
    DCHECK(arg.kind() == kI32 || is_reference(arg.kind()));
    if (arg.is_reg()) {
      PushRegisterLocal(arg.reg().gp());
    } else if (arg.is_const()) {
      I32Const(arg.i32_const());
    } else {
      DCHECK(arg.is_stack());
      LoadFullPointer(liftoff::kScratchGp, kFramePointerRegister,
                      -arg.offset());
      PushRegisterLocal(liftoff::kScratchGp);
    }
    ++num_args;
  }
  liftoff::CallCFunctionOnStack(this, ext_ref,
                                liftoff::CCallTypeIndex(num_args, return_kind));
  if (return_kind != kVoid) PopResultToRegister(kReturnRegister0);
}

void LiftoffAssembler::CallNativeWasmCode(Address addr) {
  RecordCallSiteHandler();
  const int return_address = PublishReturnAddress();
  const compiler::CallDescriptor* call_descriptor = pending_call_descriptor_;
  pending_call_descriptor_ = nullptr;
  PointerConstRelocated(addr, RelocInfo::WASM_CALL);
  liftoff::CallCodeOnStack(this, return_address, call_descriptor);
}

void LiftoffAssembler::TailCallNativeWasmCode(Address addr) {
  pending_call_descriptor_ = nullptr;
  PointerConstRelocated(addr, RelocInfo::WASM_CALL);
  liftoff::TailCallCodeOnStack(this);
}

void LiftoffAssembler::CallIndirect(compiler::CallDescriptor* call_descriptor,
                                    Register target) {
  DCHECK(target.is_valid());
  pending_call_descriptor_ = nullptr;
  RecordCallSiteHandler();
  const int return_address = PublishReturnAddress();
  liftoff::PushCodePointerTableEntry(this, target);
  liftoff::CallCodeOnStack(this, return_address, call_descriptor);
}

void LiftoffAssembler::TailCallIndirect(
    compiler::CallDescriptor* call_descriptor, Register target) {
  DCHECK(target.is_valid());
  pending_call_descriptor_ = nullptr;
  liftoff::PushCodePointerTableEntry(this, target);
  liftoff::TailCallCodeOnStack(this);
}

void LiftoffAssembler::CallBuiltin(Builtin builtin) {
  if (label_dispatch_active()) RecordCallSiteHandler();
  const int return_address = PublishReturnAddress();
  liftoff::CallBuiltinOnStack(this, builtin, return_address);
}

void LiftoffAssembler::AllocateStackSlot(Register addr, uint32_t size) {
  SubImm(kStackPointerRegister, kStackPointerRegister,
         static_cast<int32_t>(size));
  MacroAssembler::Move(addr, kStackPointerRegister);
}

void LiftoffAssembler::DeallocateStackSlot(uint32_t size) {
  AddImm(kStackPointerRegister, kStackPointerRegister,
         static_cast<int32_t>(size));
}

bool LiftoffAssembler::supports_f16_mem_access() { return false; }

void LiftoffAssembler::LoadTransform(LiftoffRegister dst, Register src_addr,
                                     Register offset_reg, uintptr_t offset_imm,
                                     LoadType type,
                                     LoadTransformationKind transform,
                                     uint32_t* trapping_load_pc,
                                     bool i64_offset) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, src_addr, offset_reg, offset_imm);
  *trapping_load_pc = pc_offset();
  const MachineType memtype = type.mem_type();
  WasmOpcode opcode;
  if (transform == LoadTransformationKind::kExtend) {
    if (memtype == MachineType::Int8()) {
      opcode = kExprS128Load8x8S;
    } else if (memtype == MachineType::Uint8()) {
      opcode = kExprS128Load8x8U;
    } else if (memtype == MachineType::Int16()) {
      opcode = kExprS128Load16x4S;
    } else if (memtype == MachineType::Uint16()) {
      opcode = kExprS128Load16x4U;
    } else if (memtype == MachineType::Int32()) {
      opcode = kExprS128Load32x2S;
    } else {
      DCHECK_EQ(MachineType::Uint32(), memtype);
      opcode = kExprS128Load32x2U;
    }
  } else if (transform == LoadTransformationKind::kZeroExtend) {
    if (memtype == MachineType::Int32()) {
      opcode = kExprS128Load32Zero;
    } else {
      DCHECK_EQ(MachineType::Int64(), memtype);
      opcode = kExprS128Load64Zero;
    }
  } else {
    DCHECK_EQ(LoadTransformationKind::kSplat, transform);
    if (memtype == MachineType::Int8()) {
      opcode = kExprS128Load8Splat;
    } else if (memtype == MachineType::Int16()) {
      opcode = kExprS128Load16Splat;
    } else if (memtype == MachineType::Int32()) {
      opcode = kExprS128Load32Splat;
    } else {
      DCHECK_EQ(MachineType::Int64(), memtype);
      opcode = kExprS128Load64Splat;
    }
  }
  SimdMemOp(liftoff::SimdIndex(opcode), liftoff::kGuestMemoryAlignLog2, memarg);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::LoadLane(LiftoffRegister dst, LiftoffRegister src,
                                Register addr, Register offset_reg,
                                uintptr_t offset_imm, LoadType type,
                                uint8_t laneidx, uint32_t* trapping_load_pc,
                                bool i64_offset) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, addr, offset_reg, offset_imm);
  PushSimd128RegisterLocal(src.fp());
  const MachineType mem_type = type.mem_type();
  WasmOpcode opcode;
  if (mem_type == MachineType::Int8()) {
    opcode = kExprS128Load8Lane;
  } else if (mem_type == MachineType::Int16()) {
    opcode = kExprS128Load16Lane;
  } else if (mem_type == MachineType::Int32()) {
    opcode = kExprS128Load32Lane;
  } else {
    DCHECK_EQ(MachineType::Int64(), mem_type);
    opcode = kExprS128Load64Lane;
  }
  if (trapping_load_pc) *trapping_load_pc = pc_offset();
  SimdMemLaneOp(liftoff::SimdIndex(opcode), liftoff::kGuestMemoryAlignLog2,
                memarg, laneidx);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::StoreLane(Register dst, Register offset,
                                 uintptr_t offset_imm, LiftoffRegister src,
                                 StoreType type, uint8_t lane,
                                 uint32_t* trapping_store_pc, bool i64_offset) {
  const uint32_t memarg =
      liftoff::PushMemoryAddress(this, dst, offset, offset_imm);
  PushSimd128RegisterLocal(src.fp());
  const MachineRepresentation rep = type.mem_rep();
  WasmOpcode opcode;
  if (rep == MachineRepresentation::kWord8) {
    opcode = kExprS128Store8Lane;
  } else if (rep == MachineRepresentation::kWord16) {
    opcode = kExprS128Store16Lane;
  } else if (rep == MachineRepresentation::kWord32) {
    opcode = kExprS128Store32Lane;
  } else {
    DCHECK_EQ(MachineRepresentation::kWord64, rep);
    opcode = kExprS128Store64Lane;
  }
  if (trapping_store_pc) *trapping_store_pc = pc_offset();
  SimdMemLaneOp(liftoff::SimdIndex(opcode), liftoff::kGuestMemoryAlignLog2,
                memarg, lane);
}

void LiftoffAssembler::emit_i8x16_shuffle(LiftoffRegister dst,
                                          LiftoffRegister lhs,
                                          LiftoffRegister rhs,
                                          const uint8_t shuffle[16],
                                          bool is_swizzle) {
  PushSimd128RegisterLocal(lhs.fp());
  PushSimd128RegisterLocal(rhs.fp());
  SimdShuffle(shuffle);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i8x16_swizzle(LiftoffRegister dst,
                                          LiftoffRegister lhs,
                                          LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16Swizzle, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_relaxed_swizzle(LiftoffRegister dst,
                                                  LiftoffRegister lhs,
                                                  LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16RelaxedSwizzle, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_relaxed_trunc_f32x4_s(LiftoffRegister dst,
                                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4RelaxedTruncF32x4S, dst, src);
}

void LiftoffAssembler::emit_i32x4_relaxed_trunc_f32x4_u(LiftoffRegister dst,
                                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4RelaxedTruncF32x4U, dst, src);
}

void LiftoffAssembler::emit_i32x4_relaxed_trunc_f64x2_s_zero(
    LiftoffRegister dst, LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4RelaxedTruncF64x2SZero, dst, src);
}

void LiftoffAssembler::emit_i32x4_relaxed_trunc_f64x2_u_zero(
    LiftoffRegister dst, LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4RelaxedTruncF64x2UZero, dst, src);
}

void LiftoffAssembler::emit_s128_relaxed_laneselect(LiftoffRegister dst,
                                                    LiftoffRegister src1,
                                                    LiftoffRegister src2,
                                                    LiftoffRegister mask,
                                                    int lane_width) {
  WasmOpcode opcode;
  switch (lane_width) {
    case 8:
      opcode = kExprI8x16RelaxedLaneSelect;
      break;
    case 16:
      opcode = kExprI16x8RelaxedLaneSelect;
      break;
    case 32:
      opcode = kExprI32x4RelaxedLaneSelect;
      break;
    case 64:
      opcode = kExprI64x2RelaxedLaneSelect;
      break;
    default:
      UNREACHABLE();
  }
  liftoff::EmitSimdTernop(this, opcode, dst, src1, src2, mask);
}

void LiftoffAssembler::emit_i8x16_popcnt(LiftoffRegister dst,
                                         LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI8x16Popcnt, dst, src);
}

void LiftoffAssembler::emit_i8x16_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  PushRegisterLocal(src.gp());
  SimdOp(liftoff::SimdIndex(kExprI8x16Splat));
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i16x8_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  PushRegisterLocal(src.gp());
  SimdOp(liftoff::SimdIndex(kExprI16x8Splat));
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i32x4_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  PushRegisterLocal(src.gp());
  SimdOp(liftoff::SimdIndex(kExprI32x4Splat));
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i64x2_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::PushI64(this, src);
  SimdOp(liftoff::SimdIndex(kExprI64x2Splat));
  PopResultToSimd128Register(dst.fp());
}

bool LiftoffAssembler::emit_f16x8_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  return false;
}

void LiftoffAssembler::emit_f32x4_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::PushF32(this, src.fp());
  SimdOp(liftoff::SimdIndex(kExprF32x4Splat));
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_f64x2_splat(LiftoffRegister dst,
                                        LiftoffRegister src) {
  PushDoubleRegisterLocal(src.fp());
  SimdOp(liftoff::SimdIndex(kExprF64x2Splat));
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i8x16_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_gt_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16GtS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_gt_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16GtU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_ge_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16GeS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_ge_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16GeU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_gt_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8GtS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_gt_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8GtU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_ge_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8GeS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_ge_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8GeU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_gt_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4GtS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_gt_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4GtU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_ge_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4GeS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_ge_u(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4GeU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_gt_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2GtS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_ge_s(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2GeS, dst, lhs, rhs);
}

bool LiftoffAssembler::emit_f16x8_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_lt(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_le(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  return false;
}

void LiftoffAssembler::emit_f32x4_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_lt(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Lt, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_le(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Le, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_eq(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Eq, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_ne(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Ne, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_lt(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Lt, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_le(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Le, dst, lhs, rhs);
}

void LiftoffAssembler::emit_s128_const(LiftoffRegister dst,
                                       const uint8_t imms[16]) {
  V128Const(imms);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_s128_not(LiftoffRegister dst, LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprS128Not, dst, src);
}

void LiftoffAssembler::emit_s128_and(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprS128And, dst, lhs, rhs);
}

void LiftoffAssembler::emit_s128_or(LiftoffRegister dst, LiftoffRegister lhs,
                                    LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprS128Or, dst, lhs, rhs);
}

void LiftoffAssembler::emit_s128_xor(LiftoffRegister dst, LiftoffRegister lhs,
                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprS128Xor, dst, lhs, rhs);
}

void LiftoffAssembler::emit_s128_select(LiftoffRegister dst,
                                        LiftoffRegister src1,
                                        LiftoffRegister src2,
                                        LiftoffRegister mask) {
  liftoff::EmitSimdTernop(this, kExprS128Select, dst, src1, src2, mask);
}

void LiftoffAssembler::emit_i8x16_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI8x16Neg, dst, src);
}

void LiftoffAssembler::emit_v128_anytrue(LiftoffRegister dst,
                                         LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprV128AnyTrue, dst, src);
}

void LiftoffAssembler::emit_i8x16_alltrue(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI8x16AllTrue, dst, src);
}

void LiftoffAssembler::emit_i8x16_bitmask(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI8x16BitMask, dst, src);
}

void LiftoffAssembler::emit_i8x16_shl(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI8x16Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_shli(LiftoffRegister dst, LiftoffRegister lhs,
                                       int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI8x16Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_shr_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI8x16ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_shri_s(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI8x16ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_shr_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI8x16ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_shri_u(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI8x16ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_add_sat_s(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16AddSatS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_add_sat_u(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16AddSatU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_sub_sat_s(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16SubSatS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_sub_sat_u(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16SubSatU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_min_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16MinS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_min_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16MinU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_max_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16MaxS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_max_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16MaxU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8Neg, dst, src);
}

void LiftoffAssembler::emit_i16x8_alltrue(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI16x8AllTrue, dst, src);
}

void LiftoffAssembler::emit_i16x8_bitmask(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI16x8BitMask, dst, src);
}

void LiftoffAssembler::emit_i16x8_shl(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI16x8Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_shli(LiftoffRegister dst, LiftoffRegister lhs,
                                       int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI16x8Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_shr_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI16x8ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_shri_s(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI16x8ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_shr_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI16x8ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_shri_u(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI16x8ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_add_sat_s(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8AddSatS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_add_sat_u(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8AddSatU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_sub_sat_s(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8SubSatS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_sub_sat_u(LiftoffRegister dst,
                                            LiftoffRegister lhs,
                                            LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8SubSatU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_min_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8MinS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_min_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8MinU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_max_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8MaxS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_max_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8MaxU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_extadd_pairwise_i8x16_s(LiftoffRegister dst,
                                                          LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8ExtAddPairwiseI8x16S, dst, src);
}

void LiftoffAssembler::emit_i16x8_extadd_pairwise_i8x16_u(LiftoffRegister dst,
                                                          LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8ExtAddPairwiseI8x16U, dst, src);
}

void LiftoffAssembler::emit_i16x8_extmul_low_i8x16_s(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8ExtMulLowI8x16S, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_extmul_low_i8x16_u(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8ExtMulLowI8x16U, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_extmul_high_i8x16_s(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8ExtMulHighI8x16S, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_extmul_high_i8x16_u(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8ExtMulHighI8x16U, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_q15mulr_sat_s(LiftoffRegister dst,
                                                LiftoffRegister src1,
                                                LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8Q15MulRSatS, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_relaxed_q15mulr_s(LiftoffRegister dst,
                                                    LiftoffRegister src1,
                                                    LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8RelaxedQ15MulRS, dst, src1, src2);
}

void LiftoffAssembler::emit_i16x8_dot_i8x16_i7x16_s(LiftoffRegister dst,
                                                    LiftoffRegister src1,
                                                    LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI16x8DotI8x16I7x16S, dst, src1, src2);
}

void LiftoffAssembler::emit_i32x4_dot_i8x16_i7x16_add_s(LiftoffRegister dst,
                                                        LiftoffRegister src1,
                                                        LiftoffRegister src2,
                                                        LiftoffRegister acc) {
  liftoff::EmitSimdTernop(this, kExprI32x4DotI8x16I7x16AddS, dst, src1, src2,
                          acc);
}

void LiftoffAssembler::emit_i32x4_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4Neg, dst, src);
}

void LiftoffAssembler::emit_i32x4_alltrue(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI32x4AllTrue, dst, src);
}

void LiftoffAssembler::emit_i32x4_bitmask(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI32x4BitMask, dst, src);
}

void LiftoffAssembler::emit_i32x4_shl(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI32x4Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_shli(LiftoffRegister dst, LiftoffRegister lhs,
                                       int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI32x4Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_shr_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI32x4ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_shri_s(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI32x4ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_shr_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI32x4ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_shri_u(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI32x4ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_min_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4MinS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_min_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4MinU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_max_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4MaxS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_max_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4MaxU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_dot_i16x8_s(LiftoffRegister dst,
                                              LiftoffRegister lhs,
                                              LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI32x4DotI16x8S, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i32x4_extadd_pairwise_i16x8_s(LiftoffRegister dst,
                                                          LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4ExtAddPairwiseI16x8S, dst, src);
}

void LiftoffAssembler::emit_i32x4_extadd_pairwise_i16x8_u(LiftoffRegister dst,
                                                          LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4ExtAddPairwiseI16x8U, dst, src);
}

void LiftoffAssembler::emit_i32x4_extmul_low_i16x8_s(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI32x4ExtMulLowI16x8S, dst, src1, src2);
}

void LiftoffAssembler::emit_i32x4_extmul_low_i16x8_u(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI32x4ExtMulLowI16x8U, dst, src1, src2);
}

void LiftoffAssembler::emit_i32x4_extmul_high_i16x8_s(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI32x4ExtMulHighI16x8S, dst, src1, src2);
}

void LiftoffAssembler::emit_i32x4_extmul_high_i16x8_u(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI32x4ExtMulHighI16x8U, dst, src1, src2);
}

void LiftoffAssembler::emit_i64x2_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2Neg, dst, src);
}

void LiftoffAssembler::emit_i64x2_alltrue(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI64x2AllTrue, dst, src);
}

void LiftoffAssembler::emit_i64x2_shl(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI64x2Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_shli(LiftoffRegister dst, LiftoffRegister lhs,
                                       int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI64x2Shl, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_shr_s(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI64x2ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_shri_s(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI64x2ShrS, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_shr_u(LiftoffRegister dst,
                                        LiftoffRegister lhs,
                                        LiftoffRegister rhs) {
  liftoff::EmitSimdShift(this, kExprI64x2ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_shri_u(LiftoffRegister dst,
                                         LiftoffRegister lhs, int32_t rhs) {
  liftoff::EmitSimdShiftImm(this, kExprI64x2ShrU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI64x2Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i64x2_extmul_low_i32x4_s(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI64x2ExtMulLowI32x4S, dst, src1, src2);
}

void LiftoffAssembler::emit_i64x2_extmul_low_i32x4_u(LiftoffRegister dst,
                                                     LiftoffRegister src1,
                                                     LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI64x2ExtMulLowI32x4U, dst, src1, src2);
}

void LiftoffAssembler::emit_i64x2_extmul_high_i32x4_s(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI64x2ExtMulHighI32x4S, dst, src1, src2);
}

void LiftoffAssembler::emit_i64x2_extmul_high_i32x4_u(LiftoffRegister dst,
                                                      LiftoffRegister src1,
                                                      LiftoffRegister src2) {
  liftoff::EmitSimdBinop(this, kExprI64x2ExtMulHighI32x4U, dst, src1, src2);
}

void LiftoffAssembler::emit_i64x2_bitmask(LiftoffRegister dst,
                                          LiftoffRegister src) {
  liftoff::EmitSimdToI32(this, kExprI64x2BitMask, dst, src);
}

void LiftoffAssembler::emit_i64x2_sconvert_i32x4_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2SConvertI32x4Low, dst, src);
}

void LiftoffAssembler::emit_i64x2_sconvert_i32x4_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2SConvertI32x4High, dst, src);
}

void LiftoffAssembler::emit_i64x2_uconvert_i32x4_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2UConvertI32x4Low, dst, src);
}

void LiftoffAssembler::emit_i64x2_uconvert_i32x4_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2UConvertI32x4High, dst, src);
}

bool LiftoffAssembler::emit_f16x8_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_sqrt(LiftoffRegister dst,
                                       LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_ceil(LiftoffRegister dst,
                                       LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_floor(LiftoffRegister dst,
                                        LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_trunc(LiftoffRegister dst,
                                        LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_nearest_int(LiftoffRegister dst,
                                              LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_div(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_min(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_max(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_pmin(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_pmax(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  return false;
}

void LiftoffAssembler::emit_f32x4_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Abs, dst, src);
}

void LiftoffAssembler::emit_f32x4_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Neg, dst, src);
}

void LiftoffAssembler::emit_f32x4_sqrt(LiftoffRegister dst,
                                       LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Sqrt, dst, src);
}

bool LiftoffAssembler::emit_f32x4_ceil(LiftoffRegister dst,
                                       LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Ceil, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32x4_floor(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Floor, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32x4_trunc(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4Trunc, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f32x4_nearest_int(LiftoffRegister dst,
                                              LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4NearestInt, dst, src);
  return true;
}

void LiftoffAssembler::emit_f32x4_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_div(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Div, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_min(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Min, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_max(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Max, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_pmin(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Pmin, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_pmax(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4Pmax, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_relaxed_min(LiftoffRegister dst,
                                              LiftoffRegister lhs,
                                              LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4RelaxedMin, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f32x4_relaxed_max(LiftoffRegister dst,
                                              LiftoffRegister lhs,
                                              LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF32x4RelaxedMax, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Abs, dst, src);
}

void LiftoffAssembler::emit_f64x2_neg(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Neg, dst, src);
}

void LiftoffAssembler::emit_f64x2_sqrt(LiftoffRegister dst,
                                       LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Sqrt, dst, src);
}

bool LiftoffAssembler::emit_f64x2_ceil(LiftoffRegister dst,
                                       LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Ceil, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64x2_floor(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Floor, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64x2_trunc(LiftoffRegister dst,
                                        LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2Trunc, dst, src);
  return true;
}

bool LiftoffAssembler::emit_f64x2_nearest_int(LiftoffRegister dst,
                                              LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2NearestInt, dst, src);
  return true;
}

void LiftoffAssembler::emit_f64x2_add(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Add, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_sub(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Sub, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_mul(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Mul, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_div(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Div, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_min(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Min, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_max(LiftoffRegister dst, LiftoffRegister lhs,
                                      LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Max, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_pmin(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Pmin, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_pmax(LiftoffRegister dst, LiftoffRegister lhs,
                                       LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2Pmax, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_relaxed_min(LiftoffRegister dst,
                                              LiftoffRegister lhs,
                                              LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2RelaxedMin, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_relaxed_max(LiftoffRegister dst,
                                              LiftoffRegister lhs,
                                              LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprF64x2RelaxedMax, dst, lhs, rhs);
}

void LiftoffAssembler::emit_f64x2_convert_low_i32x4_s(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2ConvertLowI32x4S, dst, src);
}

void LiftoffAssembler::emit_f64x2_convert_low_i32x4_u(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2ConvertLowI32x4U, dst, src);
}

void LiftoffAssembler::emit_i32x4_trunc_sat_f64x2_s_zero(LiftoffRegister dst,
                                                         LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4TruncSatF64x2SZero, dst, src);
}

void LiftoffAssembler::emit_i32x4_trunc_sat_f64x2_u_zero(LiftoffRegister dst,
                                                         LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4TruncSatF64x2UZero, dst, src);
}

void LiftoffAssembler::emit_f32x4_demote_f64x2_zero(LiftoffRegister dst,
                                                    LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4DemoteF64x2Zero, dst, src);
}

void LiftoffAssembler::emit_f64x2_promote_low_f32x4(LiftoffRegister dst,
                                                    LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF64x2PromoteLowF32x4, dst, src);
}

void LiftoffAssembler::emit_i32x4_sconvert_f32x4(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4SConvertF32x4, dst, src);
}

void LiftoffAssembler::emit_i32x4_uconvert_f32x4(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4UConvertF32x4, dst, src);
}

void LiftoffAssembler::emit_f32x4_sconvert_i32x4(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4SConvertI32x4, dst, src);
}

void LiftoffAssembler::emit_f32x4_uconvert_i32x4(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprF32x4UConvertI32x4, dst, src);
}

bool LiftoffAssembler::emit_f16x8_demote_f32x4_zero(LiftoffRegister dst,
                                                    LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_demote_f64x2_zero(LiftoffRegister dst,
                                                    LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f32x4_promote_low_f16x8(LiftoffRegister dst,
                                                    LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_i16x8_sconvert_f16x8(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_i16x8_uconvert_f16x8(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_sconvert_i16x8(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_uconvert_i16x8(LiftoffRegister dst,
                                                 LiftoffRegister src) {
  return false;
}

void LiftoffAssembler::emit_i8x16_sconvert_i16x8(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16SConvertI16x8, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_uconvert_i16x8(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16UConvertI16x8, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_sconvert_i32x4(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8SConvertI32x4, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_uconvert_i32x4(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8UConvertI32x4, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_sconvert_i8x16_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8SConvertI8x16Low, dst, src);
}

void LiftoffAssembler::emit_i16x8_sconvert_i8x16_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8SConvertI8x16High, dst, src);
}

void LiftoffAssembler::emit_i16x8_uconvert_i8x16_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8UConvertI8x16Low, dst, src);
}

void LiftoffAssembler::emit_i16x8_uconvert_i8x16_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8UConvertI8x16High, dst, src);
}

void LiftoffAssembler::emit_i32x4_sconvert_i16x8_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4SConvertI16x8Low, dst, src);
}

void LiftoffAssembler::emit_i32x4_sconvert_i16x8_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4SConvertI16x8High, dst, src);
}

void LiftoffAssembler::emit_i32x4_uconvert_i16x8_low(LiftoffRegister dst,
                                                     LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4UConvertI16x8Low, dst, src);
}

void LiftoffAssembler::emit_i32x4_uconvert_i16x8_high(LiftoffRegister dst,
                                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4UConvertI16x8High, dst, src);
}

void LiftoffAssembler::emit_s128_and_not(LiftoffRegister dst,
                                         LiftoffRegister lhs,
                                         LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprS128AndNot, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_rounding_average_u(LiftoffRegister dst,
                                                     LiftoffRegister lhs,
                                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI8x16RoundingAverageU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i16x8_rounding_average_u(LiftoffRegister dst,
                                                     LiftoffRegister lhs,
                                                     LiftoffRegister rhs) {
  liftoff::EmitSimdBinop(this, kExprI16x8RoundingAverageU, dst, lhs, rhs);
}

void LiftoffAssembler::emit_i8x16_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI8x16Abs, dst, src);
}

void LiftoffAssembler::emit_i16x8_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI16x8Abs, dst, src);
}

void LiftoffAssembler::emit_i32x4_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI32x4Abs, dst, src);
}

void LiftoffAssembler::emit_i64x2_abs(LiftoffRegister dst,
                                      LiftoffRegister src) {
  liftoff::EmitSimdUnop(this, kExprI64x2Abs, dst, src);
}

void LiftoffAssembler::emit_i8x16_extract_lane_s(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI8x16ExtractLaneS), imm_lane_idx);
  PopResultToRegister(dst.gp());
}

void LiftoffAssembler::emit_i8x16_extract_lane_u(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI8x16ExtractLaneU), imm_lane_idx);
  PopResultToRegister(dst.gp());
}

void LiftoffAssembler::emit_i16x8_extract_lane_s(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI16x8ExtractLaneS), imm_lane_idx);
  PopResultToRegister(dst.gp());
}

void LiftoffAssembler::emit_i16x8_extract_lane_u(LiftoffRegister dst,
                                                 LiftoffRegister lhs,
                                                 uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI16x8ExtractLaneU), imm_lane_idx);
  PopResultToRegister(dst.gp());
}

void LiftoffAssembler::emit_i32x4_extract_lane(LiftoffRegister dst,
                                               LiftoffRegister lhs,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI32x4ExtractLane), imm_lane_idx);
  PopResultToRegister(dst.gp());
}

void LiftoffAssembler::emit_i64x2_extract_lane(LiftoffRegister dst,
                                               LiftoffRegister lhs,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprI64x2ExtractLane), imm_lane_idx);
  liftoff::PopI64(this, dst);
}

bool LiftoffAssembler::emit_f16x8_extract_lane(LiftoffRegister dst,
                                               LiftoffRegister lhs,
                                               uint8_t imm_lane_idx) {
  return false;
}

void LiftoffAssembler::emit_f32x4_extract_lane(LiftoffRegister dst,
                                               LiftoffRegister lhs,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprF32x4ExtractLane), imm_lane_idx);
  liftoff::PopF32(this, dst.fp());
}

void LiftoffAssembler::emit_f64x2_extract_lane(LiftoffRegister dst,
                                               LiftoffRegister lhs,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(lhs.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprF64x2ExtractLane), imm_lane_idx);
  PopResultToDoubleRegister(dst.fp());
}

void LiftoffAssembler::emit_i8x16_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  PushRegisterLocal(src2.gp());
  SimdLaneOp(liftoff::SimdIndex(kExprI8x16ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i16x8_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  PushRegisterLocal(src2.gp());
  SimdLaneOp(liftoff::SimdIndex(kExprI16x8ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i32x4_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  PushRegisterLocal(src2.gp());
  SimdLaneOp(liftoff::SimdIndex(kExprI32x4ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_i64x2_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  liftoff::PushI64(this, src2);
  SimdLaneOp(liftoff::SimdIndex(kExprI64x2ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

bool LiftoffAssembler::emit_f16x8_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  return false;
}

void LiftoffAssembler::emit_f32x4_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  liftoff::PushF32(this, src2.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprF32x4ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

void LiftoffAssembler::emit_f64x2_replace_lane(LiftoffRegister dst,
                                               LiftoffRegister src1,
                                               LiftoffRegister src2,
                                               uint8_t imm_lane_idx) {
  PushSimd128RegisterLocal(src1.fp());
  PushDoubleRegisterLocal(src2.fp());
  SimdLaneOp(liftoff::SimdIndex(kExprF64x2ReplaceLane), imm_lane_idx);
  PopResultToSimd128Register(dst.fp());
}

bool LiftoffAssembler::emit_f16x8_qfma(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  return false;
}

bool LiftoffAssembler::emit_f16x8_qfms(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  return false;
}

void LiftoffAssembler::emit_f32x4_qfma(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  liftoff::EmitSimdTernop(this, kExprF32x4Qfma, dst, src1, src2, src3);
}

void LiftoffAssembler::emit_f32x4_qfms(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  liftoff::EmitSimdTernop(this, kExprF32x4Qfms, dst, src1, src2, src3);
}

void LiftoffAssembler::emit_f64x2_qfma(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  liftoff::EmitSimdTernop(this, kExprF64x2Qfma, dst, src1, src2, src3);
}

void LiftoffAssembler::emit_f64x2_qfms(LiftoffRegister dst,
                                       LiftoffRegister src1,
                                       LiftoffRegister src2,
                                       LiftoffRegister src3) {
  liftoff::EmitSimdTernop(this, kExprF64x2Qfms, dst, src1, src2, src3);
}

void LiftoffStackSlots::Construct(int param_slots) {
  DCHECK_LT(0, slots_.size());
  SortInPushOrder();
  int last_stack_slot = param_slots;
  for (auto& slot : slots_) {
    const int stack_slot = slot.dst_slot_;
    const int stack_decrement =
        (last_stack_slot - stack_slot) * kSystemPointerSize;
    DCHECK_LT(0, stack_decrement);
    last_stack_slot = stack_slot;
    const LiftoffAssembler::VarState& src = slot.src_;
    DCHECK_LE(SlotSizeInBytes(slot), stack_decrement);
    asm_->SubImm(kStackPointerRegister, kStackPointerRegister, stack_decrement);
    switch (src.loc()) {
      case LiftoffAssembler::VarState::kStack: {
        if (src.kind() == kI64) {
          liftoff::CopyWord(
              asm_, kStackPointerRegister, 0, kFramePointerRegister,
              -slot.src_offset_ + (slot.half_ == kLowWord
                                       ? 0
                                       : LiftoffAssembler::kStackSlotSize / 2));
          break;
        }
        const int size = SlotSizeInBytes(slot);
        for (int word = 0; word < size; word += kSystemPointerSize) {
          liftoff::CopyWord(asm_, kStackPointerRegister, word,
                            kFramePointerRegister, -slot.src_offset_ + word);
        }
        break;
      }
      case LiftoffAssembler::VarState::kRegister: {
        if (src.kind() == kI64) {
          liftoff::StoreToMemory(
              asm_, kStackPointerRegister, 0,
              slot.half_ == kLowWord ? src.reg().low() : src.reg().high(), kI32,
              liftoff::kFrameSlotAlignLog2);
        } else {
          liftoff::StoreToMemory(asm_, kStackPointerRegister, 0, src.reg(),
                                 src.kind(), liftoff::kFrameSlotAlignLog2);
        }
        break;
      }
      case LiftoffAssembler::VarState::kIntConst: {
        asm_->PushRegisterLocal(kStackPointerRegister);
        asm_->I32Const(slot.half_ == kLowWord ? src.i32_const()
                                              : src.i32_const() >> 31);
        asm_->MemOp(WasmByte::kI32Store, liftoff::kFrameSlotAlignLog2, 0);
        break;
      }
    }
  }
}

}  // namespace v8::internal::wasm

#endif  // V8_WASM_BASELINE_WASM_LIFTOFF_ASSEMBLER_WASM_INL_H_
