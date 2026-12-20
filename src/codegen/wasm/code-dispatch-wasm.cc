// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/wasm/code-dispatch-wasm.h"

#include <emscripten/em_js.h>
#include <emscripten/heap.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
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
       size_t module_size, uintptr_t installer, uintptr_t js_installer,
       uint32_t gp_count, uint32_t fp_count, uint32_t js_gp_count,
       uint32_t pointer_bits),
      {
        const toU = pointer_bits === 32
                        ? (v) => (v >>> 0)
                        : (v) => Number(BigInt.asUintN(pointer_bits, BigInt(v)));
        const start = toU(module_start);
        const size = toU(module_size);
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
        let typedPair = typedMap.get(wasmExports);
        if (typedPair == null) {
          const makeTypedTable = (initIdx, gpc, fpc) => {
            const initFn = wasmTable.get(initIdx);
            const ptrType = pointer_bits === 64 ? 0x7e : 0x7f;
            const sec = (id, b) => [id, b.length, ...b];
            const sig = [0x60, gpc + fpc];
            for (let i = 0; i < gpc; ++i) sig.push(ptrType);
            for (let i = 0; i < fpc; ++i) sig.push(0x7c);
            sig.push(1, ptrType);
            const bootBytes = new Uint8Array([
              0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
              ...sec(1, [1, ...sig]),
              ...sec(2, [1, 2, 0x76, 0x38, 4, 0x69, 0x6e, 0x69, 0x74, 0x00, 0x00]),
              ...sec(4, [1, 0x40, 0x00, 0x64, 0x00, 0x00, 0x01, 0xd2, 0x00, 0x0b]),
              ...sec(7, [1, 1, 0x74, 1, 0]),
              ...sec(9, [1, 0x03, 0x00, 1, 0]),
            ]);
            const t = new WebAssembly.Instance(
                new WebAssembly.Module(bootBytes), {v8 : {init : initFn}}).exports.t;
            return {t, initFn};
          };
          const u = makeTypedTable(toU(installer), gp_count, fp_count);
          const j = makeTypedTable(toU(js_installer), js_gp_count, 0);
          const rawLen = Math.max(
              wasmExports['v8_wasm_generated_code_table'].length,
              wasmExports['v8_wasm_js_code_table'].length);
          if (rawLen > u.t.length) u.t.grow(rawLen - u.t.length, u.initFn);
          if (rawLen > j.t.length) j.t.grow(rawLen - j.t.length, j.initFn);
          typedPair = {uniform : u.t, js : j.t};
          typedMap.set(wasmExports, typedPair);
        }
        const typedTable = typedPair.uniform;
        const typedJsTable = typedPair.js;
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
            v8_wasm_typed_js_code_table : typedJsTable,
          };
          for (const key of Object.keys(wasmExports)) {
            v8[key] = wasmExports[key];
          }
          cacheMap.set(wasmExports, v8);
        } else {
          if (v8.v8_wasm_typed_code_table == null) {
            v8.v8_wasm_typed_code_table = typedTable;
          }
          if (v8.v8_wasm_typed_js_code_table == null) {
            v8.v8_wasm_typed_js_code_table = typedJsTable;
          }
        }
        if (imports_count > 0) {
          const importsView =
              new Uint32Array(wasmMemory.buffer, toU(imports_ptr), imports_count);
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
        const exports = instance.exports;
        const table = wasmExports['v8_wasm_generated_code_table'];
        const jsTable = wasmExports['v8_wasm_js_code_table'];
        const idsView = new Uint32Array(wasmMemory.buffer, toU(ids_ptr), count);
        const exportsView =
            new Uint32Array(wasmMemory.buffer, toU(exports_ptr), count);
        for (let i = 0; i < count; ++i) {
          const fn = exports['e' + exportsView[i]];
          const rawId = idsView[i];
          const id = rawId & 0x3fffffff;
          if ((rawId & 0x40000000) !== 0) {
            jsTable.set(id, fn);
            typedJsTable.set(id, fn);
          } else {
            table.set(id, fn);
            typedTable.set(id, fn);
          }
        }
      });

EM_JS(uint32_t, V8WasmGrowGeneratedCodeTable,
      (uint32_t size, uintptr_t installer, uintptr_t js_installer,
       uint32_t gp_count, uint32_t fp_count, uint32_t js_gp_count,
       uint32_t pointer_bits, uint32_t limit),
      {
        const toU = pointer_bits === 32
                        ? (v) => (v >>> 0)
                        : (v) => Number(BigInt.asUintN(pointer_bits, BigInt(v)));
        const table = wasmExports['v8_wasm_generated_code_table'];
        const jsTable = wasmExports['v8_wasm_js_code_table'];
        const fill = wasmTable.get(toU(installer));
        const jsFill = wasmTable.get(toU(js_installer));
        let typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) {
          typedMap = new WeakMap();
          globalThis.__v8WasmTypedTableCache = typedMap;
        }
        let typedPair = typedMap.get(wasmExports);
        if (typedPair == null) {
          const makeTypedTable = (initFn, gpc, fpc) => {
            const ptrType = pointer_bits === 64 ? 0x7e : 0x7f;
            const sec = (id, b) => [id, b.length, ...b];
            const sig = [0x60, gpc + fpc];
            for (let i = 0; i < gpc; ++i) sig.push(ptrType);
            for (let i = 0; i < fpc; ++i) sig.push(0x7c);
            sig.push(1, ptrType);
            const bootBytes = new Uint8Array([
              0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
              ...sec(1, [1, ...sig]),
              ...sec(2, [1, 2, 0x76, 0x38, 4, 0x69, 0x6e, 0x69, 0x74, 0x00, 0x00]),
              ...sec(4, [1, 0x40, 0x00, 0x64, 0x00, 0x00, 0x01, 0xd2, 0x00, 0x0b]),
              ...sec(7, [1, 1, 0x74, 1, 0]),
              ...sec(9, [1, 0x03, 0x00, 1, 0]),
            ]);
            return new WebAssembly.Instance(
                new WebAssembly.Module(bootBytes), {v8 : {init : initFn}}).exports.t;
          };
          typedPair = {
            uniform : makeTypedTable(fill, gp_count, fp_count),
            js : makeTypedTable(jsFill, js_gp_count, 0),
          };
          typedMap.set(wasmExports, typedPair);
        }
        const typedTable = typedPair.uniform;
        const typedJsTable = typedPair.js;
        const length = Math.max(table.length, jsTable.length);
        const nextLength = size <= length
                               ? length
                               : Math.min(Math.max(size, 2 * length), limit);
        if (nextLength > table.length) {
          table.grow(nextLength - table.length, fill);
        }
        if (nextLength > jsTable.length) {
          jsTable.grow(nextLength - jsTable.length, jsFill);
        }
        if (nextLength > typedTable.length) {
          typedTable.grow(nextLength - typedTable.length, fill);
        }
        if (nextLength > typedJsTable.length) {
          typedJsTable.grow(nextLength - typedJsTable.length, jsFill);
        }
        return nextLength;
      });

