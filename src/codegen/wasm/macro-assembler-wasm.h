// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_MACRO_ASSEMBLER_WASM_H_
#define V8_CODEGEN_WASM_MACRO_ASSEMBLER_WASM_H_

#ifndef INCLUDED_FROM_MACRO_ASSEMBLER_H
#error This header must be included via macro-assembler.h
#endif

#include <array>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "src/codegen/assembler.h"
#include "src/codegen/bailout-reason.h"
#include "src/codegen/macro-assembler-base.h"
#include "src/codegen/wasm/assembler-wasm.h"
#include "src/common/globals.h"
#include "src/execution/frames.h"
#include "src/execution/isolate-data.h"

namespace v8 {
namespace internal {

struct MoveCycleState {};

enum class StackLimitKind { kInterruptStackLimit, kRealStackLimit };

class V8_EXPORT_PRIVATE MacroAssembler : public MacroAssemblerBase {
 public:
  using MacroAssemblerBase::MacroAssemblerBase;

  static constexpr uint32_t kI32Bank = 0;
  static constexpr uint32_t kI64Bank = kNumRegs;
  static constexpr uint32_t kF64Bank = 2 * kNumRegs;

  static bool IsBytecodeHandlerBuiltin(Builtin builtin) {
    if (!Builtins::IsBuiltinId(builtin)) return false;
    const Builtins::Kind kind = Builtins::KindOf(builtin);
    return kind == Builtins::BCH || kind == Builtins::BCH_TSA ||
           builtin == Builtin::kIllegalHandler;
  }
  static constexpr bool IsPureFp1Builtin(Builtin builtin) {
    switch (builtin) {
      case Builtin::kNewHeapNumber:
      case Builtin::kFloat64ToString:
#if V8_ENABLE_WEBASSEMBLY
      case Builtin::kWasmFloat32ToNumber:
      case Builtin::kWasmFloat64ToNumber:
      case Builtin::kWasmFloat64ToString:
#endif
        return true;
      default:
        return false;
    }
  }
  static constexpr bool IsFp1Builtin(Builtin builtin) {
    if (IsPureFp1Builtin(builtin)) return true;
    switch (builtin) {
      case Builtin::kCheckTurboshaftFloat32Type:
      case Builtin::kCheckTurboshaftFloat64Type:
      case Builtin::kDebugPrintFloat32:
      case Builtin::kDebugPrintFloat64:
        return true;
      default:
        return false;
    }
  }
  static constexpr DoubleRegister Fp1BuiltinParamRegister(Builtin builtin) {
    return (builtin == Builtin::kDebugPrintFloat32 ||
            builtin == Builtin::kDebugPrintFloat64)
               ? d1
               : d0;
  }
  static constexpr bool IsWriteBarrierBuiltin(Builtin builtin) {
    static_assert(!V8_ENABLE_SANDBOX_BOOL);
    switch (builtin) {
      case Builtin::kRecordWriteIgnoreFP:
      case Builtin::kRecordWriteSaveFP:
      case Builtin::kEphemeronKeyBarrierIgnoreFP:
      case Builtin::kEphemeronKeyBarrierSaveFP:
        return true;
      default:
        return false;
    }
  }
  static uint32_t BuiltinTypeIndex(Builtin builtin) {
    if (IsBytecodeHandlerBuiltin(builtin)) {
      return wasm_builtin_abi::kBytecodeHandlerTypeIndex;
    }
    if (IsPureFp1Builtin(builtin)) {
      return wasm_builtin_abi::kPureFp1BuiltinTypeIndex;
    }
    if (IsFp1Builtin(builtin)) {
      return wasm_builtin_abi::kFp1BuiltinTypeIndex;
    }
    if (IsWriteBarrierBuiltin(builtin)) {
      return wasm_builtin_abi::kWriteBarrierTypeIndex;
    }
    return wasm_builtin_abi::kBuiltinTypeIndex;
  }

  void CodeEntry();
  void EmitUniformPrologue();
  void EmitJsFunctionPrologue();
  void EmitBytecodeHandlerPrologue();
  void EmitFp1BuiltinPrologue(DoubleRegister fp_param = d0);
  void EmitPureFp1BuiltinPrologue();
  void EmitWriteBarrierPrologue();
  void FinishUniformBody();
  void BeginUniformBodyDispatch();
  void StoreCodeEntry(Register base, int32_t offset);
  void LoadCodeEntry(Register base, int32_t offset);

