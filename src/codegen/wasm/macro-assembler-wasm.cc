// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if V8_TARGET_ARCH_WASM

#include <algorithm>
#include <limits>
#include <vector>

#include "src/base/bits.h"
#include "src/base/lazy-instance.h"
#include "src/base/platform/mutex.h"
#include "src/builtins/builtins.h"
#include "src/builtins/constants-table-builder.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/macro-assembler.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#ifndef V8_JITLESS
#include "src/codegen/wasm/code-dispatch-wasm.h"
#endif
#include "src/codegen/wasm/float32-local-wasm.h"
#include "src/deoptimizer/deoptimizer.h"
#include "src/execution/frame-constants.h"
#include "src/execution/isolate.h"
#include "src/heap/memory-chunk.h"
#include "src/numbers/conversions-inl.h"
#include "src/objects/code.h"
#include "src/objects/feedback-vector.h"
#include "src/objects/fixed-array-inl.h"
#include "src/objects/instance-type.h"
#include "src/objects/instruction-stream.h"
#include "src/objects/js-function.h"
#include "src/objects/map.h"
#include "src/objects/smi.h"
#include "src/runtime/runtime.h"
#include "src/sandbox/js-dispatch-table-inl.h"
#include "src/wasm/wasm-code-pointer-table.h"
#if V8_ENABLE_WEBASSEMBLY
#include "src/wasm/wasm-linkage.h"
#endif

#if 0
#include "src/codegen/wasm/macro-assembler-wasm.h"
#endif

namespace v8 {
namespace internal {

namespace {

struct BuiltinHostFrameCosts {
  base::Mutex mutex;
  uint32_t largest_cost = 0;
  Builtin largest = Builtin::kNoBuiltinId;
};

DEFINE_LAZY_LEAKY_OBJECT_GETTER(BuiltinHostFrameCosts, GetBuiltinHostFrameCosts)

}  // namespace

void MacroAssembler::CodeEntry() {
  if (Builtins::IsBuiltinId(builtin())) {
    const Builtins::Kind kind = Builtins::KindOf(builtin());
    if (kind != Builtins::ASM && kind != Builtins::CPP) return;
  }
  EmitUniformPrologue();
}

WasmValType MacroAssembler::VirtualLocalType(uint32_t v) const {
  CHECK_LT(v, kTotalVirtualLocals);
  if (v < kStateLocal) {
    switch (function_abi_kind_) {
      case FunctionAbiKind::kUniform:
      case FunctionAbiKind::kJsFunction:
      case FunctionAbiKind::kBytecodeHandler:
      case FunctionAbiKind::kWriteBarrier:
        return v < kBaseGpRegCount ? wasm_builtin_abi::kGeneralRegisterType
                                   : WasmValType::kF64;
      case FunctionAbiKind::kFp1Builtin:
        if (v == V8_WASM_UNIFORM_GP_PARAMETER_COUNT) return WasmValType::kF64;
        return v <= kBaseGpRegCount ? wasm_builtin_abi::kGeneralRegisterType
                                    : WasmValType::kF64;
      case FunctionAbiKind::kPureFp1Builtin:
        if (v == 2) return WasmValType::kF64;
        return v <= kBaseGpRegCount ? wasm_builtin_abi::kGeneralRegisterType
                                    : WasmValType::kF64;
    }
  }
  if (v < kTurboFanSpLocal) return WasmValType::kI32;
  if (v < kI64LocalBase) return wasm_builtin_abi::kGeneralRegisterType;
  if (v < kSimd128LocalBase) return WasmValType::kI64;
  return WasmValType::kV128;
}

void MacroAssembler::EmitRegisterLocalDeclarations(
    bool declares_simd128_locals) {
  static_assert(kBaseExtraGpLocalCount > 0);
  static_assert(kExtraFpLocalCount > 0);
  static_assert(kStateLocal == kBaseGpRegCount + kNumDoubleRegs);
  static_assert(kHostStackLocal == kStateLocal + 1);
  static_assert(kCallSiteHandlerLocal == kHostStackLocal + 1);
  static_assert(kMaglevFlagsLocal == kCallSiteHandlerLocal + 1);
  static_assert(kTurboFanSpLocal == kMaglevFlagsLocal + 1);
  static_assert(kExtendedGpLocalBase == kTurboFanSpLocal + 1);
  static_assert(kI64LocalBase == kExtendedGpLocalBase + kExtendedGpLocalCount);
  static_assert(kSimd128LocalBase == kI64LocalBase + kNumRegs);
  // Reserve a fixed-size local declaration header (19 bytes embedded / 25 bytes
  // runtime: 1-byte group count + 3 or 4 padded-count {i32, f64, i64[, v128]}
  // groups). CompactLocals() rewrites the counts and all local indices in place
  // at outermost Assembler::End() with zero byte-offset shift.
  const uint32_t group_count = declares_simd128_locals ? 4u : 3u;
  const int decl_start = pc_offset();
  emit_u32v(group_count);
  emit_u32v_padded(0);
  emit_valtype(WasmValType::kI32);
  emit_u32v_padded(0);
  emit_valtype(WasmValType::kF64);
  emit_u32v_padded(0);
  emit_valtype(WasmValType::kI64);
  if (declares_simd128_locals) {
    emit_u32v_padded(0);
    emit_valtype(WasmValType::kV128);
  }
  const int decl_size = pc_offset() - decl_start;
  CHECK_EQ(decl_size, static_cast<int>(1 + group_count * 6));
  EnableLocalCompaction(decl_start, decl_size, group_count);
}

void MacroAssembler::CompactLocals() {
  if (!local_compaction_enabled_) return;
  const uint32_t param_count = FunctionParameterCount();
  CHECK_LE(param_count, kStateLocal);

  std::array<uint8_t, 128> remap;
  remap.fill(0xff);
  for (uint32_t p = 0; p < param_count; ++p) {
    remap[p] = static_cast<uint8_t>(p);
  }

  std::vector<uint8_t> i32_locals;
  std::vector<uint8_t> f64_locals;
  std::vector<uint8_t> i64_locals;
  std::vector<uint8_t> v128_locals;
  for (uint32_t v = param_count; v < kTotalVirtualLocals; ++v) {
    if (!used_virtual_locals_[v]) continue;
    switch (VirtualLocalType(v)) {
      case WasmValType::kI32:
        i32_locals.push_back(static_cast<uint8_t>(v));
        break;
      case WasmValType::kF64:
        f64_locals.push_back(static_cast<uint8_t>(v));
        break;
      case WasmValType::kI64:
        i64_locals.push_back(static_cast<uint8_t>(v));
        break;
      case WasmValType::kV128:
        CHECK_EQ(local_decl_group_count_, 4u);
        v128_locals.push_back(static_cast<uint8_t>(v));
        break;
      default:
        UNREACHABLE();
    }
  }

  uint32_t next = param_count;
  const uint32_t i32_begin = next;
  for (uint8_t v : i32_locals) remap[v] = static_cast<uint8_t>(next++);
  const uint32_t f64_begin = next;
  for (uint8_t v : f64_locals) remap[v] = static_cast<uint8_t>(next++);
  const uint32_t i64_begin = next;
  for (uint8_t v : i64_locals) remap[v] = static_cast<uint8_t>(next++);
  const uint32_t v128_begin = next;
  for (uint8_t v : v128_locals) remap[v] = static_cast<uint8_t>(next++);
  CHECK_LT(next, 128u);

  uint8_t* cursor = buffer_start_ + local_decl_start_;
  *cursor++ = static_cast<uint8_t>(local_decl_group_count_);
  write_u32v_padded(cursor, static_cast<uint32_t>(i32_locals.size()));
  cursor += wasm::kPaddedVarInt32Size;
  *cursor++ = static_cast<uint8_t>(WasmValType::kI32);
  write_u32v_padded(cursor, static_cast<uint32_t>(f64_locals.size()));
  cursor += wasm::kPaddedVarInt32Size;
  *cursor++ = static_cast<uint8_t>(WasmValType::kF64);
  write_u32v_padded(cursor, static_cast<uint32_t>(i64_locals.size()));
  cursor += wasm::kPaddedVarInt32Size;
  *cursor++ = static_cast<uint8_t>(WasmValType::kI64);
  if (local_decl_group_count_ == 4u) {
    write_u32v_padded(cursor, static_cast<uint32_t>(v128_locals.size()));
    cursor += wasm::kPaddedVarInt32Size;
    *cursor++ = static_cast<uint8_t>(WasmValType::kV128);
  }
  CHECK_EQ(static_cast<int>(cursor - (buffer_start_ + local_decl_start_)),
           local_decl_size_);

  auto check_mapped_type = [&](uint8_t v, uint8_t phys) {
    if (v < param_count) {
      CHECK_EQ(phys, v);
      return;
    }
    switch (VirtualLocalType(v)) {
      case WasmValType::kI32:
        CHECK_GE(phys, i32_begin);
        CHECK_LT(phys, f64_begin);
        break;
      case WasmValType::kF64:
        CHECK_GE(phys, f64_begin);
        CHECK_LT(phys, i64_begin);
        break;
      case WasmValType::kI64:
        CHECK_GE(phys, i64_begin);
        CHECK_LT(phys, v128_begin);
        break;
      case WasmValType::kV128:
        CHECK_GE(phys, v128_begin);
        CHECK_LT(phys, next);
        break;
      default:
        UNREACHABLE();
    }
  };

  for (int off : local_index_patch_offsets_) {
    CHECK_GT(off, local_decl_start_ + local_decl_size_);
    CHECK_LT(off, pc_offset());
    const uint8_t opcode = buffer_start_[off - 1];
    CHECK(opcode == static_cast<uint8_t>(WasmByte::kLocalGet) ||
          opcode == static_cast<uint8_t>(WasmByte::kLocalSet) ||
          opcode == static_cast<uint8_t>(WasmByte::kLocalTee));
    const uint8_t v = buffer_start_[off];
    CHECK_LT(v, kTotalVirtualLocals);
    const uint8_t phys = remap[v];
    CHECK_NE(phys, 0xff);
    check_mapped_type(v, phys);
    buffer_start_[off] = phys;
  }

  for (const DeoptSpillSite& site : deopt_spill_sites_) {
    CHECK_GE(site.start_offset, local_decl_start_ + local_decl_size_);
    CHECK_LE(site.end_offset, pc_offset());
    const bool live = site.value_virtual_local < param_count ||
                      written_virtual_locals_[site.value_virtual_local];
    if (live) {
      const uint8_t base_phys = remap[site.base_virtual_local];
      const uint8_t val_phys = remap[site.value_virtual_local];
      CHECK_NE(base_phys, 0xff);
      CHECK_NE(val_phys, 0xff);
      check_mapped_type(site.base_virtual_local, base_phys);
      check_mapped_type(site.value_virtual_local, val_phys);
      buffer_start_[site.base_local_idx_offset] = base_phys;
      buffer_start_[site.value_local_idx_offset] = val_phys;
    } else {
      std::memset(buffer_start_ + site.start_offset,
                  static_cast<uint8_t>(WasmByte::kNop),
                  static_cast<size_t>(site.end_offset - site.start_offset));
    }
  }
}

void MacroAssembler::EmitPrologueWithAbi(FunctionAbiKind abi_kind,
                                         uint32_t type_index) {
  function_abi_kind_ = abi_kind;
  const bool declares_simd128_locals = !options().generating_embedded_builtin;
  BeginFunctionBody(type_index);
  {
    EnsureSpace ensure_space(this);
    EmitRegisterLocalDeclarations(declares_simd128_locals);
  }
  uses_simd128_registers_ = false;
  host_stack_local_valid_ = false;
}

void MacroAssembler::EmitUniformPrologue() {
  EmitPrologueWithAbi(FunctionAbiKind::kUniform,
                      wasm_builtin_abi::kBuiltinTypeIndex);
}

void MacroAssembler::EmitJsFunctionPrologue() {
#if !defined(V8_JITLESS) && V8_WASM_JS_ABI_ENABLED
  EmitPrologueWithAbi(FunctionAbiKind::kJsFunction,
                      wasm_builtin_abi::kJsFunctionTypeIndex);
#else
  EmitUniformPrologue();
#endif
}

void MacroAssembler::EmitBytecodeHandlerPrologue() {
  EmitPrologueWithAbi(FunctionAbiKind::kBytecodeHandler,
                      wasm_builtin_abi::kBytecodeHandlerTypeIndex);
}

void MacroAssembler::EmitFp1BuiltinPrologue(DoubleRegister fp_param) {
  EmitPrologueWithAbi(FunctionAbiKind::kFp1Builtin,
                      wasm_builtin_abi::kFp1BuiltinTypeIndex);
  if (fp_param != d0) {
    PushDoubleRegisterLocal(d0);
    PopResultToDoubleRegister(fp_param);
  }
}

void MacroAssembler::EmitPureFp1BuiltinPrologue() {
  EmitPrologueWithAbi(FunctionAbiKind::kPureFp1Builtin,
                      wasm_builtin_abi::kPureFp1BuiltinTypeIndex);
}

void MacroAssembler::EmitWriteBarrierPrologue() {
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[0] ==
                WriteBarrierDescriptor::ObjectRegister());
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[1] ==
                WriteBarrierDescriptor::SlotAddressRegister());
  EmitPrologueWithAbi(FunctionAbiKind::kWriteBarrier,
                      wasm_builtin_abi::kWriteBarrierTypeIndex);
}

void MacroAssembler::FinishUniformBody() { DCHECK_EQ(1, control_depth()); }

void MacroAssembler::BeginUniformBodyDispatch() {
  DCHECK_EQ(1, control_depth());
  BeginLabelDispatch(kStateLocal);
}

void MacroAssembler::StoreCodeEntry(Register base, int32_t offset) {
  DCHECK(has_code_header());
  const uint32_t memarg_offset = PushPointerAddress(base, offset);
  LocalGet(CodeEntryParameter());
  PointerStore(memarg_offset);
}

void MacroAssembler::LoadCodeEntry(Register base, int32_t offset) {
  DCHECK(has_code_header());
  PointerLoad(PushPointerAddress(base, offset));
  LocalSet(CodeEntryParameter());
}

void MacroAssembler::EmitWasmCodePrologue() {
  EmitPrologueWithAbi(FunctionAbiKind::kUniform,
                      wasm_builtin_abi::kBuiltinTypeIndex);
}

void MacroAssembler::PushCommonFrame() {
  static_assert(kPCOnStackSize == kSystemPointerSize);
  PushRegisterLocal(kStackPointerRegister);
  I32Const(kSystemPointerSize + kPCOnStackSize);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PopResultToRegister(kStackPointerRegister);
  PushRegisterLocal(w15);
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  MemOp(WasmByte::kI32Store, 2, kSystemPointerSize);
  StoreWord(w15, 0, kFramePointerRegister);
  Move(kFramePointerRegister, w15);
  ChargeHostFrame();
}

void MacroAssembler::Prologue() {
  static_assert(kPCOnStackSize == kSystemPointerSize);
  PushRegisterLocal(kStackPointerRegister);
  I32Const(4 * kSystemPointerSize + kPCOnStackSize);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PopResultToRegister(kStackPointerRegister);
  PushRegisterLocal(w15);
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  MemOp(WasmByte::kI32Store, 2, 4 * kSystemPointerSize);
  StoreWord(w15, 3 * kSystemPointerSize, kFramePointerRegister);
  AddImm(kFramePointerRegister, w15, 3 * kSystemPointerSize);
  StoreWord(w15, 2 * kSystemPointerSize, kContextRegister);
  StoreWord(w15, kSystemPointerSize, kJSFunctionRegister);
  StoreWord(w15, 0, kJavaScriptCallArgCountRegister);
  ChargeHostFrame();
}

void MacroAssembler::EnterFrame(StackFrame::Type type) {
  static_assert(kPCOnStackSize == kSystemPointerSize);
  if (StackFrame::IsJavaScript(type)) {
    PushCommonFrame();
    return;
  }
#if V8_ENABLE_WEBASSEMBLY
  if (type == StackFrame::WASM) {
    PushRegisterLocal(kStackPointerRegister);
    I32Const(3 * kSystemPointerSize + kPCOnStackSize);
    emit_op(WasmByte::kI32Sub);
    TeeRegisterLocal(w15);
    PopResultToRegister(kStackPointerRegister);
    PushRegisterLocal(w15);
    GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
    MemOp(WasmByte::kI32Store, 2, 3 * kSystemPointerSize);
    StoreWord(w15, 2 * kSystemPointerSize, kFramePointerRegister);
    AddImm(kFramePointerRegister, w15, 2 * kSystemPointerSize);
    PushRegisterLocal(w15);
    I32Const(static_cast<int32_t>(StackFrame::TypeToMarker(type)));
    MemOp(WasmByte::kI32Store, 2, kSystemPointerSize);
    StoreWord(w15, 0, kWasmImplicitArgRegister);
    ChargeHostFrame();
    return;
  }
#endif
  PushRegisterLocal(kStackPointerRegister);
  I32Const(2 * kSystemPointerSize + kPCOnStackSize);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PopResultToRegister(kStackPointerRegister);
  PushRegisterLocal(w15);
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  MemOp(WasmByte::kI32Store, 2, 2 * kSystemPointerSize);
  StoreWord(w15, kSystemPointerSize, kFramePointerRegister);
  AddImm(kFramePointerRegister, w15, kSystemPointerSize);
  PushRegisterLocal(w15);
  I32Const(static_cast<int32_t>(StackFrame::TypeToMarker(type)));
  MemOp(WasmByte::kI32Store, 2, 0);
  ChargeHostFrame();
}

