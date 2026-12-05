#include "src/wasm-api/v8_bridge_core.h"

#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

namespace v8_wasm_api {

namespace {

constexpr size_t kScratchBufferSize = 64 * 1024;
thread_local uint8_t g_scratch_buffer[kScratchBufferSize];
thread_local MaybeScratch g_maybe_scratch;

enum class ScopeKind : uint8_t {
  kHandleScope = 1,
  kEscapableHandleScope = 2,
  kSealHandleScope = 3,
  kTryCatch = 4,
  kIsolateScope = 5,
  kContextScope = 6,
  kLocker = 7,
  kUnlocker = 8,
  kMicrotasksScope = 9,
  kDisallowJs = 10,
  kAllowJs = 11,
  kSafeForTermination = 12,
};

struct ScopeSlot {
  ScopeKind kind;
  uint32_t id;
  void* ptr;
};

struct ThreadScopeStack {
  std::vector<ScopeSlot> slots;
  uint32_t next_id = 1;

  template <typename T>
  struct Holder {
    T value;
    template <typename... Args>
    explicit Holder(Args&&... args) : value(std::forward<Args>(args)...) {}
  };

  template <typename T, typename... Args>
  uint32_t Push(ScopeKind kind, Args&&... args) {
    auto* h = new Holder<T>(std::forward<Args>(args)...);
    uint32_t id = next_id++;
    slots.push_back(ScopeSlot{kind, id, h});
    return id;
  }

  template <typename T>
  T* FindPtr(uint32_t id, ScopeKind expected) {
    for (auto it = slots.rbegin(); it != slots.rend(); ++it) {
      if (it->id == id) {
        return it->kind == expected ? &(static_cast<Holder<T>*>(it->ptr)->value)
                                    : nullptr;
      }
    }
    return nullptr;
  }

  template <typename T>
  uint32_t Pop(uint32_t id, ScopeKind expected) {
    if (slots.empty()) return 0;
    ScopeSlot top = slots.back();
    if (top.id != id || top.kind != expected) return 0;
    slots.pop_back();
    delete static_cast<Holder<T>*>(top.ptr);
    return 1;
  }
};

thread_local ThreadScopeStack g_scope_stack;

struct GlobalEntry {
  v8::Global<v8::Data> handle;
  uint32_t weak_callback_id = 0;
  bool in_use = false;
};

std::vector<GlobalEntry*>& GlobalTable() {
  static std::vector<GlobalEntry*> table(1, nullptr);
  return table;
}

#if defined(__EMSCRIPTEN__)
EM_JS(void, js_invoke_function_callback, (uint32_t cb_id, uint32_t info_ptr), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn(info_ptr);
});

EM_JS(void, js_invoke_accessor_getter,
      (uint32_t cb_id, uint32_t prop_local, uint32_t info_ptr), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn(prop_local, info_ptr);
});

EM_JS(uint32_t, js_invoke_accessor_setter,
      (uint32_t cb_id, uint32_t prop_local, uint32_t val_local, uint32_t info_ptr), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  return fn ? (fn(prop_local, val_local, info_ptr) | 0) : 0;
});

EM_JS(void, js_invoke_promise_reject,
      (uint32_t cb_id, uint32_t event, uint32_t promise_local, uint32_t value_local), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn(event, promise_local, value_local);
});

EM_JS(void, js_invoke_interrupt, (uint32_t cb_id, uint32_t isolate_ptr), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn(isolate_ptr);
});

EM_JS(void, js_invoke_microtask, (uint32_t cb_id), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn();
});

EM_JS(void, js_invoke_weak_callback, (uint32_t cb_id, uint32_t global_id), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  if (fn) fn(global_id);
});

EM_JS(uint32_t, js_invoke_resolve_module,
      (uint32_t cb_id, uint32_t ctx_local, uint32_t specifier_local,
       uint32_t import_attrs_local, uint32_t referrer_local), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(cb_id);
  return fn ? (fn(ctx_local, specifier_local, import_attrs_local, referrer_local) >>> 0) : 0;
});

EM_JS(void, js_invoke_inspector_response,
      (uint32_t channel_id, int32_t call_id, uint32_t ptr, uint32_t len, uint32_t is_utf8), {
  const ch = globalThis.__v8WasmApiCallbacks?.get(channel_id);
  if (ch && ch.sendResponse) ch.sendResponse(call_id, ptr, len, is_utf8);
});

EM_JS(void, js_invoke_inspector_notification,
      (uint32_t channel_id, uint32_t ptr, uint32_t len, uint32_t is_utf8), {
  const ch = globalThis.__v8WasmApiCallbacks?.get(channel_id);
  if (ch && ch.sendNotification) ch.sendNotification(ptr, len, is_utf8);
});

EM_JS(void, js_invoke_inspector_flush, (uint32_t channel_id), {
  const ch = globalThis.__v8WasmApiCallbacks?.get(channel_id);
  if (ch && ch.flushProtocolNotifications) ch.flushProtocolNotifications();
});

