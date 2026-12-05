// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_REGISTER_WASM_H_
#define V8_CODEGEN_WASM_REGISTER_WASM_H_

#include "src/codegen/register-base.h"

namespace v8 {
namespace internal {

#define GENERAL_REGISTERS(V) \
  V(w0)                      \
  V(w1)                      \
  V(w2)                      \
  V(w3)                      \
  V(w4)                      \
  V(w5)                      \
  V(w6)                      \
  V(w7)                      \
  V(w8)                      \
  V(w9)                      \
  V(w10)                     \
  V(w11)                     \
  V(w12)                     \
  V(w13)                     \
  V(w14)                     \
  V(w15)                     \
  V(w16)                     \
  V(w17)                     \
  V(w18)                     \
  V(w19)                     \
  V(w20)                     \
  V(w21)                     \
  V(w22)                     \
  V(w23)                     \
  V(w24)                     \
  V(w25)                     \
  V(w26)                     \
  V(w27)

#define ALLOCATABLE_GENERAL_REGISTERS(V) \
  V(w0)                                  \
  V(w1)                                  \
  V(w2)                                  \
  V(w3)                                  \
  V(w4)                                  \
  V(w5)                                  \
  V(w6)                                  \
  V(w7)                                  \
  V(w8)                                  \
  V(w9)                                  \
  V(w10)                                 \
  V(w16)                                 \
  V(w17)                                 \
  V(w18)                                 \
  V(w19)                                 \
  V(w20)                                 \
  V(w21)                                 \
  V(w22)                                 \
  V(w23)                                 \
  V(w24)                                 \
  V(w25)                                 \
  V(w26)                                 \
  V(w27)

#define DOUBLE_REGISTERS(V) \
  V(d0)                     \
  V(d1)                     \
  V(d2)                     \
  V(d3)                     \
  V(d4)                     \
  V(d5)                     \
  V(d6)                     \
  V(d7)                     \
  V(d8)                     \
  V(d9)                     \
  V(d10)                    \
  V(d11)                    \
  V(d12)                    \
  V(d13)                    \
  V(d14)                    \
  V(d15)

#define FLOAT_REGISTERS DOUBLE_REGISTERS
#define SIMD128_REGISTERS DOUBLE_REGISTERS

#define ALLOCATABLE_DOUBLE_REGISTERS(V) \
  V(d0)                                 \
  V(d1)                                 \
  V(d2)                                 \
  V(d3)                                 \
  V(d4)                                 \
  V(d5)                                 \
  V(d6)                                 \
  V(d7)                                 \
  V(d8)                                 \
  V(d9)                                 \
  V(d10)                                \
  V(d11)                                \
  V(d12)                                \
  V(d13)                                \
  V(d14)

#define C_CALL_CALLEE_SAVE_REGISTERS
#define C_CALL_CALLEE_SAVE_FP_REGISTERS \
  d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11, d12, d13, d14

enum RegisterCode {
#define REGISTER_CODE(R) kRegCode_##R,
  GENERAL_REGISTERS(REGISTER_CODE)
#undef REGISTER_CODE
      kRegAfterLast
};

class Register : public RegisterBase<Register, kRegAfterLast> {
 private:
  friend class RegisterBase<Register, kRegAfterLast>;
  explicit constexpr Register(int code) : RegisterBase(code) {}
};

ASSERT_TRIVIALLY_COPYABLE(Register);
static_assert(sizeof(Register) <= sizeof(int),
              "Register can efficiently be passed by value");

#define DEFINE_REGISTER(R) \
  constexpr Register R = Register::from_code(kRegCode_##R);
GENERAL_REGISTERS(DEFINE_REGISTER)
#undef DEFINE_REGISTER
constexpr Register no_reg = Register::no_reg();

constexpr int ArgumentPaddingSlots(int argument_count) { return 0; }

constexpr AliasingKind kFPAliasing = AliasingKind::kOverlap;

enum DoubleCode {
#define REGISTER_CODE(R) kDoubleCode_##R,
  DOUBLE_REGISTERS(REGISTER_CODE)
#undef REGISTER_CODE
      kDoubleAfterLast
};

class DoubleRegister : public RegisterBase<DoubleRegister, kDoubleAfterLast> {
 private:
  friend class RegisterBase<DoubleRegister, kDoubleAfterLast>;
  explicit constexpr DoubleRegister(int code) : RegisterBase(code) {}
};

using FloatRegister = DoubleRegister;
using Simd128Register = DoubleRegister;

#define DEFINE_REGISTER(R) \
  constexpr DoubleRegister R = DoubleRegister::from_code(kDoubleCode_##R);
DOUBLE_REGISTERS(DEFINE_REGISTER)
#undef DEFINE_REGISTER
constexpr DoubleRegister no_dreg = DoubleRegister::no_reg();

constexpr int kBaseGpRegCount = 16;
constexpr int kNumRegs = kRegAfterLast;
constexpr int kNumDoubleRegs = kDoubleAfterLast;
static_assert(kNumRegs == 28);
static_assert(kNumDoubleRegs == 16);

DEFINE_REGISTER_NAMES(Register, GENERAL_REGISTERS)
DEFINE_REGISTER_NAMES(DoubleRegister, DOUBLE_REGISTERS)

constexpr Register kReturnRegister0 = w0;
constexpr Register kReturnRegister1 = w1;
constexpr Register kReturnRegister2 = w2;
constexpr Register kJSFunctionRegister = w3;
constexpr Register kContextRegister = w4;
constexpr Register kAllocateSizeRegister = w5;
constexpr Register kInterpreterAccumulatorRegister = w0;
static_assert(kReturnRegister0 == kInterpreterAccumulatorRegister);
constexpr Register kInterpreterBytecodeOffsetRegister = w7;
constexpr Register kInterpreterBytecodeArrayRegister = w8;
constexpr Register kInterpreterDispatchTableRegister = w9;

constexpr Register kJavaScriptCallArgCountRegister = w0;
constexpr Register kJavaScriptCallCodeStartRegister = w10;
constexpr Register kJavaScriptCallTargetRegister = kJSFunctionRegister;
constexpr Register kJavaScriptCallNewTargetRegister = w9;
constexpr Register kJavaScriptCallDispatchHandleRegister = no_reg;

constexpr Register kJavaScriptCallExtraArg1Register = w10;

constexpr Register kRuntimeCallFunctionRegister = w5;
constexpr Register kRuntimeCallArgCountRegister = w0;
constexpr Register kRuntimeCallArgvRegister = w10;
constexpr Register kWasmImplicitArgRegister = w4;
constexpr Register kWasmCompileLazyFuncIndexRegister = w8;

constexpr Register kFramePointerRegister = w11;
constexpr Register kStackPointerRegister = w12;
constexpr Register kRootRegister = w13;

constexpr DoubleRegister kFPReturnRegister0 = d0;
constexpr DoubleRegister kScratchDoubleReg = d15;

constexpr Register kCArgRegs[] = {w0, w1, w2, w3, w4, w5, w6, w7, w8};
constexpr int kRegisterPassedArguments = arraysize(kCArgRegs);

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_REGISTER_WASM_H_
