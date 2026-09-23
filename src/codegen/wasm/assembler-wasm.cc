// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/wasm/assembler-wasm.h"

#if V8_TARGET_ARCH_WASM

#include <algorithm>

#include "src/base/bits.h"
#include "src/base/memory.h"
#include "src/codegen/assembler-inl.h"
#include "src/codegen/code-desc.h"
#include "src/codegen/safepoint-table-base.h"
#include "src/execution/isolate.h"
#include "src/objects/instruction-stream.h"
#include "src/utils/memcopy.h"
#include "src/wasm/leb-helper.h"

namespace v8 {
namespace internal {

bool CpuFeatures::SupportsSimd128() { return false; }

void CpuFeatures::ProbeImpl(bool cross_compile) {}

void CpuFeatures::PrintInformation() {}

const int RelocInfo::kApplyMask = 0;

bool RelocInfo::IsCodedSpecially() { return false; }

bool RelocInfo::IsInConstantPool() { return false; }

uint32_t RelocInfo::wasm_call_tag() const { UNREACHABLE(); }

Assembler::Assembler(const AssemblerOptions& options,
                     std::unique_ptr<AssemblerBuffer> buffer)
    : AssemblerBase(options, std::move(buffer)) {}

void Assembler::GetCode(Isolate* isolate, CodeDesc* desc) {
  GetCode(isolate->main_thread_local_isolate(), desc);
}

void Assembler::GetCode(LocalIsolate* isolate, CodeDesc* desc,
                        SafepointTableBuilderBase* safepoint_table_builder,
                        int handler_table_offset) {
  DataAlign(InstructionStream::kMetadataAlignment);
  DCHECK_EQ(0, control_depth_);

  AllocateAndInstallRequestedHeapNumbers(isolate);

  const int code_comments_size = WriteCodeComments();

  const int instruction_size = pc_offset();
  const int jump_table_info_offset = instruction_size;
  const int code_comments_offset = jump_table_info_offset - code_comments_size;
  const int constant_pool_offset = code_comments_offset;
  const int handler_table_offset2 = (handler_table_offset == kNoHandlerTable)
                                        ? constant_pool_offset
                                        : handler_table_offset;
  const int safepoint_table_offset =
      (safepoint_table_builder == kNoSafepointTable)
          ? handler_table_offset2
          : safepoint_table_builder->safepoint_table_offset();
  CodeDesc::Initialize(desc, this, safepoint_table_offset,
                       handler_table_offset2, constant_pool_offset,
                       code_comments_offset, jump_table_info_offset,
                       buffer_->size());
}

void Assembler::Align(int m) {
  DCHECK(base::bits::IsPowerOfTwo(m));
  while ((pc_offset() & (m - 1)) != 0) nop();
}

void Assembler::DataAlign(int m) {
  DCHECK(m >= 2 && base::bits::IsPowerOfTwo(m));
  if (control_depth_ != 0) {
    DCHECK_EQ(1, control_depth_);
    End();
  }
  while ((pc_offset() & (m - 1)) != 0) db(0);
}

void Assembler::BeginFunctionBody() {
  DCHECK_EQ(0, control_depth_);
  control_depth_ = 1;
}

void Assembler::nop() {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kNop);
}

void Assembler::db(uint8_t data) {
  EnsureSpace ensure_space(this);
  emit_u8(data);
}

void Assembler::dd(uint32_t data) {
  EnsureSpace ensure_space(this);
  base::WriteLittleEndianValue(reinterpret_cast<Address>(pc_), data);
  pc_ += sizeof(data);
}

void Assembler::RecordRelocInfo(RelocInfo::Mode rmode, intptr_t data) {
  UNREACHABLE();
}

void Assembler::emit_op(WasmByte opcode) {
  EnsureSpace ensure_space(this);
  emit(opcode);
}

void Assembler::emit_op(WasmNumericOpcode opcode) {
  EnsureSpace ensure_space(this);
  emit_u8(0xfc);
  emit_u32v(static_cast<uint8_t>(opcode));
}

void Assembler::emit_u32v(uint32_t value) {
  wasm::LEBHelper::write_u32v(&pc_, value);
}

void Assembler::write_u32v_padded(uint8_t* dst, uint32_t value) {
  for (size_t i = 0; i < wasm::kPaddedVarInt32Size - 1; ++i) {
    dst[i] = static_cast<uint8_t>(((value >> (7 * i)) & 0x7f) | 0x80);
  }
  dst[wasm::kPaddedVarInt32Size - 1] =
      static_cast<uint8_t>(value >> (7 * (wasm::kPaddedVarInt32Size - 1)));
}

void Assembler::emit_u32v_padded(uint32_t value) {
  write_u32v_padded(pc_, value);
  pc_ += wasm::kPaddedVarInt32Size;
}

void Assembler::emit_relocatable_u32v(WasmRelocation::Kind kind,
                                      uint32_t value) {
  wasm_relocations_.push_back(
      {kind, static_cast<uint32_t>(pc_offset()), value});
  emit_u32v_padded(value);
}

void Assembler::LocalGet(uint32_t index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kLocalGet);
  emit_u32v(index);
}

