// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_CODE_DISPATCH_WASM_H_
#define V8_CODEGEN_WASM_CODE_DISPATCH_WASM_H_

#include <cstddef>
#include <cstdint>

#include "src/base/vector.h"
#include "src/common/globals.h"

namespace v8 {
namespace internal {

class CodeDesc;

class V8_EXPORT_PRIVATE CodeDispatch : public AllStatic {
 public:
  enum class Mobility : uint8_t { kFixed, kMovable };

  class V8_EXPORT_PRIVATE BatchScope {
   public:
    BatchScope();
    ~BatchScope();

    BatchScope(const BatchScope&) = delete;
    BatchScope& operator=(const BatchScope&) = delete;
  };

  struct CodeLayout {
    Address start;
    uint32_t id;
    Address body_start;
    Address body_end;
    Address instruction_end;
  };

  static void RegisterInPlaceCode(const CodeDesc& desc);
  static void RegisterHeapCode(const CodeDesc& desc, Address start);
  static void RegisterInstalledCode(Address start, size_t instruction_size,
                                    base::Vector<const uint8_t> relocation_info,
                                    Mobility mobility);
  static void MoveCode(Address from, Address to);
  static void Release(Address start, size_t size);

  class V8_EXPORT_PRIVATE ExecutionScope {
   public:
    ExecutionScope();
    ~ExecutionScope();
    ExecutionScope(const ExecutionScope&) = delete;
    ExecutionScope& operator=(const ExecutionScope&) = delete;
  };

  struct ReclamationStats {
    size_t retired_count = 0;
    size_t tombstone_count = 0;
    size_t free_id_count = 0;
    uint64_t epoch = 0;
    uint64_t tombstone_floor_epoch = 0;
    uint64_t full_reset_count = 0;
  };

  static void EnterThread();
  static void AcknowledgeRetiredCodeIds();
  static ReclamationStats GetReclamationStatsForTesting();
  static void SetMaxTombstonesForTesting(size_t max_tombstones);
  static Address Call(Address entry, size_t argc, const intptr_t* argv);
  static Address CallEntryAddress();
  static Address HeapBase();
  static void CheckCallEntryTargetRange();

  static uint32_t CodeIdAt(Address entry);
  static bool FindCode(Address pc, CodeLayout* layout);
  static Address CodeStartForPc(Address pc);
  static uint32_t ResumeSegmentForPc(Address pc);
  static Address LazyCompileStub();
  static bool IsLazyCompileSlot(Address target);
};

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_CODE_DISPATCH_WASM_H_