void MacroAssembler::LeaveFrame(StackFrame::Type type) {
  ReleaseHostFrame();
  PublishCallerPCFromFrame();
  Move(w15, kFramePointerRegister);
  LoadWord(kFramePointerRegister, w15, 0);
  AddImm(kStackPointerRegister, w15, kSystemPointerSize + kPCOnStackSize);
}

void MacroAssembler::AdjustHostStackUsed(int32_t delta) {
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  I32Const(delta);
  emit_op(WasmByte::kI32Add);
  GlobalSet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
}

void MacroAssembler::ChargeHostFrame() {
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  RecordHostFrameCharge(I32ConstPadded(0));
  emit_op(WasmByte::kI32Add);
  GlobalSet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
}

void MacroAssembler::ReleaseHostFrame() {
#ifndef V8_JITLESS
  if (host_stack_local_valid_) {
    AssertHostStackUsedRestored();
    LocalGet(kHostStackLocal);
    RecordHostFrameCharge(I32ConstPadded(0));
    emit_op(WasmByte::kI32Sub);
    GlobalSet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
    return;
  }
#endif
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  RecordHostFrameCharge(I32ConstPadded(0));
  emit_op(WasmByte::kI32Sub);
  GlobalSet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
}

void MacroAssembler::SaveHostStackUsed() {
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  LocalSet(kHostStackLocal);
}

void MacroAssembler::RestoreHostStackUsed() {
  LocalGet(kHostStackLocal);
  GlobalSet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
}

void MacroAssembler::AssertHostStackUsedRestored() {
  if (!v8_flags.debug_code) return;
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  LocalGet(kHostStackLocal);
  emit_op(WasmByte::kI32Ne);
  If();
  Abort(AbortReason::kUnbalancedHostStackCharge);
  End();
}

uint32_t MacroAssembler::BuiltinHostFrameCharge(uint32_t cost) {
  CHECK(Builtins::IsBuiltinId(builtin()));
  if (cost > wasm_builtin_abi::kHostBuiltinFrameSize) {
    FATAL("Host frame cost %u of builtin %s exceeds the builtin bound %u", cost,
          Builtins::name(builtin()), wasm_builtin_abi::kHostBuiltinFrameSize);
  }
  BuiltinHostFrameCosts* costs = GetBuiltinHostFrameCosts();
  base::MutexGuard guard(&costs->mutex);
  if (cost > costs->largest_cost) {
    costs->largest_cost = cost;
    costs->largest = builtin();
  }
  return wasm_builtin_abi::kHostBuiltinFrameSize;
}

uint32_t MacroAssembler::LargestBuiltinHostFrameCost(Builtin* builtin) {
  BuiltinHostFrameCosts* costs = GetBuiltinHostFrameCosts();
  base::MutexGuard guard(&costs->mutex);
  *builtin = costs->largest;
  return costs->largest_cost;
}

void MacroAssembler::PushHostStackAvailable() {
#ifndef V8_JITLESS
  if (host_stack_local_valid_) {
    // BeginRestartFrameCatch (TurboFan optimizing / Maglev) and
    // BeginBaselineDispatch (Sparkplug) already cached host_used + charge in
    // kHostStackLocal at function entry.
    LocalGet(kHostStackLocal);
  } else {
    GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  }
#else
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
#endif
  I32Const(static_cast<int32_t>(wasm_builtin_abi::kHostStackLimit));
  emit_op(WasmByte::kI32LeU);
}

int MacroAssembler::PublishReturnAddress() {
  const int return_address = PushCodeAddress(pc_offset());
  if (records_call_return_address_) {
    DCHECK(has_code_header());
    LocalTee(kCallReturnAddressLocal);
  }
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  return return_address;
}

void MacroAssembler::BindReturnAddress(int return_address) {
  PatchCodeAddress(return_address, pc_offset());
}

void MacroAssembler::PublishCallerPCFromFrame() {
  PushRegisterLocal(kFramePointerRegister);
  MemOp(WasmByte::kI32Load, 2, StandardFrameConstants::kCallerPCOffset);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
}

void MacroAssembler::ExceptionHandler() {
  if (!label_dispatch_active()) return;
  DCHECK_LE(0, call_site_handler_position_);
  DCHECK_LT(0u, current_dispatch_segment());
  PatchI32ConstPadded(call_site_handler_position_,
                      static_cast<int32_t>(current_dispatch_segment()));
  call_site_handler_position_ = -1;
  has_call_site_handlers_ = true;
}

void MacroAssembler::Trap() { emit_op(WasmByte::kUnreachable); }

void MacroAssembler::PublishDeoptExitAddress(Label* exit, int exit_size) {
  const int position = PushCodeAddress(0);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  pending_deopt_exit_addresses_[exit].push_back({position, exit_size});
}

void MacroAssembler::SpillNonParamRegistersForDeopt() {
  // Spill registers that are NOT forwarded as uniform Wasm parameters (w14..,
  // d0..d15) into the stack red-zone immediately below SP.
  // INVARIANT: No C call or CallEntryFast (which could touch __stack_pointer)
  // may execute between this spill and Generate_DeoptimizationEntry's initial
  // SubImm(SP, SP, kDeoptSavedSize).
  // w14 may carry a live input (e.g. TurboFan SIMD save mask), so spill w14
  // and w15 first, then cache SP - kDeoptSavedSize in w15 for positive-offset
  // stores of the remaining GP and FP registers.
  // Zero-fill [w15 + 16*ptr, w15 + kDeoptSavedSize) with memory.fill and emit
  // patchable stores for w16..w27 and d0..d15; CompactLocals() at Assembler::End
  // NOPs stores for registers never written anywhere in the function (whole-
  // function soundness regardless of block emission order) and remaps the rest.
  CHECK(function_abi_kind_ == FunctionAbiKind::kUniform ||
        function_abi_kind_ == FunctionAbiKind::kJsFunction);
  constexpr int kBaseOffset = -wasm_builtin_abi::kDeoptSavedSize;
  static_assert(V8_WASM_UNIFORM_GP_PARAMETER_COUNT == 14);
  static_assert(V8_WASM_UNIFORM_FP_PARAMETER_COUNT == 0);
  static_assert(w14.code() == 14 && w15.code() == 15);
  StoreSystemPointer(kStackPointerRegister,
                     kBaseOffset + 14 * kSystemPointerSize, w14);
  StoreSystemPointer(kStackPointerRegister,
                     kBaseOffset + 15 * kSystemPointerSize, w15);
  AddPointerImm(w15, kStackPointerRegister, kBaseOffset);
  // Zero-fill extended GP (w16..w27) and FP (d0..d15) spill slots in bulk.
  PushPointerRegister(w15);
  PointerConst(kBaseGpRegCount * kSystemPointerSize);
  emit_op(kWasmPointerOps.add);
  PointerToI32();
  I32Const(0);
  I32Const(wasm_builtin_abi::kDeoptSavedSize -
           kBaseGpRegCount * kSystemPointerSize);
  MemoryFill();
  const uint32_t base_local = LocalFor(w15, kI32Bank);
  for (int code = kBaseGpRegCount; code < kNumRegs; ++code) {
    EmitPatchableDeoptSpillStore(
        base_local, LocalFor(Register::from_code(code), kI32Bank),
        kWasmPointerOps.store, kWasmPointerOps.align_log2,
        static_cast<uint32_t>(code * kSystemPointerSize));
  }
  for (int code = V8_WASM_UNIFORM_FP_PARAMETER_COUNT; code < kNumDoubleRegs;
       ++code) {
    EmitPatchableDeoptSpillStore(
        base_local, LocalFor(DoubleRegister::from_code(code)),
        WasmByte::kF64Store, 3,
        static_cast<uint32_t>(wasm_builtin_abi::kDeoptSavedGpSize +
                              code * kDoubleSize));
  }
}

void MacroAssembler::CallDeoptimizationEntryPublished(Builtin target) {
  SpillNonParamRegistersForDeopt();
  PushUniformBuiltinArgs();
  Call(static_cast<uint32_t>(Builtins::ToInt(target)));
  PopResultToRegister(kReturnRegister0);
#if V8_ENABLE_WEBASSEMBLY
  if (options().is_wasm) {
    GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
    PopResultToRegister(kReturnRegister1);
    GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
    PopResultToDoubleRegister(wasm::kFpReturnRegisters[0]);
    GlobalGet(wasm_builtin_abi::kFPReturn1GlobalIndex);
    PopResultToDoubleRegister(wasm::kFpReturnRegisters[1]);
  }
#endif
}

void MacroAssembler::CallDeoptimizationEntry(Builtin target, Label* exit,
                                             int exit_size) {
  PublishDeoptExitAddress(exit, exit_size);
  CallDeoptimizationEntryPublished(target);
}

void MacroAssembler::BeginDeoptStubs() {
  DCHECK(!deopt_stubs_active_);
  deopt_stubs_active_ = true;
  deopt_stub_used_.fill(false);
  Block();
  deopt_stub_depths_[static_cast<size_t>(DeoptimizeKind::kLazyAfterFastCall)] =
      control_depth();
  Block();
  deopt_stub_depths_[static_cast<size_t>(DeoptimizeKind::kLazy)] =
      control_depth();
  Block();
  deopt_stub_depths_[static_cast<size_t>(DeoptimizeKind::kEager)] =
      control_depth();
}

void MacroAssembler::BranchToDeoptStub(DeoptimizeKind kind) {
  DCHECK(deopt_stubs_active_);
  const size_t slot = static_cast<size_t>(kind);
  DCHECK_LT(slot, deopt_stub_depths_.size());
  DCHECK_LE(deopt_stub_depths_[slot], control_depth());
  deopt_stub_used_[slot] = true;
  Br(control_depth() - deopt_stub_depths_[slot]);
}

bool MacroAssembler::EndDeoptStub(DeoptimizeKind kind) {
  DCHECK(deopt_stubs_active_);
  const size_t slot = static_cast<size_t>(kind);
  DCHECK_LT(slot, deopt_stub_depths_.size());
  DCHECK_EQ(deopt_stub_depths_[slot], control_depth());
  End();
  if (kind == DeoptimizeKind::kLazyAfterFastCall) {
    deopt_stubs_active_ = false;
  }
  return deopt_stub_used_[slot];
}

#ifndef V8_JITLESS
void MacroAssembler::BeginRestartFrameCatch() {
  DCHECK(has_code_header());
  DCHECK_EQ(1, control_depth());
  GlobalGet(wasm_builtin_abi::kHostStackUsedGlobalIndex);
  RecordHostFrameCharge(I32ConstPadded(0));
  emit_op(WasmByte::kI32Add);
  LocalSet(kHostStackLocal);
  host_stack_local_valid_ = true;
  Block(WasmValType::kExnRef);
  Block(WasmValType::kExnRef);
  TryTable(WasmValType::kExnRef, CatchKind::kCatchRef,
           wasm_builtin_abi::kExceptionTagIndex, 0);
}

void MacroAssembler::LoadCallReturnAddress(Register destination) {
  DCHECK(has_code_header());
  LocalGet(kCallReturnAddressLocal);
  PopPointerToRegister(destination);
}

void MacroAssembler::PushUniformBuiltinArgs(RegList registers) {
  DCHECK(!registers.has(kStackPointerRegister));
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    const Register reg = Register::from_code(code);
    if (registers.has(reg)) {
      PushRegisterLocal(reg);
    } else {
      PointerConst(kNullAddress);
    }
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    F64Const(0.0);
  }
}

void MacroAssembler::CallDeoptimizationEntry(Builtin target,
                                             Register exit_offset,
                                             RegList registers) {
  DCHECK(has_code_header());
  DCHECK(!options().is_wasm);
  LocalGet(CodeEntryParameter());
  PushPointerRegister(exit_offset);
  emit_op(kWasmPointerOps.add);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  PushUniformBuiltinArgs(registers);
  Call(static_cast<uint32_t>(Builtins::ToInt(target)));
  PopResultToRegister(kReturnRegister0);
}
#endif

void MacroAssembler::CallForDeoptimization(Builtin, int, Label* exit,
                                           DeoptimizeKind kind, Label*,
                                           Label*) {
  DCHECK_EQ(exit->pos(), pc_offset());
  const int exit_size = kind == DeoptimizeKind::kEager
                            ? Deoptimizer::kEagerDeoptExitSize
                            : Deoptimizer::kLazyDeoptExitSize;
  for (int i = 0; i < exit_size; ++i) nop();
  auto it = pending_deopt_exit_addresses_.find(exit);
  if (it != pending_deopt_exit_addresses_.end()) {
    for (const PendingDeoptExitAddress& pending : it->second) {
      CHECK_EQ(pending.exit_size, exit_size);
      PatchCodeAddress(pending.position, pc_offset());
    }
    pending_deopt_exit_addresses_.erase(it);
  }
}

void MacroAssembler::Ret() {
  PushRegisterLocal(kReturnRegister0);
  Return();
}

void MacroAssembler::DebugBreak() { emit_op(WasmByte::kUnreachable); }

void MacroAssembler::Jump(const ExternalReference& reference) { Trap(); }

void MacroAssembler::Jump(Address target, RelocInfo::Mode rmode) {
  DCHECK(RelocInfo::IsNoInfo(rmode));
  DCHECK(!options().isolate_independent_code);
  PushUniformBuiltinArgs();
  PointerConst(target);
  ReturnCallCallEntry();
}

void MacroAssembler::LoadAddress(Register destination,
                                 ExternalReference source) {
  if (source.IsIsolateFieldId()) {
    LoadRootRegisterOffset(destination, source.offset_from_root_register());
    return;
  }
  if (root_array_available() && options().isolate_independent_code) {
    IndirectLoadExternalReference(destination, source);
    return;
  }
  PointerConstRelocated(source.address(), RelocInfo::EXTERNAL_REFERENCE);
  PopResultToRegister(destination);
}

void MacroAssembler::Abort(AbortReason reason) {
  if (v8_flags.trap_on_abort) {
    Trap();
    return;
  }
  if (should_abort_hard()) {
    I32Const(static_cast<int32_t>(reason));
    LoadAddress(w15, ExternalReference::abort_with_reason());
    PushRegisterLocal(w15);
    CallCFunction(wasm_builtin_abi::I32VoidCallTypeIndex(1));
    Trap();
    return;
  }
  Move(AbortDescriptor::GetRegisterParameter(0),
       Smi::FromInt(static_cast<int>(reason)));
  PushUniformBuiltinArgs();
  CallBuiltin(Builtin::kAbort);
  emit_op(WasmByte::kDrop);
  Trap();
}

void MacroAssembler::LoadRoot(Register destination, RootIndex index) {
  LoadRootRelative(destination, RootRegisterOffsetForRootIndex(index));
}

void MacroAssembler::LoadRootRelative(Register destination, int32_t offset) {
  LoadWord(destination, kRootRegister, offset);
}

void MacroAssembler::StoreRootRelative(int32_t offset, Register value) {
  StoreWord(kRootRegister, offset, value);
}

void MacroAssembler::LoadRootRegisterOffset(Register destination,
                                            intptr_t offset) {
  AddImm(destination, kRootRegister, static_cast<int32_t>(offset));
}

void MacroAssembler::LoadFromConstantsTable(Register destination,
                                            int constant_index) {
  DCHECK(RootsTable::IsImmortalImmovable(RootIndex::kBuiltinsConstantsTable));
  LoadRoot(destination, RootIndex::kBuiltinsConstantsTable);
  LoadWord(destination, destination,
           FixedArray::OffsetOfElementAt(constant_index) - kHeapObjectTag);
}

void MacroAssembler::LoadTaggedField(Register destination, Register object,
                                     int offset) {
  LoadWord(destination, object, offset - kHeapObjectTag);
}

void MacroAssembler::LoadMap(Register destination, Register object) {
  LoadTaggedField(destination, object, offsetof(HeapObject, map_));
}

void MacroAssembler::LoadNativeContextSlot(Register destination, int index) {
  LoadMap(destination, kContextRegister);
  LoadTaggedField(
      destination, destination,
      offsetof(Map, constructor_or_back_pointer_or_native_context_));
  LoadTaggedField(destination, destination, Context::OffsetOfElementAt(index));
}

void MacroAssembler::LoadInterpreterDataBytecodeArray(
    Register destination, Register interpreter_data) {
  LoadTaggedField(destination, interpreter_data,
                  offsetof(InterpreterData, bytecode_array_));
}

void MacroAssembler::SmiTag(Register value) {
  PushRegisterLocal(value);
  I32Const(kSmiTagSize + kSmiShiftSize);
  emit_op(WasmByte::kI32Shl);
  PopResultToRegister(value);
}