  void Prologue();
  void EnterFrame(StackFrame::Type type);
  void EnterFrame(StackFrame::Type type, bool load_constant_pool_pointer_reg) {
    UNREACHABLE();
  }
  void LeaveFrame(StackFrame::Type type);
  void PushCommonFrame();
  int PublishReturnAddress();
  void BindReturnAddress(int return_address);
  void PublishCallerPCFromFrame();
  void set_records_call_return_address(bool value) {
    records_call_return_address_ = value;
  }

  void AdjustHostStackUsed(int32_t delta);
  void ChargeHostFrame();
  void ReleaseHostFrame();
  void SaveHostStackUsed();
  void RestoreHostStackUsed();
  void AssertHostStackUsedRestored();
  static uint32_t LargestBuiltinHostFrameCost(Builtin* builtin);
  void PushHostStackAvailable();

  void MaybeEmitOutOfLineConstantPool() {}
  void InitializeRootRegister() { UNREACHABLE(); }
  void BindExceptionHandler(Label* label) { bind(label); }
  void ExceptionHandler();
  void CallForDeoptimization(Builtin target, int deopt_id, Label* exit,
                             DeoptimizeKind kind, Label* ret,
                             Label* jump_deoptimization_entry_label);
  void PublishDeoptExitAddress(Label* exit, int exit_size);
  void SpillNonParamRegistersForDeopt();
  void CallDeoptimizationEntryPublished(Builtin target);
  void CallDeoptimizationEntry(Builtin target, Label* exit, int exit_size);
  void BeginDeoptStubs();
  void BranchToDeoptStub(DeoptimizeKind kind);
  bool EndDeoptStub(DeoptimizeKind kind);
  bool deopt_stubs_active() const { return deopt_stubs_active_; }
#ifndef V8_JITLESS
  void BeginRestartFrameCatch();
  void LoadCallReturnAddress(Register destination);
  void PushUniformBuiltinArgs(RegList registers);
  void CallDeoptimizationEntry(Builtin target, Register exit_offset,
                               RegList registers);
#endif
  void Trap();
  void Ret();
  void DebugBreak();
  void Jump(const ExternalReference& reference);
  void Jump(Address target, RelocInfo::Mode rmode);

  void LoadAddress(Register destination, ExternalReference source);
  void Abort(AbortReason reason);

  void LoadRoot(Register destination, RootIndex index) final;
  void LoadRootRelative(Register destination, int32_t offset) final;
  void StoreRootRelative(int32_t offset, Register value) final;
  void LoadRootRegisterOffset(Register destination, intptr_t offset) final;
  void LoadFromConstantsTable(Register destination, int constant_index) final;

  void LoadTaggedField(Register destination, Register object, int offset);
  void LoadTaggedField(Register destination, MemOperand src);
  void LoadTaggedRoot(Register destination, RootIndex index) {
    LoadRoot(destination, index);
  }
  void LoadMap(Register destination, Register object);
  void LoadNativeContextSlot(Register destination, int index);
  void LoadInterpreterDataBytecodeArray(Register destination,
                                        Register interpreter_data);
  void SmiTag(Register value);
  void SmiTag(Register destination, Register value);
  void SmiUntag(Register value);
  void SmiUntag(Register destination, Register value);
  void SmiToInt32(Register value);
  void SmiToInt32(Register destination, Register value);
  void SmiUntagField(Register destination, Register object, int offset);
  void SmiUntagField(Register destination, MemOperand src);
  void CheckSmi(Register value);
  void SmiAddConstant(Register object, int offset, Tagged<Smi> constant);
  void AssertSmi(Register object);
  void AssertNotSmi(Register object,
                    AbortReason reason = AbortReason::kOperandIsASmi);
  void AssertZeroExtended(Register) {}
  void AssertMap(Register object);
  void AssertFeedbackCell(Register object, Register scratch);
  void AssertFeedbackVector(Register object, Register scratch);
  void Assert(Condition cc, AbortReason reason);
  void Check(Condition cc, AbortReason reason);
  void CompareRoot(Register reg, RootIndex index);
  void CompareTaggedRoot(Register reg, RootIndex index) {
    CompareRoot(reg, index);
  }
  void CmpTagged(Register lhs, Register rhs);
  void JumpIfEqual(Register reg, int32_t value, Label* target);
  void JumpIfRoot(Register reg, RootIndex index, Label* target);
  void JumpIfNotRoot(Register reg, RootIndex index, Label* target);
  void JumpIfSmi(Register value, Label* target);
  void JumpIfNotSmi(Register value, Label* target);
  void JumpIfMarking(Label* is_marking,
                     Label::Distance condition_met_distance = Label::kFar);
  void LoadStackLimit(Register dst, StackLimitKind kind);
  MemOperand ExternalReferenceAsOperand(ExternalReference reference,
                                        Register scratch);
  MemOperand ExternalReferenceAsOperand(IsolateFieldId id);
  void AllocateStackSpace(int bytes);
  void AllocateStackSpace(Register bytes);
  void Push(Register value) { PushWord(value); }
  void Pop(Register dst) { PopWord(dst); }
  void Push(Register a, Register b);
  void Pop(Register a, Register b);
  void Push(DoubleRegister value);
  void Pop(DoubleRegister dst);
  int PushAll(RegList registers);
  int PopAll(RegList registers);
  int PushAll(DoubleRegList registers, int stack_slot_size = kDoubleSize);
  int PopAll(DoubleRegList registers, int stack_slot_size = kDoubleSize);
  template <typename Field>
  void DecodeField(Register reg) {
    PushRegisterLocal(reg);
    if (Field::kShift != 0) {
      I32Const(Field::kShift);
      emit_op(WasmByte::kI32ShrU);
    }
    I32Const(static_cast<int32_t>(Field::kMask >> Field::kShift));
    emit_op(WasmByte::kI32And);
    PopResultToRegister(reg);
  }
  void Push(Tagged<Smi> smi);
  void Push(Tagged<TaggedIndex> value) {
    PushImm32(static_cast<int32_t>(value.ptr()));
  }
  void Push(Handle<HeapObject> object);
  void DecompressTagged(Register dst, Register src) { Move(dst, src); }
  void Drop(int count);
  void DropArguments(Register count);

