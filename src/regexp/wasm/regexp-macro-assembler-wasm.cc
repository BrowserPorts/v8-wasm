// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if V8_TARGET_ARCH_WASM

#include "src/regexp/wasm/regexp-macro-assembler-wasm.h"

#include "src/codegen/macro-assembler.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/heap/factory.h"
#include "src/logging/log.h"
#include "src/objects/code-inl.h"
#include "src/regexp/regexp-stack.h"

namespace v8 {
namespace internal {
namespace regexp {

#define __ ACCESS_MASM(masm_)

static_assert(kSystemPointerSize == kInt32Size);

RegExpMacroAssemblerWasm::RegExpMacroAssemblerWasm(Isolate* isolate, Zone* zone,
                                                   Mode mode,
                                                   int registers_to_save)
    : NativeRegExpMacroAssembler(isolate, zone, mode),
      masm_(std::make_unique<MacroAssembler>(
          isolate, CodeObjectRequired{true},
          NewAssemblerBuffer(kRegExpCodeSize))),
      num_registers_(registers_to_save),
      num_saved_registers_(registers_to_save) {
  DCHECK_EQ(0, registers_to_save % 2);
  __ CodeEntry();
  __ BeginUniformBodyDispatch();
  __ jmp(&entry_label_);
  __ bind(&start_label_);
}

RegExpMacroAssemblerWasm::~RegExpMacroAssemblerWasm() = default;

void RegExpMacroAssemblerWasm::AbortedCodeGeneration() {
  masm_->AbortedCodeGeneration();
  entry_label_.Unuse();
  start_label_.Unuse();
  success_label_.Unuse();
  backtrack_label_.Unuse();
  exit_label_.Unuse();
  check_preempt_label_.Unuse();
  stack_overflow_label_.Unuse();
  fallback_label_.Unuse();
}

void RegExpMacroAssemblerWasm::PushCompare(Register lhs, int32_t rhs,
                                           WasmByte op) {
  __ PushRegisterLocal(lhs);
  __ I32Const(rhs);
  __ emit_op(op);
}

void RegExpMacroAssemblerWasm::PushCompare(Register lhs, Register rhs,
                                           WasmByte op) {
  __ PushRegisterLocal(lhs);
  __ PushRegisterLocal(rhs);
  __ emit_op(op);
}

void RegExpMacroAssemblerWasm::BinopImm(Register dst, Register src, int32_t imm,
                                        WasmByte op) {
  __ PushRegisterLocal(src);
  __ I32Const(imm);
  __ emit_op(op);
  __ PopResultToRegister(dst);
}

int RegExpMacroAssemblerWasm::register_location(int register_index) {
  DCHECK(register_index < (1 << 30));
  if (num_registers_ <= register_index) {
    num_registers_ = register_index + 1;
  }
  return kRegisterZeroOffset - register_index * kSystemPointerSize;
}

void RegExpMacroAssemblerWasm::LoadRegister(Register dst, int register_index) {
  __ LoadWord(dst, frame_pointer(), register_location(register_index));
}

void RegExpMacroAssemblerWasm::StoreRegister(int register_index, Register src) {
  __ StoreWord(frame_pointer(), register_location(register_index), src);
}

void RegExpMacroAssemblerWasm::AdvanceCurrentPosition(int by) {
  if (by != 0) {
    __ AddImm(current_input_offset(), current_input_offset(), by * char_size());
  }
}

void RegExpMacroAssemblerWasm::AdvanceRegister(int reg, int by) {
  DCHECK_LE(0, reg);
  DCHECK_GT(num_registers_, reg);
  if (by != 0) {
    LoadRegister(w0, reg);
    __ AddImm(w0, w0, by);
    StoreRegister(reg, w0);
  }
}

void RegExpMacroAssemblerWasm::Backtrack() {
  CheckPreemption();
  if (has_backtrack_limit()) {
    __ LoadWord(w0, frame_pointer(), kBacktrackCountOffset);
    __ AddImm(w0, w0, 1);
    __ StoreWord(frame_pointer(), kBacktrackCountOffset, w0);
    PushCompare(w0, static_cast<int32_t>(backtrack_limit()), WasmByte::kI32Eq);
    __ RecordBranchHint(false);
    __ If();
    if (can_fallback()) {
      __ jmp(&fallback_label_);
    } else {
      Fail();
    }
    __ End();
  }
  Pop(w0);
  __ PushRegisterLocal(w0);
  __ JumpToDispatchSegment();
}

void RegExpMacroAssemblerWasm::Bind(Label* label) { __ bind(label); }

void RegExpMacroAssemblerWasm::CheckCharacter(uint32_t c, Label* on_equal) {
  PushCompare(current_character(), static_cast<int32_t>(c), WasmByte::kI32Eq);
  BranchOrBacktrack(on_equal);
}

void RegExpMacroAssemblerWasm::CheckCharacterGT(base::uc16 limit,
                                                Label* on_greater) {
  PushCompare(current_character(), limit, WasmByte::kI32GtU);
  BranchOrBacktrack(on_greater);
}

void RegExpMacroAssemblerWasm::CheckAtStart(int cp_offset, Label* on_at_start) {
  __ LoadWord(w1, frame_pointer(), kStringStartMinusOneOffset);
  __ AddImm(w0, current_input_offset(), -char_size() + cp_offset * char_size());
  PushCompare(w0, w1, WasmByte::kI32Eq);
  BranchOrBacktrack(on_at_start);
}

void RegExpMacroAssemblerWasm::CheckNotAtStart(int cp_offset,
                                               Label* on_not_at_start) {
  __ LoadWord(w1, frame_pointer(), kStringStartMinusOneOffset);
  __ AddImm(w0, current_input_offset(), -char_size() + cp_offset * char_size());
  PushCompare(w0, w1, WasmByte::kI32Ne);
  BranchOrBacktrack(on_not_at_start);
}

void RegExpMacroAssemblerWasm::CheckCharacterLT(base::uc16 limit,
                                                Label* on_less) {
  PushCompare(current_character(), limit, WasmByte::kI32LtU);
  BranchOrBacktrack(on_less);
}

void RegExpMacroAssemblerWasm::CheckFixedLengthLoop(Label* on_equal) {
  __ LoadWord(w0, backtrack_stackpointer(), 0);
  PushCompare(current_input_offset(), w0, WasmByte::kI32Eq);
  __ If();
  __ AddPointerImm(backtrack_stackpointer(), backtrack_stackpointer(),
                   kSystemPointerSize);
  __ End();
  PushCompare(current_input_offset(), w0, WasmByte::kI32Eq);
  BranchOrBacktrack(on_equal);
}

void RegExpMacroAssemblerWasm::CheckNotBackReferenceIgnoreCase(
    int start_reg, bool read_backward, bool unicode, Label* on_no_match) {
  Label fallthrough;
  LoadRegister(w0, start_reg);
  LoadRegister(w1, start_reg + 1);
  __ Sub(w1, w1, w0);

  PushCompare(w1, 0, WasmByte::kI32Eq);
  __ BranchIf(&fallthrough);

  if (read_backward) {
    __ LoadWord(w3, frame_pointer(), kStringStartMinusOneOffset);
    __ Add(w3, w3, w1);
    PushCompare(current_input_offset(), w3, WasmByte::kI32LeS);
    BranchOrBacktrack(on_no_match);
  } else {
    __ Add(w3, w1, current_input_offset());
    PushCompare(w3, 0, WasmByte::kI32GtS);
    BranchOrBacktrack(on_no_match);
  }

  if (mode() == LATIN1) {
    __ Add(w0, w0, end_of_input_address());
    __ Add(w2, end_of_input_address(), current_input_offset());
    if (read_backward) {
      __ Sub(w2, w2, w1);
    }
    __ Add(w1, w0, w1);

    __ Loop();
    __ Load(w3, w0, 0, WasmByte::kI32Load8U, 0);
    __ AddImm(w0, w0, char_size());
    __ Load(w4, w2, 0, WasmByte::kI32Load8U, 0);
    __ AddImm(w2, w2, char_size());
    __ Block();
    PushCompare(w4, w3, WasmByte::kI32Eq);
    __ BrIf(0);

    BinopImm(w3, w3, 0x20, WasmByte::kI32Or);
    BinopImm(w4, w4, 0x20, WasmByte::kI32Or);
    PushCompare(w4, w3, WasmByte::kI32Ne);
    BranchOrBacktrack(on_no_match);
    __ SubImm(w3, w3, 'a');
    PushCompare(w3, 'z' - 'a', WasmByte::kI32LeU);
    __ BrIf(0);
    __ SubImm(w3, w3, 224 - 'a');
    PushCompare(w3, 254 - 224, WasmByte::kI32GtU);
    BranchOrBacktrack(on_no_match);
    PushCompare(w3, 247 - 224, WasmByte::kI32Eq);
    BranchOrBacktrack(on_no_match);

    __ End();
    PushCompare(w0, w1, WasmByte::kI32LtU);
    __ BrIf(0);
    __ End();

    __ Sub(current_input_offset(), w2, end_of_input_address());
    if (read_backward) {
      LoadRegister(w0, start_reg);
      LoadRegister(w1, start_reg + 1);
      __ Add(current_input_offset(), current_input_offset(), w0);
      __ Sub(current_input_offset(), current_input_offset(), w1);
    }
  } else {
    DCHECK(mode() == UC16);
    __ Add(w0, w0, end_of_input_address());
    __ Move(w2, w1);
    __ Add(w1, current_input_offset(), end_of_input_address());
    if (read_backward) {
      __ Sub(w1, w1, w2);
    }
    __ LoadSystemPointer(w3, frame_pointer(), kIsolateOffset);
    {
      AllowExternalCallThatCantCauseGC scope(masm_.get());
      ExternalReference function =
          unicode
              ? ExternalReference::re_case_insensitive_compare_unicode()
              : ExternalReference::re_case_insensitive_compare_non_unicode();
      CallCFunctionFromIrregexpCode(function, {w0, w1, w2, w3});
    }

    PushCompare(w0, 0, WasmByte::kI32Eq);
    BranchOrBacktrack(on_no_match);

    if (read_backward) {
      __ Sub(current_input_offset(), current_input_offset(), w2);
    } else {
      __ Add(current_input_offset(), current_input_offset(), w2);
    }
  }

  __ bind(&fallthrough);
}

void RegExpMacroAssemblerWasm::CheckNotBackReference(int start_reg,
                                                     bool read_backward,
                                                     Label* on_no_match) {
  Label fallthrough;

  LoadRegister(w0, start_reg);
  LoadRegister(w1, start_reg + 1);
  __ Sub(w1, w1, w0);

  PushCompare(w1, 0, WasmByte::kI32Eq);
  __ BranchIf(&fallthrough);

  if (read_backward) {
    __ LoadWord(w3, frame_pointer(), kStringStartMinusOneOffset);
    __ Add(w3, w3, w1);
    PushCompare(current_input_offset(), w3, WasmByte::kI32LeS);
    BranchOrBacktrack(on_no_match);
  } else {
    __ Add(w3, w1, current_input_offset());
    PushCompare(w3, 0, WasmByte::kI32GtS);
    BranchOrBacktrack(on_no_match);
  }

  __ Add(w0, w0, end_of_input_address());
  __ Add(w2, end_of_input_address(), current_input_offset());
  if (read_backward) {
    __ Sub(w2, w2, w1);
  }
  __ Add(w1, w0, w1);

  const WasmByte load =
      mode() == LATIN1 ? WasmByte::kI32Load8U : WasmByte::kI32Load16U;
  __ Loop();
  __ Load(w3, w0, 0, load, 0);
  __ AddImm(w0, w0, char_size());
  __ Load(w4, w2, 0, load, 0);
  __ AddImm(w2, w2, char_size());
  PushCompare(w3, w4, WasmByte::kI32Ne);
  BranchOrBacktrack(on_no_match);
  PushCompare(w0, w1, WasmByte::kI32LtU);
  __ BrIf(0);
  __ End();

  __ Sub(current_input_offset(), w2, end_of_input_address());
  if (read_backward) {
    LoadRegister(w0, start_reg);
    LoadRegister(w1, start_reg + 1);
    __ Add(current_input_offset(), current_input_offset(), w0);
    __ Sub(current_input_offset(), current_input_offset(), w1);
  }

  __ bind(&fallthrough);
}

void RegExpMacroAssemblerWasm::CheckNotCharacter(unsigned c,
                                                 Label* on_not_equal) {
  PushCompare(current_character(), static_cast<int32_t>(c), WasmByte::kI32Ne);
  BranchOrBacktrack(on_not_equal);
}

void RegExpMacroAssemblerWasm::CheckCharacterAfterAnd(uint32_t c, uint32_t mask,
                                                      Label* on_equal) {
  BinopImm(w0, current_character(), static_cast<int32_t>(mask),
           WasmByte::kI32And);
  PushCompare(w0, static_cast<int32_t>(c), WasmByte::kI32Eq);
  BranchOrBacktrack(on_equal);
}

void RegExpMacroAssemblerWasm::CheckNotCharacterAfterAnd(unsigned c,
                                                         unsigned mask,
                                                         Label* on_not_equal) {
  BinopImm(w0, current_character(), static_cast<int32_t>(mask),
           WasmByte::kI32And);
  PushCompare(w0, static_cast<int32_t>(c), WasmByte::kI32Ne);
  BranchOrBacktrack(on_not_equal);
}

void RegExpMacroAssemblerWasm::CheckNotCharacterAfterMinusAnd(
    base::uc16 c, base::uc16 minus, base::uc16 mask, Label* on_not_equal) {
  DCHECK_GT(String::kMaxUtf16CodeUnit, minus);
  __ SubImm(w0, current_character(), minus);
  BinopImm(w0, w0, mask, WasmByte::kI32And);
  PushCompare(w0, c, WasmByte::kI32Ne);
  BranchOrBacktrack(on_not_equal);
}

void RegExpMacroAssemblerWasm::CheckCharacterInRange(base::uc16 from,
                                                     base::uc16 to,
                                                     Label* on_in_range) {
  __ SubImm(w0, current_character(), from);
  PushCompare(w0, to - from, WasmByte::kI32LeU);
  BranchOrBacktrack(on_in_range);
}

void RegExpMacroAssemblerWasm::CheckCharacterNotInRange(
    base::uc16 from, base::uc16 to, Label* on_not_in_range) {
  __ SubImm(w0, current_character(), from);
  PushCompare(w0, to - from, WasmByte::kI32GtU);
  BranchOrBacktrack(on_not_in_range);
}

void RegExpMacroAssemblerWasm::CallIsCharacterInRangeArray(
    const ZoneList<CharacterRange>* ranges) {
  __ Move(w1, GetOrAddRangeArray(ranges));
  CallCFunctionFromIrregexpCode(
      ExternalReference::re_is_character_in_range_array(),
      {current_character(), w1});
}

bool RegExpMacroAssemblerWasm::CheckCharacterInRangeArray(
    const ZoneList<CharacterRange>* ranges, Label* on_in_range) {
  CallIsCharacterInRangeArray(ranges);
  PushCompare(w0, 0, WasmByte::kI32Ne);
  BranchOrBacktrack(on_in_range);
  return true;
}

bool RegExpMacroAssemblerWasm::CheckCharacterNotInRangeArray(
    const ZoneList<CharacterRange>* ranges, Label* on_not_in_range) {
  CallIsCharacterInRangeArray(ranges);
  PushCompare(w0, 0, WasmByte::kI32Eq);
  BranchOrBacktrack(on_not_in_range);
  return true;
}

void RegExpMacroAssemblerWasm::CheckBitInTable(Handle<ByteArray> table,
                                               Label* on_bit_set) {
  __ Move(w0, table);
  if (mode() != LATIN1 || kTableMask != String::kMaxOneByteCharCode) {
    BinopImm(w1, current_character(), kTableSize - 1, WasmByte::kI32And);
    __ Add(w0, w0, w1);
  } else {
    __ Add(w0, w0, current_character());
  }
  __ Load(w0, w0, OFFSET_OF_DATA_START(ByteArray) - kHeapObjectTag,
          WasmByte::kI32Load8U, 0);
  PushCompare(w0, 0, WasmByte::kI32Ne);
  BranchOrBacktrack(on_bit_set);
}

namespace {

constexpr uint32_t kSimdI8x16Swizzle = 0x100;  // i8x16.relaxed_swizzle (indices guaranteed in 0..15)
constexpr uint32_t kSimdI8x16Splat = 0x0f;
constexpr uint32_t kSimdI16x8Splat = 0x10;
constexpr uint32_t kSimdI8x16Eq = 0x23;
constexpr uint32_t kSimdI16x8Eq = 0x2d;
constexpr uint32_t kSimdV128And = 0x4e;
constexpr uint32_t kSimdV128Or = 0x50;
constexpr uint32_t kSimdI8x16Bitmask = 0x64;
constexpr uint32_t kSimdI8x16ShrU = 0x6d;

}  // namespace

bool RegExpMacroAssemblerWasm::SkipUntilBitInTableUseSimd(int advance_by) {
  return v8_flags.regexp_simd && advance_by * char_size() == 1;
}

void RegExpMacroAssemblerWasm::SkipUntilBitInTable(
    int cp_offset, Handle<ByteArray> table, Handle<ByteArray> nibble_table,
    int advance_by, int bounds_check_offset, Label* on_match,
    Label* on_no_match) {
  __ Move(w2, table);
  __ AddImm(w2, w2, OFFSET_OF_DATA_START(ByteArray) - kHeapObjectTag);
  const int check_offset = bounds_check_offset == kDefaultBoundsCheckOffset
                               ? CalculateBoundsCheckOffset(cp_offset, 1)
                               : bounds_check_offset;
  if (check_offset < 0) {
    __ LoadWord(w3, frame_pointer(), kStringStartMinusOneOffset);
  }
  auto emit_scalar_step = [&]() {
    if (check_offset >= 0) {
      PushCompare(current_input_offset(), -check_offset * char_size(),
                  WasmByte::kI32GeS);
    } else {
      __ AddImm(w0, current_input_offset(), check_offset * char_size());
      PushCompare(w0, w3, WasmByte::kI32LeS);
    }
    BranchOrBacktrack(on_no_match);
    LoadCurrentCharacterUnchecked(cp_offset, 1);
    if (mode() != LATIN1 || kTableMask != String::kMaxOneByteCharCode) {
      BinopImm(w1, current_character(), kTableSize - 1, WasmByte::kI32And);
      __ Add(w0, w2, w1);
    } else {
      __ Add(w0, w2, current_character());
    }
    __ Load(w0, w0, 0, WasmByte::kI32Load8U, 0);
    PushCompare(w0, 0, WasmByte::kI32Ne);
    BranchOrBacktrack(on_match);
    AdvanceCurrentPosition(advance_by);
  };

  if (SkipUntilBitInTableUseSimd(advance_by) && !nibble_table.is_null() &&
      cp_offset >= 0 && check_offset >= 0) {
    // Check the first position in scalar mode to avoid SIMD setup cost on
    // immediate matches.
    emit_scalar_step();

    static constexpr int kVectorSize = 16;
    const int simd_check_offset = check_offset + kVectorSize - 1;
    PushCompare(current_input_offset(), -simd_check_offset, WasmByte::kI32LtS);
    __ If();
    // Hoist the 16-byte nibble table and masks into v128 locals.
    __ Move(w0, nibble_table);
    __ PushRegisterLocal(w0);
    __ SimdMemOp(Assembler::kSimd128LoadOpcode, 0,
                 OFFSET_OF_DATA_START(ByteArray) - kHeapObjectTag);
    __ PopResultToSimd128Register(d0);

    static constexpr uint8_t kNibbleMask[16] = {
        0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f,
        0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f, 0x0f};
    __ V128Const(kNibbleMask);
    __ PopResultToSimd128Register(d1);

    static constexpr uint8_t kHiNibbleLookup[16] = {
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80,
        0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80};
    __ V128Const(kHiNibbleLookup);
    __ PopResultToSimd128Register(d2);

    __ Loop();
    __ Add(w0, end_of_input_address(), current_input_offset());
    __ PushRegisterLocal(w0);
    __ SimdMemOp(Assembler::kSimd128LoadOpcode, 0,
                 static_cast<uint32_t>(cp_offset));
    __ PopResultToSimd128Register(d3);

    // row = nibble_table[input & 0x0f]
    __ PushSimd128RegisterLocal(d0);
    __ PushSimd128RegisterLocal(d3);
    __ PushSimd128RegisterLocal(d1);
    __ SimdOp(kSimdV128And);
    __ SimdOp(kSimdI8x16Swizzle);

    // bitmask = hi_nibble_lookup[input >> 4] = 1 << ((input >> 4) & 7)
    __ PushSimd128RegisterLocal(d2);
    __ PushSimd128RegisterLocal(d3);
    __ I32Const(4);
    __ SimdOp(kSimdI8x16ShrU);
    __ SimdOp(kSimdI8x16Swizzle);
    __ PopResultToSimd128Register(d4);

    // hit = ((row & bitmask) == bitmask), extract byte bitmask to w0.
    __ PushSimd128RegisterLocal(d4);
    __ SimdOp(kSimdV128And);
    __ PushSimd128RegisterLocal(d4);
    __ SimdOp(kSimdI8x16Eq);
    __ SimdOp(kSimdI8x16Bitmask);
    __ PopResultToRegister(w0);

    __ PushRegisterLocal(w0);
    __ If();
    __ PushRegisterLocal(current_input_offset());
    __ PushRegisterLocal(w0);
    __ emit_op(WasmByte::kI32Ctz);
    __ emit_op(WasmByte::kI32Add);
    __ PopResultToRegister(current_input_offset());
    GoTo(on_match);
    __ End();

    AdvanceCurrentPosition(kVectorSize);
    PushCompare(current_input_offset(), -simd_check_offset, WasmByte::kI32LtS);
    __ BrIf(0);
    __ End();  // Loop
    __ End();  // If
  }

  __ Loop();
  emit_scalar_step();
  __ Br(0);
  __ End();
}

bool RegExpMacroAssemblerWasm::SkipUntilCharUseSimd(int advance_by) {
  return v8_flags.regexp_simd && advance_by == 1;
}

void RegExpMacroAssemblerWasm::SkipUntilCharSimd(int cp_offset, int advance_by,
                                                 unsigned character,
                                                 int bounds_check_offset,
                                                 Label* on_match,
                                                 Label* on_no_match) {
  const int base_check_offset =
      bounds_check_offset == kDefaultBoundsCheckOffset
          ? CalculateBoundsCheckOffset(cp_offset, 1)
          : bounds_check_offset;
  if (cp_offset < 0 || base_check_offset < 0) return;
  if (mode() == LATIN1 && character > String::kMaxOneByteCharCode) return;

  static constexpr int kVectorSize = 16;
  const int chars_per_vector = kVectorSize / char_size();
  const int simd_check_offset = base_check_offset + chars_per_vector - 1;
  const uint32_t splat_op =
      mode() == LATIN1 ? kSimdI8x16Splat : kSimdI16x8Splat;
  const uint32_t eq_op = mode() == LATIN1 ? kSimdI8x16Eq : kSimdI16x8Eq;

  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ If();
  __ I32Const(static_cast<int32_t>(character));
  __ SimdOp(splat_op);
  __ PopResultToSimd128Register(d0);

  __ Loop();
  __ Add(w0, end_of_input_address(), current_input_offset());
  __ PushRegisterLocal(w0);
  __ SimdMemOp(Assembler::kSimd128LoadOpcode, 0,
               static_cast<uint32_t>(cp_offset * char_size()));
  __ PushSimd128RegisterLocal(d0);
  __ SimdOp(eq_op);
  __ SimdOp(kSimdI8x16Bitmask);
  __ PopResultToRegister(w0);

  __ PushRegisterLocal(w0);
  __ If();
  __ PushRegisterLocal(current_input_offset());
  __ PushRegisterLocal(w0);
  __ emit_op(WasmByte::kI32Ctz);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(current_input_offset());
  LoadCurrentCharacterUnchecked(cp_offset, 1);
  GoTo(on_match);
  __ End();

  AdvanceCurrentPosition(chars_per_vector);
  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ BrIf(0);
  __ End();  // Loop
  __ End();  // If
}

bool RegExpMacroAssemblerWasm::SkipUntilCharAndUseSimd(int advance_by) {
  return v8_flags.regexp_simd && advance_by == 1;
}

void RegExpMacroAssemblerWasm::SkipUntilCharAndSimd(
    int cp_offset, int advance_by, unsigned character, unsigned mask,
    int bounds_check_offset, Label* on_match, Label* on_no_match) {
  const int base_check_offset =
      bounds_check_offset == kDefaultBoundsCheckOffset
          ? CalculateBoundsCheckOffset(cp_offset, 1)
          : bounds_check_offset;
  if (cp_offset < 0 || base_check_offset < 0) return;
  if (mode() == LATIN1 && character > String::kMaxOneByteCharCode) return;

  static constexpr int kVectorSize = 16;
  const int chars_per_vector = kVectorSize / char_size();
  const int simd_check_offset = base_check_offset + chars_per_vector - 1;
  const uint32_t splat_op =
      mode() == LATIN1 ? kSimdI8x16Splat : kSimdI16x8Splat;
  const uint32_t eq_op = mode() == LATIN1 ? kSimdI8x16Eq : kSimdI16x8Eq;

  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ If();
  __ I32Const(static_cast<int32_t>(character));
  __ SimdOp(splat_op);
  __ PopResultToSimd128Register(d0);
  __ I32Const(static_cast<int32_t>(mask));
  __ SimdOp(splat_op);
  __ PopResultToSimd128Register(d1);

  __ Loop();
  __ Add(w0, end_of_input_address(), current_input_offset());
  __ PushRegisterLocal(w0);
  __ SimdMemOp(Assembler::kSimd128LoadOpcode, 0,
               static_cast<uint32_t>(cp_offset * char_size()));
  __ PushSimd128RegisterLocal(d1);
  __ SimdOp(kSimdV128And);
  __ PushSimd128RegisterLocal(d0);
  __ SimdOp(eq_op);
  __ SimdOp(kSimdI8x16Bitmask);
  __ PopResultToRegister(w0);

  __ PushRegisterLocal(w0);
  __ If();
  __ PushRegisterLocal(current_input_offset());
  __ PushRegisterLocal(w0);
  __ emit_op(WasmByte::kI32Ctz);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(current_input_offset());
  LoadCurrentCharacterUnchecked(cp_offset, 1);
  GoTo(on_match);
  __ End();

  AdvanceCurrentPosition(chars_per_vector);
  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ BrIf(0);
  __ End();  // Loop
  __ End();  // If
}

bool RegExpMacroAssemblerWasm::SkipUntilCharOrCharUseSimd(int advance_by) {
  return v8_flags.regexp_simd && advance_by == 1;
}

void RegExpMacroAssemblerWasm::SkipUntilCharOrCharSimd(
    int cp_offset, int advance_by, unsigned char1, unsigned char2,
    int bounds_check_offset, Label* on_match, Label* on_no_match) {
  const int base_check_offset =
      bounds_check_offset == kDefaultBoundsCheckOffset
          ? CalculateBoundsCheckOffset(cp_offset, 1)
          : bounds_check_offset;
  if (cp_offset < 0 || base_check_offset < 0) return;
  if (mode() == LATIN1 && (char1 > String::kMaxOneByteCharCode ||
                           char2 > String::kMaxOneByteCharCode)) {
    return;
  }

  static constexpr int kVectorSize = 16;
  const int chars_per_vector = kVectorSize / char_size();
  const int simd_check_offset = base_check_offset + chars_per_vector - 1;
  const uint32_t splat_op =
      mode() == LATIN1 ? kSimdI8x16Splat : kSimdI16x8Splat;
  const uint32_t eq_op = mode() == LATIN1 ? kSimdI8x16Eq : kSimdI16x8Eq;

  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ If();
  __ I32Const(static_cast<int32_t>(char1));
  __ SimdOp(splat_op);
  __ PopResultToSimd128Register(d0);
  __ I32Const(static_cast<int32_t>(char2));
  __ SimdOp(splat_op);
  __ PopResultToSimd128Register(d1);

  __ Loop();
  __ Add(w0, end_of_input_address(), current_input_offset());
  __ PushRegisterLocal(w0);
  __ SimdMemOp(Assembler::kSimd128LoadOpcode, 0,
               static_cast<uint32_t>(cp_offset * char_size()));
  __ PopResultToSimd128Register(d2);

  __ PushSimd128RegisterLocal(d2);
  __ PushSimd128RegisterLocal(d0);
  __ SimdOp(eq_op);
  __ PushSimd128RegisterLocal(d2);
  __ PushSimd128RegisterLocal(d1);
  __ SimdOp(eq_op);
  __ SimdOp(kSimdV128Or);
  __ SimdOp(kSimdI8x16Bitmask);
  __ PopResultToRegister(w0);

  __ PushRegisterLocal(w0);
  __ If();
  __ PushRegisterLocal(current_input_offset());
  __ PushRegisterLocal(w0);
  __ emit_op(WasmByte::kI32Ctz);
  __ emit_op(WasmByte::kI32Add);
  __ PopResultToRegister(current_input_offset());
  LoadCurrentCharacterUnchecked(cp_offset, 1);
  GoTo(on_match);
  __ End();

  AdvanceCurrentPosition(chars_per_vector);
  PushCompare(current_input_offset(), -simd_check_offset * char_size(),
              WasmByte::kI32LtS);
  __ BrIf(0);
  __ End();  // Loop
  __ End();  // If
}

void RegExpMacroAssemblerWasm::CheckSpecialClassRanges(
    StandardCharacterSet type, Label* on_no_match) {
  DCHECK(CanOptimizeSpecialClassRanges(type));
  switch (type) {
    case StandardCharacterSet::kWhitespace: {
      DCHECK_EQ(mode(), LATIN1);
      Label success;
      PushCompare(current_character(), ' ', WasmByte::kI32Eq);
      __ BranchIf(&success);
      __ SubImm(w0, current_character(), '\t');
      PushCompare(w0, '\r' - '\t', WasmByte::kI32LeU);
      __ BranchIf(&success);
      PushCompare(w0, 0x00A0 - '\t', WasmByte::kI32Ne);
      BranchOrBacktrack(on_no_match);
      __ bind(&success);
      break;
    }
    case StandardCharacterSet::kNotWhitespace:
      UNREACHABLE();
    case StandardCharacterSet::kDigit:
      __ SubImm(w0, current_character(), '0');
      PushCompare(w0, '9' - '0', WasmByte::kI32GtU);
      BranchOrBacktrack(on_no_match);
      break;
    case StandardCharacterSet::kNotDigit:
      __ SubImm(w0, current_character(), '0');
      PushCompare(w0, '9' - '0', WasmByte::kI32LeU);
      BranchOrBacktrack(on_no_match);
      break;
    case StandardCharacterSet::kNotLineTerminator: {
      BinopImm(w0, current_character(), 0x01, WasmByte::kI32Xor);
      __ SubImm(w0, w0, 0x0B);
      PushCompare(w0, 0x0C - 0x0B, WasmByte::kI32LeU);
      BranchOrBacktrack(on_no_match);
      if (mode() == UC16) {
        __ SubImm(w0, w0, 0x2028 - 0x0B);
        PushCompare(w0, 1, WasmByte::kI32LeU);
        BranchOrBacktrack(on_no_match);
      }
      break;
    }
    case StandardCharacterSet::kLineTerminator: {
      BinopImm(w0, current_character(), 0x01, WasmByte::kI32Xor);
      __ SubImm(w0, w0, 0x0B);
      if (mode() == LATIN1) {
        PushCompare(w0, 0x0C - 0x0B, WasmByte::kI32GtU);
        BranchOrBacktrack(on_no_match);
      } else {
        Label done;
        PushCompare(w0, 0x0C - 0x0B, WasmByte::kI32LeU);
        __ BranchIf(&done);
        __ SubImm(w0, w0, 0x2028 - 0x0B);
        PushCompare(w0, 1, WasmByte::kI32GtU);
        BranchOrBacktrack(on_no_match);
        __ bind(&done);
      }
      break;
    }
    case StandardCharacterSet::kWord: {
      if (mode() != LATIN1) {
        PushCompare(current_character(), 'z', WasmByte::kI32GtU);
        BranchOrBacktrack(on_no_match);
      }
      __ LoadAddress(w0, ExternalReference::re_word_character_map());
      __ Add(w0, w0, current_character());
      __ Load(w0, w0, 0, WasmByte::kI32Load8U, 0);
      PushCompare(w0, 0, WasmByte::kI32Eq);
      BranchOrBacktrack(on_no_match);
      break;
    }
    case StandardCharacterSet::kNotWord: {
      Label done;
      if (mode() != LATIN1) {
        PushCompare(current_character(), 'z', WasmByte::kI32GtU);
        __ BranchIf(&done);
      }
      __ LoadAddress(w0, ExternalReference::re_word_character_map());
      __ Add(w0, w0, current_character());
      __ Load(w0, w0, 0, WasmByte::kI32Load8U, 0);
      PushCompare(w0, 0, WasmByte::kI32Ne);
      BranchOrBacktrack(on_no_match);
      if (mode() != LATIN1) {
        __ bind(&done);
      }
      break;
    }
    case StandardCharacterSet::kEverything:
      break;
  }
}

void RegExpMacroAssemblerWasm::Fail() {
  __ Move(w0, FAILURE);
  __ jmp(&exit_label_);
}

void RegExpMacroAssemblerWasm::LoadRegExpStackPointerFromMemory(Register dst) {
  __ LoadAddress(
      dst, ExternalReference::address_of_regexp_stack_stack_pointer(isolate()));
  __ LoadSystemPointer(dst, dst, 0);
}

void RegExpMacroAssemblerWasm::StoreRegExpStackPointerToMemory(
    Register src, Register scratch) {
  __ LoadAddress(
      scratch,
      ExternalReference::address_of_regexp_stack_stack_pointer(isolate()));
  __ StoreSystemPointer(scratch, 0, src);
}

void RegExpMacroAssemblerWasm::PushRegExpBasePointer(Register stack_pointer,
                                                     Register scratch) {
  __ LoadAddress(
      scratch,
      ExternalReference::address_of_regexp_stack_memory_top_address(isolate()));
  __ LoadSystemPointer(scratch, scratch, 0);
  __ Sub(scratch, stack_pointer, scratch);
  __ StoreWord(frame_pointer(), kRegExpStackBasePointerOffset, scratch);
}

void RegExpMacroAssemblerWasm::PopRegExpBasePointer(Register stack_pointer_out,
                                                    Register scratch) {
  __ LoadWord(stack_pointer_out, frame_pointer(),
              kRegExpStackBasePointerOffset);
  __ LoadAddress(
      scratch,
      ExternalReference::address_of_regexp_stack_memory_top_address(isolate()));
  __ LoadSystemPointer(scratch, scratch, 0);
  __ Add(stack_pointer_out, stack_pointer_out, scratch);
  StoreRegExpStackPointerToMemory(stack_pointer_out, scratch);
}

DirectHandle<HeapObject> RegExpMacroAssemblerWasm::GetCode(
    DirectHandle<RegExpData> re_data, Flags flags) {
  Label return_w0;

  __ bind(&entry_label_);

  __ EnterFrame(StackFrame::IRREGEXP);
  static_assert(kInputEndOffset == kFrameTypeOffset - kSystemPointerSize);
  static_assert(kInputStartOffset == kInputEndOffset - kSystemPointerSize);
  static_assert(kStartIndexOffset == kInputStartOffset - kSystemPointerSize);
  static_assert(kInputStringOffset == kStartIndexOffset - kSystemPointerSize);
  static_assert(kSuccessfulCapturesOffset ==
                kInputStringOffset - kSystemPointerSize);
  static_assert(kStringStartMinusOneOffset ==
                kSuccessfulCapturesOffset - kSystemPointerSize);
  static_assert(kBacktrackCountOffset ==
                kStringStartMinusOneOffset - kSystemPointerSize);
  static_assert(kRegExpStackBasePointerOffset ==
                kBacktrackCountOffset - kSystemPointerSize);
  static_assert(kRegisterOutputOffset ==
                kRegExpStackBasePointerOffset - kSystemPointerSize);
  static_assert(kNumOutputRegistersOffset ==
                kRegisterOutputOffset - kSystemPointerSize);
  static_assert(kDirectCallOffset ==
                kNumOutputRegistersOffset - kSystemPointerSize);
  static_assert(kIsolateOffset == kDirectCallOffset - kSystemPointerSize);
  // Allocate all 12 RegExp frame slots with a single __stack_pointer update
  // instead of 12 PushSystemPointer calls (36 global ops -> 2).
  __ Move(w15, kStackPointerRegister);
  __ SubImm(w15, w15, 12 * kSystemPointerSize);
  __ Move(kStackPointerRegister, w15);
  __ StoreWord(w15, 11 * kSystemPointerSize, w3);
  __ StoreWord(w15, 10 * kSystemPointerSize, w2);
  __ StoreWord(w15, 9 * kSystemPointerSize, w1);
  __ StoreWord(w15, 8 * kSystemPointerSize, w0);
  __ Move(w0, 0);
  __ StoreWord(w15, 7 * kSystemPointerSize, w0);
  __ StoreWord(w15, 6 * kSystemPointerSize, w0);
  __ StoreWord(w15, 5 * kSystemPointerSize, w0);
  __ StoreWord(w15, 4 * kSystemPointerSize, w0);
  __ StoreWord(w15, 3 * kSystemPointerSize, w4);
  __ StoreWord(w15, 2 * kSystemPointerSize, w5);
  __ StoreWord(w15, 1 * kSystemPointerSize, w6);
  __ StoreWord(w15, 0, w7);

  LoadRegExpStackPointerFromMemory(backtrack_stackpointer());
  PushRegExpBasePointer(backtrack_stackpointer(), w1);

  {
    Label stack_limit_hit, stack_ok;
    const int extra_space_for_variables = num_registers_ * kSystemPointerSize;

    __ LoadAddress(w0, ExternalReference::address_of_jslimit(isolate()));
    __ LoadSystemPointer(w0, w0, 0);
    PushCompare(kStackPointerRegister, w0, WasmByte::kI32LeU);
    __ PushHostStackAvailable();
    __ emit_op(WasmByte::kI32Eqz);
    __ emit_op(WasmByte::kI32Or);
    __ BranchIf(&stack_limit_hit);
    __ Sub(w0, kStackPointerRegister, w0);
    PushCompare(w0, extra_space_for_variables, WasmByte::kI32GeU);
    __ BranchIf(&stack_ok);
    __ Move(w0, EXCEPTION);
    __ jmp(&return_w0);

    __ bind(&stack_limit_hit);
    StoreRegExpStackPointerToMemory(backtrack_stackpointer(), w1);
    CallCheckStackGuardState(extra_space_for_variables);
    PushCompare(w0, 0, WasmByte::kI32Ne);
    __ BranchIf(&return_w0);
    LoadRegExpStackPointerFromMemory(backtrack_stackpointer());

    __ bind(&stack_ok);
  }

  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -num_registers_ * kSystemPointerSize);
  __ LoadSystemPointer(end_of_input_address(), frame_pointer(),
                       kInputEndOffset);
  __ LoadSystemPointer(w0, frame_pointer(), kInputStartOffset);
  __ Sub(current_input_offset(), w0, end_of_input_address());
  __ LoadWord(w1, frame_pointer(), kStartIndexOffset);
  __ SubImm(w0, current_input_offset(), char_size());
  if (mode() == UC16) {
    BinopImm(w2, w1, 1, WasmByte::kI32Shl);
    __ Sub(w0, w0, w2);
  } else {
    __ Sub(w0, w0, w1);
  }
  __ StoreWord(frame_pointer(), kStringStartMinusOneOffset, w0);

