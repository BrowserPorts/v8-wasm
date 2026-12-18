// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_ASSEMBLER_WASM_H_
#define V8_CODEGEN_WASM_ASSEMBLER_WASM_H_

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "src/base/vector.h"
#include "src/codegen/assembler.h"
#include "src/codegen/label.h"
#include "src/codegen/reloc-info.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/wasm/leb-helper.h"

namespace v8 {
namespace internal {

class SafepointTableBuilderBase;

enum class WasmByte : uint8_t {
  kUnreachable = 0x00,
  kNop = 0x01,
  kBlock = 0x02,
  kLoop = 0x03,
  kIf = 0x04,
  kElse = 0x05,
  kThrow = 0x08,
  kThrowRef = 0x0a,
  kEnd = 0x0b,
  kBr = 0x0c,
  kBrIf = 0x0d,
  kBrTable = 0x0e,
  kReturn = 0x0f,
  kCall = 0x10,
  kCallIndirect = 0x11,
  kReturnCall = 0x12,
  kReturnCallIndirect = 0x13,
  kCallRef = 0x14,
  kReturnCallRef = 0x15,
  kDrop = 0x1a,
  kSelect = 0x1b,
  kTryTable = 0x1f,
  kLocalGet = 0x20,
  kLocalSet = 0x21,
  kLocalTee = 0x22,
  kGlobalGet = 0x23,
  kGlobalSet = 0x24,
  kTableGet = 0x25,
  kI32Load = 0x28,
  kI64Load = 0x29,
  kF32Load = 0x2a,
  kF64Load = 0x2b,
  kI32Load8S = 0x2c,
  kI32Load8U = 0x2d,
  kI32Load16S = 0x2e,
  kI32Load16U = 0x2f,
  kI64Load8S = 0x30,
  kI64Load8U = 0x31,
  kI64Load16S = 0x32,
  kI64Load16U = 0x33,
  kI64Load32S = 0x34,
  kI64Load32U = 0x35,
  kI32Store = 0x36,
  kI64Store = 0x37,
  kF32Store = 0x38,
  kF64Store = 0x39,
  kI32Store8 = 0x3a,
  kI32Store16 = 0x3b,
  kI64Store8 = 0x3c,
  kI64Store16 = 0x3d,
  kI64Store32 = 0x3e,
  kI32Const = 0x41,
  kI64Const = 0x42,
  kF32Const = 0x43,
  kF64Const = 0x44,
  kI32Eqz = 0x45,
  kI32Eq = 0x46,
  kI32Ne = 0x47,
  kI32LtS = 0x48,
  kI32LtU = 0x49,
  kI32GtS = 0x4a,
  kI32GtU = 0x4b,
  kI32LeS = 0x4c,
  kI32LeU = 0x4d,
  kI32GeS = 0x4e,
  kI32GeU = 0x4f,
  kI64Eqz = 0x50,
  kI64Eq = 0x51,
  kI64Ne = 0x52,
  kI64LtS = 0x53,
  kI64LtU = 0x54,
  kI64GtS = 0x55,
  kI64GtU = 0x56,
  kI64LeS = 0x57,
  kI64LeU = 0x58,
  kI64GeS = 0x59,
  kI64GeU = 0x5a,
  kF32Eq = 0x5b,
  kF32Ne = 0x5c,
  kF32Lt = 0x5d,
  kF32Gt = 0x5e,
  kF32Le = 0x5f,
  kF32Ge = 0x60,
  kF64Eq = 0x61,
  kF64Ne = 0x62,
  kF64Lt = 0x63,
  kF64Gt = 0x64,
  kF64Le = 0x65,
  kF64Ge = 0x66,
  kI32Clz = 0x67,
  kI32Ctz = 0x68,
  kI32Popcnt = 0x69,
  kI32Add = 0x6a,
  kI32Sub = 0x6b,
  kI32Mul = 0x6c,
  kI32DivS = 0x6d,
  kI32DivU = 0x6e,
  kI32RemS = 0x6f,
  kI32RemU = 0x70,
  kI32And = 0x71,
  kI32Or = 0x72,
  kI32Xor = 0x73,
  kI32Shl = 0x74,
  kI32ShrS = 0x75,
  kI32ShrU = 0x76,
  kI32Rotl = 0x77,
  kI32Rotr = 0x78,
  kI64Clz = 0x79,
  kI64Ctz = 0x7a,
  kI64Popcnt = 0x7b,
  kI64Add = 0x7c,
  kI64Sub = 0x7d,
  kI64Mul = 0x7e,
  kI64DivS = 0x7f,
  kI64DivU = 0x80,
  kI64RemS = 0x81,
  kI64RemU = 0x82,
  kI64And = 0x83,
  kI64Or = 0x84,
  kI64Xor = 0x85,
  kI64Shl = 0x86,
  kI64ShrS = 0x87,
  kI64ShrU = 0x88,
  kI64Rotl = 0x89,
  kI64Rotr = 0x8a,
  kF32Abs = 0x8b,
  kF32Neg = 0x8c,
  kF32Ceil = 0x8d,
  kF32Floor = 0x8e,
  kF32Trunc = 0x8f,
  kF32NearestInt = 0x90,
  kF32Sqrt = 0x91,
  kF32Add = 0x92,
  kF32Sub = 0x93,
  kF32Mul = 0x94,
  kF32Div = 0x95,
  kF32Min = 0x96,
  kF32Max = 0x97,
  kF32Copysign = 0x98,
  kF64Abs = 0x99,
  kF64Neg = 0x9a,
  kF64Ceil = 0x9b,
  kF64Floor = 0x9c,
  kF64Trunc = 0x9d,
  kF64NearestInt = 0x9e,
  kF64Sqrt = 0x9f,
  kF64Add = 0xa0,
  kF64Sub = 0xa1,
  kF64Mul = 0xa2,
  kF64Div = 0xa3,
  kF64Min = 0xa4,
  kF64Max = 0xa5,
  kF64Copysign = 0xa6,
  kI32WrapI64 = 0xa7,
  kI32TruncF32S = 0xa8,
  kI32TruncF32U = 0xa9,
  kI64ExtendI32S = 0xac,
  kI64ExtendI32U = 0xad,
  kI64TruncF32S = 0xae,
  kI64TruncF32U = 0xaf,
  kF32ConvertI32S = 0xb2,
  kF32ConvertI32U = 0xb3,
  kF32ConvertI64S = 0xb4,
  kF32ConvertI64U = 0xb5,
  kF32DemoteF64 = 0xb6,
  kF64ConvertI32S = 0xb7,
  kF64ConvertI32U = 0xb8,
  kF64ConvertI64S = 0xb9,
  kF64ConvertI64U = 0xba,
  kF64PromoteF32 = 0xbb,
  kI32ReinterpretF32 = 0xbc,
  kI64ReinterpretF64 = 0xbd,
  kF32ReinterpretI32 = 0xbe,
  kF64ReinterpretI64 = 0xbf,
  kI32Extend8S = 0xc0,
  kI32Extend16S = 0xc1,
  kI64Extend8S = 0xc2,
  kI64Extend16S = 0xc3,
  kI64Extend32S = 0xc4,
};

enum class WasmNumericOpcode : uint8_t {
  kI32TruncSatF32S = 0x00,
  kI32TruncSatF32U = 0x01,
  kI32TruncSatF64S = 0x02,
  kI32TruncSatF64U = 0x03,
  kI64TruncSatF32S = 0x04,
  kI64TruncSatF32U = 0x05,
  kI64TruncSatF64S = 0x06,
  kI64TruncSatF64U = 0x07,
  kMemoryCopy = 0x0a,
  kMemoryFill = 0x0b,
};

enum class WasmAtomicOpcode : uint8_t {
  kI32AtomicLoad = 0x10,
  kI64AtomicLoad = 0x11,
  kI32AtomicLoad8U = 0x12,
  kI32AtomicLoad16U = 0x13,
  kI32AtomicStore = 0x17,
  kI64AtomicStore = 0x18,
  kI32AtomicStore8U = 0x19,
  kI32AtomicStore16U = 0x1a,
  kI32AtomicAdd = 0x1e,
  kI64AtomicAdd = 0x1f,
  kI32AtomicAdd8U = 0x20,
  kI32AtomicAdd16U = 0x21,
  kI32AtomicSub = 0x25,
  kI64AtomicSub = 0x26,
  kI32AtomicSub8U = 0x27,
  kI32AtomicSub16U = 0x28,
  kI32AtomicAnd = 0x2c,
  kI64AtomicAnd = 0x2d,
  kI32AtomicAnd8U = 0x2e,
  kI32AtomicAnd16U = 0x2f,
  kI32AtomicOr = 0x33,
  kI64AtomicOr = 0x34,
  kI32AtomicOr8U = 0x35,
  kI32AtomicOr16U = 0x36,
  kI32AtomicXor = 0x3a,
  kI64AtomicXor = 0x3b,
  kI32AtomicXor8U = 0x3c,
  kI32AtomicXor16U = 0x3d,
  kI32AtomicExchange = 0x41,
  kI64AtomicExchange = 0x42,
  kI32AtomicExchange8U = 0x43,
  kI32AtomicExchange16U = 0x44,
  kI32AtomicCompareExchange = 0x48,
  kI64AtomicCompareExchange = 0x49,
  kI32AtomicCompareExchange8U = 0x4a,
  kI32AtomicCompareExchange16U = 0x4b,
};

struct WasmPointerOps {
  WasmValType type;
  WasmByte constant;
  WasmByte load;
  WasmByte store;
  WasmByte add;
  WasmByte sub;
  WasmByte bit_and;
  WasmByte shl;
  WasmByte less_equal_unsigned;
  WasmByte greater_equal_unsigned;
  WasmByte less_than_signed;
  WasmByte greater_than_signed;
  uint32_t align_log2;
  size_t padded_constant_size;
};

static_assert(kSystemPointerSize == kInt32Size ||
              kSystemPointerSize == kInt64Size);

inline constexpr WasmPointerOps kWasmPointerOps =
    kSystemPointerSize == kInt64Size
        ? WasmPointerOps{WasmValType::kI64,      WasmByte::kI64Const,
                         WasmByte::kI64Load,     WasmByte::kI64Store,
                         WasmByte::kI64Add,      WasmByte::kI64Sub,
                         WasmByte::kI64And,      WasmByte::kI64Shl,
                         WasmByte::kI64LeU,      WasmByte::kI64GeU,
                         WasmByte::kI64LtS,      WasmByte::kI64GtS,
                         kSystemPointerSizeLog2, wasm::kMaxVarInt64Size}
        : WasmPointerOps{WasmValType::kI32,      WasmByte::kI32Const,
                         WasmByte::kI32Load,     WasmByte::kI32Store,
                         WasmByte::kI32Add,      WasmByte::kI32Sub,
                         WasmByte::kI32And,      WasmByte::kI32Shl,
                         WasmByte::kI32LeU,      WasmByte::kI32GeU,
                         WasmByte::kI32LtS,      WasmByte::kI32GtS,
                         kSystemPointerSizeLog2, wasm::kPaddedVarInt32Size};

class MemOperand {
 public:
  constexpr explicit MemOperand(Register base, int32_t offset = 0)
      : base_(base), index_(no_reg), offset_(offset), shift_(0) {}
  constexpr MemOperand(Register base, Register index, int32_t offset = 0,
                       uint8_t shift = 0)
      : base_(base), index_(index), offset_(offset), shift_(shift) {}