EM_JS(void, js_invoke_inspector_pause, (uint32_t client_id, int32_t group_id), {
  const cl = globalThis.__v8WasmApiCallbacks?.get(client_id);
  if (cl && cl.runMessageLoopOnPause) cl.runMessageLoopOnPause(group_id);
});

EM_JS(void, js_invoke_inspector_quit_pause, (uint32_t client_id), {
  const cl = globalThis.__v8WasmApiCallbacks?.get(client_id);
  if (cl && cl.quitMessageLoopOnPause) cl.quitMessageLoopOnPause();
});

EM_JS(void, js_invoke_output_stream_chunk,
      (uint32_t stream_id, uint32_t data_ptr, int32_t size), {
  const fn = globalThis.__v8WasmApiCallbacks?.get(stream_id);
  if (fn) fn(data_ptr, size);
});
#else
void js_invoke_function_callback(uint32_t, uint32_t) {}
void js_invoke_accessor_getter(uint32_t, uint32_t, uint32_t) {}
uint32_t js_invoke_accessor_setter(uint32_t, uint32_t, uint32_t, uint32_t) { return 0; }
void js_invoke_promise_reject(uint32_t, uint32_t, uint32_t, uint32_t) {}
void js_invoke_interrupt(uint32_t, uint32_t) {}
void js_invoke_microtask(uint32_t) {}
void js_invoke_weak_callback(uint32_t, uint32_t) {}
uint32_t js_invoke_resolve_module(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { return 0; }
void js_invoke_inspector_response(uint32_t, int32_t, uint32_t, uint32_t, uint32_t) {}
void js_invoke_inspector_notification(uint32_t, uint32_t, uint32_t, uint32_t) {}
void js_invoke_inspector_flush(uint32_t) {}
void js_invoke_inspector_pause(uint32_t, int32_t) {}
void js_invoke_inspector_quit_pause(uint32_t) {}
void js_invoke_output_stream_chunk(uint32_t, uint32_t, int32_t) {}
#endif

void TrampolineFunctionCallback(const v8::FunctionCallbackInfo<v8::Value>& info) {
  uint32_t cb_id = info.Data().As<v8::Uint32>()->Value();
  js_invoke_function_callback(cb_id, ConstPtrToU32(&info));
}

void TrampolineAccessorGetter(v8::Local<v8::Name> property,
                              const v8::PropertyCallbackInfo<v8::Value>& info) {
  uint32_t cb_id = info.Data().As<v8::Uint32>()->Value();
  js_invoke_accessor_getter(cb_id, LocalToU32(property), ConstPtrToU32(&info));
}

void TrampolineAccessorSetter(
    v8::Local<v8::Name> property, v8::Local<v8::Value> value,
    const v8::PropertyCallbackInfo<v8::Boolean>& info) {
  uint32_t cb_id = info.Data().As<v8::Uint32>()->Value();
  uint32_t res = js_invoke_accessor_setter(cb_id, LocalToU32(property),
                                           LocalToU32(value),
                                           ConstPtrToU32(&info));
  info.GetReturnValue().Set(res != 0);
}

thread_local uint32_t g_promise_reject_cb_id = 0;

void TrampolinePromiseReject(v8::PromiseRejectMessage message) {
  if (g_promise_reject_cb_id == 0) return;
  js_invoke_promise_reject(g_promise_reject_cb_id,
                           static_cast<uint32_t>(message.GetEvent()),
                           LocalToU32(message.GetPromise()),
                           LocalToU32(message.GetValue()));
}

void TrampolineInterrupt(v8::Isolate* isolate, void* data) {
  uint32_t cb_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data));
  js_invoke_interrupt(cb_id, PtrToU32(isolate));
}

void TrampolineMicrotask(void* data) {
  uint32_t cb_id = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data));
  js_invoke_microtask(cb_id);
}

void TrampolineWeakCallback(const v8::WeakCallbackInfo<GlobalEntry>& data) {
  GlobalEntry* entry = data.GetParameter();
  uint32_t cb_id = entry->weak_callback_id;
  entry->handle.Reset();
  uint32_t global_id = 0;
  auto& tbl = GlobalTable();
  for (uint32_t i = 1; i < tbl.size(); ++i) {
    if (tbl[i] == entry) {
      global_id = i;
      break;
    }
  }
  if (cb_id != 0) js_invoke_weak_callback(cb_id, global_id);
}

thread_local uint32_t g_resolve_module_cb_id = 0;

v8::MaybeLocal<v8::Module> TrampolineResolveModule(
    v8::Local<v8::Context> context, v8::Local<v8::String> specifier,
    v8::Local<v8::FixedArray> import_attributes,
    v8::Local<v8::Module> referrer) {
  uint32_t bits = js_invoke_resolve_module(
      g_resolve_module_cb_id, LocalToU32(context), LocalToU32(specifier),
      LocalToU32(import_attributes), LocalToU32(referrer));
  return U32ToMaybeLocal<v8::Module>(bits);
}

