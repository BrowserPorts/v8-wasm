// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if V8_TARGET_ARCH_WASM

#include <optional>

#include "src/api/api-arguments.h"
#include "src/base/iterator.h"
#include "src/base/platform/platform.h"
#include "src/builtins/builtins-inl.h"
#include "src/codegen/interface-descriptors-inl.h"
#include "src/codegen/machine-type.h"
#include "src/codegen/macro-assembler-inl.h"
#include "src/codegen/register-configuration.h"
#include "src/deoptimizer/deoptimizer.h"
#include "src/execution/frame-constants.h"
#include "src/execution/frames.h"
#include "src/execution/isolate-data.h"
#include "src/interpreter/bytecodes.h"
#include "src/objects/api-callbacks.h"
#include "src/objects/bytecode-array.h"
#include "src/objects/feedback-cell.h"
#include "src/objects/js-function.h"
#include "src/objects/js-generator.h"
#include "src/objects/objects-inl.h"
#include "src/objects/shared-function-info.h"
#include "src/objects/templates.h"
#include "src/runtime/runtime.h"
#include "src/sandbox/js-dispatch-table.h"
#if V8_ENABLE_WEBASSEMBLY
#include "src/wasm/baseline/liftoff-assembler-defs.h"
#include "src/wasm/wasm-linkage.h"
#include "src/wasm/wasm-objects.h"
#endif

namespace v8 {
namespace internal {

#define __ ACCESS_MASM(masm)

namespace {

enum class ArgumentsElementType { kRaw, kHandle };
enum class PushArrayOrder { kNormal, kReverse };

void LoadInstanceType(MacroAssembler* masm, Register destination,
                      Register map) {
  __ Load(destination, map, offsetof(Map, instance_type_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
}

void LoadMapBitField(MacroAssembler* masm, Register destination, Register map) {
  __ Load(destination, map, offsetof(Map, bit_field_) - kHeapObjectTag,
          WasmByte::kI32Load8U, 0);
}

void LoadSharedFunctionInfoFlags(MacroAssembler* masm, Register destination,
                                 Register function) {
  __ LoadTaggedField(destination, function,
                     offsetof(JSFunction, shared_function_info_));
  __ LoadWord(destination, destination,
              offsetof(SharedFunctionInfo, flags_) - kHeapObjectTag);
}

void LoadIsolateField(MacroAssembler* masm, Register destination,
                      IsolateFieldId id) {
  __ LoadWord(destination, kRootRegister, IsolateData::GetOffset(id));
}

void StoreIsolateField(MacroAssembler* masm, IsolateFieldId id,
                       Register value) {
  __ StoreWord(kRootRegister, IsolateData::GetOffset(id), value);
}

void ShiftLeft(MacroAssembler* masm, Register destination, Register source,
               int shift) {
  __ PushRegisterLocal(source);
  __ I32Const(shift);
  __ emit_op(WasmByte::kI32Shl);
  __ PopResultToRegister(destination);
}

void CalcScaledAddress(MacroAssembler* masm, Register destination,
                       Register base, Register index, int shift) {
  __ PushRegisterLocal(base);
  __ PushRegisterLocal(index);
  __ I32Const(shift);
  __ emit_op(WasmByte::kI32Shl);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(destination);
}

template <typename Field>
void DecodeField(MacroAssembler* masm, Register value) {
  __ PushRegisterLocal(value);
  __ I32Const(Field::kShift);
  __ emit_op(WasmByte::kI32ShrU);
  __ I32Const(static_cast<int32_t>(Field::kMax));
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(value);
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

void TestRoot(MacroAssembler* masm, Register value, RootIndex index) {
  DCHECK(!AreAliased(value, w15));
  __ LoadRoot(w15, index);
  TestCondition(masm, value, WasmByte::kI32Eq, w15);
}

void TestInRange(MacroAssembler* masm, Register value, int32_t lower_limit,
                 int32_t higher_limit) {
  __ PushRegisterLocal(value);
  __ I32Const(lower_limit);
  __ emit_op(WasmByte::kI32Sub);
  __ I32Const(higher_limit - lower_limit);
  __ emit_op(WasmByte::kI32LeU);
}

void CallBuiltin(MacroAssembler* masm, Builtin builtin) {
  __ PushUniformBuiltinArgs();
  __ CallBuiltin(builtin);
  __ PopResultToRegister(kReturnRegister0);
}

void TailCallBuiltin(MacroAssembler* masm, Builtin builtin) {
  __ PushUniformBuiltinArgs();
  __ TailCallBuiltin(builtin);
}

void CallRuntime(MacroAssembler* masm, Runtime::FunctionId function,
                 int num_arguments) {
  DCHECK_EQ(1, Runtime::FunctionForId(function)->result_size);
  __ Move(kRuntimeCallArgCountRegister, num_arguments);
  if (num_arguments == 0) {
    __ Move(kRuntimeCallArgvRegister, 0);
  } else {
    __ AddImm(kRuntimeCallArgvRegister, kStackPointerRegister,
              (num_arguments - 1) * kSystemPointerSize);
  }
  __ IndirectLoadExternalReference(kRuntimeCallFunctionRegister,
                                   ExternalReference::Create(function));
  CallBuiltin(masm, Builtins::InterpreterCEntry(1));
  if (num_arguments > 0) {
    __ AddImm(kStackPointerRegister, kStackPointerRegister,
              num_arguments * kSystemPointerSize);
  }
}

void TestPointerCondition(MacroAssembler* masm, Register lhs,
                          WasmByte condition, intptr_t rhs) {
  __ PushRegisterLocal(lhs);
  __ PointerConst(rhs);
  __ emit_op(condition);
}

void StackOverflowCheck(MacroAssembler* masm, Register num_args,
                        bool has_frame = false) {
  DCHECK(!AreAliased(num_args, w14, w15));
  LoadIsolateField(masm, w14, IsolateFieldId::kRealJsLimit);
  __ Move(w15, kStackPointerRegister);
  __ PushRegisterLocal(w15);
  __ PushRegisterLocal(w14);
  __ emit_op(kWasmPointerOps.less_equal_unsigned);
  __ PushRegisterLocal(w15);
  __ PushRegisterLocal(w14);
  __ emit_op(kWasmPointerOps.sub);
  __ PointerConst(kSystemPointerSizeLog2);
  __ emit_op(kSystemPointerSize == kInt64Size ? WasmByte::kI64ShrU
                                              : WasmByte::kI32ShrU);
  __ PushRegisterLocal(num_args);
  __ emit_op(kWasmPointerOps.less_equal_unsigned);
  __ emit_op(WasmByte::kI32Or);
  __ PushHostStackAvailable();
  __ emit_op(WasmByte::kI32Eqz);
  __ emit_op(WasmByte::kI32Or);
  __ RecordBranchHint(false);
  __ If(WasmValType::kVoid);
  if (!has_frame) __ EnterFrame(StackFrame::INTERNAL);
  CallRuntime(masm, Runtime::kThrowStackOverflow, 0);
  __ Trap();
  __ End();
}

void PushArray(MacroAssembler* masm, Register array, Register size,
               Register counter, PushArrayOrder order,
               ArgumentsElementType element_type = ArgumentsElementType::kRaw) {
  DCHECK(!AreAliased(array, size, counter, w14, w15));
  TestPointerCondition(masm, size, kWasmPointerOps.greater_than_signed, 0);
  __ If(WasmValType::kVoid);
  __ Claim(size);
  if (order == PushArrayOrder::kNormal &&
      element_type == ArgumentsElementType::kRaw) {
    __ PushRegisterLocal(kStackPointerRegister);
    __ PushRegisterLocal(array);
    __ PushRegisterLocal(size);
    __ PointerConst(kSystemPointerSizeLog2);
    __ emit_op(kWasmPointerOps.shl);
    __ MemoryCopy();
  } else if (order == PushArrayOrder::kNormal) {
    __ Move(w14, kStackPointerRegister);
    __ Move(counter, 0);
    __ Loop(WasmValType::kVoid);
    CalcScaledAddress(masm, w15, array, counter, kSystemPointerSizeLog2);
    __ LoadSystemPointer(w15, w15, 0);
    __ LoadSystemPointer(w15, w15, 0);
    __ StoreSystemPointer(w14, 0, w15);
    __ AddPointerImm(w14, w14, kSystemPointerSize);
    __ AddPointerImm(counter, counter, 1);
    TestCondition(masm, counter, kWasmPointerOps.less_than_signed, size);
    __ BrIf(0);
    __ End();
  } else {
    __ Move(w14, kStackPointerRegister);
    __ Move(counter, size);
    __ Loop(WasmValType::kVoid);
    __ AddPointerImm(counter, counter, -1);
    CalcScaledAddress(masm, w15, array, counter, kSystemPointerSizeLog2);
    __ LoadSystemPointer(w15, w15, 0);
    if (element_type == ArgumentsElementType::kHandle) {
      __ LoadSystemPointer(w15, w15, 0);
    }
    __ StoreSystemPointer(w14, 0, w15);
    __ AddPointerImm(w14, w14, kSystemPointerSize);
    TestPointerCondition(masm, counter, kWasmPointerOps.greater_than_signed, 0);
    __ BrIf(0);
    __ End();
  }
  __ End();
}

void PushMultipleTimes(MacroAssembler* masm, Register value, Register count) {
  DCHECK(!AreAliased(value, count, w15));
  TestPointerCondition(masm, count, kWasmPointerOps.greater_than_signed, 0);
  __ If(WasmValType::kVoid);
  __ Claim(count);
  __ Move(w15, kStackPointerRegister);
  __ Loop(WasmValType::kVoid);
  __ StoreSystemPointer(w15, 0, value);
  __ AddPointerImm(w15, w15, kSystemPointerSize);
  __ AddPointerImm(count, count, -1);
  TestPointerCondition(masm, count, kWasmPointerOps.greater_than_signed, 0);
  __ BrIf(0);
  __ End();
  __ End();
}

void AllocateSpaceAndShiftExistingArguments(MacroAssembler* masm,
                                            Register count, Register argc,
                                            Register pointer_to_new_space_out,
                                            Register old_sp, Register index) {
  DCHECK(!AreAliased(count, argc, pointer_to_new_space_out, old_sp, index, w14,
                     w15));
  __ Move(old_sp, kStackPointerRegister);
  __ Claim(count);
  __ Move(index, kStackPointerRegister);
  TestPointerCondition(masm, argc, kWasmPointerOps.greater_than_signed, 0);
  __ If(WasmValType::kVoid);
  __ PushRegisterLocal(index);
  __ PushRegisterLocal(old_sp);
  __ PushRegisterLocal(argc);
  __ PointerConst(kSystemPointerSizeLog2);
  __ emit_op(kWasmPointerOps.shl);
  __ MemoryCopy();
  __ End();
  CalcScaledAddress(masm, pointer_to_new_space_out, index, argc,
                    kSystemPointerSizeLog2);
}

void DropArgumentsAndPushNewReceiver(MacroAssembler* masm, Register argc,
                                     Register receiver) {
  CalcScaledAddress(masm, kStackPointerRegister, kStackPointerRegister, argc,
                    kSystemPointerSizeLog2);
  __ PushWord(receiver);
}

void EnterExitFrame(MacroAssembler* masm, StackFrame::Type frame_type,
                    Register extra_slot = no_reg) {
  __ EnterFrame(frame_type);
  __ PushImm32(0);
  if (extra_slot.is_valid()) __ PushWord(extra_slot);
  __ PushImm32(0);
  __ AddImm(w15, kStackPointerRegister, kPCOnStackSize);
  __ StoreWord(kFramePointerRegister, ExitFrameConstants::kSPOffset, w15);
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, kFramePointerRegister);
  StoreIsolateField(masm, IsolateFieldId::kContext, kContextRegister);
}

void LeaveExitFrame(MacroAssembler* masm) {
  LoadIsolateField(masm, kContextRegister, IsolateFieldId::kContext);
  __ Move(w14, 0);
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, w14);
  __ LeaveFrame(StackFrame::EXIT);
}

uint32_t CCallTypeIndex(int num_arguments,
                        std::optional<MachineType> return_type) {
  const uint32_t arity = static_cast<uint32_t>(num_arguments);
  DCHECK_LE(arity, wasm_builtin_abi::kMaxCCallArity);
  if (!return_type.has_value()) {
    return wasm_builtin_abi::I32VoidCallTypeIndex(arity);
  }
  if (*return_type == MachineType::Int64()) {
    DCHECK_EQ(3, num_arguments);
    return wasm_builtin_abi::kRuntimePairCallTypeIndex;
  }
  return wasm_builtin_abi::I32CallTypeIndex(arity);
}

void CallCFunction(MacroAssembler* masm, Register function, int num_arguments,
                   std::optional<MachineType> return_type,
                   std::optional<int> return_address = std::nullopt) {
  DCHECK(!AreAliased(function, w14));
  __ PushRegisterLocal(kStackPointerRegister);
  __ TeeRegisterLocal(w14);
  __ I32Const(-base::OS::ActivationFrameAlignment());
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(kStackPointerRegister);
  for (int index = 0; index < num_arguments; ++index) {
    __ PushRegisterLocal(kCArgRegs[index]);
  }
  __ PushRegisterLocal(function);
  __ CallCFunction(CCallTypeIndex(num_arguments, return_type));
  if (return_address.has_value()) {
    __ PatchCodeAddress(*return_address, __ pc_offset());
  }
  if (return_type == MachineType::Int64()) {
    __ PopResultToRegister(w15, MacroAssembler::kI64Bank);
    __ UnopBanked(kReturnRegister0, MacroAssembler::kI32Bank, w15,
                  MacroAssembler::kI64Bank, WasmByte::kI32WrapI64);
    __ PushRegisterLocal(w15, MacroAssembler::kI64Bank);
    __ I64Const(32);
    __ emit_op(WasmByte::kI64ShrU);
    __ emit_op(WasmByte::kI32WrapI64);
    __ PopResultToRegister(kReturnRegister1);
  } else if (return_type.has_value()) {
    __ PopResultToRegister(kReturnRegister0);
  }
  __ Move(kStackPointerRegister, w14);
}

void CallCFunctionFromExitFrame(MacroAssembler* masm, Register function,
                                int num_arguments,
                                std::optional<MachineType> return_type) {
  const int return_address = __ PushCodeAddress(0);
  __ PopResultToRegister(w15);
  __ StoreWord(kStackPointerRegister, 0, w15);
  CallCFunction(masm, function, num_arguments, return_type, return_address);
}

void ThrowIfException(MacroAssembler* masm) {
  TestRoot(masm, kReturnRegister0, RootIndex::kException);
  __ If(WasmValType::kVoid);
  __ Move(w14, 0);
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, w14);
  __ PublishCallerPCFromFrame();
  __ Throw(wasm_builtin_abi::kExceptionTagIndex);
  __ End();
}

#if V8_ENABLE_WEBASSEMBLY

constexpr Register kOldSPRegister = w8;
constexpr Register kSwitchFlagRegister = w9;

void SwitchToTheCentralStackIfNeeded(MacroAssembler* masm, Register argc_input,
                                     Register target_input,
                                     Register argv_input) {
  using ER = ExternalReference;

  __ Move(kSwitchFlagRegister, 0);
  __ Move(kOldSPRegister, kStackPointerRegister);

  Register on_central_stack_flag = w2;
  __ Load(on_central_stack_flag, kRootRegister,
          IsolateData::GetOffset(IsolateFieldId::kIsOnCentralStackFlag),
          WasmByte::kI32Load8U, 0);
  __ PushRegisterLocal(on_central_stack_flag);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);

  Register central_stack_sp = w6;
  Register switch_function = w15;
  DCHECK(!AreAliased(central_stack_sp, switch_function, argc_input, argv_input,
                     target_input, kOldSPRegister, kSwitchFlagRegister));
  __ PushWord(argc_input);
  __ PushWord(target_input);
  __ PushWord(argv_input);
  __ IndirectLoadExternalReference(kCArgRegs[0], ER::isolate_address());
  __ Move(kCArgRegs[1], kOldSPRegister);
  __ IndirectLoadExternalReference(switch_function,
                                   ER::wasm_switch_to_the_central_stack());
  CallCFunction(masm, switch_function, 2, MachineType::Pointer());
  __ Move(central_stack_sp, kReturnRegister0);
  __ PopWord(argv_input);
  __ PopWord(target_input);
  __ PopWord(argc_input);