void MacroAssembler::SmiUntag(Register value) {
  PushRegisterLocal(value);
  I32Const(kSmiTagSize + kSmiShiftSize);
  emit_op(WasmByte::kI32ShrS);
  PopResultToRegister(value);
}

void MacroAssembler::SmiUntag(Register destination, Register value) {
  PushRegisterLocal(value);
  I32Const(kSmiTagSize + kSmiShiftSize);
  emit_op(WasmByte::kI32ShrS);
  PopResultToRegister(destination);
}

void MacroAssembler::SmiToInt32(Register value) { SmiUntag(value); }

void MacroAssembler::SmiUntagField(Register destination, Register object,
                                   int offset) {
  LoadTaggedField(destination, object, offset);
  SmiUntag(destination);
}

void MacroAssembler::CheckSmi(Register value) {
  PushRegisterLocal(value);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  emit_op(WasmByte::kI32Eqz);
}

void MacroAssembler::SmiAddConstant(Register object, int offset,
                                    Tagged<Smi> constant) {
  const int32_t field_offset = offset - kHeapObjectTag;
  const uint32_t store_offset = PushAddress(object, field_offset);
  MemOp(WasmByte::kI32Load, 2, PushAddress(object, field_offset));
  I32Const(static_cast<int32_t>(constant.ptr()));
  emit_op(WasmByte::kI32Add);
  MemOp(WasmByte::kI32Store, 2, store_offset);
}

void MacroAssembler::Push(Tagged<Smi> smi) {
  PushImm32(static_cast<int32_t>(smi.ptr()));
}

void MacroAssembler::Push(Handle<HeapObject> object) {
  Move(w15, object);
  PushSystemPointer(w15);
}

void MacroAssembler::Drop(int count) {
  if (count > 0) {
    AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                  count * kSystemPointerSize);
  }
}

void MacroAssembler::DropArguments(Register count) {
  CalcScaledAddress(kStackPointerRegister, kStackPointerRegister, count,
                    kSystemPointerSizeLog2);
}

void MacroAssembler::AssertSmi(Register object) {
  if (!v8_flags.debug_code) return;
  CheckSmi(object);
  emit_op(WasmByte::kI32Eqz);
  If();
  Abort(AbortReason::kOperandIsNotASmi);
  End();
}

void MacroAssembler::AssertNotSmi(Register object, AbortReason reason) {
  if (!v8_flags.debug_code) return;
  CheckSmi(object);
  If();
  Abort(reason);
  End();
}

void MacroAssembler::Assert(Condition cc, AbortReason reason) {
  if (!v8_flags.debug_code) return;
  PushMaglevFlagCondition(NegateCondition(cc));
  RecordBranchHint(false);
  If();
  Abort(reason);
  End();
}

void MacroAssembler::Check(Condition cc, AbortReason reason) {
  PushMaglevFlagCondition(NegateCondition(cc));
  RecordBranchHint(false);
  If();
  Abort(reason);
  End();
}

void MacroAssembler::CompareRoot(Register reg, RootIndex index) {
  LoadRoot(w15, index);
  SetMaglevFlag(kNotEqual, reg, Operand(w15));
}

void MacroAssembler::JumpIfRoot(Register reg, RootIndex index, Label* target) {
  LoadRoot(w15, index);
  CompareAndBranch(kEqual, reg, Operand(w15), target);
}

void MacroAssembler::JumpIfNotRoot(Register reg, RootIndex index,
                                   Label* target) {
  LoadRoot(w15, index);
  CompareAndBranch(kNotEqual, reg, Operand(w15), target);
}

void MacroAssembler::JumpIfSmi(Register value, Label* target) {
  CheckSmi(value);
  BranchIf(target);
}

void MacroAssembler::JumpIfNotSmi(Register value, Label* target) {
  PushRegisterLocal(value);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  BranchIf(target);
}

void MacroAssembler::LoadStackLimit(Register dst, StackLimitKind kind) {
  const int offset = kind == StackLimitKind::kRealStackLimit
                         ? IsolateData::real_jslimit_offset()
                         : IsolateData::jslimit_offset();
  LoadSystemPointer(dst, kRootRegister, offset);
}

void MacroAssembler::AllocateStackSpace(int bytes) {
  if (bytes == 0) return;
  SubImm(kStackPointerRegister, kStackPointerRegister, bytes);
}

void MacroAssembler::AllocateStackSpace(Register bytes) {
  Sub(kStackPointerRegister, kStackPointerRegister, bytes);
}

void MacroAssembler::Push(DoubleRegister value) {
  SubImm(kStackPointerRegister, kStackPointerRegister, kDoubleSize);
  StoreFp(kStackPointerRegister, 0, value, WasmByte::kF64Store, 3);
}

void MacroAssembler::Pop(DoubleRegister dst) {
  LoadFp(dst, kStackPointerRegister, 0, WasmByte::kF64Load, 3);
  AddImm(kStackPointerRegister, kStackPointerRegister, kDoubleSize);
}

void MacroAssembler::AssertMap(Register object) {
  if (!v8_flags.debug_code) return;
  CheckSmi(object);
  If();
  Abort(AbortReason::kOperandIsNotAMap);
  End();
  LoadMap(w15, object);
  Load(w15, w15, offsetof(Map, instance_type_) - kHeapObjectTag,
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(w15);
  I32Const(MAP_TYPE);
  emit_op(WasmByte::kI32Ne);
  If();
  Abort(AbortReason::kOperandIsNotAMap);
  End();
}

void MacroAssembler::AssertFeedbackCell(Register object, Register scratch) {
  if (!v8_flags.debug_code) return;
  DCHECK(!AreAliased(object, scratch));
  CheckSmi(object);
  If();
  Abort(AbortReason::kExpectedFeedbackCell);
  End();
  LoadMap(scratch, object);
  Load(scratch, scratch, offsetof(Map, instance_type_) - kHeapObjectTag,
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(scratch);
  I32Const(FEEDBACK_CELL_TYPE);
  emit_op(WasmByte::kI32Ne);
  If();
  Abort(AbortReason::kExpectedFeedbackCell);
  End();
}

void MacroAssembler::AssertFeedbackVector(Register object, Register scratch) {
  if (!v8_flags.debug_code) return;
  DCHECK(!AreAliased(object, scratch));
  CheckSmi(object);
  If();
  Abort(AbortReason::kExpectedFeedbackVector);
  End();
  LoadMap(scratch, object);
  Load(scratch, scratch, offsetof(Map, instance_type_) - kHeapObjectTag,
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(scratch);
  I32Const(FEEDBACK_VECTOR_TYPE);
  emit_op(WasmByte::kI32Ne);
  If();
  Abort(AbortReason::kExpectedFeedbackVector);
  End();
}

void MacroAssembler::PushRegisterLocal(Register reg, uint32_t bank) {
  DCHECK(bank == kI32Bank || bank == kI64Bank);
  if (reg == kStackPointerRegister) {
    DCHECK_EQ(kI32Bank, bank);
    GlobalGet(wasm_builtin_abi::kStackPointerGlobalIndex);
    return;
  }
  LocalGet(LocalFor(reg, bank));
}

void MacroAssembler::TeeRegisterLocal(Register reg, uint32_t bank) {
  DCHECK(bank == kI32Bank || bank == kI64Bank);
  DCHECK_NE(reg, kStackPointerRegister);
  LocalTee(LocalFor(reg, bank));
}

void MacroAssembler::PushDoubleRegisterLocal(DoubleRegister reg) {
  LocalGet(LocalFor(reg));
}

void MacroAssembler::PopResultToRegister(Register reg, uint32_t bank) {
  DCHECK(bank == kI32Bank || bank == kI64Bank);
  if (reg == kStackPointerRegister) {
    DCHECK_EQ(kI32Bank, bank);
    GlobalSet(wasm_builtin_abi::kStackPointerGlobalIndex);
    return;
  }
  LocalSet(LocalFor(reg, bank));
}

void MacroAssembler::PopResultToDoubleRegister(DoubleRegister reg) {
  LocalSet(LocalFor(reg));
}

void MacroAssembler::PushSimd128RegisterLocal(DoubleRegister reg) {
  DCHECK(!options().generating_embedded_builtin);
  uses_simd128_registers_ = true;
  LocalGet(Simd128LocalFor(reg));
}

void MacroAssembler::PopResultToSimd128Register(DoubleRegister reg) {
  DCHECK(!options().generating_embedded_builtin);
  uses_simd128_registers_ = true;
  LocalSet(Simd128LocalFor(reg));
}

void MacroAssembler::PushUniformBuiltinArgs() {
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    if (code == V8_WASM_STACK_POINTER_PARAMETER) {
      PointerConst(kNullAddress);
    } else {
      PushRegisterLocal(Register::from_code(code));
    }
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    PushDoubleRegisterLocal(DoubleRegister::from_code(code));
  }
}

void MacroAssembler::PushUniformBuiltinArgsWithEntry(Register entry) {
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    if (code == V8_WASM_STACK_POINTER_PARAMETER) {
      PushRegisterLocal(entry);
    } else {
      PushRegisterLocal(Register::from_code(code));
    }
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    PushDoubleRegisterLocal(DoubleRegister::from_code(code));
  }
}

namespace {
constexpr bool IsLiveJSCallRegister(Register reg) {
  return reg == kJavaScriptCallArgCountRegister ||
         reg == kJavaScriptCallTargetRegister || reg == kContextRegister ||
         reg == kJavaScriptCallNewTargetRegister ||
         reg == kJavaScriptCallExtraArg1Register ||
         reg == kFramePointerRegister || reg == kRootRegister;
}
}  // namespace

void MacroAssembler::PushUniformJSArgs() {
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    const Register reg = Register::from_code(code);
    if (code == V8_WASM_STACK_POINTER_PARAMETER || !IsLiveJSCallRegister(reg)) {
      PointerConst(kNullAddress);
    } else {
      PushRegisterLocal(reg);
    }
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    F64Const(0.0);
  }
}

void MacroAssembler::PushUniformJSArgsWithEntry(Register entry) {
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    const Register reg = Register::from_code(code);
    if (code == V8_WASM_STACK_POINTER_PARAMETER) {
      PushRegisterLocal(entry);
    } else if (!IsLiveJSCallRegister(reg)) {
      PointerConst(kNullAddress);
    } else {
      PushRegisterLocal(reg);
    }
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    F64Const(0.0);
  }
}

void MacroAssembler::PushJsFunctionArgsWithEntry(Register entry) {
  for (Register reg : wasm_builtin_abi::kJsFunctionParamRegs) {
    PushRegisterLocal(reg);
  }
  PushRegisterLocal(entry);
}

void MacroAssembler::PushPureFp1BuiltinArgs(DoubleRegister fp_reg) {
  PushRegisterLocal(kFramePointerRegister);
  PushRegisterLocal(kRootRegister);
  PushDoubleRegisterLocal(fp_reg);
}

void MacroAssembler::PushBuiltinArgs(Builtin builtin) {
  if (IsPureFp1Builtin(builtin)) {
    PushPureFp1BuiltinArgs(d0);
    return;
  }
  PushUniformBuiltinArgs();
  if (IsFp1Builtin(builtin)) {
    PushDoubleRegisterLocal(Fp1BuiltinParamRegister(builtin));
  }
}

void MacroAssembler::PushBytecodeHandlerArgs() {
  for (Register reg : wasm_builtin_abi::kBytecodeHandlerParamRegs) {
    PushRegisterLocal(reg);
  }
}

void MacroAssembler::PushWriteBarrierArgs(Register object, Register slot) {
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[0] ==
                WriteBarrierDescriptor::ObjectRegister());
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[1] ==
                WriteBarrierDescriptor::SlotAddressRegister());
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[2] ==
                kFramePointerRegister);
  static_assert(wasm_builtin_abi::kWriteBarrierParamRegs[3] == kRootRegister);
  PushRegisterLocal(object);
  PushRegisterLocal(slot);
  PushRegisterLocal(kFramePointerRegister);
  PushRegisterLocal(kRootRegister);
}

void MacroAssembler::CallEntryFast(Register target, bool js_call) {
  if (target != w15) Move(w15, target);
  auto push_args = [&]() {
    if (js_call) {
      PushUniformJSArgs();
    } else {
      PushUniformBuiltinArgs();
    }
  };
  auto push_args_with_entry = [&]() {
    if (js_call) {
      PushUniformJSArgsWithEntry(w15);
    } else {
      PushUniformBuiltinArgsWithEntry(w15);
    }
  };
#ifdef V8_JITLESS
  push_args();
  PushRegisterLocal(w15);
  CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
               wasm_builtin_abi::kFunctionTableIndex);
#else
#if V8_WASM_JS_ABI_ENABLED
  const bool use_js_abi_fast = js_call;
#else
  const bool use_js_abi_fast = false;
#endif
  if (options().generating_embedded_builtin) {
    PushRegisterLocal(w15);
    PushHeapBase();
    emit_op(WasmByte::kI32GeU);
    RecordBranchHint(true);
    If(wasm_builtin_abi::kGeneralRegisterType);
    MemOp(WasmByte::kI32Load, 2,
          PushAddress(w15, wasm_builtin_abi::kCodeIdOffset));
    if (use_js_abi_fast) {
      I32Const(static_cast<int32_t>(wasm_builtin_abi::kJsCodeIdBit));
      emit_op(WasmByte::kI32Xor);
    }
    TeeRegisterLocal(w14);
    TableSize(use_js_abi_fast ? wasm_builtin_abi::kJsCodeTableIndex
                              : wasm_builtin_abi::kGeneratedCodeTableIndex);
    emit_op(WasmByte::kI32LtU);
    RecordBranchHint(true);
    If(wasm_builtin_abi::kGeneralRegisterType);
    if (use_js_abi_fast) {
      PushJsFunctionArgsWithEntry(w15);
      PushRegisterLocal(w14);
      CallIndirect(wasm_builtin_abi::kJsFunctionTypeIndex,
                   wasm_builtin_abi::kJsCodeTableIndex);
    } else {
      push_args_with_entry();
      PushRegisterLocal(w14);
      CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                   wasm_builtin_abi::kGeneratedCodeTableIndex);
    }
    Else();
    push_args();
    PushRegisterLocal(w15);
    CallCallEntry();
    End();
    Else();
    push_args();
    PushRegisterLocal(w15);
    CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                 wasm_builtin_abi::kFunctionTableIndex);
    End();
    return;
  }
  const Address heap_base = CodeDispatch::HeapBase();
  if (options().isolate_independent_code || heap_base == kNullAddress) {
    push_args();
    PushRegisterLocal(w15);
    CallCallEntry();
  } else {
    PushRegisterLocal(w15);
    PointerConst(heap_base);
    emit_op(WasmByte::kI32GeU);
    RecordBranchHint(true);
    If(wasm_builtin_abi::kGeneralRegisterType);
    MemOp(WasmByte::kI32Load, 2,
          PushAddress(w15, wasm_builtin_abi::kCodeIdOffset));
    if (use_js_abi_fast) {
      I32Const(static_cast<int32_t>(wasm_builtin_abi::kJsCodeIdBit));
      emit_op(WasmByte::kI32Xor);
    }
    TeeRegisterLocal(w14);
    TableSize(use_js_abi_fast ? wasm_builtin_abi::kJsCodeTableIndex
                              : wasm_builtin_abi::kGeneratedCodeTableIndex);
    emit_op(WasmByte::kI32LtU);
    RecordBranchHint(true);
    If(wasm_builtin_abi::kGeneralRegisterType);
    if (use_js_abi_fast) {
      PushJsFunctionArgsWithEntry(w15);
      PushRegisterLocal(w14);
      TableGet(wasm_builtin_abi::kJsCodeTableIndex);
      CallRef(wasm_builtin_abi::kJsFunctionTypeIndex);
    } else {
      push_args_with_entry();
      PushRegisterLocal(w14);
      TableGet(wasm_builtin_abi::kGeneratedCodeTableIndex);
      CallRef(wasm_builtin_abi::kBuiltinTypeIndex);
    }
    Else();
    push_args();
    PushRegisterLocal(w15);
    CallCallEntry();
    End();
    Else();
    push_args();
    PushRegisterLocal(w15);
    CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                 wasm_builtin_abi::kFunctionTableIndex);
    End();
  }
#endif
}

