// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/wasm/assembler-wasm.h"

#if V8_TARGET_ARCH_WASM

#include <algorithm>
#include <limits>

#include "src/base/bits.h"
#include "src/base/memory.h"
#include "src/codegen/assembler-inl.h"
#include "src/codegen/code-desc.h"
#include "src/codegen/safepoint-table-base.h"
#include "src/codegen/wasm/code-dispatch-wasm.h"
#include "src/execution/isolate.h"
#include "src/objects/instruction-stream.h"
#include "src/utils/memcopy.h"
#include "src/wasm/leb-helper.h"

#if V8_ENABLE_WEBASSEMBLY
#include "src/wasm/wasm-limits.h"
#endif

namespace v8 {
namespace internal {

namespace {

bool IsRewrittenAtInstall(WasmRelocation::Kind kind) {
  switch (kind) {
    case WasmRelocation::Kind::kFunctionIndex:
    case WasmRelocation::Kind::kFunctionPointer:
    case WasmRelocation::Kind::kCallEntryFunctionIndex:
    case WasmRelocation::Kind::kCodeOffset:
      return true;
    case WasmRelocation::Kind::kCodeAddress:
    case WasmRelocation::Kind::kTypeIndex:
    case WasmRelocation::Kind::kTableNumber:
    case WasmRelocation::Kind::kGlobalIndex:
    case WasmRelocation::Kind::kTagIndex:
      return false;
  }
  UNREACHABLE();
}

}  // namespace

bool CpuFeatures::SupportsSimd128() { return false; }

void CpuFeatures::ProbeImpl(bool cross_compile) {
  CodeDispatch::CheckCallEntryTargetRange();
}

void CpuFeatures::PrintInformation() {}

const int RelocInfo::kApplyMask = 0;

bool RelocInfo::IsCodedSpecially() { return false; }

bool RelocInfo::IsInConstantPool() { return false; }

uint32_t RelocInfo::wasm_call_tag() const {
  DCHECK(rmode_ == WASM_CALL || rmode_ == WASM_STUB_CALL);
  return static_cast<uint32_t>(Assembler::ReadPaddedPointer(pc_));
}

Assembler::Assembler(const AssemblerOptions& options,
                     std::unique_ptr<AssemblerBuffer> buffer)
    : AssemblerBase(options, std::move(buffer)) {
  reloc_info_writer.Reposition(buffer_start_ + buffer_->size(), pc_);
}

Address Assembler::target_address_at(Address pc, Address constant_pool) {
  return ReadPaddedPointer(pc);
}

void Assembler::set_target_address_at(Address pc, Address constant_pool,
                                      Address target,
                                      WritableJitAllocation* jit_allocation,
                                      ICacheFlushMode icache_flush_mode) {
  WritePaddedPointer(jit_allocation, pc, target);
}

uint32_t Assembler::uint32_constant_at(Address pc, Address constant_pool) {
  return static_cast<uint32_t>(ReadPaddedI32(pc));
}

void Assembler::set_uint32_constant_at(Address pc, Address constant_pool,
                                       uint32_t new_constant,
                                       WritableJitAllocation* jit_allocation,
                                       ICacheFlushMode icache_flush_mode) {
  WritePaddedI32(jit_allocation, pc, static_cast<int32_t>(new_constant));
}

int32_t Assembler::ReadPaddedI32(Address position) {
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(position);
  uint32_t result = 0;
  for (size_t i = 0; i < wasm::kPaddedVarInt32Size; ++i) {
    DCHECK_EQ(i + 1 < wasm::kPaddedVarInt32Size, (bytes[i] & 0x80) != 0);
    result |= static_cast<uint32_t>(bytes[i] & 0x7f) << (7 * i);
  }
  return static_cast<int32_t>(result);
}

void Assembler::WritePaddedI32(uint8_t* position, int32_t value) {
  for (size_t i = 0; i < wasm::kPaddedVarInt32Size - 1; ++i) {
    position[i] = static_cast<uint8_t>(((value >> (7 * i)) & 0x7f) | 0x80);
  }
  position[wasm::kPaddedVarInt32Size - 1] = static_cast<uint8_t>(
      (value >> (7 * (wasm::kPaddedVarInt32Size - 1))) & 0x7f);
}

void Assembler::WritePaddedI32(WritableJitAllocation* jit_allocation,
                               Address position, int32_t value) {
  uint8_t bytes[wasm::kPaddedVarInt32Size];
  WritePaddedI32(bytes, value);
  for (size_t i = 0; i < wasm::kPaddedVarInt32Size; ++i) {
    if (jit_allocation) {
      jit_allocation->WriteUnalignedValue(position + i, bytes[i]);
    } else {
      base::WriteUnalignedValue(position + i, bytes[i]);
    }
  }
}

Address Assembler::ReadPaddedPointer(Address position) {
  constexpr size_t kSize = kWasmPointerOps.padded_constant_size;
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(position);
  uint64_t result = 0;
  for (size_t i = 0; i < kSize; ++i) {
    DCHECK_EQ(i + 1 < kSize, (bytes[i] & 0x80) != 0);
    result |= static_cast<uint64_t>(bytes[i] & 0x7f) << (7 * i);
  }
  return static_cast<Address>(result);
}

void Assembler::WritePaddedPointer(uint8_t* position, Address value) {
  constexpr size_t kSize = kWasmPointerOps.padded_constant_size;
  const int64_t signed_value = static_cast<intptr_t>(value);
  for (size_t i = 0; i < kSize - 1; ++i) {
    position[i] =
        static_cast<uint8_t>(((signed_value >> (7 * i)) & 0x7f) | 0x80);
  }
  position[kSize - 1] =
      static_cast<uint8_t>((signed_value >> (7 * (kSize - 1))) & 0x7f);
}

void Assembler::WritePaddedPointer(WritableJitAllocation* jit_allocation,
                                   Address position, Address value) {
  uint8_t bytes[kWasmPointerOps.padded_constant_size];
  WritePaddedPointer(bytes, value);
  for (size_t i = 0; i < kWasmPointerOps.padded_constant_size; ++i) {
    if (jit_allocation) {
      jit_allocation->WriteUnalignedValue(position + i, bytes[i]);
    } else {
      base::WriteUnalignedValue(position + i, bytes[i]);
    }
  }
}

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
  DCHECK_LE(pc_, reloc_info_writer.pos());
  const int reloc_info_offset =
      static_cast<int>(reloc_info_writer.pos() - buffer_->start());
  CodeDesc::Initialize(desc, this, safepoint_table_offset,
                       handler_table_offset2, constant_pool_offset,
                       code_comments_offset, jump_table_info_offset,
                       reloc_info_offset);
  if (has_code_header_ && buffer_->IsExternal()) {
    if (constant_pool_slots_.empty()) {
      CodeDispatch::RegisterInPlaceCode(*desc);
    } else {
      CodeDispatch::Release(reinterpret_cast<Address>(desc->buffer),
                            static_cast<size_t>(desc->instruction_size()));
    }
  }
}

base::Vector<const uint8_t> Assembler::relocation_info() const {
  const uint8_t* start = reloc_info_writer.pos();
  return {start, static_cast<size_t>(buffer_start_ + buffer_->size() - start)};
}

std::vector<WasmRelocation> Assembler::wasm_relocations() const {
  return ReadWasmRelocations({buffer_start_, static_cast<size_t>(pc_offset())},
                             relocation_info());
}

std::vector<WasmRelocation> Assembler::ReadWasmRelocations(
    base::Vector<uint8_t> instructions,
    base::Vector<const uint8_t> relocation_info) {
  std::vector<WasmRelocation> relocations;
  for (RelocIterator it(instructions, relocation_info, kNullAddress,
                        RelocInfo::ModeMask(RelocInfo::WASM_ABI_REFERENCE));
       !it.done(); it.next()) {
    const RelocInfo* reference = it.rinfo();
    const Address offset =
        reference->pc() - reinterpret_cast<Address>(instructions.begin());
    CHECK_LT(reference->data(),
             static_cast<intptr_t>(WasmRelocation::kKindCount));
    const WasmRelocation::Kind kind =
        static_cast<WasmRelocation::Kind>(reference->data());
    const bool is_code_offset = kind == WasmRelocation::Kind::kCodeOffset;
    CHECK_LE(offset + (is_code_offset ? kWasmPointerOps.padded_constant_size
                                      : wasm::kPaddedVarInt32Size),
             instructions.size());
    const Address value = is_code_offset
                              ? ReadPaddedPointer(reference->pc())
                              : static_cast<Address>(static_cast<uint32_t>(
                                    ReadPaddedI32(reference->pc())));
    CHECK_LE(value, std::numeric_limits<uint32_t>::max());
    relocations.push_back(
        {kind, static_cast<uint32_t>(offset), static_cast<uint32_t>(value)});
  }
  return relocations;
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
  if (!options().generating_embedded_builtin) EmitCodeHeader();
  control_depth_ = 1;
}

void Assembler::EmitCodeHeader() {
  DCHECK_EQ(0, pc_offset());
  DCHECK(!has_code_header_);
  static_assert(wasm_builtin_abi::kCodeIdOffset == 0);
  static_assert(wasm_builtin_abi::kCodeBodySizeOffset == kUInt32Size);
  dd(wasm_builtin_abi::kUnregisteredCodeId);
  dd(0);
  has_code_header_ = true;
}

void Assembler::PatchCodeBodySize() {
  DCHECK(has_code_header_);
  DCHECK_EQ(0, control_depth_);
  base::WriteUnalignedValue<uint32_t>(
      reinterpret_cast<Address>(buffer_start_ +
                                wasm_builtin_abi::kCodeBodySizeOffset),
      static_cast<uint32_t>(pc_offset()) - wasm_builtin_abi::kCodeHeaderSize);
}

void Assembler::bind(Label* label) {
  if (!label_dispatch_active_) {
    label->bind_to(pc_offset());
    return;
  }
  uint32_t segment;
  if (pc_offset() == dispatch_segment_positions_.back()) {
    segment = current_dispatch_segment();
  } else {
    segment = static_cast<uint32_t>(dispatch_segment_positions_.size());
    const DispatchChunk chunk = dispatch_chunks_.back();
    DCHECK_EQ(control_depth_, chunk.loop_depth + chunk.capacity -
                                  (segment - 1 - chunk.first_segment));
    if (segment < chunk.first_segment + chunk.capacity) {
      End();
    } else {
      I32Const(static_cast<int32_t>(segment));
      LocalSet(dispatch_state_local_);
      End();
      OpenDispatchChunk(segment);
    }
    dispatch_segment_positions_.push_back(pc_offset());
  }
  ResolveDispatchLinks(label, segment);
  label->bind_to(pc_offset());
}

void Assembler::jmp(Label* label) {
  CHECK(label_dispatch_active_);
  const uint32_t loop_depth = EmitDispatchTarget(label);
  Br(control_depth_ - loop_depth);
}

void Assembler::BranchIf(Label* label) {
  CHECK(label_dispatch_active_);
  const uint32_t loop_depth = EmitDispatchTarget(label);
  BrIf(control_depth_ - loop_depth);
}

void Assembler::BeginLabelDispatch(uint32_t state_local) {
  DCHECK(!label_dispatch_active_);
  label_dispatch_active_ = true;
  dispatch_state_local_ = state_local;
  dispatch_chunks_.clear();
  dispatch_segment_positions_.clear();
  OpenDispatchChunk(0);
  dispatch_segment_positions_.push_back(pc_offset());
}

void Assembler::EndLabelDispatch() {
  DCHECK(label_dispatch_active_);
  const DispatchChunk chunk = dispatch_chunks_.back();
  const uint32_t end_segment = chunk.first_segment + chunk.capacity;
  for (uint32_t segment = current_dispatch_segment() + 1; segment < end_segment;
       ++segment) {
    End();
  }
  End();
  for (size_t i = 0; i < dispatch_chunks_.size(); ++i) End();
  label_dispatch_active_ = false;
}

uint32_t Assembler::current_dispatch_segment() const {
  DCHECK(label_dispatch_active_);
  return static_cast<uint32_t>(dispatch_segment_positions_.size() - 1);
}

void Assembler::OpenDispatchChunk(uint32_t first_segment) {
#if V8_ENABLE_WEBASSEMBLY
  static_assert(
      (kFirstDispatchChunkCapacity << kMaxDispatchChunkCapacityShift) <=
      wasm::kV8MaxWasmFunctionBrTableSize);
#endif
  const uint32_t shift =
      std::min<uint32_t>(static_cast<uint32_t>(dispatch_chunks_.size()),
                         kMaxDispatchChunkCapacityShift);
  const uint32_t capacity = kFirstDispatchChunkCapacity << shift;
  Loop();
  const uint32_t loop_depth = control_depth_;
  Block();
  for (uint32_t i = 0; i < capacity; ++i) Block();
  LocalGet(dispatch_state_local_);
  if (first_segment != 0) {
    I32Const(static_cast<int32_t>(first_segment));
    emit_op(WasmByte::kI32Sub);
  }
  std::vector<uint32_t> depths(capacity);
  for (uint32_t i = 0; i < capacity; ++i) depths[i] = i;
  BrTable(base::VectorOf(depths), capacity);
  End();
  dispatch_chunks_.push_back({first_segment, capacity, loop_depth});
}

uint32_t Assembler::EmitDispatchTarget(Label* label) {
  uint32_t loop_depth;
  if (label->is_bound()) {
    const uint32_t segment = DispatchSegmentAt(label->pos());
    I32Const(static_cast<int32_t>(segment));
    loop_depth = DispatchLoopDepthFor(segment);
  } else {
    const int previous = label->is_linked() ? label->pos() : 0;
    const int position = I32ConstPadded(previous);
    label->link_to(position);
    loop_depth = dispatch_chunks_.back().loop_depth;
  }
  LocalSet(dispatch_state_local_);
  return loop_depth;
}

void Assembler::ResolveDispatchLinks(Label* label, uint32_t segment) {
  if (!label->is_linked()) return;
  int position = label->pos();
  while (true) {
    const int32_t previous = PaddedI32At(position);
    PatchI32ConstPadded(position, static_cast<int32_t>(segment));
    if (previous == 0) break;
    position = previous;
  }
}

uint32_t Assembler::DispatchSegmentAt(int position) const {
  auto it = std::lower_bound(dispatch_segment_positions_.begin(),
                             dispatch_segment_positions_.end(), position);
  DCHECK(it != dispatch_segment_positions_.end());
  DCHECK_EQ(position, *it);
  return static_cast<uint32_t>(it - dispatch_segment_positions_.begin());
}

uint32_t Assembler::DispatchLoopDepthFor(uint32_t segment) const {
  auto it =
      std::upper_bound(dispatch_chunks_.begin(), dispatch_chunks_.end(),
                       segment, [](uint32_t value, const DispatchChunk& chunk) {
                         return value < chunk.first_segment;
                       });
  DCHECK(it != dispatch_chunks_.begin());
  return (it - 1)->loop_depth;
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
  if (!ShouldRecordRelocInfo(rmode)) return;
  RelocInfo rinfo(reinterpret_cast<Address>(pc_), rmode, data);
  reloc_info_writer.Write(&rinfo);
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

void Assembler::MemoryCopy() {
  emit_op(WasmNumericOpcode::kMemoryCopy);
  EnsureSpace ensure_space(this);
  emit_u8(0);
  emit_u8(0);
}

void Assembler::MemoryFill() {
  emit_op(WasmNumericOpcode::kMemoryFill);
  EnsureSpace ensure_space(this);
  emit_u8(0);
}

void Assembler::AtomicFence() {
  EnsureSpace ensure_space(this);
  emit_u8(0xfe);
  emit_u8(0x03);
  emit_u8(0);
}

void Assembler::SimdOp(uint32_t opcode) {
  EnsureSpace ensure_space(this);
  emit_u8(0xfd);
  emit_u32v(opcode);
}

void Assembler::SimdLaneOp(uint32_t opcode, uint8_t lane) {
  SimdOp(opcode);
  EnsureSpace ensure_space(this);
  emit_u8(lane);
}

void Assembler::SimdMemOp(uint32_t opcode, uint32_t align_log2,
                          uint32_t offset) {
  SimdOp(opcode);
  EnsureSpace ensure_space(this);
  emit_u32v(align_log2);
  emit_u32v(offset);
}

void Assembler::SimdMemLaneOp(uint32_t opcode, uint32_t align_log2,
                              uint32_t offset, uint8_t lane) {
  SimdMemOp(opcode, align_log2, offset);
  EnsureSpace ensure_space(this);
  emit_u8(lane);
}

void Assembler::SimdShuffle(const uint8_t lanes[kSimd128Size]) {
  SimdOp(0x0d);
  EnsureSpace ensure_space(this);
  for (int i = 0; i < kSimd128Size; ++i) emit_u8(lanes[i]);
}

void Assembler::V128Const(const uint8_t bytes[kSimd128Size]) {
  SimdOp(0x0c);
  EnsureSpace ensure_space(this);
  for (int i = 0; i < kSimd128Size; ++i) emit_u8(bytes[i]);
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
  if (options().generating_embedded_builtin || IsRewrittenAtInstall(kind)) {
    RecordRelocInfo(RelocInfo::WASM_ABI_REFERENCE, static_cast<intptr_t>(kind));
  }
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

int Assembler::PushCodeAddress(int target_offset) {
  DCHECK_LE(0, target_offset);
  DCHECK_LE(target_offset, pc_offset());
  if (has_code_header_) return PushEntryRelativeCodeAddress(target_offset);
  EnsureSpace ensure_space(this);
  emit(WasmByte::kI32Const);
  const int position = pc_offset();
  emit_relocatable_u32v(WasmRelocation::Kind::kCodeAddress,
                        static_cast<uint32_t>(target_offset));
  return position;
}

int Assembler::PushEntryRelativeCodeAddress(int target_offset) {
  static_assert(wasm_builtin_abi::kCodeEntryParameter < 0x80);
  LocalGet(wasm_builtin_abi::kCodeEntryParameter);
  if (V8_UNLIKELY(buffer_overflow())) GrowBuffer();
  emit(kWasmPointerOps.constant);
  const int position = pc_offset();
  RecordRelocInfo(RelocInfo::WASM_ABI_REFERENCE,
                  static_cast<intptr_t>(WasmRelocation::Kind::kCodeOffset));
  WritePaddedPointer(pc_, static_cast<Address>(target_offset));
  pc_ += kWasmPointerOps.padded_constant_size;
  emit_op(kWasmPointerOps.add);
  return position;
}

int Assembler::I32ConstPadded(int32_t value) {
  EnsureSpace ensure_space(this);
  emit(WasmByte::kI32Const);
  const int position = pc_offset();
  WritePaddedI32(pc_, value);
  pc_ += wasm::kPaddedVarInt32Size;
  return position;
}

void Assembler::PatchI32ConstPadded(int position, int32_t value) {
  DCHECK_LE(0, position);
  DCHECK_LE(position + static_cast<int>(wasm::kPaddedVarInt32Size),
            pc_offset());
  WritePaddedI32(buffer_start_ + position, value);
}

int32_t Assembler::PaddedI32At(int position) const {
  DCHECK_LE(0, position);
  DCHECK_LE(position + static_cast<int>(wasm::kPaddedVarInt32Size),
            pc_offset());
  return ReadPaddedI32(reinterpret_cast<Address>(buffer_start_ + position));
}

void Assembler::PointerConst(Address value) {
  if constexpr (kWasmPointerOps.type == WasmValType::kI64) {
    I64Const(static_cast<int64_t>(value));
  } else {
    I32Const(static_cast<int32_t>(value));
  }
}

int Assembler::PointerConstPadded(Address value) {
  EnsureSpace ensure_space(this);
  emit(kWasmPointerOps.constant);
  const int position = pc_offset();
  WritePaddedPointer(pc_, value);
  pc_ += kWasmPointerOps.padded_constant_size;
  return position;
}

void Assembler::PatchPointerConstPadded(int position, Address value) {
  DCHECK_LE(0, position);
  DCHECK_LE(position + static_cast<int>(kWasmPointerOps.padded_constant_size),
            pc_offset());
  WritePaddedPointer(buffer_start_ + position, value);
}

void Assembler::PointerConstRelocated(Address value, RelocInfo::Mode rmode) {
  EnsureSpace ensure_space(this);
  emit(kWasmPointerOps.constant);
  RecordRelocInfo(rmode);
  WritePaddedPointer(pc_, value);
  pc_ += kWasmPointerOps.padded_constant_size;
}

void Assembler::PointerLoad(uint32_t offset) {
  MemOp(kWasmPointerOps.load, kWasmPointerOps.align_log2, offset);
}

void Assembler::PointerStore(uint32_t offset) {
  MemOp(kWasmPointerOps.store, kWasmPointerOps.align_log2, offset);
}

void Assembler::PushConstantPoolObject(Handle<HeapObject> object) {
  const EmbeddedObjectIndex index = AddEmbeddedObject(object);
  auto [it, inserted] = constant_pool_object_slots_.try_emplace(
      index, static_cast<uint32_t>(constant_pool_slots_.size()));
  if (inserted) constant_pool_slots_.push_back({index, 0});
  PushConstantPoolSlot(it->second);
}

void Assembler::PushConstantPoolNumber(double value) {
  const uint32_t slot = static_cast<uint32_t>(constant_pool_slots_.size());
  constant_pool_slots_.push_back({std::nullopt, value});
  PushConstantPoolSlot(slot);
}

void Assembler::PushConstantPoolSlot(uint32_t slot) {
  CHECK(has_code_header_);
  CHECK(!options().isolate_independent_code);
  LocalGet(wasm_builtin_abi::kCodeEntryParameter);
  if (V8_UNLIKELY(buffer_overflow())) GrowBuffer();
  emit(kWasmPointerOps.load);
  emit_u32v(kWasmPointerOps.align_log2);
  constant_pool_uses_.push_back({pc_offset(), slot});
  emit_memarg_offset_padded(0);
}

void Assembler::EmitConstantPool() {
  if (constant_pool_slots_.empty()) return;
  while ((pc_offset() & (kSystemPointerSize - 1)) != 0) db(0);
  const int pool_offset = pc_offset();
  for (const ConstantPoolSlot& slot : constant_pool_slots_) {
    if (V8_UNLIKELY(buffer_overflow())) GrowBuffer();
    RecordRelocInfo(RelocInfo::FULL_EMBEDDED_OBJECT);
    if (slot.object.has_value()) {
      base::WriteUnalignedValue<Address>(reinterpret_cast<Address>(pc_),
                                         static_cast<Address>(*slot.object));
    } else {
      RequestHeapNumber(HeapNumberRequest(slot.number));
      base::WriteUnalignedValue<Address>(reinterpret_cast<Address>(pc_),
                                         kNullAddress);
    }
    pc_ += kSystemPointerSize;
  }
  for (const ConstantPoolUse& use : constant_pool_uses_) {
    write_memarg_offset_padded(buffer_start_ + use.position,
                               static_cast<uint64_t>(pool_offset) +
                                   uint64_t{use.slot} * kSystemPointerSize);
  }
}

void Assembler::emit_memarg_offset_padded(uint64_t value) {
  write_memarg_offset_padded(pc_, value);
  pc_ += kWasmPointerOps.padded_constant_size;
}

void Assembler::write_memarg_offset_padded(uint8_t* dst, uint64_t value) {
  constexpr size_t kSize = kWasmPointerOps.padded_constant_size;
  for (size_t i = 0; i < kSize - 1; ++i) {
    dst[i] = static_cast<uint8_t>(((value >> (7 * i)) & 0x7f) | 0x80);
  }
  dst[kSize - 1] = static_cast<uint8_t>((value >> (7 * (kSize - 1))) & 0x7f);
}

void Assembler::PointerToI32() {
  if constexpr (kWasmPointerOps.type == WasmValType::kI64) {
    emit_op(WasmByte::kI32WrapI64);
  }
}

void Assembler::PointerFromI32() {
  if constexpr (kWasmPointerOps.type == WasmValType::kI64) {
    emit_op(WasmByte::kI64ExtendI32U);
  }
}

void Assembler::PatchCodeAddress(int position, int target_offset) {
  if (has_code_header_) {
    DCHECK_LE(0, target_offset);
    DCHECK_LE(target_offset, pc_offset());
    PatchPointerConstPadded(position, static_cast<Address>(target_offset));
    return;
  }
  DCHECK_LT(0, position);
  DCHECK_LE(position + static_cast<int>(wasm::kPaddedVarInt32Size),
            pc_offset());
  DCHECK_EQ(static_cast<uint8_t>(WasmByte::kI32Const),
            buffer_start_[position - 1]);
  DCHECK_LE(0, target_offset);
  DCHECK_LE(target_offset, pc_offset());
  write_u32v_padded(buffer_start_ + position,
                    static_cast<uint32_t>(target_offset));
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
  if (control_depth_ == 0 && has_code_header_) {
    PatchCodeBodySize();
    EmitConstantPool();
  }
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

void Assembler::CallCallEntry() {
  if (V8_UNLIKELY(buffer_overflow())) GrowBuffer();
  emit(WasmByte::kCall);
  emit_relocatable_u32v(WasmRelocation::Kind::kCallEntryFunctionIndex, 0);
}

void Assembler::ReturnCallCallEntry() {
  if (V8_UNLIKELY(buffer_overflow())) GrowBuffer();
  emit(WasmByte::kReturnCall);
  emit_relocatable_u32v(WasmRelocation::Kind::kCallEntryFunctionIndex, 0);
}

void Assembler::GrowBuffer() {
  DCHECK(buffer_overflow());
  DCHECK_EQ(buffer_start_, buffer_->start());

  int new_size = ComputeNewBufferSize(BufferGrowthStrategy::kDouble);
  std::unique_ptr<AssemblerBuffer> new_buffer = buffer_->Grow(new_size);
  DCHECK_EQ(new_size, new_buffer->size());
  uint8_t* new_start = new_buffer->start();

  const int old_size = buffer_->size();
  const int code_size = pc_offset();
  const intptr_t pc_delta = new_start - buffer_start_;
  const intptr_t reloc_delta =
      (new_start + new_size) - (buffer_start_ + old_size);
  const size_t reloc_size =
      (buffer_start_ + old_size) - reloc_info_writer.pos();
  MemMove(new_start, buffer_start_, code_size);
  MemMove(reloc_info_writer.pos() + reloc_delta, reloc_info_writer.pos(),
          reloc_size);
  buffer_ = std::move(new_buffer);
  buffer_start_ = new_start;
  pc_ = new_start + code_size;
  reloc_info_writer.Reposition(reloc_info_writer.pos() + reloc_delta,
                               reloc_info_writer.last_pc() + pc_delta);

  DCHECK(!buffer_overflow());
}

}  // namespace internal
}  // namespace v8

#endif
