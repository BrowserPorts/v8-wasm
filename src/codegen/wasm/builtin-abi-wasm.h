// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_
#define V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_

#define V8_WASM_UNIFORM_GP_PARAMETER_COUNT 14
#define V8_WASM_UNIFORM_FP_PARAMETER_COUNT 0
#define V8_WASM_UNIFORM_PARAMETER_COUNT 14
#define V8_WASM_BYTECODE_HANDLER_PARAMETER_COUNT 7
#define V8_WASM_FP1_BUILTIN_FP_PARAMETER_COUNT 1
#define V8_WASM_FP1_BUILTIN_PARAMETER_COUNT \
  (V8_WASM_UNIFORM_GP_PARAMETER_COUNT + V8_WASM_FP1_BUILTIN_FP_PARAMETER_COUNT)
#define V8_WASM_PURE_FP1_BUILTIN_PARAMETER_COUNT 3
#define V8_WASM_WRITE_BARRIER_PARAMETER_COUNT 4
#define V8_WASM_JS_ABI_ENABLED 1
#define V8_WASM_JS_PARAMETER_COUNT 8
#define V8_WASM_JS_CODE_ENTRY_PARAMETER 7
#define V8_WASM_JS_INSTALLER_ID_LOCAL 8
#define V8_WASM_JS_CODE_ID_BIT 0x40000000
#define V8_WASM_JS_CODE_ID_MASK 0x3fffffff
#define V8_WASM_STACK_POINTER_PARAMETER 12
#define V8_WASM_CALL_ENTRY_TARGET_PARAMETER 14
#define V8_WASM_CALL_ENTRY_ID_LOCAL 15
#define V8_WASM_INSTALLER_ID_LOCAL 14
#define V8_WASM_REDISPATCH_CODE_ID 1

#define V8_WASM_UNIFORM_PARAMETERS(FIRST_GP, GP, SP, FP) \
  FIRST_GP(0)                                            \
  GP(1)                                                  \
  GP(2)                                                  \
  GP(3)                                                  \
  GP(4)                                                  \
  GP(5)                                                  \
  GP(6)                                                  \
  GP(7)                                                  \
  GP(8)                                                  \
  GP(9)                                                  \
  GP(10)                                                 \
  GP(11)                                                 \
  SP(12)                                                 \
  GP(13)

#if !defined(__ASSEMBLER__)

#include <array>
#include <cstdint>
#include <iterator>
#include <vector>

#include "src/base/vector.h"
#include "src/codegen/register-arch.h"
#include "src/common/globals.h"
#include "src/wasm/leb-helper.h"

namespace v8 {
namespace internal {

enum class WasmValType : uint8_t {
  kI32 = 0x7f,
  kI64 = 0x7e,
  kF64 = 0x7c,
  kV128 = 0x7b,
  kExnRef = 0x69,
  kVoid = 0x40,
};

struct WasmRelocation {
  enum class Kind : uint8_t {
    kFunctionIndex,
    kFunctionPointer,
    kTypeIndex,
    kTableNumber,
    kGlobalIndex,
    kTagIndex,
    kCodeAddress,
    kCallEntryFunctionIndex,
    kSelfFunctionIndex,
    kCodeOffset,
    kBranchHintFalse,
    kBranchHintTrue,
    kSegmentStart,
    kHeapBase,
  };
  static constexpr uint8_t kKindCount =
      static_cast<uint8_t>(Kind::kHeapBase) + 1;