  void PushRegisterLocal(Register reg, uint32_t bank = kI32Bank);
  void TeeRegisterLocal(Register reg, uint32_t bank = kI32Bank);
  void PushDoubleRegisterLocal(DoubleRegister reg);
  uint32_t PushAddress(Register base, int32_t offset);
  uint32_t PushPointerAddress(Register base, int32_t offset);
  uint32_t PushScaledAddress(Register base, Register index, int shift,
                             int32_t offset = 0);
  void PopResultToRegister(Register reg, uint32_t bank = kI32Bank);
  void PopResultToDoubleRegister(DoubleRegister reg);
  void PushUniformBuiltinArgs();
  void PushBuiltinArgs(Builtin builtin);
  void PushPureFp1BuiltinArgs(DoubleRegister fp_reg = d0);
  void PushUniformBuiltinArgsWithEntry(Register entry);
  void PushUniformJSArgs();
  void PushUniformJSArgsWithEntry(Register entry);
  void PushJsFunctionArgsWithEntry(Register entry);
  void PushBytecodeHandlerArgs();
  void PushWriteBarrierArgs(Register object, Register slot);
  void CallEntryFast(Register target, bool js_call = false);
  void TailCallEntryFast(Register target, bool js_call = false);
  void CallSelfEntry(Register entry);
  void PushSimd128RegisterLocal(DoubleRegister reg);
  void PopResultToSimd128Register(DoubleRegister reg);
  bool uses_simd128_registers() const { return uses_simd128_registers_; }

  void Move(Register dst, Register src, uint32_t bank = kI32Bank);
  void Move(Register dst, MemOperand src);
  void Move(Register dst, ExternalReference reference);
  void Move(Register dst, int32_t value);
  void Move(Register dst, int64_t value);
  void Move(Register dst, Tagged<Smi> smi);
  void Move(Register dst, Handle<HeapObject> object);
  void Move(Register dst, Address value, RelocInfo::Mode rmode);
  void Move(DoubleRegister dst, DoubleRegister src);
  void MoveNumber(Register dst, double value);
  void MoveDouble(DoubleRegister dst, double value);
  void LoadDoubleLiteral(DoubleRegister dst, base::Double value);
  void MoveFloat(DoubleRegister dst, float value);
  void Float64ExtractHighWord32(Register dst, DoubleRegister src);
  void Float64ExtractLowWord32(Register dst, DoubleRegister src);