  constexpr Register base() const { return base_; }
  constexpr Register index() const { return index_; }
  constexpr int32_t offset() const { return offset_; }
  constexpr uint8_t shift() const { return shift_; }
  constexpr bool has_index() const { return index_ != no_reg; }

 private:
  Register base_;
  Register index_;
  int32_t offset_;
  uint8_t shift_;
};

constexpr MemOperand FieldMemOperand(Register base, int32_t offset) {
  return MemOperand(base, offset - kHeapObjectTag);
}

class Operand {
 public:
  constexpr explicit Operand(Register rm)
      : rm_(rm), immediate_(0), is_reg_(true) {}
  constexpr explicit Operand(intptr_t immediate)
      : rm_(no_reg), immediate_(immediate), is_reg_(false) {}
  explicit Operand(Tagged<Smi> value)
      : rm_(no_reg),
        immediate_(static_cast<intptr_t>(value.ptr())),
        is_reg_(false) {}

  constexpr bool is_reg() const { return is_reg_; }
  constexpr Register rm() const { return rm_; }
  constexpr intptr_t immediate() const { return immediate_; }

 private:
  Register rm_;
  intptr_t immediate_;
  bool is_reg_;
};

class V8_EXPORT_PRIVATE Assembler : public AssemblerBase {
 public:
  enum class CatchKind : uint8_t {
    kCatch = 0x00,
    kCatchRef = 0x01,
    kCatchAll = 0x02,
    kCatchAllRef = 0x03,
  };