void MacroAssembler::TailCallEntryFast(Register target, bool js_call) {
  if (target != w15) Move(w15, target);
  auto push_args = [&]() {
    if (js_call) {
      PushUniformJSArgs();
    } else {
      PushUniformBuiltinArgs();
    }
  };
  auto push_args_with_entry = [&]() {
    if (js_call) {
      PushUniformJSArgsWithEntry(w15);
    } else {
      PushUniformBuiltinArgsWithEntry(w15);
    }
  };
#ifdef V8_JITLESS
  push_args();
  TailCallBuiltinEntry(w15);
#else
#if V8_WASM_JS_ABI_ENABLED
  const bool use_js_abi_fast = js_call;
#else
  const bool use_js_abi_fast = false;
#endif
  if (options().generating_embedded_builtin) {
    PushRegisterLocal(w15);
    PushHeapBase();
    emit_op(WasmByte::kI32GeU);
    RecordBranchHint(true);
    If();
    MemOp(WasmByte::kI32Load, 2,
          PushAddress(w15, wasm_builtin_abi::kCodeIdOffset));
    if (use_js_abi_fast) {
      I32Const(static_cast<int32_t>(wasm_builtin_abi::kJsCodeIdBit));
      emit_op(WasmByte::kI32Xor);
    }
    TeeRegisterLocal(w14);
    TableSize(use_js_abi_fast ? wasm_builtin_abi::kJsCodeTableIndex
                              : wasm_builtin_abi::kGeneratedCodeTableIndex);
    emit_op(WasmByte::kI32LtU);
    RecordBranchHint(true);
    If();
    if (use_js_abi_fast) {
      PushJsFunctionArgsWithEntry(w15);
      PushRegisterLocal(w14);
      ReturnCallIndirect(wasm_builtin_abi::kJsFunctionTypeIndex,
                         wasm_builtin_abi::kJsCodeTableIndex);
    } else {
      push_args_with_entry();
      PushRegisterLocal(w14);
      ReturnCallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                         wasm_builtin_abi::kGeneratedCodeTableIndex);
    }
    Else();
    push_args();
    PushRegisterLocal(w15);
    ReturnCallCallEntry();
    End();
    Else();
    push_args();
    PushRegisterLocal(w15);
    ReturnCallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                       wasm_builtin_abi::kFunctionTableIndex);
    End();
    emit_op(WasmByte::kUnreachable);
    return;
  }
  const Address heap_base = CodeDispatch::HeapBase();
  if (options().isolate_independent_code || heap_base == kNullAddress) {
    push_args();
    PushRegisterLocal(w15);
    ReturnCallCallEntry();
    return;
  }
  PushRegisterLocal(w15);
  PointerConst(heap_base);
  emit_op(WasmByte::kI32GeU);
  RecordBranchHint(true);
  If();
  MemOp(WasmByte::kI32Load, 2,
        PushAddress(w15, wasm_builtin_abi::kCodeIdOffset));
  if (use_js_abi_fast) {
    I32Const(static_cast<int32_t>(wasm_builtin_abi::kJsCodeIdBit));
    emit_op(WasmByte::kI32Xor);
  }
  TeeRegisterLocal(w14);
  TableSize(use_js_abi_fast ? wasm_builtin_abi::kJsCodeTableIndex
                            : wasm_builtin_abi::kGeneratedCodeTableIndex);
  emit_op(WasmByte::kI32LtU);
  RecordBranchHint(true);
  If();
  if (use_js_abi_fast) {
    PushJsFunctionArgsWithEntry(w15);
    PushRegisterLocal(w14);
    TableGet(wasm_builtin_abi::kJsCodeTableIndex);
    ReturnCallRef(wasm_builtin_abi::kJsFunctionTypeIndex);
  } else {
    push_args_with_entry();
    PushRegisterLocal(w14);
    TableGet(wasm_builtin_abi::kGeneratedCodeTableIndex);
    ReturnCallRef(wasm_builtin_abi::kBuiltinTypeIndex);
  }
  Else();
  push_args();
  PushRegisterLocal(w15);
  ReturnCallCallEntry();
  End();
  Else();
  push_args();
  PushRegisterLocal(w15);
  ReturnCallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                     wasm_builtin_abi::kFunctionTableIndex);
  End();
  emit_op(WasmByte::kUnreachable);
#endif
}

void MacroAssembler::CallSelfEntry(Register entry) {
  if (entry != w15) Move(w15, entry);
  if (function_abi_kind_ == FunctionAbiKind::kJsFunction) {
    PushJsFunctionArgsWithEntry(w15);
  } else {
    PushUniformJSArgsWithEntry(w15);
  }
  CallSelf();
}

void MacroAssembler::Move(Register dst, Register src, uint32_t bank) {
  if (dst == src) return;
  PushRegisterLocal(src, bank);
  PopResultToRegister(dst, bank);
}

void MacroAssembler::Move(Register dst, MemOperand src) { LoadWord(dst, src); }

void MacroAssembler::Move(Register dst, ExternalReference reference) {
  LoadAddress(dst, reference);
}

void MacroAssembler::Move(Register dst, int32_t value) {
  I32Const(value);
  PopResultToRegister(dst);
}

void MacroAssembler::Move(Register dst, int64_t value) {
  I64Const(value);
  PopResultToRegister(dst, kI64Bank);
}

void MacroAssembler::Move(Register dst, Tagged<Smi> smi) {
  Move(dst, static_cast<int32_t>(smi.ptr()));
}

void MacroAssembler::Move(Register dst, Handle<HeapObject> object) {
  if (root_array_available() && options().isolate_independent_code) {
    IndirectLoadConstant(dst, object);
    return;
  }
  PushConstantPoolObject(object);
  PopPointerToRegister(dst);
}

void MacroAssembler::Move(Register dst, Address value, RelocInfo::Mode rmode) {
  if (RelocInfo::IsNoInfo(rmode)) {
    PointerConst(value);
  } else {
    PointerConstRelocated(value, rmode);
  }
  PopPointerToRegister(dst);
}