  Label load_char_start_regexp;
  {
    Label start_regexp;
    PushCompare(w1, 0, WasmByte::kI32Ne);
    __ BranchIf(&load_char_start_regexp);
    __ Move(current_character(), '\n');
    __ jmp(&start_regexp);

    __ bind(&load_char_start_regexp);
    LoadCurrentCharacterUnchecked(-1, 1);
    __ bind(&start_regexp);
  }

  if (num_saved_registers_ > 0) {
    if (num_saved_registers_ > 8) {
      __ AddPointerImm(w1, frame_pointer(), kRegisterZeroOffset);
      __ Move(w2, num_saved_registers_);
      __ Loop();
      __ StoreWord(w1, 0, w0);
      __ AddPointerImm(w1, w1, -kSystemPointerSize);
      __ SubImm(w2, w2, 1);
      PushCompare(w2, 0, WasmByte::kI32Ne);
      __ BrIf(0);
      __ End();
    } else {
      for (int i = 0; i < num_saved_registers_; i++) {
        StoreRegister(i, w0);
      }
    }
  }

  __ jmp(&start_label_);

  if (success_label_.is_linked()) {
    __ bind(&success_label_);
    if (num_saved_registers_ > 0) {
      __ LoadSystemPointer(w1, frame_pointer(), kInputStartOffset);
      __ LoadSystemPointer(w0, frame_pointer(), kRegisterOutputOffset);
      __ LoadWord(w2, frame_pointer(), kStartIndexOffset);
      __ Sub(w1, end_of_input_address(), w1);
      if (mode() == UC16) {
        BinopImm(w1, w1, 1, WasmByte::kI32ShrU);
      }
      __ Add(w1, w1, w2);

      DCHECK_EQ(0, num_saved_registers_ % 2);
      for (int i = 0; i < num_saved_registers_; i += 2) {
        LoadRegister(w2, i);
        LoadRegister(w3, i + 1);
        if (i == 0 && global_with_zero_length_check()) {
          __ Move(w4, w2);
        }
        if (mode() == UC16) {
          BinopImm(w2, w2, 1, WasmByte::kI32ShrS);
          BinopImm(w3, w3, 1, WasmByte::kI32ShrS);
        }
        __ Add(w2, w1, w2);
        __ Add(w3, w1, w3);
        __ StoreWord(w0, 0, w2);
        __ StoreWord(w0, kInt32Size, w3);
        __ AddPointerImm(w0, w0, 2 * kInt32Size);
      }
    }

    if (global()) {
      __ LoadWord(w0, frame_pointer(), kSuccessfulCapturesOffset);
      __ LoadWord(w1, frame_pointer(), kNumOutputRegistersOffset);
      __ LoadSystemPointer(w2, frame_pointer(), kRegisterOutputOffset);
      __ AddImm(w0, w0, 1);
      __ StoreWord(frame_pointer(), kSuccessfulCapturesOffset, w0);
      __ SubImm(w1, w1, num_saved_registers_);
      PushCompare(w1, num_saved_registers_, WasmByte::kI32LtS);
      __ BranchIf(&return_w0);

      __ StoreWord(frame_pointer(), kNumOutputRegistersOffset, w1);
      __ AddPointerImm(w2, w2, num_saved_registers_ * kInt32Size);
      __ StoreSystemPointer(frame_pointer(), kRegisterOutputOffset, w2);

      PopRegExpBasePointer(backtrack_stackpointer(), w2);

      Label reload_string_start_minus_one;

      if (global_with_zero_length_check()) {
        PushCompare(current_input_offset(), w4, WasmByte::kI32Ne);
        __ BranchIf(&reload_string_start_minus_one);
        PushCompare(current_input_offset(), 0, WasmByte::kI32Eq);
        __ BranchIf(&exit_label_);
        Label advance;
        __ bind(&advance);
        __ AddImm(current_input_offset(), current_input_offset(), char_size());
        if (global_unicode()) CheckNotInSurrogatePair(0, &advance);
      }

      __ bind(&reload_string_start_minus_one);
      __ LoadWord(w0, frame_pointer(), kStringStartMinusOneOffset);

      __ jmp(&load_char_start_regexp);
    } else {
      __ Move(w0, SUCCESS);
    }
  }