  explicit Assembler(const AssemblerOptions& options,
                     std::unique_ptr<AssemblerBuffer> buffer = {});
  Assembler(const MaybeAssemblerZone&, const AssemblerOptions& options,
            std::unique_ptr<AssemblerBuffer> buffer = {})
      : Assembler(options, std::move(buffer)) {}

  static constexpr int kGap = 32;
  static constexpr uint32_t kSimd128LoadOpcode = 0x00;
  static constexpr uint32_t kSimd128StoreOpcode = 0x0b;
  static_assert(AssemblerBase::kMinimalBufferSize >= 2 * kGap);

  static constexpr SafepointTableBuilderBase* kNoSafepointTable = nullptr;
  static constexpr int kNoHandlerTable = 0;

  void GetCode(LocalIsolate* isolate, CodeDesc* desc,
               SafepointTableBuilderBase* safepoint_table_builder,
               int handler_table_offset);
  void GetCode(LocalIsolate* isolate, CodeDesc* desc) {
    GetCode(isolate, desc, kNoSafepointTable, kNoHandlerTable);
  }
  void GetCode(Isolate* isolate, CodeDesc* desc);

  void Align(int m);
  void DataAlign(int m);
  void LoopHeaderAlign() {}
  void SwitchTargetAlign() {}
  void BranchTargetAlign() {}
  int pc_offset_for_safepoint() { return pc_offset(); }
  void ClearInternalState() {}

