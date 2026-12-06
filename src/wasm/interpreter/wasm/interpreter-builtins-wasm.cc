// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/builtins/builtins-inl.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/macro-assembler-inl.h"
#include "src/codegen/signature.h"
#include "src/execution/frame-constants.h"
#include "src/execution/isolate.h"
#include "src/objects/js-function.h"
#include "src/objects/shared-function-info.h"
#include "src/runtime/runtime.h"

#if V8_ENABLE_WEBASSEMBLY
#include "src/wasm/wasm-objects.h"
#endif

namespace v8 {
namespace internal {

#define __ ACCESS_MASM(masm)

#if V8_ENABLE_WEBASSEMBLY

namespace {

constexpr int kValueTypeSize = sizeof(wasm::ValueType);
constexpr int kValueTypeSizeLog2 = 2;
static_assert(kValueTypeSize == 1 << kValueTypeSizeLog2);

void LoadIsolateField(MacroAssembler* masm, Register destination,
                      IsolateFieldId id) {
  __ LoadSystemPointer(destination, kRootRegister, IsolateData::GetOffset(id));
}

void StoreIsolateField(MacroAssembler* masm, IsolateFieldId id,
                       Register value) {
  __ StoreSystemPointer(kRootRegister, IsolateData::GetOffset(id), value);
}

void LoadInt32(MacroAssembler* masm, Register destination, Register base,
               int32_t offset) {
  __ Load(destination, base, offset, WasmByte::kI32Load, 2);
}

void StoreInt32(MacroAssembler* masm, Register base, int32_t offset,
                Register value) {
  __ Store(base, offset, value, WasmByte::kI32Store, 2);
}

void TestBits(MacroAssembler* masm, Register value, int32_t mask) {
  __ PushRegisterLocal(value);
  __ I32Const(mask);
  __ emit_op(WasmByte::kI32And);
}

void TestCondition(MacroAssembler* masm, Register lhs, WasmByte condition,
                   int32_t rhs) {
  __ PushRegisterLocal(lhs);
  __ I32Const(rhs);
  __ emit_op(condition);
}

void TestCondition(MacroAssembler* masm, Register lhs, WasmByte condition,
                   Register rhs) {
  __ PushRegisterLocal(lhs);
  __ PushRegisterLocal(rhs);
  __ emit_op(condition);
}

void TestValueType(MacroAssembler* masm, Register valuetype,
                   wasm::ValueType type) {
  TestCondition(masm, valuetype, WasmByte::kI32Eq,
                static_cast<int32_t>(type.raw_bit_field()));
}

void TestValueTypeIn(MacroAssembler* masm, Register valuetype,
                     wasm::ValueType first, wasm::ValueType second) {
  TestValueType(masm, valuetype, first);
  TestValueType(masm, valuetype, second);
  __ emit_op(WasmByte::kI32Or);
}

void TestRef(MacroAssembler* masm, Register valuetype) {
  TestBits(masm, valuetype, static_cast<int32_t>(wasm::ValueType::kIsRefBit));
}

void TestSmiValueOverflow(MacroAssembler* masm, Register value) {
  static_assert(SmiValuesAre31Bits());
  __ PushRegisterLocal(value);
  __ PushRegisterLocal(value);
  __ PushRegisterLocal(value);
  __ emit_op(WasmByte::kI32Add);
  __ emit_op(WasmByte::kI32Xor);
  __ I32Const(0);
  __ emit_op(WasmByte::kI32LtS);
}

void CallBuiltin(MacroAssembler* masm, Builtin builtin) {
  __ PushBuiltinArgs(builtin);
  __ CallBuiltin(builtin);
  __ PopResultToRegister(kReturnRegister0);
}

void CallRuntime(MacroAssembler* masm, Runtime::FunctionId function,
                 int num_arguments) {
  DCHECK_EQ(1, Runtime::FunctionForId(function)->result_size);
  DCHECK_LT(0, num_arguments);
  __ Move(kRuntimeCallArgCountRegister, num_arguments);
  __ AddPointerImm(kRuntimeCallArgvRegister, kStackPointerRegister,
                   (num_arguments - 1) * kSystemPointerSize);
  __ IndirectLoadExternalReference(kRuntimeCallFunctionRegister,
                                   ExternalReference::Create(function));
  CallBuiltin(masm, Builtins::InterpreterCEntry(1));
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   num_arguments * kSystemPointerSize);
}

void LoadWasmInstanceFromFunctionData(MacroAssembler* masm,
                                      Register function_data,
                                      Register wasm_instance) {
  static_assert(!V8_ENABLE_SANDBOX_BOOL);
  Register trusted_instance_data = wasm_instance;
  __ LoadTaggedField(
      trusted_instance_data, function_data,
      offsetof(WasmExportedFunctionData, protected_instance_data_));
  __ LoadTaggedField(wasm_instance, trusted_instance_data,
                     WasmTrustedInstanceData::kInstanceObjectOffset);
}

void LoadFromSignature(MacroAssembler* masm, Register valuetypes_array_ptr,
                       Register return_count, Register param_count) {
  Register signature = valuetypes_array_ptr;
  __ LoadSystemPointer(
      return_count, signature,
      static_cast<int32_t>(wasm::FunctionSig::kReturnCountOffset));
  __ LoadSystemPointer(
      param_count, signature,
      static_cast<int32_t>(wasm::FunctionSig::kParameterCountOffset));
  __ LoadSystemPointer(valuetypes_array_ptr, signature,
                       static_cast<int32_t>(wasm::FunctionSig::kRepsOffset));
}

void AdvancePackedOffset(MacroAssembler* masm, Register valuetype,
                         Register offset) {
  TestValueTypeIn(masm, valuetype, wasm::kWasmI32, wasm::kWasmF32);
  __ If(WasmValType::kVoid);
  __ AddImm(offset, offset, sizeof(int32_t));
  __ Else();
  TestValueTypeIn(masm, valuetype, wasm::kWasmI64, wasm::kWasmF64);
  __ If(WasmValType::kVoid);
  __ AddImm(offset, offset, sizeof(int64_t));
  __ Else();
  __ DebugBreak();
  __ End();
  __ End();
}

void StoreReturnToPackedArgs(MacroAssembler* masm, Register valuetype,
                             Register packed_args, Register offset,
                             Register address) {
  Register return_reg = kReturnRegister0;
  __ Block(WasmValType::kVoid);

  TestValueType(masm, valuetype, wasm::kWasmI32);
  __ If(WasmValType::kVoid);
  __ CheckSmi(return_reg);
  __ If(WasmValType::kVoid);
  __ SmiUntag(return_reg);
  __ Else();
  CallBuiltin(masm, Builtin::kWasmTaggedNonSmiToInt32);
  __ End();
  __ CalcScaledAddress(address, packed_args, offset, 0);
  StoreInt32(masm, address, 0, return_reg);
  __ AddImm(offset, offset, sizeof(int32_t));
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmI64);
  __ If(WasmValType::kVoid);
  CallBuiltin(masm, Builtin::kBigIntToI32Pair);
  __ GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ PopResultToRegister(kReturnRegister1);
  __ CalcScaledAddress(address, packed_args, offset, 0);
  StoreInt32(masm, address, 0, kReturnRegister0);
  StoreInt32(masm, address, kInt32Size, kReturnRegister1);
  __ AddImm(offset, offset, sizeof(int64_t));
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmF32);
  __ If(WasmValType::kVoid);
  CallBuiltin(masm, Builtin::kWasmTaggedToFloat32);
  __ GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  __ PopResultToDoubleRegister(kFPReturnRegister0);
  __ CalcScaledAddress(address, packed_args, offset, 0);
  __ StoreFp(address, 0, kFPReturnRegister0, WasmByte::kF32Store, 2, true);
  __ AddImm(offset, offset, sizeof(float));
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmF64);
  __ If(WasmValType::kVoid);
  CallBuiltin(masm, Builtin::kWasmTaggedToFloat64);
  __ GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  __ PopResultToDoubleRegister(kFPReturnRegister0);
  __ CalcScaledAddress(address, packed_args, offset, 0);
  __ StoreFp(address, 0, kFPReturnRegister0, WasmByte::kF64Store, 3);
  __ AddImm(offset, offset, sizeof(double));
  __ Br(1);
  __ End();

  TestRef(masm, valuetype);
  __ If(WasmValType::kVoid);
  __ CalcScaledAddress(address, packed_args, offset, 0);
  __ StoreSystemPointer(address, 0, return_reg);
  __ AddImm(offset, offset, kSystemPointerSize);
  __ Br(1);
  __ End();

  __ DebugBreak();
  __ End();
}

}  // namespace

