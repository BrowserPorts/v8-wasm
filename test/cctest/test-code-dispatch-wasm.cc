// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>

#include "include/libplatform/libplatform.h"
#include "include/v8-isolate.h"
#include "src/base/memory.h"
#include "src/base/platform/semaphore.h"
#include "src/codegen/macro-assembler-inl.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/execution/simulator.h"
#include "src/handles/handles-inl.h"
#include "src/sandbox/sandboxable-thread.h"
#include "test/cctest/cctest.h"
#include "test/common/assembler-tester.h"

namespace v8 {
namespace internal {
namespace test_code_dispatch_wasm {

using F0 = int(int);

std::unique_ptr<TestingAssemblerBuffer> AssembleAdd(Isolate* isolate,
                                                    int32_t addend) {
  std::unique_ptr<TestingAssemblerBuffer> buffer = AllocateAssemblerBuffer();
  {
    AssemblerBufferWriteScope rw_buffer_scope(*buffer);
    MacroAssembler masm(isolate, CodeObjectRequired{true},
                        buffer->CreateView());
    masm.CodeEntry();
    masm.AddImm(w0, w0, addend);
    masm.Ret();
    CodeDesc desc;
    masm.GetCode(isolate, &desc);
    FlushInstructionCache(buffer->start(), buffer->size());
  }
  return buffer;
}

int CallAdd(Isolate* isolate, const TestingAssemblerBuffer& buffer, int value) {
  return GeneratedCode<F0>::FromBuffer(isolate, buffer.start()).Call(value);
}

uint32_t CodeIdOf(const TestingAssemblerBuffer& buffer) {
  return base::ReadUnalignedValue<uint32_t>(
      reinterpret_cast<Address>(buffer.start()) +
      wasm_builtin_abi::kCodeIdOffset);
}

class IdleIsolateThread final : public SandboxableThread {
 public:
  explicit IdleIsolateThread(const TestingAssemblerBuffer* main_code)
      : SandboxableThread(Options("IdleIsolateThread")),
        main_code_(main_code) {}

  void Run() final {
    v8::Isolate::CreateParams create_params;
    create_params.array_buffer_allocator = CcTest::array_buffer_allocator();
    v8::Isolate* isolate = v8::Isolate::New(create_params);
    {
      v8::Isolate::Scope isolate_scope(isolate);
      Isolate* i_isolate = reinterpret_cast<Isolate*>(isolate);
      HandleScope handles(i_isolate);
      std::unique_ptr<TestingAssemblerBuffer> buffer =
          AssembleAdd(i_isolate, 4);
      CHECK_EQ(27, CallAdd(i_isolate, *buffer, 23));
      CHECK_EQ(24, CallAdd(i_isolate, *main_code_, 23));
      entered_.Signal();
      requested_.Wait();
      while (
          v8::platform::PumpMessageLoop(CcTest::default_platform(), isolate)) {
      }
      acknowledged_.Signal();
      reused_.Wait();
      CHECK_EQ(26, CallAdd(i_isolate, *main_code_, 23));
    }
    isolate->Dispose();
  }

  void WaitUntilEntered() { entered_.Wait(); }

  void ServiceRequest() {
    requested_.Signal();
    acknowledged_.Wait();
  }

  void CallReused(const TestingAssemblerBuffer* reused) {
    main_code_ = reused;
    reused_.Signal();
  }

 private:
  const TestingAssemblerBuffer* main_code_;
  v8::base::Semaphore entered_{0};
  v8::base::Semaphore requested_{0};
  v8::base::Semaphore acknowledged_{0};
  v8::base::Semaphore reused_{0};
};

TEST(RetiredCodeIdIsReusedOnceAnIdleIsolateAcknowledges) {
  Isolate* isolate = CcTest::i_isolate();
  HandleScope handles(isolate);

  std::unique_ptr<TestingAssemblerBuffer> retired = AssembleAdd(isolate, 1);
  CHECK_EQ(24, CallAdd(isolate, *retired, 23));
  const uint32_t retired_id = CodeIdOf(*retired);

  IdleIsolateThread thread(retired.get());
  CHECK(thread.Start());
  thread.WaitUntilEntered();

  retired.reset();
  std::unique_ptr<TestingAssemblerBuffer> pending = AssembleAdd(isolate, 2);
  CHECK_NE(retired_id, CodeIdOf(*pending));
  CHECK_EQ(25, CallAdd(isolate, *pending, 23));
  std::unique_ptr<TestingAssemblerBuffer> probe = AssembleAdd(isolate, 5);
  CHECK_NE(retired_id, CodeIdOf(*probe));

  thread.ServiceRequest();
  std::unique_ptr<TestingAssemblerBuffer> reused = AssembleAdd(isolate, 3);
  CHECK_EQ(retired_id, CodeIdOf(*reused));
  CHECK_EQ(26, CallAdd(isolate, *reused, 23));

  thread.CallReused(reused.get());
  thread.Join();
}

}  // namespace test_code_dispatch_wasm
}  // namespace internal
}  // namespace v8