  void bind(Label* label);
  void jmp(Label* label);
  void BranchIf(Label* label);
  void BranchIfUnlikely(Label* label);
  void PushDispatchSegment(Label* label);
  void JumpToDispatchSegment();
  void nop();

  void BeginLabelDispatch(uint32_t state_local, bool record_segments = false);
  void EndLabelDispatch();
  bool label_dispatch_active() const { return label_dispatch_active_; }
  uint32_t current_dispatch_segment() const;

  void db(uint8_t data);
  void dd(uint32_t data);

  void RecordDeoptReason(DeoptimizeReason reason, uint32_t node_id,
                         SourcePosition position, int id);
  void RecordRelocInfo(RelocInfo::Mode rmode, intptr_t data = 0);
  int WriteCodeComments();

  static Address target_address_at(Address pc, Address constant_pool);
  static void set_target_address_at(
      Address pc, Address constant_pool, Address target,
      WritableJitAllocation* jit_allocation,
      ICacheFlushMode icache_flush_mode = FLUSH_ICACHE_IF_NEEDED);
  static uint32_t uint32_constant_at(Address pc, Address constant_pool);
  static void set_uint32_constant_at(
      Address pc, Address constant_pool, uint32_t new_constant,
      WritableJitAllocation* jit_allocation,
      ICacheFlushMode icache_flush_mode = FLUSH_ICACHE_IF_NEEDED);
  inline Handle<HeapObject> target_object_handle_at(Address pc);

  static int32_t ReadPaddedI32(Address position);
  static void WritePaddedI32(uint8_t* position, int32_t value);
  static void WritePaddedI32(WritableJitAllocation* jit_allocation,
                             Address position, int32_t value);
  static Address ReadPaddedPointer(Address position);
  static void WritePaddedPointer(uint8_t* position, Address value);
  static void WritePaddedPointer(WritableJitAllocation* jit_allocation,
                                 Address position, Address value);

  static void deserialization_set_target_internal_reference_at(
      Address pc, Address target, WritableJitAllocation& jit_allocation,
      RelocInfo::Mode mode = RelocInfo::INTERNAL_REFERENCE) {
    UNREACHABLE();
  }

  std::vector<WasmRelocation> wasm_relocations() const;
  static std::vector<WasmRelocation> ReadWasmRelocations(
      base::Vector<uint8_t> instructions,
      base::Vector<const uint8_t> relocation_info);

  void emit_op(WasmByte opcode);
  void emit_op(WasmNumericOpcode opcode);
  void MemoryCopy();
  void MemoryFill();
  void AtomicFence();
  void SimdOp(uint32_t opcode);
  void SimdLaneOp(uint32_t opcode, uint8_t lane);
  void SimdMemOp(uint32_t opcode, uint32_t align_log2, uint32_t offset);
  void SimdMemLaneOp(uint32_t opcode, uint32_t align_log2, uint32_t offset,
                     uint8_t lane);
  void SimdShuffle(const uint8_t lanes[kSimd128Size]);
  void V128Const(const uint8_t bytes[kSimd128Size]);

  void LocalGet(uint32_t index);
  void LocalSet(uint32_t index);
  void LocalTee(uint32_t index);
  void GlobalGet(uint32_t index);
  void GlobalSet(uint32_t index);

