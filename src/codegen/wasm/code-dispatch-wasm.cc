// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/wasm/code-dispatch-wasm.h"

#include <emscripten/em_js.h>
#include <emscripten/heap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "src/base/atomicops.h"
#include "src/base/lazy-instance.h"
#include "src/base/memory.h"
#include "src/base/platform/mutex.h"
#include "src/builtins/builtins.h"
#include "src/codegen/code-desc.h"
#include "src/codegen/macro-assembler.h"
#include "src/codegen/wasm/assembler-wasm.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/execution/isolate.h"
#include "src/init/v8.h"
#include "src/snapshot/embedded/embedded-file-writer-interface.h"
#include "src/wasm/wasm-constants.h"
#include "src/wasm/wasm-engine.h"
#include "src/wasm/wasm-limits.h"
#include "src/wasm/wasm-module-builder.h"
#include "src/zone/accounting-allocator.h"
#include "src/zone/zone.h"

EM_JS(void, V8WasmInstallGeneratedCodeBatch,
      (uintptr_t ids_ptr, uintptr_t exports_ptr, uint32_t count,
       uintptr_t imports_ptr, uint32_t imports_count, uintptr_t module_start,
       size_t module_size, uintptr_t installer, uint32_t gp_count,
       uint32_t fp_count, uint32_t pointer_bits),
      {
        const start =
            Number(BigInt.asUintN(pointer_bits, BigInt(module_start)));
        const size = Number(BigInt.asUintN(pointer_bits, BigInt(module_size)));
        const view = new Uint8Array(wasmMemory.buffer, start, size);
        let module;
        if (globalThis.__v8WasmNeedsSlice) {
          module = new WebAssembly.Module(view.slice());
        } else {
          try {
            module = new WebAssembly.Module(view);
          } catch (e) {
            if (e instanceof TypeError) {
              globalThis.__v8WasmNeedsSlice = true;
              module = new WebAssembly.Module(view.slice());
            } else {
              throw e;
            }
          }
        }
        let typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) {
          typedMap = new WeakMap();
          globalThis.__v8WasmTypedTableCache = typedMap;
        }
        let typedTable = typedMap.get(wasmExports);
        if (typedTable == null) {
          const initFn = wasmTable.get(
              Number(BigInt.asUintN(pointer_bits, BigInt(installer))));
          const ptrType = pointer_bits === 64 ? 0x7e : 0x7f;
          const sec = (id, b) => [id, b.length, ...b];
          const sig = [0x60, gp_count + fp_count];
          for (let i = 0; i < gp_count; ++i) sig.push(ptrType);
          for (let i = 0; i < fp_count; ++i) sig.push(0x7c);
          sig.push(1, ptrType);
          const bootBytes = new Uint8Array([
            0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
            ...sec(1, [1, ...sig]),
            ...sec(2, [1, 2, 0x76, 0x38, 4, 0x69, 0x6e, 0x69, 0x74, 0x00, 0x00]),
            ...sec(4, [1, 0x40, 0x00, 0x64, 0x00, 0x00, 0x01, 0xd2, 0x00, 0x0b]),
            ...sec(7, [1, 1, 0x74, 1, 0]),
            ...sec(9, [1, 0x03, 0x00, 1, 0]),
          ]);
          typedTable = new WebAssembly.Instance(
              new WebAssembly.Module(bootBytes), {v8 : {init : initFn}}).exports.t;
          const rawLen = wasmExports['v8_wasm_generated_code_table'].length;
          if (rawLen > typedTable.length) {
            typedTable.grow(rawLen - typedTable.length, initFn);
          }
          typedMap.set(wasmExports, typedTable);
        }
        let cacheMap = globalThis.__v8WasmImportCache;
        if (cacheMap == null) {
          cacheMap = new WeakMap();
          globalThis.__v8WasmImportCache = cacheMap;
        }
        let v8 = cacheMap.get(wasmExports);
        if (v8 == null) {
          v8 = {
            memory : wasmMemory,
            __indirect_function_table : wasmTable,
            v8_wasm_typed_code_table : typedTable,
          };
          for (const key of Object.keys(wasmExports)) {
            v8[key] = wasmExports[key];
          }
          cacheMap.set(wasmExports, v8);
        } else if (v8.v8_wasm_typed_code_table == null) {
          v8.v8_wasm_typed_code_table = typedTable;
        }
        if (imports_count > 0) {
          const importsStart =
              Number(BigInt.asUintN(pointer_bits, BigInt(imports_ptr)));
          const importsView =
              new Uint32Array(wasmMemory.buffer, importsStart, imports_count);
          for (let i = 0; i < imports_count; ++i) {
            const index = importsView[i];
            if (v8[index] == null) {
              const value = wasmTable.get(index);
              if (value == null) {
                throw new TypeError('Missing V8 Wasm import ' + index);
              }
              v8[index] = value;
            }
          }
        }
        const instance = new WebAssembly.Instance(module, {v8 : v8});
        const table = wasmExports['v8_wasm_generated_code_table'];
        const idsStart = Number(BigInt.asUintN(pointer_bits, BigInt(ids_ptr)));
        const exportsStart =
            Number(BigInt.asUintN(pointer_bits, BigInt(exports_ptr)));
        const idsView = new Uint32Array(wasmMemory.buffer, idsStart, count);
        const exportsView =
            new Uint32Array(wasmMemory.buffer, exportsStart, count);
        for (let i = 0; i < count; ++i) {
          const fn = instance.exports['e' + exportsView[i]];
          const id = idsView[i];
          table.set(id, fn);
          typedTable.set(id, fn);
        }
      });