  __ bind(&exit_label_);
  if (global()) {
    __ LoadWord(w0, frame_pointer(), kSuccessfulCapturesOffset);
  }

  __ bind(&return_w0);
  PopRegExpBasePointer(backtrack_stackpointer(), w2);

  __ LeaveFrame(StackFrame::IRREGEXP);
  __ Ret();

  if (backtrack_label_.is_linked()) {
    __ bind(&backtrack_label_);
    Backtrack();
  }

  Label exit_with_exception;

  if (check_preempt_label_.is_linked()) {
    SafeCallTarget(&check_preempt_label_);
    StoreRegExpStackPointerToMemory(backtrack_stackpointer(), w1);
    CallCheckStackGuardState();
    PushCompare(w0, 0, WasmByte::kI32Ne);
    __ BranchIf(&return_w0);
    LoadRegExpStackPointerFromMemory(backtrack_stackpointer());
    __ LoadSystemPointer(end_of_input_address(), frame_pointer(),
                         kInputEndOffset);
    SafeReturn();
  }

  if (stack_overflow_label_.is_linked()) {
    SafeCallTarget(&stack_overflow_label_);
    StoreRegExpStackPointerToMemory(backtrack_stackpointer(), w1);
    __ LoadSystemPointer(w0, frame_pointer(), kIsolateOffset);
    CallCFunctionFromIrregexpCode(ExternalReference::re_grow_stack(), {w0});
    PushCompare(w0, 0, WasmByte::kI32Eq);
    __ BranchIf(&exit_with_exception);
    __ Move(backtrack_stackpointer(), w0);
    SafeReturn();
  }

