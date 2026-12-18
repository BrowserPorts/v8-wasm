// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "src/codegen/wasm/builtin-abi-wasm.h"

#if defined(__wasm64__)
#define V8_WASM_POINTER i64
#define V8_WASM_POINTER_CONST i64.const
#define V8_WASM_POINTER_LT_U i64.lt_u
#else
#define V8_WASM_POINTER i32
#define V8_WASM_POINTER_CONST i32.const
#define V8_WASM_POINTER_LT_U i32.lt_u
#endif

#define V8_WASM_FIRST_GENERAL_TYPE(index) V8_WASM_POINTER
#define V8_WASM_GENERAL_TYPE(index) , V8_WASM_POINTER
#define V8_WASM_FLOAT_TYPE(index) , f64
#define V8_WASM_UNIFORM_TYPES                                      \
  V8_WASM_UNIFORM_PARAMETERS(V8_WASM_FIRST_GENERAL_TYPE,           \
                             V8_WASM_GENERAL_TYPE, V8_WASM_GENERAL_TYPE, \
                             V8_WASM_FLOAT_TYPE)

#define V8_WASM_GET(index) local.get index;
#define V8_WASM_GET_TARGET(index) \
  local.get V8_WASM_CALL_ENTRY_TARGET_PARAMETER;
#define V8_WASM_FORWARD \
  V8_WASM_UNIFORM_PARAMETERS(V8_WASM_GET, V8_WASM_GET, V8_WASM_GET, V8_WASM_GET)
#define V8_WASM_FORWARD_WITH_ENTRY                                \
  V8_WASM_UNIFORM_PARAMETERS(V8_WASM_GET, V8_WASM_GET,             \
                             V8_WASM_GET_TARGET, V8_WASM_GET)

#define V8_WASM_JS_TYPES                                                   \
  V8_WASM_POINTER, V8_WASM_POINTER, V8_WASM_POINTER, V8_WASM_POINTER,     \
  V8_WASM_POINTER, V8_WASM_POINTER, V8_WASM_POINTER, V8_WASM_POINTER

#define V8_WASM_JS_FORWARD                                                 \
  local.get 0; local.get 1; local.get 2; local.get 3;                     \
  local.get 4; local.get 5; local.get 6; local.get 7;

#define V8_WASM_JS_FORWARD_FROM_UNIFORM_WITH_ENTRY                         \
  local.get 0; local.get 3; local.get 4; local.get 9;                     \
  local.get 10; local.get 11; local.get 13;                               \
  local.get V8_WASM_CALL_ENTRY_TARGET_PARAMETER;

#define V8_WASM_UNIFORM_FORWARD_FROM_JS                                    \
  local.get 0; V8_WASM_POINTER_CONST 0; V8_WASM_POINTER_CONST 0;          \
  local.get 1; local.get 2;                                               \
  V8_WASM_POINTER_CONST 0; V8_WASM_POINTER_CONST 0;                       \
  V8_WASM_POINTER_CONST 0; V8_WASM_POINTER_CONST 0;                       \
  local.get 3; local.get 4; local.get 5;                                  \
  V8_WASM_POINTER_CONST 0; local.get 6;

.globl v8_wasm_generated_code_table
.globl v8_wasm_js_code_table
.globl v8_wasm_call_entry
.globl v8_wasm_install_generated_code
.globl v8_wasm_install_js_code
.globl v8_wasm_reset_generated_code_table
.globl v8_wasm_reset_generated_code

.tabletype v8_wasm_generated_code_table, funcref, 0
v8_wasm_generated_code_table:

.tabletype v8_wasm_js_code_table, funcref, 0
v8_wasm_js_code_table:

.tabletype __indirect_function_table, funcref

.section .text,"",@

.functype v8_wasm_grow_generated_code_table (i32) -> ()
.functype v8_wasm_install_generated_code_on_this_thread (i32) -> ()

v8_wasm_call_entry:
  .functype v8_wasm_call_entry (V8_WASM_UNIFORM_TYPES, V8_WASM_POINTER) -> (V8_WASM_POINTER)
  .local i32
  local.get V8_WASM_CALL_ENTRY_TARGET_PARAMETER
  V8_WASM_POINTER_CONST __heap_base
  V8_WASM_POINTER_LT_U
  if
  V8_WASM_FORWARD
  local.get V8_WASM_CALL_ENTRY_TARGET_PARAMETER
  return_call_indirect __indirect_function_table, (V8_WASM_UNIFORM_TYPES) -> (V8_WASM_POINTER)
  end_if
  local.get V8_WASM_CALL_ENTRY_TARGET_PARAMETER
  i32.load 0
  local.tee V8_WASM_CALL_ENTRY_ID_LOCAL
