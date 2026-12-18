// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_COMPILER_BACKEND_WASM_INSTRUCTION_CODES_WASM_H_
#define V8_COMPILER_BACKEND_WASM_INSTRUCTION_CODES_WASM_H_

namespace v8 {
namespace internal {
namespace compiler {

#define TARGET_ARCH_OPCODE_LIST(V)    \
  V(WasmSimd)                         \
  V(WasmSimdLane)                     \
  V(WasmS128Const)                    \
  V(WasmI8x16Shuffle)                 \
  V(WasmS128MemOp)                    \
  V(WasmS128MemLaneOp)                \
  V(WasmI32Add)                       \
  V(WasmI32Sub)                       \
  V(WasmI32Mul)                       \
  V(WasmI32DivS)                      \
  V(WasmI32DivU)                      \
  V(WasmI32RemS)                      \
  V(WasmI32RemU)                      \
  V(WasmI32And)                       \
  V(WasmI32Or)                        \
  V(WasmI32Xor)                       \
  V(WasmI32Shl)                       \
  V(WasmI32ShrS)                      \
  V(WasmI32ShrU)                      \
  V(WasmI32Rotl)                      \
  V(WasmI32Rotr)                      \
  V(WasmI32Clz)                       \
  V(WasmI32Ctz)                       \
  V(WasmI32Popcnt)                    \
  V(WasmI32Extend8S)                  \
  V(WasmI32Extend16S)                 \
  V(WasmI32ReverseBytes)              \
  V(WasmI32MulHighS)                  \
  V(WasmI32MulHighU)                  \
  V(WasmI32AddOvf)                    \
  V(WasmI32SubOvf)                    \
  V(WasmI32MulOvf)                    \
  V(WasmI32PairAdd)                   \
  V(WasmI32PairSub)                   \
  V(WasmI32PairMul)                   \
  V(WasmI32PairShl)                   \
  V(WasmI32PairShr)                   \
  V(WasmI32PairSar)                   \
  V(WasmCmp)                          \
  V(WasmCmpZero)                      \
  V(WasmTst)                          \
  V(WasmF32Cmp)                       \
  V(WasmF64Cmp)                       \
  V(WasmF32Add)                       \
  V(WasmF32Sub)                       \
  V(WasmF32Mul)                       \
  V(WasmF32Div)                       \
  V(WasmF32Min)                       \
  V(WasmF32Max)                       \
  V(WasmF32Abs)                       \
  V(WasmF32Neg)                       \
  V(WasmF32Sqrt)                      \
  V(WasmF32Ceil)                      \
  V(WasmF32Floor)                     \
  V(WasmF32Trunc)                     \
  V(WasmF32Nearest)                   \
  V(WasmF64Add)                       \
  V(WasmF64Sub)                       \
  V(WasmF64Mul)                       \
  V(WasmF64Div)                       \
  V(WasmF64Min)                       \
  V(WasmF64Max)                       \
  V(WasmF64Abs)                       \
  V(WasmF64Neg)                       \
  V(WasmF64Sqrt)                      \
  V(WasmF64Ceil)                      \
  V(WasmF64Floor)                     \
  V(WasmF64Trunc)                     \
  V(WasmF64Nearest)                   \
  V(WasmF64Mod)                       \
  V(WasmF64SilenceNaN)                \
  V(WasmF32DemoteF64)                 \
  V(WasmF64PromoteF32)                \
  V(WasmF32ConvertI32S)               \
  V(WasmF32ConvertI32U)               \
  V(WasmF64ConvertI32S)               \
  V(WasmF64ConvertI32U)               \
  V(WasmI32TruncF32S)                 \
  V(WasmI32TruncF32U)                 \
  V(WasmI32TruncF64S)                 \
  V(WasmI32TruncF64U)                 \
  V(WasmI32ReinterpretF32)            \
  V(WasmF32ReinterpretI32)            \
  V(WasmF64ExtractLowWord32)          \
  V(WasmF64ExtractHighWord32)         \
  V(WasmF64FromWord32Pair)            \
  V(WasmI32Load)                      \
  V(WasmI32Load8S)                    \
  V(WasmI32Load8U)                    \
  V(WasmI32Load16S)                   \
  V(WasmI32Load16U)                   \
  V(WasmF32Load)                      \
  V(WasmF64Load)                      \
  V(WasmI32Store)                     \
  V(WasmI32Store8)                    \
  V(WasmI32Store16)                   \
  V(WasmF32Store)                     \
  V(WasmF64Store)                     \
  V(WasmAtomicFence)                  \
  V(WasmI32AtomicPairLoad)            \
  V(WasmI32AtomicPairStore)           \
  V(WasmI32AtomicPairAdd)             \
  V(WasmI32AtomicPairSub)             \
  V(WasmI32AtomicPairAnd)             \
  V(WasmI32AtomicPairOr)              \
  V(WasmI32AtomicPairXor)             \
  V(WasmI32AtomicPairExchange)        \
  V(WasmI32AtomicPairCompareExchange) \
  V(WasmClaim)                        \
  V(WasmPoke)                         \
  V(WasmPeek)

#define TARGET_ADDRESSING_MODE_LIST(V) \
  V(MRI)                               \
  V(MR1I)                              \
  V(MR2I)                              \
  V(MR4I)                              \
  V(MR8I)

}  // namespace compiler
}  // namespace internal
}  // namespace v8

#endif  // V8_COMPILER_BACKEND_WASM_INSTRUCTION_CODES_WASM_H_
