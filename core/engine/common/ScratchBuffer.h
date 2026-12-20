#pragma once

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <cstddef>
#include <memory>
#include <vector>

#if defined(__linux__) || (defined(__APPLE__) && TARGET_OS_OSX)
#include <sys/mman.h>
#endif

namespace ProjectKey {

// Multi-MiB buffers live only for one composition. The heap allocator can keep
// their pages after free; give these buffers their own mapping instead.
#if defined(__linux__) || (defined(__APPLE__) && TARGET_OS_OSX)
template <typename T>
struct ScratchAllocator {
  using value_type = T;
  ScratchAllocator() = default;
  template <typename U>
  ScratchAllocator(const ScratchAllocator<U>&) noexcept {}
  T* allocate(size_t count) {
    if (count > size_t(-1) / sizeof(T)) throw std::bad_array_new_length();
    void* p = mmap(nullptr, count * sizeof(T), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) throw std::bad_alloc();
    return static_cast<T*>(p);
  }
  void deallocate(T* p, size_t count) noexcept { munmap(p, count * sizeof(T)); }
  bool operator==(const ScratchAllocator&) const = default;
};
template <typename T>
using ScratchBuffer = std::vector<T, ScratchAllocator<T>>;
#else
template <typename T>
using ScratchBuffer = std::vector<T>;
#endif

}  // namespace ProjectKey