class JsInspectorChannel final : public v8_inspector::V8Inspector::Channel {
 public:
  explicit JsInspectorChannel(uint32_t channel_id) : channel_id_(channel_id) {}

  void sendResponse(
      int callId,
      std::unique_ptr<v8_inspector::StringBuffer> message) override {
    v8_inspector::StringView v = message->string();
    if (v.is8Bit()) {
      js_invoke_inspector_response(channel_id_, callId,
                                   ConstPtrToU32(v.characters8()),
                                   static_cast<uint32_t>(v.length()), 1);
    } else {
      js_invoke_inspector_response(channel_id_, callId,
                                   ConstPtrToU32(v.characters16()),
                                   static_cast<uint32_t>(v.length()), 0);
    }
  }

  void sendNotification(
      std::unique_ptr<v8_inspector::StringBuffer> message) override {
    v8_inspector::StringView v = message->string();
    if (v.is8Bit()) {
      js_invoke_inspector_notification(channel_id_,
                                       ConstPtrToU32(v.characters8()),
                                       static_cast<uint32_t>(v.length()), 1);
    } else {
      js_invoke_inspector_notification(channel_id_,
                                       ConstPtrToU32(v.characters16()),
                                       static_cast<uint32_t>(v.length()), 0);
    }
  }

  void flushProtocolNotifications() override {
    js_invoke_inspector_flush(channel_id_);
  }

 private:
  uint32_t channel_id_;
};

class JsInspectorClient final : public v8_inspector::V8InspectorClient {
 public:
  JsInspectorClient(v8::Isolate* isolate, uint32_t client_id)
      : isolate_(isolate), client_id_(client_id) {}

  void runMessageLoopOnPause(int contextGroupId) override {
    js_invoke_inspector_pause(client_id_, contextGroupId);
  }

  void quitMessageLoopOnPause() override {
    js_invoke_inspector_quit_pause(client_id_);
  }

  v8::Local<v8::Context> ensureDefaultContextInGroup(
      int /*contextGroupId*/) override {
    return isolate_->GetCurrentContext();
  }

 private:
  v8::Isolate* isolate_;
  uint32_t client_id_;
};

class JsOutputStream final : public v8::OutputStream {
 public:
  explicit JsOutputStream(uint32_t stream_id) : stream_id_(stream_id) {}
  void EndOfStream() override {}
  WriteResult WriteAsciiChunk(char* data, int size) override {
    js_invoke_output_stream_chunk(stream_id_, PtrToU32(data), size);
    return kContinue;
  }

 private:
  uint32_t stream_id_;
};

}  // namespace

MaybeScratch& ThreadMaybeScratch() { return g_maybe_scratch; }

}  // namespace v8_wasm_api

using namespace v8_wasm_api;

extern "C" {

V8_WASM_EXPORT uint32_t v8_api_scratch_ptr() {
  return PtrToU32(g_scratch_buffer);
}

V8_WASM_EXPORT uint32_t v8_api_scratch_size() {
  return static_cast<uint32_t>(kScratchBufferSize);
}

V8_WASM_EXPORT uint32_t v8_api_alloc(uint32_t bytes) {
  return PtrToU32(std::malloc(bytes));
}

V8_WASM_EXPORT void v8_api_free(uint32_t ptr) {
  std::free(U32ToPtr<void>(ptr));
}

V8_WASM_EXPORT int32_t v8_api_maybe_i32() {
  return static_cast<int32_t>(ThreadMaybeScratch().i64);
}

V8_WASM_EXPORT uint32_t v8_api_maybe_u32() {
  return static_cast<uint32_t>(ThreadMaybeScratch().i64);
}

V8_WASM_EXPORT int64_t v8_api_maybe_i64() {
  return ThreadMaybeScratch().i64;
}

V8_WASM_EXPORT double v8_api_maybe_f64() {
  return ThreadMaybeScratch().f64;
}

V8_WASM_EXPORT uint32_t v8_api_scope_handle_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::HandleScope>(ScopeKind::kHandleScope,
                                             U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_handle_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::HandleScope>(scope_id, ScopeKind::kHandleScope);
}

V8_WASM_EXPORT uint32_t v8_api_scope_escapable_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::EscapableHandleScope>(
      ScopeKind::kEscapableHandleScope, U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_escapable_escape(uint32_t scope_id,
                                                      uint32_t local_bits) {
  auto* scope = g_scope_stack.FindPtr<v8::EscapableHandleScope>(
      scope_id, ScopeKind::kEscapableHandleScope);
  if (!scope) return 0;
  return LocalToU32(scope->Escape(U32ToLocal<v8::Data>(local_bits)));
}

V8_WASM_EXPORT uint32_t v8_api_scope_escapable_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::EscapableHandleScope>(
      scope_id, ScopeKind::kEscapableHandleScope);
}

V8_WASM_EXPORT uint32_t v8_api_scope_seal_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::SealHandleScope>(
      ScopeKind::kSealHandleScope, U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_seal_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::SealHandleScope>(scope_id,
                                                ScopeKind::kSealHandleScope);
}

V8_WASM_EXPORT uint32_t v8_api_scope_isolate_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::Isolate::Scope>(
      ScopeKind::kIsolateScope, U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_isolate_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::Isolate::Scope>(scope_id,
                                               ScopeKind::kIsolateScope);
}

V8_WASM_EXPORT uint32_t v8_api_scope_context_enter(uint32_t ctx_local) {
  return g_scope_stack.Push<v8::Context::Scope>(
      ScopeKind::kContextScope, U32ToLocal<v8::Context>(ctx_local));
}

V8_WASM_EXPORT uint32_t v8_api_scope_context_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::Context::Scope>(scope_id,
                                               ScopeKind::kContextScope);
}

