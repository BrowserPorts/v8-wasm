// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_REGEXP_WASM_REGEXP_MACRO_ASSEMBLER_WASM_H_
#define V8_REGEXP_WASM_REGEXP_MACRO_ASSEMBLER_WASM_H_

#include <optional>

#include "src/codegen/macro-assembler.h"
#include "src/regexp/regexp-macro-assembler.h"

namespace v8 {
namespace internal {
namespace regexp {

class V8_EXPORT_PRIVATE RegExpMacroAssemblerWasm
    : public NativeRegExpMacroAssembler {
 public:
  RegExpMacroAssemblerWasm(Isolate* isolate, Zone* zone, Mode mode,
                           int registers_to_save);
  ~RegExpMacroAssemblerWasm() override;
  void AbortedCodeGeneration() override;
  void AdvanceCurrentPosition(int by) override;
  void AdvanceRegister(int reg, int by) override;
  void Backtrack() override;
  void Bind(Label* label) override;
  void CheckAtStart(int cp_offset, Label* on_at_start) override;
  void CheckCharacter(unsigned c, Label* on_equal) override;
  void CheckCharacterAfterAnd(unsigned c, unsigned mask,
                              Label* on_equal) override;
  void CheckCharacterGT(base::uc16 limit, Label* on_greater) override;
  void CheckCharacterLT(base::uc16 limit, Label* on_less) override;
  void CheckFixedLengthLoop(Label* on_tos_equals_current_position) override;
  void CheckNotAtStart(int cp_offset, Label* on_not_at_start) override;
  void CheckNotBackReference(int start_reg, bool read_backward,
                             Label* on_no_match) override;
  void CheckNotBackReferenceIgnoreCase(int start_reg, bool read_backward,
                                       bool unicode,
                                       Label* on_no_match) override;
  void CheckNotCharacter(unsigned c, Label* on_not_equal) override;
  void CheckNotCharacterAfterAnd(unsigned c, unsigned mask,
                                 Label* on_not_equal) override;
  void CheckNotCharacterAfterMinusAnd(base::uc16 c, base::uc16 minus,
                                      base::uc16 mask,
                                      Label* on_not_equal) override;
  void CheckCharacterInRange(base::uc16 from, base::uc16 to,
                             Label* on_in_range) override;
  void CheckCharacterNotInRange(base::uc16 from, base::uc16 to,
                                Label* on_not_in_range) override;
  bool CheckCharacterInRangeArray(const ZoneList<CharacterRange>* ranges,
                                  Label* on_in_range) override;
  bool CheckCharacterNotInRangeArray(const ZoneList<CharacterRange>* ranges,
                                     Label* on_not_in_range) override;
  void CheckBitInTable(Handle<ByteArray> table, Label* on_bit_set) override;
  void SkipUntilBitInTable(int cp_offset, Handle<ByteArray> table,
                           Handle<ByteArray> nibble_table, int advance_by,
                           int bounds_check_offset, Label* on_match,
                           Label* on_no_match) override;
  bool SkipUntilBitInTableUseSimd(int advance_by) override;
  void SkipUntilChar(int cp_offset, int advance_by, unsigned character,
                     int bounds_check_offset, Label* on_match,
                     Label* on_no_match) override;
  bool SkipUntilCharUseSimd(int advance_by) override;
  void SkipUntilCharSimd(int cp_offset, int advance_by, unsigned character,
                         int bounds_check_offset, Label* on_match,
                         Label* on_no_match) override;
  void SkipUntilCharAnd(int cp_offset, int advance_by, unsigned character,
                        unsigned mask, int bounds_check_offset, Label* on_match,
                        Label* on_no_match) override;
  bool SkipUntilCharAndUseSimd(int advance_by) override;
  void SkipUntilCharAndSimd(int cp_offset, int advance_by, unsigned character,
                            unsigned mask, int bounds_check_offset,
                            Label* on_match, Label* on_no_match) override;
  void SkipUntilCharOrChar(int cp_offset, int advance_by, unsigned char1,
                           unsigned char2, int bounds_check_offset,
                           Label* on_match, Label* on_no_match) override;
  bool SkipUntilCharOrCharUseSimd(int advance_by) override;
  void SkipUntilCharOrCharSimd(int cp_offset, int advance_by, unsigned char1,
                               unsigned char2, int bounds_check_offset,
                               Label* on_match, Label* on_no_match) override;
  void SkipUntilGtOrNotBitInTable(int cp_offset, int advance_by,
                                  unsigned character, Handle<ByteArray> table,
                                  int bounds_check_offset, Label* on_match,
                                  Label* on_no_match) override;
  void SkipUntilOneOfMasked(int cp_offset, int advance_by, unsigned both_chars,
                            unsigned both_mask, int max_offset, unsigned chars1,
                            unsigned mask1, unsigned chars2, unsigned mask2,
                            Label* on_match1, Label* on_match2,
                            Label* on_failure) override;
  void SkipUntilOneOfMasked3(const SkipUntilOneOfMasked3Args& args) override;
  void CheckPosition(int cp_offset, Label* on_outside_input) override;
  void CheckSpecialClassRanges(StandardCharacterSet type,
                               Label* on_no_match) override;
  void Fail() override;
  DirectHandle<HeapObject> GetCode(DirectHandle<RegExpData> re_data,
                                   Flags flags) override;
  void GoTo(Label* label) override;
  void IfRegisterGE(int reg, int comparand, Label* if_ge) override;
  void IfRegisterLT(int reg, int comparand, Label* if_lt) override;
  void IfRegisterEqPos(int reg, Label* if_eq) override;
  IrregexpImplementation Implementation() override;
  void LoadCurrentCharacterUnchecked(int cp_offset,
                                     int character_count) override;
  void PopCurrentPosition() override;
  void PopRegister(int register_index) override;
  void PushBacktrack(Label* label) override;
  void PushCurrentPosition() override;
  void PushRegister(int register_index,
                    StackCheckFlag check_stack_limit) override;
  void ReadCurrentPositionFromRegister(int reg) override;
  void ReadStackPointerFromRegister(int reg) override;
  void SetCurrentPositionFromEnd(int by) override;
  void SetRegister(int register_index, int to) override;
  bool Succeed() override;
  void WriteCurrentPositionToRegister(int reg, int cp_offset) override;
  void ClearRegisters(int reg_from, int reg_to) override;
  void WriteStackPointerToRegister(int reg) override;

  void RecordComment(std::string_view comment) override {
    masm_->RecordComment(comment);
  }
  MacroAssembler* masm() override { return masm_.get(); }

  static int CheckStackGuardState(Address* return_address, Address raw_code,
                                  Address re_frame, uintptr_t extra_space);

 private:
  static constexpr int kFramePointerOffset = 0;
  static constexpr int kFrameTypeOffset =
      kFramePointerOffset - kSystemPointerSize;
  static_assert(kFrameTypeOffset ==
                CommonFrameConstants::kContextOrFrameTypeOffset);
  static constexpr int kInputEndOffset = kFrameTypeOffset - kSystemPointerSize;
  static constexpr int kInputStartOffset = kInputEndOffset - kSystemPointerSize;
  static constexpr int kStartIndexOffset =
      kInputStartOffset - kSystemPointerSize;
  static constexpr int kInputStringOffset =
      kStartIndexOffset - kSystemPointerSize;
  static constexpr int kSuccessfulCapturesOffset =
      kInputStringOffset - kSystemPointerSize;
  static constexpr int kStringStartMinusOneOffset =
      kSuccessfulCapturesOffset - kSystemPointerSize;
  static constexpr int kBacktrackCountOffset =
      kStringStartMinusOneOffset - kSystemPointerSize;
  static constexpr int kRegExpStackBasePointerOffset =
      kBacktrackCountOffset - kSystemPointerSize;
  static constexpr int kRegisterOutputOffset =
      kRegExpStackBasePointerOffset - kSystemPointerSize;
  static constexpr int kNumOutputRegistersOffset =
      kRegisterOutputOffset - kSystemPointerSize;
  static constexpr int kDirectCallOffset =
      kNumOutputRegistersOffset - kSystemPointerSize;
  static constexpr int kIsolateOffset = kDirectCallOffset - kSystemPointerSize;
  static constexpr int kRegisterZeroOffset =
      kIsolateOffset - kSystemPointerSize;

  static constexpr int kRegExpCodeSize = 1024;
  static constexpr int kMaxInlinedBacktracks = 20;

  void CallCFunctionFromIrregexpCode(ExternalReference function,
                                     std::initializer_list<Register> arguments);

  void EmitBacktrackLimitCheck();
  void EmitBacktrackFastPath();
  void CheckStackLimit();
  void AssertAboveStackLimitMinusSlack();
  void CallCheckStackGuardState(int extra_space = 0);
  void CallIsCharacterInRangeArray(const ZoneList<CharacterRange>* ranges);

  void PushOutsideInputCondition(int cp_offset);
  void EmitSkipUntilBitInTableCore(int cp_offset, Handle<ByteArray> table,
                                   Handle<ByteArray> nibble_table,
                                   int advance_by, int bounds_check_offset,
                                   Label* on_match, Label* on_no_match,
                                   std::optional<uint32_t> exit_block_depth,
                                   bool tables_hoisted);

  int register_location(int register_index);
  void LoadRegister(Register dst, int register_index);
  void StoreRegister(int register_index, Register src);

  static constexpr Register current_input_offset() { return w6; }
  static constexpr Register current_character() { return w7; }
  static constexpr Register backtrack_stackpointer() { return w8; }
  static constexpr Register end_of_input_address() { return w9; }
  static constexpr Register saved_stack_pointer() { return w10; }
  static constexpr Register frame_pointer() { return kFramePointerRegister; }

  void PushCompare(Register lhs, int32_t rhs, WasmByte op);
  void PushCompare(Register lhs, Register rhs, WasmByte op);
  void BinopImm(Register dst, Register src, int32_t imm, WasmByte op);

  void BranchOrBacktrack(Label* to);

  void Push(Register source);
  void Pop(Register target);

  void LoadRegExpStackPointerFromMemory(Register dst);
  void StoreRegExpStackPointerToMemory(Register src, Register scratch);
  void PushRegExpBasePointer(Register stack_pointer, Register scratch);
  void PopRegExpBasePointer(Register stack_pointer_out, Register scratch);

  Isolate* isolate() const { return masm_->isolate(); }

  const std::unique_ptr<MacroAssembler> masm_;

  int num_registers_;
  const int num_saved_registers_;
  int inlined_backtrack_count_ = 0;

  Label entry_label_;
  Label start_label_;
  Label success_label_;
  Label backtrack_label_;
  Label backtrack_preempt_label_;
  Label exit_label_;
  Label return_w0_label_;
  Label exit_with_exception_label_;
  Label fallback_label_;
};

}  // namespace regexp
}  // namespace internal
}  // namespace v8

#endif  // V8_REGEXP_WASM_REGEXP_MACRO_ASSEMBLER_WASM_H_