  void Add(Register dst, Register lhs, Register rhs);
  void Sub(Register dst, Register lhs, Register rhs);
  void AddImm(Register dst, Register src, int32_t imm);
  void SubImm(Register dst, Register src, int32_t imm);
  void Binop(Register dst, Register lhs, Register rhs, WasmByte op,
             uint32_t bank = kI32Bank);
  void Compare(Register dst, Register lhs, Register rhs, WasmByte op,
               uint32_t operand_bank = kI32Bank);
  void Unop(Register dst, Register src, WasmByte op, uint32_t bank = kI32Bank);
  void UnopBanked(Register dst, uint32_t dst_bank, Register src,
                  uint32_t src_bank, WasmByte op);
  void BinopFp(DoubleRegister dst, DoubleRegister lhs, DoubleRegister rhs,
               WasmByte op, bool is_f32 = false);
  void UnopFp(DoubleRegister dst, DoubleRegister src, WasmByte op,
              bool is_f32 = false);
  void CompareFp(Register dst, DoubleRegister lhs, DoubleRegister rhs,
                 WasmByte op, bool is_f32 = false);
  void ConvertIntToFp(DoubleRegister dst, Register src, WasmByte op,
                      uint32_t src_bank = kI32Bank, bool fp_is_f32 = false);
  void ConvertFpToInt(Register dst, DoubleRegister src, WasmByte op,
                      uint32_t dst_bank = kI32Bank, bool fp_is_f32 = false);
  void ConvertFpToIntSat(Register dst, DoubleRegister src, WasmNumericOpcode op,
                         uint32_t dst_bank = kI32Bank, bool fp_is_f32 = false);
  void ConvertFpToFp(DoubleRegister dst, DoubleRegister src, WasmByte op,
                     bool src_is_f32 = false, bool result_is_f32 = false);
  void Float64SilenceNaN(DoubleRegister dst, DoubleRegister src);
  void TruncateDoubleToI(Register result, DoubleRegister input);

  void LoadWord(Register dst, Register base, int32_t offset);
  void LoadWord(Register dst, MemOperand src);
  void StoreWord(Register base, int32_t offset, Register value);
  void StoreWord(MemOperand dst, Register value);
  void Load(Register dst, Register base, int32_t offset, WasmByte op,
            uint32_t align_log2, uint32_t bank = kI32Bank);
  void Load(Register dst, MemOperand src, WasmByte op, uint32_t align_log2);
  void LoadFp(DoubleRegister dst, Register base, int32_t offset, WasmByte op,
              uint32_t align_log2, bool is_f32 = false);
  void LoadFp(DoubleRegister dst, MemOperand src, WasmByte op,
              uint32_t align_log2, bool is_f32 = false);
  void LoadSimd128(DoubleRegister dst, Register base, int32_t offset);
  void StoreSimd128(Register base, int32_t offset, DoubleRegister value);
  void Store(Register base, int32_t offset, Register value, WasmByte op,
             uint32_t align_log2, uint32_t bank = kI32Bank);
  void Store(MemOperand dst, Register value, WasmByte op, uint32_t align_log2);
  void StoreFp(Register base, int32_t offset, DoubleRegister value, WasmByte op,
               uint32_t align_log2, bool is_f32 = false);
  void StoreFp(MemOperand dst, DoubleRegister value, WasmByte op,
               uint32_t align_log2, bool is_f32 = false);

  void PushWord(Register value);
  void PopWord(Register dst);
  void PushImm32(int32_t value);

  void LoadSystemPointer(Register dst, Register base, int32_t offset);
  void StoreSystemPointer(Register base, int32_t offset, Register value);
  void PushSystemPointer(Register value);
  void PopSystemPointer(Register dst);
  void AddPointerImm(Register dst, Register src, intptr_t imm);
  void CalcScaledAddress(Register dst, Register base, Register index,
                         int shift);
  void Claim(Register count, int unit_size = kSystemPointerSize);

  void Call(Register target);
  void CallBuiltinEntry(Register entry);
  void CallBytecodeHandlerEntry(Register entry);
  void CallBuiltin(Builtin builtin);
  void CallBuiltinWithPublishedCallerPc(Builtin builtin);
  void CallRuntime(Runtime::FunctionId fid);
  void CallRuntime(Runtime::FunctionId fid, int num_arguments);
  void CallCFunction(uint32_t type_index);
  void PrepareCallCFunction(int num_reg_arguments,
                            int num_double_registers = 0);
  void CallCFunction(ExternalReference function, int num_reg_arguments,
                     int num_double_registers = 0);
  void CallCodeObject(Register code_object);
  void JumpCodeObject(Register code_object);
  void JumpJSFunction(Register function_object);
  void RecordWriteField(Register object, int offset, Register value,
                        SaveFPRegsMode fp_mode);
  void RecordWrite(Register object, Register slot, Register value,
                   SaveFPRegsMode fp_mode,
                   SmiCheck smi_check = SmiCheck::kInline);
  void TailCall(Register target);
  void TailCallBuiltinEntry(Register entry);
  void TailCallBytecodeHandlerEntry(Register entry);
  void TailCallBuiltin(Builtin builtin);
  void CallUniformIndirect(int return_address);
  void LoadWasmCodePointerEntrypoint(Register destination,
                                     Register code_pointer);
  void LoadEntrypointFromJSDispatchTable(Register destination,
                                         Register dispatch_handle);
  void CallJSFunction(Register function_object, uint16_t argument_count);
  void CallJSDispatchEntry(JSDispatchHandle dispatch_handle,
                           uint16_t argument_count);
  void ComputeCodeStartAddress(Register destination);
  void LoadCodeObjectFromCodeStart(Register destination);
  void TestCodeIsMarkedForDeoptimization(Register code, Register scratch);
  void PushCodeIsMarkedForDeoptimization();
  void AssertNotDeoptimized();