void Assembler::LocalSet(uint32_t index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kLocalSet);
  emit_u32v(index);
}

void Assembler::GlobalGet(uint32_t index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kGlobalGet);
  emit_relocatable_u32v(WasmRelocation::Kind::kGlobalIndex, index);
}

void Assembler::GlobalSet(uint32_t index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kGlobalSet);
  emit_relocatable_u32v(WasmRelocation::Kind::kGlobalIndex, index);
}

void Assembler::I32Const(int32_t value) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kI32Const);
  wasm::LEBHelper::write_i32v(&pc_, value);
}

void Assembler::I64Const(int64_t value) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kI64Const);
  wasm::LEBHelper::write_i64v(&pc_, value);
}

void Assembler::F32Const(float value) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kF32Const);
  base::WriteLittleEndianValue(reinterpret_cast<Address>(pc_), value);
  pc_ += sizeof(value);
}

void Assembler::F64Const(double value) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kF64Const);
  base::WriteLittleEndianValue(reinterpret_cast<Address>(pc_), value);
  pc_ += sizeof(value);
}

int Assembler::I32ConstCodeAddress(int target_offset) {
  DCHECK_LE(0, target_offset);
  DCHECK_LE(target_offset, pc_offset());
  EnsureSpace ensure_space(this);
  emit(WasmByte::kI32Const);
  const int position = pc_offset();
  emit_relocatable_u32v(WasmRelocation::Kind::kCodeAddress,
                        static_cast<uint32_t>(target_offset));
  return position;
}

void Assembler::PatchCodeAddress(int position, int target_offset) {
  DCHECK_LE(0, target_offset);
  DCHECK_LE(target_offset, pc_offset());
  auto it = std::find_if(wasm_relocations_.rbegin(), wasm_relocations_.rend(),
                         [position](const WasmRelocation& relocation) {
                           return relocation.offset ==
                                  static_cast<uint32_t>(position);
                         });
  DCHECK(it != wasm_relocations_.rend());
  DCHECK_EQ(WasmRelocation::Kind::kCodeAddress, it->kind);
  it->value = static_cast<uint32_t>(target_offset);
  write_u32v_padded(buffer_start_ + position, it->value);
}

void Assembler::MemOp(WasmByte opcode, uint32_t align_log2, uint32_t offset) {
  EnsureSpace ensure_space(this);
  emit(opcode);
  emit_u32v(align_log2);
  emit_u32v(offset);
}

void Assembler::AtomicMemOp(WasmAtomicOpcode opcode, uint32_t align_log2,
                            uint32_t offset) {
  EnsureSpace ensure_space(this);
  emit_u8(0xfe);
  emit_u32v(static_cast<uint8_t>(opcode));
  emit_u32v(align_log2);
  emit_u32v(offset);
}

