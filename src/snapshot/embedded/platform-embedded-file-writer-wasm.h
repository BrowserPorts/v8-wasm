// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_SNAPSHOT_EMBEDDED_PLATFORM_EMBEDDED_FILE_WRITER_WASM_H_
#define V8_SNAPSHOT_EMBEDDED_PLATFORM_EMBEDDED_FILE_WRITER_WASM_H_

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "src/builtins/builtins.h"
#include "src/snapshot/embedded/embedded-file-writer-interface.h"

namespace v8 {
namespace internal {

class EmbeddedData;

class PlatformEmbeddedFileWriterWasm {
 public:
  PlatformEmbeddedFileWriterWasm(const char* embedded_variant,
                                 const EmbeddedData* blob,
                                 const std::vector<WasmRelocation> (
                                     &relocations)[Builtins::kBuiltinCount]);

  void Write(FILE* fp);

 private:
  struct Segment {
    std::string name;
    uint32_t alignment;
    uint32_t address;
    std::vector<uint8_t> bytes;
  };

  struct Relocation {
    uint8_t type;
    uint32_t offset;
    uint32_t index;
    int32_t addend;
  };

  void AddSegment(const char* name, uint32_t alignment,
                  std::vector<uint8_t> bytes);
  std::string SymbolName(const char* name) const;
  std::string BuiltinSymbolName(Builtin builtin) const;

  void EmitSection(uint8_t id, const std::vector<uint8_t>& payload);
  void EmitTypeSection();
  void EmitImportSection();
  void EmitFunctionSection();
  void EmitTagSection();
  void EmitGlobalSection();
  void EmitCodeSection();
  void EmitDataSection();
  void EmitLinkingSection();
  void EmitRelocationSection(const char* name, uint32_t section_index,
                             const std::vector<Relocation>& relocations);
  void EmitHostFrameBoundSection();

  const char* const embedded_variant_;
  const EmbeddedData* const blob_;
  const std::vector<WasmRelocation> (&relocations_)[Builtins::kBuiltinCount];
  const uint32_t function_import_count_;
  const bool uses_generated_code_table_;
  const bool uses_js_code_table_;
  const bool uses_heap_base_;
  uint32_t call_entry_symbol_ = 0;
  uint32_t generated_code_table_symbol_ = 0;
  uint32_t js_code_table_symbol_ = 0;
  uint32_t heap_base_symbol_ = 0;
  uint32_t total_symbol_count_ = 0;

  std::vector<Segment> segments_;
  std::vector<uint8_t> module_;
  uint32_t section_count_ = 0;
  std::vector<Relocation> code_relocations_;
  std::vector<Relocation> data_relocations_;
};

}  // namespace internal
}  // namespace v8

#endif  // V8_SNAPSHOT_EMBEDDED_PLATFORM_EMBEDDED_FILE_WRITER_WASM_H_