  void I32Const(int32_t value);
  void I64Const(int64_t value);
  void F32Const(float value);
  void F64Const(double value);
  int PushCodeAddress(int target_offset);
  void PatchCodeAddress(int position, int target_offset);
  int I32ConstPadded(int32_t value, RelocInfo::Mode rmode = RelocInfo::NO_INFO);
  void PatchI32ConstPadded(int position, int32_t value);
  int32_t PaddedI32At(int position) const;
  void PointerConst(Address value);
  int PointerConstPadded(Address value);
  void PatchPointerConstPadded(int position, Address value);
  void PointerConstRelocated(Address value, RelocInfo::Mode rmode);
  void PointerLoad(uint32_t offset);
  void PointerStore(uint32_t offset);
  void PushConstantPoolObject(Handle<HeapObject> object);
  void PushConstantPoolNumber(double value);
  void PointerToI32();
  void PointerFromI32();

  void MemOp(WasmByte opcode, uint32_t align_log2, uint32_t offset);
  void AtomicMemOp(WasmAtomicOpcode opcode, uint32_t align_log2,
                   uint32_t offset);

  void Block(WasmValType type = WasmValType::kVoid);
  void Loop(WasmValType type = WasmValType::kVoid);
  void If(WasmValType type = WasmValType::kVoid);
  void RecordBranchHint(bool likely);
  void Else();
  void End();
  void TryTable(WasmValType type, CatchKind kind, uint32_t tag, uint32_t depth);
  void Throw(uint32_t tag);
  void ThrowRef();
  void Br(uint32_t depth);
  void BrIf(uint32_t depth);
  void BrTable(base::Vector<const uint32_t> depths, uint32_t default_depth);
  void Return();

  void Call(uint32_t function_index,
            uint32_t type_index = wasm_builtin_abi::kBuiltinTypeIndex);
  void CallIndirect(uint32_t type_index, uint32_t table_index);
  void ReturnCall(uint32_t function_index,
                  uint32_t type_index = wasm_builtin_abi::kBuiltinTypeIndex);
  void ReturnCallIndirect(uint32_t type_index, uint32_t table_index);
  void CallRef(uint32_t type_index);
  void ReturnCallRef(uint32_t type_index);
  void CallSelf();
  void CallCallEntry();
  void ReturnCallCallEntry();
  void PushHeapBase();
  void TableGet(uint32_t table_index);
  void TableSize(uint32_t table_index);

  uint32_t control_depth() const { return control_depth_; }
  bool has_code_header() const { return has_code_header_; }
  uint32_t function_type_index() const { return function_type_index_; }
  bool is_js_abi() const {
    return function_type_index_ == wasm_builtin_abi::kJsFunctionTypeIndex;
  }

 protected:
  struct DeoptSpillSite {
    int start_offset;
    int end_offset;
    int base_local_idx_offset;
    int value_local_idx_offset;
    uint8_t base_virtual_local;
    uint8_t value_virtual_local;
  };

  void BeginFunctionBody(
      uint32_t type_index = wasm_builtin_abi::kBuiltinTypeIndex);
  void EnableLocalCompaction(int decl_start, int decl_size,
                             uint32_t group_count);
  void EmitPatchableDeoptSpillStore(uint32_t base_local, uint32_t value_local,
                                    WasmByte store_op, uint32_t align_log2,
                                    uint32_t offset);
  virtual void CompactLocals() {}
  void RecordHostFrameCharge(int position) {
    host_frame_charge_positions_.push_back(position);
  }
  virtual uint32_t BuiltinHostFrameCharge(uint32_t cost);
  virtual uint32_t FunctionParameterCount() const {
    return V8_WASM_UNIFORM_PARAMETER_COUNT;
  }
  virtual uint32_t CodeEntryParameter() const {
    return wasm_builtin_abi::kCodeEntryParameter;
  }
  void PushOperands(uint32_t count);
  void PopOperands(uint32_t count);
  void emit(WasmByte opcode) { emit_u8(static_cast<uint8_t>(opcode)); }
  void emit_u8(uint8_t value) { *pc_++ = value; }
  void emit_u32v(uint32_t value);
  void emit_u32v_padded(uint32_t value);
  static void write_u32v_padded(uint8_t* dst, uint32_t value);
  void emit_relocatable_u32v(WasmRelocation::Kind kind, uint32_t value);
  void emit_valtype(WasmValType type) { emit_u8(static_cast<uint8_t>(type)); }