void MacroAssembler::Move(DoubleRegister dst, DoubleRegister src) {
  if (dst == src) return;
  PushDoubleRegisterLocal(src);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::MoveNumber(Register dst, double value) {
  int smi;
  if (DoubleToSmiInteger(value, &smi)) {
    Move(dst, Smi::FromInt(smi));
    return;
  }
  if (!options().isolate_independent_code) {
    PushConstantPoolNumber(value);
    PopPointerToRegister(dst);
    return;
  }
  LoadRoot(dst, RootIndex::kBuiltinsConstantsTable);
  PushRegisterLocal(dst);
  {
    EnsureSpace ensure_space(this);
    emit(WasmByte::kI32Load);
    emit_u32v(2);
    RequestHeapNumber(HeapNumberRequest(value));
    emit_u32v_padded(0);
  }
  PopResultToRegister(dst);
}

void MacroAssembler::PatchInHeapNumberRequest(Address pc,
                                              Handle<HeapNumber> object) {
  if (!options().isolate_independent_code) {
    base::WriteUnalignedValue<Address>(
        pc, static_cast<Address>(AddEmbeddedObject(object)));
    return;
  }
  const uint32_t index =
      isolate()->builtins_constants_table_builder()->AddObject(object);
  write_u32v_padded(reinterpret_cast<uint8_t*>(pc),
                    static_cast<uint32_t>(FixedArray::OffsetOfElementAt(index) -
                                          kHeapObjectTag));
}

void MacroAssembler::MoveDouble(DoubleRegister dst, double value) {
  F64Const(value);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::LoadDoubleLiteral(DoubleRegister dst, base::Double value) {
  I64Const(static_cast<int64_t>(value.AsUint64()));
  emit_op(WasmByte::kF64ReinterpretI64);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::Float64ExtractHighWord32(Register dst,
                                              DoubleRegister src) {
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kI64ReinterpretF64);
  I64Const(32);
  emit_op(WasmByte::kI64ShrU);
  emit_op(WasmByte::kI32WrapI64);
  PopResultToRegister(dst);
}

void MacroAssembler::Float64ExtractLowWord32(Register dst, DoubleRegister src) {
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kI64ReinterpretF64);
  emit_op(WasmByte::kI32WrapI64);
  PopResultToRegister(dst);
}

void MacroAssembler::MoveFloat(DoubleRegister dst, float value) {
  F64Const(base::bit_cast<double>(uint64_t{base::bit_cast<uint32_t>(value)}));
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::Add(Register dst, Register lhs, Register rhs) {
  Binop(dst, lhs, rhs, WasmByte::kI32Add);
}

void MacroAssembler::Sub(Register dst, Register lhs, Register rhs) {
  Binop(dst, lhs, rhs, WasmByte::kI32Sub);
}

void MacroAssembler::AddImm(Register dst, Register src, int32_t imm) {
  PushRegisterLocal(src);
  I32Const(imm);
  emit_op(WasmByte::kI32Add);
  PopResultToRegister(dst);
}

void MacroAssembler::SubImm(Register dst, Register src, int32_t imm) {
  PushRegisterLocal(src);
  I32Const(imm);
  emit_op(WasmByte::kI32Sub);
  PopResultToRegister(dst);
}

void MacroAssembler::Binop(Register dst, Register lhs, Register rhs,
                           WasmByte op, uint32_t bank) {
  PushRegisterLocal(lhs, bank);
  PushRegisterLocal(rhs, bank);
  emit_op(op);
  PopResultToRegister(dst, bank);
}

void MacroAssembler::Compare(Register dst, Register lhs, Register rhs,
                             WasmByte op, uint32_t operand_bank) {
  PushRegisterLocal(lhs, operand_bank);
  PushRegisterLocal(rhs, operand_bank);
  emit_op(op);
  PopResultToRegister(dst);
}

void MacroAssembler::Unop(Register dst, Register src, WasmByte op,
                          uint32_t bank) {
  UnopBanked(dst, bank, src, bank, op);
}

void MacroAssembler::UnopBanked(Register dst, uint32_t dst_bank, Register src,
                                uint32_t src_bank, WasmByte op) {
  PushRegisterLocal(src, src_bank);
  emit_op(op);
  PopResultToRegister(dst, dst_bank);
}

void MacroAssembler::BinopFp(DoubleRegister dst, DoubleRegister lhs,
                             DoubleRegister rhs, WasmByte op, bool is_f32) {
  PushDoubleRegisterLocal(lhs);
  if (is_f32) EmitFloat32FromLocal(this);
  PushDoubleRegisterLocal(rhs);
  if (is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  if (is_f32) EmitFloat32ToLocal(this);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::UnopFp(DoubleRegister dst, DoubleRegister src, WasmByte op,
                            bool is_f32) {
  PushDoubleRegisterLocal(src);
  if (is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  if (is_f32) EmitFloat32ToLocal(this);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::CompareFp(Register dst, DoubleRegister lhs,
                               DoubleRegister rhs, WasmByte op, bool is_f32) {
  PushDoubleRegisterLocal(lhs);
  if (is_f32) EmitFloat32FromLocal(this);
  PushDoubleRegisterLocal(rhs);
  if (is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  PopResultToRegister(dst);
}

void MacroAssembler::ConvertIntToFp(DoubleRegister dst, Register src,
                                    WasmByte op, uint32_t src_bank,
                                    bool fp_is_f32) {
  PushRegisterLocal(src, src_bank);
  emit_op(op);
  if (fp_is_f32) EmitFloat32ToLocal(this);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::ConvertFpToInt(Register dst, DoubleRegister src,
                                    WasmByte op, uint32_t dst_bank,
                                    bool fp_is_f32) {
  PushDoubleRegisterLocal(src);
  if (fp_is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  PopResultToRegister(dst, dst_bank);
}

void MacroAssembler::ConvertFpToIntSat(Register dst, DoubleRegister src,
                                       WasmNumericOpcode op, uint32_t dst_bank,
                                       bool fp_is_f32) {
  PushDoubleRegisterLocal(src);
  if (fp_is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  PopResultToRegister(dst, dst_bank);
}

void MacroAssembler::ConvertFpToFp(DoubleRegister dst, DoubleRegister src,
                                   WasmByte op, bool src_is_f32,
                                   bool result_is_f32) {
  PushDoubleRegisterLocal(src);
  if (src_is_f32) EmitFloat32FromLocal(this);
  emit_op(op);
  if (result_is_f32) EmitFloat32ToLocal(this);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::Float64SilenceNaN(DoubleRegister dst, DoubleRegister src) {
  PushDoubleRegisterLocal(src);
  F64Const(std::numeric_limits<double>::quiet_NaN());
  PushDoubleRegisterLocal(src);
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kF64Eq);
  emit_op(WasmByte::kSelect);
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::TruncateDoubleToI(Register result, DoubleRegister input) {
  constexpr double kTwoTo32 = 4294967296.0;
  constexpr double kInvTwoTo32 = 0x1p-32;
  constexpr double kTwoTo63 = 9223372036854775808.0;
  PushDoubleRegisterLocal(input);
  emit_op(WasmByte::kF64Abs);
  F64Const(kTwoTo63);
  emit_op(WasmByte::kF64Lt);
  RecordBranchHint(true);
  If(WasmValType::kI32);
  PushDoubleRegisterLocal(input);
  emit_op(WasmNumericOpcode::kI64TruncSatF64S);
  emit_op(WasmByte::kI32WrapI64);
  Else();
  PushDoubleRegisterLocal(input);
  PushDoubleRegisterLocal(input);
  F64Const(kInvTwoTo32);
  emit_op(WasmByte::kF64Mul);
  emit_op(WasmByte::kF64Trunc);
  F64Const(kTwoTo32);
  emit_op(WasmByte::kF64Mul);
  emit_op(WasmByte::kF64Sub);
  emit_op(WasmNumericOpcode::kI64TruncSatF64S);
  emit_op(WasmByte::kI32WrapI64);
  End();
  PopResultToRegister(result);
}

uint32_t MacroAssembler::PushAddress(Register base, int32_t offset) {
  PushRegisterLocal(base);
  if (offset >= 0) return static_cast<uint32_t>(offset);
  I32Const(offset);
  emit_op(WasmByte::kI32Add);
  return 0;
}

uint32_t MacroAssembler::PushScaledAddress(Register base, Register index,
                                           int shift, int32_t offset) {
  PushPointerRegister(base);
  PushPointerRegister(index);
  if (shift != 0) {
    PointerConst(static_cast<Address>(shift));
    emit_op(kWasmPointerOps.shl);
  }
  emit_op(kWasmPointerOps.add);
  if (offset >= 0) return static_cast<uint32_t>(offset);
  PointerConst(static_cast<Address>(static_cast<intptr_t>(offset)));
  emit_op(kWasmPointerOps.add);
  return 0;
}

void MacroAssembler::LoadWord(Register dst, Register base, int32_t offset) {
  Load(dst, base, offset, WasmByte::kI32Load, 2);
}

void MacroAssembler::LoadWord(Register dst, MemOperand src) {
  if (!src.has_index()) {
    LoadWord(dst, src.base(), src.offset());
    return;
  }
  MemOp(WasmByte::kI32Load, 2,
        PushScaledAddress(src.base(), src.index(), src.shift(), src.offset()));
  PopResultToRegister(dst);
}

void MacroAssembler::StoreWord(Register base, int32_t offset, Register value) {
  Store(base, offset, value, WasmByte::kI32Store, 2);
}

void MacroAssembler::StoreWord(MemOperand dst, Register value) {
  if (!dst.has_index()) {
    StoreWord(dst.base(), dst.offset(), value);
    return;
  }
  const uint32_t memarg_offset =
      PushScaledAddress(dst.base(), dst.index(), dst.shift(), dst.offset());
  PushRegisterLocal(value);
  MemOp(WasmByte::kI32Store, 2, memarg_offset);
}

void MacroAssembler::Load(Register dst, Register base, int32_t offset,
                          WasmByte op, uint32_t align_log2, uint32_t bank) {
  MemOp(op, align_log2, PushAddress(base, offset));
  PopResultToRegister(dst, bank);
}

void MacroAssembler::Load(Register dst, MemOperand src, WasmByte op,
                          uint32_t align_log2) {
  if (!src.has_index()) {
    Load(dst, src.base(), src.offset(), op, align_log2);
    return;
  }
  MemOp(op, align_log2,
        PushScaledAddress(src.base(), src.index(), src.shift(), src.offset()));
  PopResultToRegister(dst);
}

void MacroAssembler::LoadFp(DoubleRegister dst, Register base, int32_t offset,
                            WasmByte op, uint32_t align_log2, bool is_f32) {
  const uint32_t memarg_offset = PushAddress(base, offset);
  if (is_f32 && op == WasmByte::kF32Load) {
    MemOp(WasmByte::kI64Load32U, align_log2, memarg_offset);
    emit_op(WasmByte::kF64ReinterpretI64);
  } else {
    MemOp(op, align_log2, memarg_offset);
    if (is_f32) EmitFloat32ToLocal(this);
  }
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::LoadFp(DoubleRegister dst, MemOperand src, WasmByte op,
                            uint32_t align_log2, bool is_f32) {
  if (!src.has_index()) {
    LoadFp(dst, src.base(), src.offset(), op, align_log2, is_f32);
    return;
  }
  const uint32_t memarg_offset =
      PushScaledAddress(src.base(), src.index(), src.shift(), src.offset());
  if (is_f32 && op == WasmByte::kF32Load) {
    MemOp(WasmByte::kI64Load32U, align_log2, memarg_offset);
    emit_op(WasmByte::kF64ReinterpretI64);
  } else {
    MemOp(op, align_log2, memarg_offset);
    if (is_f32) EmitFloat32ToLocal(this);
  }
  PopResultToDoubleRegister(dst);
}

void MacroAssembler::LoadSimd128(DoubleRegister dst, Register base,
                                 int32_t offset) {
  SimdMemOp(kSimd128LoadOpcode, kSystemPointerSizeLog2,
            PushAddress(base, offset));
  PopResultToSimd128Register(dst);
}

void MacroAssembler::StoreSimd128(Register base, int32_t offset,
                                  DoubleRegister value) {
  const uint32_t memarg_offset = PushAddress(base, offset);
  PushSimd128RegisterLocal(value);
  SimdMemOp(kSimd128StoreOpcode, kSystemPointerSizeLog2, memarg_offset);
}

void MacroAssembler::Store(Register base, int32_t offset, Register value,
                           WasmByte op, uint32_t align_log2, uint32_t bank) {
  uint32_t memarg_offset = PushAddress(base, offset);
  PushRegisterLocal(value, bank);
  MemOp(op, align_log2, memarg_offset);
}

void MacroAssembler::Store(MemOperand dst, Register value, WasmByte op,
                           uint32_t align_log2) {
  if (!dst.has_index()) {
    Store(dst.base(), dst.offset(), value, op, align_log2);
    return;
  }
  const uint32_t memarg_offset =
      PushScaledAddress(dst.base(), dst.index(), dst.shift(), dst.offset());
  PushRegisterLocal(value);
  MemOp(op, align_log2, memarg_offset);
}

void MacroAssembler::StoreFp(Register base, int32_t offset,
                             DoubleRegister value, WasmByte op,
                             uint32_t align_log2, bool is_f32) {
  uint32_t memarg_offset = PushAddress(base, offset);
  PushDoubleRegisterLocal(value);
  if (is_f32 && op == WasmByte::kF32Store) {
    emit_op(WasmByte::kI64ReinterpretF64);
    MemOp(WasmByte::kI64Store32, align_log2, memarg_offset);
  } else {
    if (is_f32) EmitFloat32FromLocal(this);
    MemOp(op, align_log2, memarg_offset);
  }
}

void MacroAssembler::StoreFp(MemOperand dst, DoubleRegister value, WasmByte op,
                             uint32_t align_log2, bool is_f32) {
  if (!dst.has_index()) {
    StoreFp(dst.base(), dst.offset(), value, op, align_log2, is_f32);
    return;
  }
  const uint32_t memarg_offset =
      PushScaledAddress(dst.base(), dst.index(), dst.shift(), dst.offset());
  PushDoubleRegisterLocal(value);
  if (is_f32 && op == WasmByte::kF32Store) {
    emit_op(WasmByte::kI64ReinterpretF64);
    MemOp(WasmByte::kI64Store32, align_log2, memarg_offset);
  } else {
    if (is_f32) EmitFloat32FromLocal(this);
    MemOp(op, align_log2, memarg_offset);
  }
}

void MacroAssembler::PushPointerRegister(Register reg) {
  PushRegisterLocal(reg);
  if (reg != kStackPointerRegister) PointerFromI32();
}

void MacroAssembler::PopPointerToRegister(Register reg) {
  if (reg != kStackPointerRegister) PointerToI32();
  PopResultToRegister(reg);
}

uint32_t MacroAssembler::PushPointerAddress(Register base, int32_t offset) {
  PushPointerRegister(base);
  if (offset >= 0) return static_cast<uint32_t>(offset);
  PointerConst(static_cast<Address>(static_cast<intptr_t>(offset)));
  emit_op(kWasmPointerOps.add);
  return 0;
}

void MacroAssembler::LoadSystemPointer(Register dst, Register base,
                                       int32_t offset) {
  PointerLoad(PushPointerAddress(base, offset));
  PopPointerToRegister(dst);
}

void MacroAssembler::StoreSystemPointer(Register base, int32_t offset,
                                        Register value) {
  const uint32_t memarg_offset = PushPointerAddress(base, offset);
  PushPointerRegister(value);
  PointerStore(memarg_offset);
}

void MacroAssembler::PushSystemPointer(Register value) {
  DCHECK_NE(value, kStackPointerRegister);
  AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                -kSystemPointerSize);
  StoreSystemPointer(kStackPointerRegister, 0, value);
}

void MacroAssembler::PopSystemPointer(Register dst) {
  DCHECK_NE(dst, kStackPointerRegister);
  LoadSystemPointer(dst, kStackPointerRegister, 0);
  AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                kSystemPointerSize);
}

void MacroAssembler::AddPointerImm(Register dst, Register src, intptr_t imm) {
  PushPointerRegister(src);
  PointerConst(static_cast<Address>(imm));
  emit_op(kWasmPointerOps.add);
  PopPointerToRegister(dst);
}

void MacroAssembler::CalcScaledAddress(Register dst, Register base,
                                       Register index, int shift) {
  PushPointerRegister(base);
  PushPointerRegister(index);
  if (shift != 0) {
    PointerConst(static_cast<Address>(shift));
    emit_op(kWasmPointerOps.shl);
  }
  emit_op(kWasmPointerOps.add);
  PopPointerToRegister(dst);
}

void MacroAssembler::Claim(Register count, int unit_size) {
  DCHECK(base::bits::IsPowerOfTwo(unit_size));
  PushPointerRegister(kStackPointerRegister);
  PushPointerRegister(count);
  PointerConst(static_cast<Address>(base::bits::WhichPowerOfTwo(unit_size)));
  emit_op(kWasmPointerOps.shl);
  emit_op(kWasmPointerOps.sub);
  PopPointerToRegister(kStackPointerRegister);
}

void MacroAssembler::PushWord(Register value) {
  SubImm(kStackPointerRegister, kStackPointerRegister, kSystemPointerSize);
  StoreWord(kStackPointerRegister, 0, value);
}

void MacroAssembler::PopWord(Register dst) {
  LoadWord(dst, kStackPointerRegister, 0);
  AddImm(kStackPointerRegister, kStackPointerRegister, kSystemPointerSize);
}

void MacroAssembler::Push(Register a, Register b) {
  if (a != w15 && b != w15 && a != kStackPointerRegister &&
      b != kStackPointerRegister) {
    PushRegisterLocal(kStackPointerRegister);
    I32Const(2 * kSystemPointerSize);
    emit_op(WasmByte::kI32Sub);
    TeeRegisterLocal(w15);
    PopResultToRegister(kStackPointerRegister);
    StoreWord(w15, kSystemPointerSize, a);
    StoreWord(w15, 0, b);
    return;
  }
  PushWord(a);
  PushWord(b);
}

void MacroAssembler::Pop(Register a, Register b) {
  if (a != w15 && b != w15 && a != kStackPointerRegister &&
      b != kStackPointerRegister && a != b) {
    PushRegisterLocal(kStackPointerRegister);
    TeeRegisterLocal(w15);
    I32Const(2 * kSystemPointerSize);
    emit_op(WasmByte::kI32Add);
    PopResultToRegister(kStackPointerRegister);
    LoadWord(b, w15, 0);
    LoadWord(a, w15, kSystemPointerSize);
    return;
  }
  PopWord(b);
  PopWord(a);
}

void MacroAssembler::PushImm32(int32_t value) {
  SubImm(kStackPointerRegister, kStackPointerRegister, kSystemPointerSize);
  PushRegisterLocal(kStackPointerRegister);
  I32Const(value);
  MemOp(WasmByte::kI32Store, 2, 0);
}

void MacroAssembler::Call(Register target) {
#ifdef V8_JITLESS
  CallBuiltinEntry(target);
#else
  const int return_address = PublishReturnAddress();
  PushRegisterLocal(target);
  CallCallEntry();
  BindReturnAddress(return_address);
#endif
}

void MacroAssembler::CallBuiltinEntry(Register entry) {
  const int return_address = PublishReturnAddress();
  PushRegisterLocal(entry);
  CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
               wasm_builtin_abi::kFunctionTableIndex);
  BindReturnAddress(return_address);
}

void MacroAssembler::CallBytecodeHandlerEntry(Register entry) {
  const int return_address = PublishReturnAddress();
  PushRegisterLocal(entry);
  CallIndirect(wasm_builtin_abi::kBytecodeHandlerTypeIndex,
               wasm_builtin_abi::kFunctionTableIndex);
  BindReturnAddress(return_address);
}

void MacroAssembler::CallBuiltin(Builtin builtin) {
  const uint32_t type_index = BuiltinTypeIndex(builtin);
  CHECK_NE(type_index, wasm_builtin_abi::kBytecodeHandlerTypeIndex);
  const int return_address = PublishReturnAddress();
  Call(static_cast<uint32_t>(Builtins::ToInt(builtin)), type_index);
  BindReturnAddress(return_address);
}

void MacroAssembler::CallBuiltinWithPublishedCallerPc(Builtin builtin) {
  const uint32_t type_index = BuiltinTypeIndex(builtin);
  CHECK_NE(type_index, wasm_builtin_abi::kBytecodeHandlerTypeIndex);
  Call(static_cast<uint32_t>(Builtins::ToInt(builtin)), type_index);
}

void MacroAssembler::CallRuntime(Runtime::FunctionId fid) {
  CallRuntime(fid, Runtime::FunctionForId(fid)->nargs);
}

void MacroAssembler::CallRuntime(Runtime::FunctionId fid, int num_arguments) {
  const Runtime::Function* f = Runtime::FunctionForId(fid);
  DCHECK(f->nargs == -1 || f->nargs == num_arguments);
  Move(kRuntimeCallArgCountRegister, num_arguments);
  LoadAddress(kRuntimeCallFunctionRegister, ExternalReference::Create(fid));
  const int return_address = PublishReturnAddress();
  PushUniformBuiltinArgs();
  Call(static_cast<uint32_t>(
      Builtins::ToInt(Builtins::CEntry(f->result_size, ArgvMode::kStack))));
  PopResultToRegister(kReturnRegister0);
  if (f->result_size == 2) {
    GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
    PopResultToRegister(kReturnRegister1);
  }
  BindReturnAddress(return_address);
}

void MacroAssembler::PrepareCallCFunction(int num_reg_arguments,
                                          int num_double_registers) {
  USE(num_reg_arguments);
  USE(num_double_registers);
}

void MacroAssembler::CallCFunction(ExternalReference function,
                                   int num_reg_arguments,
                                   int num_double_registers) {
  LoadAddress(w15, function);
  const int return_address = PublishReturnAddress();
  if (num_double_registers > 0) {
    DCHECK_EQ(0, num_reg_arguments);
    for (int i = 0; i < num_double_registers; ++i) {
      PushDoubleRegisterLocal(DoubleRegister::from_code(i));
    }
    PushRegisterLocal(w15);
    CallIndirect(wasm_builtin_abi::F64CallTypeIndex(num_double_registers),
                 wasm_builtin_abi::kFunctionTableIndex);
    PopResultToDoubleRegister(kFPReturnRegister0);
  } else {
    for (int i = 0; i < num_reg_arguments; ++i) {
      PushRegisterLocal(kCArgRegs[i]);
    }
    PushRegisterLocal(w15);
    CallIndirect(wasm_builtin_abi::I32CallTypeIndex(num_reg_arguments),
                 wasm_builtin_abi::kFunctionTableIndex);
    PopResultToRegister(kReturnRegister0);
  }
  BindReturnAddress(return_address);
}

void MacroAssembler::CallCodeObject(Register code_object) {
  LoadSystemPointer(w15, code_object,
                    Code::kInstructionStartOffset - kHeapObjectTag);
  const int return_address = PublishReturnAddress();
  CallEntryFast(w15);
  PopResultToRegister(kReturnRegister0);
  BindReturnAddress(return_address);
}

void MacroAssembler::JumpCodeObject(Register code_object) {
  LoadSystemPointer(w15, code_object,
                    Code::kInstructionStartOffset - kHeapObjectTag);
  ReleaseHostFrame();
  TailCallEntryFast(w15);
}

void MacroAssembler::JumpJSFunction(Register function_object) {
  Register code = kJavaScriptCallCodeStartRegister;
  Register dispatch_handle = w15;
  DCHECK(!AreAliased(function_object, code, dispatch_handle));
  LoadWord(dispatch_handle, function_object,
           offsetof(JSFunction, dispatch_handle_) - kHeapObjectTag);
  LoadEntrypointFromJSDispatchTable(code, dispatch_handle);
  ReleaseHostFrame();
  TailCallEntryFast(code, /*js_call=*/true);
}

void MacroAssembler::RecordWriteField(Register object, int offset,
                                      Register value, SaveFPRegsMode) {
  EmitRecordWriteField(object, offset, value);
}

void MacroAssembler::RecordWrite(Register object, Register slot, Register value,
                                 SaveFPRegsMode, SmiCheck) {
  EmitRecordWriteSlot(object, slot, value, Builtin::kRecordWriteIgnoreFP);
}

void MacroAssembler::CallCFunction(uint32_t type_index) {
  const int return_address = PublishReturnAddress();
  CallIndirect(type_index, wasm_builtin_abi::kFunctionTableIndex);
  BindReturnAddress(return_address);
}

void MacroAssembler::TailCall(Register target) {
#ifdef V8_JITLESS
  TailCallBuiltinEntry(target);
#else
  PushRegisterLocal(target);
  ReturnCallCallEntry();
#endif
}

void MacroAssembler::TailCallBuiltinEntry(Register entry) {
  PushRegisterLocal(entry);
  ReturnCallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
                     wasm_builtin_abi::kFunctionTableIndex);
}

void MacroAssembler::TailCallBytecodeHandlerEntry(Register entry) {
  PushRegisterLocal(entry);
  ReturnCallIndirect(wasm_builtin_abi::kBytecodeHandlerTypeIndex,
                     wasm_builtin_abi::kFunctionTableIndex);
}

void MacroAssembler::TailCallBuiltin(Builtin builtin) {
  const uint32_t type_index = BuiltinTypeIndex(builtin);
  CHECK(type_index == wasm_builtin_abi::kBuiltinTypeIndex ||
        type_index == wasm_builtin_abi::kFp1BuiltinTypeIndex ||
        type_index == wasm_builtin_abi::kPureFp1BuiltinTypeIndex);
  ReturnCall(static_cast<uint32_t>(Builtins::ToInt(builtin)), type_index);
}

void MacroAssembler::CallUniformIndirect(int return_address) {
  DCHECK_LE(0, return_address);
  USE(return_address);
  CallIndirect(wasm_builtin_abi::kBuiltinTypeIndex,
               wasm_builtin_abi::kFunctionTableIndex);
}

void MacroAssembler::LoadWasmCodePointerEntrypoint(Register destination,
                                                   Register code_pointer) {
  static_assert(!V8_ENABLE_SANDBOX_BOOL);
  static_assert(sizeof(wasm::WasmCodePointerTableEntry) == kSystemPointerSize);
  DCHECK(!AreAliased(destination, code_pointer));
  LoadAddress(destination, ExternalReference::wasm_code_pointer_table());
  CalcScaledAddress(destination, destination, code_pointer,
                    kSystemPointerSizeLog2);
  LoadSystemPointer(destination, destination, 0);
}

void MacroAssembler::LoadEntrypointFromJSDispatchTable(
    Register destination, Register dispatch_handle) {
  DCHECK(!AreAliased(destination, dispatch_handle));
  static_assert(kJSDispatchHandleShift == 0);
  LoadSystemPointer(destination, kRootRegister,
                    IsolateData::GetOffset(IsolateFieldId::kJSDispatchTable));
  CalcScaledAddress(destination, destination, dispatch_handle,
                    kJSDispatchTableEntrySizeLog2);
  LoadSystemPointer(destination, destination,
                    JSDispatchEntry::kEntrypointOffset);
}

void MacroAssembler::CallJSFunction(Register function_object,
                                    uint16_t argument_count) {
  Register code = kJavaScriptCallCodeStartRegister;
  Register dispatch_handle = w15;
  DCHECK(!AreAliased(function_object, code, dispatch_handle));
  LoadWord(dispatch_handle, function_object,
           offsetof(JSFunction, dispatch_handle_) - kHeapObjectTag);
  LoadEntrypointFromJSDispatchTable(code, dispatch_handle);
  const int return_address = PublishReturnAddress();
  CallEntryFast(code, /*js_call=*/true);
  BindReturnAddress(return_address);
}

void MacroAssembler::CallJSDispatchEntry(JSDispatchHandle dispatch_handle,
                                         uint16_t argument_count) {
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
  BindReturnAddress(return_address);
}

void MacroAssembler::ComputeCodeStartAddress(Register destination) {
  DCHECK(has_code_header());
  LocalGet(CodeEntryParameter());
  PopPointerToRegister(destination);
}

void MacroAssembler::LoadCodeObjectFromCodeStart(Register destination) {
  ComputeCodeStartAddress(destination);
  LoadWord(destination, destination,
           InstructionStream::kCodeOffset - InstructionStream::kHeaderSize);
}

void MacroAssembler::TestCodeIsMarkedForDeoptimization(Register code,
                                                       Register scratch) {
  LoadWord(scratch, code, Code::kFlagsOffset - kHeapObjectTag);
  PushRegisterLocal(scratch);
  I32Const(1 << Code::kMarkedForDeoptimizationBit);
  emit_op(WasmByte::kI32And);
}

void MacroAssembler::PushCodeIsMarkedForDeoptimization() {
  DCHECK(has_code_header());
  LocalGet(CodeEntryParameter());
  constexpr int32_t kCodeOffset =
      InstructionStream::kCodeOffset - InstructionStream::kHeaderSize;
  static_assert(kCodeOffset < 0);
  PointerConst(static_cast<Address>(static_cast<intptr_t>(kCodeOffset)));
  emit_op(kWasmPointerOps.add);
  PointerLoad(0);
  PointerToI32();
  static_assert(Code::kFlagsOffset >= kHeapObjectTag);
  MemOp(WasmByte::kI32Load, 2,
        static_cast<uint32_t>(Code::kFlagsOffset - kHeapObjectTag));
  I32Const(1 << Code::kMarkedForDeoptimizationBit);
  emit_op(WasmByte::kI32And);
}

void MacroAssembler::AssertNotDeoptimized() {
  PushCodeIsMarkedForDeoptimization();
  If();
  Abort(AbortReason::kInvalidDeoptimizedCode);
  End();
}

int MacroAssembler::ReserveStackFrame() {
  DCHECK(label_dispatch_active());
  const int flag_position = I32ConstPadded(0);
  If();
  jmp(&stack_frame_check_);
  End();
  PushRegisterLocal(kStackPointerRegister);
  stack_frame_size_position_ = PointerConstPadded(0);
  emit_op(kWasmPointerOps.sub);
  PopResultToRegister(kStackPointerRegister);
  bind(&stack_frame_done_);
  return flag_position;
}

void MacroAssembler::PatchStackFrame(int flag_position, int frame_size,
                                     bool needs_check) {
  DCHECK_LE(0, stack_frame_size_position_);
  PatchI32ConstPadded(flag_position, needs_check ? 1 : 0);
  PatchPointerConstPadded(stack_frame_size_position_,
                          static_cast<Address>(frame_size));
}

void MacroAssembler::ReadResumeSegmentToState() {
  GlobalGet(wasm_builtin_abi::kResumeSegmentGlobalIndex);
  LocalSet(kStateLocal);
  I32Const(0);
  GlobalSet(wasm_builtin_abi::kResumeSegmentGlobalIndex);
}

void MacroAssembler::SetResumeSegment(Register segment) {
  PushRegisterLocal(segment);
  GlobalSet(wasm_builtin_abi::kResumeSegmentGlobalIndex);
}

void MacroAssembler::ClearResumeSegment() {
  I32Const(0);
  GlobalSet(wasm_builtin_abi::kResumeSegmentGlobalIndex);
}

void MacroAssembler::BeginWasmCodeDispatch() {
  Loop();
  wasm_code_reentry_depth_ = control_depth();
  Block();
  TryTable(WasmValType::kVoid, CatchKind::kCatch,
           wasm_builtin_abi::kExceptionTagIndex, 0);
  call_site_handler_position_ = -1;
  has_call_site_handlers_ = false;
  BeginLabelDispatch(kStateLocal, true);
}

void MacroAssembler::EndWasmCodeDispatch() {
  EndLabelDispatch();
  End();
  emit_op(WasmByte::kUnreachable);
  End();
}

void MacroAssembler::ReenterWasmCodeDispatch() {
  LocalGet(kCallSiteHandlerLocal);
  LocalSet(kStateLocal);
  Br(control_depth() - wasm_code_reentry_depth_);
}

void MacroAssembler::FinishWasmCodeBody() {
  DCHECK_EQ(wasm_code_reentry_depth_, control_depth());
  End();
  emit_op(WasmByte::kUnreachable);
  End();
}

void MacroAssembler::RecordCallSiteHandler() {
  DCHECK(label_dispatch_active());
  call_site_handler_position_ = I32ConstPadded(0);
  LocalSet(kCallSiteHandlerLocal);
}

void MacroAssembler::PushCallSiteHandler() { LocalGet(kCallSiteHandlerLocal); }

void MacroAssembler::PushPageFlags(Register object, int mask) {
  PushRegisterLocal(object);
  I32Const(static_cast<int32_t>(~MemoryChunk::GetAlignmentMaskForAssembler()));
  emit_op(WasmByte::kI32And);
  MemOp(WasmByte::kI32Load, 2,
        static_cast<uint32_t>(MemoryChunk::FlagsOffset()));
  I32Const(mask);
  emit_op(WasmByte::kI32And);
}

void MacroAssembler::CheckPageFlag(Register object, int mask, Condition cc,
                                   Label* condition_met) {
  DCHECK(cc == kZero || cc == kNotZero);
  PushPageFlags(object, mask);
  if (cc == kZero) emit_op(WasmByte::kI32Eqz);
  BranchIf(condition_met);
}

void MacroAssembler::EmitRecordWriteField(Register object, int offset,
                                          Register value) {
  StoreWord(object, offset - kHeapObjectTag, value);
  if (v8_flags.disable_write_barriers) return;

  PushRegisterLocal(value);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  If();
  PushPageFlags(
      value, static_cast<int>(MemoryChunk::kPointersToHereAreInterestingMask));
  If();
  PushPageFlags(object, static_cast<int>(
                            MemoryChunk::kPointersFromHereAreInterestingMask));
  RecordBranchHint(false);
  If();
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  const int return_address = PublishReturnAddress();
  PushRegisterLocal(object);
  PushRegisterLocal(object);
  I32Const(offset - kHeapObjectTag);
  emit_op(WasmByte::kI32Add);
  PushRegisterLocal(kFramePointerRegister);
  PushRegisterLocal(kRootRegister);
  CallBuiltinWithPublishedCallerPc(Builtin::kRecordWriteIgnoreFP);
  BindReturnAddress(return_address);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  End();
  End();
  End();
}

void MacroAssembler::EmitRecordWriteSlot(Register object, Register slot,
                                         Register value, Builtin barrier) {
  DCHECK(barrier == Builtin::kRecordWriteIgnoreFP ||
         barrier == Builtin::kEphemeronKeyBarrierIgnoreFP);
  if (v8_flags.disable_write_barriers) return;

  PushRegisterLocal(value);
  I32Const(kSmiTagMask);
  emit_op(WasmByte::kI32And);
  If();
  PushPageFlags(
      value, static_cast<int>(MemoryChunk::kPointersToHereAreInterestingMask));
  If();
  PushPageFlags(object, static_cast<int>(
                            MemoryChunk::kPointersFromHereAreInterestingMask));
  RecordBranchHint(false);
  If();
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  const int return_address = PublishReturnAddress();
  PushWriteBarrierArgs(object, slot);
  CallBuiltinWithPublishedCallerPc(barrier);
  BindReturnAddress(return_address);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  End();
  End();
  End();
}

void MacroAssembler::PreCheckSkippedWriteBarrier(Register object,
                                                 Register value,
                                                 Register scratch,
                                                 uint32_t ok_depth) {
  DCHECK(!AreAliased(object, scratch));
  DCHECK(!AreAliased(value, scratch));
  LoadWord(scratch, kRootRegister, IsolateData::last_young_allocation_offset());
  PushRegisterLocal(object);
  I32Const(kHeapObjectTag);
  emit_op(WasmByte::kI32Sub);
  PushRegisterLocal(scratch);
  emit_op(WasmByte::kI32Eq);
  BrIf(ok_depth);

  PushPageFlags(value, static_cast<int>(MemoryChunk::kIsInReadOnlyHeapMask));
  BrIf(ok_depth);

  PushRegisterLocal(scratch);
  MemOp(WasmByte::kI32Load, 2,
        PushAddress(kRootRegister,
                    IsolateData::new_allocation_info_start_offset()));
  emit_op(WasmByte::kI32GeU);
  PushRegisterLocal(scratch);
  PushRegisterLocal(object);
  emit_op(WasmByte::kI32LtU);
  emit_op(WasmByte::kI32And);
  PushRegisterLocal(object);
  MemOp(WasmByte::kI32Load, 2,
        PushAddress(kRootRegister,
                    IsolateData::new_allocation_info_top_offset()));
  emit_op(WasmByte::kI32LtU);
  emit_op(WasmByte::kI32And);
  BrIf(ok_depth);
}

void MacroAssembler::PushCondition(Condition cc, Register lhs,
                                   const Operand& rhs) {
  PushRegisterLocal(lhs);
  if (rhs.is_reg()) {
    PushRegisterLocal(rhs.rm());
  } else {
    I32Const(static_cast<int32_t>(rhs.immediate()));
  }
  switch (cc) {
    case kEqual:
      emit_op(WasmByte::kI32Eq);
      break;
    case kNotEqual:
      emit_op(WasmByte::kI32Ne);
      break;
    case kLessThan:
      emit_op(WasmByte::kI32LtS);
      break;
    case kGreaterThanEqual:
      emit_op(WasmByte::kI32GeS);
      break;
    case kLessThanEqual:
      emit_op(WasmByte::kI32LeS);
      break;
    case kGreaterThan:
      emit_op(WasmByte::kI32GtS);
      break;
    case kUnsignedLessThan:
      emit_op(WasmByte::kI32LtU);
      break;
    case kUnsignedGreaterThanEqual:
      emit_op(WasmByte::kI32GeU);
      break;
    case kUnsignedLessThanEqual:
      emit_op(WasmByte::kI32LeU);
      break;
    case kUnsignedGreaterThan:
      emit_op(WasmByte::kI32GtU);
      break;
    case kOverflow:
    case kNoOverflow:
      UNREACHABLE();
  }
}

void MacroAssembler::CompareAndBranch(Condition cc, Register lhs,
                                      const Operand& rhs, Label* target) {
  PushCondition(cc, lhs, rhs);
  BranchIf(target);
}

void MacroAssembler::LoadWeakValue(Register out, Register in,
                                   Label* target_if_cleared) {
  PushRegisterLocal(in);
  I32Const(static_cast<int32_t>(kClearedWeakHeapObjectLower32));
  emit_op(WasmByte::kI32Eq);
  BranchIf(target_if_cleared);
  PushRegisterLocal(in);
  I32Const(~kWeakHeapObjectMask);
  emit_op(WasmByte::kI32And);
  PopResultToRegister(out);
}

void MacroAssembler::Switch(Register, Register value, int case_value_base,
                            Label** labels, int num_labels) {
  constexpr int kMaxChunk = 64;
  if (num_labels <= 0) return;
  for (int start = 0; start < num_labels; start += kMaxChunk) {
    const int count = std::min(kMaxChunk, num_labels - start);
    Block();
    for (int i = 0; i < count; ++i) Block();
    PushRegisterLocal(value);
    const int base = case_value_base + start;
    if (base != 0) {
      I32Const(base);
      emit_op(WasmByte::kI32Sub);
    }
    std::vector<uint32_t> targets(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) targets[i] = static_cast<uint32_t>(i);
    BrTable(base::VectorOf(targets), static_cast<uint32_t>(count));
    for (int i = 0; i < count; ++i) {
      End();
      jmp(labels[start + i]);
    }
    End();
  }
}

void MacroAssembler::BeginBaselineDispatch() {
  DCHECK_EQ(1, control_depth());
  set_records_call_return_address(true);
  ChargeHostFrame();
  SaveHostStackUsed();
  host_stack_local_valid_ = true;
  ReadResumeSegmentToState();
  Loop();
  Block();
  TryTable(WasmValType::kVoid, CatchKind::kCatch,
           wasm_builtin_abi::kExceptionTagIndex, 0);
  BeginLabelDispatch(kStateLocal, true);
}

void MacroAssembler::EnterBaselineFrame() {
  static_assert(kPCOnStackSize == kSystemPointerSize);
  PushRegisterLocal(kStackPointerRegister);
  I32Const(kSystemPointerSize + kPCOnStackSize);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PopResultToRegister(kStackPointerRegister);
  PushRegisterLocal(w15);
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  MemOp(WasmByte::kI32Store, 2, kSystemPointerSize);
  StoreWord(w15, 0, kFramePointerRegister);
  Move(kFramePointerRegister, w15);
}

void MacroAssembler::FinishBaselineDispatch(int frame_size) {
  EndLabelDispatch();
  End();
  Trap();
  End();
  RestoreHostStackUsed();
  SubImm(kStackPointerRegister, kFramePointerRegister,
         InterpreterFrameConstants::kFixedFrameSizeFromFp + frame_size);
  LoadWord(kContextRegister, kFramePointerRegister,
           StandardFrameConstants::kContextOffset);
#ifndef V8_JITLESS
  LoadWord(w14, kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kException));
  CheckSmi(w14);
  emit_op(WasmByte::kI32Eqz);
  If();
  LoadMap(w15, w14);
  Load(w15, w15, offsetof(Map, instance_type_) - kHeapObjectTag,
       WasmByte::kI32Load16U, 1);
  PushRegisterLocal(w15);
  I32Const(CODE_TYPE);
  emit_op(WasmByte::kI32Eq);
  If();
  LoadRoot(w15, RootIndex::kTheHoleValue);
  StoreWord(kRootRegister, IsolateData::GetOffset(IsolateFieldId::kException),
            w15);
  LoadSystemPointer(kJavaScriptCallCodeStartRegister, w14,
                    Code::kInstructionStartOffset - kHeapObjectTag);
  LoadWord(kJSFunctionRegister, kFramePointerRegister,
           StandardFrameConstants::kFunctionOffset);
  LoadWord(kJavaScriptCallArgCountRegister, kFramePointerRegister,
           StandardFrameConstants::kArgCOffset);
  ReleaseHostFrame();
  PushUniformBuiltinArgs();
  TailCall(kJavaScriptCallCodeStartRegister);
  End();
  End();
#endif
  LocalGet(kCallReturnAddressLocal);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  Move(kRuntimeCallArgCountRegister, 0);
  Move(kRuntimeCallArgvRegister, 0);
  LoadAddress(kRuntimeCallFunctionRegister,
              ExternalReference::Create(Runtime::kBaselineFindExceptionHandler));
  PushUniformBuiltinArgs();
  CallBuiltinWithPublishedCallerPc(Builtins::CEntry(2, ArgvMode::kStack));
  PopResultToRegister(kReturnRegister0);
  GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  PopResultToRegister(kReturnRegister1);
  LoadRoot(w15, RootIndex::kTerminationException);
  PushRegisterLocal(kReturnRegister0);
  PushRegisterLocal(w15);
  emit_op(WasmByte::kI32Eq);
  If();
  ReleaseHostFrame();
  AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
  PushUniformBuiltinArgs();
  TailCallBuiltin(Builtin::kRestartFrameTrampoline);
  End();
  LoadWord(kContextRegister, kFramePointerRegister,
           StandardFrameConstants::kContextOffset);
  SmiUntag(kReturnRegister1);
  PushRegisterLocal(kReturnRegister1);
  LocalSet(kStateLocal);
  Br(0);
  End();
  Trap();
  FinishUniformBody();
  set_records_call_return_address(false);
  End();
}

void MacroAssembler::PushMaglevFlag() { LocalGet(kMaglevFlagsLocal); }

void MacroAssembler::PopMaglevFlag() { LocalSet(kMaglevFlagsLocal); }

void MacroAssembler::SetMaglevFlag(Condition cc, Register lhs,
                                   const Operand& rhs) {
  PushCondition(cc, lhs, rhs);
  LocalSet(kMaglevFlagsLocal);
}

void MacroAssembler::PushMaglevFlagCondition(Condition cc) {
  LocalGet(kMaglevFlagsLocal);
  switch (cc) {
    case kEqual:
      emit_op(WasmByte::kI32Eqz);
      break;
    case kNotEqual:
      break;
    case kLessThan:
      I32Const(0);
      emit_op(WasmByte::kI32LtS);
      break;
    case kGreaterThanEqual:
      I32Const(0);
      emit_op(WasmByte::kI32GeS);
      break;
    case kLessThanEqual:
      I32Const(0);
      emit_op(WasmByte::kI32LeS);
      break;
    case kGreaterThan:
      I32Const(0);
      emit_op(WasmByte::kI32GtS);
      break;
    case kUnsignedLessThan:
      I32Const(0);
      emit_op(WasmByte::kI32LtU);
      break;
    case kUnsignedGreaterThanEqual:
      I32Const(0);
      emit_op(WasmByte::kI32GeU);
      break;
    case kUnsignedLessThanEqual:
      I32Const(0);
      emit_op(WasmByte::kI32LeU);
      break;
    case kUnsignedGreaterThan:
      I32Const(0);
      emit_op(WasmByte::kI32GtU);
      break;
    case kOverflow:
      break;
    case kNoOverflow:
      emit_op(WasmByte::kI32Eqz);
      break;
  }
}

void MacroAssembler::BeginMaglevCode() {
  EmitJsFunctionPrologue();
#ifndef V8_JITLESS
  set_records_call_return_address(true);
  BeginRestartFrameCatch();
#endif
  Loop();
  Block();
  TryTable(WasmValType::kVoid, CatchKind::kCatch,
           wasm_builtin_abi::kExceptionTagIndex, 0);
  BeginLabelDispatch(kStateLocal, true);
}

void MacroAssembler::BeginMaglevStructuredCode() {
  EmitJsFunctionPrologue();
#ifndef V8_JITLESS
  set_records_call_return_address(true);
  BeginRestartFrameCatch();
  BeginDeoptStubs();
#endif
  structured_maglev_active_ = true;
  structured_maglev_poisoned_ = false;
  structured_block_labels_.clear();
  structured_deopt_labels_.clear();
  structured_allowed_binds_.clear();
  structured_local_labels_.clear();
}

void MacroAssembler::FinishMaglevStructuredCode(int total_frame_slots) {
  DCHECK(structured_maglev_active_);
  DCHECK(structured_local_labels_.empty());
  FinishBlockGraph();
#ifndef V8_JITLESS
  static constexpr DeoptimizeKind kDeoptKinds[] = {
      DeoptimizeKind::kEager,
      DeoptimizeKind::kLazy,
      DeoptimizeKind::kLazyAfterFastCall,
  };
  bool ended_with_return = false;
  for (DeoptimizeKind kind : kDeoptKinds) {
    const bool used = EndDeoptStub(kind);
    if (used) {
      DCHECK_NE(kind, DeoptimizeKind::kLazyAfterFastCall);
      SpillNonParamRegistersForDeopt();
      ReleaseHostFrame();
      PushUniformBuiltinArgs();
      TailCallBuiltin(Deoptimizer::GetDeoptimizationEntry(kind));
    }
    ended_with_return = used;
  }
  if (!ended_with_return) Trap();
  End();
  End();
  LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kTerminationException);
  LoadWord(w14, kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kException));
  PushRegisterLocal(w14);
  PushRegisterLocal(kInterpreterAccumulatorRegister);
  emit_op(WasmByte::kI32Ne);
  BrIf(0);
  LoadAddress(kCArgRegs[0], ExternalReference::isolate_address());
  Move(kCArgRegs[1], kFramePointerRegister);
  LoadCallReturnAddress(kCArgRegs[2]);
  CallCFunction(ExternalReference::restart_frame_lazy_deopt_exit_function(), 3,
                0);
  PushRegisterLocal(kReturnRegister0);
  emit_op(WasmByte::kI32Eqz);
  BrIf(0);
  emit_op(WasmByte::kDrop);
  Move(w14, kReturnRegister0);
  LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kTerminationException);
  SubImm(kStackPointerRegister, kFramePointerRegister,
         (total_frame_slots - StandardFrameConstants::kFixedSlotCountAboveFp) *
             kSystemPointerSize);
  RestoreHostStackUsed();
  CallDeoptimizationEntry(
      Builtin::kDeoptimizationEntry_Lazy, w14,
      {kRootRegister, kFramePointerRegister, kInterpreterAccumulatorRegister});
  ReleaseHostFrame();
  Ret();
  End();
  ThrowRef();
#endif
  set_records_call_return_address(false);
  structured_maglev_active_ = false;
  structured_cfg_active_ = false;
  FinishUniformBody();
  End();
}

void MacroAssembler::RegisterStructuredMaglevBlock(Label* label,
                                                   uint32_t block_idx) {
  DCHECK(structured_maglev_active_);
  structured_block_labels_[label] = block_idx;
}

void MacroAssembler::BeginStructuredMaglevBlock(Label* label) {
  DCHECK(structured_maglev_active_);
  auto it = structured_block_labels_.find(label);
  if (it == structured_block_labels_.end()) {
    DCHECK(false && "Unregistered block label in structured Maglev");
    structured_maglev_poisoned_ = true;
    return;
  }
  BeginBlockBody(it->second);
}

void MacroAssembler::RegisterStructuredMaglevDeopt(Label* label,
                                                   DeoptimizeKind kind) {
  DCHECK(structured_maglev_active_);
  const int exit_size = kind == DeoptimizeKind::kEager
                            ? Deoptimizer::kEagerDeoptExitSize
                            : Deoptimizer::kLazyDeoptExitSize;
  structured_deopt_labels_[label] = {kind, exit_size};
}

void MacroAssembler::RegisterStructuredMaglevAllowedBind(Label* label) {
  DCHECK(structured_maglev_active_);
  structured_allowed_binds_.insert(label);
}

void MacroAssembler::BeginStructuredForwardLabel(Label* label) {
  DCHECK(structured_maglev_active_);
  Block();
  structured_local_labels_.push_back({label, control_depth(), false});
}

void MacroAssembler::EndStructuredForwardLabel(Label* label) {
  DCHECK(structured_maglev_active_);
  DCHECK(!structured_local_labels_.empty());
  DCHECK_EQ(structured_local_labels_.back().label, label);
  DCHECK(!structured_local_labels_.back().is_loop);
  DCHECK_EQ(structured_local_labels_.back().depth, control_depth());
  structured_local_labels_.pop_back();
  End();
  BindLabelPosition(label);
}

void MacroAssembler::BeginStructuredLoopLabel(Label* label) {
  DCHECK(structured_maglev_active_);
  Loop();
  BindLabelPosition(label);
  structured_local_labels_.push_back({label, control_depth(), true});
}

void MacroAssembler::EndStructuredLoopLabel(Label* label) {
  DCHECK(structured_maglev_active_);
  DCHECK(!structured_local_labels_.empty());
  DCHECK_EQ(structured_local_labels_.back().label, label);
  DCHECK(structured_local_labels_.back().is_loop);
  DCHECK_EQ(structured_local_labels_.back().depth, control_depth());
  structured_local_labels_.pop_back();
  End();
}

bool MacroAssembler::TryStructuredBind(Label* label) {
  if (!structured_maglev_active_) return false;
  if (structured_block_labels_.find(label) != structured_block_labels_.end() ||
      structured_deopt_labels_.find(label) != structured_deopt_labels_.end() ||
      structured_allowed_binds_.find(label) != structured_allowed_binds_.end()) {
    BindLabelPosition(label);
    return true;
  }
  DCHECK(false && "Unexpected local label bind in structured Maglev");
  structured_maglev_poisoned_ = true;
  BindLabelPosition(label);
  return true;
}

bool MacroAssembler::TryStructuredJump(Label* label) {
  if (!structured_maglev_active_) return false;
  for (auto it = structured_local_labels_.rbegin();
       it != structured_local_labels_.rend(); ++it) {
    if (it->label == label) {
      DCHECK_LE(it->depth, control_depth());
      Br(control_depth() - it->depth);
      return true;
    }
  }
  auto block_it = structured_block_labels_.find(label);
  if (block_it != structured_block_labels_.end()) {
    BranchToBlock(block_it->second);
    return true;
  }
  auto deopt_it = structured_deopt_labels_.find(label);
  if (deopt_it != structured_deopt_labels_.end()) {
    PublishDeoptExitAddress(label, deopt_it->second.exit_size);
    BranchToDeoptStub(deopt_it->second.kind);
    return true;
  }
  DCHECK(false && "Unknown label in structured Maglev jmp");
  structured_maglev_poisoned_ = true;
  Trap();
  return true;
}

bool MacroAssembler::TryStructuredBranchIf(Label* label, bool unlikely) {
  if (!structured_maglev_active_) return false;
  for (auto it = structured_local_labels_.rbegin();
       it != structured_local_labels_.rend(); ++it) {
    if (it->label == label) {
      DCHECK_LE(it->depth, control_depth());
      if (unlikely) RecordBranchHint(false);
      BrIf(control_depth() - it->depth);
      return true;
    }
  }
  auto block_it = structured_block_labels_.find(label);
  if (block_it != structured_block_labels_.end()) {
    BranchIfToBlock(block_it->second,
                    unlikely ? std::optional<bool>(false) : std::nullopt);
    return true;
  }
  auto deopt_it = structured_deopt_labels_.find(label);
  if (deopt_it != structured_deopt_labels_.end()) {
    RecordBranchHint(false);
    If();
    PublishDeoptExitAddress(label, deopt_it->second.exit_size);
    BranchToDeoptStub(deopt_it->second.kind);
    End();
    return true;
  }
  DCHECK(false && "Unknown label in structured Maglev BranchIf");
  structured_maglev_poisoned_ = true;
  emit_op(WasmByte::kDrop);
  return true;
}

void MacroAssembler::CallDeoptStub(Label* exit, int return_pc_offset,
                                   Label* shared_entry) {
  DCHECK_EQ(exit->pos(), pc_offset());
  while (pc_offset() < return_pc_offset) nop();
  PushCodeAddress(return_pc_offset);
  GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  jmp(shared_entry);
}

void MacroAssembler::FinishMaglevCode(int total_frame_slots) {
  EndLabelDispatch();
  End();
  Trap();
  End();
#ifndef V8_JITLESS
  RestoreHostStackUsed();
  SubImm(kStackPointerRegister, kFramePointerRegister,
         (total_frame_slots - StandardFrameConstants::kFixedSlotCountAboveFp) *
             kSystemPointerSize);
  LoadWord(w14, kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kException));
  LoadRoot(w15, RootIndex::kTerminationException);
  PushRegisterLocal(w14);
  PushRegisterLocal(w15);
  emit_op(WasmByte::kI32Eq);
  If();
  Throw(wasm_builtin_abi::kExceptionTagIndex);
  End();
  LoadAddress(kCArgRegs[0], ExternalReference::isolate_address());
  ComputeCodeStartAddress(kCArgRegs[1]);
  LoadCallReturnAddress(kCArgRegs[2]);
  Move(kCArgRegs[3], kFramePointerRegister);
  CallCFunction(ExternalReference::maglev_find_exception_handler_function(), 4,
                0);
  PushRegisterLocal(kReturnRegister0);
  I32Const(-1);
  emit_op(WasmByte::kI32Eq);
  If();
  Throw(wasm_builtin_abi::kExceptionTagIndex);
  End();
  Move(w14, kReturnRegister0);
  LoadWord(kReturnRegister0, kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kException));
  LoadRoot(w15, RootIndex::kTheHoleValue);
  StoreWord(kRootRegister, IsolateData::GetOffset(IsolateFieldId::kException),
            w15);
  PushRegisterLocal(w14);
  I32Const(0);
  emit_op(WasmByte::kI32LtS);
  If();
  I32Const(-2);
  PushRegisterLocal(w14);
  emit_op(WasmByte::kI32Sub);
  PopResultToRegister(w14);
  CallDeoptimizationEntry(
      Builtin::kDeoptimizationEntry_Lazy, w14,
      {kRootRegister, kFramePointerRegister, kInterpreterAccumulatorRegister});
  ReleaseHostFrame();
  Ret();
  End();
  PushRegisterLocal(w14);
  LocalSet(kStateLocal);
  Br(0);
#endif
  End();
  Trap();
#ifndef V8_JITLESS
  End();
  End();
  LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kTerminationException);
  LoadWord(w14, kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kException));
  PushRegisterLocal(w14);
  PushRegisterLocal(kInterpreterAccumulatorRegister);
  emit_op(WasmByte::kI32Ne);
  BrIf(0);
  LoadAddress(kCArgRegs[0], ExternalReference::isolate_address());
  Move(kCArgRegs[1], kFramePointerRegister);
  LoadCallReturnAddress(kCArgRegs[2]);
  CallCFunction(ExternalReference::restart_frame_lazy_deopt_exit_function(), 3,
                0);
  PushRegisterLocal(kReturnRegister0);
  emit_op(WasmByte::kI32Eqz);
  BrIf(0);
  emit_op(WasmByte::kDrop);
  Move(w14, kReturnRegister0);
  LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kTerminationException);
  SubImm(kStackPointerRegister, kFramePointerRegister,
         (total_frame_slots - StandardFrameConstants::kFixedSlotCountAboveFp) *
             kSystemPointerSize);
  RestoreHostStackUsed();
  CallDeoptimizationEntry(
      Builtin::kDeoptimizationEntry_Lazy, w14,
      {kRootRegister, kFramePointerRegister, kInterpreterAccumulatorRegister});
  ReleaseHostFrame();
  Ret();
  End();
  ThrowRef();