  __ StoreWord(kFramePointerRegister, ExitFrameConstants::kSPOffset,
               central_stack_sp);
  __ SubImm(kStackPointerRegister, central_stack_sp, kPCOnStackSize);
  __ Move(kSwitchFlagRegister, 1);
  __ End();
}

void SwitchFromTheCentralStackIfNeeded(MacroAssembler* masm) {
  using ER = ExternalReference;

  __ PushRegisterLocal(kSwitchFlagRegister);
  __ If(WasmValType::kVoid);
  Register switch_function = w15;
  __ PushWord(kReturnRegister0);
  __ PushWord(kReturnRegister1);
  __ IndirectLoadExternalReference(kCArgRegs[0], ER::isolate_address());
  __ IndirectLoadExternalReference(switch_function,
                                   ER::wasm_switch_from_the_central_stack());
  CallCFunction(masm, switch_function, 1, std::nullopt);
  __ PopWord(kReturnRegister1);
  __ PopWord(kReturnRegister0);
  __ Move(kStackPointerRegister, kOldSPRegister);
  __ End();
}

#endif

void CallCBuiltinAndLeaveExitFrame(MacroAssembler* masm, int result_size,
                                   bool switch_to_central_stack = false) {
  static_assert(kCArgRegs[0] == kRuntimeCallArgCountRegister);
  __ Move(kCArgRegs[1], kRuntimeCallArgvRegister);
  __ IndirectLoadExternalReference(kCArgRegs[2],
                                   ExternalReference::isolate_address());
  if (result_size == 1) {
    CallCFunctionFromExitFrame(masm, kRuntimeCallFunctionRegister, 3,
                               MachineType::Pointer());
  } else {
    DCHECK_EQ(2, result_size);
    CallCFunctionFromExitFrame(masm, kRuntimeCallFunctionRegister, 3,
                               MachineType::Int64());
  }
  ThrowIfException(masm);
#if V8_ENABLE_WEBASSEMBLY
  if (switch_to_central_stack) SwitchFromTheCentralStackIfNeeded(masm);
#endif
  if (result_size == 2) {
    __ PushRegisterLocal(kReturnRegister1);
    __ GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  }
  LeaveExitFrame(masm);
}

void DropArguments(MacroAssembler* masm, Register count) {
  CalcScaledAddress(masm, kStackPointerRegister, kStackPointerRegister, count,
                    kSystemPointerSizeLog2);
}

void LoadEntrypointAndParameterCountFromJSDispatchTable(
    MacroAssembler* masm, Register entrypoint, Register parameter_count,
    Register dispatch_handle) {
  DCHECK(!AreAliased(entrypoint, parameter_count, dispatch_handle, w15));
  static_assert(kJSDispatchHandleShift == 0);
  LoadIsolateField(masm, w15, IsolateFieldId::kJSDispatchTable);
  __ PushRegisterLocal(dispatch_handle);
  __ I32Const(kJSDispatchTableEntrySizeLog2);
  __ emit_op(WasmByte::kI32Shl);
  __ PushRegisterLocal(w15);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(w15);
  __ LoadWord(entrypoint, w15, JSDispatchEntry::kEntrypointOffset);
  __ Load(parameter_count, w15, JSDispatchEntry::kParameterCountOffset,
          WasmByte::kI32Load16U, 1);
}

void InvokePrologue(MacroAssembler* masm, Register formal_parameter_count) {
  Register extra_argument_count = formal_parameter_count;
  __ Sub(extra_argument_count, formal_parameter_count,
         kJavaScriptCallArgCountRegister);
  TestCondition(masm, extra_argument_count, WasmByte::kI32GtS, 0);
  __ If(WasmValType::kVoid);
  StackOverflowCheck(masm, extra_argument_count);
  AllocateSpaceAndShiftExistingArguments(
      masm, extra_argument_count, kJavaScriptCallArgCountRegister, w7, w1, w2);
  __ LoadRoot(w1, RootIndex::kUndefinedValue);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, extra_argument_count, WasmByte::kI32LeS, 0);
  __ BrIf(1);
  __ StoreWord(w7, 0, w1);
  __ AddImm(w7, w7, kSystemPointerSize);
  __ SubImm(extra_argument_count, extra_argument_count, 1);
  __ Br(0);
  __ End();
  __ End();
  __ End();
}

void CallDebugOnFunctionCall(MacroAssembler* masm, Register new_target) {
  __ LoadWord(w5, kStackPointerRegister, 0);
  __ EnterFrame(StackFrame::INTERNAL);
  __ SmiTag(kJavaScriptCallArgCountRegister);
  __ PushWord(kJavaScriptCallArgCountRegister);
  __ PushWord(kContextRegister);
  if (new_target.is_valid()) __ PushWord(new_target);
  __ PushWord(kJSFunctionRegister);
  __ PushWord(kJSFunctionRegister);
  __ PushWord(w5);
  CallRuntime(masm, Runtime::kDebugOnFunctionCall, 2);
  __ PopWord(kJSFunctionRegister);
  if (new_target.is_valid()) __ PopWord(new_target);
  __ PopWord(kContextRegister);
  __ PopWord(kJavaScriptCallArgCountRegister);
  __ SmiUntag(kJavaScriptCallArgCountRegister);
  __ LeaveFrame(StackFrame::INTERNAL);
}

void InvokeFunctionCode(MacroAssembler* masm, Register new_target,
                        InvokeType type) {
  DCHECK(new_target == no_reg ||
         new_target == kJavaScriptCallNewTargetRegister);
  __ IndirectLoadExternalReference(
      w5,
      ExternalReference::debug_hook_on_function_call_address(masm->isolate()));
  __ Load(w5, w5, 0, WasmByte::kI32Load8S, 0);
  __ PushRegisterLocal(w5);
  __ If(WasmValType::kVoid);
  CallDebugOnFunctionCall(masm, new_target);
  __ End();
  if (!new_target.is_valid()) {
    __ LoadRoot(kJavaScriptCallNewTargetRegister, RootIndex::kUndefinedValue);
  }
  __ LoadWord(w5, kJSFunctionRegister,
              offsetof(JSFunction, dispatch_handle_) - kHeapObjectTag);
  LoadEntrypointAndParameterCountFromJSDispatchTable(
      masm, kJavaScriptCallCodeStartRegister, w6, w5);
  InvokePrologue(masm, w6);
  if (type == InvokeType::kCall) {
    const int return_address = __ PublishReturnAddress();
    __ CallEntryFast(kJavaScriptCallCodeStartRegister, /*js_call=*/true);
    __ BindReturnAddress(return_address);
    __ PopResultToRegister(kReturnRegister0);
  } else {
    __ TailCallEntryFast(kJavaScriptCallCodeStartRegister, /*js_call=*/true);
  }
}

void InvokeFunctionWithNewTarget(MacroAssembler* masm, InvokeType type) {
  __ LoadTaggedField(kContextRegister, kJSFunctionRegister,
                     offsetof(JSFunction, context_));
  InvokeFunctionCode(masm, kJavaScriptCallNewTargetRegister, type);
}

void GenerateConstructResult(MacroAssembler* masm, int receiver_offset,
                             int context_offset) {
  __ Block(WasmValType::kVoid);
  TestRoot(masm, kReturnRegister0, RootIndex::kUndefinedValue);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ CheckSmi(kReturnRegister0);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ LoadMap(w5, kReturnRegister0);
  LoadInstanceType(masm, w5, w5);
  static_assert(LAST_JS_RECEIVER_TYPE == LAST_TYPE);
  TestCondition(masm, w5, WasmByte::kI32GeU, FIRST_JS_RECEIVER_TYPE);
  __ BrIf(2);
  __ End();
  __ End();
  __ LoadWord(kReturnRegister0, kFramePointerRegister, receiver_offset);
  TestRoot(masm, kReturnRegister0, RootIndex::kTheHoleValue);
  __ If(WasmValType::kVoid);
  __ LoadWord(kContextRegister, kFramePointerRegister, context_offset);
  CallRuntime(masm, Runtime::kThrowConstructorReturnedNonObject, 0);
  __ Trap();
  __ End();
  __ End();
}

void ConstructStubGenericAfterReceiver(MacroAssembler* masm) {
  __ PopWord(kJavaScriptCallNewTargetRegister);
  __ PushWord(kReturnRegister0);
  __ Move(w7, kReturnRegister0);
  __ LoadWord(kJSFunctionRegister, kFramePointerRegister,
              ConstructFrameConstants::kConstructorOffset);
  __ LoadWord(kJavaScriptCallArgCountRegister, kFramePointerRegister,
              ConstructFrameConstants::kLengthOffset);
  StackOverflowCheck(masm, kJavaScriptCallArgCountRegister, true);
  __ AddImm(w5, kFramePointerRegister,
            StandardFrameConstants::kCallerSPOffset + kSystemPointerSize);
  __ SubImm(w6, kJavaScriptCallArgCountRegister, kJSArgcReceiverSlots);
  PushArray(masm, w5, w6, w1, PushArrayOrder::kNormal);
  __ PushWord(w7);
  InvokeFunctionWithNewTarget(masm, InvokeType::kCall);

  GenerateConstructResult(
      masm, ConstructFrameConstants::kNewTargetOrImplicitReceiverOffset,
      ConstructFrameConstants::kContextOffset);
  __ LoadWord(w5, kFramePointerRegister,
              ConstructFrameConstants::kLengthOffset);
  __ LeaveFrame(StackFrame::CONSTRUCT);
  DropArguments(masm, w5);
}

void FastConstructAfterInvoke(MacroAssembler* masm) {
  GenerateConstructResult(masm,
                          FastConstructFrameConstants::kImplicitReceiverOffset,
                          FastConstructFrameConstants::kContextOffset);
  __ LeaveFrame(StackFrame::FAST_CONSTRUCT);
}

}  // namespace

