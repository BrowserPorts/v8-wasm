// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if V8_TARGET_ARCH_WASM

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <tuple>

#include "src/base/memory.h"
#include "src/base/strings.h"
#include "src/base/vector.h"
#include "src/builtins/builtins.h"
#include "src/codegen/register.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/codegen/wasm/code-dispatch-wasm.h"
#include "src/diagnostics/disasm.h"
#include "src/execution/isolate.h"
#include "src/snapshot/embedded/embedded-data-inl.h"
#include "src/wasm/decoder.h"
#include "src/wasm/function-body-decoder.h"
#include "src/wasm/wasm-opcodes-inl.h"

namespace disasm {

namespace {

namespace wasm = v8::internal::wasm;
using v8::internal::Address;
using v8::internal::CodeDispatch;
using wasm::Decoder;
using wasm::WasmOpcode;
using wasm::WasmOpcodes;
using NoValidation = Decoder::NoValidationTag;

constexpr int kMaxInstructionLength = 64;
constexpr uint32_t kMaxPrintedImmediateBytes = 16;

const char* ValueTypeName(uint8_t code) {
  switch (code) {
    case 0x7f:
      return "i32";
    case 0x7e:
      return "i64";
    case 0x7d:
      return "f32";
    case 0x7c:
      return "f64";
    case 0x7b:
      return "v128";
    case 0x69:
      return "exnref";
    default:
      return nullptr;
  }
}

class InstructionPrinter {
 public:
  InstructionPrinter(v8::base::Vector<char> buffer, const uint8_t* pc,
                     const uint8_t* end)
      : buffer_(buffer), decoder_(pc, end), pc_(pc), end_(end) {}

  int PrintCodeHeader(uint32_t id) {
    const uint32_t body_size = v8::base::ReadUnalignedValue<uint32_t>(
        reinterpret_cast<Address>(pc_) +
        v8::internal::wasm_builtin_abi::kCodeBodySizeOffset);
    Append("code id %u, body size %u", id, body_size);
    return static_cast<int>(v8::internal::wasm_builtin_abi::kCodeHeaderSize);
  }

  int PrintLocalDeclarations() {
    auto [groups, length] = decoder_.read_u32v<NoValidation>(pc_);
    uint32_t offset = length;
    Append("locals");
    for (uint32_t group = 0; group < groups; ++group) {
      auto [count, count_length] =
          decoder_.read_u32v<NoValidation>(pc_ + offset);
      offset += count_length;
      const uint8_t type = pc_[offset++];
      const char* name = ValueTypeName(type);
      if (name != nullptr) {
        Append("%s %u x %s", group == 0 ? "" : ",", count, name);
      } else {
        Append("%s %u x 0x%02x", group == 0 ? "" : ",", count, type);
      }
    }
    return static_cast<int>(offset);
  }

  int PrintInstruction() {
    const unsigned length = wasm::OpcodeLength(pc_, end_);
    WasmOpcode opcode = static_cast<WasmOpcode>(*pc_);
    uint32_t opcode_length = 1;
    if (WasmOpcodes::IsPrefixOpcode(opcode)) {
      std::tie(opcode, opcode_length) =
          decoder_.read_prefixed_opcode<NoValidation>(pc_);
    }
    Append("%s", WasmOpcodes::OpcodeName(opcode));
    PrintImmediates(opcode, opcode_length, length);
    return static_cast<int>(length);
  }

  int PrintData(Address limit) {
    const Address pc = reinterpret_cast<Address>(pc_);
    const Address aligned = RoundUp(pc + 1, sizeof(uint32_t));
    const Address data_end = std::min(aligned, limit);
    Append("padding %u", static_cast<uint32_t>(data_end - pc));
    return static_cast<int>(data_end - pc);
  }

 private:
  void PrintImmediates(WasmOpcode opcode, uint32_t offset, unsigned length) {
    switch (opcode) {
      case wasm::kExprLocalGet:
      case wasm::kExprLocalSet:
      case wasm::kExprLocalTee:
      case wasm::kExprGlobalGet:
      case wasm::kExprGlobalSet:
      case wasm::kExprBr:
      case wasm::kExprBrIf:
      case wasm::kExprCallFunction:
      case wasm::kExprReturnCall:
      case wasm::kExprThrow:
      case wasm::kExprTableGet:
      case wasm::kExprTableSet:
        PrintU32(offset);
        return;
      case wasm::kExprCallIndirect:
      case wasm::kExprReturnCallIndirect:
        offset += PrintU32(offset);
        PrintU32(offset);
        return;
      case wasm::kExprI32Const: {
        auto [value, value_length] =
            decoder_.read_i32v<NoValidation>(pc_ + offset);
        USE(value_length);
        Append(" %d", value);
        return;
      }
      case wasm::kExprI64Const: {
        auto [value, value_length] =
            decoder_.read_i64v<NoValidation>(pc_ + offset);
        USE(value_length);
        Append(" %" PRId64, value);
        return;
      }
      case wasm::kExprF32Const:
        Append(" %g", static_cast<double>(v8::base::ReadUnalignedValue<float>(
                          reinterpret_cast<Address>(pc_ + offset))));
        return;
      case wasm::kExprF64Const:
        Append(" %g", v8::base::ReadUnalignedValue<double>(
                          reinterpret_cast<Address>(pc_ + offset)));
        return;
      default:
        break;
    }
    if (opcode >= wasm::kExprI32LoadMem && opcode <= wasm::kExprI64StoreMem32) {
      auto [flags, flags_length] =
          decoder_.read_u32v<NoValidation>(pc_ + offset);
      auto [memarg_offset, offset_length] =
          decoder_.read_u64v<NoValidation>(pc_ + offset + flags_length);
      USE(offset_length);
      Append(" offset=%" PRIu64 " flags=%u", memarg_offset, flags);
      return;
    }
    const uint32_t immediate_bytes =
        std::min(length - offset, kMaxPrintedImmediateBytes);
    for (uint32_t i = 0; i < immediate_bytes; ++i) {
      Append(" %02x", pc_[offset + i]);
    }
  }