  void EmitWasmCodePrologue();
  int ReserveStackFrame();
  void PatchStackFrame(int flag_position, int frame_size, bool needs_check);
  Label* stack_frame_check_label() { return &stack_frame_check_; }
  Label* stack_frame_done_label() { return &stack_frame_done_; }
  void BeginWasmCodeDispatch();
  void EndWasmCodeDispatch();
  void ReenterWasmCodeDispatch();
  void FinishWasmCodeBody();
  void ReadResumeSegmentToState();
  void PushStateLocal() { LocalGet(kStateLocal); }
  void SetResumeSegment(Register segment);
  void ClearResumeSegment();
  void RecordCallSiteHandler();
  void PushCallSiteHandler();
  bool has_call_site_handlers() const { return has_call_site_handlers_; }

  void CheckPageFlag(Register object, int mask, Condition cc,
                     Label* condition_met);
  void CheckPageFlag(Register object, Register scratch, int mask, Condition cc,
                     Label* condition_met) {
    CheckPageFlag(object, mask, cc, condition_met);
  }
  void MaybeJumpIfReadOnlyOrSmallSmi(Register, Label*) {}
  void CallRecordWriteStub(Register object, Register slot_address,
                           SaveFPRegsMode fp_mode);
  void EmitRecordWriteField(Register object, int offset, Register value);
  void EmitRecordWriteSlot(Register object, Register slot, Register value,
                           Builtin barrier);
  void PreCheckSkippedWriteBarrier(Register object, Register value,
                                   Register scratch, uint32_t ok_depth);
  void PreCheckSkippedWriteBarrier(Register object, Register value,
                                   Register scratch, Label* ok);
  void CallVerifySkippedWriteBarrierStubSaveRegisters(Register object,
                                                      Register value,
                                                      SaveFPRegsMode fp_mode);
  void TryLoadOptimizedOsrCode(Register scratch_and_result,
                               CodeKind min_opt_level, Register feedback_vector,
                               FeedbackSlot slot, Label* on_result,
                               Label::Distance distance = Label::kFar);

  void PushCondition(Condition cc, Register lhs, const Operand& rhs);
  void CompareAndBranch(Condition cc, Register lhs, const Operand& rhs,
                        Label* target);
  void PushMaglevFlag();
  void PopMaglevFlag();
  void SetMaglevFlag(Condition cc, Register lhs, const Operand& rhs);
  void PushMaglevFlagCondition(Condition cc);
  void PushTurboFanSpLocal() { LocalGet(kTurboFanSpLocal); }
  void PopTurboFanSpLocal() { LocalSet(kTurboFanSpLocal); }
  void TeeTurboFanSpLocal() { LocalTee(kTurboFanSpLocal); }
  void LoadWeakValue(Register out, Register in, Label* target_if_cleared);
  void Switch(Register scratch, Register value, int case_value_base,
              Label** labels, int num_labels);
  void BeginBaselineDispatch();
  void EnterBaselineFrame();
  void FinishBaselineDispatch(int frame_size);
  void BeginMaglevCode();
  void FinishMaglevCode(int total_frame_slots);
  void BeginMaglevStructuredCode();
  void FinishMaglevStructuredCode(int total_frame_slots);
  void CallDeoptStub(Label* exit, int return_pc_offset, Label* shared_entry);

  struct CfgScopeSpec {
    bool is_loop;
    uint32_t close;
  };