void Builtins::Generate_Adaptor(MacroAssembler* masm,
                                int formal_parameter_count, Address address) {
  __ CodeEntry();
  if (formal_parameter_count > JSParameterCount(0)) {
    TestCondition(masm, kJavaScriptCallArgCountRegister, WasmByte::kI32LtS,
                  formal_parameter_count);
    __ If(WasmValType::kVoid);
    __ Move(kJavaScriptCallArgCountRegister, formal_parameter_count);
    __ End();
  }
  __ AddImm(kJavaScriptCallArgCountRegister, kJavaScriptCallArgCountRegister,
            BuiltinExitFrameConstants::kNumExtraArgs);
  __ Move(w7, kJavaScriptCallArgCountRegister);
  __ Move(w1, kJavaScriptCallArgCountRegister);
  __ SmiTag(w1);
  static_assert(BuiltinExitFrameConstants::kNewTargetIndex == 0);
  static_assert(BuiltinExitFrameConstants::kTargetIndex == 1);
  static_assert(BuiltinExitFrameConstants::kArgcIndex == 2);
  __ PushWord(w1);
  __ PushWord(kJSFunctionRegister);
  __ PushWord(kJavaScriptCallNewTargetRegister);
  EnterExitFrame(masm, StackFrame::BUILTIN_EXIT);
  CalcScaledAddress(masm, kRuntimeCallArgvRegister, kFramePointerRegister,
                    kJavaScriptCallArgCountRegister, kSystemPointerSizeLog2);
  __ AddImm(
      kRuntimeCallArgvRegister, kRuntimeCallArgvRegister,
      BuiltinExitFrameConstants::kArgumentsArrayOffset - kSystemPointerSize);
  __ IndirectLoadExternalReference(kRuntimeCallFunctionRegister,
                                   ExternalReference::Create(address));
  CallCBuiltinAndLeaveExitFrame(masm, 1);
  DropArguments(masm, w7);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_JSConstructStubGeneric(MacroAssembler* masm) {
  __ EnterFrame(StackFrame::CONSTRUCT);
  __ PushWord(kContextRegister);
  __ PushWord(kJavaScriptCallArgCountRegister);
  __ PushWord(kJSFunctionRegister);
  __ LoadRoot(w5, RootIndex::kUndefinedValue);
  __ PushWord(w5);
  __ PushWord(kJavaScriptCallNewTargetRegister);

  LoadSharedFunctionInfoFlags(masm, w5, kJSFunctionRegister);
  DecodeField<SharedFunctionInfo::FunctionKindBits>(masm, w5);
  TestInRange(masm, w5,
              static_cast<int32_t>(FunctionKind::kDefaultDerivedConstructor),
              static_cast<int32_t>(FunctionKind::kDerivedConstructor));
  __ If(WasmValType::kVoid);
  __ LoadRoot(kReturnRegister0, RootIndex::kTheHoleValue);
  __ Else();
  static_assert(FastNewObjectDescriptor::TargetRegister() ==
                kJSFunctionRegister);
  static_assert(FastNewObjectDescriptor::NewTargetRegister() ==
                kJavaScriptCallNewTargetRegister);
  CallBuiltin(masm, Builtin::kFastNewObject);
  __ End();

#ifndef V8_JITLESS
  masm->isolate()->heap()->SetConstructStubCreateDeoptPCOffset(
      masm->pc_offset());
#endif
  ConstructStubGenericAfterReceiver(masm);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_JSBuiltinsConstructStub(MacroAssembler* masm) {
  StackOverflowCheck(masm, kJavaScriptCallArgCountRegister);
  __ EnterFrame(StackFrame::CONSTRUCT);
  __ PushWord(kContextRegister);
  __ PushWord(kJavaScriptCallArgCountRegister);
  __ AddImm(w5, kFramePointerRegister,
            StandardFrameConstants::kCallerSPOffset + kSystemPointerSize);
  __ SubImm(w6, kJavaScriptCallArgCountRegister, kJSArgcReceiverSlots);
  PushArray(masm, w5, w6, w1, PushArrayOrder::kNormal);
  __ LoadRoot(w5, RootIndex::kTheHoleValue);
  __ PushWord(w5);
  InvokeFunctionWithNewTarget(masm, InvokeType::kCall);
  __ LoadWord(w5, kFramePointerRegister,
              ConstructFrameConstants::kLengthOffset);
  __ LeaveFrame(StackFrame::CONSTRUCT);
  DropArguments(masm, w5);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_ResumeGeneratorTrampoline(MacroAssembler* masm) {
  Register generator = w2;
  __ Move(generator, w1);
  __ EmitRecordWriteField(generator,
                          offsetof(JSGeneratorObject, input_or_debug_pos_), w0);
  __ LoadTaggedField(kJSFunctionRegister, generator,
                     offsetof(JSGeneratorObject, function_));
  __ LoadTaggedField(kContextRegister, kJSFunctionRegister,
                     offsetof(JSFunction, context_));

  auto prepare_step = [&](Runtime::FunctionId function) {
    __ EnterFrame(StackFrame::INTERNAL);
    __ PushWord(generator);
    if (function == Runtime::kDebugOnFunctionCall) {
      __ PushWord(kJSFunctionRegister);
      __ LoadRoot(w5, RootIndex::kTheHoleValue);
      __ PushWord(w5);
      CallRuntime(masm, function, 2);
    } else {
      CallRuntime(masm, function, 0);
    }
    __ PopWord(generator);
    __ LeaveFrame(StackFrame::INTERNAL);
    __ LoadTaggedField(kJSFunctionRegister, generator,
                       offsetof(JSGeneratorObject, function_));
    __ LoadTaggedField(kContextRegister, kJSFunctionRegister,
                       offsetof(JSFunction, context_));
  };
  __ IndirectLoadExternalReference(
      w5,
      ExternalReference::debug_hook_on_function_call_address(masm->isolate()));
  __ Load(w5, w5, 0, WasmByte::kI32Load8S, 0);
  __ PushRegisterLocal(w5);
  __ If(WasmValType::kVoid);
  prepare_step(Runtime::kDebugOnFunctionCall);
  __ Else();
  __ IndirectLoadExternalReference(
      w5,
      ExternalReference::debug_suspended_generator_address(masm->isolate()));
  __ LoadWord(w5, w5, 0);
  TestCondition(masm, w5, WasmByte::kI32Eq, generator);
  __ If(WasmValType::kVoid);
  prepare_step(Runtime::kDebugPrepareStepInSuspendedGenerator);
  __ End();
  __ End();

  __ LoadWord(w5, kJSFunctionRegister,
              offsetof(JSFunction, dispatch_handle_) - kHeapObjectTag);
  LoadEntrypointAndParameterCountFromJSDispatchTable(
      masm, kJavaScriptCallCodeStartRegister, kJavaScriptCallArgCountRegister,
      w5);
  static_assert(kDontAdaptArgumentsSentinel < JSParameterCount(0));
  TestCondition(masm, kJavaScriptCallArgCountRegister, WasmByte::kI32LtS,
                JSParameterCount(0));
  __ If(WasmValType::kVoid);
  __ Move(kJavaScriptCallArgCountRegister, JSParameterCount(0));
  __ End();
  StackOverflowCheck(masm, kJavaScriptCallArgCountRegister);

  __ LoadTaggedField(w5, generator,
                     offsetof(JSGeneratorObject, parameters_and_registers_));
  __ AddImm(w5, w5, OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  __ SubImm(w6, kJavaScriptCallArgCountRegister, kJSArgcReceiverSlots);
  PushArray(masm, w5, w6, w7, PushArrayOrder::kNormal);
  __ LoadTaggedField(w5, generator, offsetof(JSGeneratorObject, receiver_));
  __ PushWord(w5);

  __ Move(kJavaScriptCallNewTargetRegister, generator);
  __ PushUniformBuiltinArgs();
  __ TailCall(kJavaScriptCallCodeStartRegister);
}

void Builtins::Generate_ConstructedNonConstructable(MacroAssembler* masm) {
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(kJSFunctionRegister);
  CallRuntime(masm, Runtime::kThrowConstructedNonConstructable, 1);
  __ Trap();
}

namespace {

void Generate_JSEntryVariant(MacroAssembler* masm, StackFrame::Type type,
                             Builtin entry_trampoline) {
  __ Move(kRootRegister, w0);
  __ I32Const(0);
  __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ EnterFrame(type);
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostEntrySize);
  LoadIsolateField(masm, w10, IsolateFieldId::kContext);
  __ PushWord(w10);
  static_assert(EntryFrameConstants::kNextExitFrameFPOffset ==
                -3 * kSystemPointerSize);

  LoadIsolateField(masm, w10, IsolateFieldId::kCEntryFP);
  __ PushWord(w10);
  LoadIsolateField(masm, w10, IsolateFieldId::kFastCCallCallerFP);
  __ PushWord(w10);
  LoadIsolateField(masm, w10, IsolateFieldId::kFastCCallCallerPC);
  __ PushWord(w10);
  __ Move(w10, 0);
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, w10);
  StoreIsolateField(masm, IsolateFieldId::kFastCCallCallerFP, w10);
  StoreIsolateField(masm, IsolateFieldId::kFastCCallCallerPC, w10);

  LoadIsolateField(masm, w10, IsolateFieldId::kJSEntrySP);
  __ PushRegisterLocal(w10);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  StoreIsolateField(masm, IsolateFieldId::kJSEntrySP, kFramePointerRegister);
  __ PushImm32(StackFrame::OUTERMOST_JSENTRY_FRAME);
  __ Else();
  __ PushImm32(StackFrame::INNER_JSENTRY_FRAME);
  __ End();

  static_assert(StackHandlerConstants::kSize == 2 * kSystemPointerSize);
  static_assert(StackHandlerConstants::kNextOffset == 0);
  __ PushImm32(0);
  LoadIsolateField(masm, w10, IsolateFieldId::kHandler);
  __ PushWord(w10);
  StoreIsolateField(masm, IsolateFieldId::kHandler, kStackPointerRegister);

  masm->isolate()->builtins()->SetJSEntryHandlerOffset(masm->pc_offset());

  Register handler_sp = w8;
  __ Move(handler_sp, kStackPointerRegister);
  __ SaveHostStackUsed();
  __ Block(WasmValType::kVoid);
  __ Block(WasmValType::kVoid);
  __ TryTable(WasmValType::kVoid, Assembler::CatchKind::kCatch,
              wasm_builtin_abi::kExceptionTagIndex, 0);
  CallBuiltin(masm, entry_trampoline);
  __ End();
  __ Br(1);
  __ End();
  __ Move(kStackPointerRegister, handler_sp);
  __ RestoreHostStackUsed();
  __ LoadRoot(kReturnRegister0, RootIndex::kException);
  __ End();
  __ AssertHostStackUsedRestored();

  __ PopWord(w10);
  StoreIsolateField(masm, IsolateFieldId::kHandler, w10);
  __ AddImm(kStackPointerRegister, kStackPointerRegister,
            StackHandlerConstants::kSize - kSystemPointerSize);

  __ PopWord(w10);
  TestCondition(masm, w10, WasmByte::kI32Eq,
                StackFrame::OUTERMOST_JSENTRY_FRAME);
  __ If(WasmValType::kVoid);
  __ Move(w10, 0);
  StoreIsolateField(masm, IsolateFieldId::kJSEntrySP, w10);
  __ End();

  __ LoadWord(w10, kFramePointerRegister,
              EntryFrameConstants::kNextExitFrameFPOffset);
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, w10);
  __ LoadWord(w10, kFramePointerRegister,
              EntryFrameConstants::kNextFastCallFrameFPOffset);
  StoreIsolateField(masm, IsolateFieldId::kFastCCallCallerFP, w10);
  __ LoadWord(w10, kFramePointerRegister,
              EntryFrameConstants::kNextFastCallFramePCOffset);
  StoreIsolateField(masm, IsolateFieldId::kFastCCallCallerPC, w10);

  __ AdjustHostStackUsed(
      -static_cast<int32_t>(wasm_builtin_abi::kHostEntrySize));
  __ LeaveFrame(type);
  __ PushRegisterLocal(kReturnRegister0);
}

}  // namespace

void Builtins::Generate_JSEntry(MacroAssembler* masm) {
  Generate_JSEntryVariant(masm, StackFrame::ENTRY, Builtin::kJSEntryTrampoline);
}

void Builtins::Generate_JSConstructEntry(MacroAssembler* masm) {
  Generate_JSEntryVariant(masm, StackFrame::CONSTRUCT_ENTRY,
                          Builtin::kJSConstructEntryTrampoline);
}

void Builtins::Generate_JSRunMicrotasksEntry(MacroAssembler* masm) {
  Generate_JSEntryVariant(masm, StackFrame::ENTRY,
                          Builtin::kRunMicrotasksTrampoline);
}

static void Generate_JSEntryTrampolineHelper(MacroAssembler* masm,
                                             bool is_construct) {
  Register new_target = w1;
  Register function = w2;
  Register receiver = w3;
  Register argc = w4;
  Register argv = w5;

  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(function);
  __ Move(kJavaScriptCallArgCountRegister, argc);
  LoadIsolateField(masm, kContextRegister, IsolateFieldId::kContext);
  StackOverflowCheck(masm, kJavaScriptCallArgCountRegister, true);
  __ SubImm(w6, kJavaScriptCallArgCountRegister, kJSArgcReceiverSlots);
  PushArray(masm, argv, w6, w7, PushArrayOrder::kNormal,
            ArgumentsElementType::kHandle);
  __ PushWord(receiver);

  if (is_construct) {
    __ Move(kJavaScriptCallNewTargetRegister, new_target);
  }
  __ Move(kJSFunctionRegister, function);
  CallBuiltin(masm, is_construct ? Builtin::kConstruct : Builtins::Call());
  __ LeaveFrame(StackFrame::INTERNAL);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_JSEntryTrampoline(MacroAssembler* masm) {
  Generate_JSEntryTrampolineHelper(masm, false);
}

void Builtins::Generate_JSConstructEntryTrampoline(MacroAssembler* masm) {
  Generate_JSEntryTrampolineHelper(masm, true);
}

void Builtins::Generate_RunMicrotasksTrampoline(MacroAssembler* masm) {
  __ Move(RunMicrotasksDescriptor::MicrotaskQueueRegister(), w1);
  TailCallBuiltin(masm, Builtin::kRunMicrotasks);
}

namespace {

void AdvanceBytecodeOffsetOrReturn(MacroAssembler* masm, int return_depth) {
  Register bytecode = w1;
  Register bytecode_size_table = w2;
  Register original_bytecode_offset = w5;
  __ Move(original_bytecode_offset, kInterpreterBytecodeOffsetRegister);
  __ IndirectLoadExternalReference(
      bytecode_size_table, ExternalReference::bytecode_size_table_address());
  __ Add(bytecode, kInterpreterBytecodeArrayRegister,
         kInterpreterBytecodeOffsetRegister);
  __ Load(bytecode, bytecode, 0, WasmByte::kI32Load8U, 0);

  static_assert(0 == static_cast<int>(interpreter::Bytecode::kWide));
  static_assert(1 == static_cast<int>(interpreter::Bytecode::kExtraWide));
  static_assert(2 == static_cast<int>(interpreter::Bytecode::kDebugBreakWide));
  static_assert(3 ==
                static_cast<int>(interpreter::Bytecode::kDebugBreakExtraWide));
  TestCondition(masm, bytecode, WasmByte::kI32LeU, 3);
  __ If(WasmValType::kVoid);
  TestBits(masm, bytecode, 1);
  __ If(WasmValType::kVoid);
  __ AddImm(bytecode_size_table, bytecode_size_table,
            2 * kByteSize * interpreter::Bytecodes::kBytecodeCount);
  __ Else();
  __ AddImm(bytecode_size_table, bytecode_size_table,
            kByteSize * interpreter::Bytecodes::kBytecodeCount);
  __ End();
  __ AddImm(kInterpreterBytecodeOffsetRegister,
            kInterpreterBytecodeOffsetRegister, 1);
  __ Add(bytecode, kInterpreterBytecodeArrayRegister,
         kInterpreterBytecodeOffsetRegister);
  __ Load(bytecode, bytecode, 0, WasmByte::kI32Load8U, 0);
  __ End();

#define JUMP_IF_EQUAL(NAME)                                            \
  TestCondition(masm, bytecode, WasmByte::kI32Eq,                      \
                static_cast<int32_t>(interpreter::Bytecode::k##NAME)); \
  if (return_depth >= 0) {                                             \
    __ BrIf(static_cast<uint32_t>(return_depth));                      \
  } else {                                                             \
    __ If(WasmValType::kVoid);                                         \
    __ Trap();                                                         \
    __ End();                                                          \
  }
  RETURN_BYTECODE_LIST(JUMP_IF_EQUAL)
#undef JUMP_IF_EQUAL

  TestCondition(masm, bytecode, WasmByte::kI32Eq,
                static_cast<int32_t>(interpreter::Bytecode::kJumpLoop));
  __ If(WasmValType::kVoid);
  __ Move(kInterpreterBytecodeOffsetRegister, original_bytecode_offset);
  __ Else();
  __ Add(bytecode_size_table, bytecode_size_table, bytecode);
  __ Load(bytecode_size_table, bytecode_size_table, 0, WasmByte::kI32Load8U, 0);
  __ Add(kInterpreterBytecodeOffsetRegister, kInterpreterBytecodeOffsetRegister,
         bytecode_size_table);
  __ End();
}

void LeaveInterpreterFrame(MacroAssembler* masm, Register params_size,
                           Register actual_params_size) {
  __ LoadWord(params_size, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ Load(params_size, params_size,
          offsetof(BytecodeArray, parameter_size_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
  __ LoadWord(actual_params_size, kFramePointerRegister,
              StandardFrameConstants::kArgCOffset);
  TestCondition(masm, params_size, WasmByte::kI32LtS, actual_params_size);
  __ If(WasmValType::kVoid);
  __ Move(params_size, actual_params_size);
  __ End();
  __ LeaveFrame(StackFrame::INTERPRETED);
  DropArguments(masm, params_size);
}

void LoadBytecodeArrayAndOffsetFromFrame(MacroAssembler* masm) {
  __ LoadWord(kInterpreterBytecodeArrayRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ LoadWord(kInterpreterBytecodeOffsetRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeOffsetFromFp);
  __ SmiUntag(kInterpreterBytecodeOffsetRegister);
}

void GenerateInterpreterDispatch(MacroAssembler* masm) {
  __ SaveHostStackUsed();
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  __ Block(WasmValType::kVoid);
  __ Add(w5, kInterpreterBytecodeArrayRegister,
         kInterpreterBytecodeOffsetRegister);
  __ Load(w5, w5, 0, WasmByte::kI32Load8U, 0);
  CalcScaledAddress(masm, w5, kInterpreterDispatchTableRegister, w5,
                    kSystemPointerSizeLog2);
  __ LoadWord(kJavaScriptCallCodeStartRegister, w5, 0);
  __ TryTable(WasmValType::kVoid, Assembler::CatchKind::kCatch,
              wasm_builtin_abi::kExceptionTagIndex, 0);
  __ PushBytecodeHandlerArgs();
  __ CallBytecodeHandlerEntry(kJavaScriptCallCodeStartRegister);
  __ PopResultToRegister(kReturnRegister0);
  __ End();
  LoadBytecodeArrayAndOffsetFromFrame(masm);
  AdvanceBytecodeOffsetOrReturn(masm, 2);
  __ Br(1);
  __ End();

  __ LoadWord(w5, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ LoadWord(w5, w5, offsetof(BytecodeArray, frame_size_) - kHeapObjectTag);
  __ Sub(kStackPointerRegister, kFramePointerRegister, w5);
  __ SubImm(kStackPointerRegister, kStackPointerRegister,
            InterpreterFrameConstants::kFixedFrameSizeFromFp);
  __ RestoreHostStackUsed();
  __ LoadWord(kContextRegister, kFramePointerRegister,
              StandardFrameConstants::kContextOffset);
#ifndef V8_JITLESS
  LoadIsolateField(masm, w5, IsolateFieldId::kException);
  __ CheckSmi(w5);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ LoadMap(w2, w5);
  LoadInstanceType(masm, w2, w2);
  TestCondition(masm, w2, WasmByte::kI32Eq, CODE_TYPE);
  __ If(WasmValType::kVoid);
  __ LoadRoot(w2, RootIndex::kTheHoleValue);
  StoreIsolateField(masm, IsolateFieldId::kException, w2);
  __ LoadSystemPointer(kJavaScriptCallCodeStartRegister, w5,
                       Code::kInstructionStartOffset - kHeapObjectTag);
  __ LoadWord(kJSFunctionRegister, kFramePointerRegister,
              StandardFrameConstants::kFunctionOffset);
  __ GlobalGet(wasm_builtin_abi::kResumeSegmentGlobalIndex);
  __ If(WasmValType::kVoid);
  __ GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
  __ Else();
  __ LoadWord(kJavaScriptCallArgCountRegister, kFramePointerRegister,
              StandardFrameConstants::kArgCOffset);
  __ End();
  __ ReleaseHostFrame();
  __ PushUniformBuiltinArgs();
  __ TailCall(kJavaScriptCallCodeStartRegister);
  __ End();
  __ End();
#endif
  CallRuntime(masm, Runtime::kInterpreterFindExceptionHandler, 0);
  TestRoot(masm, kReturnRegister0, RootIndex::kTerminationException);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kRestartFrameTrampoline);
  __ End();
  LoadBytecodeArrayAndOffsetFromFrame(masm);
  __ Br(0);
  __ End();
  __ End();

  LeaveInterpreterFrame(masm, w5, w1);
  __ PushRegisterLocal(kReturnRegister0);
}

}  // namespace

void Builtins::Generate_InterpreterEntryTrampoline(
    MacroAssembler* masm, InterpreterEntryTrampolineMode) {
  Register closure = kJSFunctionRegister;
  Register feedback_cell = w1;
  Register feedback_vector = w2;
  Register sfi = w5;

  __ LoadTaggedField(sfi, closure, offsetof(JSFunction, shared_function_info_));
  __ Move(w14, 0);
  __ Store(sfi, offsetof(SharedFunctionInfo, age_) - kHeapObjectTag, w14,
           WasmByte::kI32Store16, 1);

  __ LoadTaggedField(kInterpreterBytecodeArrayRegister, sfi,
                     offsetof(SharedFunctionInfo, trusted_function_data_));
  __ CheckSmi(kInterpreterBytecodeArrayRegister);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kCompileLazy);
  __ End();
  __ LoadMap(w7, kInterpreterBytecodeArrayRegister);
  LoadInstanceType(masm, w7, w7);
  TestCondition(masm, w7, WasmByte::kI32Eq, INTERPRETER_DATA_TYPE);
  __ If(WasmValType::kVoid);
  __ LoadInterpreterDataBytecodeArray(kInterpreterBytecodeArrayRegister,
                                      kInterpreterBytecodeArrayRegister);
  __ LoadMap(w7, kInterpreterBytecodeArrayRegister);
  LoadInstanceType(masm, w7, w7);
  __ End();
#ifndef V8_JITLESS
  TestCondition(masm, w7, WasmByte::kI32Eq, CODE_TYPE);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ SmiTag(kJavaScriptCallArgCountRegister);
  __ PushWord(kContextRegister);
  __ PushWord(kJavaScriptCallTargetRegister);
  __ PushWord(kJavaScriptCallNewTargetRegister);
  __ PushWord(kJavaScriptCallArgCountRegister);
  __ PushWord(kJavaScriptCallTargetRegister);
  CallRuntime(masm, Runtime::kInstallBaselineCode, 1);
  __ PopWord(kJavaScriptCallArgCountRegister);
  __ PopWord(kJavaScriptCallNewTargetRegister);
  __ PopWord(kJavaScriptCallTargetRegister);
  __ PopWord(kContextRegister);
  __ SmiUntag(kJavaScriptCallArgCountRegister);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ LoadWord(w15, kJavaScriptCallTargetRegister,
              offsetof(JSFunction, dispatch_handle_) - kHeapObjectTag);
  __ LoadEntrypointFromJSDispatchTable(kJavaScriptCallCodeStartRegister, w15);
  __ PushUniformBuiltinArgs();
  __ TailCall(kJavaScriptCallCodeStartRegister);
  __ End();
#endif
  TestCondition(masm, w7, WasmByte::kI32Ne, BYTECODE_ARRAY_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kCompileLazy);
  __ End();

  __ LoadTaggedField(feedback_cell, closure,
                     offsetof(JSFunction, feedback_cell_));
  __ LoadTaggedField(feedback_vector, feedback_cell,
                     offsetof(FeedbackCell, value_));
  __ LoadMap(w7, feedback_vector);
  LoadInstanceType(masm, w7, w7);
  TestCondition(masm, w7, WasmByte::kI32Ne, FEEDBACK_VECTOR_TYPE);
  __ If(WasmValType::kVoid);
  __ LoadRoot(feedback_vector, RootIndex::kUndefinedValue);
#ifndef V8_JITLESS
  __ Else();
  __ Load(w7, feedback_vector,
          offsetof(FeedbackVector, osr_state_) - kHeapObjectTag,
          WasmByte::kI32Load8U, 0);
  __ PushRegisterLocal(w7);
  __ I32Const(~FeedbackVector::OsrUrgencyBits::kMask);
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(w7);
  __ Store(feedback_vector,
           offsetof(FeedbackVector, osr_state_) - kHeapObjectTag, w7,
           WasmByte::kI32Store8, 0);
  __ LoadWord(w7, feedback_vector,
              offsetof(FeedbackVector, invocation_count_) - kHeapObjectTag);
  __ AddImm(w7, w7, 1);
  __ StoreWord(feedback_vector,
               offsetof(FeedbackVector, invocation_count_) - kHeapObjectTag,
               w7);
#endif
  __ End();

  __ Prologue();
  __ PushRegisterLocal(kStackPointerRegister);
  __ I32Const(3 * kSystemPointerSize);
  __ emit_op(WasmByte::kI32Sub);
  __ TeeRegisterLocal(w15);
  __ PopResultToRegister(kStackPointerRegister);
  __ StoreWord(w15, 2 * kSystemPointerSize, kInterpreterBytecodeArrayRegister);
  __ PushRegisterLocal(w15);
  __ I32Const(
      static_cast<int32_t>(Smi::FromInt(BytecodeArray::kHeaderSize - kHeapObjectTag).ptr()));
  __ MemOp(WasmByte::kI32Store, 2, kSystemPointerSize);
  __ StoreWord(w15, 0, feedback_vector);

  __ LoadWord(w5, kInterpreterBytecodeArrayRegister,
              offsetof(BytecodeArray, frame_size_) - kHeapObjectTag);
  __ Load(w7, kInterpreterBytecodeArrayRegister,
          offsetof(BytecodeArray, max_arguments_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
  CalcScaledAddress(masm, w7, w5, w7, kSystemPointerSizeLog2);
  __ Sub(w7, w15, w7);
  LoadIsolateField(masm, w14, IsolateFieldId::kRealJsLimit);
  TestCondition(masm, w7, WasmByte::kI32LtU, w14);
  __ PushHostStackAvailable();
  __ emit_op(WasmByte::kI32Eqz);
  __ emit_op(WasmByte::kI32Or);
  __ If(WasmValType::kVoid);
  CallRuntime(masm, Runtime::kThrowStackOverflow, 0);
  __ Trap();
  __ End();

  __ LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kUndefinedValue);
  __ PushRegisterLocal(w5);
  __ I32Const(kSystemPointerSizeLog2);
  __ emit_op(WasmByte::kI32ShrU);
  __ PopResultToRegister(w5);
  PushMultipleTimes(masm, kInterpreterAccumulatorRegister, w5);

  __ LoadWord(
      w5, kInterpreterBytecodeArrayRegister,
      offsetof(BytecodeArray, incoming_new_target_or_generator_register_) -
          kHeapObjectTag);
  TestCondition(masm, w5, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  CalcScaledAddress(masm, w5, kFramePointerRegister, w5,
                    kSystemPointerSizeLog2);
  __ StoreWord(w5, 0, kJavaScriptCallNewTargetRegister);
  __ End();

  __ LoadWord(w5, feedback_cell,
              offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag);
  __ SmiUntagField(w7, kInterpreterBytecodeArrayRegister,
                   offsetof(BytecodeArray, length_));
  __ Sub(w5, w5, w7);
  __ StoreWord(feedback_cell,
               offsetof(FeedbackCell, interrupt_budget_) - kHeapObjectTag, w5);
  TestCondition(masm, w5, WasmByte::kI32LtS, 0);
  __ If(WasmValType::kVoid);
  __ PushWord(closure);
  CallRuntime(masm, Runtime::kBytecodeBudgetInterrupt_Ignition, 1);
  __ LoadWord(kInterpreterBytecodeArrayRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ End();

  LoadIsolateField(masm, w5, IsolateFieldId::kJsLimit);
  TestCondition(masm, kStackPointerRegister, WasmByte::kI32LtU, w5);
  __ If(WasmValType::kVoid);
  __ Move(w7, Smi::FromInt(BytecodeArray::kHeaderSize - kHeapObjectTag +
                           kFunctionEntryBytecodeOffset));
  __ StoreWord(kFramePointerRegister,
               InterpreterFrameConstants::kBytecodeOffsetFromFp, w7);
  CallRuntime(masm, Runtime::kStackGuard, 0);
  __ LoadWord(kInterpreterBytecodeArrayRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ Move(w7, Smi::FromInt(BytecodeArray::kHeaderSize - kHeapObjectTag));
  __ StoreWord(kFramePointerRegister,
               InterpreterFrameConstants::kBytecodeOffsetFromFp, w7);
  __ End();

  __ LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kUndefinedValue);
  __ IndirectLoadExternalReference(
      kInterpreterDispatchTableRegister,
      ExternalReference::interpreter_dispatch_table_address(masm->isolate()));
  __ Move(kInterpreterBytecodeOffsetRegister,
          BytecodeArray::kHeaderSize - kHeapObjectTag);
  GenerateInterpreterDispatch(masm);
}

namespace {

void GenerateInterpreterPushArgs(MacroAssembler* masm, Register num_args,
                                 Register start_address, Register scratch) {
  __ SubImm(scratch, num_args, 1);
  ShiftLeft(masm, scratch, scratch, kSystemPointerSizeLog2);
  __ Sub(start_address, start_address, scratch);
  PushArray(masm, start_address, num_args, scratch, PushArrayOrder::kReverse);
}

}  // namespace

void Builtins::Generate_InterpreterPushArgsThenCallImpl(
    MacroAssembler* masm, ConvertReceiverMode receiver_mode,
    InterpreterPushArgsMode mode) {
  DCHECK(mode != InterpreterPushArgsMode::kArrayFunction);
  Register argc = kJavaScriptCallArgCountRegister;
  Register start_address = w2;
  Register num_args = w5;

  if (mode == InterpreterPushArgsMode::kWithFinalSpread) {
    __ SubImm(argc, argc, 1);
  }
  if (receiver_mode == ConvertReceiverMode::kNullOrUndefined) {
    __ SubImm(num_args, argc, kJSArgcReceiverSlots);
  } else {
    __ Move(num_args, argc);
  }
  StackOverflowCheck(masm, num_args);
  GenerateInterpreterPushArgs(masm, num_args, start_address, w6);
  if (receiver_mode == ConvertReceiverMode::kNullOrUndefined) {
    __ LoadRoot(w6, RootIndex::kUndefinedValue);
    __ PushWord(w6);
  }

  if (mode == InterpreterPushArgsMode::kWithFinalSpread) {
    __ LoadWord(w2, start_address, -kSystemPointerSize);
    TailCallBuiltin(masm, Builtin::kCallWithSpread);
  } else {
    TailCallBuiltin(masm, Builtins::Call(receiver_mode));
  }
}

void Builtins::Generate_InterpreterPushArgsThenConstructImpl(
    MacroAssembler* masm, InterpreterPushArgsMode mode) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register start_address = w5;
  Register allocation_site = w2;

  StackOverflowCheck(masm, argc);
  if (mode == InterpreterPushArgsMode::kWithFinalSpread) {
    __ SubImm(argc, argc, 1);
  }
  __ SubImm(w6, argc, kJSArgcReceiverSlots);
  GenerateInterpreterPushArgs(masm, w6, start_address, w7);
  __ PushImm32(0);

  if (mode == InterpreterPushArgsMode::kWithFinalSpread) {
    __ LoadWord(w2, start_address, -kSystemPointerSize);
  }

  if (mode == InterpreterPushArgsMode::kArrayFunction) {
    __ Move(kJavaScriptCallExtraArg1Register, allocation_site);
    TailCallBuiltin(masm, Builtin::kArrayConstructorImpl);
  } else {
    TailCallBuiltin(masm, mode == InterpreterPushArgsMode::kWithFinalSpread
                              ? Builtin::kConstructWithSpread
                              : Builtin::kConstruct);
  }
}

void Builtins::Generate_ConstructForwardAllArgsImpl(
    MacroAssembler* masm, ForwardWhichFrame which_frame) {
  Register frame = w5;
  switch (which_frame) {
    case ForwardWhichFrame::kCurrentFrame:
      __ Move(frame, kFramePointerRegister);
      break;
    case ForwardWhichFrame::kParentFrame:
      __ LoadWord(frame, kFramePointerRegister,
                  StandardFrameConstants::kCallerFPOffset);
      break;
  }
  __ LoadWord(kJavaScriptCallArgCountRegister, frame,
              StandardFrameConstants::kArgCOffset);
  StackOverflowCheck(masm, kJavaScriptCallArgCountRegister);
  __ AddImm(frame, frame,
            (StandardFrameConstants::kFixedSlotCountAboveFp + 1) *
                kSystemPointerSize);
  __ SubImm(w6, kJavaScriptCallArgCountRegister, kJSArgcReceiverSlots);
  PushArray(masm, frame, w6, w7, PushArrayOrder::kNormal);
  __ PushImm32(0);
  TailCallBuiltin(masm, Builtin::kConstruct);
}

void Builtins::Generate_InterpreterPushArgsThenFastConstructFunction(
    MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register start_address = w5;
  Register constructor = kJSFunctionRegister;

  __ LoadMap(w6, constructor);
  LoadMapBitField(masm, w6, w6);
  TestBits(masm, w6, Map::Bits1::IsConstructorBit::kMask);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructedNonConstructable);
  __ End();

  StackOverflowCheck(masm, argc);
  __ EnterFrame(StackFrame::FAST_CONSTRUCT);
  __ LoadRoot(w2, RootIndex::kTheHoleValue);
  __ PushWord(kContextRegister);
  __ PushWord(w2);
  __ SubImm(w6, argc, kJSArgcReceiverSlots);
  GenerateInterpreterPushArgs(masm, w6, start_address, w7);
  __ PushWord(w2);

  LoadSharedFunctionInfoFlags(masm, w2, constructor);
  TestBits(masm, w2, SharedFunctionInfo::ConstructAsBuiltinBit::kMask);
  __ If(WasmValType::kVoid);
  InvokeFunctionWithNewTarget(masm, InvokeType::kCall);
  __ LeaveFrame(StackFrame::FAST_CONSTRUCT);
  __ PushRegisterLocal(kReturnRegister0);
  __ Return();
  __ End();

  DecodeField<SharedFunctionInfo::FunctionKindBits>(masm, w2);
  TestInRange(masm, w2,
              static_cast<int32_t>(FunctionKind::kDefaultDerivedConstructor),
              static_cast<int32_t>(FunctionKind::kDerivedConstructor));
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ SmiTag(argc);
  __ PushWord(argc);
  __ PushWord(constructor);
  __ PushWord(kJavaScriptCallNewTargetRegister);
  CallBuiltin(masm, Builtin::kFastNewObject);
  __ Move(w2, kReturnRegister0);
  __ PopWord(kJavaScriptCallNewTargetRegister);
  __ PopWord(constructor);
  __ PopWord(argc);
  __ SmiUntag(argc);
  __ StoreWord(kStackPointerRegister, 0, w2);
  __ StoreWord(kFramePointerRegister,
               FastConstructFrameConstants::kImplicitReceiverOffset, w2);
  __ End();

  InvokeFunctionWithNewTarget(masm, InvokeType::kCall);
#ifndef V8_JITLESS
  masm->isolate()->heap()->SetConstructStubInvokeDeoptPCOffset(
      masm->pc_offset());
#endif
  FastConstructAfterInvoke(masm);
  __ PushRegisterLocal(kReturnRegister0);
}

namespace {

void Generate_InterpreterEnterBytecode(MacroAssembler* masm) {
  __ IndirectLoadExternalReference(
      kInterpreterDispatchTableRegister,
      ExternalReference::interpreter_dispatch_table_address(masm->isolate()));
  GenerateInterpreterDispatch(masm);
}

}  // namespace

void Builtins::Generate_InterpreterEnterAtNextBytecode(MacroAssembler* masm) {
  LoadBytecodeArrayAndOffsetFromFrame(masm);
  TestCondition(masm, kInterpreterBytecodeOffsetRegister, WasmByte::kI32Eq,
                BytecodeArray::kHeaderSize - kHeapObjectTag +
                    kFunctionEntryBytecodeOffset);
  __ If(WasmValType::kVoid);
  __ Move(kInterpreterBytecodeOffsetRegister,
          BytecodeArray::kHeaderSize - kHeapObjectTag);
  __ Else();
  AdvanceBytecodeOffsetOrReturn(masm, -1);
  __ End();
  __ Move(w5, kInterpreterBytecodeOffsetRegister);
  __ SmiTag(w5);
  __ StoreWord(kFramePointerRegister,
               InterpreterFrameConstants::kBytecodeOffsetFromFp, w5);
  Generate_InterpreterEnterBytecode(masm);
}

void Builtins::Generate_InterpreterEnterAtBytecode(MacroAssembler* masm) {
  LoadBytecodeArrayAndOffsetFromFrame(masm);
  Generate_InterpreterEnterBytecode(masm);
}

namespace {

void Generate_ContinueToBuiltinHelper(MacroAssembler* masm,
                                      bool javascript_builtin,
                                      bool with_result) {
#ifdef V8_JITLESS
  __ Trap();
#else
  const RegisterConfiguration* config = RegisterConfiguration::Default();
  const int allocatable_register_count =
      config->num_allocatable_general_registers();
  const Register result = w14;
  if (with_result) {
    if (javascript_builtin) {
      __ Move(result, kReturnRegister0);
    } else {
      __ StoreWord(kStackPointerRegister,
                   allocatable_register_count * kSystemPointerSize +
                       BuiltinContinuationFrameConstants::kFixedFrameSize,
                   kReturnRegister0);
    }
  }
  for (int i = allocatable_register_count - 1; i >= 0; --i) {
    const Register reg =
        Register::from_code(config->GetAllocatableGeneralCode(i));
    __ PopWord(reg);
    if (javascript_builtin && reg == kJavaScriptCallArgCountRegister) {
      __ SmiUntag(reg);
    }
  }
  if (with_result && javascript_builtin) {
    CalcScaledAddress(masm, w15, kStackPointerRegister,
                      kJavaScriptCallArgCountRegister, kSystemPointerSizeLog2);
    __ StoreWord(w15,
                 BuiltinContinuationFrameConstants::kFixedFrameSize -
                     kJSArgcReceiverSlots * kSystemPointerSize,
                 result);
  }
  const Register frame = w14;
  __ AddImm(frame, kStackPointerRegister,
            BuiltinContinuationFrameConstants::kFixedFrameSizeFromFp);
  static_assert(kSmiTagSize == 1 && kSmiShiftSize == 0);
  __ LoadWord(w15, frame,
              BuiltinContinuationFrameConstants::kBuiltinIndexOffset);
  ShiftLeft(masm, w15, w15, kSystemPointerSizeLog2 - kSmiTagSize);
  __ Add(w15, w15, kRootRegister);
  __ LoadSystemPointer(w15, w15, IsolateData::builtin_entry_table_offset());
  __ LoadSystemPointer(kFramePointerRegister, frame,
                       StandardFrameConstants::kCallerPCOffset);
  __ PushRegisterLocal(kFramePointerRegister);
  __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ AddImm(kStackPointerRegister, frame,
            StandardFrameConstants::kCallerSPOffset);
  __ LoadSystemPointer(kFramePointerRegister, frame,
                       StandardFrameConstants::kCallerFPOffset);
  __ PushUniformBuiltinArgs();
  __ TailCallBuiltinEntry(w15);
#endif
}

}  // namespace

void Builtins::Generate_ContinueToCodeStubBuiltin(MacroAssembler* masm) {
  Generate_ContinueToBuiltinHelper(masm, false, false);
}

void Builtins::Generate_ContinueToCodeStubBuiltinWithResult(
    MacroAssembler* masm) {
  Generate_ContinueToBuiltinHelper(masm, false, true);
}

void Builtins::Generate_ContinueToJavaScriptBuiltin(MacroAssembler* masm) {
  Generate_ContinueToBuiltinHelper(masm, true, false);
}

void Builtins::Generate_ContinueToJavaScriptBuiltinWithResult(
    MacroAssembler* masm) {
  Generate_ContinueToBuiltinHelper(masm, true, true);
}

void Builtins::Generate_NotifyDeoptimized(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  __ EnterFrame(StackFrame::INTERNAL);
  CallRuntime(masm, Runtime::kNotifyDeoptimized, 0);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ PopWord(kReturnRegister0);
  __ PushRegisterLocal(kReturnRegister0);
#endif
}

namespace {

#ifndef V8_JITLESS
void GenerateOnStackReplacement(MacroAssembler* masm) {
  using D = OnStackReplacementDescriptor;
  static_assert(D::kParameterCount == 2);
  static_assert(D::MaybeTargetCodeRegister() == kReturnRegister0);
  const Register maybe_target_code = D::MaybeTargetCodeRegister();
  const Register expected_param_count = D::ExpectedParameterCountRegister();
  DCHECK(!AreAliased(maybe_target_code, expected_param_count, w5, w14, w15));

  TestCondition(masm, maybe_target_code, WasmByte::kI32Eq, 0);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(expected_param_count);
  CallRuntime(masm, Runtime::kCompileOptimizedOSR, 0);
  __ PopWord(expected_param_count);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ End();

  TestCondition(masm, maybe_target_code, WasmByte::kI32Eq, 0);
  __ If(WasmValType::kVoid);
  __ Ret();
  __ End();

  __ IndirectLoadExternalReference(
      w5, ExternalReference::address_of_log_or_trace_osr());
  __ Load(w5, w5, 0, WasmByte::kI32Load8U, 0);
  TestCondition(masm, w5, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(maybe_target_code);
  __ PushWord(expected_param_count);
  CallRuntime(masm, Runtime::kLogOrTraceOptimizedOSREntry, 0);
  __ PopWord(expected_param_count);
  __ PopWord(maybe_target_code);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ End();

  if (v8_flags.debug_code) {
    __ Load(w5, maybe_target_code, Code::kOsrOffsetOffset - kHeapObjectTag,
            WasmByte::kI32Load, 2);
    TestCondition(masm, w5, WasmByte::kI32Eq, BytecodeOffset::None().ToInt());
    __ If(WasmValType::kVoid);
    __ Abort(AbortReason::kExpectedOsrCode);
    __ End();
    __ Load(w5, maybe_target_code, Code::kParameterCountOffset - kHeapObjectTag,
            WasmByte::kI32Load16U, 1);
    __ SmiUntag(expected_param_count);
    TestCondition(masm, w5, WasmByte::kI32Ne, expected_param_count);
    __ If(WasmValType::kVoid);
    __ Abort(AbortReason::kOsrUnexpectedStackSize);
    __ End();
  }

  StoreIsolateField(masm, IsolateFieldId::kException, maybe_target_code);
  __ Throw(wasm_builtin_abi::kExceptionTagIndex);
}
#endif

}

void Builtins::Generate_InterpreterOnStackReplacement(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  GenerateOnStackReplacement(masm);
#endif
}

void Builtins::Generate_BaselineOnStackReplacement(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  __ LoadWord(kContextRegister, kFramePointerRegister,
              BaselineFrameConstants::kContextOffset);
  GenerateOnStackReplacement(masm);
#endif
}

#ifdef V8_ENABLE_MAGLEV
void Builtins::Generate_MaglevFunctionEntryStackCheck(MacroAssembler* masm,
                                                      bool save_new_target) {
  __ EnterFrame(StackFrame::INTERNAL);
  __ AssertSmi(kReturnRegister0);
  if (save_new_target) {
    __ PushWord(kJavaScriptCallNewTargetRegister);
  }
  __ PushWord(kReturnRegister0);
  CallRuntime(masm, Runtime::kStackGuardWithGap, 1);
  if (save_new_target) {
    __ PopWord(kJavaScriptCallNewTargetRegister);
    __ PushRegisterLocal(kJavaScriptCallNewTargetRegister);
    __ GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  }
  __ LeaveFrame(StackFrame::INTERNAL);
  __ PushRegisterLocal(kReturnRegister0);
}
#endif

void Builtins::Generate_BaselineOutOfLinePrologue(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  auto descriptor =
      Builtins::CallInterfaceDescriptorFor(Builtin::kBaselineOutOfLinePrologue);
  const Register callee_context = descriptor.GetRegisterParameter(
      BaselineOutOfLinePrologueDescriptor::kCalleeContext);
  const Register closure = descriptor.GetRegisterParameter(
      BaselineOutOfLinePrologueDescriptor::kClosure);
  const Register argc = descriptor.GetRegisterParameter(
      BaselineOutOfLinePrologueDescriptor::kJavaScriptCallArgCount);
  const Register frame_size = descriptor.GetRegisterParameter(
      BaselineOutOfLinePrologueDescriptor::kStackFrameSize);
  const Register bytecode_array = descriptor.GetRegisterParameter(
      BaselineOutOfLinePrologueDescriptor::kInterpreterBytecodeArray);
  const Register feedback_cell = w1;
  const Register feedback_vector = w2;
  const Register scratch = w5;
  DCHECK(!AreAliased(callee_context, closure, argc, frame_size, bytecode_array,
                     kJavaScriptCallNewTargetRegister, feedback_cell,
                     feedback_vector, scratch, w6, w7));

  __ LoadTaggedField(feedback_cell, closure,
                     offsetof(JSFunction, feedback_cell_));
  __ LoadTaggedField(feedback_vector, feedback_cell,
                     offsetof(FeedbackCell, value_));
  __ AssertFeedbackVector(feedback_vector, scratch);

  __ Load(scratch, feedback_vector,
          offsetof(FeedbackVector, osr_state_) - kHeapObjectTag,
          WasmByte::kI32Load8U, 0);
  __ PushRegisterLocal(scratch);
  __ I32Const(~FeedbackVector::OsrUrgencyBits::kMask);
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(scratch);
  __ Store(feedback_vector,
           offsetof(FeedbackVector, osr_state_) - kHeapObjectTag, scratch,
           WasmByte::kI32Store8, 0);

  __ LoadWord(scratch, feedback_vector,
              offsetof(FeedbackVector, invocation_count_) - kHeapObjectTag);
  __ AddImm(scratch, scratch, 1);
  __ StoreWord(feedback_vector,
               offsetof(FeedbackVector, invocation_count_) - kHeapObjectTag,
               scratch);

  __ LoadTaggedField(scratch, closure,
                     offsetof(JSFunction, shared_function_info_));
  __ Move(w14, 0);
  __ Store(scratch, offsetof(SharedFunctionInfo, age_) - kHeapObjectTag, w14,
           WasmByte::kI32Store16, 1);

  __ PushRegisterLocal(kStackPointerRegister);
  __ I32Const(6 * kSystemPointerSize);
  __ emit_op(WasmByte::kI32Sub);
  __ TeeRegisterLocal(w15);
  __ PopResultToRegister(kStackPointerRegister);
  __ StoreWord(w15, 5 * kSystemPointerSize, callee_context);
  __ StoreWord(w15, 4 * kSystemPointerSize, closure);
  __ StoreWord(w15, 3 * kSystemPointerSize, argc);
  __ StoreWord(w15, 2 * kSystemPointerSize, bytecode_array);
  __ StoreWord(w15, kSystemPointerSize, feedback_cell);
  __ StoreWord(w15, 0, feedback_vector);

  __ Sub(scratch, w15, frame_size);
  LoadIsolateField(masm, w14, IsolateFieldId::kJsLimit);
  TestCondition(masm, scratch, WasmByte::kI32LtU, w14);
  __ PushHostStackAvailable();
  __ emit_op(WasmByte::kI32Eqz);
  __ emit_op(WasmByte::kI32Or);
  __ RecordBranchHint(false);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(kJavaScriptCallNewTargetRegister);
  __ SmiTag(frame_size);
  __ PushWord(frame_size);
  CallRuntime(masm, Runtime::kStackGuardWithGap, 1);
  __ PopWord(kJavaScriptCallNewTargetRegister);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ End();

  __ PushRegisterLocal(kJavaScriptCallNewTargetRegister);
  __ GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ LoadRoot(kInterpreterAccumulatorRegister, RootIndex::kUndefinedValue);
  __ PushRegisterLocal(kReturnRegister0);
#endif
}

void Builtins::Generate_BaselineOutOfLinePrologueDeopt(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  __ Drop(3);
  __ PopWord(kJavaScriptCallArgCountRegister);
  __ PopWord(kJavaScriptCallTargetRegister);
  __ PopWord(kContextRegister);
  __ PublishCallerPCFromFrame();
  __ Move(kStackPointerRegister, kFramePointerRegister);
  __ PopWord(kFramePointerRegister);
  __ AddImm(kStackPointerRegister, kStackPointerRegister, kPCOnStackSize);
  TailCallBuiltin(masm, Builtin::kInterpreterEntryTrampoline);
#endif
}

void Builtins::Generate_InterpreterOnStackReplacement_ToBaseline(
    MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  const Register closure = w3;
  const Register code_obj = w5;
  const Register feedback_cell = w1;
  const Register feedback_vector = w2;

  __ Loop(WasmValType::kVoid);
  __ LoadWord(closure, kFramePointerRegister,
              StandardFrameConstants::kFunctionOffset);
  __ LoadTaggedField(code_obj, closure,
                     offsetof(JSFunction, shared_function_info_));
  __ Move(w14, 0);
  __ Store(code_obj, offsetof(SharedFunctionInfo, age_) - kHeapObjectTag, w14,
           WasmByte::kI32Store16, 1);
  __ LoadTaggedField(code_obj, code_obj,
                     offsetof(SharedFunctionInfo, trusted_function_data_));

  __ LoadTaggedField(feedback_cell, closure,
                     offsetof(JSFunction, feedback_cell_));
  __ LoadTaggedField(feedback_vector, feedback_cell,
                     offsetof(FeedbackCell, value_));
  __ LoadMap(w6, feedback_vector);
  LoadInstanceType(masm, w6, w6);
  TestCondition(masm, w6, WasmByte::kI32Ne, FEEDBACK_VECTOR_TYPE);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(kInterpreterAccumulatorRegister);
  __ PushWord(closure);
  CallRuntime(masm, Runtime::kInstallBaselineCode, 1);
  __ PopWord(kInterpreterAccumulatorRegister);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ Br(1);
  __ End();

  __ LoadWord(kInterpreterBytecodeOffsetRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeOffsetFromFp);
  __ SmiUntag(kInterpreterBytecodeOffsetRegister);
  static_assert(InterpreterFrameConstants::kBytecodeOffsetFromFp ==
                BaselineFrameConstants::kFeedbackCellFromFp);
  __ StoreWord(kFramePointerRegister,
               BaselineFrameConstants::kFeedbackCellFromFp, feedback_cell);
  static_assert(InterpreterFrameConstants::kFeedbackVectorFromFp ==
                BaselineFrameConstants::kFeedbackVectorFromFp);
  __ StoreWord(kFramePointerRegister,
               BaselineFrameConstants::kFeedbackVectorFromFp, feedback_vector);
  __ SubImm(kInterpreterBytecodeOffsetRegister,
            kInterpreterBytecodeOffsetRegister,
            BytecodeArray::kHeaderSize - kHeapObjectTag);
  __ LoadWord(kInterpreterBytecodeArrayRegister, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);

  __ PushWord(kInterpreterAccumulatorRegister);
  __ PushWord(code_obj);
  __ EnterFrame(StackFrame::INTERNAL);
  __ Move(kCArgRegs[0], code_obj);
  __ Move(kCArgRegs[1], kInterpreterBytecodeOffsetRegister);
  __ Move(kCArgRegs[2], kInterpreterBytecodeArrayRegister);
  __ IndirectLoadExternalReference(
      w15, ExternalReference::baseline_pc_for_next_executed_bytecode());
  CallCFunction(masm, w15, 3, MachineType::Pointer());
  __ LeaveFrame(StackFrame::INTERNAL);
  __ PopWord(code_obj);

  __ LoadSystemPointer(w6, code_obj,
                       Code::kInstructionStartOffset - kHeapObjectTag);
  __ Add(kCArgRegs[0], w6, kReturnRegister0);
  __ PushWord(code_obj);
  __ EnterFrame(StackFrame::INTERNAL);
  __ IndirectLoadExternalReference(
      w15, ExternalReference::wasm_resume_segment_for_pc_function());
  CallCFunction(masm, w15, 1, MachineType::Uint32());
  __ LeaveFrame(StackFrame::INTERNAL);
  __ SetResumeSegment(kReturnRegister0);
  __ PopWord(code_obj);
  __ PopWord(kInterpreterAccumulatorRegister);

  __ PushRegisterLocal(kInterpreterAccumulatorRegister);
  __ GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  StoreIsolateField(masm, IsolateFieldId::kException, code_obj);
  __ Throw(wasm_builtin_abi::kExceptionTagIndex);
  __ End();
  __ Trap();
#endif
}

namespace {

void GenerateThrowCalledNonCallable(
    MacroAssembler* masm, Register target,
    std::optional<RootIndex> error_string_root) {
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(target);
  if (!error_string_root.has_value()) {
    CallRuntime(masm, Runtime::kThrowCalledNonCallable, 1);
  } else {
    __ LoadRoot(w5, error_string_root.value());
    __ PushWord(w5);
    CallRuntime(masm, Runtime::kThrowTargetNonFunction, 2);
  }
  __ Trap();
}

void GenerateCall(MacroAssembler* masm, ConvertReceiverMode mode,
                  std::optional<RootIndex> error_string_root) {
  Register target = kJSFunctionRegister;
  Register map = w5;
  Register instance_type = w6;

  __ CheckSmi(target);
  __ If(WasmValType::kVoid);
  GenerateThrowCalledNonCallable(masm, target, error_string_root);
  __ End();

  __ LoadMap(map, target);
  LoadInstanceType(masm, instance_type, map);
  TestInRange(masm, instance_type, FIRST_CALLABLE_JS_FUNCTION_TYPE,
              LAST_CALLABLE_JS_FUNCTION_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtins::CallFunction(mode));
  __ End();
  TestCondition(masm, instance_type, WasmByte::kI32Eq, JS_BOUND_FUNCTION_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kCallBoundFunction);
  __ End();

  LoadMapBitField(masm, w7, map);
  TestBits(masm, w7, Map::Bits1::IsCallableBit::kMask);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  GenerateThrowCalledNonCallable(masm, target, error_string_root);
  __ End();

  TestCondition(masm, instance_type, WasmByte::kI32Eq, JS_PROXY_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kCallProxy);
  __ End();
  TestCondition(masm, instance_type, WasmByte::kI32Eq,
                JS_WRAPPED_FUNCTION_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kCallWrappedFunction);
  __ End();
  TestCondition(masm, instance_type, WasmByte::kI32Eq,
                JS_CLASS_CONSTRUCTOR_TYPE);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushWord(target);
  CallRuntime(masm, Runtime::kThrowConstructorNonCallableError, 1);
  __ Trap();
  __ End();

  __ StoreWord(kStackPointerRegister, 0, target);
  __ LoadNativeContextSlot(target, Context::CALL_AS_FUNCTION_DELEGATE_INDEX);
  TailCallBuiltin(
      masm, Builtins::CallFunction(ConvertReceiverMode::kNotNullOrUndefined));
}

}  // namespace

void Builtins::Generate_FunctionPrototypeApply(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register receiver = kJSFunctionRegister;
  Register arg_array = w2;
  Register this_arg = w5;

  __ LoadRoot(this_arg, RootIndex::kUndefinedValue);
  __ Move(arg_array, this_arg);
  __ LoadWord(receiver, kStackPointerRegister, 0);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(1));
  __ If(WasmValType::kVoid);
  __ LoadWord(this_arg, kStackPointerRegister, kSystemPointerSize);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(2));
  __ If(WasmValType::kVoid);
  __ LoadWord(arg_array, kStackPointerRegister, 2 * kSystemPointerSize);
  __ End();
  __ End();
  DropArgumentsAndPushNewReceiver(masm, argc, this_arg);

  TestRoot(masm, arg_array, RootIndex::kNullValue);
  TestRoot(masm, arg_array, RootIndex::kUndefinedValue);
  __ emit_op(WasmByte::kI32Or);
  __ If(WasmValType::kVoid);
  __ Move(argc, JSParameterCount(0));
  GenerateCall(masm, ConvertReceiverMode::kAny,
               RootIndex::kFunction_prototype_apply_string);
  __ End();
  TailCallBuiltin(masm, Builtin::kCallWithArrayLike);
}

void Builtins::Generate_FunctionPrototypeCall(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  __ PopWord(kJSFunctionRegister);
  TestCondition(masm, argc, WasmByte::kI32Eq, JSParameterCount(0));
  __ If(WasmValType::kVoid);
  __ LoadRoot(w5, RootIndex::kUndefinedValue);
  __ PushWord(w5);
  __ AddImm(argc, argc, 1);
  __ End();
  __ SubImm(argc, argc, 1);
  GenerateCall(masm, ConvertReceiverMode::kAny,
               RootIndex::kFunction_prototype_call_string);
}

void Builtins::Generate_ReflectApply(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register target = kJSFunctionRegister;
  Register arguments_list = w2;
  Register this_argument = w5;

  __ LoadRoot(target, RootIndex::kUndefinedValue);
  __ Move(this_argument, target);
  __ Move(arguments_list, target);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(1));
  __ If(WasmValType::kVoid);
  __ LoadWord(target, kStackPointerRegister, kSystemPointerSize);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(2));
  __ If(WasmValType::kVoid);
  __ LoadWord(this_argument, kStackPointerRegister, 2 * kSystemPointerSize);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(3));
  __ If(WasmValType::kVoid);
  __ LoadWord(arguments_list, kStackPointerRegister, 3 * kSystemPointerSize);
  __ End();
  __ End();
  __ End();
  DropArgumentsAndPushNewReceiver(masm, argc, this_argument);
  TailCallBuiltin(masm, Builtin::kCallWithArrayLike);
}

void Builtins::Generate_ReflectConstruct(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register target = kJavaScriptCallTargetRegister;
  Register arguments_list = w2;
  Register new_target = kJavaScriptCallNewTargetRegister;
  Register undefined_value = w5;

  __ LoadRoot(undefined_value, RootIndex::kUndefinedValue);
  __ Move(target, undefined_value);
  __ Move(new_target, undefined_value);
  __ Move(arguments_list, undefined_value);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(1));
  __ If(WasmValType::kVoid);
  __ LoadWord(target, kStackPointerRegister, kSystemPointerSize);
  __ Move(new_target, target);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(2));
  __ If(WasmValType::kVoid);
  __ LoadWord(arguments_list, kStackPointerRegister, 2 * kSystemPointerSize);
  TestCondition(masm, argc, WasmByte::kI32GeS, JSParameterCount(3));
  __ If(WasmValType::kVoid);
  __ LoadWord(new_target, kStackPointerRegister, 3 * kSystemPointerSize);
  __ End();
  __ End();
  __ End();
  DropArgumentsAndPushNewReceiver(masm, argc, undefined_value);
  TailCallBuiltin(masm, Builtin::kConstructWithArrayLike);
}

void Builtins::Generate_CallOrConstructVarargs(MacroAssembler* masm,
                                               Builtin target_builtin) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register arguments_list = w2;
  Register len = w5;

  StackOverflowCheck(masm, len);
  AllocateSpaceAndShiftExistingArguments(masm, len, argc, w6, w7, w8);
  __ AddImm(w7, arguments_list,
            OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  __ Move(w8, 0);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, w8, WasmByte::kI32GeS, len);
  __ BrIf(1);
  CalcScaledAddress(masm, w14, w7, w8, kSystemPointerSizeLog2);
  __ LoadWord(w14, w14, 0);
  TestRoot(masm, w14, RootIndex::kTheHoleValue);
  __ If(WasmValType::kVoid);
  __ LoadRoot(w14, RootIndex::kUndefinedValue);
  __ End();
  __ StoreWord(w6, 0, w14);
  __ AddImm(w6, w6, kSystemPointerSize);
  __ AddImm(w8, w8, 1);
  __ Br(0);
  __ End();
  __ End();
  __ Add(argc, argc, len);
  TailCallBuiltin(masm, target_builtin);
}

void Builtins::Generate_CallOrConstructForwardVarargs(MacroAssembler* masm,
                                                      CallOrConstructMode mode,
                                                      Builtin target_builtin) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register start_index = w2;
  Register count = w5;

  if (mode == CallOrConstructMode::kConstruct) {
    Register new_target = kJavaScriptCallNewTargetRegister;
    __ Block(WasmValType::kVoid);
    __ CheckSmi(new_target);
    __ emit_op(WasmByte::kI32Eqz);
    __ If(WasmValType::kVoid);
    __ LoadMap(w6, new_target);
    LoadMapBitField(masm, w6, w6);
    TestBits(masm, w6, Map::Bits1::IsConstructorBit::kMask);
    __ BrIf(1);
    __ End();
    __ EnterFrame(StackFrame::INTERNAL);
    __ PushWord(new_target);
    CallRuntime(masm, Runtime::kThrowNotConstructor, 1);
    __ Trap();
    __ End();
  }

  __ LoadWord(count, kFramePointerRegister,
              StandardFrameConstants::kArgCOffset);
  __ SubImm(count, count, kJSArgcReceiverSlots);
  __ Sub(count, count, start_index);
  TestCondition(masm, count, WasmByte::kI32GtS, 0);
  __ If(WasmValType::kVoid);
  StackOverflowCheck(masm, count);
  AllocateSpaceAndShiftExistingArguments(masm, count, argc, w6, w7, w8);
  __ AddImm(w7, kFramePointerRegister,
            CommonFrameConstants::kFixedFrameSizeAboveFp + kSystemPointerSize);
  CalcScaledAddress(masm, w7, w7, start_index, kSystemPointerSizeLog2);
  __ Move(w8, 0);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, w8, WasmByte::kI32GeS, count);
  __ BrIf(1);
  CalcScaledAddress(masm, w14, w7, w8, kSystemPointerSizeLog2);
  __ LoadWord(w14, w14, 0);
  CalcScaledAddress(masm, w15, w6, w8, kSystemPointerSizeLog2);
  __ StoreWord(w15, 0, w14);
  __ AddImm(w8, w8, 1);
  __ Br(0);
  __ End();
  __ End();
  __ Add(argc, argc, count);
  __ End();
  TailCallBuiltin(masm, target_builtin);
}