V8_WASM_EXPORT uint32_t v8_api_scope_locker_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::Locker>(ScopeKind::kLocker,
                                        U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_locker_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::Locker>(scope_id, ScopeKind::kLocker);
}

V8_WASM_EXPORT uint32_t v8_api_scope_unlocker_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::Unlocker>(ScopeKind::kUnlocker,
                                          U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_scope_unlocker_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::Unlocker>(scope_id, ScopeKind::kUnlocker);
}

V8_WASM_EXPORT uint32_t v8_api_scope_microtasks_enter(uint32_t ctx_local,
                                                      int32_t type) {
  return g_scope_stack.Push<v8::MicrotasksScope>(
      ScopeKind::kMicrotasksScope, U32ToLocal<v8::Context>(ctx_local),
      static_cast<v8::MicrotasksScope::Type>(type));
}

V8_WASM_EXPORT uint32_t v8_api_scope_microtasks_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::MicrotasksScope>(scope_id,
                                                ScopeKind::kMicrotasksScope);
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_enter(uint32_t isolate_ptr) {
  return g_scope_stack.Push<v8::TryCatch>(ScopeKind::kTryCatch,
                                          U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_exit(uint32_t scope_id) {
  return g_scope_stack.Pop<v8::TryCatch>(scope_id, ScopeKind::kTryCatch);
}

static v8::TryCatch* GetTryCatch(uint32_t scope_id) {
  return g_scope_stack.FindPtr<v8::TryCatch>(scope_id, ScopeKind::kTryCatch);
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_has_caught(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc && tc->HasCaught() ? 1 : 0;
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_can_continue(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc && tc->CanContinue() ? 1 : 0;
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_has_terminated(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc && tc->HasTerminated() ? 1 : 0;
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_exception(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc ? LocalToU32(tc->Exception()) : 0;
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_stack_trace(uint32_t scope_id,
                                                     uint32_t ctx_local) {
  auto* tc = GetTryCatch(scope_id);
  return tc ? MaybeLocalToU32(tc->StackTrace(U32ToLocal<v8::Context>(ctx_local)))
            : 0;
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_message(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc ? LocalToU32(tc->Message()) : 0;
}

V8_WASM_EXPORT void v8_api_try_catch_reset(uint32_t scope_id) {
  if (auto* tc = GetTryCatch(scope_id)) tc->Reset();
}

V8_WASM_EXPORT uint32_t v8_api_try_catch_rethrow(uint32_t scope_id) {
  auto* tc = GetTryCatch(scope_id);
  return tc ? LocalToU32(tc->ReThrow()) : 0;
}

V8_WASM_EXPORT void v8_api_try_catch_set_verbose(uint32_t scope_id, uint32_t v) {
  if (auto* tc = GetTryCatch(scope_id)) tc->SetVerbose(v != 0);
}

V8_WASM_EXPORT void v8_api_try_catch_set_capture_message(uint32_t scope_id,
                                                         uint32_t v) {
  if (auto* tc = GetTryCatch(scope_id)) tc->SetCaptureMessage(v != 0);
}

V8_WASM_EXPORT uint32_t v8_api_global_new(uint32_t isolate_ptr,
                                          uint32_t local_bits) {
  auto& tbl = GlobalTable();
  auto* entry = new GlobalEntry();
  entry->handle.Reset(U32ToPtr<v8::Isolate>(isolate_ptr),
                      U32ToLocal<v8::Data>(local_bits));
  entry->in_use = true;
  tbl.push_back(entry);
  return static_cast<uint32_t>(tbl.size() - 1);
}

V8_WASM_EXPORT uint32_t v8_api_global_get(uint32_t global_id,
                                          uint32_t isolate_ptr) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return 0;
  return LocalToU32(tbl[global_id]->handle.Get(U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT void v8_api_global_reset(uint32_t global_id) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return;
  tbl[global_id]->handle.Reset();
  delete tbl[global_id];
  tbl[global_id] = nullptr;
}

V8_WASM_EXPORT uint32_t v8_api_global_is_empty(uint32_t global_id) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return 1;
  return tbl[global_id]->handle.IsEmpty() ? 1 : 0;
}

V8_WASM_EXPORT void v8_api_global_set_weak(uint32_t global_id, uint32_t cb_id,
                                           int32_t type) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return;
  GlobalEntry* entry = tbl[global_id];
  entry->weak_callback_id = cb_id;
  entry->handle.SetWeak(entry, TrampolineWeakCallback,
                        static_cast<v8::WeakCallbackType>(type));
}

V8_WASM_EXPORT void v8_api_global_clear_weak(uint32_t global_id) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return;
  tbl[global_id]->weak_callback_id = 0;
  tbl[global_id]->handle.ClearWeak();
}

V8_WASM_EXPORT uint32_t v8_api_global_is_weak(uint32_t global_id) {
  auto& tbl = GlobalTable();
  if (global_id == 0 || global_id >= tbl.size() || !tbl[global_id]) return 0;
  return tbl[global_id]->handle.IsWeak() ? 1 : 0;
}

V8_WASM_EXPORT uint32_t v8_api_new_default_platform(int32_t thread_pool_size) {
  return UniqueToU32(v8::platform::NewDefaultPlatform(thread_pool_size));
}

V8_WASM_EXPORT uint32_t v8_api_new_single_threaded_default_platform() {
  return UniqueToU32(v8::platform::NewSingleThreadedDefaultPlatform());
}

V8_WASM_EXPORT void v8_api_delete_platform(uint32_t platform_ptr) {
  delete U32ToPtr<v8::Platform>(platform_ptr);
}

V8_WASM_EXPORT uint32_t v8_api_pump_message_loop(uint32_t platform_ptr,
                                                 uint32_t isolate_ptr,
                                                 uint32_t wait_for_work) {
  return v8::platform::PumpMessageLoop(
             U32ToPtr<v8::Platform>(platform_ptr),
             U32ToPtr<v8::Isolate>(isolate_ptr),
             wait_for_work ? v8::platform::MessageLoopBehavior::kWaitForWork
                           : v8::platform::MessageLoopBehavior::kDoNotWait)
             ? 1
             : 0;
}

V8_WASM_EXPORT void v8_api_run_idle_tasks(uint32_t platform_ptr,
                                          uint32_t isolate_ptr,
                                          double idle_time_seconds) {
  v8::platform::RunIdleTasks(U32ToPtr<v8::Platform>(platform_ptr),
                             U32ToPtr<v8::Isolate>(isolate_ptr),
                             idle_time_seconds);
}

V8_WASM_EXPORT void v8_api_notify_isolate_shutdown(uint32_t platform_ptr,
                                                   uint32_t isolate_ptr) {
  v8::platform::NotifyIsolateShutdown(U32ToPtr<v8::Platform>(platform_ptr),
                                      U32ToPtr<v8::Isolate>(isolate_ptr));
}

V8_WASM_EXPORT uint32_t v8_api_array_buffer_allocator_new_default() {
  return PtrToU32(v8::ArrayBuffer::Allocator::NewDefaultAllocator());
}

V8_WASM_EXPORT void v8_api_array_buffer_allocator_delete(uint32_t ptr) {
  delete U32ToPtr<v8::ArrayBuffer::Allocator>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_create_params_new() {
  return PtrToU32(new v8::Isolate::CreateParams());
}

V8_WASM_EXPORT void v8_api_create_params_delete(uint32_t ptr) {
  delete U32ToPtr<v8::Isolate::CreateParams>(ptr);
}

V8_WASM_EXPORT void v8_api_create_params_set_allocator(uint32_t params_ptr,
                                                       uint32_t alloc_ptr) {
  U32ToPtr<v8::Isolate::CreateParams>(params_ptr)->array_buffer_allocator =
      U32ToPtr<v8::ArrayBuffer::Allocator>(alloc_ptr);
}

V8_WASM_EXPORT void v8_api_create_params_set_snapshot_blob(uint32_t params_ptr,
                                                           uint32_t data_ptr,
                                                           int32_t raw_size) {
  auto* blob = new v8::StartupData{U32ToPtr<const char>(data_ptr), raw_size};
  U32ToPtr<v8::Isolate::CreateParams>(params_ptr)->snapshot_blob = blob;
}

V8_WASM_EXPORT uint32_t v8_api_isolate_new(uint32_t params_ptr) {
  return PtrToU32(
      v8::Isolate::New(*U32ToPtr<v8::Isolate::CreateParams>(params_ptr)));
}

V8_WASM_EXPORT void v8_api_isolate_dispose(uint32_t isolate_ptr) {
  U32ToPtr<v8::Isolate>(isolate_ptr)->Dispose();
}

V8_WASM_EXPORT uint32_t v8_api_string_new_from_utf8(uint32_t isolate_ptr,
                                                    uint32_t utf8_ptr,
                                                    int32_t len,
                                                    int32_t new_type) {
  return MaybeLocalToU32(v8::String::NewFromUtf8(
      U32ToPtr<v8::Isolate>(isolate_ptr), U32ToPtr<const char>(utf8_ptr),
      static_cast<v8::NewStringType>(new_type), len));
}

V8_WASM_EXPORT uint32_t v8_api_string_utf8_length(uint32_t str_local,
                                                  uint32_t isolate_ptr) {
  return static_cast<uint32_t>(
      U32ToLocal<v8::String>(str_local)->Utf8LengthV2(
          U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT uint32_t v8_api_string_write_utf8(uint32_t str_local,
                                                 uint32_t isolate_ptr,
                                                 uint32_t buf_ptr,
                                                 uint32_t capacity) {
  return static_cast<uint32_t>(U32ToLocal<v8::String>(str_local)->WriteUtf8V2(
      U32ToPtr<v8::Isolate>(isolate_ptr), U32ToPtr<char>(buf_ptr), capacity));
}

V8_WASM_EXPORT uint32_t v8_api_backing_store_data(uint32_t bs_shared_ptr) {
  auto bs = U32ToShared<v8::BackingStore>(bs_shared_ptr);
  return bs ? PtrToU32(bs->Data()) : 0;
}

V8_WASM_EXPORT uint32_t v8_api_backing_store_byte_length(uint32_t bs_shared_ptr) {
  auto bs = U32ToShared<v8::BackingStore>(bs_shared_ptr);
  return bs ? static_cast<uint32_t>(bs->ByteLength()) : 0;
}

V8_WASM_EXPORT uint32_t v8_api_backing_store_is_shared(uint32_t bs_shared_ptr) {
  auto bs = U32ToShared<v8::BackingStore>(bs_shared_ptr);
  return bs && bs->IsShared() ? 1 : 0;
}

V8_WASM_EXPORT void v8_api_backing_store_dispose(uint32_t bs_shared_ptr) {
  delete U32ToPtr<std::shared_ptr<v8::BackingStore>>(bs_shared_ptr);
}

V8_WASM_EXPORT uint32_t v8_api_script_origin_new(
    uint32_t resource_name_local, int32_t line_offset, int32_t col_offset,
    uint32_t is_shared_cross_origin, int32_t script_id,
    uint32_t source_map_url_local, uint32_t is_opaque, uint32_t is_wasm,
    uint32_t is_module) {
  return PtrToU32(new v8::ScriptOrigin(
      U32ToLocal<v8::Value>(resource_name_local), line_offset, col_offset,
      is_shared_cross_origin != 0, script_id,
      U32ToLocal<v8::Value>(source_map_url_local), is_opaque != 0, is_wasm != 0,
      is_module != 0));
}

V8_WASM_EXPORT void v8_api_script_origin_delete(uint32_t ptr) {
  delete U32ToPtr<v8::ScriptOrigin>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_script_source_new(uint32_t source_str_local,
                                                 uint32_t origin_ptr) {
  if (origin_ptr != 0) {
    return PtrToU32(new v8::ScriptCompiler::Source(
        U32ToLocal<v8::String>(source_str_local),
        *U32ToPtr<v8::ScriptOrigin>(origin_ptr)));
  }
  return PtrToU32(
      new v8::ScriptCompiler::Source(U32ToLocal<v8::String>(source_str_local)));
}

V8_WASM_EXPORT void v8_api_script_source_delete(uint32_t ptr) {
  delete U32ToPtr<v8::ScriptCompiler::Source>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_function_template_new_cb(
    uint32_t isolate_ptr, uint32_t cb_id, uint32_t sig_local, int32_t length) {
  auto* isolate = U32ToPtr<v8::Isolate>(isolate_ptr);
  v8::Local<v8::Value> data = v8::Integer::NewFromUnsigned(isolate, cb_id);
  return LocalToU32(v8::FunctionTemplate::New(
      isolate, cb_id ? TrampolineFunctionCallback : nullptr, data,
      U32ToLocal<v8::Signature>(sig_local), length));
}

V8_WASM_EXPORT uint32_t v8_api_function_new_cb(uint32_t ctx_local,
                                               uint32_t isolate_ptr,
                                               uint32_t cb_id, int32_t length) {
  auto ctx = U32ToLocal<v8::Context>(ctx_local);
  auto* isolate = U32ToPtr<v8::Isolate>(isolate_ptr);
  v8::Local<v8::Value> data = v8::Integer::NewFromUnsigned(isolate, cb_id);
  return MaybeLocalToU32(
      v8::Function::New(ctx, TrampolineFunctionCallback, data, length));
}

V8_WASM_EXPORT void v8_api_object_template_set_native_data_property(
    uint32_t tpl_local, uint32_t isolate_ptr, uint32_t name_local,
    uint32_t getter_cb_id, uint32_t setter_cb_id, int32_t attr) {
  auto* isolate = U32ToPtr<v8::Isolate>(isolate_ptr);
  v8::Local<v8::Value> data =
      v8::Integer::NewFromUnsigned(isolate, getter_cb_id);
  U32ToLocal<v8::ObjectTemplate>(tpl_local)->SetNativeDataProperty(
      U32ToLocal<v8::Name>(name_local), TrampolineAccessorGetter,
      setter_cb_id ? TrampolineAccessorSetter : nullptr, data,
      static_cast<v8::PropertyAttribute>(attr));
}

V8_WASM_EXPORT int32_t v8_api_fci_length(uint32_t info_ptr) {
  return U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)->Length();
}

V8_WASM_EXPORT uint32_t v8_api_fci_get(uint32_t info_ptr, int32_t index) {
  return LocalToU32(
      (*U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr))[index]);
}

V8_WASM_EXPORT uint32_t v8_api_fci_this(uint32_t info_ptr) {
  return LocalToU32(
      U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)->This());
}

V8_WASM_EXPORT uint32_t v8_api_fci_new_target(uint32_t info_ptr) {
  return LocalToU32(
      U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)->NewTarget());
}

V8_WASM_EXPORT uint32_t v8_api_fci_is_construct_call(uint32_t info_ptr) {
  return U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
                 ->IsConstructCall()
             ? 1
             : 0;
}

V8_WASM_EXPORT uint32_t v8_api_fci_isolate(uint32_t info_ptr) {
  return PtrToU32(
      U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)->GetIsolate());
}

V8_WASM_EXPORT void v8_api_fci_return_set(uint32_t info_ptr, uint32_t val_local) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .Set(U32ToLocal<v8::Value>(val_local));
}

V8_WASM_EXPORT void v8_api_fci_return_set_bool(uint32_t info_ptr, uint32_t v) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .Set(v != 0);
}

V8_WASM_EXPORT void v8_api_fci_return_set_i32(uint32_t info_ptr, int32_t v) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .Set(v);
}

V8_WASM_EXPORT void v8_api_fci_return_set_f64(uint32_t info_ptr, double v) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .Set(v);
}

V8_WASM_EXPORT void v8_api_fci_return_set_undefined(uint32_t info_ptr) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .SetUndefined();
}

V8_WASM_EXPORT void v8_api_fci_return_set_null(uint32_t info_ptr) {
  U32ToPtr<const v8::FunctionCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .SetNull();
}

V8_WASM_EXPORT uint32_t v8_api_pci_this(uint32_t info_ptr) {
  return LocalToU32(
      U32ToPtr<const v8::PropertyCallbackInfo<v8::Value>>(info_ptr)->Holder());
}

V8_WASM_EXPORT uint32_t v8_api_pci_isolate(uint32_t info_ptr) {
  return PtrToU32(
      U32ToPtr<const v8::PropertyCallbackInfo<v8::Value>>(info_ptr)->GetIsolate());
}

V8_WASM_EXPORT void v8_api_pci_return_set(uint32_t info_ptr, uint32_t val_local) {
  U32ToPtr<const v8::PropertyCallbackInfo<v8::Value>>(info_ptr)
      ->GetReturnValue()
      .Set(U32ToLocal<v8::Value>(val_local));
}

V8_WASM_EXPORT void v8_api_isolate_set_promise_reject_cb(uint32_t isolate_ptr,
                                                         uint32_t cb_id) {
  g_promise_reject_cb_id = cb_id;
  U32ToPtr<v8::Isolate>(isolate_ptr)
      ->SetPromiseRejectCallback(cb_id ? TrampolinePromiseReject : nullptr);
}

V8_WASM_EXPORT void v8_api_isolate_request_interrupt(uint32_t isolate_ptr,
                                                     uint32_t cb_id) {
  U32ToPtr<v8::Isolate>(isolate_ptr)
      ->RequestInterrupt(TrampolineInterrupt,
                         reinterpret_cast<void*>(static_cast<uintptr_t>(cb_id)));
}

V8_WASM_EXPORT void v8_api_isolate_enqueue_microtask_cb(uint32_t isolate_ptr,
                                                        uint32_t cb_id) {
  U32ToPtr<v8::Isolate>(isolate_ptr)
      ->EnqueueMicrotask(TrampolineMicrotask,
                         reinterpret_cast<void*>(static_cast<uintptr_t>(cb_id)));
}

V8_WASM_EXPORT uint32_t v8_api_module_instantiate(uint32_t mod_local,
                                                  uint32_t ctx_local,
                                                  uint32_t resolve_cb_id) {
  g_resolve_module_cb_id = resolve_cb_id;
  return StoreMaybeBool(U32ToLocal<v8::Module>(mod_local)->InstantiateModule(
      U32ToLocal<v8::Context>(ctx_local), TrampolineResolveModule));
}

V8_WASM_EXPORT uint32_t v8_api_inspector_client_new(uint32_t isolate_ptr,
                                                    uint32_t client_cb_id) {
  return PtrToU32(new JsInspectorClient(U32ToPtr<v8::Isolate>(isolate_ptr),
                                        client_cb_id));
}

V8_WASM_EXPORT void v8_api_inspector_client_delete(uint32_t ptr) {
  delete U32ToPtr<JsInspectorClient>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_inspector_channel_new(uint32_t channel_cb_id) {
  return PtrToU32(new JsInspectorChannel(channel_cb_id));
}

V8_WASM_EXPORT void v8_api_inspector_channel_delete(uint32_t ptr) {
  delete U32ToPtr<JsInspectorChannel>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_inspector_create(uint32_t isolate_ptr,
                                                uint32_t client_ptr) {
  return UniqueToU32(v8_inspector::V8Inspector::create(
      U32ToPtr<v8::Isolate>(isolate_ptr),
      U32ToPtr<v8_inspector::V8InspectorClient>(client_ptr)));
}

V8_WASM_EXPORT void v8_api_inspector_delete(uint32_t ptr) {
  delete U32ToPtr<v8_inspector::V8Inspector>(ptr);
}

V8_WASM_EXPORT void v8_api_inspector_context_created(uint32_t inspector_ptr,
                                                     uint32_t ctx_local,
                                                     int32_t group_id,
                                                     uint32_t name_ptr,
                                                     uint32_t name_len) {
  v8_inspector::StringView name(U32ToPtr<const uint8_t>(name_ptr), name_len);
  v8_inspector::V8ContextInfo info(U32ToLocal<v8::Context>(ctx_local), group_id,
                                   name);
  U32ToPtr<v8_inspector::V8Inspector>(inspector_ptr)->contextCreated(info);
}

V8_WASM_EXPORT uint32_t v8_api_inspector_connect(uint32_t inspector_ptr,
                                                 int32_t group_id,
                                                 uint32_t channel_ptr,
                                                 int32_t trust_level) {
  v8_inspector::StringView empty_state;
  return UniqueToU32(U32ToPtr<v8_inspector::V8Inspector>(inspector_ptr)->connect(
      group_id, U32ToPtr<v8_inspector::V8Inspector::Channel>(channel_ptr),
      empty_state,
      static_cast<v8_inspector::V8Inspector::ClientTrustLevel>(trust_level)));
}

V8_WASM_EXPORT void v8_api_inspector_session_dispatch(uint32_t session_ptr,
                                                      uint32_t msg_ptr,
                                                      uint32_t msg_len) {
  v8_inspector::StringView msg(U32ToPtr<const uint8_t>(msg_ptr), msg_len);
  U32ToPtr<v8_inspector::V8InspectorSession>(session_ptr)
      ->dispatchProtocolMessage(msg);
}

V8_WASM_EXPORT void v8_api_inspector_session_delete(uint32_t ptr) {
  delete U32ToPtr<v8_inspector::V8InspectorSession>(ptr);
}

V8_WASM_EXPORT void v8_api_heap_snapshot_serialize(uint32_t snapshot_ptr,
                                                   uint32_t stream_cb_id) {
  JsOutputStream stream(stream_cb_id);
  U32ToPtr<const v8::HeapSnapshot>(snapshot_ptr)->Serialize(&stream);
}

V8_WASM_EXPORT uint32_t v8_api_heap_statistics_new() {
  return PtrToU32(new v8::HeapStatistics());
}

V8_WASM_EXPORT void v8_api_heap_statistics_delete(uint32_t ptr) {
  delete U32ToPtr<v8::HeapStatistics>(ptr);
}

V8_WASM_EXPORT uint32_t v8_api_undefined(uint32_t isolate_ptr) {
  return LocalToU32(v8::Undefined(U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT uint32_t v8_api_null(uint32_t isolate_ptr) {
  return LocalToU32(v8::Null(U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT uint32_t v8_api_true(uint32_t isolate_ptr) {
  return LocalToU32(v8::True(U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT uint32_t v8_api_false(uint32_t isolate_ptr) {
  return LocalToU32(v8::False(U32ToPtr<v8::Isolate>(isolate_ptr)));
}

V8_WASM_EXPORT uint32_t v8_api_context_new(uint32_t isolate_ptr,
                                           uint32_t global_template_local,
                                           uint32_t global_object_local) {
  return LocalToU32(v8::Context::New(
      U32ToPtr<v8::Isolate>(isolate_ptr), nullptr,
      U32ToMaybeLocal<v8::ObjectTemplate>(global_template_local),
      U32ToMaybeLocal<v8::Value>(global_object_local)));
}

}  // extern "C"