  if (exit_with_exception.is_linked()) {
    __ bind(&exit_with_exception);
    __ Move(w0, EXCEPTION);
    __ jmp(&return_w0);
  }

  if (fallback_label_.is_linked()) {
    __ bind(&fallback_label_);
    __ Move(w0, FALLBACK_TO_EXPERIMENTAL);
    __ jmp(&return_w0);
  }

  __ EndLabelDispatch();
  __ Trap();
  __ FinishUniformBody();
  __ End();

  CodeDesc code_desc;
  masm_->GetCode(isolate(), &code_desc);
  Handle<Code> code =
      Factory::CodeBuilder(isolate(), code_desc, CodeKind::REGEXP)
          .set_self_reference(masm_->CodeObject())
          .set_empty_source_position_table()
          .Build();
  LogCode(masm_->isolate(), code, re_data, flags);
  return Cast<HeapObject>(code);
}

void RegExpMacroAssemblerWasm::GoTo(Label* to) {
  if (to == nullptr) {
    Backtrack();
    return;
  }
  __ jmp(to);
}

void RegExpMacroAssemblerWasm::IfRegisterGE(int reg, int comparand,
                                            Label* if_ge) {
  LoadRegister(w0, reg);
  PushCompare(w0, comparand, WasmByte::kI32GeS);
  BranchOrBacktrack(if_ge);
}

void RegExpMacroAssemblerWasm::IfRegisterLT(int reg, int comparand,
                                            Label* if_lt) {
  LoadRegister(w0, reg);
  PushCompare(w0, comparand, WasmByte::kI32LtS);
  BranchOrBacktrack(if_lt);
}

void RegExpMacroAssemblerWasm::IfRegisterEqPos(int reg, Label* if_eq) {
  LoadRegister(w0, reg);
  PushCompare(w0, current_input_offset(), WasmByte::kI32Eq);
  BranchOrBacktrack(if_eq);
}

RegExpMacroAssembler::IrregexpImplementation
RegExpMacroAssemblerWasm::Implementation() {
  return kWasmImplementation;
}

void RegExpMacroAssemblerWasm::PopCurrentPosition() {
  Pop(current_input_offset());
}

void RegExpMacroAssemblerWasm::PopRegister(int register_index) {
  Pop(w0);
  StoreRegister(register_index, w0);
}

void RegExpMacroAssemblerWasm::PushBacktrack(Label* label) {
  __ AddPointerImm(backtrack_stackpointer(), backtrack_stackpointer(),
                   -kSystemPointerSize);
  __ PushRegisterLocal(backtrack_stackpointer());
  __ PushDispatchSegment(label);
  __ MemOp(WasmByte::kI32Store, 2, 0);
  CheckStackLimit();
}

void RegExpMacroAssemblerWasm::PushCurrentPosition() {
  Push(current_input_offset());
  CheckStackLimit();
}

void RegExpMacroAssemblerWasm::PushRegister(int register_index,
                                            StackCheckFlag check_stack_limit) {
  LoadRegister(w0, register_index);
  Push(w0);
  if (check_stack_limit == StackCheckFlag::kCheckStackLimit) {
    CheckStackLimit();
  } else if (V8_UNLIKELY(v8_flags.slow_debug_code)) {
    AssertAboveStackLimitMinusSlack();
  }
}

void RegExpMacroAssemblerWasm::ReadCurrentPositionFromRegister(int reg) {
  LoadRegister(current_input_offset(), reg);
}

void RegExpMacroAssemblerWasm::WriteStackPointerToRegister(int reg) {
  __ LoadAddress(
      w1,
      ExternalReference::address_of_regexp_stack_memory_top_address(isolate()));
  __ LoadSystemPointer(w1, w1, 0);
  __ Sub(w0, backtrack_stackpointer(), w1);
  StoreRegister(reg, w0);
}

void RegExpMacroAssemblerWasm::ReadStackPointerFromRegister(int reg) {
  __ LoadAddress(
      w0,
      ExternalReference::address_of_regexp_stack_memory_top_address(isolate()));
  __ LoadSystemPointer(w0, w0, 0);
  LoadRegister(backtrack_stackpointer(), reg);
  __ Add(backtrack_stackpointer(), backtrack_stackpointer(), w0);
}

void RegExpMacroAssemblerWasm::SetCurrentPositionFromEnd(int by) {
  Label after_position;
  PushCompare(current_input_offset(), -by * char_size(), WasmByte::kI32GeS);
  __ BranchIf(&after_position);
  __ Move(current_input_offset(), -by * char_size());
  LoadCurrentCharacterUnchecked(-1, 1);
  __ bind(&after_position);
}

void RegExpMacroAssemblerWasm::SetRegister(int register_index, int to) {
  DCHECK(register_index >= num_saved_registers_);
  __ Move(w0, to);
  StoreRegister(register_index, w0);
}

bool RegExpMacroAssemblerWasm::Succeed() {
  __ jmp(&success_label_);
  return global();
}

void RegExpMacroAssemblerWasm::WriteCurrentPositionToRegister(int reg,
                                                              int cp_offset) {
  if (cp_offset == 0) {
    StoreRegister(reg, current_input_offset());
  } else {
    __ AddImm(w0, current_input_offset(), cp_offset * char_size());
    StoreRegister(reg, w0);
  }
}

void RegExpMacroAssemblerWasm::ClearRegisters(int reg_from, int reg_to) {
  DCHECK(reg_from <= reg_to);
  __ LoadWord(w0, frame_pointer(), kStringStartMinusOneOffset);
  for (int reg = reg_from; reg <= reg_to; reg++) {
    StoreRegister(reg, w0);
  }
}

void RegExpMacroAssemblerWasm::CallCFunctionFromIrregexpCode(
    ExternalReference function, std::initializer_list<Register> arguments) {
  __ Move(saved_stack_pointer(), kStackPointerRegister);
  __ PushRegisterLocal(kStackPointerRegister);
  __ I32Const(-base::OS::ActivationFrameAlignment());
  __ emit_op(WasmByte::kI32And);
  __ PopResultToRegister(kStackPointerRegister);
  for (Register argument : arguments) {
    __ PushRegisterLocal(argument);
  }
  __ LoadAddress(w15, function);
  __ PushRegisterLocal(w15);
  __ CallCFunction(wasm_builtin_abi::I32CallTypeIndex(
      static_cast<uint32_t>(arguments.size())));
  __ PopResultToRegister(w0);
  __ Move(kStackPointerRegister, saved_stack_pointer());
}

void RegExpMacroAssemblerWasm::CallCheckStackGuardState(int extra_space) {
  DCHECK(!isolate()->IsGeneratingEmbeddedBuiltins());
  DCHECK(!masm_->options().isolate_independent_code);

  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  __ StoreCodeEntry(kStackPointerRegister, 0);
  __ Move(w0, kStackPointerRegister);
  __ Move(w1, masm_->CodeObject());
  __ Move(w2, frame_pointer());
  __ Move(w3, extra_space);
  CallCFunctionFromIrregexpCode(ExternalReference::re_check_stack_guard_state(),
                                {w0, w1, w2, w3});
  __ LoadCodeEntry(kStackPointerRegister, 0);
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   kSystemPointerSize);
}

template <typename T>
static T& frame_entry(Address re_frame, int frame_offset) {
  return *reinterpret_cast<T*>(re_frame + frame_offset);
}

template <typename T>
static T* frame_entry_address(Address re_frame, int frame_offset) {
  return reinterpret_cast<T*>(re_frame + frame_offset);
}

int RegExpMacroAssemblerWasm::CheckStackGuardState(Address* return_address,
                                                   Address raw_code,
                                                   Address re_frame,
                                                   uintptr_t extra_space) {
  Tagged<InstructionStream> re_code = SbxCast<InstructionStream>(
      TrustedCast<TrustedObject>(Tagged<Object>(raw_code)));
  return NativeRegExpMacroAssembler::CheckStackGuardState(
      frame_entry<Isolate*>(re_frame, kIsolateOffset),
      frame_entry<int>(re_frame, kStartIndexOffset),
      static_cast<RegExp::CallOrigin>(
          frame_entry<int>(re_frame, kDirectCallOffset)),
      return_address, re_code,
      frame_entry_address<Address>(re_frame, kInputStringOffset),
      frame_entry_address<const uint8_t*>(re_frame, kInputStartOffset),
      frame_entry_address<const uint8_t*>(re_frame, kInputEndOffset),
      extra_space);
}

void RegExpMacroAssemblerWasm::CheckPosition(int cp_offset,
                                             Label* on_outside_input) {
  if (cp_offset >= 0) {
    PushCompare(current_input_offset(), -cp_offset * char_size(),
                WasmByte::kI32GeS);
    BranchOrBacktrack(on_outside_input);
  } else {
    __ LoadWord(w1, frame_pointer(), kStringStartMinusOneOffset);
    __ AddImm(w0, current_input_offset(), cp_offset * char_size());
    PushCompare(w0, w1, WasmByte::kI32LeS);
    BranchOrBacktrack(on_outside_input);
  }
}

void RegExpMacroAssemblerWasm::BranchOrBacktrack(Label* to) {
  __ BranchIf(to == nullptr ? &backtrack_label_ : to);
}

void RegExpMacroAssemblerWasm::SafeCall(Label* to) {
  Label return_point;
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  __ PushRegisterLocal(kStackPointerRegister);
  __ PushDispatchSegment(&return_point);
  __ MemOp(WasmByte::kI32Store, 2, 0);
  __ jmp(to);
  __ bind(&return_point);
}

void RegExpMacroAssemblerWasm::SafeReturn() {
  __ LoadWord(w15, kStackPointerRegister, 0);
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   kSystemPointerSize);
  __ PushRegisterLocal(w15);
  __ JumpToDispatchSegment();
}