EM_JS(uint32_t, V8WasmGrowGeneratedCodeTable,
      (uint32_t size, uintptr_t installer, uint32_t gp_count, uint32_t fp_count,
       uint32_t pointer_bits, uint32_t limit),
      {
        const table = wasmExports['v8_wasm_generated_code_table'];
        const fill = wasmTable.get(
            Number(BigInt.asUintN(pointer_bits, BigInt(installer))));
        let typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) {
          typedMap = new WeakMap();
          globalThis.__v8WasmTypedTableCache = typedMap;
        }
        let typedTable = typedMap.get(wasmExports);
        if (typedTable == null) {
          const ptrType = pointer_bits === 64 ? 0x7e : 0x7f;
          const sec = (id, b) => [id, b.length, ...b];
          const sig = [0x60, gp_count + fp_count];
          for (let i = 0; i < gp_count; ++i) sig.push(ptrType);
          for (let i = 0; i < fp_count; ++i) sig.push(0x7c);
          sig.push(1, ptrType);
          const bootBytes = new Uint8Array([
            0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
            ...sec(1, [1, ...sig]),
            ...sec(2, [1, 2, 0x76, 0x38, 4, 0x69, 0x6e, 0x69, 0x74, 0x00, 0x00]),
            ...sec(4, [1, 0x40, 0x00, 0x64, 0x00, 0x00, 0x01, 0xd2, 0x00, 0x0b]),
            ...sec(7, [1, 1, 0x74, 1, 0]),
            ...sec(9, [1, 0x03, 0x00, 1, 0]),
          ]);
          typedTable = new WebAssembly.Instance(
              new WebAssembly.Module(bootBytes), {v8 : {init : fill}}).exports.t;
          typedMap.set(wasmExports, typedTable);
        }
        const length = table.length;
        const nextLength = size <= length
                               ? length
                               : Math.min(Math.max(size, 2 * length), limit);
        if (nextLength > length) {
          table.grow(nextLength - length, fill);
        }
        if (nextLength > typedTable.length) {
          typedTable.grow(nextLength - typedTable.length, fill);
        }
        return nextLength;
      });

EM_JS(void, V8WasmResetTypedCodeTable,
      (uintptr_t installer, uint32_t pointer_bits),
      {
        const typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) return;
        const typedTable = typedMap.get(wasmExports);
        if (typedTable == null) return;
        const fill = wasmTable.get(
            Number(BigInt.asUintN(pointer_bits, BigInt(installer))));
        const len = typedTable.length;
        for (let i = 0; i < len; ++i) typedTable.set(i, fill);
      });

EM_JS(void, V8WasmResetTypedCode,
      (uint32_t id, uintptr_t installer, uint32_t pointer_bits),
      {
        const typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) return;
        const typedTable = typedMap.get(wasmExports);
        if (typedTable == null || id >= typedTable.length) return;
        const fill = wasmTable.get(
            Number(BigInt.asUintN(pointer_bits, BigInt(installer))));
        typedTable.set(id, fill);
      });

EM_JS(uint32_t, V8WasmFunctionTableSize, (), { return wasmTable.length; });

#define V8_WASM_FIRST_GP_PARAMETER(index) intptr_t parameter##index
#define V8_WASM_GP_PARAMETER(index) , intptr_t parameter##index
#define V8_WASM_FP_PARAMETER(index) , double parameter##index
extern "C" {
extern unsigned char __heap_base;
intptr_t v8_wasm_call_entry(
    V8_WASM_UNIFORM_PARAMETERS(V8_WASM_FIRST_GP_PARAMETER, V8_WASM_GP_PARAMETER,
                               V8_WASM_GP_PARAMETER, V8_WASM_FP_PARAMETER),
    intptr_t target);
intptr_t v8_wasm_install_generated_code(
    V8_WASM_UNIFORM_PARAMETERS(V8_WASM_FIRST_GP_PARAMETER, V8_WASM_GP_PARAMETER,
                               V8_WASM_GP_PARAMETER, V8_WASM_FP_PARAMETER));
void v8_wasm_reset_generated_code_table();
void v8_wasm_reset_generated_code(uint32_t id);
void v8_wasm_grow_generated_code_table(uint32_t id);
void v8_wasm_install_generated_code_on_this_thread(uint32_t id);
}
#undef V8_WASM_FIRST_GP_PARAMETER
#undef V8_WASM_GP_PARAMETER
#undef V8_WASM_FP_PARAMETER

