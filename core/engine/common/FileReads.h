// How a model reads its mapped file, and gives the pages back.
//
// Reads: a record is read by a read of the file, on Linux and Windows, where a record read through
// the mapping costs far more memory than the record. On Linux a page fault maps the whole block of the file cache
// the page is in (2 MB of it since Linux 6.18, 64 KB before); on Windows every page read
// through the mapping stays in the working set until release(), and one long composition reads many. The lookups of
// one key land all over a table of 100 MB. A read copies the record out and maps nothing. Elsewhere, and when the
// file cannot be opened or a read fails, the record is read in the mapping. On Apple platforms (macOS and iOS)
// records are read directly from the mapping: the pages it maps are clean, so they count in RSS but not in the
// memory footprint / Jetsam charge Apple enforces, while pread() costs a system call for every lookup.
//
// Each thread caches reads of up to 4 KiB to avoid repeated system calls without locking.
// The cache is shared across files on that thread.
#pragma once

#include "common/ScratchBuffer.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>

#ifdef _WIN32
#include <string>
// What platforms/windows/compat/sys/mman.h does for MADV_DONTNEED, and what reads need, declared here (as
// <windows.h> declares them) so that every file including this one is not given <windows.h> and its macros.
struct _OVERLAPPED;
struct _SECURITY_ATTRIBUTES;
extern "C" {
__declspec(dllimport) int __stdcall VirtualUnlock(void* address, size_t size);
__declspec(dllimport) int __stdcall MultiByteToWideChar(unsigned int codePage, unsigned long flags, const char* text, int length,
                                                        wchar_t* wide, int wideLength);
__declspec(dllimport) void* __stdcall CreateFileW(const wchar_t* path, unsigned long access, unsigned long share,
                                                  _SECURITY_ATTRIBUTES* security, unsigned long disposition,
                                                  unsigned long flags, void* templateFile);
__declspec(dllimport) int __stdcall ReadFile(void* file, void* buffer, unsigned long size, unsigned long* read,
                                             _OVERLAPPED* overlapped);
__declspec(dllimport) int __stdcall CloseHandle(void* handle);
}
#define PROJECTKEY_FILE_READS 1
#else
#include <sys/mman.h>
#endif

#if defined(__linux__) || defined(__APPLE__)
#include <fcntl.h>
#include <unistd.h>
#define PROJECTKEY_FILE_READS 1
#endif

namespace ProjectKey {

class FileReads {
 public:
  FileReads() = default;
  FileReads(const FileReads&) = delete;
  FileReads& operator=(const FileReads&) = delete;
  ~FileReads() { close(); }