  void BindLabelPosition(Label* label) { label->bind_to(pc_offset()); }
  virtual bool TryStructuredBind(Label* label) { return false; }
  virtual bool TryStructuredJump(Label* label) { return false; }
  virtual bool TryStructuredBranchIf(Label* label, bool unlikely) {
    return false;
  }

  bool local_compaction_enabled_ = false;
  int local_decl_start_ = -1;
  int local_decl_size_ = 0;
  uint32_t local_decl_group_count_ = 0;
  std::array<bool, 128> used_virtual_locals_{};
  std::array<bool, 128> written_virtual_locals_{};
  std::vector<int> local_index_patch_offsets_;
  std::vector<DeoptSpillSite> deopt_spill_sites_;

 private:
  friend class EnsureSpace;

  bool buffer_overflow() const { return available_space() <= kGap; }
  int available_space() const {
    return static_cast<int>(reloc_info_writer.pos() - pc_);
  }
  void GrowBuffer();
  void EmitCodeHeader();
  void PatchCodeBodySize();
  int PushEntryRelativeCodeAddress(int target_offset);
  void PatchHostFrameCharges();
  void ApplyOperandEffect(uint32_t pops, uint32_t pushes);
  void TrackOperandEffect(WasmByte opcode);
  void BeginOperandFrame(WasmValType type);
  void ElseOperandFrame();
  void EndOperandFrame();
  void MarkOperandsUnreachable();
  void EmitSimdOpcode(uint32_t opcode);
  void PushConstantPoolSlot(uint32_t slot);
  void EmitConstantPool();
  void emit_memarg_offset_padded(uint64_t value);
  void write_memarg_offset_padded(uint8_t* dst, uint64_t value);

  struct ConstantPoolSlot {
    std::optional<EmbeddedObjectIndex> object;
    double number;
  };
  struct ConstantPoolUse {
    int position;
    uint32_t slot;
  };
  struct OperandFrame {
    uint32_t entry_depth;
    uint32_t results;
    bool unreachable;
  };

  void PatchInHeapNumberRequest(Address pc,
                                Handle<HeapNumber> object) override {
    UNREACHABLE();
  }

  struct DispatchChunk {
    uint32_t first_segment;
    uint32_t capacity;
    uint32_t loop_depth;
  };

  static constexpr uint32_t kFirstDispatchChunkCapacity = 64;
  static constexpr uint32_t kMaxDispatchChunkCapacityShift = 9;

  void OpenDispatchChunk(uint32_t first_segment);
  uint32_t EmitDispatchTarget(Label* label);
  void ResolveDispatchLinks(Label* label, uint32_t segment);
  uint32_t DispatchSegmentAt(int position) const;
  uint32_t DispatchLoopDepthFor(uint32_t segment) const;
  base::Vector<const uint8_t> relocation_info() const;

  uint32_t control_depth_ = 0;
  uint32_t function_type_index_ = wasm_builtin_abi::kBuiltinTypeIndex;
  bool has_code_header_ = false;
  std::vector<int> host_frame_charge_positions_;
  std::vector<OperandFrame> operand_frames_;
  uint32_t operand_depth_ = 0;
  uint32_t max_operand_depth_ = 0;
  bool uses_simd128_ = false;
  std::vector<ConstantPoolSlot> constant_pool_slots_;
  std::vector<ConstantPoolUse> constant_pool_uses_;
  std::map<EmbeddedObjectIndex, uint32_t> constant_pool_object_slots_;
  RelocInfoWriter reloc_info_writer;
  bool label_dispatch_active_ = false;
  bool record_dispatch_segments_ = false;
  uint32_t dispatch_state_local_ = 0;
  std::vector<DispatchChunk> dispatch_chunks_;
  std::vector<int> dispatch_segment_positions_;
};

class EnsureSpace {
 public:
  explicit V8_INLINE EnsureSpace(Assembler* assembler) : assembler_(assembler) {
    if (V8_UNLIKELY(assembler_->buffer_overflow())) assembler_->GrowBuffer();
#ifdef DEBUG
    space_before_ = assembler_->available_space();
#endif
  }

#ifdef DEBUG
  ~EnsureSpace() {
    int bytes_generated = space_before_ - assembler_->available_space();
    DCHECK_LT(bytes_generated, assembler_->kGap);
  }
#endif

 private:
  Assembler* const assembler_;
#ifdef DEBUG
  int space_before_;
#endif
};

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_ASSEMBLER_WASM_H_