  Kind kind;
  uint32_t offset;
  uint32_t value;
};

namespace wasm_builtin_abi {

inline constexpr uint32_t kFunctionTableIndex = 0;
inline constexpr uint32_t kGeneratedCodeTableIndex = 1;
inline constexpr uint32_t kJsCodeTableIndex = 2;
inline constexpr uint32_t kFunctionTableBase = 1024;
inline constexpr uint32_t kExceptionTagIndex = 0;

inline constexpr uint32_t kPairReturnGlobalIndex = 0;
inline constexpr uint32_t kPublishedCallerPcGlobalIndex = 1;
inline constexpr uint32_t kStackPointerGlobalIndex = 2;
inline constexpr uint32_t kFPReturn0GlobalIndex = 3;
inline constexpr uint32_t kFPReturn1GlobalIndex = 4;
inline constexpr uint32_t kHostStackUsedGlobalIndex = 5;
inline constexpr uint32_t kResumeSegmentGlobalIndex = 6;

inline constexpr uint32_t kHostStackSize = 944 * 1024;
inline constexpr uint32_t kHostStackGap = 128 * 1024;
inline constexpr uint32_t kHostStackLimit = kHostStackSize - kHostStackGap;
inline constexpr uint32_t kHostEntrySize = 2048;
inline constexpr uint32_t kHostLocalSlotSize = 9;
inline constexpr uint32_t kHostSimd128LocalSlotSize = 18;
inline constexpr uint32_t kHostOperandSlotSize = 8;
inline constexpr uint32_t kHostSimd128OperandSlotSize = 16;
inline constexpr uint32_t kHostFrameFixedSize = 244;
inline constexpr uint32_t kHostBuiltinFrameSize = 1536;

#ifdef V8_JITLESS
inline constexpr uint32_t kMaxCCallArity = 8;
#else
inline constexpr uint32_t kMaxCCallArity = 12;
#endif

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
inline constexpr uint32_t kCallEntryTypeIndex = kWideI32CallTypeIndex + 1;
inline constexpr uint32_t kBytecodeHandlerTypeIndex = kCallEntryTypeIndex + 1;
inline constexpr uint32_t kFp1BuiltinTypeIndex = kBytecodeHandlerTypeIndex + 1;
inline constexpr uint32_t kPureFp1BuiltinTypeIndex = kFp1BuiltinTypeIndex + 1;
inline constexpr uint32_t kWriteBarrierTypeIndex = kPureFp1BuiltinTypeIndex + 1;
inline constexpr uint32_t kJsFunctionTypeIndex = kWriteBarrierTypeIndex + 1;
inline constexpr uint32_t kTypeCount = kJsFunctionTypeIndex + 1;

// Encoded in AddressingModeField for indirect builtin calls with an FP input.
enum class FpBuiltinAbi : uint8_t {
  kNone = 0,
  kPureD0 = 1,
  kGeneralD0 = 2,
  kGeneralD1 = 3,
};

inline constexpr uint32_t kCodeIdOffset = 0;
inline constexpr uint32_t kCodeBodySizeOffset = kCodeIdOffset + kUInt32Size;
inline constexpr uint32_t kCodeHeaderSize = kCodeBodySizeOffset + kUInt32Size;
inline constexpr uint32_t kInvalidCodeId = 0;
inline constexpr uint32_t kRedispatchCodeId = V8_WASM_REDISPATCH_CODE_ID;
inline constexpr uint32_t kFirstAssignedCodeId = kRedispatchCodeId + 1;
inline constexpr uint32_t kUnregisteredCodeId = 0xffffffff;
inline constexpr uint32_t kJsCodeIdBit = V8_WASM_JS_CODE_ID_BIT;
inline constexpr uint32_t kCodeIdMask = V8_WASM_JS_CODE_ID_MASK;

constexpr uint32_t I32CallTypeIndex(uint32_t arity) {
  return kFirstI32CallTypeIndex + arity;
}
constexpr uint32_t I32VoidCallTypeIndex(uint32_t arity) {
  return kFirstI32VoidCallTypeIndex + arity;
}
constexpr uint32_t F64CallTypeIndex(uint32_t arity) {
  return kFirstF64CallTypeIndex + arity;
}

static_assert(V8_WASM_UNIFORM_PARAMETER_COUNT ==
              V8_WASM_UNIFORM_GP_PARAMETER_COUNT +
                  V8_WASM_UNIFORM_FP_PARAMETER_COUNT);
static_assert(V8_WASM_UNIFORM_GP_PARAMETER_COUNT <= kNumRegs);
static_assert(V8_WASM_UNIFORM_FP_PARAMETER_COUNT <= kNumDoubleRegs);
static_assert(V8_WASM_STACK_POINTER_PARAMETER == kStackPointerRegister.code());
static_assert(V8_WASM_UNIFORM_GP_PARAMETER_COUNT > kRootRegister.code());
static_assert(V8_WASM_CALL_ENTRY_TARGET_PARAMETER ==
              V8_WASM_UNIFORM_PARAMETER_COUNT);
static_assert(V8_WASM_CALL_ENTRY_ID_LOCAL ==
              V8_WASM_CALL_ENTRY_TARGET_PARAMETER + 1);
static_assert(V8_WASM_INSTALLER_ID_LOCAL == V8_WASM_UNIFORM_PARAMETER_COUNT);

inline constexpr std::array<Register, V8_WASM_BYTECODE_HANDLER_PARAMETER_COUNT>
    kBytecodeHandlerParamRegs = {
        kInterpreterAccumulatorRegister,     // w0  -> param 0
        kContextRegister,                    // w4  -> param 1
        kInterpreterBytecodeOffsetRegister,  // w7  -> param 2
        kInterpreterBytecodeArrayRegister,   // w8  -> param 3
        kInterpreterDispatchTableRegister,   // w9  -> param 4
        kFramePointerRegister,               // w11 -> param 5
        kRootRegister,                       // w13 -> param 6
};

inline constexpr std::array<Register, V8_WASM_WRITE_BARRIER_PARAMETER_COUNT>
    kWriteBarrierParamRegs = {
        w3,                     // param 0: WriteBarrierDescriptor::ObjectRegister
        w1,                     // param 1: WriteBarrierDescriptor::SlotAddressRegister
        kFramePointerRegister,  // param 2: fp (w11)
        kRootRegister,          // param 3: root (w13)
};

inline constexpr std::array<Register, V8_WASM_JS_PARAMETER_COUNT - 1>
    kJsFunctionParamRegs = {
        kJavaScriptCallArgCountRegister,   // w0  -> param 0
        kJavaScriptCallTargetRegister,     // w3  -> param 1
        kContextRegister,                  // w4  -> param 2
        kJavaScriptCallNewTargetRegister,  // w9  -> param 3
        kJavaScriptCallExtraArg1Register,  // w10 -> param 4
        kFramePointerRegister,             // w11 -> param 5
        kRootRegister,                     // w13 -> param 6
};
// param 7 is code_entry (kJsCodeEntryParameter).

static_assert([]() {
  for (Register r : kBytecodeHandlerParamRegs) {
    if (r.code() >= V8_WASM_UNIFORM_GP_PARAMETER_COUNT) return false;
  }
  for (size_t i = 0; i < kWriteBarrierParamRegs.size(); ++i) {
    if (kWriteBarrierParamRegs[i].code() >= V8_WASM_UNIFORM_GP_PARAMETER_COUNT)
      return false;
    for (size_t j = i + 1; j < kWriteBarrierParamRegs.size(); ++j) {
      if (kWriteBarrierParamRegs[i] == kWriteBarrierParamRegs[j]) return false;
    }
  }
  for (Register r : kCArgRegs) {
    if (r.code() >= V8_WASM_UNIFORM_GP_PARAMETER_COUNT) return false;
  }
  return true;
}());

// Shared stack red-zone layout between SpillNonParamRegistersForDeopt()
// (caller), AssembleDeoptimizationEntryCall() (Simd128), and
// Generate_DeoptimizationEntry() (callee).
inline constexpr int kDeoptSavedGpSize = kNumRegs * kSystemPointerSize;
inline constexpr int kDeoptSavedSize =
    kDeoptSavedGpSize + kNumDoubleRegs * kDoubleSize;
inline constexpr int kDeoptSimd128SaveBase =
    kDeoptSavedSize + kNumDoubleRegs * kSimd128Size;

inline constexpr uint32_t kCodeEntryParameter = V8_WASM_STACK_POINTER_PARAMETER;
inline constexpr uint32_t kJsCodeEntryParameter =
    V8_WASM_JS_CODE_ENTRY_PARAMETER;

inline constexpr WasmValType kPointerType =
    kSystemPointerSize == kInt64Size ? WasmValType::kI64 : WasmValType::kI32;
inline constexpr WasmValType kGeneralRegisterType = kPointerType;
inline constexpr WasmValType kFunctionTableIndexType = kPointerType;
inline constexpr WasmValType kGeneratedCodeTableIndexType = WasmValType::kI32;

struct AbiGlobal {
  WasmValType type;
  const char* embedded_name;
  const char* imported_name;
};

inline constexpr AbiGlobal kAbiGlobals[] = {
    {kPointerType, "embedded_pair_return_", nullptr},
    {kPointerType, "embedded_published_caller_pc_", nullptr},
    {kPointerType, nullptr, "__stack_pointer"},
    {WasmValType::kF64, "embedded_fp_return0_", nullptr},
    {WasmValType::kF64, "embedded_fp_return1_", nullptr},
    {WasmValType::kI32, nullptr, "v8_wasm_host_stack_used"},
    {WasmValType::kI32, nullptr, "v8_wasm_resume_segment"},
};
inline constexpr uint32_t kAbiGlobalCount = std::size(kAbiGlobals);
inline constexpr char kExceptionTagEmbeddedName[] = "embedded_exception_tag_";

static_assert(kAbiGlobals[kStackPointerGlobalIndex].imported_name != nullptr);
static_assert(kAbiGlobals[kHostStackUsedGlobalIndex].imported_name != nullptr);
static_assert(kAbiGlobals[kResumeSegmentGlobalIndex].imported_name != nullptr);
static_assert(kAbiGlobals[kPairReturnGlobalIndex].type == kPointerType);
static_assert(kAbiGlobals[kPublishedCallerPcGlobalIndex].type == kPointerType);
static_assert(kAbiGlobals[kFPReturn0GlobalIndex].type == WasmValType::kF64);
static_assert(kAbiGlobals[kFPReturn1GlobalIndex].type == WasmValType::kF64);

template <typename EmitType>
inline void ForEachType(EmitType emit_type) {
  static constexpr uint8_t kI32 = static_cast<uint8_t>(WasmValType::kI32);
  static constexpr uint8_t kI64 = static_cast<uint8_t>(WasmValType::kI64);
  static constexpr uint8_t kF64 = static_cast<uint8_t>(WasmValType::kF64);
  static constexpr uint8_t kPointer = static_cast<uint8_t>(kPointerType);
  static constexpr uint8_t kGeneral =
      static_cast<uint8_t>(kGeneralRegisterType);

#define V8_WASM_GENERAL_TYPE(index) kGeneral,
#define V8_WASM_FLOAT_TYPE(index) kF64,
  static constexpr uint8_t kUniformParameters[] = {
      V8_WASM_UNIFORM_PARAMETERS(V8_WASM_GENERAL_TYPE, V8_WASM_GENERAL_TYPE,
                                 V8_WASM_GENERAL_TYPE, V8_WASM_FLOAT_TYPE)};
#undef V8_WASM_GENERAL_TYPE
#undef V8_WASM_FLOAT_TYPE
  static_assert(std::size(kUniformParameters) ==
                V8_WASM_UNIFORM_PARAMETER_COUNT);
  static constexpr uint8_t kUniformResults[] = {kGeneral};
#define V8_WASM_GENERAL_TYPE(index) kGeneral,
#define V8_WASM_FLOAT_TYPE(index) kF64,
  static constexpr uint8_t kCallEntryParameters[] = {V8_WASM_UNIFORM_PARAMETERS(
      V8_WASM_GENERAL_TYPE, V8_WASM_GENERAL_TYPE, V8_WASM_GENERAL_TYPE,
      V8_WASM_FLOAT_TYPE) kPointer};
#undef V8_WASM_GENERAL_TYPE
#undef V8_WASM_FLOAT_TYPE
  static constexpr uint8_t kRuntimeCallParameters[] = {kI32, kPointer,
                                                       kPointer};
  static constexpr uint8_t kRuntimeCallResults[] = {kPointer};
  static constexpr uint8_t kRuntimePairCallResults[] = {kI64};
  static constexpr uint8_t kI32Results[] = {kI32};
  static constexpr uint8_t kF64Results[] = {kF64};
  static constexpr std::array<uint8_t, kMaxCCallArity + 1> kI32Parameters = [] {
    std::array<uint8_t, kMaxCCallArity + 1> parameters{};
    parameters.fill(kI32);
    return parameters;
  }();
  static constexpr std::array<uint8_t, kMaxCCallArity> kF64Parameters = [] {
    std::array<uint8_t, kMaxCCallArity> parameters{};
    parameters.fill(kF64);
    return parameters;
  }();

  const base::Vector<const uint8_t> i32_parameters =
      base::VectorOf(kI32Parameters);
  const base::Vector<const uint8_t> f64_parameters =
      base::VectorOf(kF64Parameters);

  emit_type(base::VectorOf(kUniformParameters),
            base::VectorOf(kUniformResults));
  emit_type(base::VectorOf(kRuntimeCallParameters),
            base::VectorOf(kRuntimeCallResults));
  emit_type({}, {});
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(i32_parameters.SubVector(0, arity), base::VectorOf(kI32Results));
  }
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(i32_parameters.SubVector(0, arity), {});
  }
  for (uint32_t arity = 0; arity <= kMaxCCallArity; ++arity) {
    emit_type(f64_parameters.SubVector(0, arity), base::VectorOf(kF64Results));
  }
  emit_type(base::VectorOf(kRuntimeCallParameters),
            base::VectorOf(kRuntimePairCallResults));
  emit_type(i32_parameters, base::VectorOf(kI32Results));
  static constexpr std::array<uint8_t, V8_WASM_BYTECODE_HANDLER_PARAMETER_COUNT>
      kBytecodeHandlerParameters = [] {
        std::array<uint8_t, V8_WASM_BYTECODE_HANDLER_PARAMETER_COUNT> params{};
        params.fill(kGeneral);
        return params;
      }();
  static constexpr std::array<uint8_t, V8_WASM_FP1_BUILTIN_PARAMETER_COUNT>
      kFp1BuiltinParameters = [] {
        std::array<uint8_t, V8_WASM_FP1_BUILTIN_PARAMETER_COUNT> params{};
        for (size_t i = 0; i < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++i) {
          params[i] = kGeneral;
        }
        params[V8_WASM_UNIFORM_GP_PARAMETER_COUNT] = kF64;
        return params;
      }();
  static constexpr std::array<uint8_t, V8_WASM_PURE_FP1_BUILTIN_PARAMETER_COUNT>
      kPureFp1BuiltinParameters = {kGeneral, kGeneral, kF64};
  static constexpr std::array<uint8_t, V8_WASM_WRITE_BARRIER_PARAMETER_COUNT>
      kWriteBarrierParameters = [] {
        std::array<uint8_t, V8_WASM_WRITE_BARRIER_PARAMETER_COUNT> params{};
        params.fill(kGeneral);
        return params;
      }();
  static constexpr std::array<uint8_t, V8_WASM_JS_PARAMETER_COUNT>
      kJsFunctionParameters = [] {
        std::array<uint8_t, V8_WASM_JS_PARAMETER_COUNT> params{};
        params.fill(kGeneral);
        return params;
      }();

