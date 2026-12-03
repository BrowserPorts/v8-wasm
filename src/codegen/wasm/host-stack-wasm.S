// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

.globl v8_wasm_host_stack_used
.globl v8_wasm_resume_segment
.globl v8_wasm_get_host_stack_used

.section .globals,"",@

.globaltype v8_wasm_host_stack_used, i32
v8_wasm_host_stack_used:

.globaltype v8_wasm_resume_segment, i32
v8_wasm_resume_segment:

.section .text,"",@

v8_wasm_get_host_stack_used:
  .functype v8_wasm_get_host_stack_used () -> (i32)
  global.get v8_wasm_host_stack_used
  end_function
