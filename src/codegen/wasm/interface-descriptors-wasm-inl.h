// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_INTERFACE_DESCRIPTORS_WASM_INL_H_
#define V8_CODEGEN_WASM_INTERFACE_DESCRIPTORS_WASM_INL_H_

#if V8_TARGET_ARCH_WASM

#include "src/base/template-utils.h"
#include "src/codegen/interface-descriptors.h"
#include "src/execution/frames.h"

namespace v8 {
namespace internal {

constexpr auto CallInterfaceDescriptor::DefaultRegisterArray() {
  auto registers = RegisterArray(w0, w1, w2, w3, w5);
  static_assert(registers.size() == kMaxBuiltinRegisterParams);
  return registers;
}

constexpr auto CallInterfaceDescriptor::DefaultDoubleRegisterArray() {
  auto registers = DoubleRegisterArray(d0, d1, d2, d3, d4, d5, d6);
  return registers;
}

constexpr auto CallInterfaceDescriptor::DefaultReturnRegisterArray() {
  auto registers =
      RegisterArray(kReturnRegister0, kReturnRegister1, kReturnRegister2);
  return registers;
}

constexpr auto CallInterfaceDescriptor::DefaultReturnDoubleRegisterArray() {
  auto registers = DoubleRegisterArray(kFPReturnRegister0, no_dreg, no_dreg);
  return registers;
}

#if DEBUG
template <typename DerivedDescriptor>
void StaticCallInterfaceDescriptor<DerivedDescriptor>::
    VerifyArgumentRegisterCount(CallInterfaceDescriptorData* data, int argc) {
  RegList allocatable_regs = data->allocatable_registers();
  if (argc >= 1) DCHECK(allocatable_regs.has(w0));
  if (argc >= 2) DCHECK(allocatable_regs.has(w1));
  if (argc >= 3) DCHECK(allocatable_regs.has(w2));
  if (argc >= 4) DCHECK(allocatable_regs.has(w3));
  if (argc >= 5) DCHECK(allocatable_regs.has(w5));
  if (argc >= 6) DCHECK(allocatable_regs.has(w6));
  if (argc >= 7) DCHECK(allocatable_regs.has(w7));
  if (argc >= 8) DCHECK(allocatable_regs.has(w8));
}
#endif

constexpr auto WriteBarrierDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, w1, w5, w2, w0, w7,
                       kContextRegister, w8);
}

constexpr Register LoadDescriptor::ReceiverRegister() { return w1; }
constexpr Register LoadDescriptor::NameRegister() { return w2; }
constexpr Register LoadDescriptor::SlotRegister() { return w0; }

constexpr Register LoadWithVectorDescriptor::VectorRegister() { return w3; }

constexpr Register KeyedLoadBaselineDescriptor::ReceiverRegister() {
  return w1;
}
constexpr Register KeyedLoadBaselineDescriptor::NameRegister() {
  return kInterpreterAccumulatorRegister;
}
constexpr Register KeyedLoadBaselineDescriptor::SlotRegister() { return w2; }

constexpr Register KeyedLoadWithVectorDescriptor::VectorRegister() {
  return w3;
}

constexpr Register EnumeratedKeyedLoadBaselineDescriptor::EnumIndexRegister() {
  return w8;
}

constexpr Register EnumeratedKeyedLoadBaselineDescriptor::CacheTypeRegister() {
  return w5;
}

constexpr Register EnumeratedKeyedLoadBaselineDescriptor::SlotRegister() {
  return w2;
}

constexpr Register KeyedHasICBaselineDescriptor::ReceiverRegister() {
  return kInterpreterAccumulatorRegister;
}
constexpr Register KeyedHasICBaselineDescriptor::NameRegister() { return w1; }
constexpr Register KeyedHasICBaselineDescriptor::SlotRegister() { return w2; }

constexpr Register KeyedHasICWithVectorDescriptor::VectorRegister() {
  return w3;
}

constexpr Register
LoadWithReceiverAndVectorDescriptor::LookupStartObjectRegister() {
  return w5;
}

constexpr Register StoreDescriptor::ReceiverRegister() { return w1; }
constexpr Register StoreDescriptor::NameRegister() { return w2; }
constexpr Register StoreDescriptor::ValueRegister() { return w0; }
constexpr Register StoreDescriptor::SlotRegister() { return w7; }

constexpr Register StoreWithVectorDescriptor::VectorRegister() { return w3; }

constexpr Register DefineKeyedOwnDescriptor::FlagsRegister() { return w5; }

constexpr Register StoreTransitionDescriptor::MapRegister() { return w5; }

constexpr Register CallApiGetterDescriptor::NameRegister() {
  return kCArgRegs[0];
}
constexpr Register CallApiGetterDescriptor::CallbackRegister() { return w3; }

constexpr Register GrowArrayElementsDescriptor::ObjectRegister() { return w0; }
constexpr Register GrowArrayElementsDescriptor::KeyRegister() { return w3; }

constexpr Register BaselineLeaveFrameDescriptor::ParamsSizeRegister() {
  return w3;
}
constexpr Register BaselineLeaveFrameDescriptor::WeightRegister() { return w4; }

constexpr Register TypeConversionDescriptor::ArgumentRegister() { return w0; }