void Builtins::Generate_CallFunction(MacroAssembler* masm,
                                     ConvertReceiverMode mode) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register function = kJSFunctionRegister;
  Register receiver = w6;

  __ LoadTaggedField(kContextRegister, function,
                     offsetof(JSFunction, context_));
  LoadSharedFunctionInfoFlags(masm, w5, function);
  TestBits(masm, w5,
           SharedFunctionInfo::IsNativeBit::kMask |
               SharedFunctionInfo::IsStrictBit::kMask);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  auto load_global_proxy = [&] {
    __ LoadNativeContextSlot(receiver, Context::GLOBAL_PROXY_INDEX);
  };
  auto convert_to_object = [&] {
    __ Move(w7, 1);
    __ CheckSmi(receiver);
    __ emit_op(WasmByte::kI32Eqz);
    __ If(WasmValType::kVoid);
    __ LoadMap(w7, receiver);
    LoadInstanceType(masm, w7, w7);
    static_assert(LAST_JS_RECEIVER_TYPE == LAST_TYPE);
    TestCondition(masm, w7, WasmByte::kI32LtU, FIRST_JS_RECEIVER_TYPE);
    __ PopResultToRegister(w7);
    __ End();
    __ PushRegisterLocal(w7);
    __ If(WasmValType::kVoid);
    __ EnterFrame(StackFrame::INTERNAL);
    __ SmiTag(argc);
    __ PushWord(argc);
    __ PushWord(function);
    __ PushWord(kContextRegister);
    __ Move(TypeConversionDescriptor::ArgumentRegister(), receiver);
    CallBuiltin(masm, Builtin::kToObject);
    __ Move(receiver, kReturnRegister0);
    __ PopWord(kContextRegister);
    __ PopWord(function);
    __ PopWord(argc);
    __ SmiUntag(argc);
    __ LeaveFrame(StackFrame::INTERNAL);
    __ End();
  };
  if (mode == ConvertReceiverMode::kNullOrUndefined) {
    load_global_proxy();
  } else {
    __ LoadWord(receiver, kStackPointerRegister, 0);
    if (mode == ConvertReceiverMode::kNotNullOrUndefined) {
      convert_to_object();
    } else {
      TestRoot(masm, receiver, RootIndex::kUndefinedValue);
      TestRoot(masm, receiver, RootIndex::kNullValue);
      __ emit_op(WasmByte::kI32Or);
      __ If(WasmValType::kVoid);
      load_global_proxy();
      __ Else();
      convert_to_object();
      __ End();
    }
  }
  __ StoreWord(kStackPointerRegister, 0, receiver);
  __ End();

  InvokeFunctionCode(masm, no_reg, InvokeType::kJump);
}

