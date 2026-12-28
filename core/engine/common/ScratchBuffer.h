#pragma once

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

#include <cstddef>
#include <memory>
#include <vector>

#if defined(__linux__) || (defined(__APPLE__) && TARGET_OS_OSX)
#include <sys/mman.h>
#elif defined(_WIN32)
// Declared here (matching <memoryapi.h>) so includers of ScratchBuffer.h / FileReads.h
// do not transitively pull in <windows.h> and its macros.
extern "C" {
__declspec(dllimport) void* __stdcall VirtualAlloc(void* address, size_t size, unsigned long allocationType,
                                                   unsigned long protect);
__declspec(dllimport) int __stdcall VirtualFree(void* address, size_t size, unsigned long freeType);
}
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
#elif defined(_WIN32)
template <typename T>
struct ScratchAllocator {
  using value_type = T;
  static constexpr size_t kVirtualThreshold = 65536;
  static constexpr unsigned long kMemCommitReserve = 0x00001000ul | 0x00002000ul;
  static constexpr unsigned long kPageReadWrite = 0x04ul;
  static constexpr unsigned long kMemRelease = 0x00008000ul;
  ScratchAllocator() = default;
  template <typename U>
  ScratchAllocator(const ScratchAllocator<U>&) noexcept {}
  T* allocate(size_t count) {
    if (count > size_t(-1) / sizeof(T)) throw std::bad_array_new_length();
    const size_t bytes = count * sizeof(T);
    if (bytes >= kVirtualThreshold) {
      void* p = VirtualAlloc(nullptr, bytes, kMemCommitReserve, kPageReadWrite);
      if (!p) throw std::bad_alloc();
      return static_cast<T*>(p);
    }
    return static_cast<T*>(::operator new(bytes));
  }
  void deallocate(T* p, size_t count) noexcept {
    if (!p) return;
    if (count * sizeof(T) >= kVirtualThreshold) VirtualFree(p, 0, kMemRelease);
    else ::operator delete(p);
  }
  bool operator==(const ScratchAllocator&) const = default;
};
template <typename T>
using ScratchBuffer = std::vector<T, ScratchAllocator<T>>;
#else
template <typename T>
using ScratchBuffer = std::vector<T>;
#endif

}  // namespace ProjectKey