#endif
  set_records_call_return_address(false);
  FinishUniformBody();
  End();
}

bool MacroAssembler::TryAnalyzeBlockGraph(
    uint32_t block_count,
    const std::vector<std::pair<uint32_t, uint32_t>>& edges,
    std::vector<std::vector<CfgScopeSpec>>* out_opens_at) const {
  DCHECK_LT(0u, block_count);
  constexpr uint32_t kMaxStructuredBlocks = 4096;
  constexpr uint32_t kMaxStructuredControlDepth = 2048;
  constexpr uint32_t kNoScope = std::numeric_limits<uint32_t>::max();
  if (block_count > kMaxStructuredBlocks) return false;

  std::vector<bool> is_loop(block_count, false);
  std::vector<uint32_t> loop_end(block_count, 0);
  std::vector<uint32_t> block_open(block_count, kNoScope);
  for (const auto& [from, to] : edges) {
    DCHECK_LT(from, block_count);
    DCHECK_LT(to, block_count);
    if (to <= from) {
      is_loop[to] = true;
      loop_end[to] = std::max(loop_end[to], from);
    } else {
      block_open[to] = std::min(block_open[to], from);
    }
  }

  // O(V) loop closure: absorb any inner loop whose header lies inside [h, end].
  {
    std::vector<std::pair<uint32_t, uint32_t>> loop_stack;
    for (uint32_t h = block_count; h-- > 0;) {
      if (!is_loop[h]) continue;
      uint32_t end = loop_end[h];
      while (!loop_stack.empty() && loop_stack.back().first <= end) {
        end = std::max(end, loop_stack.back().second);
        loop_stack.pop_back();
      }
      loop_end[h] = end;
      loop_stack.push_back({h, end});
    }
  }

  // O(V + E) irreducibility check: compute the innermost loop strictly
  // enclosing each block (h < v <= loop_end[h]). Since loops are laminar after
  // closure, checking the innermost enclosing loop suffices for all ancestors.
  {
    std::vector<uint32_t> strict_enclosing_loop(block_count, kNoScope);
    std::vector<uint32_t> active_loops;
    for (uint32_t v = 0; v < block_count; ++v) {
      while (!active_loops.empty() && loop_end[active_loops.back()] < v) {
        active_loops.pop_back();
      }
      if (!active_loops.empty()) {
        strict_enclosing_loop[v] = active_loops.back();
      }
      if (is_loop[v]) active_loops.push_back(v);
    }
    for (const auto& [from, to] : edges) {
      const uint32_t h = strict_enclosing_loop[to];
      if (h != kNoScope && (from < h || from > loop_end[h])) {
        return false;
      }
    }
  }

  // O(V) laminar scope widening via monotonic stack ordered by ascending close.
  // Loops closing at `close` are processed innermost-first (largest header
  // first) before any forward block closing at `close` (block outside, loop
  // inside). Forward blocks widen leftward across crossing intervals until a
  // full fixpoint is reached; loop opens are fixed and reject crossings.
  {
    std::vector<std::vector<uint32_t>> loops_closing_at(block_count + 1);
    for (uint32_t h = block_count; h-- > 0;) {
      if (is_loop[h]) {
        loops_closing_at[loop_end[h] + 1].push_back(h);
      }
    }
    struct StackInterval {
      uint32_t open;
      uint32_t close;
    };
    std::vector<StackInterval> active;
    for (uint32_t close = 1; close <= block_count; ++close) {
      for (uint32_t h : loops_closing_at[close]) {
        while (!active.empty() && active.back().close > h) {
          if (active.back().open < h) return false;
          active.pop_back();
        }
        active.push_back({h, close});
      }
      if (close < block_count && block_open[close] != kNoScope) {
        uint32_t open = block_open[close];
        while (!active.empty() && active.back().close > open) {
          if (active.back().open < open) {
            open = active.back().open;
          }
          active.pop_back();
        }
        block_open[close] = open;
        active.push_back({open, close});
      }
    }
  }

  std::vector<std::vector<CfgScopeSpec>> opens_at(block_count);
  for (uint32_t h = 0; h < block_count; ++h) {
    if (is_loop[h]) {
      opens_at[h].push_back({true, loop_end[h] + 1});
    }
  }
  for (uint32_t t = 1; t < block_count; ++t) {
    if (block_open[t] != kNoScope) {
      opens_at[block_open[t]].push_back({false, t});
    }
  }
  for (uint32_t ao = 0; ao < block_count; ++ao) {
    std::sort(opens_at[ao].begin(), opens_at[ao].end(),
              [](const CfgScopeSpec& a, const CfgScopeSpec& b) {
                if (a.close != b.close) return a.close > b.close;
                return !a.is_loop && b.is_loop;
              });
  }

  // O(V + E) verification pass: verify exact LIFO nesting, depth limit, and
  // reachability of every edge target via O(1) active-target lookup tables.
  std::vector<std::vector<uint32_t>> edges_from(block_count);
  for (const auto& [from, to] : edges) edges_from[from].push_back(to);

  std::vector<ActiveCfgScope> sim_stack;
  std::vector<uint8_t> sim_loop_active(block_count, 0);
  std::vector<uint8_t> sim_block_active(block_count, 0);
  uint32_t max_depth = 0;
  for (uint32_t ao = 0; ao < block_count; ++ao) {
    while (!sim_stack.empty() && sim_stack.back().close == ao) {
      const ActiveCfgScope popped = sim_stack.back();
      sim_stack.pop_back();
      if (popped.is_loop) {
        sim_loop_active[popped.target] = 0;
      } else {
        sim_block_active[popped.target] = 0;
      }
    }
    for (const CfgScopeSpec& spec : opens_at[ao]) {
      if (!sim_stack.empty() && spec.close > sim_stack.back().close) {
        return false;
      }
      const uint32_t target = spec.is_loop ? ao : spec.close;
      if (spec.is_loop) {
        if (sim_loop_active[target]) return false;
        sim_loop_active[target] = 1;
      } else {
        if (sim_block_active[target]) return false;
        sim_block_active[target] = 1;
      }
      sim_stack.push_back({spec.is_loop, target, spec.close,
                           static_cast<uint32_t>(sim_stack.size()) + 1});
      max_depth = std::max(max_depth, static_cast<uint32_t>(sim_stack.size()));
    }
    if (max_depth > kMaxStructuredControlDepth) return false;
    for (uint32_t to : edges_from[ao]) {
      const bool want_loop = to <= ao;
      if (want_loop ? !sim_loop_active[to] : !sim_block_active[to]) {
        return false;
      }
    }
  }
  while (!sim_stack.empty() && sim_stack.back().close == block_count) {
    sim_stack.pop_back();
  }
  if (!sim_stack.empty()) return false;

  if (out_opens_at != nullptr) {
    *out_opens_at = std::move(opens_at);
  }
  return true;
}