namespace v8 {
namespace internal {

namespace {

using wasm_builtin_abi::kAbiGlobalCount;
using wasm_builtin_abi::kAbiGlobals;
using wasm_builtin_abi::kCodeBodySizeOffset;
using wasm_builtin_abi::kCodeHeaderSize;
using wasm_builtin_abi::kCodeIdOffset;
using wasm_builtin_abi::kFirstAssignedCodeId;
using wasm_builtin_abi::kInvalidCodeId;
using wasm_builtin_abi::kRedispatchCodeId;
using wasm_builtin_abi::kUnregisteredCodeId;

static_assert(kCodeIdOffset == 0);
static_assert(kInvalidCodeId == 0);
static_assert(kRedispatchCodeId == 1);

constexpr uint32_t kPointerBits = kSystemPointerSize * kBitsPerByte;
constexpr uint32_t kMaxCodeIds =
    static_cast<uint32_t>(wasm::kV8MaxWasmTableSize);
constexpr size_t kMaxSlabFunctions = 64;
static_assert(wasm::kV8MaxWasmTableSize < kUnregisteredCodeId);

uint32_t LoadCodeId(Address start) {
  return static_cast<uint32_t>(base::Relaxed_Load(
      reinterpret_cast<const base::Atomic32*>(start + kCodeIdOffset)));
}

void StoreCodeId(Address start, uint32_t id) {
  base::Relaxed_Store(reinterpret_cast<base::Atomic32*>(start + kCodeIdOffset),
                      static_cast<base::Atomic32>(id));
}

uint32_t LoadBodySize(Address start) {
  return base::ReadUnalignedValue<uint32_t>(start + kCodeBodySizeOffset);
}

uintptr_t InstallerAddress() {
  return reinterpret_cast<uintptr_t>(&v8_wasm_install_generated_code);
}

wasm::ValueType ValueTypeOf(uint8_t type) {
  switch (static_cast<WasmValType>(type)) {
    case WasmValType::kI32:
      return wasm::kWasmI32;
    case WasmValType::kI64:
      return wasm::kWasmI64;
    case WasmValType::kF64:
      return wasm::kWasmF64;
    default:
      UNREACHABLE();
  }
}

wasm::AddressType AddressTypeOf(WasmValType type) {
  switch (type) {
    case WasmValType::kI32:
      return wasm::AddressType::kI32;
    case WasmValType::kI64:
      return wasm::AddressType::kI64;
    default:
      UNREACHABLE();
  }
}

std::string EmbeddedSymbolName(const char* name) {
  return std::string("v8_") + kDefaultEmbeddedVariant + "_" + name;
}

uint32_t MaximumMemoryPages() {
  const uint64_t pages =
      RoundUp<wasm::kWasmPageSize>(uint64_t{emscripten_get_heap_max()}) /
      wasm::kWasmPageSize;
  const uint64_t limit = kSystemPointerSize == kInt64Size
                             ? wasm::kSpecMaxMemory64Pages
                             : wasm::kSpecMaxMemory32Pages;
  return static_cast<uint32_t>(std::min(pages, limit));
}

size_t GeneratedCodeSize(Address start, size_t instruction_size) {
  CHECK_GE(instruction_size, kCodeHeaderSize);
  const size_t size = kCodeHeaderSize + LoadBodySize(start);
  CHECK_LE(size, instruction_size);
  return size;
}

std::vector<WasmRelocation> GeneratedCodeRelocations(
    Address start, size_t size, size_t instruction_size,
    base::Vector<const uint8_t> relocation_info) {
  std::vector<WasmRelocation> relocations = Assembler::ReadWasmRelocations(
      base::Vector<uint8_t>(reinterpret_cast<uint8_t*>(start),
                            instruction_size),
      relocation_info);
  for (const WasmRelocation& relocation : relocations) {
    CHECK_GE(relocation.offset, kCodeHeaderSize);
    CHECK_LT(relocation.offset, size);
  }
  return relocations;
}

void ResolveCodeOffset(std::vector<uint8_t>* code,
                       const WasmRelocation& relocation, Address start,
                       CodeDispatch::Mobility mobility) {
  constexpr size_t kEntryLoadSize = 2;
  constexpr size_t kConstantSize = kWasmPointerOps.padded_constant_size;
  CHECK_LT(relocation.value, code->size());
  CHECK_GE(relocation.offset, kCodeHeaderSize + kEntryLoadSize + 1);
  CHECK_LT(relocation.offset + kConstantSize, code->size());
  uint8_t* const constant = code->data() + relocation.offset;
  uint8_t* const entry_load = constant - 1 - kEntryLoadSize;
  uint8_t* const add = constant + kConstantSize;
  CHECK_EQ(entry_load[0], static_cast<uint8_t>(WasmByte::kLocalGet));
  CHECK_EQ(entry_load[1],
           static_cast<uint8_t>(wasm_builtin_abi::kCodeEntryParameter));
  CHECK_EQ(constant[-1], static_cast<uint8_t>(kWasmPointerOps.constant));
  CHECK_EQ(*add, static_cast<uint8_t>(kWasmPointerOps.add));
  if (mobility == CodeDispatch::Mobility::kMovable) return;
  entry_load[0] = static_cast<uint8_t>(WasmByte::kNop);
  entry_load[1] = static_cast<uint8_t>(WasmByte::kNop);
  Assembler::WritePaddedPointer(constant, start + relocation.value);
  *add = static_cast<uint8_t>(WasmByte::kNop);
}

bool HasEmbeddedObjects(Address start, size_t instruction_size,
                        base::Vector<const uint8_t> relocation_info) {
  RelocIterator it(base::Vector<uint8_t>(reinterpret_cast<uint8_t*>(start),
                                         instruction_size),
                   relocation_info, kNullAddress,
                   RelocInfo::EmbeddedObjectModeMask());
  return !it.done();
}

struct CodeSlab;

struct CodeRecord {
  CodeRecord(Address start, size_t size, size_t instruction_size,
             CodeDispatch::Mobility mobility,
             std::vector<WasmRelocation> relocations)
      : start(start),
        size(size),
        instruction_size(instruction_size),
        mobility(mobility),
        relocations(std::move(relocations)) {
    for (const WasmRelocation& relocation : this->relocations) {
      if (relocation.kind == WasmRelocation::Kind::kSegmentStart) {
        segment_offsets.push_back(relocation.offset);
      }
    }
  }

  Address start;
  const size_t size;
  const size_t instruction_size;
  const CodeDispatch::Mobility mobility;
  const std::vector<WasmRelocation> relocations;
  std::vector<uint32_t> segment_offsets;
  base::Mutex module_mutex;
  std::vector<uint8_t> module;
  std::vector<uint32_t> import_indices;
  std::shared_ptr<CodeSlab> slab;
};

struct CodeSlab {
  struct Entry {
    uint32_t id;
    uint32_t export_index;
    std::weak_ptr<CodeRecord> record;
  };