void RegExpMacroAssemblerWasm::SafeCallTarget(Label* name) { __ bind(name); }

void RegExpMacroAssemblerWasm::Push(Register source) {
  DCHECK(source != backtrack_stackpointer());
  __ AddPointerImm(backtrack_stackpointer(), backtrack_stackpointer(),
                   -kSystemPointerSize);
  __ StoreWord(backtrack_stackpointer(), 0, source);
}

void RegExpMacroAssemblerWasm::Pop(Register target) {
  DCHECK(target != backtrack_stackpointer());
  __ LoadWord(target, backtrack_stackpointer(), 0);
  __ AddPointerImm(backtrack_stackpointer(), backtrack_stackpointer(),
                   kSystemPointerSize);
}

void RegExpMacroAssemblerWasm::CheckPreemption() {
  Label return_point;
  __ LoadAddress(w0, ExternalReference::address_of_jslimit(isolate()));
  __ LoadSystemPointer(w0, w0, 0);
  PushCompare(kStackPointerRegister, w0, WasmByte::kI32GtU);
  __ PushHostStackAvailable();
  __ emit_op(WasmByte::kI32And);
  __ emit_op(WasmByte::kI32Eqz);
  __ RecordBranchHint(false);
  __ If();
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  __ PushRegisterLocal(kStackPointerRegister);
  __ PushDispatchSegment(&return_point);
  __ MemOp(WasmByte::kI32Store, 2, 0);
  __ jmp(&check_preempt_label_);
  __ End();
  __ bind(&return_point);
}