#if V8_WASM_JS_ABI_ENABLED
  i32.const V8_WASM_JS_CODE_ID_BIT
  i32.and
  if
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
  i32.const V8_WASM_JS_CODE_ID_BIT
  i32.xor
  local.tee V8_WASM_CALL_ENTRY_ID_LOCAL
  table.size v8_wasm_js_code_table
  i32.ge_u
  if
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
  call v8_wasm_grow_generated_code_table
  end_if
  V8_WASM_JS_FORWARD_FROM_UNIFORM_WITH_ENTRY
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
  return_call_indirect v8_wasm_js_code_table, (V8_WASM_JS_TYPES) -> (V8_WASM_POINTER)
  end_if
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
#endif
  table.size v8_wasm_generated_code_table
  i32.ge_u
  if
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
  call v8_wasm_grow_generated_code_table
  end_if
  V8_WASM_FORWARD_WITH_ENTRY
  local.get V8_WASM_CALL_ENTRY_ID_LOCAL
  return_call_indirect v8_wasm_generated_code_table, (V8_WASM_UNIFORM_TYPES) -> (V8_WASM_POINTER)
  end_function

v8_wasm_install_generated_code:
  .functype v8_wasm_install_generated_code (V8_WASM_UNIFORM_TYPES) -> (V8_WASM_POINTER)
  .local i32
  local.get V8_WASM_STACK_POINTER_PARAMETER
  i32.load 0
  local.tee V8_WASM_INSTALLER_ID_LOCAL
  i32.const V8_WASM_REDISPATCH_CODE_ID
  i32.eq
#if V8_WASM_JS_ABI_ENABLED
  local.get V8_WASM_INSTALLER_ID_LOCAL
  i32.const V8_WASM_JS_CODE_ID_BIT
  i32.and
  i32.or
#endif
  if
  V8_WASM_FORWARD
  local.get V8_WASM_STACK_POINTER_PARAMETER
  return_call v8_wasm_call_entry
  end_if
  local.get V8_WASM_INSTALLER_ID_LOCAL
  call v8_wasm_install_generated_code_on_this_thread
  V8_WASM_FORWARD
  local.get V8_WASM_INSTALLER_ID_LOCAL
  return_call_indirect v8_wasm_generated_code_table, (V8_WASM_UNIFORM_TYPES) -> (V8_WASM_POINTER)
  end_function

v8_wasm_install_js_code:
  .functype v8_wasm_install_js_code (V8_WASM_JS_TYPES) -> (V8_WASM_POINTER)
  .local i32
  local.get V8_WASM_JS_CODE_ENTRY_PARAMETER
  i32.load 0
  local.tee V8_WASM_JS_INSTALLER_ID_LOCAL
  i32.const V8_WASM_JS_CODE_ID_BIT
  i32.and
  i32.eqz
  if
  V8_WASM_UNIFORM_FORWARD_FROM_JS
  local.get V8_WASM_JS_CODE_ENTRY_PARAMETER
  return_call v8_wasm_call_entry
  end_if
  local.get V8_WASM_JS_INSTALLER_ID_LOCAL
  i32.const V8_WASM_JS_CODE_ID_BIT
  i32.xor
  local.tee V8_WASM_JS_INSTALLER_ID_LOCAL
  call v8_wasm_install_generated_code_on_this_thread
  V8_WASM_JS_FORWARD
  local.get V8_WASM_JS_INSTALLER_ID_LOCAL
  return_call_indirect v8_wasm_js_code_table, (V8_WASM_JS_TYPES) -> (V8_WASM_POINTER)
  end_function

v8_wasm_reset_generated_code_table:
  .functype v8_wasm_reset_generated_code_table () -> ()
  i32.const 0
  V8_WASM_POINTER_CONST v8_wasm_install_generated_code
  table.get __indirect_function_table
  table.size v8_wasm_generated_code_table
  table.fill v8_wasm_generated_code_table
  i32.const 0
  V8_WASM_POINTER_CONST v8_wasm_install_js_code
  table.get __indirect_function_table
  table.size v8_wasm_js_code_table
  table.fill v8_wasm_js_code_table
  end_function

v8_wasm_reset_generated_code:
  .functype v8_wasm_reset_generated_code (i32) -> ()
  local.get 0
  table.size v8_wasm_generated_code_table
  i32.lt_u
  if
  local.get 0
  V8_WASM_POINTER_CONST v8_wasm_install_generated_code
  table.get __indirect_function_table
  table.set v8_wasm_generated_code_table
  end_if
  local.get 0
  table.size v8_wasm_js_code_table
  i32.lt_u
  if
  local.get 0
  V8_WASM_POINTER_CONST v8_wasm_install_js_code
  table.get __indirect_function_table
  table.set v8_wasm_js_code_table
  end_if
  end_function