void MacroAssembler::BeginBlockGraph(
    uint32_t block_count,
    const std::vector<std::pair<uint32_t, uint32_t>>& edges) {
  DCHECK_LT(0u, block_count);
  structured_cfg_active_ = false;
  current_cfg_block_ = 0;
  cfg_opens_at_.clear();
  cfg_scopes_.clear();
  cfg_loop_depth_.clear();
  cfg_block_depth_.clear();

  std::vector<std::vector<CfgScopeSpec>> opens_at;
  if (!TryAnalyzeBlockGraph(block_count, edges, &opens_at)) {
    EmitDispatchScaffold(block_count);
    return;
  }

  BeginBlockGraphPrecomputed(block_count, std::move(opens_at));
}

void MacroAssembler::BeginBlockGraphPrecomputed(
    uint32_t block_count, std::vector<std::vector<CfgScopeSpec>> opens_at) {
  DCHECK_LT(0u, block_count);
  structured_cfg_active_ = true;
  current_cfg_block_ = 0;
  cfg_opens_at_ = std::move(opens_at);
  cfg_scopes_.clear();
  cfg_loop_depth_.assign(block_count, kInvalidCfgDepth);
  cfg_block_depth_.assign(block_count, kInvalidCfgDepth);
}

void MacroAssembler::EmitDispatchScaffold(uint32_t block_count) {
  DCHECK_LT(0, block_count);
  Loop();
  dispatch_scaffold_depth_ = control_depth();
  for (uint32_t block = 0; block < block_count; ++block) Block();
  LocalGet(kStateLocal);
  std::vector<uint32_t> depths(block_count);
  for (uint32_t block = 0; block < block_count; ++block) depths[block] = block;
  BrTable(base::VectorOf(depths), block_count - 1);
  End();
}

