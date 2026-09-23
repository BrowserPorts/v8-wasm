// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_
#define V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_

#include <cstdint>
#include <vector>

#include "src/codegen/register-arch.h"
#include "src/wasm/leb-helper.h"

namespace v8 {
namespace internal {

struct WasmRelocation {
  enum class Kind : uint8_t {
    kFunctionIndex,
    kFunctionPointer,
    kTypeIndex,
    kTableNumber,
    kGlobalIndex,
    kTagIndex,
    kCodeAddress,
  };

  Kind kind;
  uint32_t offset;
  uint32_t value;
};

namespace wasm_builtin_abi {

inline constexpr uint32_t kFunctionTableIndex = 0;
inline constexpr uint32_t kFunctionTableBase = 1024;
inline constexpr uint32_t kExceptionTagIndex = 0;

inline constexpr uint32_t kPairReturnGlobalIndex = 0;
inline constexpr uint32_t kPublishedCallerPcGlobalIndex = 1;
inline constexpr uint32_t kStackPointerGlobalIndex = 2;
inline constexpr uint32_t kFPReturn0GlobalIndex = 3;
inline constexpr uint32_t kFPReturn1GlobalIndex = 4;
inline constexpr uint32_t kHostStackUsedGlobalIndex = 5;

inline constexpr uint32_t kHostStackSize = 944 * 1024;
inline constexpr uint32_t kHostStackGap = 128 * 1024;
inline constexpr uint32_t kHostStackLimit = kHostStackSize - kHostStackGap;
inline constexpr uint32_t kHostFrameSize = 768;
inline constexpr uint32_t kHostEntrySize = 2048;

inline constexpr uint32_t kMaxCCallArity = 8;

inline constexpr uint32_t kBuiltinTypeIndex = 0;
inline constexpr uint32_t kRuntimeCallTypeIndex = 1;
inline constexpr uint32_t kExceptionTagTypeIndex = 2;
inline constexpr uint32_t kFirstI32CallTypeIndex = 3;
inline constexpr uint32_t kFirstI32VoidCallTypeIndex =
    kFirstI32CallTypeIndex + kMaxCCallArity + 1;
inline constexpr uint32_t kFirstF64CallTypeIndex =
    kFirstI32VoidCallTypeIndex + kMaxCCallArity + 1;
inline constexpr uint32_t kRuntimePairCallTypeIndex =
    kFirstF64CallTypeIndex + kMaxCCallArity + 1;
inline constexpr uint32_t kWideI32CallTypeIndex = kRuntimePairCallTypeIndex + 1;
inline constexpr uint32_t kTypeCount = kWideI32CallTypeIndex + 1;

constexpr uint32_t I32CallTypeIndex(uint32_t arity) {
  return kFirstI32CallTypeIndex + arity;
}
constexpr uint32_t I32VoidCallTypeIndex(uint32_t arity) {
  return kFirstI32VoidCallTypeIndex + arity;
}
constexpr uint32_t F64CallTypeIndex(uint32_t arity) {
  return kFirstF64CallTypeIndex + arity;
}

inline void EmitTypeSection(std::vector<uint8_t>* bytes) {
  static constexpr uint8_t kFunctionTypeForm = 0x60;
  static constexpr uint8_t kI32 = 0x7f;
  static constexpr uint8_t kI64 = 0x7e;
  static constexpr uint8_t kF64 = 0x7c;

  auto emit_u32v = [bytes](uint32_t value) {
    size_t offset = bytes->size();
    bytes->resize(offset + wasm::LEBHelper::sizeof_u32v(value));
    uint8_t* cursor = bytes->data() + offset;
    wasm::LEBHelper::write_u32v(&cursor, value);
  };
  auto emit_type = [bytes, &emit_u32v](const std::vector<uint8_t>& params,
                                       const std::vector<uint8_t>& results) {
    bytes->push_back(kFunctionTypeForm);
    emit_u32v(static_cast<uint32_t>(params.size()));
    bytes->insert(bytes->end(), params.begin(), params.end());
    emit_u32v(static_cast<uint32_t>(results.size()));
    bytes->insert(bytes->end(), results.begin(), results.end());
  };

  std::vector<uint8_t> uniform(kNumRegs, kI32);
  uniform.insert(uniform.end(), kNumRegs, kF64);

  emit_u32v(kTypeCount);
  emit_type(uniform, {kI32});
  emit_type({kI32, kI32, kI32}, {kI32});
  emit_type({}, {});
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(std::vector<uint8_t>(arity, kI32), {kI32});
  }
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(std::vector<uint8_t>(arity, kI32), {});
  }
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(std::vector<uint8_t>(arity, kF64), {kF64});
  }
  emit_type({kI32, kI32, kI32}, {kI64});
  emit_type(std::vector<uint8_t>(kMaxCCallArity + 1, kI32), {kI32});
}

}  // namespace wasm_builtin_abi
}  // namespace internal
}  // namespace v8

extern "C" uint32_t v8_wasm_get_host_stack_used();

#endif  // V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_