constexpr auto TypeofDescriptor::registers() { return RegisterArray(w0); }

constexpr auto CallTrampolineDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, kJavaScriptCallArgCountRegister);
}

constexpr auto CopyDataPropertiesWithExcludedPropertiesDescriptor::registers() {
  return RegisterArray(w1, w0);
}

constexpr auto
CopyDataPropertiesWithExcludedPropertiesOnStackDescriptor::registers() {
  return RegisterArray(w1, w0, w2);
}

constexpr auto CallVarargsDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, kJavaScriptCallArgCountRegister, w5,
                       w2);
}

constexpr auto CallForwardVarargsDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, kJavaScriptCallArgCountRegister,
                       w2);
}

constexpr auto CallFunctionTemplateDescriptor::registers() {
  return RegisterArray(w1, w2);
}

constexpr auto CallFunctionTemplateGenericDescriptor::registers() {
  return RegisterArray(w1, w2, w3);
}

constexpr auto CallWithSpreadDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, kJavaScriptCallArgCountRegister,
                       w2);
}

constexpr auto CallWithArrayLikeDescriptor::registers() {
  return RegisterArray(kJSFunctionRegister, w2);
}

constexpr auto ConstructVarargsDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister,
                       kJavaScriptCallArgCountRegister, w5, w2);
}

constexpr auto ConstructForwardVarargsDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister,
                       kJavaScriptCallArgCountRegister, w2);
}

constexpr auto ConstructWithSpreadDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister,
                       kJavaScriptCallArgCountRegister, w2);
}

constexpr auto ConstructWithArrayLikeDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister, w2);
}

constexpr auto ConstructStubDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister,
                       kJavaScriptCallArgCountRegister);
}

constexpr auto AbortDescriptor::registers() { return RegisterArray(w1); }

constexpr auto CompareDescriptor::registers() { return RegisterArray(w1, w0); }

constexpr auto Compare_BaselineDescriptor::registers() {
  return RegisterArray(w1, w0, w2);
}

constexpr auto Compare_WithEmbeddedFeedbackOffsetDescriptor::registers() {
  return RegisterArray(w1, w0, w2);
}

constexpr auto BinaryOpDescriptor::registers() { return RegisterArray(w1, w0); }

constexpr auto BinaryOp_BaselineDescriptor::registers() {
  return RegisterArray(w1, w0, w2);
}

constexpr auto BinaryOp_WithEmbeddedFeedbackOffsetDescriptor::registers() {
  return RegisterArray(w1, w0, w2);
}

constexpr Register
CallApiCallbackOptimizedDescriptor::ApiFunctionAddressRegister() {
  return w1;
}
constexpr Register
CallApiCallbackOptimizedDescriptor::ActualArgumentsCountRegister() {
  return w2;
}
constexpr Register
CallApiCallbackOptimizedDescriptor::FunctionTemplateInfoRegister() {
  return w3;
}

constexpr Register
CallApiCallbackGenericDescriptor::ActualArgumentsCountRegister() {
  return w2;
}
constexpr Register
CallApiCallbackGenericDescriptor::TopmostScriptHavingContextRegister() {
  return w1;
}
constexpr Register
CallApiCallbackGenericDescriptor::FunctionTemplateInfoRegister() {
  return w3;
}

constexpr auto InterpreterDispatchDescriptor::registers() {
  return RegisterArray(
      kInterpreterAccumulatorRegister, kInterpreterBytecodeOffsetRegister,
      kInterpreterBytecodeArrayRegister, kInterpreterDispatchTableRegister);
}

constexpr auto InterpreterPushArgsThenCallDescriptor::registers() {
  return RegisterArray(kJavaScriptCallArgCountRegister, w2,
                       kJSFunctionRegister);
}

constexpr auto InterpreterPushArgsThenConstructDescriptor::registers() {
  return RegisterArray(kJavaScriptCallArgCountRegister, w5,
                       kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister, w2);
}

constexpr auto ConstructForwardAllArgsDescriptor::registers() {
  return RegisterArray(kJavaScriptCallTargetRegister,
                       kJavaScriptCallNewTargetRegister);
}

constexpr auto ResumeGeneratorDescriptor::registers() {
  return RegisterArray(w0, w1);
}

constexpr auto RunMicrotasksEntryDescriptor::registers() {
  return RegisterArray(w0, w1);
}

constexpr auto WasmJSToWasmWrapperDescriptor::registers() {
  return RegisterArray(w8);
}

#ifdef V8_ENABLE_MAGLEV
constexpr Register
MaglevOptimizeCodeOrTailCallOptimizedCodeSlotDescriptor::FlagsRegister() {
  return w2;
}
constexpr Register MaglevOptimizeCodeOrTailCallOptimizedCodeSlotDescriptor::
    FeedbackVectorRegister() {
  return w5;
}
constexpr Register
MaglevOptimizeCodeOrTailCallOptimizedCodeSlotDescriptor::TemporaryRegister() {
  return w6;
}
#endif

}  // namespace internal
}  // namespace v8

#endif

#endif  // V8_CODEGEN_WASM_INTERFACE_DESCRIPTORS_WASM_INL_H_