void MacroAssembler::BeginBlockBody(uint32_t block) {
  if (!structured_cfg_active_) {
    if (block != 0) End();
    return;
  }
  while (!cfg_scopes_.empty() && cfg_scopes_.back().close == block) {
    const ActiveCfgScope popped = cfg_scopes_.back();
    cfg_scopes_.pop_back();
    if (popped.is_loop) {
      cfg_loop_depth_[popped.target] = kInvalidCfgDepth;
    } else {
      cfg_block_depth_[popped.target] = kInvalidCfgDepth;
    }
    End();
  }
  for (const CfgScopeSpec& spec : cfg_opens_at_[block]) {
    if (spec.is_loop) {
      Loop();
      const uint32_t depth = control_depth();
      cfg_scopes_.push_back({true, block, spec.close, depth});
      cfg_loop_depth_[block] = depth;
    } else {
      Block();
      const uint32_t depth = control_depth();
      cfg_scopes_.push_back({false, spec.close, spec.close, depth});
      cfg_block_depth_[spec.close] = depth;
    }
  }
  current_cfg_block_ = block;
}

uint32_t MacroAssembler::StructuredBranchDepth(uint32_t target) const {
  CHECK(structured_cfg_active_);
  CHECK_LT(target, cfg_loop_depth_.size());
  const bool want_loop = target <= current_cfg_block_;
  const uint32_t depth =
      want_loop ? cfg_loop_depth_[target] : cfg_block_depth_[target];
  CHECK_NE(depth, kInvalidCfgDepth);
  CHECK_LE(depth, control_depth());
  return control_depth() - depth;
}

void MacroAssembler::BranchToBlock(uint32_t block) {
  if (structured_cfg_active_) {
    Br(StructuredBranchDepth(block));
    return;
  }
  DCHECK_LE(2, dispatch_scaffold_depth_);
  DCHECK_LE(dispatch_scaffold_depth_, control_depth());
  I32Const(static_cast<int32_t>(block));
  LocalSet(kStateLocal);
  Br(control_depth() - dispatch_scaffold_depth_);
}

void MacroAssembler::BranchIfToBlock(uint32_t block, std::optional<bool> hint) {
  if (structured_cfg_active_) {
    if (hint.has_value()) RecordBranchHint(*hint);
    BrIf(StructuredBranchDepth(block));
    return;
  }
  if (hint.has_value()) RecordBranchHint(*hint);
  If();
  BranchToBlock(block);
  End();
}

void MacroAssembler::BranchToBlockIfElse(uint32_t true_block,
                                         uint32_t false_block,
                                         std::optional<bool> true_hint) {
  if (structured_cfg_active_) {
    BranchIfToBlock(true_block, true_hint);
    BranchToBlock(false_block);
    return;
  }
  if (true_hint.has_value()) RecordBranchHint(*true_hint);
  If();
  BranchToBlock(true_block);
  Else();
  BranchToBlock(false_block);
  End();
}

void MacroAssembler::LoadTaggedField(Register destination, MemOperand src) {
  LoadWord(destination, src);
}

void MacroAssembler::SmiTag(Register destination, Register value) {
  Move(destination, value);
  SmiTag(destination);
}

void MacroAssembler::SmiToInt32(Register destination, Register value) {
  SmiUntag(destination, value);
}

void MacroAssembler::SmiUntagField(Register destination, MemOperand src) {
  LoadWord(destination, src);
  SmiUntag(destination);
}

void MacroAssembler::CmpTagged(Register lhs, Register rhs) {
  SetMaglevFlag(kNotEqual, lhs, Operand(rhs));
}

void MacroAssembler::JumpIfEqual(Register reg, int32_t value, Label* target) {
  CompareAndBranch(kEqual, reg, Operand(value), target);
}

void MacroAssembler::JumpIfMarking(Label* is_marking, Label::Distance) {
  Load(w15, kRootRegister, IsolateData::is_marking_flag_offset(),
       WasmByte::kI32Load8U, 0);
  PushRegisterLocal(w15);
  BranchIf(is_marking);
}

MemOperand MacroAssembler::ExternalReferenceAsOperand(
    ExternalReference reference, Register scratch) {
  if (root_array_available()) {
    if (reference.IsIsolateFieldId()) {
      return MemOperand(kRootRegister, reference.offset_from_root_register());
    }
    if (options().enable_root_relative_access ||
        (options().isolate_independent_code &&
         IsAddressableThroughRootRegister(isolate(), reference))) {
      intptr_t offset =
          RootRegisterOffsetForExternalReference(isolate(), reference);
      if (is_int32(offset)) {
        return MemOperand(kRootRegister, static_cast<int32_t>(offset));
      }
    }
  }
  LoadAddress(scratch, reference);
  return MemOperand(scratch, 0);
}

MemOperand MacroAssembler::ExternalReferenceAsOperand(IsolateFieldId id) {
  return MemOperand(kRootRegister, IsolateData::GetOffset(id));
}

int MacroAssembler::PushAll(RegList registers) {
  const int count = registers.Count();
  if (count == 0) return 0;
  const int bytes = count * kSystemPointerSize;
  if (count >= 2 && !registers.has(w15)) {
    PushRegisterLocal(kStackPointerRegister);
    I32Const(bytes);
    emit_op(WasmByte::kI32Sub);
    TeeRegisterLocal(w15);
    PopResultToRegister(kStackPointerRegister);
    int slot = count - 1;
    for (Register reg : registers) {
      StoreWord(w15, slot * kSystemPointerSize, reg);
      --slot;
    }
    return bytes;
  }
  SubImm(kStackPointerRegister, kStackPointerRegister, bytes);
  int slot = count - 1;
  for (Register reg : registers) {
    StoreWord(kStackPointerRegister, slot * kSystemPointerSize, reg);
    --slot;
  }
  return bytes;
}

int MacroAssembler::PopAll(RegList registers) {
  const int count = registers.Count();
  if (count == 0) return 0;
  const int bytes = count * kSystemPointerSize;
  if (count >= 2 && !registers.has(w15)) {
    Move(w15, kStackPointerRegister);
    int slot = count - 1;
    for (Register reg : registers) {
      LoadWord(reg, w15, slot * kSystemPointerSize);
      --slot;
    }
    AddImm(kStackPointerRegister, w15, bytes);
    return bytes;
  }
  int slot = count - 1;
  for (Register reg : registers) {
    LoadWord(reg, kStackPointerRegister, slot * kSystemPointerSize);
    --slot;
  }
  AddImm(kStackPointerRegister, kStackPointerRegister, bytes);
  return bytes;
}

int MacroAssembler::PushAll(DoubleRegList registers, int stack_slot_size) {
  const int count = registers.Count();
  if (count == 0) return 0;
  const int bytes = count * stack_slot_size;
  if (count >= 2) {
    PushRegisterLocal(kStackPointerRegister);
    I32Const(bytes);
    emit_op(WasmByte::kI32Sub);
    TeeRegisterLocal(w15);
    PopResultToRegister(kStackPointerRegister);
    int offset = 0;
    for (DoubleRegister reg : registers) {
      if (stack_slot_size == kDoubleSize) {
        StoreFp(w15, offset, reg, WasmByte::kF64Store, 3);
      } else {
        DCHECK_EQ(stack_slot_size, 2 * kDoubleSize);
        StoreSimd128(w15, offset, reg);
      }
      offset += stack_slot_size;
    }
    return bytes;
  }
  SubImm(kStackPointerRegister, kStackPointerRegister, bytes);
  int offset = 0;
  for (DoubleRegister reg : registers) {
    if (stack_slot_size == kDoubleSize) {
      StoreFp(kStackPointerRegister, offset, reg, WasmByte::kF64Store, 3);
    } else {
      DCHECK_EQ(stack_slot_size, 2 * kDoubleSize);
      StoreSimd128(kStackPointerRegister, offset, reg);
    }
    offset += stack_slot_size;
  }
  return bytes;
}

int MacroAssembler::PopAll(DoubleRegList registers, int stack_slot_size) {
  const int count = registers.Count();
  if (count == 0) return 0;
  const int bytes = count * stack_slot_size;
  if (count >= 2) {
    Move(w15, kStackPointerRegister);
    int offset = 0;
    for (DoubleRegister reg : registers) {
      if (stack_slot_size == kDoubleSize) {
        LoadFp(reg, w15, offset, WasmByte::kF64Load, 3);
      } else {
        DCHECK_EQ(stack_slot_size, 2 * kDoubleSize);
        LoadSimd128(reg, w15, offset);
      }
      offset += stack_slot_size;
    }
    AddImm(kStackPointerRegister, w15, bytes);
    return bytes;
  }
  int offset = 0;
  for (DoubleRegister reg : registers) {
    if (stack_slot_size == kDoubleSize) {
      LoadFp(reg, kStackPointerRegister, offset, WasmByte::kF64Load, 3);
    } else {
      DCHECK_EQ(stack_slot_size, 2 * kDoubleSize);
      LoadSimd128(reg, kStackPointerRegister, offset);
    }
    offset += stack_slot_size;
  }
  AddImm(kStackPointerRegister, kStackPointerRegister, bytes);
  return bytes;
}

void MacroAssembler::CallRecordWriteStub(Register object, Register slot_address,
                                         SaveFPRegsMode fp_mode) {
  const int return_address = PublishReturnAddress();
  PushWriteBarrierArgs(object, slot_address);
  CallBuiltinWithPublishedCallerPc(Builtins::RecordWrite(fp_mode));
  BindReturnAddress(return_address);
}

void MacroAssembler::PreCheckSkippedWriteBarrier(Register object,
                                                 Register value,
                                                 Register scratch, Label* ok) {
  DCHECK(!AreAliased(object, scratch));
  DCHECK(!AreAliased(value, scratch));
  LoadWord(scratch, kRootRegister, IsolateData::last_young_allocation_offset());
  PushRegisterLocal(object);
  I32Const(kHeapObjectTag);
  emit_op(WasmByte::kI32Sub);
  PushRegisterLocal(scratch);
  emit_op(WasmByte::kI32Eq);
  BranchIf(ok);
}

void MacroAssembler::CallVerifySkippedWriteBarrierStubSaveRegisters(
    Register object, Register value, SaveFPRegsMode fp_mode) {
  USE(fp_mode);
  LoadAddress(w15, ExternalReference::verify_skipped_write_barrier());
  const int return_address = PublishReturnAddress();
  PushRegisterLocal(object);
  PushRegisterLocal(value);
  PushRegisterLocal(w15);
  CallIndirect(wasm_builtin_abi::I32VoidCallTypeIndex(2),
               wasm_builtin_abi::kFunctionTableIndex);
  BindReturnAddress(return_address);
}

void MacroAssembler::TryLoadOptimizedOsrCode(Register scratch_and_result,
                                             CodeKind min_opt_level,
                                             Register feedback_vector,
                                             FeedbackSlot slot,
                                             Label* on_result,
                                             Label::Distance) {
  if (structured_maglev_active_) {
    Label fallthrough;
    BeginStructuredForwardLabel(&fallthrough);
    LoadTaggedField(scratch_and_result, feedback_vector,
                    FeedbackVector::OffsetOfElementAt(slot.ToInt()));
    LoadWeakValue(scratch_and_result, scratch_and_result, &fallthrough);
    LoadTaggedField(scratch_and_result, scratch_and_result,
                    offsetof(CodeWrapper, code_));
    LoadWord(w15, scratch_and_result, Code::kFlagsOffset - kHeapObjectTag);
    PushRegisterLocal(w15);
    I32Const(1 << Code::kMarkedForDeoptimizationBit);
    emit_op(WasmByte::kI32And);
    If();
    Move(scratch_and_result,
         static_cast<int32_t>(kClearedWeakHeapObjectLower32));
    StoreWord(feedback_vector,
              FeedbackVector::OffsetOfElementAt(slot.ToInt()) - kHeapObjectTag,
              scratch_and_result);
    Else();
    if (min_opt_level == CodeKind::TURBOFAN_JS) {
      PushRegisterLocal(w15);
      I32Const(1 << Code::kIsTurbofannedBit);
      emit_op(WasmByte::kI32And);
      BranchIf(on_result);
    } else {
      jmp(on_result);
    }
    End();
    EndStructuredForwardLabel(&fallthrough);
    return;
  }
  Label fallthrough, clear_slot;
  LoadTaggedField(scratch_and_result, feedback_vector,
                  FeedbackVector::OffsetOfElementAt(slot.ToInt()));
  LoadWeakValue(scratch_and_result, scratch_and_result, &fallthrough);
  LoadTaggedField(scratch_and_result, scratch_and_result,
                  offsetof(CodeWrapper, code_));
  LoadWord(w15, scratch_and_result, Code::kFlagsOffset - kHeapObjectTag);
  PushRegisterLocal(w15);
  I32Const(1 << Code::kMarkedForDeoptimizationBit);
  emit_op(WasmByte::kI32And);
  BranchIf(&clear_slot);
  if (min_opt_level == CodeKind::TURBOFAN_JS) {
    PushRegisterLocal(w15);
    I32Const(1 << Code::kIsTurbofannedBit);
    emit_op(WasmByte::kI32And);
    BranchIf(on_result);
    jmp(&fallthrough);
  } else {
    jmp(on_result);
  }
  bind(&clear_slot);
  Move(scratch_and_result, static_cast<int32_t>(kClearedWeakHeapObjectLower32));
  StoreWord(feedback_vector,
            FeedbackVector::OffsetOfElementAt(slot.ToInt()) - kHeapObjectTag,
            scratch_and_result);
  bind(&fallthrough);
}

void MacroAssembler::FinishBlockGraph() {
  if (!structured_cfg_active_) {
    End();
    Trap();
    return;
  }
  while (!cfg_scopes_.empty()) {
    const ActiveCfgScope popped = cfg_scopes_.back();
    cfg_scopes_.pop_back();
    if (popped.is_loop) {
      cfg_loop_depth_[popped.target] = kInvalidCfgDepth;
    } else {
      cfg_block_depth_[popped.target] = kInvalidCfgDepth;
    }
    End();
  }
  cfg_loop_depth_.clear();
  cfg_block_depth_.clear();
  structured_cfg_active_ = false;
  Trap();
}

}  // namespace internal
}  // namespace v8

#endif
