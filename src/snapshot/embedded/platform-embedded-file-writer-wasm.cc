// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/snapshot/embedded/platform-embedded-file-writer-wasm.h"

#include <algorithm>
#include <cstring>
#include <iterator>

#include "src/base/bits.h"
#include "src/builtins/builtins-inl.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/macro-assembler.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/snapshot/embedded/embedded-data-inl.h"
#include "src/wasm/leb-helper.h"

namespace v8 {
namespace internal {

namespace {

constexpr uint8_t kWasmMagicAndVersion[] = {0x00, 0x61, 0x73, 0x6d,
                                            0x01, 0x00, 0x00, 0x00};

enum SectionId : uint8_t {
  kCustomSectionId = 0,
  kTypeSectionId = 1,
  kImportSectionId = 2,
  kFunctionSectionId = 3,
  kGlobalSectionId = 6,
  kCodeSectionId = 10,
  kDataSectionId = 11,
  kTagSectionId = 13,
};

enum ImportKind : uint8_t {
  kFunctionImport = 0,
  kTableImport = 1,
  kMemoryImport = 2,
  kGlobalImport = 3,
};

enum SymbolKind : uint8_t {
  kFunctionSymbolKind = 0,
  kDataSymbolKind = 1,
  kGlobalSymbolKind = 2,
  kTagSymbolKind = 4,
  kTableSymbolKind = 5,
};

enum SymbolFlags : uint32_t {
  kVisibilityHidden = 0x4,
  kUndefined = 0x10,
};

enum LinkingSubsection : uint8_t {
  kSegmentInfo = 5,
  kSymbolTable = 8,
};

enum RelocationType : uint8_t {
  kFunctionIndexLeb = 0,
  kTableIndexSleb = 1,
  kTableIndexI32 = 2,
  kMemoryAddrSleb = 4,
  kTypeIndexLeb = 6,
  kGlobalIndexLeb = 7,
  kTagIndexLeb = 10,
  kTableNumberLeb = 20,
};

constexpr uint32_t kLinkingVersion = 2;
constexpr uint8_t kFuncRefType = 0x70;
constexpr uint8_t kMutableGlobal = 0x01;
constexpr uint8_t kLimitsNoMaximum = 0x00;
constexpr uint8_t kExceptionAttribute = 0x00;
constexpr uint8_t kActiveDataSegment = 0x00;
constexpr uint8_t kI32ConstOpcode = 0x41;
constexpr uint8_t kI64ConstOpcode = 0x42;
constexpr uint8_t kF64ConstOpcode = 0x44;
constexpr uint8_t kEndOpcode = 0x0b;

constexpr uint32_t kBuiltinCount = Builtins::kBuiltinCount;

using wasm_builtin_abi::kAbiGlobalCount;
using wasm_builtin_abi::kAbiGlobals;

constexpr bool IsImportedGlobal(uint32_t abi_index) {
  return kAbiGlobals[abi_index].imported_name != nullptr;
}

constexpr uint32_t ImportedGlobalCount() {
  uint32_t count = 0;
  for (uint32_t i = 0; i < kAbiGlobalCount; ++i) {
    if (IsImportedGlobal(i)) ++count;
  }
  return count;
}

constexpr uint32_t ObjectGlobalIndex(uint32_t abi_index) {
  uint32_t index = IsImportedGlobal(abi_index) ? 0 : ImportedGlobalCount();
  for (uint32_t i = 0; i < abi_index; ++i) {
    if (IsImportedGlobal(i) == IsImportedGlobal(abi_index)) ++index;
  }
  return index;
}

constexpr uint8_t ValueTypeByte(WasmValType type) {
  return static_cast<uint8_t>(type);
}

constexpr uint32_t kCodeSegment = 0;
constexpr uint32_t kEntriesSegment = 4;
constexpr uint32_t kSegmentCount = 5;

constexpr uint32_t kFirstSegmentSymbol = kBuiltinCount;
constexpr uint32_t kFirstGlobalSymbol = kFirstSegmentSymbol + kSegmentCount;
constexpr uint32_t kExceptionTagSymbol = kFirstGlobalSymbol + kAbiGlobalCount;
constexpr uint32_t kFunctionTableSymbol = kExceptionTagSymbol + 1;
constexpr uint32_t kBaseSymbolCount = kFunctionTableSymbol + 1;
constexpr char kCallEntryName[] = "v8_wasm_call_entry";
constexpr char kGeneratedCodeTableName[] = "v8_wasm_generated_code_table";
constexpr char kJsCodeTableName[] = "v8_wasm_js_code_table";
constexpr char kHeapBaseName[] = "__heap_base";

bool UsesCallEntry(
    const std::vector<WasmRelocation> (&relocations)[Builtins::kBuiltinCount]) {
  for (const std::vector<WasmRelocation>& builtin_relocations : relocations) {
    for (const WasmRelocation& relocation : builtin_relocations) {
      if (relocation.kind == WasmRelocation::Kind::kCallEntryFunctionIndex) {
        return true;
      }
    }
  }
  return false;
}

bool UsesTable(
    const std::vector<WasmRelocation> (&relocations)[Builtins::kBuiltinCount],
    uint32_t table_index) {
  for (const std::vector<WasmRelocation>& builtin_relocations : relocations) {
    for (const WasmRelocation& relocation : builtin_relocations) {
      if (relocation.kind == WasmRelocation::Kind::kTableNumber &&
          relocation.value == table_index) {
        return true;
      }
    }
  }
  return false;
}

bool UsesHeapBase(
    const std::vector<WasmRelocation> (&relocations)[Builtins::kBuiltinCount]) {
  for (const std::vector<WasmRelocation>& builtin_relocations : relocations) {
    for (const WasmRelocation& relocation : builtin_relocations) {
      if (relocation.kind == WasmRelocation::Kind::kHeapBase) {
        return true;
      }
    }
  }
  return false;
}

void EmitU32V(std::vector<uint8_t>* bytes, uint32_t value) {
  size_t offset = bytes->size();
  bytes->resize(offset + wasm::LEBHelper::sizeof_u32v(value));
  uint8_t* cursor = bytes->data() + offset;
  wasm::LEBHelper::write_u32v(&cursor, value);
}

void EmitI32V(std::vector<uint8_t>* bytes, int32_t value) {
  size_t offset = bytes->size();
  bytes->resize(offset + wasm::LEBHelper::sizeof_i32v(value));
  uint8_t* cursor = bytes->data() + offset;
  wasm::LEBHelper::write_i32v(&cursor, value);
}

void EmitName(std::vector<uint8_t>* bytes, const std::string& name) {
  EmitU32V(bytes, static_cast<uint32_t>(name.size()));
  bytes->insert(bytes->end(), name.begin(), name.end());
}

void PatchPaddedLeb(uint8_t* field, uint32_t value) {
  CHECK_LT(value, uint32_t{1} << 31);
  for (size_t i = 0; i < wasm::kPaddedVarInt32Size - 1; ++i) {
    field[i] = static_cast<uint8_t>(0x80 | ((value >> (7 * i)) & 0x7f));
  }
  field[wasm::kPaddedVarInt32Size - 1] = static_cast<uint8_t>(value >> 28);
}

}  // namespace

PlatformEmbeddedFileWriterWasm::PlatformEmbeddedFileWriterWasm(
    const char* embedded_variant, const EmbeddedData* blob,
    const std::vector<WasmRelocation> (&relocations)[Builtins::kBuiltinCount])
    : embedded_variant_(embedded_variant),
      blob_(blob),
      relocations_(relocations),
      function_import_count_(UsesCallEntry(relocations) ? 1 : 0),
      uses_generated_code_table_(
          UsesTable(relocations, wasm_builtin_abi::kGeneratedCodeTableIndex)),
      uses_js_code_table_(
          UsesTable(relocations, wasm_builtin_abi::kJsCodeTableIndex)),
      uses_heap_base_(UsesHeapBase(relocations)) {
  uint32_t next_symbol = kBaseSymbolCount;
  if (function_import_count_ != 0) call_entry_symbol_ = next_symbol++;
  if (uses_generated_code_table_) generated_code_table_symbol_ = next_symbol++;
  if (uses_js_code_table_) js_code_table_symbol_ = next_symbol++;
  if (uses_heap_base_) heap_base_symbol_ = next_symbol++;
  total_symbol_count_ = next_symbol;
  uint32_t code_size = blob->code_size();
  uint32_t data_size = blob->data_size();
  AddSegment("embedded_blob_code_", kCodeAlignment,
             std::vector<uint8_t>(blob->code(), blob->code() + code_size));
  AddSegment("embedded_blob_data_", 8,
             std::vector<uint8_t>(blob->data(), blob->data() + data_size));
  AddSegment("embedded_blob_code_size_", sizeof(code_size),
             std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&code_size),
                                  reinterpret_cast<uint8_t*>(&code_size + 1)));
  AddSegment("embedded_blob_data_size_", sizeof(data_size),
             std::vector<uint8_t>(reinterpret_cast<uint8_t*>(&data_size),
                                  reinterpret_cast<uint8_t*>(&data_size + 1)));
  AddSegment("embedded_builtin_entries_", sizeof(uint32_t),
             std::vector<uint8_t>(kBuiltinCount * sizeof(uint32_t)));
  DCHECK_EQ(segments_.size(), kSegmentCount);
}