EM_JS(void, V8WasmResetTypedCodeTable,
      (uintptr_t installer, uintptr_t js_installer, uint32_t pointer_bits),
      {
        const typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) return;
        const typedPair = typedMap.get(wasmExports);
        if (typedPair == null) return;
        const toU = pointer_bits === 32
                        ? (v) => (v >>> 0)
                        : (v) => Number(BigInt.asUintN(pointer_bits, BigInt(v)));
        const fill = wasmTable.get(toU(installer));
        const jsFill = wasmTable.get(toU(js_installer));
        const uLen = typedPair.uniform.length;
        for (let i = 0; i < uLen; ++i) typedPair.uniform.set(i, fill);
        const jLen = typedPair.js.length;
        for (let i = 0; i < jLen; ++i) typedPair.js.set(i, jsFill);
      });

EM_JS(void, V8WasmResetTypedCodeBatch,
      (uintptr_t ids_ptr, uint32_t count, uintptr_t installer,
       uintptr_t js_installer, uint32_t pointer_bits),
      {
        if (count === 0) return;
        const typedMap = globalThis.__v8WasmTypedTableCache;
        if (typedMap == null) return;
        const typedPair = typedMap.get(wasmExports);
        if (typedPair == null) return;
        const toU = pointer_bits === 32
                        ? (v) => (v >>> 0)
                        : (v) => Number(BigInt.asUintN(pointer_bits, BigInt(v)));
        const fill = wasmTable.get(toU(installer));
        const jsFill = wasmTable.get(toU(js_installer));
        const uLen = typedPair.uniform.length;
        const jLen = typedPair.js.length;
        const idsView = new Uint32Array(wasmMemory.buffer, toU(ids_ptr), count);
        for (let i = 0; i < count; ++i) {
          const id = idsView[i];
          if (id < uLen) typedPair.uniform.set(id, fill);
          if (id < jLen) typedPair.js.set(id, jsFill);
        }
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
intptr_t v8_wasm_install_js_code(intptr_t p0, intptr_t p1, intptr_t p2,
                                 intptr_t p3, intptr_t p4, intptr_t p5,
                                 intptr_t p6, intptr_t p7);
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
using wasm_builtin_abi::kCodeIdMask;
using wasm_builtin_abi::kCodeIdOffset;
using wasm_builtin_abi::kFirstAssignedCodeId;
using wasm_builtin_abi::kInvalidCodeId;
using wasm_builtin_abi::kJsCodeEntryParameter;
using wasm_builtin_abi::kJsCodeIdBit;
using wasm_builtin_abi::kRedispatchCodeId;
using wasm_builtin_abi::kUnregisteredCodeId;

static_assert(kCodeIdOffset == 0);
static_assert(kInvalidCodeId == 0);
static_assert(kRedispatchCodeId == 1);

constexpr uint32_t kPointerBits = kSystemPointerSize * kBitsPerByte;
constexpr uint32_t kMaxCodeIds =
    static_cast<uint32_t>(wasm::kV8MaxWasmTableSize);
constexpr size_t kMaxSlabFunctions = 64;
constexpr size_t kDefaultMaxTombstones = 4096;

EM_JS(void, V8WasmVerifyRequiredExports, (), {
  const required = [
    '__stack_pointer',
    'v8_wasm_generated_code_table',
    'v8_wasm_js_code_table',
    'v8_wasm_host_stack_used',
    'v8_wasm_resume_segment',
  ];
  for (const name of required) {
    if (wasmExports[name] == null) {
      throw new Error('Missing required V8 Wasm export: ' + name);
    }
  }
});

struct ThreadEntry {
  std::atomic<bool> active{false};
  uint64_t acknowledged_epoch = 0;  // Guarded by Registry::mutex_.
};
static_assert(wasm::kV8MaxWasmTableSize < kUnregisteredCodeId);
static_assert(kMaxCodeIds < kJsCodeIdBit);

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

uintptr_t JsInstallerAddress() {
  return reinterpret_cast<uintptr_t>(&v8_wasm_install_js_code);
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

void ResolveCodeOffsetInBody(uint8_t* body, size_t body_size,
                             const WasmRelocation& relocation, Address start,
                             CodeDispatch::Mobility mobility, bool is_js_abi) {
  constexpr size_t kEntryLoadSize = 2;
  constexpr size_t kConstantSize = kWasmPointerOps.padded_constant_size;
  CHECK_LT(relocation.value, body_size + kCodeHeaderSize);
  CHECK_GE(relocation.offset, kCodeHeaderSize + kEntryLoadSize + 1);
  const size_t rel_off = relocation.offset - kCodeHeaderSize;
  CHECK_LT(rel_off + kConstantSize, body_size);
  uint8_t* const constant = body + rel_off;
  uint8_t* const entry_load = constant - 1 - kEntryLoadSize;
  uint8_t* const add = constant + kConstantSize;
  const uint32_t expected_entry_param =
      is_js_abi ? kJsCodeEntryParameter : wasm_builtin_abi::kCodeEntryParameter;
  CHECK_EQ(entry_load[0], static_cast<uint8_t>(WasmByte::kLocalGet));
  CHECK_EQ(entry_load[1], static_cast<uint8_t>(expected_entry_param));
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
             CodeDispatch::Mobility mobility, bool is_js_abi,
             std::vector<WasmRelocation> relocations)
      : start(start),
        size(size),
        instruction_size(instruction_size),
        mobility(mobility),
        is_js_abi(is_js_abi),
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
  const bool is_js_abi;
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
    bool is_js_abi;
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

void EmitU32V(std::vector<uint8_t>* out, uint32_t value) {
  const size_t pos = out->size();
  out->resize(pos + wasm::LEBHelper::sizeof_u32v(value));
  uint8_t* cursor = out->data() + pos;
  wasm::LEBHelper::write_u32v(&cursor, value);
}

void EmitString(std::vector<uint8_t>* out, const char* str, size_t len) {
  EmitU32V(out, static_cast<uint32_t>(len));
  out->insert(out->end(), reinterpret_cast<const uint8_t*>(str),
              reinterpret_cast<const uint8_t*>(str) + len);
}

void EmitString(std::vector<uint8_t>* out, const std::string& str) {
  EmitString(out, str.data(), str.size());
}

void EmitUintDecimalString(std::vector<uint8_t>* out, uint32_t value) {
  char buf[16];
  char* p = buf + sizeof(buf);
  do {
    *--p = static_cast<char>('0' + (value % 10));
    value /= 10;
  } while (value != 0);
  EmitString(out, p, static_cast<size_t>((buf + sizeof(buf)) - p));
}

void EmitExportName(std::vector<uint8_t>* out, uint32_t index) {
  char buf[16];
  char* p = buf + sizeof(buf);
  do {
    *--p = static_cast<char>('0' + (index % 10));
    index /= 10;
  } while (index != 0);
  *--p = 'e';
  EmitString(out, p, static_cast<size_t>((buf + sizeof(buf)) - p));
}

void EmitSection(std::vector<uint8_t>* out, uint8_t id,
                 const std::vector<uint8_t>& payload) {
  out->push_back(id);
  EmitU32V(out, static_cast<uint32_t>(payload.size()));
  out->insert(out->end(), payload.begin(), payload.end());
}

struct StaticModuleFragments {
  std::vector<uint8_t> type_section;
  std::vector<uint8_t> prefix_imports;
  std::vector<uint8_t> suffix_imports;
  uint32_t static_import_count = 0;

  StaticModuleFragments() {
    std::vector<uint8_t> type_payload;
    wasm_builtin_abi::EmitTypeSection(&type_payload);
    EmitSection(&type_section, wasm::kTypeSectionCode, type_payload);

    // Prefix imports: kAbiGlobalCount globals (matches WasmModuleBuilder order).
    for (uint32_t index = 0; index < kAbiGlobalCount; ++index) {
      const wasm_builtin_abi::AbiGlobal& global = kAbiGlobals[index];
      const std::string name = global.imported_name
                                   ? std::string(global.imported_name)
                                   : EmbeddedSymbolName(global.embedded_name);
      EmitString(&prefix_imports, "v8", 2);
      EmitString(&prefix_imports, name);
      prefix_imports.push_back(wasm::kExternalGlobal);
      prefix_imports.push_back(static_cast<uint8_t>(global.type));
      prefix_imports.push_back(1);  // mutable
      ++static_import_count;
    }

    // Suffix imports: tables (0, 1, 2), memory, tag (matches WasmModuleBuilder).
    // Table 0: __indirect_function_table (funcref, min 0)
    EmitString(&suffix_imports, "v8", 2);
    EmitString(&suffix_imports, "__indirect_function_table", 25);
    suffix_imports.push_back(wasm::kExternalTable);
    suffix_imports.push_back(wasm::kFuncRefCode);
    suffix_imports.push_back(
        wasm_builtin_abi::kFunctionTableIndexType == WasmValType::kI64
            ? wasm::kMemory64NoMaximum
            : wasm::kNoMaximum);
    EmitU32V(&suffix_imports, 0);
    ++static_import_count;

    // Table 1: v8_wasm_typed_code_table ((ref $kBuiltinTypeIndex), min 0)
    EmitString(&suffix_imports, "v8", 2);
    EmitString(&suffix_imports, "v8_wasm_typed_code_table", 24);
    suffix_imports.push_back(wasm::kExternalTable);
    suffix_imports.push_back(wasm::kRefCode);
    EmitU32V(&suffix_imports, wasm_builtin_abi::kBuiltinTypeIndex);
    suffix_imports.push_back(
        wasm_builtin_abi::kGeneratedCodeTableIndexType == WasmValType::kI64
            ? wasm::kMemory64NoMaximum
            : wasm::kNoMaximum);
    EmitU32V(&suffix_imports, 0);
    ++static_import_count;

    // Table 2: v8_wasm_typed_js_code_table ((ref $kJsFunctionTypeIndex), min 0)
    EmitString(&suffix_imports, "v8", 2);
    EmitString(&suffix_imports, "v8_wasm_typed_js_code_table", 27);
    suffix_imports.push_back(wasm::kExternalTable);
    suffix_imports.push_back(wasm::kRefCode);
    EmitU32V(&suffix_imports, wasm_builtin_abi::kJsFunctionTypeIndex);
    suffix_imports.push_back(
        wasm_builtin_abi::kGeneratedCodeTableIndexType == WasmValType::kI64
            ? wasm::kMemory64NoMaximum
            : wasm::kNoMaximum);
    EmitU32V(&suffix_imports, 0);
    ++static_import_count;

    // Memory import: "v8"."memory"
    EmitString(&suffix_imports, "v8", 2);
    EmitString(&suffix_imports, "memory", 6);
    suffix_imports.push_back(wasm::kExternalMemory);
#if defined(__EMSCRIPTEN_PTHREADS__)
    constexpr bool kSharedMemory = true;
#else
    constexpr bool kSharedMemory = false;
#endif
    constexpr bool kIsMem64 =
        wasm_builtin_abi::kPointerType == WasmValType::kI64;
    uint8_t mem_limits = wasm::kWithMaximum;
    if (kSharedMemory) mem_limits |= 0x02;
    if (kIsMem64) mem_limits |= 0x04;
    suffix_imports.push_back(mem_limits);
    EmitU32V(&suffix_imports, 0);
    EmitU32V(&suffix_imports, MaximumMemoryPages());
    ++static_import_count;

    // Tag import: exception tag
    EmitString(&suffix_imports, "v8", 2);
    EmitString(&suffix_imports,
               EmbeddedSymbolName(wasm_builtin_abi::kExceptionTagEmbeddedName));
    suffix_imports.push_back(wasm::kExternalTag);
    EmitU32V(&suffix_imports, wasm::kExceptionAttribute);
    EmitU32V(&suffix_imports, wasm_builtin_abi::kExceptionTagTypeIndex);
    ++static_import_count;
  }
};

DEFINE_LAZY_LEAKY_OBJECT_GETTER(StaticModuleFragments, GetStaticModuleFragments)

BuiltModule BuildModuleForRecordsReference(
    base::Vector<const ModuleInput> inputs) {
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
  CHECK_EQ(
      wasm_builtin_abi::kJsCodeTableIndex,
      builder.AddTableImport(
          base::StaticCharVector("v8_wasm_typed_js_code_table"),
          wasm::ValueType::Ref(
              wasm::ModuleTypeIndex{wasm_builtin_abi::kJsFunctionTypeIndex},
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
    const size_t body_size = record.size - kCodeHeaderSize;
    std::vector<uint8_t> body(
        reinterpret_cast<const uint8_t*>(start) + kCodeHeaderSize,
        reinterpret_cast<const uint8_t*>(start) + record.size);
    for (const WasmRelocation& relocation : record.relocations) {
      uint8_t* field = body.data() + (relocation.offset - kCodeHeaderSize);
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
          ResolveCodeOffsetInBody(body.data(), body_size, relocation, start,
                                  record.mobility, record.is_js_abi);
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
        wasm::ModuleTypeIndex{record.is_js_abi
                                  ? wasm_builtin_abi::kJsFunctionTypeIndex
                                  : wasm_builtin_abi::kBuiltinTypeIndex});
    function->SetEncodedBody(base::VectorOf(body));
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

void VerifySectionsMatch(const std::vector<uint8_t>& direct,
                         const std::vector<uint8_t>& ref) {
  auto read_u32v = [](const uint8_t*& p, const uint8_t* end) -> uint32_t {
    uint32_t val = 0;
    uint32_t shift = 0;
    uint8_t b;
    do {
      CHECK_LT(p, end);
      b = *p++;
      val |= static_cast<uint32_t>(b & 0x7f) << shift;
      shift += 7;
    } while (b & 0x80);
    return val;
  };
  auto is_same_func_sig = [](uint32_t a, uint32_t b) -> bool {
    if (a == b) return true;
    std::vector<uint8_t> pa, ra, pb, rb;
    uint32_t idx = 0;
    wasm_builtin_abi::ForEachType([&](base::Vector<const uint8_t> params,
                                      base::Vector<const uint8_t> results) {
      if (idx == a) {
        pa.assign(params.begin(), params.end());
        ra.assign(results.begin(), results.end());
      }
      if (idx == b) {
        pb.assign(params.begin(), params.end());
        rb.assign(results.begin(), results.end());
      }
      ++idx;
    });
    return pa == pb && ra == rb;
  };
  CHECK_GE(direct.size(), 8u);
  CHECK_GE(ref.size(), 8u);
  CHECK_EQ(std::memcmp(direct.data(), ref.data(), 8), 0);
  const uint8_t* dp = direct.data() + 8;
  const uint8_t* dend = direct.data() + direct.size();
  const uint8_t* rp = ref.data() + 8;
  const uint8_t* rend = ref.data() + ref.size();
  while (dp < dend || rp < rend) {
    // WasmModuleBuilder always appends an optional "name" debug custom section
    // when there are function imports; the direct emitter omits it by design.
    if (dp == dend && rp < rend) {
      const uint8_t rid = *rp++;
      const uint32_t rlen = read_u32v(rp, rend);
      CHECK_EQ(rid, wasm::kUnknownSectionCode);
      CHECK_GE(rlen, 5u);
      CHECK_LE(rp + rlen, rend);
      CHECK_EQ(std::memcmp(rp, "\x04name", 5), 0);
      rp += rlen;
      CHECK_EQ(rp, rend);
      break;
    }
    CHECK_LT(dp, dend);
    CHECK_LT(rp, rend);
    const uint8_t did = *dp++;
    const uint8_t rid = *rp++;
    CHECK_EQ(did, rid);
    const uint32_t dlen = read_u32v(dp, dend);
    const uint32_t rlen = read_u32v(rp, rend);
    CHECK_LE(dp + dlen, dend);
    CHECK_LE(rp + rlen, rend);
    if (did == wasm::kImportSectionCode) {
      // WasmModuleBuilder::AddImport canonicalizes structurally identical
      // signatures (e.g. kWriteBarrierTypeIndex -> I32VoidCallTypeIndex(4)).
      // Verify every import entry matches byte-for-byte except canonicalized
      // equivalent function type indices.
      const uint8_t* di = dp;
      const uint8_t* di_end = dp + dlen;
      const uint8_t* ri = rp;
      const uint8_t* ri_end = rp + rlen;
      const uint32_t dcount = read_u32v(di, di_end);
      const uint32_t rcount = read_u32v(ri, ri_end);
      CHECK_EQ(dcount, rcount);
      for (uint32_t k = 0; k < dcount; ++k) {
        const uint32_t dml = read_u32v(di, di_end);
        const uint32_t rml = read_u32v(ri, ri_end);
        CHECK_EQ(dml, rml);
        CHECK_EQ(std::memcmp(di, ri, dml), 0);
        di += dml;
        ri += rml;
        const uint32_t dfl = read_u32v(di, di_end);
        const uint32_t rfl = read_u32v(ri, ri_end);
        CHECK_EQ(dfl, rfl);
        CHECK_EQ(std::memcmp(di, ri, dfl), 0);
        di += dfl;
        ri += rfl;
        const uint8_t dkind = *di++;
        const uint8_t rkind = *ri++;
        CHECK_EQ(dkind, rkind);
        if (dkind == wasm::kExternalFunction) {
          const uint32_t dt = read_u32v(di, di_end);
          const uint32_t rt = read_u32v(ri, ri_end);
          CHECK(is_same_func_sig(dt, rt));
        } else {
          // Compare remaining static suffix/prefix bytes directly up to end.
          if (dkind == wasm::kExternalGlobal) {
            CHECK_EQ(std::memcmp(di, ri, 2), 0);
            di += 2;
            ri += 2;
          } else if (dkind == wasm::kExternalTag) {
            CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
            CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
          } else if (dkind == wasm::kExternalTable) {
            const uint8_t dtc = *di++;
            const uint8_t rtc = *ri++;
            CHECK_EQ(dtc, rtc);
            if (dtc == wasm::kRefCode) {
              CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
            }
            CHECK_EQ(*di++, *ri++);
            CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
          } else if (dkind == wasm::kExternalMemory) {
            const uint8_t dlim = *di++;
            const uint8_t rlim = *ri++;
            CHECK_EQ(dlim, rlim);
            CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
            if (dlim & 1) {
              CHECK_EQ(read_u32v(di, di_end), read_u32v(ri, ri_end));
            }
          } else {
            UNREACHABLE();
          }
        }
      }
      CHECK_EQ(di, di_end);
      CHECK_EQ(ri, ri_end);
    } else {
      CHECK_EQ(dlen, rlen);
      CHECK_EQ(std::memcmp(dp, rp, dlen), 0);
    }
    dp += dlen;
    rp += rlen;
  }
}

BuiltModule BuildModuleForRecords(base::Vector<const ModuleInput> inputs) {
  CHECK(!inputs.empty());
  const StaticModuleFragments* fragments = GetStaticModuleFragments();

  // Flat builtin import dedup table (O(used_builtins), zero heap allocs).
  struct FuncImportTable {
    std::array<uint32_t, Builtins::kBuiltinCount> map;
    FuncImportTable() { map.fill(std::numeric_limits<uint32_t>::max()); }
  };
#if __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wexit-time-destructors"
#endif
  thread_local FuncImportTable builtin_import_map;
#if __clang__
#pragma clang diagnostic pop
#endif

  std::vector<uint32_t> touched_builtins;
  std::vector<uint32_t> import_indices;
  std::vector<uint32_t> import_types;
  std::optional<uint32_t> call_entry_import;
  size_t total_body_bytes = 0;

  for (const ModuleInput& input : inputs) {
    total_body_bytes += input.record->size - kCodeHeaderSize;
    for (const WasmRelocation& relocation : input.record->relocations) {
      if (relocation.kind == WasmRelocation::Kind::kFunctionIndex) {
        CHECK_LT(relocation.value, Builtins::kBuiltinCount);
        if (builtin_import_map.map[relocation.value] ==
            std::numeric_limits<uint32_t>::max()) {
          const Builtin target =
              Builtins::FromInt(static_cast<int>(relocation.value));
          const uint32_t func_idx = static_cast<uint32_t>(import_indices.size());
          builtin_import_map.map[relocation.value] = func_idx;
          touched_builtins.push_back(relocation.value);
          import_indices.push_back(
              static_cast<uint32_t>(Builtins::CallEntrypointOf(target)));
          import_types.push_back(MacroAssembler::BuiltinTypeIndex(target));
        }
      } else if (relocation.kind ==
                     WasmRelocation::Kind::kCallEntryFunctionIndex &&
                 !call_entry_import.has_value()) {
        call_entry_import = static_cast<uint32_t>(import_indices.size());
        import_indices.push_back(
            static_cast<uint32_t>(CodeDispatch::CallEntryAddress()));
        import_types.push_back(wasm_builtin_abi::kCallEntryTypeIndex);
      }
    }
  }
  const uint32_t total_function_imports =
      static_cast<uint32_t>(import_indices.size());

  std::vector<uint8_t> out;
  out.reserve(fragments->type_section.size() +
              fragments->prefix_imports.size() +
              fragments->suffix_imports.size() +
              total_function_imports * 16 + inputs.size() * 24 +
              total_body_bytes + 256);

  // Magic + version.
  static constexpr uint8_t kWasmHeader[8] = {0x00, 0x61, 0x73, 0x6d,
                                             0x01, 0x00, 0x00, 0x00};
  out.insert(out.end(), kWasmHeader, kWasmHeader + 8);

  // Section 1: Type (precomputed).
  out.insert(out.end(), fragments->type_section.begin(),
             fragments->type_section.end());

  // Section 2: Import (prefix globals + dynamic func imports + suffix).
  {
    std::vector<uint8_t> payload;
    payload.reserve(fragments->prefix_imports.size() +
                    fragments->suffix_imports.size() +
                    total_function_imports * 16 + 8);
    EmitU32V(&payload,
             fragments->static_import_count + total_function_imports);
    payload.insert(payload.end(), fragments->prefix_imports.begin(),
                   fragments->prefix_imports.end());
    for (uint32_t i = 0; i < total_function_imports; ++i) {
      EmitString(&payload, "v8", 2);
      EmitUintDecimalString(&payload, import_indices[i]);
      payload.push_back(wasm::kExternalFunction);
      EmitU32V(&payload, import_types[i]);
    }
    payload.insert(payload.end(), fragments->suffix_imports.begin(),
                   fragments->suffix_imports.end());
    EmitSection(&out, wasm::kImportSectionCode, payload);
  }

  // Section 3: Function.
  {
    std::vector<uint8_t> payload;
    payload.reserve(inputs.size() * 2 + 5);
    EmitU32V(&payload, static_cast<uint32_t>(inputs.size()));
    for (const ModuleInput& input : inputs) {
      EmitU32V(&payload, input.record->is_js_abi
                             ? wasm_builtin_abi::kJsFunctionTypeIndex
                             : wasm_builtin_abi::kBuiltinTypeIndex);
    }
    EmitSection(&out, wasm::kFunctionSectionCode, payload);
  }

  // Section 7: Export.
  {
    std::vector<uint8_t> payload;
    payload.reserve(inputs.size() * 10 + 5);
    EmitU32V(&payload, static_cast<uint32_t>(inputs.size()));
    for (uint32_t index = 0; index < inputs.size(); ++index) {
      EmitExportName(&payload, index);
      payload.push_back(wasm::kExternalFunction);
      EmitU32V(&payload, total_function_imports + index);
    }
    EmitSection(&out, wasm::kExportSectionCode, payload);
  }

  // Custom section: metadata.code.branch_hint (must precede Code section).
  {
    std::vector<std::vector<std::pair<uint32_t, uint8_t>>> per_func_hints;
    uint32_t hinted_function_count = 0;
    for (size_t index = 0; index < inputs.size(); ++index) {
      std::vector<std::pair<uint32_t, uint8_t>> hints;
      for (const WasmRelocation& relocation :
           inputs[index].record->relocations) {
        if (relocation.kind == WasmRelocation::Kind::kBranchHintFalse ||
            relocation.kind == WasmRelocation::Kind::kBranchHintTrue) {
          hints.emplace_back(relocation.offset - kCodeHeaderSize,
                             static_cast<uint8_t>(relocation.value));
        }
      }
      if (!hints.empty()) {
        std::sort(hints.begin(), hints.end(),
                  [](const auto& a, const auto& b) {
                    return a.first < b.first;
                  });
        hints.erase(std::unique(hints.begin(), hints.end(),
                                [](const auto& a, const auto& b) {
                                  return a.first == b.first;
                                }),
                    hints.end());
        if (per_func_hints.empty()) per_func_hints.resize(inputs.size());
        per_func_hints[index] = std::move(hints);
        ++hinted_function_count;
      }
    }
    if (hinted_function_count > 0) {
      std::vector<uint8_t> payload;
      EmitString(&payload, "metadata.code.branch_hint", 25);
      EmitU32V(&payload, hinted_function_count);
      for (uint32_t index = 0; index < inputs.size(); ++index) {
        const auto& hints = per_func_hints[index];
        if (hints.empty()) continue;
        EmitU32V(&payload, total_function_imports + index);
        EmitU32V(&payload, static_cast<uint32_t>(hints.size()));
        for (const auto& [offset, direction] : hints) {
          EmitU32V(&payload, offset);
          EmitU32V(&payload, 1);
          payload.push_back(direction);
        }
      }
      EmitSection(&out, wasm::kUnknownSectionCode, payload);
    }
  }

  // Section 10: Code (single-copy into output buffer + in-place reloc patch).
  {
    std::vector<uint8_t> payload;
    payload.reserve(total_body_bytes + inputs.size() * 6 + 5);
    EmitU32V(&payload, static_cast<uint32_t>(inputs.size()));
    for (size_t index = 0; index < inputs.size(); ++index) {
      const Address start = inputs[index].start;
      const CodeRecord& record = *inputs[index].record;
      const size_t body_size = record.size - kCodeHeaderSize;
      EmitU32V(&payload, static_cast<uint32_t>(body_size));
      const size_t body_pos = payload.size();
      payload.resize(body_pos + body_size);
      uint8_t* const body = payload.data() + body_pos;
      std::memcpy(body,
                  reinterpret_cast<const uint8_t*>(start) + kCodeHeaderSize,
                  body_size);
      for (const WasmRelocation& relocation : record.relocations) {
        uint8_t* field = body + (relocation.offset - kCodeHeaderSize);
        switch (relocation.kind) {
          case WasmRelocation::Kind::kFunctionIndex:
            Assembler::WritePaddedI32(
                field, static_cast<int32_t>(
                           builtin_import_map.map[relocation.value]));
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
            ResolveCodeOffsetInBody(body, body_size, relocation, start,
                                    record.mobility, record.is_js_abi);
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
    }
    EmitSection(&out, wasm::kCodeSectionCode, payload);
  }

  for (uint32_t b : touched_builtins) {
    builtin_import_map.map[b] = std::numeric_limits<uint32_t>::max();
  }

  static const bool verify_direct =
      std::getenv("V8_WASM_VERIFY_DIRECT_EMITTER") != nullptr;
  if (V8_UNLIKELY(verify_direct)) {
    BuiltModule ref = BuildModuleForRecordsReference(inputs);
    CHECK(import_indices == ref.import_indices);
    VerifySectionsMatch(out, ref.bytes);
  }

  return {std::move(out), std::move(import_indices)};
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
      CodeDispatch::Mobility mobility, bool is_js_abi) {
    base::MutexGuard guard(&mutex_);
    if (mobility == CodeDispatch::Mobility::kFixed) {
      CHECK(!HasEmbeddedObjects(start, instruction_size, relocation_info));
    }
    const size_t size = GeneratedCodeSize(start, instruction_size);
    auto record = std::make_shared<CodeRecord>(
        start, size, instruction_size, mobility, is_js_abi,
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
        slab->entries.push_back({id, export_index, record->is_js_abi, record});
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
    const uint32_t raw_id = LoadCodeId(to);
    CHECK_NE(raw_id, kUnregisteredCodeId);
    CHECK_EQ(raw_id & kCodeIdMask, id);
    CHECK_EQ((raw_id & kJsCodeIdBit) != 0, record->is_js_abi);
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
          live_ids->push_back(entry.id | (entry.is_js_abi ? kJsCodeIdBit : 0));
          live_exports->push_back(entry.export_index);
        }
      }
    }
    return record;
  }

  uint64_t CurrentEpochSeqCst() const {
    return published_epoch_.load(std::memory_order_seq_cst);
  }

  uint64_t AddThread(ThreadEntry* entry) {
    base::MutexGuard guard(&mutex_);
    entry->active.store(false, std::memory_order_relaxed);
    entry->acknowledged_epoch = epoch_;
    threads_.push_back(entry);
    return epoch_;
  }

  void RemoveThread(ThreadEntry* entry) {
    base::MutexGuard guard(&mutex_);
    entry->active.store(false, std::memory_order_release);
    auto it = std::find(threads_.begin(), threads_.end(), entry);
    if (it != threads_.end()) {
      threads_.erase(it);
    }
    Recycle();
  }

  std::vector<uint32_t> RetiredSince(ThreadEntry* entry, uint64_t* epoch,
                                     bool* needs_full_reset) {
    base::MutexGuard guard(&mutex_);
    const uint64_t acknowledged = entry->acknowledged_epoch;
    *epoch = epoch_;
    if (acknowledged < tombstone_floor_epoch_) {
      *needs_full_reset = true;
      return {};
    }
    *needs_full_reset = false;
    std::vector<uint32_t> ids;
    auto cmp = [](uint64_t value, const std::pair<uint64_t, uint32_t>& e) {
      return value < e.first;
    };
    auto first_tomb = std::upper_bound(tombstones_.begin(), tombstones_.end(),
                                       acknowledged, cmp);
    for (auto it = first_tomb; it != tombstones_.end(); ++it) {
      ids.push_back(it->second);
    }
    auto first_ret =
        std::upper_bound(retired_.begin(), retired_.end(), acknowledged, cmp);
    for (auto it = first_ret; it != retired_.end(); ++it) {
      ids.push_back(it->second);
    }
    return ids;
  }

  uint64_t CompleteFullReset(ThreadEntry* entry) {
    base::MutexGuard guard(&mutex_);
    entry->active.store(true, std::memory_order_seq_cst);
    entry->acknowledged_epoch = epoch_;
    ++full_reset_count_;
    Recycle();
    return epoch_;
  }

  void Acknowledge(ThreadEntry* entry, uint64_t epoch) {
    base::MutexGuard guard(&mutex_);
    entry->acknowledged_epoch = epoch;
    Recycle();
  }

  bool TakeAcknowledgementRequest() {
    if (published_epoch_.load(std::memory_order_acquire) <=
        requested_epoch_.load(std::memory_order_relaxed)) {
      return false;
    }
    base::MutexGuard guard(&mutex_);
    if (retired_.empty()) return false;
    const uint64_t latest_retired = retired_.back().first;
    if (latest_retired <= requested_epoch_.load(std::memory_order_relaxed)) {
      return false;
    }
    bool has_active_laggard = false;
    for (const ThreadEntry* entry : threads_) {
      if (entry->active.load(std::memory_order_seq_cst) &&
          entry->acknowledged_epoch < latest_retired) {
        has_active_laggard = true;
        break;
      }
    }
    if (!has_active_laggard) return false;
    requested_epoch_.store(latest_retired, std::memory_order_relaxed);
    return true;
  }

  CodeDispatch::ReclamationStats GetStats() {
    base::MutexGuard guard(&mutex_);
    Recycle();
    return CodeDispatch::ReclamationStats{
        retired_.size(),
        tombstones_.size(),
        free_ids_.size(),
        epoch_,
        tombstone_floor_epoch_,
        full_reset_count_,
    };
  }

  void SetMaxTombstones(size_t max_tombstones) {
    base::MutexGuard guard(&mutex_);
    max_tombstones_ = max_tombstones;
    while (tombstones_.size() > max_tombstones_) {
      tombstone_floor_epoch_ =
          std::max(tombstone_floor_epoch_, tombstones_.front().first);
      tombstones_.pop_front();
    }
  }

 private:
  uint32_t AssignId() {
    if (free_ids_.empty()) {
      Recycle();
    }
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
    StoreCodeId(record->start, id | (record->is_js_abi ? kJsCodeIdBit : 0));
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
    retired_.emplace_back(epoch_, id);
    published_epoch_.store(epoch_, std::memory_order_seq_cst);
    Recycle();
  }

  void Recycle() {
    uint64_t acknowledged = epoch_;
    for (const ThreadEntry* entry : threads_) {
      if (entry->active.load(std::memory_order_seq_cst)) {
        acknowledged = std::min(acknowledged, entry->acknowledged_epoch);
      }
    }
    while (!retired_.empty() && retired_.front().first <= acknowledged) {
      const auto front = retired_.front();
      retired_.pop_front();
      free_ids_.push_back(front.second);
      if (max_tombstones_ > 0) {
        tombstones_.push_back(front);
        while (tombstones_.size() > max_tombstones_) {
          tombstone_floor_epoch_ =
              std::max(tombstone_floor_epoch_, tombstones_.front().first);
          tombstones_.pop_front();
        }
      } else {
        tombstone_floor_epoch_ = std::max(tombstone_floor_epoch_, front.first);
      }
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
  std::deque<std::pair<uint64_t, uint32_t>> tombstones_;
  size_t max_tombstones_ = kDefaultMaxTombstones;
  uint64_t epoch_ = 0;
  uint64_t tombstone_floor_epoch_ = 0;
  uint64_t full_reset_count_ = 0;
  std::atomic<uint64_t> published_epoch_{0};
  std::atomic<uint64_t> requested_epoch_{0};
  std::vector<ThreadEntry*> threads_;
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
                 CodeDispatch::Mobility mobility, bool is_js_abi) {
  auto installed = GetRegistry()->Install(start, instruction_size,
                                          relocation_info, mobility, is_js_abi);
  BatchState& batch = CurrentBatchState();
  if (batch.depth == 0) return;
  batch.pending.push_back(std::move(installed));
  if (batch.pending.size() >= kMaxSlabFunctions) batch.Flush();
}

thread_local ThreadTable* registered_thread_table = nullptr;

class ThreadTable {
 public:
  ThreadTable() {
    V8WasmVerifyRequiredExports();
    acknowledged_epoch_ = GetRegistry()->AddThread(&entry_);
    ResetAllTables();
    registered_thread_table = this;
  }

  ~ThreadTable() {
    registered_thread_table = nullptr;
    GetRegistry()->RemoveThread(&entry_);
  }

  ThreadTable(const ThreadTable&) = delete;
  ThreadTable& operator=(const ThreadTable&) = delete;

  void EnterExecution() {
    if (active_depth_++ > 0) return;
    entry_.active.store(true, std::memory_order_seq_cst);
    if (GetRegistry()->CurrentEpochSeqCst() == acknowledged_epoch_) return;
    Reconcile();
  }

  void LeaveExecution() {
    DCHECK_GT(active_depth_, 0);
    if (--active_depth_ > 0) return;
    entry_.active.store(false, std::memory_order_release);
  }

  bool IsActive() const { return active_depth_ > 0; }

  void Acknowledge() {
    if (GetRegistry()->CurrentEpochSeqCst() == acknowledged_epoch_) return;
    Reconcile();
  }

 private:
  void ResetAllTables() {
    v8_wasm_reset_generated_code_table();
    V8WasmResetTypedCodeTable(InstallerAddress(), JsInstallerAddress(),
                              kPointerBits);
  }

  void Reconcile() {
    uint64_t epoch = 0;
    bool needs_full_reset = false;
    const std::vector<uint32_t> ids =
        GetRegistry()->RetiredSince(&entry_, &epoch, &needs_full_reset);
    if (needs_full_reset) {
      // Reset the entire per-thread table while inactive, then re-publish
      // active=true and the fresh epoch atomically under Registry::mutex_.
      entry_.active.store(false, std::memory_order_release);
      ResetAllTables();
      acknowledged_epoch_ = GetRegistry()->CompleteFullReset(&entry_);
      return;
    }
    if (!ids.empty()) {
      for (uint32_t id : ids) {
        v8_wasm_reset_generated_code(id);
      }
      V8WasmResetTypedCodeBatch(reinterpret_cast<uintptr_t>(ids.data()),
                                static_cast<uint32_t>(ids.size()),
                                InstallerAddress(), JsInstallerAddress(),
                                kPointerBits);
    }
    GetRegistry()->Acknowledge(&entry_, epoch);
    acknowledged_epoch_ = epoch;
  }

  ThreadEntry entry_;
  uint64_t acknowledged_epoch_ = 0;
  int active_depth_ = 0;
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
  const bool is_js_abi = desc.origin != nullptr && desc.origin->is_js_abi();
  InstallCode(reinterpret_cast<Address>(desc.buffer),
              static_cast<size_t>(desc.instruction_size()),
              base::Vector<const uint8_t>(desc.buffer + desc.reloc_offset,
                                          desc.reloc_size),
              Mobility::kFixed, is_js_abi);
}

void CodeDispatch::RegisterHeapCode(const CodeDesc& desc, Address start) {
  if (desc.origin == nullptr || !desc.origin->has_code_header()) return;
  InstallCode(start, static_cast<size_t>(desc.instruction_size()),
              base::Vector<const uint8_t>(desc.buffer + desc.reloc_offset,
                                          desc.reloc_size),
              Mobility::kMovable, desc.origin->is_js_abi());
}

void CodeDispatch::RegisterInstalledCode(
    Address start, size_t instruction_size,
    base::Vector<const uint8_t> relocation_info, Mobility mobility) {
  InstallCode(start, instruction_size, relocation_info, mobility,
              /*is_js_abi=*/false);
}

void CodeDispatch::MoveCode(Address from, Address to) {
  GetRegistry()->Move(from, to);
}

void CodeDispatch::Release(Address start, size_t size) {
  GetRegistry()->Release(start, size);
}

CodeDispatch::ExecutionScope::ExecutionScope() {
  CurrentThreadTable().EnterExecution();
}

CodeDispatch::ExecutionScope::~ExecutionScope() {
  if (registered_thread_table != nullptr) {
    registered_thread_table->LeaveExecution();
  }
}

void CodeDispatch::EnterThread() { CurrentThreadTable(); }

void CodeDispatch::AcknowledgeRetiredCodeIds() {
  if (registered_thread_table != nullptr &&
      registered_thread_table->IsActive()) {
    registered_thread_table->Acknowledge();
  }
}

CodeDispatch::ReclamationStats CodeDispatch::GetReclamationStatsForTesting() {
  return GetRegistry()->GetStats();
}

void CodeDispatch::SetMaxTombstonesForTesting(size_t max_tombstones) {
  GetRegistry()->SetMaxTombstones(max_tombstones);
}

Address CodeDispatch::Call(Address entry, size_t argc, const intptr_t* argv) {
  CHECK_LE(argc, static_cast<size_t>(wasm_builtin_abi::kCodeEntryParameter));
  ExecutionScope execution_scope;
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

uint32_t CodeDispatch::CodeIdAt(Address entry) {
  const uint32_t raw = LoadCodeId(entry);
  return raw == kUnregisteredCodeId ? raw : (raw & kCodeIdMask);
}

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
      v8::internal::JsInstallerAddress(), V8_WASM_UNIFORM_GP_PARAMETER_COUNT,
      V8_WASM_UNIFORM_FP_PARAMETER_COUNT, V8_WASM_JS_PARAMETER_COUNT,
      v8::internal::kPointerBits, v8::internal::kMaxCodeIds);
}
}  // namespace

extern "C" void v8_wasm_grow_generated_code_table(uint32_t id) {
  CHECK(v8::internal::registered_thread_table != nullptr &&
        v8::internal::registered_thread_table->IsActive());
  if (id == v8::internal::kUnregisteredCodeId ||
      id == (v8::internal::kUnregisteredCodeId ^ v8::internal::kJsCodeIdBit)) {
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
  CHECK(v8::internal::registered_thread_table != nullptr &&
        v8::internal::registered_thread_table->IsActive());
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
      const uint32_t masked = live_id & v8::internal::kCodeIdMask;
      if (masked > max_id) max_id = masked;
    }
    EnsureGeneratedCodeTableLength(max_id + 1);
    V8WasmInstallGeneratedCodeBatch(
        reinterpret_cast<uintptr_t>(live_ids.data()),
        reinterpret_cast<uintptr_t>(live_exports.data()),
        static_cast<uint32_t>(live_ids.size()),
        reinterpret_cast<uintptr_t>(slab->import_indices.data()),
        static_cast<uint32_t>(slab->import_indices.size()),
        reinterpret_cast<uintptr_t>(slab->module.data()), slab->module.size(),
        v8::internal::InstallerAddress(), v8::internal::JsInstallerAddress(),
        V8_WASM_UNIFORM_GP_PARAMETER_COUNT, V8_WASM_UNIFORM_FP_PARAMETER_COUNT,
        V8_WASM_JS_PARAMETER_COUNT, v8::internal::kPointerBits);
    return;
  }
  v8::internal::EnsureModuleBuilt(record, start);
  EnsureGeneratedCodeTableLength(id + 1);
  const uint32_t tagged_id =
      id | (record->is_js_abi ? v8::internal::kJsCodeIdBit : 0);
  const uint32_t export_index = 0;
  V8WasmInstallGeneratedCodeBatch(
      reinterpret_cast<uintptr_t>(&tagged_id),
      reinterpret_cast<uintptr_t>(&export_index), 1,
      reinterpret_cast<uintptr_t>(record->import_indices.data()),
      static_cast<uint32_t>(record->import_indices.size()),
      reinterpret_cast<uintptr_t>(record->module.data()), record->module.size(),
      v8::internal::InstallerAddress(), v8::internal::JsInstallerAddress(),
      V8_WASM_UNIFORM_GP_PARAMETER_COUNT, V8_WASM_UNIFORM_FP_PARAMETER_COUNT,
      V8_WASM_JS_PARAMETER_COUNT, v8::internal::kPointerBits);
}
