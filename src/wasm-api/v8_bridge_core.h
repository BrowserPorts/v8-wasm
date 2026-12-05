#ifndef V8_WASM_API_V8_BRIDGE_CORE_H_
#define V8_WASM_API_V8_BRIDGE_CORE_H_

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>

#include "include/libplatform/libplatform.h"
#include "include/v8-debug.h"
#include "include/v8-inspector.h"
#include "include/v8-metrics.h"
#include "include/v8-profiler.h"
#include "include/v8-snapshot.h"
#include "include/v8-value-serializer.h"
#include "include/v8.h"

#if defined(__EMSCRIPTEN__)
#include <emscripten/emscripten.h>
#define V8_WASM_EXPORT EMSCRIPTEN_KEEPALIVE
#else
#define V8_WASM_EXPORT __attribute__((visibility("default")))
#endif

namespace v8_wasm_api {

static_assert(sizeof(v8::Local<v8::Data>) == sizeof(uint32_t),
              "wasm32 indirect Local<T> must be 4 bytes");
static_assert(std::is_trivially_copyable_v<v8::Local<v8::Data>>,
              "v8::Local<T> must be trivially copyable");

template <typename T>
inline uint32_t LocalToU32(v8::Local<T> local) {
  uint32_t bits = 0;
  std::memcpy(&bits, &local, sizeof(bits));
  return bits;
}

template <typename T>
inline uint32_t MaybeLocalToU32(v8::MaybeLocal<T> maybe) {
  v8::Local<T> local;
  if (!maybe.ToLocal(&local)) return 0;
  return LocalToU32(local);
}

template <typename T>
inline v8::Local<T> U32ToLocal(uint32_t bits) {
  v8::Local<T> local;
  std::memcpy(&local, &bits, sizeof(bits));
  return local;
}

template <typename T>
inline v8::MaybeLocal<T> U32ToMaybeLocal(uint32_t bits) {
  if (bits == 0) return v8::MaybeLocal<T>();
  return v8::MaybeLocal<T>(U32ToLocal<T>(bits));
}

struct MaybeScratch {
  int64_t i64 = 0;
  double f64 = 0.0;
};

MaybeScratch& ThreadMaybeScratch();

template <typename T>
inline uint32_t StoreMaybeInt(v8::Maybe<T> m) {
  T val{};
  if (!m.To(&val)) return 0;
  ThreadMaybeScratch().i64 = static_cast<int64_t>(val);
  return 1;
}

inline uint32_t StoreMaybeDouble(v8::Maybe<double> m) {
  double val = 0.0;
  if (!m.To(&val)) return 0;
  ThreadMaybeScratch().f64 = val;
  return 1;
}

inline uint32_t StoreMaybeBool(v8::Maybe<bool> m) {
  bool val = false;
  if (!m.To(&val)) return 0;
  ThreadMaybeScratch().i64 = val ? 1 : 0;
  return 1;
}

inline uint32_t StoreMaybeVoid(v8::Maybe<void> m) {
  return m.IsJust() ? 1 : 0;
}

template <typename T>
inline uint32_t PtrToU32(T* ptr) {
  return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr));
}

template <typename T>
inline uint32_t ConstPtrToU32(const T* ptr) {
  return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr));
}

template <typename T>
inline T* U32ToPtr(uint32_t addr) {
  return reinterpret_cast<T*>(static_cast<uintptr_t>(addr));
}

template <typename T>
inline uint32_t UniqueToU32(std::unique_ptr<T> ptr) {
  return PtrToU32(ptr.release());
}

template <typename T>
inline uint32_t SharedToU32(std::shared_ptr<T> ptr) {
  if (!ptr) return 0;
  return PtrToU32(new std::shared_ptr<T>(std::move(ptr)));
}

template <typename T>
inline std::shared_ptr<T> U32ToShared(uint32_t addr) {
  if (addr == 0) return {};
  return *U32ToPtr<std::shared_ptr<T>>(addr);
}

}  // namespace v8_wasm_api

#endif  // V8_WASM_API_V8_BRIDGE_CORE_H_