void PlatformEmbeddedFileWriterWasm::AddSegment(const char* name,
                                                uint32_t alignment,
                                                std::vector<uint8_t> bytes) {
  uint32_t address = 0;
  if (!segments_.empty()) {
    address = segments_.back().address +
              static_cast<uint32_t>(segments_.back().bytes.size());
  }
  segments_.push_back({SymbolName(name), alignment, RoundUp(address, alignment),
                       std::move(bytes)});
}

std::string PlatformEmbeddedFileWriterWasm::SymbolName(const char* name) const {
  return std::string("v8_") + embedded_variant_ + "_" + name;
}

std::string PlatformEmbeddedFileWriterWasm::BuiltinSymbolName(
    Builtin builtin) const {
  std::string name = std::string("Builtins_") + Builtins::name(builtin);
  if (strcmp(embedded_variant_, kDefaultEmbeddedVariant) == 0) return name;
  return std::string(embedded_variant_) + "_" + name;
}

void PlatformEmbeddedFileWriterWasm::Write(FILE* fp) {
  module_.assign(std::begin(kWasmMagicAndVersion),
                 std::end(kWasmMagicAndVersion));
  EmitTypeSection();
  EmitImportSection();
  EmitFunctionSection();
  EmitTagSection();
  EmitGlobalSection();
  uint32_t code_section_index = section_count_;
  EmitCodeSection();
  uint32_t data_section_index = section_count_;
  EmitDataSection();
  EmitLinkingSection();
  EmitRelocationSection("reloc.CODE", code_section_index, code_relocations_);
  EmitRelocationSection("reloc.DATA", data_section_index, data_relocations_);
  EmitHostFrameBoundSection();
  CHECK_EQ(module_.size(), fwrite(module_.data(), 1, module_.size(), fp));
}

