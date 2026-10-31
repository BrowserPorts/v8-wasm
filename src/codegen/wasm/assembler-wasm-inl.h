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

Address RelocInfo::target_address() {
  DCHECK(IsWasmCall(rmode_) || IsWasmStubCall(rmode_));
  return Assembler::target_address_at(pc_, constant_pool_);
}

Address RelocInfo::target_address_address() { UNREACHABLE(); }

Address RelocInfo::constant_pool_entry_address() { UNREACHABLE(); }

int RelocInfo::target_address_size() { UNREACHABLE(); }

Tagged<HeapObject> RelocInfo::target_object() {
  DCHECK(IsFullEmbeddedObject(rmode_));
  return Cast<HeapObject>(
      Tagged<Object>(base::ReadUnalignedValue<Address>(pc_)));
}

Handle<HeapObject> Assembler::target_object_handle_at(Address pc) {
  return GetEmbeddedObject(base::ReadUnalignedValue<EmbeddedObjectIndex>(pc));
}

DirectHandle<HeapObject> RelocInfo::target_object_handle(Assembler* origin) {
  DCHECK(IsFullEmbeddedObject(rmode_));
  return origin->target_object_handle_at(pc_);
}

JSDispatchHandle RelocInfo::js_dispatch_handle() {
  DCHECK(rmode_ == JS_DISPATCH_HANDLE);
  return JSDispatchHandle(Assembler::uint32_constant_at(pc_, constant_pool_));
}

void WritableRelocInfo::set_target_object(Tagged<HeapObject> target,
                                          ICacheFlushMode icache_flush_mode) {
  DCHECK(IsFullEmbeddedObject(rmode_));
  jit_allocation_.WriteUnalignedValue(pc_, target.ptr());
}

Address RelocInfo::target_external_reference() {
  DCHECK(rmode_ == RelocInfo::EXTERNAL_REFERENCE);
  return Assembler::target_address_at(pc_, constant_pool_);
}

void WritableRelocInfo::set_target_external_reference(
    Address target, ICacheFlushMode icache_flush_mode) {
  DCHECK(rmode_ == RelocInfo::EXTERNAL_REFERENCE);
  Assembler::set_target_address_at(pc_, constant_pool_, target,
                                   &jit_allocation_, icache_flush_mode);
}

Address RelocInfo::wasm_code_pointer() const {
  DCHECK(rmode_ == RelocInfo::WASM_CODE_POINTER);
  return Assembler::target_address_at(pc_, constant_pool_);
}

void WritableRelocInfo::set_wasm_code_pointer(Address target) {
  DCHECK(rmode_ == RelocInfo::WASM_CODE_POINTER);
  Assembler::set_target_address_at(pc_, constant_pool_, target,
                                   &jit_allocation_, SKIP_ICACHE_FLUSH);
}

WasmCodePointer RelocInfo::wasm_code_pointer_table_entry() const {
  DCHECK(rmode_ == RelocInfo::WASM_CODE_POINTER_TABLE_ENTRY);
  return WasmCodePointer{Assembler::uint32_constant_at(pc_, constant_pool_)};
}

void WritableRelocInfo::set_wasm_code_pointer_table_entry(
    WasmCodePointer target, ICacheFlushMode icache_flush_mode) {
  DCHECK(rmode_ == RelocInfo::WASM_CODE_POINTER_TABLE_ENTRY);
  Assembler::set_uint32_constant_at(pc_, constant_pool_, target.value(),
                                    &jit_allocation_, icache_flush_mode);
}

Address RelocInfo::target_internal_reference() { UNREACHABLE(); }

Address RelocInfo::target_internal_reference_address() { UNREACHABLE(); }

Builtin RelocInfo::target_builtin_at(Assembler* origin) { UNREACHABLE(); }

Address RelocInfo::target_off_heap_target() { UNREACHABLE(); }

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_ASSEMBLER_WASM_INL_H_