  std::vector<Entry> entries;
  std::vector<uint8_t> module;
  std::vector<uint32_t> import_indices;
};

struct ModuleInput {
  Address start;
  const CodeRecord* record;
};

struct BuiltModule {
  std::vector<uint8_t> bytes;
  std::vector<uint32_t> import_indices;
};

BuiltModule BuildModuleForRecords(base::Vector<const ModuleInput> inputs) {
  CHECK(!inputs.empty());
  AccountingAllocator allocator;
  Zone zone(&allocator, ZONE_NAME);
  wasm::WasmModuleBuilder builder(&zone);
  wasm_builtin_abi::ForEachType([&](base::Vector<const uint8_t> parameters,
                                    base::Vector<const uint8_t> results) {
    wasm::FunctionSig::Builder signature(&zone, results.size(),
                                         parameters.size());
    for (uint8_t type : results) signature.AddReturn(ValueTypeOf(type));
    for (uint8_t type : parameters) signature.AddParam(ValueTypeOf(type));
    builder.ForceAddSignature(signature.Get(), true);
  });
  CHECK_EQ(builder.NumTypes(), static_cast<int>(wasm_builtin_abi::kTypeCount));

  const base::Vector<const char> module_name = base::StaticCharVector("v8");
#if defined(__EMSCRIPTEN_PTHREADS__)
  constexpr bool kSharedMemory = true;
#else
  constexpr bool kSharedMemory = false;
#endif
  builder.AddMemoryImport(
      base::StaticCharVector("memory"), 0, MaximumMemoryPages(), kSharedMemory,
      AddressTypeOf(wasm_builtin_abi::kPointerType), module_name);
  CHECK_EQ(wasm_builtin_abi::kFunctionTableIndex,
           builder.AddTableImport(
               base::StaticCharVector("__indirect_function_table"),
               wasm::kWasmFuncRef, 0, std::nullopt,
               AddressTypeOf(wasm_builtin_abi::kFunctionTableIndexType),
               module_name));
  CHECK_EQ(
      wasm_builtin_abi::kGeneratedCodeTableIndex,
      builder.AddTableImport(
          base::StaticCharVector("v8_wasm_typed_code_table"),
          wasm::ValueType::Ref(
              wasm::ModuleTypeIndex{wasm_builtin_abi::kBuiltinTypeIndex},
              SharedFlag{false}, wasm::RefTypeKind::kFunction),
          0, std::nullopt,
          AddressTypeOf(wasm_builtin_abi::kGeneratedCodeTableIndexType),
          module_name));

  std::deque<std::string> names;
  for (uint32_t index = 0; index < kAbiGlobalCount; ++index) {
    const wasm_builtin_abi::AbiGlobal& global = kAbiGlobals[index];
    names.push_back(global.imported_name
                        ? std::string(global.imported_name)
                        : EmbeddedSymbolName(global.embedded_name));
    CHECK_EQ(index, builder.AddGlobalImport(
                        base::VectorOf(names.back()),
                        ValueTypeOf(static_cast<uint8_t>(global.type)), true,
                        module_name));
  }
  names.push_back(
      EmbeddedSymbolName(wasm_builtin_abi::kExceptionTagEmbeddedName));
  CHECK_EQ(wasm_builtin_abi::kExceptionTagIndex,
           builder.AddTagImport(
               base::VectorOf(names.back()),
               builder.GetSignature(wasm_builtin_abi::kExceptionTagTypeIndex),
               module_name));

  std::vector<uint32_t> import_indices;
  auto add_function_import = [&](Address table_index, uint32_t type_index) {
    import_indices.push_back(static_cast<uint32_t>(table_index));
    names.push_back(std::to_string(table_index));
    return builder.AddImport(base::VectorOf(names.back()),
                             builder.GetSignature(type_index), module_name);
  };
  std::map<uint32_t, uint32_t> function_imports;
  std::optional<uint32_t> call_entry_import;
  for (const ModuleInput& input : inputs) {
    for (const WasmRelocation& relocation : input.record->relocations) {
      if (relocation.kind == WasmRelocation::Kind::kFunctionIndex &&
          !function_imports.contains(relocation.value)) {
        CHECK_LT(relocation.value, Builtins::kBuiltinCount);
        const Builtin target =
            Builtins::FromInt(static_cast<int>(relocation.value));
        function_imports.emplace(
            relocation.value,
            add_function_import(Builtins::CallEntrypointOf(target),
                                MacroAssembler::BuiltinTypeIndex(target)));
      } else if (relocation.kind ==
                     WasmRelocation::Kind::kCallEntryFunctionIndex &&
                 !call_entry_import.has_value()) {
        call_entry_import =
            add_function_import(CodeDispatch::CallEntryAddress(),
                                wasm_builtin_abi::kCallEntryTypeIndex);
      }
    }
  }
  const uint32_t total_function_imports =
      static_cast<uint32_t>(import_indices.size());

  for (size_t index = 0; index < inputs.size(); ++index) {
    const Address start = inputs[index].start;
    const CodeRecord& record = *inputs[index].record;
    std::vector<uint8_t> code(
        reinterpret_cast<const uint8_t*>(start),
        reinterpret_cast<const uint8_t*>(start) + record.size);
    for (const WasmRelocation& relocation : record.relocations) {
      uint8_t* field = code.data() + relocation.offset;
      switch (relocation.kind) {
        case WasmRelocation::Kind::kFunctionIndex:
          Assembler::WritePaddedI32(
              field,
              static_cast<int32_t>(function_imports.at(relocation.value)));
          break;
        case WasmRelocation::Kind::kCallEntryFunctionIndex:
          Assembler::WritePaddedI32(field,
                                    static_cast<int32_t>(*call_entry_import));
          break;
        case WasmRelocation::Kind::kSelfFunctionIndex:
          Assembler::WritePaddedI32(
              field, static_cast<int32_t>(total_function_imports + index));
          break;
        case WasmRelocation::Kind::kFunctionPointer: {
          CHECK_LT(relocation.value, Builtins::kBuiltinCount);
          const Builtin target =
              Builtins::FromInt(static_cast<int>(relocation.value));
          CHECK_EQ(MacroAssembler::BuiltinTypeIndex(target),
                   wasm_builtin_abi::kBuiltinTypeIndex);
          const Address entry = Builtins::CallEntrypointOf(target);
          CHECK_LE(entry, static_cast<Address>(kMaxInt));
          Assembler::WritePaddedI32(field, static_cast<int32_t>(entry));
          break;
        }
        case WasmRelocation::Kind::kCodeOffset:
          ResolveCodeOffset(&code, relocation, start, record.mobility);
          break;
        case WasmRelocation::Kind::kHeapBase:
          UNREACHABLE();
        case WasmRelocation::Kind::kBranchHintFalse:
        case WasmRelocation::Kind::kBranchHintTrue:
        case WasmRelocation::Kind::kSegmentStart:
          break;
        case WasmRelocation::Kind::kCodeAddress:
        case WasmRelocation::Kind::kTypeIndex:
        case WasmRelocation::Kind::kTableNumber:
        case WasmRelocation::Kind::kGlobalIndex:
        case WasmRelocation::Kind::kTagIndex:
          UNREACHABLE();
      }
    }

    wasm::WasmFunctionBuilder* function = builder.AddFunction(
        wasm::ModuleTypeIndex{wasm_builtin_abi::kBuiltinTypeIndex});
    function->SetEncodedBody(
        base::VectorOf(code).SubVectorFrom(kCodeHeaderSize));
    std::vector<std::pair<uint32_t, uint8_t>> branch_hints;
    for (const WasmRelocation& relocation : record.relocations) {
      if (relocation.kind == WasmRelocation::Kind::kBranchHintFalse ||
          relocation.kind == WasmRelocation::Kind::kBranchHintTrue) {
        branch_hints.emplace_back(relocation.offset - kCodeHeaderSize,
                                  static_cast<uint8_t>(relocation.value));
      }
    }
    std::sort(branch_hints.begin(), branch_hints.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    uint32_t last_hint_offset = std::numeric_limits<uint32_t>::max();
    for (const auto& [offset, direction] : branch_hints) {
      if (offset == last_hint_offset) continue;
      last_hint_offset = offset;
      function->AddBranchHint(offset, direction);
    }
    names.push_back("e" + std::to_string(index));
    builder.AddExport(base::VectorOf(names.back()), function);
  }
  wasm::ZoneBuffer output(&zone);
  builder.WriteTo(&output);
  return {std::vector<uint8_t>(output.begin(), output.end()),
          std::move(import_indices)};
}

BuiltModule BuildModule(Address start, const CodeRecord& record) {
  const ModuleInput input{start, &record};
  return BuildModuleForRecords(base::VectorOf(&input, 1));
}

class ThreadTable;

class Registry {
 public:
  Registry() { records_.resize(kFirstAssignedCodeId); }

  std::pair<uint32_t, std::shared_ptr<CodeRecord>> Install(
      Address start, size_t instruction_size,
      base::Vector<const uint8_t> relocation_info,
      CodeDispatch::Mobility mobility) {
    base::MutexGuard guard(&mutex_);
    if (mobility == CodeDispatch::Mobility::kFixed) {
      CHECK(!HasEmbeddedObjects(start, instruction_size, relocation_info));
    }
    const size_t size = GeneratedCodeSize(start, instruction_size);
    auto record = std::make_shared<CodeRecord>(
        start, size, instruction_size, mobility,
        GeneratedCodeRelocations(start, size, instruction_size,
                                 relocation_info));
    const uint32_t id = Insert(record);
    return {id, std::move(record)};
  }

  void AttachSlab(
      const std::vector<std::pair<uint32_t, std::shared_ptr<CodeRecord>>>&
          pending) {
    if (pending.size() <= 1) return;
    std::vector<ModuleInput> inputs;
    inputs.reserve(pending.size());
    auto slab = std::make_shared<CodeSlab>();
    slab->entries.reserve(pending.size());
    {
      base::MutexGuard guard(&mutex_);
      for (const auto& [id, record] : pending) {
        if (id >= records_.size() || records_[id].get() != record.get()) {
          continue;
        }
        const uint32_t export_index =
            static_cast<uint32_t>(slab->entries.size());
        slab->entries.push_back({id, export_index, record});
        inputs.push_back({record->start, record.get()});
      }
      if (inputs.size() <= 1) return;
      BuiltModule built = BuildModuleForRecords(base::VectorOf(inputs));
      slab->module = std::move(built.bytes);
      slab->import_indices = std::move(built.import_indices);
      for (const auto& entry : slab->entries) {
        if (auto live = entry.record.lock()) {
          live->slab = slab;
        }
      }
    }
  }

  bool Find(Address pc, CodeDispatch::CodeLayout* layout) {
    if (registered_count_.load(std::memory_order_acquire) == 0) return false;
    base::MutexGuard guard(&mutex_);
    auto it = ids_by_start_.upper_bound(pc);
    if (it == ids_by_start_.begin()) return false;
    --it;
    const CodeRecord& record = *records_[it->second];
    if (pc >= record.start + record.instruction_size) return false;
    layout->start = record.start;
    layout->id = it->second;
    layout->body_start = record.start + kCodeHeaderSize;
    layout->body_end = record.start + record.size;
    layout->instruction_end = record.start + record.instruction_size;
    return true;
  }

  uint32_t ResumeSegmentForPc(Address pc) {
    base::MutexGuard guard(&mutex_);
    auto it = ids_by_start_.upper_bound(pc);
    CHECK(it != ids_by_start_.begin());
    --it;
    const CodeRecord& record = *records_[it->second];
    CHECK_LT(pc, record.start + record.instruction_size);
    CHECK(!record.segment_offsets.empty());
    const uint32_t offset = static_cast<uint32_t>(pc - record.start);
    auto seg = std::upper_bound(record.segment_offsets.begin(),
                                record.segment_offsets.end(), offset);
    CHECK(seg != record.segment_offsets.begin());
    --seg;
    return static_cast<uint32_t>(seg - record.segment_offsets.begin());
  }

  void Move(Address from, Address to) {
    if (registered_count_.load(std::memory_order_acquire) == 0) return;
    const Address min_start =
        min_registered_start_.load(std::memory_order_acquire);
    const Address max_end =
        max_registered_end_.load(std::memory_order_acquire);
    if (from < min_start || from >= max_end) return;
    base::MutexGuard guard(&mutex_);
    auto it = ids_by_start_.find(from);
    if (it == ids_by_start_.end()) return;
    const uint32_t id = it->second;
    CodeRecord* record = records_[id].get();
    CHECK_EQ(record->mobility, CodeDispatch::Mobility::kMovable);
    CHECK_EQ(LoadCodeId(to), id);
    ids_by_start_.erase(it);
    RetireOverlapping(to, record->size);
    record->start = to;
    ids_by_start_.emplace(to, id);
    PublishRegisteredCount();
  }

  void Release(Address start, size_t size) {
    if (size == 0) return;
    if (registered_count_.load(std::memory_order_acquire) == 0) return;
    const Address min_start =
        min_registered_start_.load(std::memory_order_acquire);
    const Address max_end =
        max_registered_end_.load(std::memory_order_acquire);
    if (start >= max_end || start + size <= min_start) return;
    base::MutexGuard guard(&mutex_);
    RetireOverlapping(start, size);
    PublishRegisteredCount();
  }

  std::shared_ptr<CodeRecord> Lookup(uint32_t id, Address* start,
                                     std::shared_ptr<CodeSlab>* slab,
                                     std::vector<uint32_t>* live_ids,
                                     std::vector<uint32_t>* live_exports) {
    base::MutexGuard guard(&mutex_);
    if (id >= records_.size() || !records_[id]) return {};
    const std::shared_ptr<CodeRecord>& record = records_[id];
    *start = record->start;
    if (record->slab != nullptr) {
      *slab = record->slab;
      live_ids->reserve(record->slab->entries.size());
      live_exports->reserve(record->slab->entries.size());
      for (const auto& entry : record->slab->entries) {
        auto live = entry.record.lock();
        if (live != nullptr && entry.id < records_.size() &&
            records_[entry.id].get() == live.get()) {
          live_ids->push_back(entry.id);
          live_exports->push_back(entry.export_index);
        }
      }
    }
    return record;
  }

  uint64_t CurrentEpoch() const {
    return published_epoch_.load(std::memory_order_acquire);
  }

  uint64_t AddThread(const ThreadTable* table) {
    base::MutexGuard guard(&mutex_);
    threads_.emplace(table, epoch_);
    return epoch_;
  }

  void RemoveThread(const ThreadTable* table) {
    base::MutexGuard guard(&mutex_);
    threads_.erase(table);
    Recycle();
  }

  std::vector<uint32_t> RetiredSince(const ThreadTable* table,
                                     uint64_t* epoch) {
    base::MutexGuard guard(&mutex_);
    const uint64_t acknowledged = threads_.at(table);
    auto first = std::upper_bound(
        retired_.begin(), retired_.end(), acknowledged,
        [](uint64_t value, const std::pair<uint64_t, uint32_t>& entry) {
          return value < entry.first;
        });
    std::vector<uint32_t> ids;
    for (auto it = first; it != retired_.end(); ++it) ids.push_back(it->second);
    *epoch = epoch_;
    return ids;
  }

  void Acknowledge(const ThreadTable* table, uint64_t epoch) {
    base::MutexGuard guard(&mutex_);
    threads_.at(table) = epoch;
    Recycle();
  }

  bool TakeAcknowledgementRequest() {
    if (published_epoch_.load(std::memory_order_acquire) <=
        requested_epoch_.load(std::memory_order_relaxed)) {
      return false;
    }
    base::MutexGuard guard(&mutex_);
    if (retired_.empty() ||
        retired_.back().first <=
            requested_epoch_.load(std::memory_order_relaxed)) {
      return false;
    }
    requested_epoch_.store(retired_.back().first, std::memory_order_relaxed);
    return true;
  }

 private:
  uint32_t AssignId() {
    if (!free_ids_.empty()) {
      const uint32_t id = free_ids_.back();
      free_ids_.pop_back();
      return id;
    }
    if (records_.size() >= kMaxCodeIds) {
      V8::FatalProcessOutOfMemory(nullptr, "CodeDispatch::AssignId");
    }
    records_.emplace_back();
    return static_cast<uint32_t>(records_.size() - 1);
  }

  uint32_t Insert(std::shared_ptr<CodeRecord> record) {
    CHECK_GE(record->start, reinterpret_cast<Address>(&__heap_base));
    RetireOverlapping(record->start, record->size);
    const uint32_t id = AssignId();
    ids_by_start_.emplace(record->start, id);
    StoreCodeId(record->start, id);
    records_[id] = std::move(record);
    PublishRegisteredCount();
    return id;
  }

  void RetireOverlapping(Address start, size_t size) {
    if (size == 0) return;
    auto it = ids_by_start_.lower_bound(start);
    if (it != ids_by_start_.begin()) {
      auto previous = std::prev(it);
      if (previous->first + records_[previous->second]->size > start) {
        it = previous;
      }
    }
    while (it != ids_by_start_.end() && it->first < start + size) {
      const uint32_t id = it->second;
      it = ids_by_start_.erase(it);
      Retire(id);
    }
  }

  void Retire(uint32_t id) {
    records_[id].reset();
    ++epoch_;
    published_epoch_.store(epoch_, std::memory_order_release);
    retired_.emplace_back(epoch_, id);
    Recycle();
  }

  void Recycle() {
    uint64_t acknowledged = epoch_;
    for (const auto& [table, epoch] : threads_) {
      acknowledged = std::min(acknowledged, epoch);
    }
    while (!retired_.empty() && retired_.front().first <= acknowledged) {
      free_ids_.push_back(retired_.front().second);
      retired_.pop_front();
    }
  }

  void PublishRegisteredCount() {
    if (ids_by_start_.empty()) {
      min_registered_start_.store(std::numeric_limits<Address>::max(),
                                  std::memory_order_release);
      max_registered_end_.store(0, std::memory_order_release);
      registered_count_.store(0, std::memory_order_release);
      return;
    }
    const Address min_start = ids_by_start_.begin()->first;
    const auto last = ids_by_start_.rbegin();
    const Address max_end = last->first + records_[last->second]->size;
    min_registered_start_.store(min_start, std::memory_order_release);
    max_registered_end_.store(max_end, std::memory_order_release);
    registered_count_.store(ids_by_start_.size(), std::memory_order_release);
  }

  base::Mutex mutex_;
  std::atomic<size_t> registered_count_{0};
  std::atomic<Address> min_registered_start_{
      std::numeric_limits<Address>::max()};
  std::atomic<Address> max_registered_end_{0};
  std::vector<std::shared_ptr<CodeRecord>> records_;
  std::map<Address, uint32_t> ids_by_start_;
  std::vector<uint32_t> free_ids_;
  std::deque<std::pair<uint64_t, uint32_t>> retired_;
  uint64_t epoch_ = 0;
  std::atomic<uint64_t> published_epoch_{0};
  std::atomic<uint64_t> requested_epoch_{0};
  std::map<const ThreadTable*, uint64_t> threads_;
};

DEFINE_LAZY_LEAKY_OBJECT_GETTER(Registry, GetRegistry)

struct BatchState {
  int depth = 0;
  std::vector<std::pair<uint32_t, std::shared_ptr<CodeRecord>>> pending;

  void Flush() {
    if (pending.empty()) return;
    GetRegistry()->AttachSlab(pending);
    pending.clear();
  }
};

BatchState& CurrentBatchState() {
#if __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wexit-time-destructors"
#endif
  thread_local BatchState state;
#if __clang__
#pragma clang diagnostic pop
#endif
  return state;
}

void InstallCode(Address start, size_t instruction_size,
                 base::Vector<const uint8_t> relocation_info,
                 CodeDispatch::Mobility mobility) {
  auto installed = GetRegistry()->Install(start, instruction_size,
                                          relocation_info, mobility);
  BatchState& batch = CurrentBatchState();
  if (batch.depth == 0) return;
  batch.pending.push_back(std::move(installed));
  if (batch.pending.size() >= kMaxSlabFunctions) batch.Flush();
}

thread_local ThreadTable* registered_thread_table = nullptr;

class ThreadTable {
 public:
  ThreadTable() {
    acknowledged_epoch_ = GetRegistry()->AddThread(this);
    v8_wasm_reset_generated_code_table();
    V8WasmResetTypedCodeTable(InstallerAddress(), kPointerBits);
    registered_thread_table = this;
  }

  ~ThreadTable() {
    registered_thread_table = nullptr;
    GetRegistry()->RemoveThread(this);
  }

  ThreadTable(const ThreadTable&) = delete;
  ThreadTable& operator=(const ThreadTable&) = delete;

  void Acknowledge() {
    if (GetRegistry()->CurrentEpoch() == acknowledged_epoch_) return;
    uint64_t epoch;
    const std::vector<uint32_t> ids = GetRegistry()->RetiredSince(this, &epoch);
    for (uint32_t id : ids) {
      v8_wasm_reset_generated_code(id);
      V8WasmResetTypedCode(id, InstallerAddress(), kPointerBits);
    }
    GetRegistry()->Acknowledge(this, epoch);
    acknowledged_epoch_ = epoch;
  }

 private:
  uint64_t acknowledged_epoch_ = 0;
};

ThreadTable& CurrentThreadTable() {
#if __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wexit-time-destructors"
#endif
  thread_local ThreadTable table;
#if __clang__
#pragma clang diagnostic pop
#endif
  return table;
}

Address CreateLazyCompileStub() {
  constexpr int kStubBufferSize = 1024;
  uint8_t* const storage = new uint8_t[kStubBufferSize];
  AccountingAllocator allocator;
  AssemblerOptions options;
  options.is_wasm = true;
  MacroAssembler masm(&allocator, options, CodeObjectRequired{false},
                      ExternalAssemblerBuffer(storage, kStubBufferSize));
  masm.CodeEntry();
  masm.LocalGet(wasm_builtin_abi::kCodeEntryParameter);
  masm.MemOp(WasmByte::kI32Load, 2, kUInt32Size);
  masm.PopResultToRegister(kWasmCompileLazyFuncIndexRegister);
  masm.PushUniformBuiltinArgs();
  masm.TailCallBuiltin(Builtin::kWasmCompileLazy);
  CodeDesc desc;
  masm.GetCode(static_cast<LocalIsolate*>(nullptr), &desc);
  return reinterpret_cast<Address>(storage);
}

void AcknowledgeOnThisThread() {
  CurrentThreadTable().Acknowledge();
  if (GetRegistry()->TakeAcknowledgementRequest()) {
    wasm::GetWasmEngine()->RequestCodeIdAcknowledgement(
        Isolate::TryGetCurrent());
  }
}

void EnsureModuleBuilt(const std::shared_ptr<CodeRecord>& record,
                       Address start) {
  base::MutexGuard guard(&record->module_mutex);
  if (record->module.empty()) {
    BuiltModule built = BuildModule(start, *record);
    record->module = std::move(built.bytes);
    record->import_indices = std::move(built.import_indices);
  }
}

}  // namespace

CodeDispatch::BatchScope::BatchScope() { ++CurrentBatchState().depth; }

CodeDispatch::BatchScope::~BatchScope() {
  BatchState& batch = CurrentBatchState();
  DCHECK_LT(0, batch.depth);
  if (--batch.depth == 0) batch.Flush();
}

void CodeDispatch::RegisterInPlaceCode(const CodeDesc& desc) {
  InstallCode(reinterpret_cast<Address>(desc.buffer),
              static_cast<size_t>(desc.instruction_size()),
              base::Vector<const uint8_t>(desc.buffer + desc.reloc_offset,
                                          desc.reloc_size),
              Mobility::kFixed);
}

void CodeDispatch::RegisterHeapCode(const CodeDesc& desc, Address start) {
  if (desc.origin == nullptr || !desc.origin->has_code_header()) return;
  InstallCode(start, static_cast<size_t>(desc.instruction_size()),
              base::Vector<const uint8_t>(desc.buffer + desc.reloc_offset,
                                          desc.reloc_size),
              Mobility::kMovable);
}

void CodeDispatch::RegisterInstalledCode(
    Address start, size_t instruction_size,
    base::Vector<const uint8_t> relocation_info, Mobility mobility) {
  InstallCode(start, instruction_size, relocation_info, mobility);
}

void CodeDispatch::MoveCode(Address from, Address to) {
  GetRegistry()->Move(from, to);
}

void CodeDispatch::Release(Address start, size_t size) {
  GetRegistry()->Release(start, size);
}

void CodeDispatch::EnterThread() { CurrentThreadTable(); }

void CodeDispatch::AcknowledgeRetiredCodeIds() {
  if (registered_thread_table != nullptr) {
    registered_thread_table->Acknowledge();
  }
}

Address CodeDispatch::Call(Address entry, size_t argc, const intptr_t* argv) {
  CHECK_LE(argc, static_cast<size_t>(wasm_builtin_abi::kCodeEntryParameter));
  EnterThread();
  std::array<intptr_t, kNumRegs> gp{};
  std::copy_n(argv, argc, gp.begin());
#define V8_WASM_FIRST_GP_ARGUMENT(index) gp[index]
#define V8_WASM_GP_ARGUMENT(index) , gp[index]
#define V8_WASM_FP_ARGUMENT(index) , 0.0
  return static_cast<Address>(v8_wasm_call_entry(
      V8_WASM_UNIFORM_PARAMETERS(V8_WASM_FIRST_GP_ARGUMENT, V8_WASM_GP_ARGUMENT,
                                 V8_WASM_GP_ARGUMENT, V8_WASM_FP_ARGUMENT),
      static_cast<intptr_t>(entry)));
#undef V8_WASM_FIRST_GP_ARGUMENT
#undef V8_WASM_GP_ARGUMENT
#undef V8_WASM_FP_ARGUMENT
}

Address CodeDispatch::CallEntryAddress() {
  return reinterpret_cast<Address>(&v8_wasm_call_entry);
}

Address CodeDispatch::HeapBase() {
  return reinterpret_cast<Address>(&__heap_base);
}

void CodeDispatch::CheckCallEntryTargetRange() {
  CHECK_LT(static_cast<uintptr_t>(V8WasmFunctionTableSize()),
           reinterpret_cast<uintptr_t>(&__heap_base));
}

uint32_t CodeDispatch::CodeIdAt(Address entry) { return LoadCodeId(entry); }

bool CodeDispatch::FindCode(Address pc, CodeLayout* layout) {
  return GetRegistry()->Find(pc, layout);
}

Address CodeDispatch::CodeStartForPc(Address pc) {
  CodeLayout layout;
  return FindCode(pc, &layout) ? layout.start : kNullAddress;
}

uint32_t CodeDispatch::ResumeSegmentForPc(Address pc) {
  return GetRegistry()->ResumeSegmentForPc(pc);
}

Address CodeDispatch::LazyCompileStub() {
  static const Address stub = CreateLazyCompileStub();
  return stub;
}

bool CodeDispatch::IsLazyCompileSlot(Address target) {
  const Address stub = LazyCompileStub();
  return target != stub && LoadCodeId(target) == LoadCodeId(stub);
}

}  // namespace internal
}  // namespace v8

namespace {
thread_local uint32_t g_known_generated_code_table_length = 0;

void EnsureGeneratedCodeTableLength(uint32_t required) {
  if (required <= g_known_generated_code_table_length) return;
  g_known_generated_code_table_length = V8WasmGrowGeneratedCodeTable(
      required, v8::internal::InstallerAddress(),
      V8_WASM_UNIFORM_GP_PARAMETER_COUNT, V8_WASM_UNIFORM_FP_PARAMETER_COUNT,
      v8::internal::kPointerBits, v8::internal::kMaxCodeIds);
}
}  // namespace

extern "C" void v8_wasm_grow_generated_code_table(uint32_t id) {
  if (id == v8::internal::kUnregisteredCodeId) {
    FATAL("Call into Wasm generated code that was never registered");
  }
  if (id >= v8::internal::kMaxCodeIds) {
    FATAL("Call into Wasm generated code with id %u beyond the table limit",
          id);
  }
  v8::internal::AcknowledgeOnThisThread();
  EnsureGeneratedCodeTableLength(id + 1);
}

extern "C" void v8_wasm_install_generated_code_on_this_thread(uint32_t id) {
  if (id == v8::internal::kInvalidCodeId) {
    FATAL("Call into Wasm generated code through a cleared code id");
  }
  v8::internal::AcknowledgeOnThisThread();
  v8::internal::Address start = v8::internal::kNullAddress;
  std::shared_ptr<v8::internal::CodeSlab> slab;
  std::vector<uint32_t> live_ids;
  std::vector<uint32_t> live_exports;
  std::shared_ptr<v8::internal::CodeRecord> record =
      v8::internal::GetRegistry()->Lookup(id, &start, &slab, &live_ids,
                                          &live_exports);
  if (!record) FATAL("Call into released Wasm generated code %u", id);
  if (slab != nullptr && !live_ids.empty()) {
    uint32_t max_id = id;
    for (uint32_t live_id : live_ids) {
      if (live_id > max_id) max_id = live_id;
    }
    EnsureGeneratedCodeTableLength(max_id + 1);
    V8WasmInstallGeneratedCodeBatch(
        reinterpret_cast<uintptr_t>(live_ids.data()),
        reinterpret_cast<uintptr_t>(live_exports.data()),
        static_cast<uint32_t>(live_ids.size()),
        reinterpret_cast<uintptr_t>(slab->import_indices.data()),
        static_cast<uint32_t>(slab->import_indices.size()),
        reinterpret_cast<uintptr_t>(slab->module.data()), slab->module.size(),
        v8::internal::InstallerAddress(), V8_WASM_UNIFORM_GP_PARAMETER_COUNT,
        V8_WASM_UNIFORM_FP_PARAMETER_COUNT, v8::internal::kPointerBits);
    return;
  }
  v8::internal::EnsureModuleBuilt(record, start);
  EnsureGeneratedCodeTableLength(id + 1);
  const uint32_t export_index = 0;
  V8WasmInstallGeneratedCodeBatch(
      reinterpret_cast<uintptr_t>(&id),
      reinterpret_cast<uintptr_t>(&export_index), 1,
      reinterpret_cast<uintptr_t>(record->import_indices.data()),
      static_cast<uint32_t>(record->import_indices.size()),
      reinterpret_cast<uintptr_t>(record->module.data()), record->module.size(),
      v8::internal::InstallerAddress(), V8_WASM_UNIFORM_GP_PARAMETER_COUNT,
      V8_WASM_UNIFORM_FP_PARAMETER_COUNT, v8::internal::kPointerBits);
}
