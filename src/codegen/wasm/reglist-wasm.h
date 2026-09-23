// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_CODEGEN_WASM_REGLIST_WASM_H_
#define V8_CODEGEN_WASM_REGLIST_WASM_H_

#include "src/codegen/register-arch.h"
#include "src/codegen/reglist-base.h"

namespace v8 {
namespace internal {

using RegList = RegListBase<Register>;
using DoubleRegList = RegListBase<DoubleRegister>;
using Simd128RegList = RegListBase<Simd128Register>;
ASSERT_TRIVIALLY_COPYABLE(RegList);
ASSERT_TRIVIALLY_COPYABLE(DoubleRegList);
ASSERT_TRIVIALLY_COPYABLE(Simd128RegList);

}  // namespace internal
}  // namespace v8

#endif  // V8_CODEGEN_WASM_REGLIST_WASM_H_
