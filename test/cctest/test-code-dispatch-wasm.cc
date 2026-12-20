// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <memory>

#include "include/v8-isolate.h"
#include "src/base/memory.h"
#include "src/base/platform/semaphore.h"
#include "src/codegen/macro-assembler-inl.h"
#include "src/codegen/wasm/builtin-abi-wasm.h"
#include "src/codegen/wasm/code-dispatch-wasm.h"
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

class DormantIsolateThread final : public SandboxableThread {
 public:
  explicit DormantIsolateThread(const TestingAssemblerBuffer* main_code,
                                bool call_inactive_ack = false)
      : SandboxableThread(Options("DormantIsolateThread")),
        main_code_(main_code),
        call_inactive_ack_(call_inactive_ack) {}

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
      // Park completely without pumping any message loop or tasks.
      resume_.Wait();
      if (call_inactive_ack_) {
        // B1 regression: calling AcknowledgeRetiredCodeIds while inactive
        // after compaction must not lose recycled IDs.
        CodeDispatch::AcknowledgeRetiredCodeIds();
      }
      CHECK_EQ(expected_after_resume_, CallAdd(i_isolate, *main_code_, 23));
    }
    isolate->Dispose();
  }

  void WaitUntilEntered() { entered_.Wait(); }

  void ResumeWith(const TestingAssemblerBuffer* reused, int expected) {
    main_code_ = reused;
    expected_after_resume_ = expected;
    resume_.Signal();
  }

 private:
  const TestingAssemblerBuffer* main_code_;
  bool call_inactive_ack_;
  int expected_after_resume_ = 0;
  v8::base::Semaphore entered_{0};
  v8::base::Semaphore resume_{0};
};

TEST(RetiredCodeIdIsReusedWhileDormantThreadIsParked) {
  Isolate* isolate = CcTest::i_isolate();
  HandleScope handles(isolate);

  std::unique_ptr<TestingAssemblerBuffer> retired = AssembleAdd(isolate, 1);
  CHECK_EQ(24, CallAdd(isolate, *retired, 23));
  const uint32_t retired_id = CodeIdOf(*retired);

  DormantIsolateThread thread(retired.get());
  CHECK(thread.Start());
  thread.WaitUntilEntered();

  // Release while dormant thread is parked (no message loop pump).
  retired.reset();
  std::unique_ptr<TestingAssemblerBuffer> reused = AssembleAdd(isolate, 3);
  CHECK_EQ(retired_id, CodeIdOf(*reused));
  CHECK_EQ(26, CallAdd(isolate, *reused, 23));

  thread.ResumeWith(reused.get(), 26);
  thread.Join();
}

TEST(InactiveAcknowledgeAfterCompactionDoesNotDispatchStaleCode) {
  Isolate* isolate = CcTest::i_isolate();
  HandleScope handles(isolate);

  CodeDispatch::SetMaxTombstonesForTesting(2);
  std::unique_ptr<TestingAssemblerBuffer> retired = AssembleAdd(isolate, 1);
  CHECK_EQ(24, CallAdd(isolate, *retired, 23));
  const uint32_t retired_id = CodeIdOf(*retired);

  DormantIsolateThread thread(retired.get(), /*call_inactive_ack=*/true);
  CHECK(thread.Start());
  thread.WaitUntilEntered();

  const uint64_t resets_before =
      CodeDispatch::GetReclamationStatsForTesting().full_reset_count;
  retired.reset();
  // Churn enough retirements to overflow the bounded tombstone log.
  for (int i = 0; i < 8; ++i) {
    auto churn = AssembleAdd(isolate, 10 + i);
    CHECK_EQ(33 + i, CallAdd(isolate, *churn, 23));
  }
  std::unique_ptr<TestingAssemblerBuffer> reused = AssembleAdd(isolate, 7);
  CHECK_EQ(retired_id, CodeIdOf(*reused));
  CHECK_EQ(30, CallAdd(isolate, *reused, 23));

  thread.ResumeWith(reused.get(), 30);
  thread.Join();

  const auto stats = CodeDispatch::GetReclamationStatsForTesting();
  CHECK_GT(stats.full_reset_count, resets_before);
  CodeDispatch::SetMaxTombstonesForTesting(4096);
}

}  // namespace test_code_dispatch_wasm
}  // namespace internal
}  // namespace v8