void Builtins::Generate_CallBoundFunctionImpl(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register target = kJSFunctionRegister;
  Register bound_argv = w2;
  Register bound_argc = w6;

  __ LoadTaggedField(w5, target, offsetof(JSBoundFunction, bound_this_));
  __ StoreWord(kStackPointerRegister, 0, w5);
  __ LoadTaggedField(bound_argv, target,
                     offsetof(JSBoundFunction, bound_arguments_));
  __ LoadWord(bound_argc, bound_argv,
              offsetof(FixedArray, length_) - kHeapObjectTag);
  StackOverflowCheck(masm, bound_argc);
  __ PopWord(w5);
  __ Add(argc, argc, bound_argc);
  __ AddImm(bound_argv, bound_argv,
            OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  PushArray(masm, bound_argv, bound_argc, w7, PushArrayOrder::kNormal);
  __ PushWord(w5);
  __ LoadTaggedField(target, target,
                     offsetof(JSBoundFunction, bound_target_function_));
  TailCallBuiltin(masm, Builtins::Call());
}

void Builtins::Generate_Call(MacroAssembler* masm, ConvertReceiverMode mode) {
  GenerateCall(masm, mode, std::nullopt);
}

void Builtins::Generate_ConstructFunction(MacroAssembler* masm) {
  LoadSharedFunctionInfoFlags(masm, w5, kJSFunctionRegister);
  TestBits(masm, w5, SharedFunctionInfo::ConstructAsBuiltinBit::kMask);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kJSBuiltinsConstructStub);
  __ End();
  TailCallBuiltin(masm, Builtin::kJSConstructStubGeneric);
}

