// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_ASSEMBLER_WASM_INL_H_
#define V8_CODEGEN_WASM_ASSEMBLER_WASM_INL_H_

#include "src/codegen/flush-instruction-cache.h"
#include "src/codegen/wasm/assembler-wasm.h"
#include "src/objects/objects-inl.h"

namespace v8 {
namespace internal {

bool CpuFeatures::SupportsOptimizer() { return true; }

void WritableRelocInfo::apply(intptr_t delta) { UNREACHABLE(); }

Address RelocInfo::target_address() { UNREACHABLE(); }

Address RelocInfo::target_address_address() { UNREACHABLE(); }

Address RelocInfo::constant_pool_entry_address() { UNREACHABLE(); }

int RelocInfo::target_address_size() { UNREACHABLE(); }

Tagged<HeapObject> RelocInfo::target_object() { UNREACHABLE(); }

DirectHandle<HeapObject> RelocInfo::target_object_handle(Assembler* origin) {
  UNREACHABLE();
}

JSDispatchHandle RelocInfo::js_dispatch_handle() { UNREACHABLE(); }

void WritableRelocInfo::set_target_object(Tagged<HeapObject> target,
                                          ICacheFlushMode icache_flush_mode) {
  UNREACHABLE();
}

Address RelocInfo::target_external_reference() { UNREACHABLE(); }

void WritableRelocInfo::set_target_external_reference(
    Address target, ICacheFlushMode icache_flush_mode) {
  UNREACHABLE();
}

WasmCodePointer RelocInfo::wasm_code_pointer_table_entry() const {
  UNREACHABLE();
}

void WritableRelocInfo::set_wasm_code_pointer_table_entry(
    WasmCodePointer target, ICacheFlushMode icache_flush_mode) {
  UNREACHABLE();
}

Address RelocInfo::target_internal_reference() { UNREACHABLE(); }

Address RelocInfo::target_internal_reference_address() { UNREACHABLE(); }

Builtin RelocInfo::target_builtin_at(Assembler* origin) { UNREACHABLE(); }

Address RelocInfo::target_off_heap_target() { UNREACHABLE(); }

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_ASSEMBLER_WASM_INL_H_