  emit_type(base::VectorOf(kCallEntryParameters),
            base::VectorOf(kUniformResults));
  emit_type(base::VectorOf(kBytecodeHandlerParameters),
            base::VectorOf(kUniformResults));
  emit_type(base::VectorOf(kFp1BuiltinParameters),
            base::VectorOf(kUniformResults));
  emit_type(base::VectorOf(kPureFp1BuiltinParameters),
            base::VectorOf(kUniformResults));
  emit_type(base::VectorOf(kWriteBarrierParameters), {});
  emit_type(base::VectorOf(kJsFunctionParameters),
            base::VectorOf(kUniformResults));
}

inline void EmitTypeSection(std::vector<uint8_t>* bytes) {
  static constexpr uint8_t kFunctionTypeForm = 0x60;

  auto emit_u32v = [bytes](uint32_t value) {
    size_t offset = bytes->size();
    bytes->resize(offset + wasm::LEBHelper::sizeof_u32v(value));
    uint8_t* cursor = bytes->data() + offset;
    wasm::LEBHelper::write_u32v(&cursor, value);
  };
  auto emit_type = [bytes, &emit_u32v](base::Vector<const uint8_t> params,
                                       base::Vector<const uint8_t> results) {
    bytes->push_back(kFunctionTypeForm);
    emit_u32v(static_cast<uint32_t>(params.size()));
    bytes->insert(bytes->end(), params.begin(), params.end());
    emit_u32v(static_cast<uint32_t>(results.size()));
    bytes->insert(bytes->end(), results.begin(), results.end());
  };

  emit_u32v(kTypeCount);
  ForEachType(emit_type);
}

}  // namespace wasm_builtin_abi
}  // namespace internal
}  // namespace v8

extern "C" uint32_t v8_wasm_get_host_stack_used();

#endif

#endif  // V8_CODEGEN_WASM_BUILTIN_ABI_WASM_H_