  bool TryAnalyzeBlockGraph(
      uint32_t block_count,
      const std::vector<std::pair<uint32_t, uint32_t>>& edges,
      std::vector<std::vector<CfgScopeSpec>>* out_opens_at) const;
  void BeginBlockGraph(uint32_t block_count,
                       const std::vector<std::pair<uint32_t, uint32_t>>& edges);
  void BeginBlockGraphPrecomputed(
      uint32_t block_count, std::vector<std::vector<CfgScopeSpec>> opens_at);
  void EmitDispatchScaffold(uint32_t block_count);
  void BeginBlockBody(uint32_t block);
  void BranchToBlock(uint32_t block);
  void BranchIfToBlock(uint32_t block, std::optional<bool> hint = std::nullopt);
  void BranchToBlockIfElse(uint32_t true_block, uint32_t false_block,
                           std::optional<bool> true_hint = std::nullopt);
  void FinishBlockGraph();
  bool structured_cfg_active() const { return structured_cfg_active_; }
  uint32_t StructuredBranchDepth(uint32_t target) const;

  // Structured Maglev CFG support (R1-R8).
  void RegisterStructuredMaglevBlock(Label* label, uint32_t block_idx);
  void BeginStructuredMaglevBlock(Label* label);
  void RegisterStructuredMaglevDeopt(Label* label, DeoptimizeKind kind);
  bool IsStructuredMaglevDeoptRegistered(const Label* label) const {
    return structured_deopt_labels_.find(label) !=
           structured_deopt_labels_.end();
  }
  void RegisterStructuredMaglevAllowedBind(Label* label);
  void BeginStructuredForwardLabel(Label* label);
  void EndStructuredForwardLabel(Label* label);
  void BeginStructuredLoopLabel(Label* label);
  void EndStructuredLoopLabel(Label* label);
  void BeginStructuredForwardLabelIfActive(Label* label) {
    if (structured_maglev_active_) BeginStructuredForwardLabel(label);
  }
  void EndStructuredForwardLabelOrBind(Label* label) {
    if (structured_maglev_active_) {
      EndStructuredForwardLabel(label);
    } else {
      bind(label);
    }
  }
  bool structured_maglev_active() const { return structured_maglev_active_; }
  bool structured_maglev_poisoned() const {
    return structured_maglev_poisoned_;
  }
  void set_structured_maglev_poisoned() { structured_maglev_poisoned_ = true; }

 protected:
  void PushPageFlags(Register object, int mask);
  bool TryStructuredBind(Label* label) final;
  bool TryStructuredJump(Label* label) final;
  bool TryStructuredBranchIf(Label* label, bool unlikely) final;

 private:
  using Assembler::Call;
  using Assembler::CallIndirect;

  static constexpr uint32_t kBaseExtraGpLocalBase =
      V8_WASM_UNIFORM_PARAMETER_COUNT;
  static constexpr uint32_t kBaseExtraGpLocalCount =
      kBaseGpRegCount - V8_WASM_UNIFORM_GP_PARAMETER_COUNT;
  static constexpr uint32_t kExtraFpLocalBase =
      kBaseExtraGpLocalBase + kBaseExtraGpLocalCount;
  static constexpr uint32_t kExtraFpLocalCount =
      kNumDoubleRegs - V8_WASM_UNIFORM_FP_PARAMETER_COUNT;
  static constexpr uint32_t kStateLocal =
      kExtraFpLocalBase + kExtraFpLocalCount;
  static constexpr uint32_t kHostStackLocal = kStateLocal + 1;
  static constexpr uint32_t kCallSiteHandlerLocal = kHostStackLocal + 1;
  static constexpr uint32_t kCallReturnAddressLocal = kCallSiteHandlerLocal;
  static constexpr uint32_t kMaglevFlagsLocal = kCallSiteHandlerLocal + 1;
  static constexpr uint32_t kTurboFanSpLocal = kMaglevFlagsLocal + 1;
  static constexpr uint32_t kExtendedGpLocalBase = kTurboFanSpLocal + 1;
  static constexpr uint32_t kExtendedGpLocalCount = kNumRegs - kBaseGpRegCount;
  static constexpr uint32_t kI64LocalBase =
      kExtendedGpLocalBase + kExtendedGpLocalCount;
  static constexpr uint32_t kSimd128LocalBase = kI64LocalBase + kNumRegs;
  static constexpr uint32_t kTotalVirtualLocals =
      kSimd128LocalBase + kNumDoubleRegs;
  static_assert(kTotalVirtualLocals < 128);