void PlatformEmbeddedFileWriterWasm::EmitHostFrameBoundSection() {
  Builtin builtin = Builtin::kNoBuiltinId;
  const uint32_t cost = MacroAssembler::LargestBuiltinHostFrameCost(&builtin);
  if (!Builtins::IsBuiltinId(builtin)) return;
  const std::string record =
      BuiltinSymbolName(builtin) + " " + std::to_string(cost) + " " +
      std::to_string(wasm_builtin_abi::kHostBuiltinFrameSize);
  std::vector<uint8_t> payload;
  EmitName(&payload, "v8.host_frame_bound");
  payload.insert(payload.end(), record.begin(), record.end());
  EmitSection(kCustomSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitSection(
    uint8_t id, const std::vector<uint8_t>& payload) {
  module_.push_back(id);
  EmitU32V(&module_, static_cast<uint32_t>(payload.size()));
  module_.insert(module_.end(), payload.begin(), payload.end());
  ++section_count_;
}

void PlatformEmbeddedFileWriterWasm::EmitTypeSection() {
  std::vector<uint8_t> payload;
  wasm_builtin_abi::EmitTypeSection(&payload);
  EmitSection(kTypeSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitImportSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, 2 + (uses_generated_code_table_ ? 1 : 0) +
                         (uses_js_code_table_ ? 1 : 0) +
                         ImportedGlobalCount() + function_import_count_);
  if (function_import_count_ != 0) {
    EmitName(&payload, "env");
    EmitName(&payload, kCallEntryName);
    payload.push_back(kFunctionImport);
    EmitU32V(&payload, wasm_builtin_abi::kCallEntryTypeIndex);
  }
  EmitName(&payload, "env");
  EmitName(&payload, "__linear_memory");
  payload.push_back(kMemoryImport);
  payload.push_back(kLimitsNoMaximum);
  EmitU32V(&payload, 0);
  EmitName(&payload, "env");
  EmitName(&payload, "__indirect_function_table");
  payload.push_back(kTableImport);
  payload.push_back(kFuncRefType);
  payload.push_back(kLimitsNoMaximum);
  EmitU32V(&payload, 0);
  if (uses_generated_code_table_) {
    EmitName(&payload, "env");
    EmitName(&payload, kGeneratedCodeTableName);
    payload.push_back(kTableImport);
    payload.push_back(kFuncRefType);
    payload.push_back(kLimitsNoMaximum);
    EmitU32V(&payload, 0);
  }
  if (uses_js_code_table_) {
    EmitName(&payload, "env");
    EmitName(&payload, kJsCodeTableName);
    payload.push_back(kTableImport);
    payload.push_back(kFuncRefType);
    payload.push_back(kLimitsNoMaximum);
    EmitU32V(&payload, 0);
  }
  for (uint32_t index = 0; index < kAbiGlobalCount; ++index) {
    if (!IsImportedGlobal(index)) continue;
    EmitName(&payload, "env");
    EmitName(&payload, kAbiGlobals[index].imported_name);
    payload.push_back(kGlobalImport);
    payload.push_back(ValueTypeByte(kAbiGlobals[index].type));
    payload.push_back(kMutableGlobal);
  }
  EmitSection(kImportSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitFunctionSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, kBuiltinCount);
  const WriteBarrierDescriptor wb_descriptor;
  for (uint32_t i = 0; i < kBuiltinCount; ++i) {
    const Builtin builtin = static_cast<Builtin>(i);
    if (!MacroAssembler::IsBytecodeHandlerBuiltin(builtin) &&
        !Builtins::HasJSLinkage(builtin) &&
        Builtins::KindOf(builtin) != Builtins::CPP) {
      const CallInterfaceDescriptor descriptor =
          Builtins::CallInterfaceDescriptorFor(builtin);
      int fp_params = 0;
      for (int p = 0; p < descriptor.GetRegisterParameterCount(); ++p) {
        if (IsFloatingPoint(descriptor.GetParameterType(p).representation())) {
          ++fp_params;
          CHECK_EQ(descriptor.GetDoubleRegisterParameter(p),
                   MacroAssembler::Fp1BuiltinParamRegister(builtin));
        }
      }
      CHECK_LE(fp_params, 1);
      CHECK_EQ(MacroAssembler::IsFp1Builtin(builtin), fp_params == 1);
      const bool is_pure_fp1_shape =
          fp_params == 1 && !descriptor.HasContextParameter() &&
          descriptor.GetRegisterParameterCount() == 1 &&
          descriptor.GetStackParameterCount() == 0 &&
          descriptor.GetDoubleRegisterParameter(0) == d0 &&
          descriptor.GetReturnCount() == 1 &&
          !IsFloatingPoint(descriptor.GetReturnType(0).representation());
      CHECK_EQ(MacroAssembler::IsPureFp1Builtin(builtin), is_pure_fp1_shape);
      const bool is_wb_desc = (descriptor == wb_descriptor);
      CHECK_EQ(MacroAssembler::IsWriteBarrierBuiltin(builtin), is_wb_desc);
    } else {
      CHECK(!MacroAssembler::IsPureFp1Builtin(builtin));
      CHECK(!MacroAssembler::IsFp1Builtin(builtin));
      CHECK(!MacroAssembler::IsWriteBarrierBuiltin(builtin));
    }
    EmitU32V(&payload, MacroAssembler::BuiltinTypeIndex(builtin));
  }
  EmitSection(kFunctionSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitTagSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, 1);
  payload.push_back(kExceptionAttribute);
  EmitU32V(&payload, wasm_builtin_abi::kExceptionTagTypeIndex);
  EmitSection(kTagSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitGlobalSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, kAbiGlobalCount - ImportedGlobalCount());
  for (uint32_t index = 0; index < kAbiGlobalCount; ++index) {
    if (IsImportedGlobal(index)) continue;
    const WasmValType type = kAbiGlobals[index].type;
    payload.push_back(ValueTypeByte(type));
    payload.push_back(kMutableGlobal);
    switch (type) {
      case WasmValType::kF64:
        payload.push_back(kF64ConstOpcode);
        payload.insert(payload.end(), sizeof(double), 0);
        break;
      case WasmValType::kI64:
        payload.push_back(kI64ConstOpcode);
        EmitI32V(&payload, 0);
        break;
      case WasmValType::kI32:
        payload.push_back(kI32ConstOpcode);
        EmitI32V(&payload, 0);
        break;
      default:
        UNREACHABLE();
    }
    payload.push_back(kEndOpcode);
  }
  EmitSection(kGlobalSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitCodeSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, kBuiltinCount);
  for (Builtin builtin = Builtins::kFirst; builtin <= Builtins::kLast;
       ++builtin) {
    const uint8_t* instructions =
        reinterpret_cast<const uint8_t*>(blob_->InstructionStartOf(builtin));
    uint32_t size = blob_->InstructionSizeOf(builtin);
    uint32_t blob_offset = static_cast<uint32_t>(instructions - blob_->code());
    EmitU32V(&payload, size);
    size_t body_start = payload.size();
    payload.insert(payload.end(), instructions, instructions + size);

    std::vector<WasmRelocation> relocations =
        relocations_[Builtins::ToInt(builtin)];
    std::sort(relocations.begin(), relocations.end(),
              [](const WasmRelocation& a, const WasmRelocation& b) {
                return a.offset < b.offset;
              });
    for (const WasmRelocation& relocation : relocations) {
      if (relocation.kind == WasmRelocation::Kind::kBranchHintFalse ||
          relocation.kind == WasmRelocation::Kind::kBranchHintTrue ||
          relocation.kind == WasmRelocation::Kind::kSegmentStart) {
        continue;
      }
      CHECK_LE(relocation.offset + wasm::kPaddedVarInt32Size, size);
      uint8_t* field = payload.data() + body_start + relocation.offset;
      uint32_t offset = static_cast<uint32_t>(body_start + relocation.offset);
      switch (relocation.kind) {
        case WasmRelocation::Kind::kFunctionIndex:
          CHECK_LT(relocation.value, kBuiltinCount);
          PatchPaddedLeb(field, function_import_count_ + relocation.value);
          code_relocations_.push_back(
              {kFunctionIndexLeb, offset, relocation.value, 0});
          break;
        case WasmRelocation::Kind::kCallEntryFunctionIndex:
          CHECK_EQ(function_import_count_, 1u);
          PatchPaddedLeb(field, 0);
          code_relocations_.push_back(
              {kFunctionIndexLeb, offset, call_entry_symbol_, 0});
          break;
        case WasmRelocation::Kind::kSelfFunctionIndex:
          UNREACHABLE();
        case WasmRelocation::Kind::kFunctionPointer:
          CHECK_LT(relocation.value, kBuiltinCount);
          PatchPaddedLeb(field, 0);
          code_relocations_.push_back(
              {kTableIndexSleb, offset, relocation.value, 0});
          break;
        case WasmRelocation::Kind::kTypeIndex:
          PatchPaddedLeb(field, relocation.value);
          code_relocations_.push_back(
              {kTypeIndexLeb, offset, relocation.value, 0});
          break;
        case WasmRelocation::Kind::kTableNumber:
          if (relocation.value == wasm_builtin_abi::kFunctionTableIndex) {
            PatchPaddedLeb(field, 0);
            code_relocations_.push_back(
                {kTableNumberLeb, offset, kFunctionTableSymbol, 0});
          } else if (relocation.value ==
                     wasm_builtin_abi::kGeneratedCodeTableIndex) {
            CHECK(uses_generated_code_table_);
            PatchPaddedLeb(field, 1);
            code_relocations_.push_back(
                {kTableNumberLeb, offset, generated_code_table_symbol_, 0});
          } else {
            CHECK_EQ(relocation.value, wasm_builtin_abi::kJsCodeTableIndex);
            CHECK(uses_js_code_table_);
            const uint32_t obj_table_idx =
                uses_generated_code_table_ ? 2u : 1u;
            PatchPaddedLeb(field, obj_table_idx);
            code_relocations_.push_back(
                {kTableNumberLeb, offset, js_code_table_symbol_, 0});
          }
          break;
        case WasmRelocation::Kind::kHeapBase:
          CHECK(uses_heap_base_);
          PatchPaddedLeb(field, 0);
          code_relocations_.push_back(
              {kMemoryAddrSleb, offset, heap_base_symbol_, 0});
          break;
        case WasmRelocation::Kind::kGlobalIndex:
          CHECK_LT(relocation.value, kAbiGlobalCount);
          PatchPaddedLeb(field, ObjectGlobalIndex(relocation.value));
          code_relocations_.push_back({kGlobalIndexLeb, offset,
                                       kFirstGlobalSymbol + relocation.value,
                                       0});
          break;
        case WasmRelocation::Kind::kTagIndex:
          CHECK_EQ(relocation.value, 0);
          PatchPaddedLeb(field, 0);
          code_relocations_.push_back(
              {kTagIndexLeb, offset, kExceptionTagSymbol, 0});
          break;
        case WasmRelocation::Kind::kCodeOffset:
        case WasmRelocation::Kind::kBranchHintFalse:
        case WasmRelocation::Kind::kBranchHintTrue:
        case WasmRelocation::Kind::kSegmentStart:
          UNREACHABLE();
        case WasmRelocation::Kind::kCodeAddress: {
          CHECK_LT(relocation.value, size);
          uint32_t addend = blob_offset + relocation.value;
          PatchPaddedLeb(field, segments_[kCodeSegment].address + addend);
          code_relocations_.push_back({kMemoryAddrSleb, offset,
                                       kFirstSegmentSymbol + kCodeSegment,
                                       static_cast<int32_t>(addend)});
          break;
        }
      }
    }
  }
  EmitSection(kCodeSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitDataSection() {
  std::vector<uint8_t> payload;
  EmitU32V(&payload, kSegmentCount);
  for (uint32_t index = 0; index < kSegmentCount; ++index) {
    const Segment& segment = segments_[index];
    payload.push_back(kActiveDataSegment);
    payload.push_back(kI32ConstOpcode);
    EmitI32V(&payload, static_cast<int32_t>(segment.address));
    payload.push_back(kEndOpcode);
    EmitU32V(&payload, static_cast<uint32_t>(segment.bytes.size()));
    uint32_t bytes_start = static_cast<uint32_t>(payload.size());
    payload.insert(payload.end(), segment.bytes.begin(), segment.bytes.end());
    if (index != kEntriesSegment) continue;
    for (uint32_t builtin = 0; builtin < kBuiltinCount; ++builtin) {
      data_relocations_.push_back(
          {kTableIndexI32,
           bytes_start + builtin * static_cast<uint32_t>(sizeof(uint32_t)),
           builtin, 0});
    }
  }
  EmitSection(kDataSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitLinkingSection() {
  std::vector<uint8_t> segment_info;
  EmitU32V(&segment_info, kSegmentCount);
  for (const Segment& segment : segments_) {
    EmitName(&segment_info, ".rodata." + segment.name);
    EmitU32V(&segment_info, base::bits::WhichPowerOfTwo(segment.alignment));
    EmitU32V(&segment_info, 0);
  }

  std::vector<uint8_t> symbols;
  EmitU32V(&symbols, total_symbol_count_);
  for (Builtin builtin = Builtins::kFirst; builtin <= Builtins::kLast;
       ++builtin) {
    symbols.push_back(kFunctionSymbolKind);
    EmitU32V(&symbols, kVisibilityHidden);
    EmitU32V(&symbols, function_import_count_ +
                           static_cast<uint32_t>(Builtins::ToInt(builtin)));
    EmitName(&symbols, BuiltinSymbolName(builtin));
  }
  for (uint32_t index = 0; index < kSegmentCount; ++index) {
    symbols.push_back(kDataSymbolKind);
    EmitU32V(&symbols, kVisibilityHidden);
    EmitName(&symbols, segments_[index].name);
    EmitU32V(&symbols, index);
    EmitU32V(&symbols, 0);
    EmitU32V(&symbols, static_cast<uint32_t>(segments_[index].bytes.size()));
  }
  for (uint32_t index = 0; index < kAbiGlobalCount; ++index) {
    symbols.push_back(kGlobalSymbolKind);
    if (IsImportedGlobal(index)) {
      EmitU32V(&symbols, kUndefined);
      EmitU32V(&symbols, ObjectGlobalIndex(index));
      continue;
    }
    EmitU32V(&symbols, kVisibilityHidden);
    EmitU32V(&symbols, ObjectGlobalIndex(index));
    EmitName(&symbols, SymbolName(kAbiGlobals[index].embedded_name));
  }
  symbols.push_back(kTagSymbolKind);
  EmitU32V(&symbols, kVisibilityHidden);
  EmitU32V(&symbols, 0);
  EmitName(&symbols, SymbolName(wasm_builtin_abi::kExceptionTagEmbeddedName));
  symbols.push_back(kTableSymbolKind);
  EmitU32V(&symbols, kUndefined);
  EmitU32V(&symbols, 0);
  if (function_import_count_ != 0) {
    symbols.push_back(kFunctionSymbolKind);
    EmitU32V(&symbols, kUndefined);
    EmitU32V(&symbols, 0);
  }
  if (uses_generated_code_table_) {
    symbols.push_back(kTableSymbolKind);
    EmitU32V(&symbols, kUndefined);
    EmitU32V(&symbols, 1);
  }
  if (uses_js_code_table_) {
    symbols.push_back(kTableSymbolKind);
    EmitU32V(&symbols, kUndefined);
    EmitU32V(&symbols, uses_generated_code_table_ ? 2 : 1);
  }
  if (uses_heap_base_) {
    symbols.push_back(kDataSymbolKind);
    EmitU32V(&symbols, kUndefined);
    EmitName(&symbols, kHeapBaseName);
  }

  std::vector<uint8_t> payload;
  EmitName(&payload, "linking");
  EmitU32V(&payload, kLinkingVersion);
  payload.push_back(kSegmentInfo);
  EmitU32V(&payload, static_cast<uint32_t>(segment_info.size()));
  payload.insert(payload.end(), segment_info.begin(), segment_info.end());
  payload.push_back(kSymbolTable);
  EmitU32V(&payload, static_cast<uint32_t>(symbols.size()));
  payload.insert(payload.end(), symbols.begin(), symbols.end());
  EmitSection(kCustomSectionId, payload);
}

void PlatformEmbeddedFileWriterWasm::EmitRelocationSection(
    const char* name, uint32_t section_index,
    const std::vector<Relocation>& relocations) {
  std::vector<uint8_t> payload;
  EmitName(&payload, name);
  EmitU32V(&payload, section_index);
  EmitU32V(&payload, static_cast<uint32_t>(relocations.size()));
  for (const Relocation& relocation : relocations) {
    payload.push_back(relocation.type);
    EmitU32V(&payload, relocation.offset);
    EmitU32V(&payload, relocation.index);
    if (relocation.type == kMemoryAddrSleb) {
      EmitI32V(&payload, relocation.addend);
    }
  }
  EmitSection(kCustomSectionId, payload);
}

}  // namespace internal
}  // namespace v8
