// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/interface-descriptors-inl.h"
#include "src/deoptimizer/deoptimizer.h"
#include "src/maglev/maglev-assembler-inl.h"
#include "src/maglev/maglev-graph.h"

namespace v8 {
namespace internal {
namespace maglev {

#define __ masm->

namespace {

void SubSizeAndTagObject(MaglevAssembler* masm, Register object,
                         Register size_in_bytes) {
  __ Sub(object, object, size_in_bytes);
  __ AddImm(object, object, kHeapObjectTag);
}

void SubSizeAndTagObject(MaglevAssembler* masm, Register object,
                         int size_in_bytes) {
  __ AddImm(object, object, kHeapObjectTag - size_in_bytes);
}

template <typename T>
void AllocateRaw(MaglevAssembler* masm, Isolate* isolate,
                 RegisterSnapshot register_snapshot, Register object,
                 T size_in_bytes, AllocationType alloc_type,
                 AllocationAlignment alignment) {
  DCHECK(masm->allow_allocate());
  DCHECK_EQ(alignment, kTaggedAligned);
  if (v8_flags.single_generation) {
    alloc_type = AllocationType::kOld;
  }
  IsolateFieldId top = SpaceAllocationTopAddress(alloc_type);
  IsolateFieldId limit = SpaceAllocationLimitAddress(alloc_type);
  ZoneLabelRef done(masm);
  Register new_top = object;
  __ LoadWord(object, kRootRegister, IsolateData::GetOffset(top));
  if constexpr (std::is_same_v<T, Register>) {
    __ Add(new_top, object, size_in_bytes);
  } else {
    __ AddImm(new_top, object, size_in_bytes);
  }
  __ LoadWord(w15, kRootRegister, IsolateData::GetOffset(limit));
  if (__ structured_maglev_active()) {
    __ PushRegisterLocal(new_top);
    __ PushRegisterLocal(w15);
    __ emit_op(WasmByte::kI32GeU);
    __ RecordBranchHint(false);
    __ If();
    {
      register_snapshot.live_registers.clear(object);
      register_snapshot.live_tagged_registers.clear(object);
      SaveRegisterStateForCall save_register_state(masm, register_snapshot);
      using D = AllocateDescriptor;
      __ Move(D::GetRegisterParameter(D::kRequestedSize), size_in_bytes);
      __ CallBuiltin(AllocateBuiltin(alloc_type));
      save_register_state.DefineSafepoint();
      __ Move(object, kReturnRegister0);
    }
    __ Else();
    __ StoreWord(kRootRegister, IsolateData::GetOffset(top), new_top);
#if V8_VERIFY_WRITE_BARRIERS
    if (v8_flags.verify_write_barriers) {
      ExternalReference last_young_allocation =
          ExternalReference::last_young_allocation_address(isolate);
      __ Push(object);
      if (alloc_type == AllocationType::kYoung) {
        if constexpr (std::is_same_v<T, Register>) {
          __ Sub(object, object, size_in_bytes);
        } else {
          __ SubImm(object, object, size_in_bytes);
        }
      } else {
        __ Move(object, 0);
      }
      __ Move(w15, last_young_allocation);
      __ StoreWord(w15, 0, object);
      __ Pop(object);
    }
#endif
    SubSizeAndTagObject(masm, object, size_in_bytes);
    __ End();
    return;
  }
  __ SetMaglevFlag(kUnsignedGreaterThanEqual, new_top, Operand(w15));
  __ JumpToDeferredIf(kNotEqual, AllocateSlow<T>, register_snapshot, object,
                      AllocateBuiltin(alloc_type), size_in_bytes, done);
  __ StoreWord(kRootRegister, IsolateData::GetOffset(top), new_top);
#if V8_VERIFY_WRITE_BARRIERS
  if (v8_flags.verify_write_barriers) {
    ExternalReference last_young_allocation =
        ExternalReference::last_young_allocation_address(isolate);
    __ Push(object);
    if (alloc_type == AllocationType::kYoung) {
      if constexpr (std::is_same_v<T, Register>) {
        __ Sub(object, object, size_in_bytes);
      } else {
        __ SubImm(object, object, size_in_bytes);
      }
    } else {
      __ Move(object, 0);
    }
    __ Move(w15, last_young_allocation);
    __ StoreWord(w15, 0, object);
    __ Pop(object);
  }
#endif
  SubSizeAndTagObject(masm, object, size_in_bytes);
  __ bind(*done);
}

}

void MaglevAssembler::Allocate(RegisterSnapshot register_snapshot,
                               Register object, int size_in_bytes,
                               AllocationType alloc_type,
                               AllocationAlignment alignment) {
  AllocateRaw(this, isolate_, register_snapshot, object, size_in_bytes,
              alloc_type, alignment);
}

void MaglevAssembler::Allocate(RegisterSnapshot register_snapshot,
                               Register object, Register size_in_bytes,
                               AllocationType alloc_type,
                               AllocationAlignment alignment) {
  AllocateRaw(this, isolate_, register_snapshot, object, size_in_bytes,
              alloc_type, alignment);
}

void MaglevAssembler::OSRPrologue(Graph* graph) {
  DCHECK(graph->is_osr());
  CHECK(!graph->has_recursive_calls());

#ifndef V8_JITLESS
  RestoreHostStackUsed();
#else
  ChargeHostFrame();
#endif
  uint32_t source_frame_size =
      graph->min_maglev_stackslots_for_unoptimized_frame_size();

  if (v8_flags.debug_code) {
    TemporaryRegisterScope temps(this);
    Register scratch = temps.AcquireScratch();
    AddImm(scratch, kStackPointerRegister,
           static_cast<int32_t>(source_frame_size * kSystemPointerSize +
                                StandardFrameConstants::kFixedFrameSizeFromFp));
    CompareInt32AndAssert(scratch, kFramePointerRegister, kEqual,
                          AbortReason::kOsrUnexpectedStackSize);
  }

  uint32_t target_frame_size =
      graph->tagged_stack_slots() + graph->untagged_stack_slots();
  CHECK_LE(source_frame_size, target_frame_size);

  if (source_frame_size < target_frame_size) {
    uint32_t additional_tagged =
        source_frame_size < graph->tagged_stack_slots()
            ? graph->tagged_stack_slots() - source_frame_size
            : 0;
    uint32_t total_additional = target_frame_size - source_frame_size;
    if (additional_tagged > 0) {
      PushRegisterLocal(kStackPointerRegister);
      I32Const(static_cast<int32_t>(total_additional * kSystemPointerSize));
      emit_op(WasmByte::kI32Sub);
      TeeRegisterLocal(w15);
      PopResultToRegister(kStackPointerRegister);
      uint32_t untagged_bytes =
          (total_additional - additional_tagged) * kSystemPointerSize;
      if (additional_tagged >= 4) {
        PushRegisterLocal(w15);
        if (untagged_bytes > 0) {
          I32Const(static_cast<int32_t>(untagged_bytes));
          emit_op(WasmByte::kI32Add);
        }
        I32Const(0);
        I32Const(static_cast<int32_t>(additional_tagged * kSystemPointerSize));
        MemoryFill();
      } else {
        for (uint32_t i = 0; i < additional_tagged; ++i) {
          PushRegisterLocal(w15);
          I32Const(0);
          MemOp(WasmByte::kI32Store, 2,
                untagged_bytes + i * kSystemPointerSize);
        }
      }
    } else {
      SubImm(kStackPointerRegister, kStackPointerRegister,
             static_cast<int32_t>(total_additional * kSystemPointerSize));
    }
  }
}

void MaglevAssembler::Prologue(Graph* graph) {
  DCHECK(!graph->is_osr());

  if (v8_flags.debug_code) {
    AssertNotDeoptimized();
  }

  if (graph->has_recursive_calls()) {
    bind(code_gen_state()->entry_label());
  }

  // Fuse EnterFrame(StackFrame::MAGLEV) and frame slot SP subtraction into
  // a single SP update, and reuse kHostStackLocal from BeginRestartFrameCatch.
  static_assert(kPCOnStackSize == kSystemPointerSize);
  const int tagged_slots = graph->tagged_stack_slots();
  const int untagged_slots = graph->untagged_stack_slots();
  const int total_slots = 3 + tagged_slots + untagged_slots;
  const int frame_below_fp_bytes = total_slots * kSystemPointerSize;
  const int total_sp_delta =
      kSystemPointerSize + kPCOnStackSize + frame_below_fp_bytes;
  PushRegisterLocal(kStackPointerRegister);
  I32Const(total_sp_delta);
  emit_op(WasmByte::kI32Sub);
  TeeRegisterLocal(w15);
  PopResultToRegister(kStackPointerRegister);
  PushRegisterLocal(w15);
  GlobalGet(wasm_builtin_abi::kPublishedCallerPcGlobalIndex);
  MemOp(WasmByte::kI32Store, 2, frame_below_fp_bytes + kSystemPointerSize);
  StoreWord(w15, frame_below_fp_bytes, kFramePointerRegister);
  AddImm(kFramePointerRegister, w15, frame_below_fp_bytes);
#ifndef V8_JITLESS
  RestoreHostStackUsed();
#else
  ChargeHostFrame();
#endif
  StoreWord(w15, frame_below_fp_bytes + StandardFrameConstants::kContextOffset,
            kContextRegister);
  StoreWord(w15, frame_below_fp_bytes + StandardFrameConstants::kFunctionOffset,
            kJSFunctionRegister);
  StoreWord(w15, frame_below_fp_bytes + StandardFrameConstants::kArgCOffset,
            kJavaScriptCallArgCountRegister);
  if (tagged_slots >= 4) {
    PushRegisterLocal(w15);
    if (untagged_slots > 0) {
      I32Const(untagged_slots * kSystemPointerSize);
      emit_op(WasmByte::kI32Add);
    }
    I32Const(0);
    I32Const(tagged_slots * kSystemPointerSize);
    MemoryFill();
  } else if (tagged_slots > 0) {
    for (int i = 0; i < tagged_slots; ++i) {
      PushRegisterLocal(w15);
      I32Const(0);
      MemOp(WasmByte::kI32Store, 2,
            (untagged_slots + i) * kSystemPointerSize);
    }
  }
}

void MaglevAssembler::MaybeEmitDeoptBuiltinsCall(size_t eager_deopt_count,
                                                 Label* eager_deopt_entry,
                                                 size_t lazy_deopt_count,
                                                 Label* lazy_deopt_entry) {
  if (eager_deopt_count > 0) {
    bind(eager_deopt_entry);
    SpillNonParamRegistersForDeopt();
    ReleaseHostFrame();
    PushUniformBuiltinArgs();
    TailCallBuiltin(Builtin::kDeoptimizationEntry_Eager);
  }
  if (lazy_deopt_count > 0) {
    bind(lazy_deopt_entry);
    SpillNonParamRegistersForDeopt();
    ReleaseHostFrame();
    PushUniformBuiltinArgs();
    TailCallBuiltin(Builtin::kDeoptimizationEntry_Lazy);
  }
}

void MaglevAssembler::LoadSingleCharacterString(Register result,
                                                Register char_code,
                                                Register scratch) {
  DCHECK_NE(char_code, scratch);
  if (v8_flags.debug_code) {
    CompareInt32AndAssert(char_code, String::kMaxOneByteCharCode,
                          kUnsignedLessThanEqual,
                          AbortReason::kUnexpectedValue);
  }
  Register table = scratch;
  AddImm(
      table, kRootRegister,
      RootRegisterOffsetForRootIndex(RootIndex::kFirstSingleCharacterString));
  LoadWord(result, MemOperand(table, char_code, 0, kSystemPointerSizeLog2));
}

void MaglevAssembler::StringFromCharCode(RegisterSnapshot register_snapshot,
                                         Label* char_code_fits_one_byte,
                                         Register result, Register char_code,
                                         Register scratch,
                                         CharCodeMaskMode mask_mode) {
  AssertZeroExtended(char_code);
  DCHECK_NE(char_code, scratch);
  ZoneLabelRef done(this);
  if (mask_mode == CharCodeMaskMode::kMustApplyMask) {
    AndInt32(char_code, 0xFFFF);
  }
  if (structured_maglev_active() && char_code_fits_one_byte == nullptr) {
    PushRegisterLocal(char_code);
    I32Const(String::kMaxOneByteCharCode);
    emit_op(WasmByte::kI32GtU);
    RecordBranchHint(false);
    If();
    {
      Register src = char_code;
      if (src == result) {
        Move(scratch, src);
        src = scratch;
      }
      DCHECK_NE(src, result);
      DCHECK(!register_snapshot.live_tagged_registers.has(src));
      register_snapshot.live_registers.set(src);
      AllocateTwoByteString(register_snapshot, result, 1);
      Store(FieldMemOperand(result, OFFSET_OF_DATA_START(SeqTwoByteString)),
            src, WasmByte::kI32Store16, 1);
    }
    Else();
    LoadSingleCharacterString(result, char_code, scratch);
    End();
    return;
  }
  SetMaglevFlag(kUnsignedGreaterThan, char_code,
                Operand(String::kMaxOneByteCharCode));
  JumpToDeferredIf(
      kNotEqual,
      [](MaglevAssembler* masm, RegisterSnapshot register_snapshot,
         ZoneLabelRef done, Register result, Register char_code,
         Register scratch) {
        if (char_code == result) {
          __ Move(scratch, char_code);
          char_code = scratch;
        }
        DCHECK_NE(char_code, result);
        DCHECK(!register_snapshot.live_tagged_registers.has(char_code));
        register_snapshot.live_registers.set(char_code);
        __ AllocateTwoByteString(register_snapshot, result, 1);
        __ Store(
            FieldMemOperand(result, OFFSET_OF_DATA_START(SeqTwoByteString)),
            char_code, WasmByte::kI32Store16, 1);
        __ Jump(*done);
      },
      register_snapshot, done, result, char_code, scratch);
  if (char_code_fits_one_byte != nullptr) {
    bind(char_code_fits_one_byte);
  }
  LoadSingleCharacterString(result, char_code, scratch);
  bind(*done);
}

void MaglevAssembler::StringCharCodeOrCodePointAt(
    BuiltinStringPrototypeCharCodeOrCodePointAt::Mode mode,
    RegisterSnapshot& register_snapshot, Register result, Register string,
    Register index, Register instance_type, Register scratch2,
    Label* result_fits_one_byte) {
  if (structured_maglev_active()) {
    Label inner_done;
    Label runtime_call;
    BeginStructuredForwardLabel(&inner_done);
    BeginStructuredForwardLabel(&runtime_call);
    Label loop;
    BeginStructuredLoopLabel(&loop);

    LoadInstanceType(instance_type, string);

    {
      Label not_seq;
      BeginStructuredForwardLabel(&not_seq);
      {
        TemporaryRegisterScope temps(this);
        Register representation = temps.AcquireScratch();
        AndInt32(representation, instance_type, kStringRepresentationMask);
        CompareInt32AndJumpIf(representation, kSeqStringTag, kNotEqual,
                              &not_seq);
      }
      {
        Label two_byte_string;
        BeginStructuredForwardLabel(&two_byte_string);
        TestInt32AndJumpIfAllClear(instance_type, kOneByteStringTag,
                                   &two_byte_string);
        SeqOneByteStringCharCodeAt(result, string, index);
        Jump(result_fits_one_byte);
        EndStructuredForwardLabel(&two_byte_string);

        Register scratch = instance_type;
        if (mode == BuiltinStringPrototypeCharCodeOrCodePointAt::kCharCodeAt) {
          MemOp(WasmByte::kI32Load16U, 1,
                PushScaledAddress(
                    string, index, 1,
                    OFFSET_OF_DATA_START(SeqTwoByteString) - kHeapObjectTag));
          PopResultToRegister(result);
        } else {
          DCHECK_EQ(mode,
                    BuiltinStringPrototypeCharCodeOrCodePointAt::kCodePointAt);
          Register string_backup = string;
          if (result == string) {
            string_backup = scratch2;
            Move(string_backup, string);
          }
          MemOp(WasmByte::kI32Load16U, 1,
                PushScaledAddress(
                    string, index, 1,
                    OFFSET_OF_DATA_START(SeqTwoByteString) - kHeapObjectTag));
          PopResultToRegister(result);

          Register first_code_point = scratch;
          AndInt32(first_code_point, result, 0xfc00);
          CompareInt32AndJumpIf(first_code_point, 0xd800, kNotEqual,
                                &inner_done);

          Register length = scratch;
          LoadWord(length,
                   FieldMemOperand(string_backup, offsetof(String, length_)));
          AddImm(index, index, 1);
          CompareInt32AndJumpIf(index, length, kGreaterThanEqual, &inner_done);

          Register second_code_point = scratch;
          MemOp(WasmByte::kI32Load16U, 1,
                PushScaledAddress(
                    string_backup, index, 1,
                    OFFSET_OF_DATA_START(SeqTwoByteString) - kHeapObjectTag));
          PopResultToRegister(second_code_point);

          Register tag_scratch = index;
          AndInt32(tag_scratch, second_code_point, 0xfc00);
          CompareInt32AndJumpIf(tag_scratch, 0xdc00, kNotEqual, &inner_done);

          int surrogate_offset = 0x10000 - (0xd800 << 10) - 0xdc00;
          AddImm(second_code_point, second_code_point, surrogate_offset);
          ShiftLeft(result, 10);
          Add(result, result, second_code_point);
        }
        Jump(&inner_done);
      }
      EndStructuredForwardLabel(&not_seq);
    }

    {
      Label not_cons;
      BeginStructuredForwardLabel(&not_cons);
      {
        TemporaryRegisterScope temps(this);
        Register representation = temps.AcquireScratch();
        AndInt32(representation, instance_type, kStringRepresentationMask);
        CompareInt32AndJumpIf(representation, kConsStringTag, kNotEqual,
                              &not_cons);
      }
      Register second_string = instance_type;
      LoadTaggedField(second_string, string, offsetof(ConsString, second_));
      JumpIfNotRoot(second_string, RootIndex::kempty_string, &runtime_call);
      LoadTaggedField(string, string, offsetof(ConsString, first_));
      Jump(&loop);
      EndStructuredForwardLabel(&not_cons);
    }

    {
      Label not_sliced;
      BeginStructuredForwardLabel(&not_sliced);
      {
        TemporaryRegisterScope temps(this);
        Register representation = temps.AcquireScratch();
        AndInt32(representation, instance_type, kStringRepresentationMask);
        CompareInt32AndJumpIf(representation, kSlicedStringTag, kNotEqual,
                              &not_sliced);
      }
      {
        TemporaryRegisterScope temps(this);
        Register offset = temps.AcquireScratch();
        LoadAndUntagTaggedSignedField(offset, string,
                                      offsetof(SlicedString, offset_));
        LoadTaggedField(string, string, offsetof(SlicedString, parent_));
        Add(index, index, offset);
      }
      Jump(&loop);
      EndStructuredForwardLabel(&not_sliced);
    }

    {
      TemporaryRegisterScope temps(this);
      Register representation = temps.AcquireScratch();
      AndInt32(representation, instance_type, kStringRepresentationMask);
      CompareInt32AndJumpIf(representation, kThinStringTag, kNotEqual,
                            &runtime_call);
    }
    LoadTaggedField(string, string, offsetof(ThinString, actual_));
    Jump(&loop);

    EndStructuredLoopLabel(&loop);
    EndStructuredForwardLabel(&runtime_call);
    {
      DCHECK(!register_snapshot.live_registers.has(result));
      DCHECK(!register_snapshot.live_registers.has(string));
      DCHECK(!register_snapshot.live_registers.has(index));
      SaveRegisterStateForCall save_register_state(this, register_snapshot);
      SmiTag(index);
      Push(string, index);
      Move(kContextRegister, native_context().object());
      if (mode == BuiltinStringPrototypeCharCodeOrCodePointAt::kCodePointAt) {
        CallRuntime(Runtime::kStringCodePointAt);
      } else {
        DCHECK_EQ(mode,
                  BuiltinStringPrototypeCharCodeOrCodePointAt::kCharCodeAt);
        CallRuntime(Runtime::kStringCharCodeAt);
      }
      save_register_state.DefineSafepoint();
      SmiUntag(kReturnRegister0);
      Move(result, kReturnRegister0);
    }
    EndStructuredForwardLabel(&inner_done);
    return;
  }

  ZoneLabelRef done(this);
  Label seq_string;
  Label cons_string;
  Label sliced_string;

  Label* deferred_runtime_call = MakeDeferredCode(
      [](MaglevAssembler* masm,
         BuiltinStringPrototypeCharCodeOrCodePointAt::Mode mode,
         RegisterSnapshot register_snapshot, ZoneLabelRef done, Register result,
         Register string, Register index) {
        DCHECK(!register_snapshot.live_registers.has(result));
        DCHECK(!register_snapshot.live_registers.has(string));
        DCHECK(!register_snapshot.live_registers.has(index));
        {
          SaveRegisterStateForCall save_register_state(masm, register_snapshot);
          __ SmiTag(index);
          __ Push(string, index);
          __ Move(kContextRegister, masm->native_context().object());
          if (mode ==
              BuiltinStringPrototypeCharCodeOrCodePointAt::kCodePointAt) {
            __ CallRuntime(Runtime::kStringCodePointAt);
          } else {
            DCHECK_EQ(mode,
                      BuiltinStringPrototypeCharCodeOrCodePointAt::kCharCodeAt);
            __ CallRuntime(Runtime::kStringCharCodeAt);
          }
          save_register_state.DefineSafepoint();
          __ SmiUntag(kReturnRegister0);
          __ Move(result, kReturnRegister0);
        }
        __ Jump(*done);
      },
      mode, register_snapshot, done, result, string, index);

  Label loop;
  bind(&loop);

  if (v8_flags.debug_code) {
    AssertObjectTypeInRange(string, FIRST_STRING_TYPE, LAST_STRING_TYPE,
                            AbortReason::kUnexpectedValue);
    Register scratch = instance_type;
    LoadWord(scratch, FieldMemOperand(string, offsetof(String, length_)));
    CompareInt32AndAssert(index, scratch, kUnsignedLessThan,
                          AbortReason::kUnexpectedValue);
  }

  LoadInstanceType(instance_type, string);

  {
    TemporaryRegisterScope temps(this);
    Register representation = temps.AcquireScratch();
    AndInt32(representation, instance_type, kStringRepresentationMask);
    CompareInt32AndJumpIf(representation, kSeqStringTag, kEqual, &seq_string);
    CompareInt32AndJumpIf(representation, kConsStringTag, kEqual, &cons_string);
    CompareInt32AndJumpIf(representation, kSlicedStringTag, kEqual,
                          &sliced_string);
    CompareInt32AndJumpIf(representation, kThinStringTag, kNotEqual,
                          deferred_runtime_call);
  }

  {
    LoadTaggedField(string, string, offsetof(ThinString, actual_));
    Jump(&loop);
  }

  bind(&sliced_string);
  {
    TemporaryRegisterScope temps(this);
    Register offset = temps.AcquireScratch();
    LoadAndUntagTaggedSignedField(offset, string,
                                  offsetof(SlicedString, offset_));
    LoadTaggedField(string, string, offsetof(SlicedString, parent_));
    Add(index, index, offset);
    Jump(&loop);
  }

  bind(&cons_string);
  {
    Register second_string = instance_type;
    LoadTaggedField(second_string, string, offsetof(ConsString, second_));
    JumpIfNotRoot(second_string, RootIndex::kempty_string,
                  deferred_runtime_call);
    LoadTaggedField(string, string, offsetof(ConsString, first_));
    Jump(&loop);
  }

  bind(&seq_string);
  {
    Label two_byte_string;
    TestInt32AndJumpIfAllClear(instance_type, kOneByteStringTag,
                               &two_byte_string);
    SeqOneByteStringCharCodeAt(result, string, index);
    Jump(result_fits_one_byte);

    bind(&two_byte_string);
    Register scratch = instance_type;
    CalcScaledAddress(scratch, string, index, 1);
    if (mode == BuiltinStringPrototypeCharCodeOrCodePointAt::kCharCodeAt) {
      Load(result,
           FieldMemOperand(scratch, OFFSET_OF_DATA_START(SeqTwoByteString)),
           WasmByte::kI32Load16U, 1);
    } else {
      DCHECK_EQ(mode,
                BuiltinStringPrototypeCharCodeOrCodePointAt::kCodePointAt);
      Register string_backup = string;
      if (result == string) {
        string_backup = scratch2;
        Move(string_backup, string);
      }
      Load(result,
           FieldMemOperand(scratch, OFFSET_OF_DATA_START(SeqTwoByteString)),
           WasmByte::kI32Load16U, 1);

      Register first_code_point = scratch;
      AndInt32(first_code_point, result, 0xfc00);
      CompareInt32AndJumpIf(first_code_point, 0xd800, kNotEqual, *done);

      Register length = scratch;
      LoadWord(length,
               FieldMemOperand(string_backup, offsetof(String, length_)));
      AddImm(index, index, 1);
      CompareInt32AndJumpIf(index, length, kGreaterThanEqual, *done);

      Register second_code_point = scratch;
      CalcScaledAddress(second_code_point, string_backup, index, 1);
      Load(second_code_point,
           FieldMemOperand(second_code_point,
                           OFFSET_OF_DATA_START(SeqTwoByteString)),
           WasmByte::kI32Load16U, 1);

      Register tag_scratch = index;
      AndInt32(tag_scratch, second_code_point, 0xfc00);
      CompareInt32AndJumpIf(tag_scratch, 0xdc00, kNotEqual, *done);

      int surrogate_offset = 0x10000 - (0xd800 << 10) - 0xdc00;
      AddImm(second_code_point, second_code_point, surrogate_offset);
      ShiftLeft(result, 10);
      Add(result, result, second_code_point);
    }
  }

  bind(*done);

  if (v8_flags.debug_code) {
    if (result != string) {
      Move(string, static_cast<int32_t>(0xdeadbeef));
    }
    if (result != index) {
      Move(index, static_cast<int32_t>(0xdeadbeef));
    }
  }
}

void MaglevAssembler::SeqOneByteStringCharCodeAt(Register result,
                                                 Register string,
                                                 Register index) {
  if (v8_flags.debug_code) {
    AssertNotSmi(string);
    AssertObjectTypeInRange(string, FIRST_STRING_TYPE, LAST_STRING_TYPE,
                            AbortReason::kUnexpectedValue);
    TemporaryRegisterScope scope(this);
    Register scratch = scope.AcquireScratch();
    LoadInstanceType(scratch, string);
    AndInt32(scratch, kStringRepresentationAndEncodingMask);
    CompareInt32AndAssert(scratch, kSeqOneByteStringTag, kEqual,
                          AbortReason::kUnexpectedValue);
    LoadInt32(scratch, FieldMemOperand(string, offsetof(String, length_)));
    CompareInt32AndAssert(index, scratch, kUnsignedLessThan,
                          AbortReason::kUnexpectedValue);
  }
  Load(result,
       MemOperand(string, index,
                  OFFSET_OF_DATA_START(SeqOneByteString) - kHeapObjectTag),
       WasmByte::kI32Load8U, 0);
}

void MaglevAssembler::CountLeadingZerosInt32(Register dst, Register src) {
  Unop(dst, src, WasmByte::kI32Clz);
}

void MaglevAssembler::TruncateDoubleToInt32(Register dst, DoubleRegister src) {
  TruncateDoubleToI(dst, src);
}

void MaglevAssembler::TryTruncateDoubleToInt32(Register dst, DoubleRegister src,
                                               Label* fail) {
  PushDoubleRegisterLocal(src);
  emit_op(WasmNumericOpcode::kI32TruncSatF64S);
  PopResultToRegister(dst);
  PushRegisterLocal(dst);
  emit_op(WasmByte::kF64ConvertI32S);
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kF64Ne);
  BranchIf(fail);
  PushRegisterLocal(dst);
  emit_op(WasmByte::kI32Eqz);
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kI64ReinterpretF64);
  I64Const(0);
  emit_op(WasmByte::kI64LtS);
  emit_op(WasmByte::kI32And);
  BranchIf(fail);
}

void MaglevAssembler::TryTruncateDoubleToUint32(Register dst,
                                                DoubleRegister src,
                                                Label* fail) {
  PushDoubleRegisterLocal(src);
  emit_op(WasmNumericOpcode::kI32TruncSatF64U);
  PopResultToRegister(dst);
  PushRegisterLocal(dst);
  emit_op(WasmByte::kF64ConvertI32U);
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kF64Ne);
  BranchIf(fail);
  PushRegisterLocal(dst);
  emit_op(WasmByte::kI32Eqz);
  PushDoubleRegisterLocal(src);
  emit_op(WasmByte::kI64ReinterpretF64);
  I64Const(0);
  emit_op(WasmByte::kI64LtS);
  emit_op(WasmByte::kI32And);
  BranchIf(fail);
}

void MaglevAssembler::TryChangeFloat64ToIndex(Register result,
                                              DoubleRegister value,
                                              Label* success, Label* fail) {
  PushDoubleRegisterLocal(value);
  emit_op(WasmNumericOpcode::kI32TruncSatF64S);
  PopResultToRegister(result);
  PushRegisterLocal(result);
  emit_op(WasmByte::kF64ConvertI32S);
  PushDoubleRegisterLocal(value);
  emit_op(WasmByte::kF64Ne);
  BranchIf(fail);
  Jump(success);
}

void MaglevAssembler::Move(ExternalReference dst, int32_t imm) {
  MacroAssembler::LoadAddress(w15, dst);
  PushRegisterLocal(w15);
  I32Const(imm);
  MemOp(WasmByte::kI32Store, 2, 0);
}

#undef __

}
}
}