  static constexpr std::array<uint8_t, kBaseGpRegCount>
      kBytecodeHandlerGpLocal = {
          0,   // w0  (param 0: accumulator)
          7,   // w1
          8,   // w2
          9,   // w3
          1,   // w4  (param 1: context)
          10,  // w5
          11,  // w6
          2,   // w7  (param 2: bytecode_offset)
          3,   // w8  (param 3: bytecode_array)
          4,   // w9  (param 4: dispatch_table)
          12,  // w10
          5,   // w11 (param 5: fp)
          13,  // w12 (sp is global)
          6,   // w13 (param 6: root)
          14,  // w14
          15,  // w15
      };

  static constexpr std::array<uint8_t, kBaseGpRegCount> kWriteBarrierGpLocal = {
      4,   // w0
      1,   // w1  (param 1: slot)
      5,   // w2
      0,   // w3  (param 0: object)
      6,   // w4
      7,   // w5
      8,   // w6
      9,   // w7
      10,  // w8
      11,  // w9
      12,  // w10
      2,   // w11 (param 2: fp)
      13,  // w12 (sp is global)
      3,   // w13 (param 3: root)
      14,  // w14
      15,  // w15
  };

  static constexpr std::array<uint8_t, kBaseGpRegCount> kPureFp1BuiltinGpLocal = {
      3,   // w0
      4,   // w1
      5,   // w2
      6,   // w3
      7,   // w4
      8,   // w5
      9,   // w6
      10,  // w7
      11,  // w8
      12,  // w9
      13,  // w10
      0,   // w11 (param 0: fp)
      14,  // w12 (sp is global)
      1,   // w13 (param 1: root)
      15,  // w14
      16,  // w15
  };

  static constexpr std::array<uint8_t, kBaseGpRegCount> kJsFunctionGpLocal = {
      0,   // w0  (param 0: argc / accumulator)
      8,   // w1
      9,   // w2
      1,   // w3  (param 1: target / closure)
      2,   // w4  (param 2: context)
      10,  // w5
      11,  // w6
      12,  // w7
      13,  // w8
      3,   // w9  (param 3: new_target)
      4,   // w10 (param 4: extra_arg1 / code_start)
      5,   // w11 (param 5: fp)
      7,   // w12 (param 7: code_entry; SP is global)
      6,   // w13 (param 6: root)
      14,  // w14
      15,  // w15
  };

  enum class FunctionAbiKind : uint8_t {
    kUniform,
    kJsFunction,
    kBytecodeHandler,
    kFp1Builtin,
    kPureFp1Builtin,
    kWriteBarrier,
  };

  uint32_t LocalFor(Register reg, uint32_t bank) const {
    const uint32_t code = static_cast<uint32_t>(reg.code());
    if (bank == kI64Bank) return kI64LocalBase + code;
    if (code >= kBaseGpRegCount) {
      return kExtendedGpLocalBase + (code - kBaseGpRegCount);
    }
    switch (function_abi_kind_) {
      case FunctionAbiKind::kJsFunction:
        return kJsFunctionGpLocal[code];
      case FunctionAbiKind::kBytecodeHandler:
        return kBytecodeHandlerGpLocal[code];
      case FunctionAbiKind::kWriteBarrier:
        return kWriteBarrierGpLocal[code];
      case FunctionAbiKind::kPureFp1Builtin:
        return kPureFp1BuiltinGpLocal[code];
      case FunctionAbiKind::kFp1Builtin:
        if (code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT) return code;
        return V8_WASM_FP1_BUILTIN_PARAMETER_COUNT +
               (code - V8_WASM_UNIFORM_GP_PARAMETER_COUNT);
      case FunctionAbiKind::kUniform:
        if (code < V8_WASM_UNIFORM_GP_PARAMETER_COUNT) return code;
        return kBaseExtraGpLocalBase +
               (code - V8_WASM_UNIFORM_GP_PARAMETER_COUNT);
    }
  }
  uint32_t LocalFor(DoubleRegister reg) const {
    const uint32_t code = static_cast<uint32_t>(reg.code());
    if (function_abi_kind_ == FunctionAbiKind::kPureFp1Builtin) {
      if (code == 0) return 2;
      return kBaseGpRegCount + 1 + (code - 1);
    }
    if (function_abi_kind_ == FunctionAbiKind::kFp1Builtin) {
      if (code == 0) return V8_WASM_UNIFORM_GP_PARAMETER_COUNT;
      return kBaseGpRegCount + 1 + (code - 1);
    }
    if (function_abi_kind_ != FunctionAbiKind::kUniform) {
      return kBaseGpRegCount + code;
    }
    if (code < V8_WASM_UNIFORM_FP_PARAMETER_COUNT) {
      return V8_WASM_UNIFORM_GP_PARAMETER_COUNT + code;
    }
    return kExtraFpLocalBase + (code - V8_WASM_UNIFORM_FP_PARAMETER_COUNT);
  }
  static constexpr uint32_t Simd128LocalFor(DoubleRegister reg) {
    return kSimd128LocalBase + static_cast<uint32_t>(reg.code());
  }