  uint32_t PrintU32(uint32_t offset) {
    auto [value, value_length] = decoder_.read_u32v<NoValidation>(pc_ + offset);
    Append(" %u", value);
    return value_length;
  }

  PRINTF_FORMAT(2, 3) void Append(const char* format, ...) {
    if (position_ >= buffer_.size()) return;
    va_list arguments;
    va_start(arguments, format);
    const int written =
        v8::base::VSNPrintF(buffer_ + position_, format, arguments);
    va_end(arguments);
    if (written > 0) position_ += static_cast<size_t>(written);
  }

  v8::base::Vector<char> buffer_;
  Decoder decoder_;
  const uint8_t* const pc_;
  const uint8_t* const end_;
  size_t position_ = 0;
};

bool IsBuiltinStart(Address pc) {
  if (v8::internal::Isolate::CurrentEmbeddedBlobCode() == nullptr) {
    return false;
  }
  const v8::internal::EmbeddedData data =
      v8::internal::EmbeddedData::FromBlob();
  const v8::internal::Builtin builtin = data.TryLookupCode(pc);
  return v8::internal::Builtins::IsBuiltinId(builtin) &&
         data.InstructionStartOf(builtin) == pc;
}

}  // namespace

const char* NameConverter::NameOfAddress(uint8_t* addr) const {
  v8::base::SNPrintF(tmp_buffer_, "%p", static_cast<void*>(addr));
  return tmp_buffer_.begin();
}

const char* NameConverter::NameOfConstant(uint8_t* addr) const {
  return NameOfAddress(addr);
}

const char* NameConverter::NameOfCPURegister(int reg) const {
  return v8::internal::RegisterName(v8::internal::Register::from_code(reg));
}

const char* NameConverter::NameOfXMMRegister(int reg) const {
  return v8::internal::RegisterName(
      v8::internal::DoubleRegister::from_code(reg));
}

const char* NameConverter::NameOfByteCPURegister(int reg) const {
  UNREACHABLE();
}

const char* NameConverter::NameInCode(uint8_t* addr) const { return ""; }

int Disassembler::InstructionDecode(v8::base::Vector<char> buffer,
                                    uint8_t* instruction) {
  USE(converter_);
  buffer[0] = '\0';
  const Address pc = reinterpret_cast<Address>(instruction);
  CodeDispatch::CodeLayout layout;
  if (!CodeDispatch::FindCode(pc, &layout)) {
    InstructionPrinter printer(buffer, instruction,
                               instruction + kMaxInstructionLength);
    if (IsBuiltinStart(pc)) return printer.PrintLocalDeclarations();
    return printer.PrintInstruction();
  }
  const uint8_t* const body_end = reinterpret_cast<const uint8_t*>(
      pc < layout.body_end ? layout.body_end : layout.instruction_end);
  InstructionPrinter printer(buffer, instruction, body_end);
  if (pc == layout.start) return printer.PrintCodeHeader(layout.id);
  if (pc == layout.body_start) return printer.PrintLocalDeclarations();
  if (pc >= layout.body_end) return printer.PrintData(layout.instruction_end);
  return printer.PrintInstruction();
}

int Disassembler::ConstantPoolSizeAt(uint8_t* instruction) {
  const Address pc = reinterpret_cast<Address>(instruction);
  CodeDispatch::CodeLayout layout;
  if (!CodeDispatch::FindCode(pc, &layout)) return -1;
  if (pc < layout.body_end || !IsAligned(pc, sizeof(uint32_t))) {
    return -1;
  }
  const Address words = (layout.instruction_end - pc) / sizeof(uint32_t);
  if (words == 0) return -1;
  return static_cast<int>(words - 1);
}

void Disassembler::Disassemble(FILE* f, uint8_t* begin, uint8_t* end,
                               UnimplementedOpcodeAction unimplemented_action) {
  NameConverter converter;
  Disassembler d(converter, unimplemented_action);
  for (uint8_t* pc = begin; pc < end;) {
    v8::base::EmbeddedVector<char, 128> buffer;
    buffer[0] = '\0';
    uint8_t* prev_pc = pc;
    pc += d.InstructionDecode(buffer, pc);
    fprintf(f, "%p", static_cast<void*>(prev_pc));
    fprintf(f, "    ");
    for (uint8_t* bp = prev_pc; bp < pc; bp++) {
      fprintf(f, "%02x", *bp);
    }
    for (int i = 6 - static_cast<int>(pc - prev_pc); i >= 0; i--) {
      fprintf(f, "  ");
    }
    fprintf(f, "  %s\n", buffer.begin());
  }
}

}  // namespace disasm

#endif