void Builtins::Generate_WasmInterpreterEntry(MacroAssembler* masm) {
  Register function_index = w0;
  Register array_start = w1;
  Register result_start = w2;
  Register ref_params_array = w3;
  Register wasm_instance = kWasmImplicitArgRegister;
  DCHECK(!AreAliased(function_index, array_start, result_start,
                     ref_params_array, wasm_instance));

  __ EnterFrame(StackFrame::WASM_INTERPRETER_ENTRY);
  __ PushSystemPointer(wasm_instance);
  __ PushSystemPointer(ref_params_array);
  __ PushSystemPointer(function_index);
  __ PushSystemPointer(array_start);
  __ PushSystemPointer(result_start);
  __ Move(wasm_instance, 0);
  CallRuntime(masm, Runtime::kWasmRunInterpreter, 5);
  __ LeaveFrame(StackFrame::WASM_INTERPRETER_ENTRY);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_JSToWasmInterpreterWrapperAsm(MacroAssembler* masm) {
  Register function_index = w0;
  Register params_start = w1;
  Register result_start = w2;
  Register ref_params_array = w3;
  Register wasm_instance = kWasmImplicitArgRegister;
  Register implicit_arg = w5;
  Register result_array = w6;
  Register result_size = w7;
  Register wrapper_buffer =
      WasmJSToWasmWrapperDescriptor::WrapperBufferRegister();
  DCHECK(!AreAliased(function_index, params_start, result_start,
                     ref_params_array, wasm_instance, implicit_arg,
                     result_array, result_size, wrapper_buffer));

  __ EnterFrame(StackFrame::JS_TO_WASM);
  static_assert(WasmInterpreterWrapperConstants::kResultArrayOffset ==
                JSToWasmWrapperFrameConstants::kWrapperBufferOffset -
                    3 * kSystemPointerSize);
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -4 * kSystemPointerSize);
  __ LoadSystemPointer(implicit_arg, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kImplicitArgOffset);
  LoadWasmInstanceFromFunctionData(masm, implicit_arg, wasm_instance);
  __ LoadSystemPointer(result_array, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kResultArrayParamOffset);
  __ StoreSystemPointer(kFramePointerRegister,
                        WasmInterpreterWrapperConstants::kImplicitArgOffset,
                        implicit_arg);
  __ StoreSystemPointer(kFramePointerRegister,
                        WasmInterpreterWrapperConstants::kResultArrayOffset,
                        result_array);

  __ LoadSystemPointer(
      params_start, wrapper_buffer,
      static_cast<int32_t>(
          WasmInterpreterWrapperConstants::kWrapperBufferParamStart));
  __ LoadSystemPointer(
      function_index, wrapper_buffer,
      static_cast<int32_t>(
          WasmInterpreterWrapperConstants::kWrapperBufferCallTarget));
  __ SmiTag(function_index);
  constexpr int32_t kWasmCallGCScanSlotCount = 0;
  __ Move(result_size, kWasmCallGCScanSlotCount);
  __ StoreSystemPointer(kFramePointerRegister,
                        WasmInterpreterWrapperConstants::kGCScanSlotCountOffset,
                        result_size);

  __ LoadSystemPointer(
      result_size, wrapper_buffer,
      static_cast<int32_t>(
          JSToWasmWrapperFrameConstants::kWrapperBufferStackReturnBufferSize));
  __ Claim(result_size);
  __ Move(result_start, kStackPointerRegister);
  __ StoreSystemPointer(
      wrapper_buffer,
      static_cast<int32_t>(
          JSToWasmWrapperFrameConstants::kWrapperBufferStackReturnBufferStart),
      result_start);
  __ LoadSystemPointer(
      ref_params_array, wrapper_buffer,
      static_cast<int32_t>(
          WasmInterpreterWrapperConstants::kWrapperBufferRefParamsArray));
  CallBuiltin(masm, Builtin::kWasmInterpreterEntry);

  __ LoadSystemPointer(wasm_instance, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kImplicitArgOffset);
  LoadWasmInstanceFromFunctionData(masm, wasm_instance, wasm_instance);
  __ LoadSystemPointer(w0, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kResultArrayParamOffset);
  __ Move(w1, wrapper_buffer);
  CallBuiltin(masm, Builtin::kJSToWasmInterpreterHandleReturns);
  __ LeaveFrame(StackFrame::JS_TO_WASM);
  constexpr int kStackArgumentsIn = 2;
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   kStackArgumentsIn * kSystemPointerSize);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_WasmInterpreterCWasmEntry(MacroAssembler* masm) {
  Register isolate_root = w2;
  Register saved_c_entry_fp = w4;
  Register handler_sp = w6;
  Register scratch = w7;
  DCHECK(!AreAliased(isolate_root, saved_c_entry_fp, handler_sp, scratch, w0,
                     w1, w3, w5));

  __ Move(kRootRegister, isolate_root);
  __ I32Const(0);
  __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ EnterFrame(StackFrame::C_WASM_ENTRY);
  static_assert(WasmInterpreterCWasmEntryConstants::kCEntryFPOffset ==
                CWasmEntryFrameConstants::kCEntryFPOffset);
  static_assert(WasmInterpreterCWasmEntryConstants::kSPFPOffset ==
                WasmInterpreterCWasmEntryConstants::kCEntryFPOffset -
                    kSystemPointerSize);
  __ Move(scratch, 0);
  __ PushSystemPointer(saved_c_entry_fp);
  __ PushSystemPointer(scratch);
  __ StoreSystemPointer(kFramePointerRegister,
                        WasmInterpreterCWasmEntryConstants::kSPFPOffset,
                        kStackPointerRegister);

  static_assert(StackHandlerConstants::kSize == 2 * kSystemPointerSize);
  static_assert(StackHandlerConstants::kNextOffset == 0);
  __ PushSystemPointer(scratch);
  LoadIsolateField(masm, scratch, IsolateFieldId::kHandler);
  __ PushSystemPointer(scratch);
  StoreIsolateField(masm, IsolateFieldId::kHandler, kStackPointerRegister);

  masm->isolate()->builtins()->SetCWasmInterpreterEntryHandlerOffset(
      masm->pc_offset());

  __ Move(handler_sp, kStackPointerRegister);
  __ SaveHostStackUsed();
  __ Block(WasmValType::kVoid);
  __ Block(WasmValType::kVoid);
  __ TryTable(WasmValType::kVoid, Assembler::CatchKind::kCatch,
              wasm_builtin_abi::kExceptionTagIndex, 0);
  CallBuiltin(masm, Builtin::kGenericWasmToJSInterpreterWrapper);
  __ End();
  __ Br(1);
  __ End();
  __ Move(kStackPointerRegister, handler_sp);
  __ RestoreHostStackUsed();
  LoadIsolateField(masm, kReturnRegister0, IsolateFieldId::kException);
  __ End();

  __ PopSystemPointer(scratch);
  StoreIsolateField(masm, IsolateFieldId::kHandler, scratch);
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   StackHandlerConstants::kSize - kSystemPointerSize);
  __ LeaveFrame(StackFrame::C_WASM_ENTRY);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_GenericWasmToJSInterpreterWrapper(
    MacroAssembler* masm) {
  Register target_js_function = w0;
  Register packed_args_in = w1;
  Register signature = w3;
  Register callable = w5;

  Register current_offset = w2;
  Register valuetypes_array_ptr = w3;
  Register valuetype = w5;
  Register packed_args = w6;
  Register reps_start = w7;
  Register return_count = w8;
  Register param_count = w9;
  Register index = w10;
  Register receiver = w10;
  Register shared_function_info = w2;
  Register scratch = w15;
  DCHECK(!AreAliased(current_offset, valuetypes_array_ptr, valuetype,
                     packed_args, reps_start, return_count, param_count, index,
                     scratch, kContextRegister, kReturnRegister0,
                     kReturnRegister1));

  __ EnterFrame(StackFrame::WASM_TO_JS);
  static_assert(WasmToJSInterpreterFrameConstants::kGCSPOffset ==
                WasmToJSInterpreterFrameConstants::kGCScanSlotLimitOffset -
                    kSystemPointerSize);
  constexpr int kCallableOffset =
      WasmToJSInterpreterFrameConstants::kGCSPOffset - kSystemPointerSize;
  constexpr int kContextOffset = kCallableOffset - kSystemPointerSize;
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -2 * kSystemPointerSize);
  __ Move(scratch, 0);
  __ StoreSystemPointer(kFramePointerRegister,
                        WasmToJSInterpreterFrameConstants::kGCSPOffset,
                        scratch);
  __ StoreSystemPointer(
      kFramePointerRegister,
      WasmToJSInterpreterFrameConstants::kGCScanSlotLimitOffset,
      kStackPointerRegister);

  __ Move(packed_args, packed_args_in);
  __ Move(reps_start, signature);
  LoadFromSignature(masm, reps_start, return_count, param_count);

  __ LoadTaggedField(shared_function_info, target_js_function,
                     offsetof(JSFunction, shared_function_info_));
  __ LoadTaggedField(kContextRegister, target_js_function,
                     offsetof(JSFunction, context_));
  LoadInt32(masm, scratch, shared_function_info,
            offsetof(SharedFunctionInfo, flags_) - kHeapObjectTag);
  TestBits(masm, scratch,
           SharedFunctionInfo::IsNativeBit::kMask |
               SharedFunctionInfo::IsStrictBit::kMask);
  __ If(WasmValType::kVoid);
  __ LoadRoot(receiver, RootIndex::kUndefinedValue);
  __ Else();
  __ LoadNativeContextSlot(receiver, Context::GLOBAL_PROXY_INDEX);
  __ End();

  __ PushSystemPointer(callable);
  __ PushSystemPointer(kContextRegister);
  __ Claim(param_count);
  __ PushSystemPointer(receiver);

  Register param = kReturnRegister0;
  __ Move(index, 0);
  __ Move(current_offset, 0);
  __ CalcScaledAddress(valuetypes_array_ptr, reps_start, return_count,
                       kValueTypeSizeLog2);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, index, WasmByte::kI32GeS, param_count);
  __ BrIf(1);
  LoadInt32(masm, valuetype, valuetypes_array_ptr, 0);
  TestRef(masm, valuetype);
  __ If(WasmValType::kVoid);
  __ CalcScaledAddress(scratch, packed_args, current_offset, 0);
  __ LoadSystemPointer(param, scratch, 0);
  __ AddImm(current_offset, current_offset, kSystemPointerSize);
  __ Else();
  __ Move(param, Smi::zero());
  AdvancePackedOffset(masm, valuetype, current_offset);
  __ End();
  __ AddImm(index, index, 1);
  __ CalcScaledAddress(scratch, kStackPointerRegister, index,
                       kSystemPointerSizeLog2);
  __ StoreSystemPointer(scratch, 0, param);
  __ AddPointerImm(valuetypes_array_ptr, valuetypes_array_ptr, kValueTypeSize);
  __ Br(0);
  __ End();
  __ End();

  __ Move(index, 0);
  __ Move(current_offset, 0);
  __ CalcScaledAddress(valuetypes_array_ptr, reps_start, return_count,
                       kValueTypeSizeLog2);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, index, WasmByte::kI32GeS, param_count);
  __ BrIf(1);
  LoadInt32(masm, valuetype, valuetypes_array_ptr, 0);
  __ AddPointerImm(valuetypes_array_ptr, valuetypes_array_ptr, kValueTypeSize);
  __ AddImm(index, index, 1);
  __ CalcScaledAddress(scratch, packed_args, current_offset, 0);
  __ Block(WasmValType::kVoid);
  __ Block(WasmValType::kVoid);

  TestRef(masm, valuetype);
  __ If(WasmValType::kVoid);
  __ AddImm(current_offset, current_offset, kSystemPointerSize);
  __ Br(2);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmI32);
  __ If(WasmValType::kVoid);
  LoadInt32(masm, param, scratch, 0);
  __ AddImm(current_offset, current_offset, sizeof(int32_t));
  TestSmiValueOverflow(masm, param);
  __ If(WasmValType::kVoid);
  CallBuiltin(masm, Builtin::kWasmInt32ToHeapNumber);
  __ Else();
  __ SmiTag(param);
  __ End();
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmI64);
  __ If(WasmValType::kVoid);
  LoadInt32(masm, kReturnRegister0, scratch, 0);
  LoadInt32(masm, kReturnRegister1, scratch, kInt32Size);
  __ AddImm(current_offset, current_offset, sizeof(int64_t));
  CallBuiltin(masm, Builtin::kI32PairToBigInt);
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmF32);
  __ If(WasmValType::kVoid);
  __ LoadFp(d0, scratch, 0, WasmByte::kF32Load, 2, true);
  __ AddImm(current_offset, current_offset, sizeof(float));
  CallBuiltin(masm, Builtin::kWasmFloat32ToNumber);
  __ Br(1);
  __ End();

  TestValueType(masm, valuetype, wasm::kWasmF64);
  __ If(WasmValType::kVoid);
  __ LoadFp(d0, scratch, 0, WasmByte::kF64Load, 3);
  __ AddImm(current_offset, current_offset, sizeof(double));
  CallBuiltin(masm, Builtin::kWasmFloat64ToNumber);
  __ Br(1);
  __ End();

  __ DebugBreak();
  __ End();
  __ CalcScaledAddress(scratch, kStackPointerRegister, index,
                       kSystemPointerSizeLog2);
  __ StoreSystemPointer(scratch, 0, param);
  __ End();
  __ Br(0);
  __ End();
  __ End();

  __ LoadSystemPointer(kContextRegister, kFramePointerRegister, kContextOffset);
  __ LoadSystemPointer(kJSFunctionRegister, kFramePointerRegister,
                       kCallableOffset);
  __ AddImm(kJavaScriptCallArgCountRegister, param_count, 1);
  CallBuiltin(masm, Builtin::kCall_ReceiverIsAny);
  __ AddPointerImm(kStackPointerRegister, kFramePointerRegister,
                   kContextOffset);
  __ LoadSystemPointer(kContextRegister, kFramePointerRegister, kContextOffset);

  Register return_reg = kReturnRegister0;
  Register fixed_array = scratch;
  __ Move(current_offset, 0);
  __ Block(WasmValType::kVoid);
  TestCondition(masm, return_count, WasmByte::kI32Eq, 0);
  __ BrIf(0);

  TestCondition(masm, return_count, WasmByte::kI32Eq, 1);
  __ If(WasmValType::kVoid);
  LoadInt32(masm, valuetype, reps_start, 0);
  StoreReturnToPackedArgs(masm, valuetype, packed_args, current_offset,
                          scratch);
  __ Else();

  __ StoreSystemPointer(kFramePointerRegister, kCallableOffset, return_reg);
  __ Move(kReturnRegister1, return_count);
  __ SmiTag(kReturnRegister1);
  CallBuiltin(masm, Builtin::kIterableToFixedArrayForWasm);
  __ StoreSystemPointer(kFramePointerRegister, kCallableOffset, return_reg);

  __ Move(index, 0);
  __ Move(valuetypes_array_ptr, reps_start);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, index, WasmByte::kI32GeS, return_count);
  __ BrIf(1);
  LoadInt32(masm, valuetype, valuetypes_array_ptr, 0);
  __ LoadSystemPointer(fixed_array, kFramePointerRegister, kCallableOffset);
  __ CalcScaledAddress(fixed_array, fixed_array, index, kTaggedSizeLog2);
  __ LoadTaggedField(return_reg, fixed_array, OFFSET_OF_DATA_START(FixedArray));
  __ LoadSystemPointer(kContextRegister, kFramePointerRegister, kContextOffset);
  StoreReturnToPackedArgs(masm, valuetype, packed_args, current_offset,
                          scratch);
  __ AddPointerImm(valuetypes_array_ptr, valuetypes_array_ptr, kValueTypeSize);
  __ AddImm(index, index, 1);
  __ Br(0);
  __ End();
  __ End();

  __ Move(index, 0);
  __ Move(current_offset, 0);
  __ Move(valuetypes_array_ptr, reps_start);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, index, WasmByte::kI32GeS, return_count);
  __ BrIf(1);
  LoadInt32(masm, valuetype, valuetypes_array_ptr, 0);
  TestRef(masm, valuetype);
  __ If(WasmValType::kVoid);
  __ LoadSystemPointer(fixed_array, kFramePointerRegister, kCallableOffset);
  __ CalcScaledAddress(fixed_array, fixed_array, index, kTaggedSizeLog2);
  __ LoadTaggedField(return_reg, fixed_array, OFFSET_OF_DATA_START(FixedArray));
  __ CalcScaledAddress(scratch, packed_args, current_offset, 0);
  __ StoreSystemPointer(scratch, 0, return_reg);
  __ AddImm(current_offset, current_offset, kSystemPointerSize);
  __ Else();
  AdvancePackedOffset(masm, valuetype, current_offset);
  __ End();
  __ AddPointerImm(valuetypes_array_ptr, valuetypes_array_ptr, kValueTypeSize);
  __ AddImm(index, index, 1);
  __ Br(0);
  __ End();
  __ End();

  __ End();
  __ End();

  __ LeaveFrame(StackFrame::WASM_TO_JS);
  __ Move(kReturnRegister0, WasmToJSInterpreterFrameConstants::kSuccess);
  __ PushRegisterLocal(kReturnRegister0);
}

#endif

#undef __

}  // namespace internal
}  // namespace v8