void Builtins::Generate_ConstructBoundFunction(MacroAssembler* masm) {
  Register argc = kJavaScriptCallArgCountRegister;
  Register target = kJSFunctionRegister;
  Register new_target = kJavaScriptCallNewTargetRegister;
  Register bound_argv = w2;
  Register bound_argc = w6;

  __ LoadTaggedField(bound_argv, target,
                     offsetof(JSBoundFunction, bound_arguments_));
  __ LoadWord(bound_argc, bound_argv,
              offsetof(FixedArray, length_) - kHeapObjectTag);
  StackOverflowCheck(masm, bound_argc);
  __ PopWord(w5);
  __ Add(argc, argc, bound_argc);
  __ AddImm(bound_argv, bound_argv,
            OFFSET_OF_DATA_START(FixedArray) - kHeapObjectTag);
  PushArray(masm, bound_argv, bound_argc, w7, PushArrayOrder::kNormal);
  __ PushWord(w5);

  TestCondition(masm, new_target, WasmByte::kI32Eq, target);
  __ If(WasmValType::kVoid);
  __ LoadTaggedField(new_target, target,
                     offsetof(JSBoundFunction, bound_target_function_));
  __ End();
  __ LoadTaggedField(target, target,
                     offsetof(JSBoundFunction, bound_target_function_));
  TailCallBuiltin(masm, Builtin::kConstruct);
}

void Builtins::Generate_Construct(MacroAssembler* masm) {
  Register target = kJSFunctionRegister;
  Register map = w5;
  Register instance_type = w6;

  __ CheckSmi(target);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructedNonConstructable);
  __ End();
  __ LoadMap(map, target);
  LoadMapBitField(masm, w7, map);
  TestBits(masm, w7, Map::Bits1::IsConstructorBit::kMask);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructedNonConstructable);
  __ End();

  LoadInstanceType(masm, instance_type, map);
  TestInRange(masm, instance_type, FIRST_JS_FUNCTION_TYPE,
              LAST_JS_FUNCTION_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructFunction);
  __ End();
  TestCondition(masm, instance_type, WasmByte::kI32Eq, JS_BOUND_FUNCTION_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructBoundFunction);
  __ End();
  TestCondition(masm, instance_type, WasmByte::kI32Eq, JS_PROXY_TYPE);
  __ If(WasmValType::kVoid);
  TailCallBuiltin(masm, Builtin::kConstructProxy);
  __ End();

  __ StoreWord(kStackPointerRegister, 0, target);
  __ LoadNativeContextSlot(target, Context::CALL_AS_CONSTRUCTOR_DELEGATE_INDEX);
  TailCallBuiltin(masm, Builtins::CallFunction());
}

#if V8_ENABLE_WEBASSEMBLY

void Builtins::Generate_WasmLiftoffFrameSetup(MacroAssembler* masm) {
  Register func_index = wasm::kLiftoffFrameSetupFunctionReg;
  Register vector = kReturnRegister0;
  Register scratch = w14;
  __ LoadTaggedField(vector, kWasmImplicitArgRegister,
                     WasmTrustedInstanceData::kFeedbackVectorsOffset);
  __ CalcScaledAddress(scratch, vector, func_index, kTaggedSizeLog2);
  __ LoadTaggedField(vector, scratch, OFFSET_OF_DATA_START(FixedArray));
  __ CheckSmi(vector);
  __ If(WasmValType::kVoid);
  __ PushSystemPointer(kWasmImplicitArgRegister);
  __ SmiTag(func_index);
  __ PushSystemPointer(func_index);
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  __ Move(kContextRegister, Smi::zero());
  CallRuntime(masm, Runtime::kWasmAllocateFeedbackVector, 3);
  __ End();
  __ SmiAddConstant(vector, OFFSET_OF_DATA_START(FixedArray), Smi::FromInt(1));
  __ PushRegisterLocal(vector);
}

void Builtins::Generate_WasmCompileLazy(MacroAssembler* masm) {
  static_assert(WasmLiftoffSetupFrameConstants::kNumberOfSavedFpParamRegs ==
                wasm::kFpParamRegisters.size());
  static_assert(kWasmImplicitArgRegister == kContextRegister);
  static_assert(wasm::kGpParamRegisters[0] == kWasmImplicitArgRegister);
  static_assert(wasm::kGpParamRegisters[1] == kRuntimeCallArgCountRegister);
  static_assert(wasm::kGpParamRegisters[5] == kRuntimeCallFunctionRegister);
  Register func_index = kWasmCompileLazyFuncIndexRegister;
  Register saved_instance_data = w9;
  Register saved_arg_count_param = w6;
  Register saved_function_param = w7;
  Register jump_table_slot = kRuntimeCallArgvRegister;
  HardAbortScope hard_abort(masm);
  __ Move(saved_instance_data, kWasmImplicitArgRegister);
  __ Move(saved_arg_count_param, kRuntimeCallArgCountRegister);
  __ Move(saved_function_param, kRuntimeCallFunctionRegister);
  __ SmiTag(func_index);
  __ EnterFrame(StackFrame::INTERNAL);
  __ PushSystemPointer(kWasmImplicitArgRegister);
  __ PushSystemPointer(func_index);
  __ Move(kContextRegister, Smi::zero());
  CallRuntime(masm, Runtime::kWasmCompileLazy, 2);
  __ LeaveFrame(StackFrame::INTERNAL);
  __ SmiUntag(kReturnRegister0);
  __ Move(kWasmImplicitArgRegister, saved_instance_data);
  __ LoadSystemPointer(
      jump_table_slot, kWasmImplicitArgRegister,
      WasmTrustedInstanceData::kJumpTableStartOffset - kHeapObjectTag);
  __ CalcScaledAddress(jump_table_slot, jump_table_slot, kReturnRegister0, 0);
  __ Move(kRuntimeCallArgCountRegister, saved_arg_count_param);
  __ Move(kRuntimeCallFunctionRegister, saved_function_param);
  __ PushUniformBuiltinArgs();
  __ TailCall(jump_table_slot);
}

namespace {

enum class DebugBreakKind { kBreak, kTrap };

void Generate_WasmDebugBreakOrTrap(MacroAssembler* masm, DebugBreakKind kind) {
  using Frame = WasmDebugBreakFrameConstants;
  HardAbortScope hard_abort(masm);
  __ EnterFrame(StackFrame::WASM_DEBUG_BREAK);
  for (Register reg : base::Reversed(Frame::kPushedGpRegs)) {
    __ PushSystemPointer(reg);
  }
  constexpr int kFpStackSize = kSimd128Size * Frame::kNumPushedFpRegisters;
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister, -kFpStackSize);
  int offset = kFpStackSize;
  for (DoubleRegister reg : base::Reversed(Frame::kPushedFpRegs)) {
    offset -= kSimd128Size;
    __ StoreFp(kStackPointerRegister, offset, reg, WasmByte::kF64Store, 3);
  }

  __ LoadSystemPointer(w15, kFramePointerRegister, 0);
  __ LoadSystemPointer(kWasmImplicitArgRegister, w15,
                       WasmFrameConstants::kWasmInstanceDataOffset);
  __ LoadTaggedField(kContextRegister, kWasmImplicitArgRegister,
                     WasmTrustedInstanceData::kNativeContextOffset);

  if (kind == DebugBreakKind::kTrap) {
    __ LoadSystemPointer(w15, kFramePointerRegister, 2 * kSystemPointerSize);
    __ PushSystemPointer(w15);
    CallRuntime(masm, Runtime::kThrowWasmError, 1);
    __ Trap();
    return;
  }

  static_assert(wasm::kGpReturnRegisters[0] == kReturnRegister0);
  CallRuntime(masm, Runtime::kWasmDebugBreak, 0);
  for (DoubleRegister reg : wasm::kFpReturnRegisters) {
    __ LoadFp(reg, kFramePointerRegister,
              Frame::GetPushedFpRegisterOffset(reg.code()), WasmByte::kF64Load,
              3);
  }
  for (Register reg : wasm::kGpReturnRegisters) {
    __ LoadSystemPointer(reg, kFramePointerRegister,
                         Frame::GetPushedGpRegisterOffset(reg.code()));
  }
  __ PushDoubleRegisterLocal(wasm::kFpReturnRegisters[0]);
  __ GlobalSet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  __ PushDoubleRegisterLocal(wasm::kFpReturnRegisters[1]);
  __ GlobalSet(wasm_builtin_abi::kFPReturn1GlobalIndex);
  __ PushRegisterLocal(wasm::kGpReturnRegisters[1]);
  __ GlobalSet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ LeaveFrame(StackFrame::WASM_DEBUG_BREAK);
  __ PushRegisterLocal(wasm::kGpReturnRegisters[0]);
}

}  // namespace

void Builtins::Generate_WasmDebugBreak(MacroAssembler* masm) {
  Generate_WasmDebugBreakOrTrap(masm, DebugBreakKind::kBreak);
}

void Builtins::Generate_WasmDebugTrap(MacroAssembler* masm) {
  Generate_WasmDebugBreakOrTrap(masm, DebugBreakKind::kTrap);
}

void Builtins::Generate_WasmReturnPromiseOnSuspendAsm(MacroAssembler* masm) {
  __ Trap();
}

void Builtins::Generate_JSToWasmStressSwitchStacksAsm(MacroAssembler* masm) {
  __ Trap();
}

void Builtins::Generate_WasmToJsWrapperAsm(MacroAssembler* masm) {
  constexpr int kNumGpParams =
      static_cast<int>(arraysize(wasm::kGpParamRegisters)) - 1;
  constexpr int kNumFpParams =
      static_cast<int>(std::size(wasm::kFpParamRegisters));
  constexpr int kGpParamsSize = kNumGpParams * kSystemPointerSize;
  constexpr int kGpParamsPadding =
      RoundUp<kDoubleSize>(kGpParamsSize) - kGpParamsSize;
  static_assert(wasm::kGpParamRegisters[0] == kWasmImplicitArgRegister);
  if constexpr (kNumFpParams > 0) {
    __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                     -kNumFpParams * kDoubleSize);
    for (int i = 0; i < kNumFpParams; ++i) {
      __ StoreFp(kStackPointerRegister, i * kDoubleSize,
                 wasm::kFpParamRegisters[i], WasmByte::kF64Store, 3);
    }
  }
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -(kGpParamsSize + kGpParamsPadding));
  for (int i = 0; i < kNumGpParams; ++i) {
    __ StoreSystemPointer(kStackPointerRegister, i * kSystemPointerSize,
                          wasm::kGpParamRegisters[i + 1]);
  }
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  TailCallBuiltin(masm, Builtin::kWasmToJsWrapperCSA);
}

void Builtins::Generate_WasmTrapHandlerLandingPad(MacroAssembler* masm) {
  __ Trap();
}