void RegExpMacroAssemblerWasm::CheckStackLimit() {
  Label return_point;
  __ LoadAddress(
      w0, ExternalReference::address_of_regexp_stack_limit_address(isolate()));
  __ LoadSystemPointer(w0, w0, 0);
  PushCompare(backtrack_stackpointer(), w0, WasmByte::kI32LeU);
  __ RecordBranchHint(false);
  __ If();
  __ AddPointerImm(kStackPointerRegister, kStackPointerRegister,
                   -kSystemPointerSize);
  __ PushRegisterLocal(kStackPointerRegister);
  __ PushDispatchSegment(&return_point);
  __ MemOp(WasmByte::kI32Store, 2, 0);
  __ jmp(&stack_overflow_label_);
  __ End();
  __ bind(&return_point);
}

void RegExpMacroAssemblerWasm::AssertAboveStackLimitMinusSlack() {
  DCHECK(v8_flags.slow_debug_code);
  Label no_stack_overflow;
  ASM_CODE_COMMENT_STRING(masm_.get(), "AssertAboveStackLimitMinusSlack");
  __ LoadAddress(
      w0, ExternalReference::address_of_regexp_stack_limit_address(isolate()));
  __ LoadSystemPointer(w0, w0, 0);
  __ SubImm(w0, w0, Stack::kStackLimitSlackSize);
  PushCompare(backtrack_stackpointer(), w0, WasmByte::kI32GtU);
  __ BranchIf(&no_stack_overflow);
  __ DebugBreak();
  __ bind(&no_stack_overflow);
}

void RegExpMacroAssemblerWasm::LoadCurrentCharacterUnchecked(int cp_offset,
                                                             int characters) {
  __ Add(w5, end_of_input_address(), current_input_offset());
  const int32_t offset = cp_offset * char_size();
  WasmByte load;
  if (mode() == LATIN1) {
    if (characters == 4) {
      load = WasmByte::kI32Load;
    } else if (characters == 2) {
      load = WasmByte::kI32Load16U;
    } else {
      DCHECK_EQ(1, characters);
      load = WasmByte::kI32Load8U;
    }
  } else {
    DCHECK(mode() == UC16);
    if (characters == 2) {
      load = WasmByte::kI32Load;
    } else {
      DCHECK_EQ(1, characters);
      load = WasmByte::kI32Load16U;
    }
  }
  __ Load(current_character(), w5, offset, load, 0);
}

#undef __

}  // namespace regexp
}  // namespace internal
}  // namespace v8

#endif
