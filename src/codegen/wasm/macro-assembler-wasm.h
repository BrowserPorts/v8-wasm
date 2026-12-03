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

  void CodeEntry();
  void EmitUniformPrologue();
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
  void Push(Register a, Register b) {
    PushWord(a);
    PushWord(b);
  }
  void Pop(Register a, Register b) {
    PopWord(b);
    PopWord(a);
  }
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
  void PushDoubleRegisterLocal(DoubleRegister reg);
  void PopResultToRegister(Register reg, uint32_t bank = kI32Bank);
  void PopResultToDoubleRegister(DoubleRegister reg);
  void PushUniformBuiltinArgs();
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
  void LoadWeakValue(Register out, Register in, Label* target_if_cleared);
  void Switch(Register scratch, Register value, int case_value_base,
              Label** labels, int num_labels);
  void BeginBaselineDispatch();
  void EnterBaselineFrame();
  void FinishBaselineDispatch(int frame_size);
  void BeginMaglevCode();
  void FinishMaglevCode(int total_frame_slots);
  void CallDeoptStub(Label* exit, int return_pc_offset, Label* shared_entry);

  void BeginBlockGraph(uint32_t block_count,
                       const std::vector<std::pair<uint32_t, uint32_t>>& edges);
  void EmitDispatchScaffold(uint32_t block_count);
  void BeginBlockBody(uint32_t block);
  void BranchToBlock(uint32_t block);
  void BranchIfToBlock(uint32_t block, std::optional<bool> hint = std::nullopt);
  void BranchToBlockIfElse(uint32_t true_block, uint32_t false_block,
                           std::optional<bool> true_hint = std::nullopt);
  void FinishBlockGraph();
  bool structured_cfg_active() const { return structured_cfg_active_; }
  uint32_t StructuredBranchDepth(uint32_t target) const;

 protected:
  void PushPageFlags(Register object, int mask);

 private:
  using Assembler::Call;
  using Assembler::CallIndirect;

  static constexpr uint32_t kRegisterLocalBase =
      V8_WASM_UNIFORM_PARAMETER_COUNT;
  static constexpr uint32_t kStateLocal = kRegisterLocalBase + 3 * kNumRegs;
  static constexpr uint32_t kHostStackLocal = kStateLocal + 1;

  static constexpr uint32_t LocalFor(Register reg, uint32_t bank) {
    return kRegisterLocalBase + bank + static_cast<uint32_t>(reg.code());
  }
  static constexpr uint32_t LocalFor(DoubleRegister reg) {
    return kRegisterLocalBase + kF64Bank + static_cast<uint32_t>(reg.code());
  }
  static constexpr uint32_t kCallSiteHandlerLocal = kHostStackLocal + 1;
  static constexpr uint32_t kCallReturnAddressLocal = kCallSiteHandlerLocal;
  static constexpr uint32_t kMaglevFlagsLocal = kCallSiteHandlerLocal + 1;
  static constexpr uint32_t kSimd128LocalBase = kMaglevFlagsLocal + 1;
  static constexpr uint32_t Simd128LocalFor(DoubleRegister reg) {
    return kSimd128LocalBase + static_cast<uint32_t>(reg.code());
  }

  void PatchInHeapNumberRequest(Address pc, Handle<HeapNumber> object) final;
  uint32_t BuiltinHostFrameCharge(uint32_t cost) final;

  void EmitRegisterLocalDeclarations(uint32_t group_count);
  void CopyUniformParametersToRegisters();
  uint32_t PushAddress(Register base, int32_t offset);
  void PushPointerRegister(Register reg);
  void PopPointerToRegister(Register reg);
  uint32_t PushPointerAddress(Register base, int32_t offset);

  Label stack_frame_check_;
  Label stack_frame_done_;
  int stack_frame_size_position_ = -1;
  int call_site_handler_position_ = -1;
  bool has_call_site_handlers_ = false;
  int simd128_local_count_position_ = -1;
  bool uses_simd128_registers_ = false;
  bool records_call_return_address_ = false;
  struct CfgScopeSpec {
    bool is_loop;
    uint32_t close;
  };
  struct ActiveCfgScope {
    bool is_loop;
    uint32_t target;
    uint32_t close;
    uint32_t depth;
  };

  uint32_t dispatch_scaffold_depth_ = 0;
  uint32_t wasm_code_reentry_depth_ = 0;
  bool structured_cfg_active_ = false;
  uint32_t current_cfg_block_ = 0;
  std::vector<std::vector<CfgScopeSpec>> cfg_opens_at_;
  std::vector<ActiveCfgScope> cfg_scopes_;

  struct PendingDeoptExitAddress {
    Label* exit;
    int position;
    int exit_size;
  };
  std::vector<PendingDeoptExitAddress> pending_deopt_exit_addresses_;
  bool deopt_stubs_active_ = false;
  std::array<uint32_t, kDeoptimizeKindCount> deopt_stub_depths_{};
  std::array<bool, kDeoptimizeKindCount> deopt_stub_used_{};

  DISALLOW_IMPLICIT_CONSTRUCTORS(MacroAssembler);
};

#define ACCESS_MASM(masm) masm->

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_MACRO_ASSEMBLER_WASM_H_
