// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#if V8_TARGET_ARCH_WASM

#include <cstdio>

#include "src/base/strings.h"
#include "src/base/vector.h"
#include "src/codegen/register.h"
#include "src/diagnostics/disasm.h"

namespace disasm {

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
  UNREACHABLE();
}

int Disassembler::ConstantPoolSizeAt(uint8_t* instruction) { return -1; }

void Disassembler::Disassemble(FILE* f, uint8_t* begin, uint8_t* end,
                               UnimplementedOpcodeAction unimplemented_action) {
  UNREACHABLE();
}

}  // namespace disasm

#endif