  void PatchInHeapNumberRequest(Address pc, Handle<HeapNumber> object) final;
  uint32_t BuiltinHostFrameCharge(uint32_t cost) final;
  void CompactLocals() final;
  WasmValType VirtualLocalType(uint32_t virtual_local) const;
  uint32_t FunctionParameterCount() const final {
    switch (function_abi_kind_) {
      case FunctionAbiKind::kJsFunction:
        return V8_WASM_JS_PARAMETER_COUNT;
      case FunctionAbiKind::kBytecodeHandler:
        return V8_WASM_BYTECODE_HANDLER_PARAMETER_COUNT;
      case FunctionAbiKind::kFp1Builtin:
        return V8_WASM_FP1_BUILTIN_PARAMETER_COUNT;
      case FunctionAbiKind::kPureFp1Builtin:
        return V8_WASM_PURE_FP1_BUILTIN_PARAMETER_COUNT;
      case FunctionAbiKind::kWriteBarrier:
        return V8_WASM_WRITE_BARRIER_PARAMETER_COUNT;
      case FunctionAbiKind::kUniform:
        return V8_WASM_UNIFORM_PARAMETER_COUNT;
    }
  }
  uint32_t CodeEntryParameter() const final {
    return function_abi_kind_ == FunctionAbiKind::kJsFunction
               ? wasm_builtin_abi::kJsCodeEntryParameter
               : wasm_builtin_abi::kCodeEntryParameter;
  }

  void EmitPrologueWithAbi(FunctionAbiKind abi_kind, uint32_t type_index);
  void EmitRegisterLocalDeclarations(bool declares_simd128_locals);
  void PushPointerRegister(Register reg);
  void PopPointerToRegister(Register reg);

  Label stack_frame_check_;
  Label stack_frame_done_;
  int stack_frame_size_position_ = -1;
  int call_site_handler_position_ = -1;
  bool has_call_site_handlers_ = false;
  FunctionAbiKind function_abi_kind_ = FunctionAbiKind::kUniform;
  bool uses_simd128_registers_ = false;
  bool records_call_return_address_ = false;
  bool host_stack_local_valid_ = false;
  struct ActiveCfgScope {
    bool is_loop;
    uint32_t target;
    uint32_t close;
    uint32_t depth;
  };

  static constexpr uint32_t kInvalidCfgDepth =
      std::numeric_limits<uint32_t>::max();
  uint32_t dispatch_scaffold_depth_ = 0;
  uint32_t wasm_code_reentry_depth_ = 0;
  bool structured_cfg_active_ = false;
  uint32_t current_cfg_block_ = 0;
  std::vector<std::vector<CfgScopeSpec>> cfg_opens_at_;
  std::vector<ActiveCfgScope> cfg_scopes_;
  std::vector<uint32_t> cfg_loop_depth_;
  std::vector<uint32_t> cfg_block_depth_;

  struct PendingDeoptExitAddress {
    int position;
    int exit_size;
  };
  std::unordered_map<const Label*, std::vector<PendingDeoptExitAddress>>
      pending_deopt_exit_addresses_;
  bool deopt_stubs_active_ = false;
  std::array<uint32_t, kDeoptimizeKindCount> deopt_stub_depths_{};
  std::array<bool, kDeoptimizeKindCount> deopt_stub_used_{};

  struct MaglevDeoptTarget {
    DeoptimizeKind kind;
    int exit_size;
  };
  struct StructuredLocalLabel {
    const Label* label;
    uint32_t depth;
    bool is_loop;
  };
  bool structured_maglev_active_ = false;
  bool structured_maglev_poisoned_ = false;
  std::unordered_map<const Label*, uint32_t> structured_block_labels_;
  std::unordered_map<const Label*, MaglevDeoptTarget> structured_deopt_labels_;
  std::unordered_set<const Label*> structured_allowed_binds_;
  std::vector<StructuredLocalLabel> structured_local_labels_;

  DISALLOW_IMPLICIT_CONSTRUCTORS(MacroAssembler);
};

#define ACCESS_MASM(masm) masm->

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_MACRO_ASSEMBLER_WASM_H_
