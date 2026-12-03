// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_CONSTANTS_WASM_H_
#define V8_CODEGEN_WASM_CONSTANTS_WASM_H_

#include "src/common/globals.h"

namespace v8 {
namespace internal {

constexpr int kRootRegisterBias = 0;

constexpr size_t kMaxPCRelativeCodeRangeInMB = 0;

enum Condition : int {
  kEqual = 0,
  kNotEqual = 1,
  kLessThan = 2,
  kGreaterThanEqual = 3,
  kLessThanEqual = 4,
  kGreaterThan = 5,
  kUnsignedLessThan = 6,
  kUnsignedGreaterThanEqual = 7,
  kUnsignedLessThanEqual = 8,
  kUnsignedGreaterThan = 9,
  kOverflow = 10,
  kNoOverflow = 11,

  kZero = kEqual,
  kNotZero = kNotEqual,

  eq = kEqual,
  ne = kNotEqual,
  lt = kLessThan,
  ge = kGreaterThanEqual,
  le = kLessThanEqual,
  gt = kGreaterThan,
  lo = kUnsignedLessThan,
  hs = kUnsignedGreaterThanEqual,
  ls = kUnsignedLessThanEqual,
  hi = kUnsignedGreaterThan,
  vs = kOverflow,
  vc = kNoOverflow,
};

constexpr Condition NegateCondition(Condition cond) {
  return static_cast<Condition>(cond ^ 1);
}

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_CONSTANTS_WASM_H_