void Builtins::Generate_WasmSuspend(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmResume(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmReject(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmFXResume(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmFXResumeThrow(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmFXResumeThrowRef(MacroAssembler* masm) {
  __ Trap();
}

void Builtins::Generate_WasmFXSwitch(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmFXSuspend(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmFXReturn(MacroAssembler* masm) { __ Trap(); }

void Builtins::Generate_WasmOnStackReplace(MacroAssembler* masm) { __ Trap(); }

namespace {

void GetContextFromImplicitArg(MacroAssembler* masm, Register data) {
  DCHECK(!AreAliased(data, w15));
  __ LoadMap(w15, data);
  LoadInstanceType(masm, w15, w15);
  TestCondition(masm, w15, WasmByte::kI32Eq, WASM_TRUSTED_INSTANCE_DATA_TYPE);
  __ If(WasmValType::kVoid);
  __ LoadTaggedField(data, data, WasmTrustedInstanceData::kNativeContextOffset);
  __ Else();
  __ LoadTaggedField(data, data, offsetof(WasmImportData, native_context_));
  __ End();
}

}  // namespace

void Builtins::Generate_JSToWasmWrapperAsm(MacroAssembler* masm) {
  __ EnterFrame(StackFrame::JS_TO_WASM);
  __ AddPointerImm(
      kStackPointerRegister, kStackPointerRegister,
      -WasmJspiFrameConstants::kNumSpillSlots * kSystemPointerSize);
  __ LoadSystemPointer(kWasmImplicitArgRegister, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kImplicitArgOffset);

  Register wrapper_buffer =
      WasmJSToWasmWrapperDescriptor::WrapperBufferRegister();
  __ StoreSystemPointer(kFramePointerRegister,
                        JSToWasmWrapperFrameConstants::kWrapperBufferOffset,
                        wrapper_buffer);

  Register result_size = w6;
  __ LoadSystemPointer(
      result_size, wrapper_buffer,
      JSToWasmWrapperFrameConstants::kWrapperBufferStackReturnBufferSize);
  __ Claim(result_size);
  __ StoreSystemPointer(
      wrapper_buffer,
      JSToWasmWrapperFrameConstants::kWrapperBufferStackReturnBufferStart,
      kStackPointerRegister);

  Register params_start = w7;
  Register params_end = w6;
  Register call_target = w9;
  Register last_stack_param = w10;
  Register code_pointer = w14;
  for (Register param : wasm::kGpParamRegisters) {
    DCHECK(!AreAliased(param, params_start, params_end, call_target,
                       last_stack_param, code_pointer));
    USE(param);
  }
  __ LoadSystemPointer(params_start, wrapper_buffer,
                       JSToWasmWrapperFrameConstants::kWrapperBufferParamStart);
  __ LoadSystemPointer(params_end, wrapper_buffer,
                       JSToWasmWrapperFrameConstants::kWrapperBufferParamEnd);
  __ Load(code_pointer, wrapper_buffer,
          JSToWasmWrapperFrameConstants::kWrapperBufferCallTarget,
          WasmByte::kI32Load, 2);
  __ LoadWasmCodePointerEntrypoint(call_target, code_pointer);

  constexpr int kGpParamsSize =
      (arraysize(wasm::kGpParamRegisters) - 1) * kSystemPointerSize;
  constexpr int kParamPadding =
      RoundUp<kDoubleSize>(kGpParamsSize) - kGpParamsSize;
  constexpr int kStackParamsOffset =
      kGpParamsSize + kParamPadding +
      static_cast<int>(std::size(wasm::kFpParamRegisters)) * kDoubleSize;
  __ AddPointerImm(last_stack_param, params_start, kStackParamsOffset);

  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, params_end, WasmByte::kI32LeU, last_stack_param);
  __ BrIf(1);
  __ AddPointerImm(params_end, params_end, -kSystemPointerSize);
  __ LoadSystemPointer(w15, params_end, 0);
  __ PushSystemPointer(w15);
  __ Br(0);
  __ End();
  __ End();

  int next_offset = 0;
  for (size_t i = 1; i < arraysize(wasm::kGpParamRegisters); ++i) {
    __ LoadSystemPointer(wasm::kGpParamRegisters[i], params_start, next_offset);
    next_offset += kSystemPointerSize;
  }
  next_offset += kParamPadding;
  if constexpr (std::size(wasm::kFpParamRegisters) > 0) {
    for (size_t i = 0; i < std::size(wasm::kFpParamRegisters); ++i) {
      __ LoadFp(wasm::kFpParamRegisters[i], params_start, next_offset,
                WasmByte::kF64Load, 3);
      next_offset += kDoubleSize;
    }
  }
  DCHECK_EQ(next_offset, kStackParamsOffset);

  __ PushUniformBuiltinArgs();
  __ Call(call_target);
  __ PopResultToRegister(wasm::kGpReturnRegisters[0]);
  __ GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ PopResultToRegister(wasm::kGpReturnRegisters[1]);
  __ GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  __ PopResultToDoubleRegister(wasm::kFpReturnRegisters[0]);
  __ GlobalGet(wasm_builtin_abi::kFPReturn1GlobalIndex);
  __ PopResultToDoubleRegister(wasm::kFpReturnRegisters[1]);

  wrapper_buffer = w6;
  for (Register reg : wasm::kGpReturnRegisters) {
    DCHECK_NE(wrapper_buffer, reg);
    USE(reg);
  }
  __ LoadSystemPointer(wrapper_buffer, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kWrapperBufferOffset);
  __ StoreFp(wrapper_buffer,
             JSToWasmWrapperFrameConstants::kWrapperBufferFPReturnRegister1,
             wasm::kFpReturnRegisters[0], WasmByte::kF64Store, 3);
  __ StoreFp(wrapper_buffer,
             JSToWasmWrapperFrameConstants::kWrapperBufferFPReturnRegister2,
             wasm::kFpReturnRegisters[1], WasmByte::kF64Store, 3);
  __ StoreSystemPointer(
      wrapper_buffer,
      JSToWasmWrapperFrameConstants::kWrapperBufferGPReturnRegister1,
      wasm::kGpReturnRegisters[0]);
  __ StoreSystemPointer(
      wrapper_buffer,
      JSToWasmWrapperFrameConstants::kWrapperBufferGPReturnRegister2,
      wasm::kGpReturnRegisters[1]);

  const CallInterfaceDescriptor descriptor =
      Builtins::CallInterfaceDescriptorFor(Builtin::kJSToWasmHandleReturns);
  DCHECK_EQ(3, descriptor.GetRegisterParameterCount());
  Register js_context = descriptor.GetRegisterParameter(0);
  Register result_array = descriptor.GetRegisterParameter(1);
  Register returns_buffer = descriptor.GetRegisterParameter(2);
  DCHECK(!AreAliased(wrapper_buffer, js_context, result_array));
  __ Move(returns_buffer, wrapper_buffer);
  __ LoadSystemPointer(result_array, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kResultArrayParamOffset);
  __ LoadSystemPointer(js_context, kFramePointerRegister,
                       JSToWasmWrapperFrameConstants::kImplicitArgOffset);
  GetContextFromImplicitArg(masm, js_context);
  CallBuiltin(masm, Builtin::kJSToWasmHandleReturns);

  __ LeaveFrame(StackFrame::JS_TO_WASM);
  __ Drop(WasmJSToWasmWrapperDescriptor::GetStackParameterCount());
  __ Ret();
}

void Builtins::Generate_WasmHandleStackOverflow(MacroAssembler* masm) {
  __ Trap();
}

#endif

void Builtins::Generate_CEntry(MacroAssembler* masm, int result_size,
                               ArgvMode argv_mode, bool builtin_exit_frame,
                               bool switch_to_central_stack) {
  if (argv_mode == ArgvMode::kStack) {
    __ Move(w7, kRuntimeCallArgCountRegister);
    CalcScaledAddress(masm, kRuntimeCallArgvRegister, kStackPointerRegister,
                      kRuntimeCallArgCountRegister, kSystemPointerSizeLog2);
    __ SubImm(kRuntimeCallArgvRegister, kRuntimeCallArgvRegister,
              kSystemPointerSize);
  }
  EnterExitFrame(
      masm, builtin_exit_frame ? StackFrame::BUILTIN_EXIT : StackFrame::EXIT);
#if V8_ENABLE_WEBASSEMBLY
  if (switch_to_central_stack) {
    SwitchToTheCentralStackIfNeeded(masm, kRuntimeCallArgCountRegister,
                                    kRuntimeCallFunctionRegister,
                                    kRuntimeCallArgvRegister);
  }
#endif
  CallCBuiltinAndLeaveExitFrame(masm, result_size, switch_to_central_stack);
  if (argv_mode == ArgvMode::kStack) DropArguments(masm, w7);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_DoubleToI(MacroAssembler* masm) { __ Trap(); }

namespace {

void CallApiFunctionAndReturn(MacroAssembler* masm, bool with_profiling,
                              Register function_address,
                              ExternalReference thunk_ref, Register thunk_arg,
                              int num_arguments, int return_value_offset,
                              bool handle_interceptor_result) {
  Register prev_next_address = w9;
  Register prev_limit = w10;
  DCHECK(!AreAliased(function_address, prev_next_address, prev_limit, w5));
  DCHECK(!AreAliased(thunk_arg, prev_next_address, prev_limit, w5));

  LoadIsolateField(masm, prev_next_address, IsolateFieldId::kHandleScopeNext);
  LoadIsolateField(masm, prev_limit, IsolateFieldId::kHandleScopeLimit);
  LoadIsolateField(masm, w5, IsolateFieldId::kHandleScopeLevel);
  __ AddImm(w5, w5, 1);
  StoreIsolateField(masm, IsolateFieldId::kHandleScopeLevel, w5);

  std::optional<MachineType> return_type;
  if (handle_interceptor_result) return_type = MachineType::Int32();
  if (with_profiling) {
    __ Load(w5, kRootRegister,
            IsolateData::GetOffset(IsolateFieldId::kExecutionMode),
            WasmByte::kI32Load8U, 0);
    __ PushRegisterLocal(w5);
    __ If(WasmValType::kVoid);
    if (thunk_arg.is_valid()) {
      StoreIsolateField(masm, IsolateFieldId::kApiCallbackThunkArgument,
                        thunk_arg);
    }
    __ IndirectLoadExternalReference(w5, thunk_ref);
    CallCFunctionFromExitFrame(masm, w5, num_arguments, return_type);
    __ Else();
    CallCFunctionFromExitFrame(masm, function_address, num_arguments,
                               return_type);
    __ End();
  } else {
    CallCFunctionFromExitFrame(masm, function_address, num_arguments,
                               return_type);
  }

  if (handle_interceptor_result) {
    static_assert(kInterceptedNo == 1 && kInterceptedSize == 4);
    static_assert(kInterceptedNo == kNotInterceptedSentinel);
    static_assert(kInterceptedYes == 0);
    TestBits(masm, kReturnRegister0, 0xff);
    __ emit_op(WasmByte::kI32Eqz);
    __ If(WasmValType::kVoid);
    __ LoadWord(kReturnRegister0, kFramePointerRegister, return_value_offset);
    __ End();
  } else {
    __ LoadWord(kReturnRegister0, kFramePointerRegister, return_value_offset);
  }

  StoreIsolateField(masm, IsolateFieldId::kHandleScopeNext, prev_next_address);
  LoadIsolateField(masm, w5, IsolateFieldId::kHandleScopeLevel);
  __ SubImm(w5, w5, 1);
  StoreIsolateField(masm, IsolateFieldId::kHandleScopeLevel, w5);
  LoadIsolateField(masm, w5, IsolateFieldId::kHandleScopeLimit);
  TestCondition(masm, w5, WasmByte::kI32Ne, prev_limit);
  __ If(WasmValType::kVoid);
  StoreIsolateField(masm, IsolateFieldId::kHandleScopeLimit, prev_limit);
  __ Move(prev_next_address, kReturnRegister0);
  __ IndirectLoadExternalReference(kCArgRegs[0],
                                   ExternalReference::isolate_address());
  __ IndirectLoadExternalReference(
      w5, ExternalReference::delete_handle_scope_extensions());
  CallCFunction(masm, w5, 1, std::nullopt);
  __ Move(kReturnRegister0, prev_next_address);
  __ End();

  LeaveExitFrame(masm);

  LoadIsolateField(masm, w5, IsolateFieldId::kException);
  TestRoot(masm, w5, RootIndex::kTheHoleValue);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ Throw(wasm_builtin_abi::kExceptionTagIndex);
  __ End();
}

}  // namespace

void Builtins::Generate_CallApiCallbackImpl(MacroAssembler* masm,
                                            CallApiCallbackMode mode) {
  Register function_callback_info_arg = kCArgRegs[0];
  Register api_function_address = no_reg;
  Register argc = no_reg;
  Register func_templ = no_reg;
  Register topmost_script_having_context = no_reg;
  Register thunk_arg = no_reg;

  switch (mode) {
    case CallApiCallbackMode::kGeneric:
      argc = CallApiCallbackGenericDescriptor::ActualArgumentsCountRegister();
      topmost_script_having_context = CallApiCallbackGenericDescriptor::
          TopmostScriptHavingContextRegister();
      func_templ =
          CallApiCallbackGenericDescriptor::FunctionTemplateInfoRegister();
      api_function_address = w8;
      break;
    case CallApiCallbackMode::kOptimizedNoProfiling:
    case CallApiCallbackMode::kOptimized:
      topmost_script_having_context = kContextRegister;
      api_function_address =
          CallApiCallbackOptimizedDescriptor::ApiFunctionAddressRegister();
      argc = CallApiCallbackOptimizedDescriptor::ActualArgumentsCountRegister();
      func_templ =
          CallApiCallbackOptimizedDescriptor::FunctionTemplateInfoRegister();
      if (mode == CallApiCallbackMode::kOptimized) {
        thunk_arg = api_function_address;
      }
      break;
  }
  DCHECK(!AreAliased(api_function_address, topmost_script_having_context, argc,
                     func_templ, function_callback_info_arg, w5));

  using FCA = FunctionCallbackArguments;
  using FC = ApiCallbackExitFrameConstants;
  static_assert(FCA::kApiArgsLength == 4);
  static_assert(FCA::ApiArgIndex(FCA::kTargetIndex) == 3);
  static_assert(FCA::ApiArgIndex(FCA::kContextIndex) == 2);
  static_assert(FCA::ApiArgIndex(FCA::kReturnValueIndex) == 1);
  static_assert(FCA::ApiArgIndex(FCA::kIsolateIndex) == 0);

  StoreIsolateField(masm, IsolateFieldId::kTopmostScriptHavingContext,
                    topmost_script_having_context);
  if (mode == CallApiCallbackMode::kGeneric) {
    __ LoadWord(api_function_address, func_templ,
                offsetof(FunctionTemplateInfo, callback_) - kHeapObjectTag);
  }
  __ PushWord(func_templ);
  __ PushWord(kContextRegister);
  __ LoadRoot(w5, RootIndex::kUndefinedValue);
  __ PushWord(w5);
  __ IndirectLoadExternalReference(w5, ExternalReference::isolate_address());
  __ PushWord(w5);

  EnterExitFrame(masm, StackFrame::API_CALLBACK_EXIT, argc);
  __ AddImm(function_callback_info_arg, kFramePointerRegister,
            FC::kFunctionCallbackInfoOffset);
  CallApiFunctionAndReturn(
      masm, mode != CallApiCallbackMode::kOptimizedNoProfiling,
      api_function_address, ExternalReference::invoke_function_callback(mode),
      thunk_arg, 1, FC::kReturnValueOffset, false);
  __ AddImm(argc, argc, FCA::kApiArgsLength + 1);
  DropArguments(masm, argc);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_CallApiAccessorImpl(MacroAssembler* masm,
                                            bool for_interceptor,
                                            bool for_setter) {
  Register name_arg = kCArgRegs[0];
  Register value_arg = no_reg;
  Register property_callback_info_arg = no_reg;
  if (for_setter) {
    value_arg = kCArgRegs[1];
    property_callback_info_arg = kCArgRegs[2];
  } else {
    property_callback_info_arg = kCArgRegs[1];
  }
  Register callback = CallApiGetterDescriptor::CallbackRegister();
  Register api_function_address = w8;
  CHECK_EQ(callback, CallApiSetterDescriptor::CallbackRegister());
  CHECK_EQ(name_arg, CallApiGetterDescriptor::NameRegister());
  CHECK_EQ(name_arg, CallApiSetterDescriptor::NameRegister());
  DCHECK(!AreAliased(name_arg, value_arg, property_callback_info_arg, callback,
                     api_function_address, w5));

  using PCA = PropertyCallbackArguments;
  using FC = ApiAccessorExitFrameConstants;
  static_assert(PCA::kSetterApiArgsLength == 6);
  static_assert(PCA::ApiArgIndex(PCA::kValueIndex) == 5);
  static_assert(PCA::ApiArgIndex(PCA::kShouldThrowOnErrorIndex) == 4);
  static_assert(PCA::kGetterApiArgsLength == 4);
  static_assert(PCA::ApiArgIndex(PCA::kHolderIndex) == 3);
  static_assert(PCA::ApiArgIndex(PCA::kCallbackInfoIndex) == 2);
  static_assert(PCA::ApiArgIndex(PCA::kReturnValueIndex) == 1);
  static_assert(PCA::ApiArgIndex(PCA::kIsolateIndex) == 0);

  __ PushWord(callback);
  __ LoadRoot(w5,
              for_setter ? RootIndex::kTrueValue : RootIndex::kUndefinedValue);
  __ PushWord(w5);
  __ IndirectLoadExternalReference(w5, ExternalReference::isolate_address());
  __ PushWord(w5);

  EnterExitFrame(masm, StackFrame::API_NAMED_ACCESSOR_EXIT, name_arg);
  __ AddImm(property_callback_info_arg, kFramePointerRegister,
            FC::kPropertyCallbackInfoOffset);
#ifdef V8_ENABLE_DIRECT_HANDLE
  if (for_setter) {
    __ LoadWord(value_arg, kFramePointerRegister, FC::kValueOffset);
  }
#else
  static_assert(PCA::kPropertyKeyIndex == 0);
  __ Move(name_arg, property_callback_info_arg);
  if (for_setter) {
    static_assert(PCA::kValueIndex != 0);
    __ AddImm(value_arg, property_callback_info_arg,
              PCA::kValueIndex * kSystemPointerSize);
  }
#endif

  ExternalReference thunk_ref;
  if (for_interceptor) {
    if (for_setter) {
      thunk_ref = ExternalReference::invoke_named_interceptor_setter_callback();
      __ LoadWord(api_function_address, callback,
                  offsetof(InterceptorInfo, setter_) - kHeapObjectTag);
    } else {
      thunk_ref = ExternalReference::invoke_named_interceptor_getter_callback();
      __ LoadWord(api_function_address, callback,
                  offsetof(InterceptorInfo, getter_) - kHeapObjectTag);
    }
  } else {
    DCHECK(!for_setter);
    thunk_ref = ExternalReference::invoke_accessor_getter_callback();
    __ LoadWord(api_function_address, callback,
                offsetof(AccessorInfo, getter_) - kHeapObjectTag);
  }
  CallApiFunctionAndReturn(masm, true, api_function_address, thunk_ref, no_reg,
                           for_setter ? 3 : 2, FC::kReturnValueOffset,
                           for_interceptor);
  __ AddImm(kStackPointerRegister, kStackPointerRegister,
            (for_setter ? FC::kPropertyCallbackInfoSetterApiArgsLength
                        : FC::kPropertyCallbackInfoGetterApiArgsLength) *
                kSystemPointerSize);
  __ PushRegisterLocal(kReturnRegister0);
}

void Builtins::Generate_DirectCEntry(MacroAssembler* masm) { __ Trap(); }

namespace {

#ifndef V8_JITLESS
void PushPcIsInBuiltin(MacroAssembler* masm, Register pc, Builtin builtin) {
  DCHECK(!AreAliased(pc, w14, w15));
  __ LoadRootRelative(w15, IsolateData::BuiltinSlotOffset(builtin));
  __ LoadSystemPointer(w14, w15,
                       Code::kInstructionStartOffset - kHeapObjectTag);
  __ LoadWord(w15, w15, Code::kInstructionSizeOffset - kHeapObjectTag);
  __ Sub(w14, pc, w14);
  TestCondition(masm, w14, WasmByte::kI32LtU, w15);
}

void LoadBuiltinInstructionStart(MacroAssembler* masm, Register destination,
                                 Builtin builtin) {
  __ LoadRootRelative(destination, IsolateData::BuiltinSlotOffset(builtin));
  __ LoadSystemPointer(destination, destination,
                       Code::kInstructionStartOffset - kHeapObjectTag);
}

void StoreDeoptLoopState(MacroAssembler* masm, Register slot, Register value) {
  static_assert(kSystemPointerSize == kInt32Size);
  __ UnopBanked(slot, MacroAssembler::kI64Bank, value, MacroAssembler::kI32Bank,
                WasmByte::kI64ExtendI32U);
}

void LoadDeoptLoopState(MacroAssembler* masm, Register value, Register slot) {
  __ UnopBanked(value, MacroAssembler::kI32Bank, slot, MacroAssembler::kI64Bank,
                WasmByte::kI32WrapI64);
}

void CallCFunctionAt(MacroAssembler* masm, ExternalReference function,
                     int num_arguments,
                     std::optional<MachineType> return_type) {
  __ IndirectLoadExternalReference(w15, function);
  CallCFunction(masm, w15, num_arguments, return_type);
}

void Generate_DeoptimizationEntry(MacroAssembler* masm, DeoptimizeKind kind) {
  constexpr int kSavedGpSize = wasm_builtin_abi::kDeoptSavedGpSize;
  constexpr int kSavedSize = wasm_builtin_abi::kDeoptSavedSize;
  const Register deoptimizer = w10;
  const Register stop_fp = w9;
  const Register index = w8;
  const Register count = w7;
  const Register frame = w6;

  // Caller already spilled non-param GP (w14..) and FP (d0..d15) registers into
  // [SP - kSavedSize .. SP) via SpillNonParamRegistersForDeopt(). Only store
  // the incoming uniform parameter registers here so we preserve those slots.
  __ SubImm(kStackPointerRegister, kStackPointerRegister, kSavedSize);
  for (int code = 0; code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT; ++code) {
    const Register reg = Register::from_code(code);
    if (reg == kStackPointerRegister) continue;
    __ StoreSystemPointer(kStackPointerRegister, code * kSystemPointerSize,
                          reg);
  }
  for (int code = 0; code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT; ++code) {
    __ StoreFp(kStackPointerRegister, kSavedGpSize + code * kDoubleSize,
               DoubleRegister::from_code(code), WasmByte::kF64Store, 3);
  }
  StoreIsolateField(masm, IsolateFieldId::kCEntryFP, kFramePointerRegister);

  __ Move(kCArgRegs[0], 0);
  __ LoadWord(w15, kFramePointerRegister,
              CommonFrameConstants::kContextOrFrameTypeOffset);
  __ CheckSmi(w15);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ LoadWord(kCArgRegs[0], kFramePointerRegister,
              StandardFrameConstants::kFunctionOffset);
  __ End();
  __ Move(kCArgRegs[1], static_cast<int32_t>(kind));
  __ GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ PopResultToRegister(kCArgRegs[2]);
  __ Sub(kCArgRegs[3], kFramePointerRegister, kStackPointerRegister);
  __ SubImm(kCArgRegs[3], kCArgRegs[3], kSavedSize);
  __ IndirectLoadExternalReference(kCArgRegs[4],
                                   ExternalReference::isolate_address());
#if V8_ENABLE_WEBASSEMBLY
  __ SubImm(kStackPointerRegister, kStackPointerRegister,
            kNumDoubleRegs * kSimd128Size);
#endif
  CallCFunctionAt(masm, ExternalReference::new_deoptimizer_function(), 5,
                  MachineType::Pointer());
#if V8_ENABLE_WEBASSEMBLY
  __ AddImm(kStackPointerRegister, kStackPointerRegister,
            kNumDoubleRegs * kSimd128Size);
#endif
  __ Move(deoptimizer, kReturnRegister0);

  __ LoadSystemPointer(frame, deoptimizer, Deoptimizer::input_offset());
  for (int code = 0; code < kNumRegs; ++code) {
    if (Register::from_code(code) == kStackPointerRegister) continue;
    __ LoadSystemPointer(w15, kStackPointerRegister, code * kSystemPointerSize);
    __ StoreSystemPointer(
        frame, FrameDescription::registers_offset() + code * kSystemPointerSize,
        w15);
  }
  for (int code = 0; code < kNumDoubleRegs; ++code) {
    __ LoadFp(kScratchDoubleReg, kStackPointerRegister,
              kSavedGpSize + code * kDoubleSize, WasmByte::kF64Load, 3);
    __ StoreFp(
        frame,
        FrameDescription::simd128_registers_offset() + code * kSimd128Size,
        kScratchDoubleReg, WasmByte::kF64Store, 3);
  }
#if V8_ENABLE_WEBASSEMBLY
  __ LoadWord(w15, kFramePointerRegister,
              CommonFrameConstants::kContextOrFrameTypeOffset);
  TestCondition(masm, w15, WasmByte::kI32Eq,
                StackFrame::TypeToMarker(StackFrame::WASM));
  __ If(WasmValType::kVoid);
  __ LoadSystemPointer(w14, kStackPointerRegister,
                       w14.code() * kSystemPointerSize);
  TestCondition(masm, w14, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  for (int code = 0; code < kNumDoubleRegs; ++code) {
    __ PushRegisterLocal(w14);
    __ I32Const(1 << code);
    __ emit_op(WasmByte::kI32And);
    __ If(WasmValType::kVoid);
    const int src_offset =
        -kNumDoubleRegs * kSimd128Size + code * kSimd128Size;
    const int dst_offset =
        FrameDescription::simd128_registers_offset() + code * kSimd128Size;
    __ Load(w15, kStackPointerRegister, src_offset, WasmByte::kI64Load, 2,
            MacroAssembler::kI64Bank);
    __ Store(frame, dst_offset, w15, WasmByte::kI64Store, 2,
             MacroAssembler::kI64Bank);
    __ Load(w15, kStackPointerRegister, src_offset + kDoubleSize,
            WasmByte::kI64Load, 2, MacroAssembler::kI64Bank);
    __ Store(frame, dst_offset + kDoubleSize, w15, WasmByte::kI64Store, 2,
             MacroAssembler::kI64Bank);
    __ End();
  }
  __ End();
  __ End();
#endif
  __ Move(w15, 0);
  __ Store(kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kStackIsIterable), w15,
           WasmByte::kI32Store8, 0);
  __ AddImm(kCArgRegs[0], frame, FrameDescription::frame_content_offset());
  __ AddImm(kCArgRegs[1], kStackPointerRegister, kSavedSize);
  __ LoadSystemPointer(kCArgRegs[2], frame,
                       FrameDescription::frame_size_offset());
  CallCFunctionAt(masm, ExternalReference::libc_memcpy_function(), 3,
                  MachineType::Pointer());

  __ LoadSystemPointer(stop_fp, kFramePointerRegister,
                       StandardFrameConstants::kCallerFPOffset);

  __ Move(kCArgRegs[0], deoptimizer);
  CallCFunctionAt(masm, ExternalReference::compute_output_frames_function(), 1,
                  std::nullopt);

  __ LoadSystemPointer(kStackPointerRegister, deoptimizer,
                       Deoptimizer::caller_frame_top_offset());
  __ LoadWord(count, deoptimizer, Deoptimizer::output_count_offset());
  __ Move(index, 0);
  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  TestCondition(masm, index, WasmByte::kI32GeU, count);
  __ BrIf(1);
  __ LoadSystemPointer(frame, deoptimizer, Deoptimizer::output_offset());
  __ CalcScaledAddress(frame, frame, index, kSystemPointerSizeLog2);
  __ LoadSystemPointer(frame, frame, 0);
  __ LoadSystemPointer(kCArgRegs[2], frame,
                       FrameDescription::frame_size_offset());
  __ Sub(kStackPointerRegister, kStackPointerRegister, kCArgRegs[2]);
  __ Move(kCArgRegs[0], kStackPointerRegister);
  __ AddImm(kCArgRegs[1], frame, FrameDescription::frame_content_offset());
  CallCFunctionAt(masm, ExternalReference::libc_memcpy_function(), 3,
                  MachineType::Pointer());
  __ AddImm(index, index, 1);
  __ Br(0);
  __ End();
  __ End();

  const Register top_pc = w7;
  __ LoadSystemPointer(top_pc, frame, FrameDescription::pc_offset());
  __ LoadSystemPointer(kFramePointerRegister, frame,
                       FrameDescription::registers_offset() +
                           kFramePointerRegister.code() * kSystemPointerSize);
  __ LoadSystemPointer(kContextRegister, frame,
                       FrameDescription::registers_offset() +
                           kContextRegister.code() * kSystemPointerSize);
  __ Move(w15, 1);
  __ Store(kRootRegister,
           IsolateData::GetOffset(IsolateFieldId::kStackIsIterable), w15,
           WasmByte::kI32Store8, 0);

  const Register frame_slot = w0;
  const Register pc_slot = w1;
  const Register stop_slot = w2;
  const Register next_fp_slot = w3;
  const Register next_pc_slot = w4;
  const Register wasm_frame_slot = w5;
  const Register new_target_slot = w6;
  const Register wasm_code_start_slot = w7;
  StoreDeoptLoopState(masm, frame_slot, kFramePointerRegister);
  StoreDeoptLoopState(masm, pc_slot, top_pc);
  StoreDeoptLoopState(masm, stop_slot, stop_fp);
  __ Move(w15, 0);
  StoreDeoptLoopState(masm, wasm_frame_slot, w15);
  __ LoadSystemPointer(
      w15, frame,
      FrameDescription::registers_offset() +
          kJavaScriptCallNewTargetRegister.code() * kSystemPointerSize);
  StoreDeoptLoopState(masm, new_target_slot, w15);

#if V8_ENABLE_WEBASSEMBLY
  __ Move(kCArgRegs[0], top_pc);
  CallCFunctionAt(masm, ExternalReference::wasm_code_start_for_pc_function(), 1,
                  MachineType::Pointer());
  TestCondition(masm, kReturnRegister0, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  StoreDeoptLoopState(masm, wasm_frame_slot, frame);
  __ Else();
#endif
  __ PushRegisterLocal(top_pc);
  __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ PushUniformBuiltinArgs();
  __ CallBuiltinWithPublishedCallerPc(Builtin::kNotifyDeoptimized);
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
#if V8_ENABLE_WEBASSEMBLY
  __ End();
#endif
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);

  const Register current_fp = w8;
  const Register current_pc = w7;
  auto load_frame = [&]() {
    LoadDeoptLoopState(masm, current_fp, frame_slot);
    LoadDeoptLoopState(masm, current_pc, pc_slot);
    __ LoadSystemPointer(w5, current_fp,
                         StandardFrameConstants::kCallerFPOffset);
    StoreDeoptLoopState(masm, next_fp_slot, w5);
    __ LoadSystemPointer(w5, current_fp,
                         StandardFrameConstants::kCallerPCOffset);
    StoreDeoptLoopState(masm, next_pc_slot, w5);
  };
  auto move_to_next_frame = [&]() {
    LoadDeoptLoopState(masm, w5, next_fp_slot);
    StoreDeoptLoopState(masm, frame_slot, w5);
    LoadDeoptLoopState(masm, w5, next_pc_slot);
    StoreDeoptLoopState(masm, pc_slot, w5);
  };
  auto push_next_frame_is_stop = [&]() {
    LoadDeoptLoopState(masm, w5, next_fp_slot);
    LoadDeoptLoopState(masm, w9, stop_slot);
    TestCondition(masm, w5, WasmByte::kI32Eq, w9);
  };
  auto push_pc_is_interpreter_entry = [&]() {
    PushPcIsInBuiltin(masm, current_pc, Builtin::kInterpreterEnterAtBytecode);
    PushPcIsInBuiltin(masm, current_pc,
                      Builtin::kInterpreterEnterAtNextBytecode);
    __ emit_op(WasmByte::kI32Or);
  };

  __ Block(WasmValType::kVoid);
  __ Loop(WasmValType::kVoid);
  load_frame();
  __ SaveHostStackUsed();
  __ Block(WasmValType::kVoid);
  __ Block(WasmValType::kVoid);
  __ TryTable(WasmValType::kVoid, Assembler::CatchKind::kCatch,
              wasm_builtin_abi::kExceptionTagIndex, 0);
  __ Block(WasmValType::kVoid);
  for (Builtin entry : {Builtin::kInterpreterEnterAtBytecode,
                        Builtin::kInterpreterEnterAtNextBytecode}) {
    PushPcIsInBuiltin(masm, current_pc, entry);
    __ If(WasmValType::kVoid);
    __ Move(kFramePointerRegister, current_fp);
    __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
    __ PushUniformBuiltinArgs();
    __ CallBuiltin(entry);
    __ PopResultToRegister(kInterpreterAccumulatorRegister);
    __ Br(1);
    __ End();
  }
  PushPcIsInBuiltin(masm, current_pc, Builtin::kJSConstructStubGeneric);
  __ If(WasmValType::kVoid);
  __ Move(kFramePointerRegister, current_fp);
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
  ConstructStubGenericAfterReceiver(masm);
  __ Br(1);
  __ End();
  PushPcIsInBuiltin(masm, current_pc,
                    Builtin::kInterpreterPushArgsThenFastConstructFunction);
  __ If(WasmValType::kVoid);
  __ Move(kFramePointerRegister, current_fp);
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
  FastConstructAfterInvoke(masm);
  __ Br(1);
  __ End();
  for (Builtin continuation :
       {Builtin::kContinueToCodeStubBuiltin,
        Builtin::kContinueToCodeStubBuiltinWithResult,
        Builtin::kContinueToJavaScriptBuiltin,
        Builtin::kContinueToJavaScriptBuiltinWithResult}) {
    PushPcIsInBuiltin(masm, current_pc, continuation);
    __ If(WasmValType::kVoid);
    __ Move(kFramePointerRegister, current_fp);
    __ PushUniformBuiltinArgs();
    __ CallBuiltin(continuation);
    __ PopResultToRegister(kInterpreterAccumulatorRegister);
    __ Br(1);
    __ End();
  }
  PushPcIsInBuiltin(masm, current_pc, Builtin::kRestartFrameTrampoline);
  __ If(WasmValType::kVoid);
  __ Move(kFramePointerRegister, current_fp);
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
  __ PushUniformBuiltinArgs();
  __ CallBuiltin(Builtin::kRestartFrameTrampoline);
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
  __ Br(1);
  __ End();
  PushPcIsInBuiltin(masm, current_pc, Builtin::kBaselineOutOfLinePrologueDeopt);
  __ If(WasmValType::kVoid);
  __ Move(kFramePointerRegister, current_fp);
  LoadDeoptLoopState(masm, kJavaScriptCallNewTargetRegister, new_target_slot);
  __ PushUniformBuiltinArgs();
  __ CallBuiltin(Builtin::kBaselineOutOfLinePrologueDeopt);
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
  __ Br(1);
  __ End();
#if V8_ENABLE_WEBASSEMBLY
  __ PushWord(kReturnRegister0);
  __ PushWord(kReturnRegister1);
  __ Move(kCArgRegs[0], current_pc);
  CallCFunctionAt(masm, ExternalReference::wasm_code_start_for_pc_function(), 1,
                  MachineType::Pointer());
  TestCondition(masm, kReturnRegister0, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  StoreDeoptLoopState(masm, wasm_code_start_slot, kReturnRegister0);
  __ Move(kCArgRegs[0], current_pc);
  CallCFunctionAt(masm,
                  ExternalReference::wasm_resume_segment_for_pc_function(), 1,
                  MachineType::Uint32());
  __ SetResumeSegment(kReturnRegister0);
  __ PopWord(kReturnRegister1);
  __ PopWord(kReturnRegister0);
  __ Move(kFramePointerRegister, current_fp);
  LoadDeoptLoopState(masm, w15, wasm_frame_slot);
  TestCondition(masm, w15, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  for (int code = 0; code < kNumDoubleRegs; ++code) {
    __ LoadFp(
        DoubleRegister::from_code(code), w15,
        FrameDescription::simd128_registers_offset() + code * kSimd128Size,
        WasmByte::kF64Load, 3);
  }
  for (int code = 0; code <= w10.code(); ++code) {
    __ LoadSystemPointer(
        Register::from_code(code), w15,
        FrameDescription::registers_offset() + code * kSystemPointerSize);
  }
  __ Move(w14, 0);
  StoreDeoptLoopState(masm, wasm_frame_slot, w14);
  __ End();
  LoadDeoptLoopState(masm, w14, wasm_code_start_slot);
  __ PushUniformBuiltinArgs();
  __ PushRegisterLocal(w14);
  __ CallCallEntry();
  __ PopResultToRegister(kReturnRegister0);
  __ GlobalGet(wasm_builtin_abi::kPairReturnGlobalIndex);
  __ PopResultToRegister(kReturnRegister1);
  __ GlobalGet(wasm_builtin_abi::kFPReturn0GlobalIndex);
  __ PopResultToDoubleRegister(wasm::kFpReturnRegisters[0]);
  __ GlobalGet(wasm_builtin_abi::kFPReturn1GlobalIndex);
  __ PopResultToDoubleRegister(wasm::kFpReturnRegisters[1]);
  __ Br(1);
  __ End();
  __ PopWord(kReturnRegister1);
  __ PopWord(kReturnRegister0);
#endif
  __ Trap();
  __ End();
  __ End();
  __ Br(1);
  __ End();

  __ RestoreHostStackUsed();
  __ Loop(WasmValType::kVoid);
  push_next_frame_is_stop();
  __ If(WasmValType::kVoid);
  __ Throw(wasm_builtin_abi::kExceptionTagIndex);
  __ End();
  move_to_next_frame();
  load_frame();

  push_pc_is_interpreter_entry();
  __ If(WasmValType::kVoid);
  __ Move(kFramePointerRegister, current_fp);
  __ LoadWord(w5, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ LoadWord(w5, w5, offsetof(BytecodeArray, frame_size_) - kHeapObjectTag);
  __ Sub(kStackPointerRegister, kFramePointerRegister, w5);
  __ SubImm(kStackPointerRegister, kStackPointerRegister,
            InterpreterFrameConstants::kFixedFrameSizeFromFp);
  __ LoadWord(kContextRegister, kFramePointerRegister,
              StandardFrameConstants::kContextOffset);
  __ SaveHostStackUsed();
  __ Block(WasmValType::kVoid);
  __ TryTable(WasmValType::kVoid, Assembler::CatchKind::kCatch,
              wasm_builtin_abi::kExceptionTagIndex, 0);
  __ PushRegisterLocal(current_pc);
  __ GlobalSet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  __ Move(kRuntimeCallArgCountRegister, 0);
  __ Move(kRuntimeCallArgvRegister, 0);
  __ IndirectLoadExternalReference(
      kRuntimeCallFunctionRegister,
      ExternalReference::Create(Runtime::kInterpreterFindExceptionHandler));
  __ PushUniformBuiltinArgs();
  __ CallBuiltinWithPublishedCallerPc(Builtins::InterpreterCEntry(1));
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
  TestRoot(masm, kInterpreterAccumulatorRegister,
           RootIndex::kTerminationException);
  __ If(WasmValType::kVoid);
  __ AdjustHostStackUsed(wasm_builtin_abi::kHostBuiltinFrameSize);
  __ PushUniformBuiltinArgs();
  __ CallBuiltin(Builtin::kRestartFrameTrampoline);
  __ PopResultToRegister(kInterpreterAccumulatorRegister);
  __ Br(5);
  __ End();
  LoadBuiltinInstructionStart(masm, w5, Builtin::kInterpreterEnterAtBytecode);
  StoreDeoptLoopState(masm, pc_slot, w5);
  __ Br(5);
  __ End();
  __ End();
  __ RestoreHostStackUsed();
  __ End();

  PushPcIsInBuiltin(masm, current_pc, Builtin::kContinueToJavaScriptBuiltin);
  PushPcIsInBuiltin(masm, current_pc,
                    Builtin::kContinueToJavaScriptBuiltinWithResult);
  __ emit_op(WasmByte::kI32Or);
  __ If(WasmValType::kVoid);
  __ LoadWord(w5, current_fp, CommonFrameConstants::kContextOrFrameTypeOffset);
  TestCondition(masm, w5, WasmByte::kI32Eq,
                StackFrame::TypeToMarker(
                    StackFrame::JAVASCRIPT_BUILTIN_CONTINUATION_WITH_CATCH));
  __ If(WasmValType::kVoid);
  LoadIsolateField(masm, kInterpreterAccumulatorRegister,
                   IsolateFieldId::kException);
  TestRoot(masm, kInterpreterAccumulatorRegister,
           RootIndex::kTerminationException);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ LoadRoot(w5, RootIndex::kTheHoleValue);
  StoreIsolateField(masm, IsolateFieldId::kException, w5);
  __ LoadWord(w5, current_fp, BuiltinContinuationFrameConstants::kArgCOffset);
  __ SmiUntag(w5);
  __ SubImm(w5, w5, kJSArgcReceiverSlots + 1);
  CalcScaledAddress(masm, w5, current_fp, w5, kSystemPointerSizeLog2);
  if (v8_flags.debug_code) {
    __ LoadWord(w9, w5,
                BuiltinContinuationFrameConstants::kFixedFrameSizeAboveFp);
    TestRoot(masm, w9, RootIndex::kTheHoleValue);
    __ emit_op(WasmByte::kI32Eqz);
    __ If(WasmValType::kVoid);
    __ Abort(AbortReason::kUnexpectedValue);
    __ End();
  }
  __ StoreWord(w5, BuiltinContinuationFrameConstants::kFixedFrameSizeAboveFp,
               kInterpreterAccumulatorRegister);
  __ LoadWord(w5, current_fp,
              BuiltinContinuationFrameConstants::kFrameSPtoFPDeltaAtDeoptimize);
  __ SmiUntag(w5);
  __ Sub(kStackPointerRegister, current_fp, w5);
  __ Br(5);
  __ End();
  __ End();
  __ End();
#if V8_ENABLE_WEBASSEMBLY
  __ IndirectLoadExternalReference(kCArgRegs[0],
                                   ExternalReference::isolate_address());
  __ Move(kCArgRegs[1], current_pc);
  CallCFunctionAt(masm,
                  ExternalReference::wasm_find_exception_handler_function(), 2,
                  MachineType::Pointer());
  TestCondition(masm, kReturnRegister0, WasmByte::kI32Ne, 0);
  __ If(WasmValType::kVoid);
  StoreDeoptLoopState(masm, pc_slot, kReturnRegister0);
  __ Br(3);
  __ End();
#endif
  __ Br(0);
  __ End();
  __ End();

  push_next_frame_is_stop();
  __ BrIf(1);
  move_to_next_frame();
  __ Br(0);
  __ End();
  __ End();
  __ AdjustHostStackUsed(
      -static_cast<int32_t>(wasm_builtin_abi::kHostBuiltinFrameSize));
  __ PushRegisterLocal(kInterpreterAccumulatorRegister);
}
#endif

}  // namespace

void Builtins::Generate_DeoptimizationEntry_Eager(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  Generate_DeoptimizationEntry(masm, DeoptimizeKind::kEager);
#endif
}

void Builtins::Generate_DeoptimizationEntry_Lazy(MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  Generate_DeoptimizationEntry(masm, DeoptimizeKind::kLazy);
#endif
}

void Builtins::Generate_DeoptimizationEntry_LazyAfterFastCall(
    MacroAssembler* masm) {
#ifdef V8_JITLESS
  __ Trap();
#else
  LoadIsolateField(masm, w5, IsolateFieldId::kException);
  TestRoot(masm, w5, RootIndex::kTheHoleValue);
  __ emit_op(WasmByte::kI32Eqz);
  __ If(WasmValType::kVoid);
  __ EnterFrame(StackFrame::INTERNAL);
  __ Move(kContextRegister, Context::kNoContext);
  __ Move(w5, 0);
  StoreIsolateField(masm, IsolateFieldId::kFastCCallCallerFP, w5);
  CallRuntime(masm, Runtime::kPropagateException, 0);
  __ Trap();
  __ End();
  __ LoadRoot(kReturnRegister0, RootIndex::kUndefinedValue);
  TailCallBuiltin(masm, Builtin::kDeoptimizationEntry_Lazy);
#endif
}

void Builtins::Generate_RestartFrameTrampoline(MacroAssembler* masm) {
  __ LoadWord(kJSFunctionRegister, kFramePointerRegister,
              StandardFrameConstants::kFunctionOffset);
  __ LoadWord(kJavaScriptCallArgCountRegister, kFramePointerRegister,
              StandardFrameConstants::kArgCOffset);
  __ LoadWord(w1, kFramePointerRegister,
              InterpreterFrameConstants::kBytecodeArrayFromFp);
  __ Load(w1, w1, offsetof(BytecodeArray, parameter_size_) - kHeapObjectTag,
          WasmByte::kI32Load16U, 1);
  TestCondition(masm, kJavaScriptCallArgCountRegister, WasmByte::kI32LtS, w1);
  __ If(WasmValType::kVoid);
  __ Move(kJavaScriptCallArgCountRegister, w1);
  __ End();
  __ LeaveFrame(StackFrame::INTERPRETED);
  __ LoadTaggedField(kContextRegister, kJSFunctionRegister,
                     offsetof(JSFunction, context_));
  InvokeFunctionCode(masm, no_reg, InvokeType::kJump);
}

#undef __

}  // namespace internal
}  // namespace v8

#endif