void Assembler::Block(WasmValType type) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kBlock);
  emit_valtype(type);
  ++control_depth_;
}

void Assembler::Loop(WasmValType type) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kLoop);
  emit_valtype(type);
  ++control_depth_;
}

void Assembler::If(WasmValType type) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kIf);
  emit_valtype(type);
  ++control_depth_;
}

void Assembler::Else() {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kElse);
}

void Assembler::End() {
  DCHECK_LT(0, control_depth_);
  if (control_depth_ == 1) {
    while (((pc_offset() + 1) & (InstructionStream::kMetadataAlignment - 1)) !=
           0) {
      nop();
    }
  }
  EnsureSpace ensure_space(this);
  emit(WasmByte::kEnd);
  --control_depth_;
}

void Assembler::TryTable(WasmValType type, CatchKind kind, uint32_t tag,
                         uint32_t depth) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kTryTable);
  emit_valtype(type);
  emit_u32v(1);
  emit_u8(static_cast<uint8_t>(kind));
  if (kind == CatchKind::kCatch || kind == CatchKind::kCatchRef) {
    emit_relocatable_u32v(WasmRelocation::Kind::kTagIndex, tag);
  }
  emit_u32v(depth);
  ++control_depth_;
}

void Assembler::Throw(uint32_t tag) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kThrow);
  emit_relocatable_u32v(WasmRelocation::Kind::kTagIndex, tag);
}

void Assembler::ThrowRef() {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kThrowRef);
}

void Assembler::Br(uint32_t depth) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kBr);
  emit_u32v(depth);
}

void Assembler::BrIf(uint32_t depth) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kBrIf);
  emit_u32v(depth);
}

void Assembler::BrTable(base::Vector<const uint32_t> depths,
                        uint32_t default_depth) {
  {
    EnsureSpace ensure_space(this);
    emit(WasmByte::kBrTable);
    emit_u32v(static_cast<uint32_t>(depths.size()));
  }
  for (uint32_t depth : depths) {
    EnsureSpace ensure_space(this);
    emit_u32v(depth);
  }
  EnsureSpace ensure_space(this);
  emit_u32v(default_depth);
}

void Assembler::Return() {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kReturn);
}

void Assembler::Call(uint32_t function_index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kCall);
  emit_relocatable_u32v(WasmRelocation::Kind::kFunctionIndex, function_index);
}

void Assembler::CallIndirect(uint32_t type_index, uint32_t table_index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kCallIndirect);
  emit_relocatable_u32v(WasmRelocation::Kind::kTypeIndex, type_index);
  emit_relocatable_u32v(WasmRelocation::Kind::kTableNumber, table_index);
}

void Assembler::ReturnCall(uint32_t function_index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kReturnCall);
  emit_relocatable_u32v(WasmRelocation::Kind::kFunctionIndex, function_index);
}

void Assembler::ReturnCallIndirect(uint32_t type_index, uint32_t table_index) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kReturnCallIndirect);
  emit_relocatable_u32v(WasmRelocation::Kind::kTypeIndex, type_index);
  emit_relocatable_u32v(WasmRelocation::Kind::kTableNumber, table_index);
}

void Assembler::GrowBuffer() {
  DCHECK(buffer_overflow());
  DCHECK_EQ(buffer_start_, buffer_->start());

  int new_size = ComputeNewBufferSize(BufferGrowthStrategy::kDouble);
  std::unique_ptr<AssemblerBuffer> new_buffer = buffer_->Grow(new_size);
  DCHECK_EQ(new_size, new_buffer->size());
  uint8_t* new_start = new_buffer->start();

  const int code_size = pc_offset();
  MemMove(new_start, buffer_start_, code_size);
  buffer_ = std::move(new_buffer);
  buffer_start_ = new_start;
  pc_ = new_start + code_size;

  DCHECK(!buffer_overflow());
}

}  // namespace internal
}  // namespace v8

#endif