  // `path` is the file mapped at `mapping`.
  void open(const char* path, const char* mapping) {
    close();
    mapping_ = mapping;
#if defined(_WIN32)
    // shortcut: the path is read as UTF-8 while McBopomofo's open() reads it in the ANSI code page; a path that
    // names another file (or none) that way gets no handle and reads the mapping.
    const int length = MultiByteToWideChar(65001 /* CP_UTF8 */, 8 /* MB_ERR_INVALID_CHARS */, path, -1, nullptr, 0);
    std::wstring wide(length > 0 ? length : 0, L'\0');
    if (length > 0 && MultiByteToWideChar(65001, 8, path, -1, wide.data(), length) == length) {
      handle_ = CreateFileW(wide.c_str(), 0x80000000 /* GENERIC_READ */, 1 | 4 /* FILE_SHARE_READ | FILE_SHARE_DELETE: an update renames a model in use */, nullptr, 3 /* OPEN_EXISTING */,
                            0x10000000 /* FILE_FLAG_RANDOM_ACCESS */, nullptr);
      if (handle_ == reinterpret_cast<void*>(-1)) handle_ = nullptr;  // INVALID_HANDLE_VALUE
    }
#elif defined(PROJECTKEY_FILE_READS)
    fd_ = ::open(path, O_RDONLY | O_CLOEXEC);
#else
    (void)path;
#endif
#ifdef PROJECTKEY_FILE_READS
    static std::atomic<uint64_t> opened{0};
    file_ = ++opened;  // cached reads of the file open before do not count as this one's
#endif
  }
  void close() {
#if defined(_WIN32)
    if (handle_) CloseHandle(handle_);
    handle_ = nullptr;
#elif defined(PROJECTKEY_FILE_READS)
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
#endif
    mapping_ = nullptr;
  }
  // Binary searches consume the bytes before any other read on the thread,
  // so they can use the cache directly. The next read or DropCache invalidates
  // this view, even if it is for another file.
  const char* view(const char* mapped, size_t size) const {
    return at(mapped, size, nullptr);
  }
  // The `size` bytes the mapping has at `mapped`: read into `buffer`, or else where they are mapped.
  const char* at(const char* mapped, size_t size, char* buffer) const {
#if defined(PROJECTKEY_FILE_READS) && !defined(__APPLE__)
#ifdef _WIN32
    if (!handle_) return mapped;
#else
    if (fd_ < 0) return mapped;
#endif
    const int64_t offset = mapped - mapping_;
    if (size > kBlockSize) return buffer && readExact(buffer, size, offset) ? buffer : mapped;
    ScratchBuffer<BlockSet>& sets = Sets();
    if (sets.empty()) sets.resize(kSets);
    const uint64_t hash = (static_cast<uint64_t>(offset) ^ static_cast<uint64_t>(size) << 40 ^ file_ << 52) * 0x9E3779B97F4A7C15ull;
    BlockSet& set = sets[hash >> (64 - kSetBits)];
    Block* const end = set.blocks + kWays;
    Block* block = std::find_if(set.blocks, end, [&](const Block& b) { return b.file == file_ && b.offset == offset && b.size == size; });
    const bool cached = block != end;
    if (!cached) block--;
    char* const bytes = set.bytes[block->slot];
    if (!cached) {
      block->file = 0;
      if (!readExact(bytes, size, offset)) return mapped;
      *block = {file_, offset, size, block->slot};
    }
    std::rotate(set.blocks, block, block + 1);
    if (!buffer) return bytes;
    std::copy_n(bytes, size, buffer);
    return buffer;
#else
    (void)size;
    (void)buffer;
#endif
    return mapped;
  }
  // Frees the calling thread's cache of reads, as a composition ends.
  static void DropCache() {
#ifdef PROJECTKEY_FILE_READS
    ScratchBuffer<BlockSet>().swap(Sets());
#endif
  }
  // On Apple platforms (macOS and iOS) composers keep the pages they read when a composition ends, and the front
  // end gives them back once typing pauses, the keyboard hides, or memory runs short (ReleaseModelPages): they are
  // clean, so they cost no memory footprint / Jetsam charge, while mapping them back cost every composition and walk.
#if defined(__APPLE__)
  static constexpr bool kComposersKeepPages = true;
#else
  static constexpr bool kComposersKeepPages = false;
#endif
  // Gives back the mapping's pages from `from` (a multiple of the page size) for `length` bytes, which must lie
  // in the file: the process no longer holds them, and they stay in the system's file cache, so reading them
  // again maps them back cheaply. The addresses stay valid.
  void release(size_t from, size_t length) const {
    if (!mapping_ || length == 0) return;
    char* start = const_cast<char*>(mapping_) + from;
#ifdef __APPLE__
    // There MADV_DONTNEED only marks the pages inactive, and the process keeps them resident (a model it read
    // whole at load stays in its RSS for good). Mapping the same file over the range again drops them: the
    // new mapping starts with no pages. On failure the old mapping stays.
    if (fd_ >= 0 && mmap(start, length, PROT_READ, MAP_SHARED | MAP_FIXED, fd_, static_cast<off_t>(from)) != MAP_FAILED) return;
#endif
#ifdef _WIN32
    VirtualUnlock(start, length);  // the pages leave the working set for the file cache
#else
    madvise(start, length, MADV_DONTNEED);
#endif
  }
  // Maps the same pages in with one call, before several threads read them: each would otherwise fault them in
  // page by page, contending for the page table. Advice only: on a kernel without it (before Linux 5.14) the
  // reads fault them in as before.
  void populate(size_t from, size_t length) const {
#ifdef MADV_POPULATE_READ
    if (mapping_ && length > 0) madvise(const_cast<char*>(mapping_) + from, length, MADV_POPULATE_READ);
#else
    (void)from;
    (void)length;
#endif
  }

 private:
#ifdef PROJECTKEY_FILE_READS
#if defined(__linux__) || defined(__APPLE__)
  static constexpr int kSetBits = 5;  // 512 KiB per thread, shared by all model files
#else
  static constexpr int kSetBits = 7;  // 2 MiB per thread on Windows
#endif
  // One composition returns to the same blocks over and over. With a single place for each, blocks that share it
  // evict each other, and a composition reads the file 1.7 times as often.
  static constexpr size_t kSets = size_t{1} << kSetBits, kWays = 4, kBlockSize = 4096;
  struct Block {
    uint64_t file = 0;
    int64_t offset = 0;
    size_t size = 0;
    size_t slot = 0;
  };
  struct BlockSet {
    BlockSet() {
      for (size_t i = 0; i < kWays; i++) blocks[i].slot = i;
    }
    Block blocks[kWays];  // the last one used first
    char bytes[kWays][kBlockSize];
  };
  static ScratchBuffer<BlockSet>& Sets() {
    thread_local ScratchBuffer<BlockSet> sets;
    return sets;
  }
  // Reads `size` bytes at `offset` into `buffer`: whether it got them all. Safe on several threads at once.
  bool readExact(char* buffer, size_t size, int64_t offset) const {
    if (offset < 0 || size > INT32_MAX) return false;
#ifdef _WIN32
    // OVERLAPPED's layout: a synchronous read at the offset it gives, which leaves no shared file position to race on.
    struct {
      uintptr_t internal = 0, internalHigh = 0;
      uint32_t offset, offsetHigh;
      void* event = nullptr;
    } at{0, 0, static_cast<uint32_t>(offset), static_cast<uint32_t>(offset >> 32)};
    unsigned long got = 0;
    return ReadFile(handle_, buffer, static_cast<unsigned long>(size), &got, reinterpret_cast<_OVERLAPPED*>(&at)) && got == size;
#else
    return pread(fd_, buffer, size, offset) == static_cast<ssize_t>(size);
#endif
  }
#ifdef _WIN32
  void* handle_ = nullptr;
#else
  int fd_ = -1;
#endif
  uint64_t file_ = 0;  // which open() this is
#endif
  const char* mapping_ = nullptr;
};

}  // namespace ProjectKey
