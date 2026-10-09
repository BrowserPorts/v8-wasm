// Copyright 2026 the V8 project authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <optional>
#include <vector>

#include "partition_alloc/address_space_randomization.h"
#include "partition_alloc/page_allocator.h"
#include "partition_alloc/random.h"
#include "src/base/platform/platform-posix-time.h"
#include "src/base/platform/platform.h"

namespace v8 {
namespace base {

namespace {

partition_alloc::PageAccessibilityConfiguration::Permissions GetPagePermissions(
    OS::MemoryPermission access) {
  switch (access) {
    case OS::MemoryPermission::kNoAccess:
      return partition_alloc::PageAccessibilityConfiguration::kInaccessible;
    case OS::MemoryPermission::kNoAccessWillJitLater:
      return partition_alloc::PageAccessibilityConfiguration::
          kInaccessibleWillJitLater;
    case OS::MemoryPermission::kRead:
      return partition_alloc::PageAccessibilityConfiguration::kRead;
    case OS::MemoryPermission::kReadWrite:
      return partition_alloc::PageAccessibilityConfiguration::kReadWrite;
    case OS::MemoryPermission::kReadWriteExecute:
      return partition_alloc::PageAccessibilityConfiguration::kReadWriteExecute;
    case OS::MemoryPermission::kReadExecute:
      return partition_alloc::PageAccessibilityConfiguration::kReadExecute;
  }
  UNREACHABLE();
}

partition_alloc::PageAccessibilityConfiguration GetPageConfig(
    OS::MemoryPermission access) {
  return partition_alloc::PageAccessibilityConfiguration(
      GetPagePermissions(access));
}

}  // namespace

TimezoneCache* OS::CreateTimezoneCache() {
  return new PosixDefaultTimezoneCache();
}

std::vector<OS::SharedLibraryAddress> OS::GetSharedLibraryAddresses() {
  return std::vector<SharedLibraryAddress>();
}

void OS::SignalCodeMovingGC() {}

void OS::AdjustSchedulingParams() {}

std::optional<OS::MemoryRange> OS::GetFirstFreeMemoryRangeWithin(
    OS::Address boundary_start, OS::Address boundary_end, size_t minimum_size,
    size_t alignment) {
  return std::nullopt;
}

void OS::SetRandomMmapSeed(int64_t seed) {
  if (seed) {
    partition_alloc::SetMmapSeedForTesting(static_cast<uint64_t>(seed));
  }
}

void* OS::GetRandomMmapAddr() {
  return reinterpret_cast<void*>(partition_alloc::GetRandomPageBase());
}

void* OS::Allocate(void* hint, size_t size, size_t alignment,
                   MemoryPermission access,
                   std::optional<SharedMemoryHandle> handle) {
  DCHECK(!handle.has_value());
  DCHECK_EQ(0, size % AllocatePageSize());
  DCHECK_EQ(0, alignment % AllocatePageSize());
  hint = AlignedAddress(hint, alignment);
  return partition_alloc::AllocPages(hint, size, alignment,
                                     GetPageConfig(access),
                                     partition_alloc::PageTag::kV8);
}

void OS::Free(void* address, size_t size) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % AllocatePageSize());
  DCHECK_EQ(0, size % AllocatePageSize());
  partition_alloc::FreePages(address, size);
}

void OS::Release(void* address, size_t size) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % CommitPageSize());
  DCHECK_EQ(0, size % CommitPageSize());
  partition_alloc::FreePages(address, size);
}

bool OS::SetPermissions(void* address, size_t size, MemoryPermission access) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % CommitPageSize());
  DCHECK_EQ(0, size % CommitPageSize());
  return partition_alloc::TrySetSystemPagesAccess(address, size,
                                                  GetPageConfig(access));
}

bool OS::RecommitPages(void* address, size_t size, MemoryPermission access) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % CommitPageSize());
  DCHECK_EQ(0, size % CommitPageSize());
  return partition_alloc::TryRecommitSystemPages(
      reinterpret_cast<uintptr_t>(address), size, GetPageConfig(access),
      partition_alloc::PageAccessibilityDisposition::kRequireUpdate);
}

bool OS::DiscardSystemPages(void* address, size_t size) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % CommitPageSize());
  DCHECK_EQ(0, size % CommitPageSize());
  partition_alloc::DiscardSystemPages(address, size);
  return true;
}

bool OS::DecommitPages(void* address, size_t size) {
  DCHECK_EQ(0, reinterpret_cast<uintptr_t>(address) % CommitPageSize());
  DCHECK_EQ(0, size % CommitPageSize());
  return partition_alloc::DecommitAndZeroSystemPages(
      address, size, partition_alloc::PageTag::kV8);
}

}  // namespace base
}  // namespace v8
