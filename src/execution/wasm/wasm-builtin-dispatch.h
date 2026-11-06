// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef V8_EXECUTION_WASM_WASM_BUILTIN_DISPATCH_H_
#define V8_EXECUTION_WASM_WASM_BUILTIN_DISPATCH_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "src/base/logging.h"
#include "src/codegen/register.h"
#include "src/common/globals.h"

namespace v8 {
namespace internal {

class Isolate;

class WasmBuiltinDispatch : public AllStatic {
 public:
  template <typename Return, typename... Args>
  static Return Call(Isolate* isolate, Address entry, Args... args) {
    if constexpr (sizeof...(Args) > kRegisterPassedArguments ||
                  !(IsGeneral<Args>() && ...) || !IsGeneral<Return>()) {
      FATAL(
          "C++ call into wasm-target code has more than %d arguments or a "
          "floating-point or wider-than-pointer argument or result",
          kRegisterPassedArguments);
    } else {
      std::array<intptr_t, sizeof...(Args)> argv{{ConvertArg(args)...}};
      return ConvertReturn<Return>(
          CallImpl(isolate, entry, argv.size(), argv.data()));
    }
  }

 private:
  static_assert(kRegisterPassedArguments <= kNumRegs);
  static_assert([] {
    for (int index = 0; index < kRegisterPassedArguments; ++index) {
      if (kCArgRegs[index].code() != index) return false;
    }
    return true;
  }());

  V8_EXPORT_PRIVATE static Address CallImpl(Isolate* isolate, Address entry,
                                            size_t argc, const intptr_t* argv);

  template <typename T>
  static constexpr bool IsGeneral() {
    if constexpr (std::is_void_v<T> || std::is_pointer_v<T>) {
      return true;
    } else {
      static_assert(std::is_arithmetic_v<T>);
      return std::is_integral_v<T> && sizeof(T) <= sizeof(intptr_t);
    }
  }

  template <typename T>
  static intptr_t ConvertArg(T arg) {
    if constexpr (std::is_pointer_v<T>) {
      return reinterpret_cast<intptr_t>(arg);
    } else {
      static_assert(std::is_integral_v<T>);
      static_assert(sizeof(T) <= sizeof(intptr_t));
      return static_cast<intptr_t>(arg);
    }
  }

  template <typename T>
  static T ConvertReturn(Address value) {
    if constexpr (std::is_void_v<T>) {
      return;
    } else if constexpr (std::is_pointer_v<T>) {
      return reinterpret_cast<T>(value);
    } else {
      static_assert(std::is_integral_v<T>);
      return static_cast<T>(value);
    }
  }
};

}  // namespace internal
}  // namespace v8

#endif  // V8_EXECUTION_WASM_WASM_BUILTIN_DISPATCH_H_
