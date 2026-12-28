// The threads that share the sentence model's matrix products (SentenceModel.cpp).
#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif
#if defined(_MSC_VER)
#include <intrin.h>
#endif

namespace ProjectKey {

constexpr int kDefaultThreads = 4;
constexpr int kWideThreads = 8;
inline std::atomic<bool> gWideBatches{false};
constexpr int kBarrierSpinIters = 1024;
constexpr int kDoneSpinIters = 128;

inline std::atomic<void (*)()> gWorkerStart{nullptr};

inline void PauseCpu() {
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
  _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
#if defined(_MSC_VER)
  __yield();
#else
  asm volatile("yield");
#endif
#endif
}

// Detect physical cores so AVX2/FMA work runs one thread per core instead of oversubscribing SMT siblings.
inline int DetectPhysicalCores() {
#if defined(_WIN32)
  DWORD bytes = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
  if (bytes > 0) {
    std::vector<uint8_t> buffer(bytes);
    if (GetLogicalProcessorInformationEx(RelationProcessorCore,
                                         reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data()),
                                         &bytes)) {
      int cores = 0;
      for (DWORD offset = 0; offset < bytes;) {
        const auto* info = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
        if (info->Size == 0) break;
        if (info->Relationship == RelationProcessorCore) cores++;
        offset += info->Size;
      }
      if (cores > 0) return cores;
    }
  }
#elif defined(__APPLE__)
  int cores = 0;
  size_t size = sizeof(cores);
  if (sysctlbyname("hw.perflevel0.physicalcpu", &cores, &size, nullptr, 0) == 0 && cores > 0) return cores;
  size = sizeof(cores);
  if (sysctlbyname("hw.physicalcpu", &cores, &size, nullptr, 0) == 0 && cores > 0) return cores;
#endif
  int logical = static_cast<int>(std::thread::hardware_concurrency());
  return logical >= 8 ? logical / 2 : std::max(1, logical);
}

// The stages of a burst (SentenceModel::run), in order: each hands its chunks to whichever threads reach it, and
// returns once all of them are done. A thread that is late or descheduled holds up only a chunk it took, never a
// stage it has not reached, so a busy machine slows the burst as it slows Pool::run, instead of stalling it.
class BurstStages {
 public:
  explicit BurstStages(int stages) : stages_(new Stage[static_cast<size_t>(stages)]) {}

  template <class Chunk>
  void run(int stage, int chunks, Chunk&& chunk) {
    Stage& s = stages_[static_cast<size_t>(stage)];
    for (int c; (c = s.next.fetch_add(1, std::memory_order_relaxed)) < chunks;) {
      chunk(c);
      if (s.done.fetch_add(1, std::memory_order_release) + 1 == chunks) s.done.notify_all();
    }
    // A short spin for the usual near-even finish, then sleep: yielding in a loop costs a system call each time.
    for (int spin = 0;; spin++) {
      const int done = s.done.load(std::memory_order_acquire);
      if (done >= chunks) break;
      if (spin < kBarrierSpinIters) {
        PauseCpu();
      } else {
        s.done.wait(done, std::memory_order_acquire);
      }
    }
  }

 private:
  struct Stage {
    std::atomic<int> next{0}, done{0};
  };
  std::unique_ptr<Stage[]> stages_;
};

// Runs task(0..count-1) or a persistent multi-layer burst on the calling thread and physical-core workers.
class Pool {
 public:
  static Pool& Shared() {
    static Pool pool([] {
      const int cores = DetectPhysicalCores();
      if (gWideBatches.load() && cores >= kWideThreads) return kWideThreads - 1;
      return std::clamp(cores - 1, 0, kDefaultThreads - 1);
    }());
    return pool;
  }
  int maxThreads() const { return static_cast<int>(workers_.size()) + 1; }

  void run(int count, const std::function<void(int)>& task) {
    if (workers_.empty() || count <= 1) {
      for (int i = 0; i < count; i++) task(i);
      return;
    }
    // Serialize concurrent callers so two threads never clobber task_/count_/next_/done_.
    std::lock_guard<std::mutex> runLock(runMutex_);
    int firstIdx = 0;
    bool needWake = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      task_ = &task;
      burst_ = nullptr;
      count_ = count;
      next_.store(0, std::memory_order_relaxed);
      done_.store(0, std::memory_order_relaxed);
      generation_++;
      needWake = sleeping_ > 0;
      firstIdx = next_.fetch_add(1, std::memory_order_relaxed);
    }
    if (needWake) wake_.notify_all();
    if (firstIdx < count) work(&task, count, firstIdx);
    waitDone(count);
  }

  // Runs body on the calling thread and up to requestedThreads - 1 workers, woken once for a whole forward pass
  // (BurstStages shares out its work). Workers that have not joined when the caller is through are not waited for.
  void runBurst(int requestedThreads, const std::function<void()>& body) {
    const int threads = std::clamp(requestedThreads, 1, maxThreads());
    if (threads <= 1) {
      body();
      return;
    }
    std::lock_guard<std::mutex> runLock(runMutex_);
    bool needWake = false;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      task_ = nullptr;
      burst_ = &body;
      count_ = threads;
      next_.store(1, std::memory_order_relaxed);  // tid 0 is calling thread; workers take 1..threads-1
      done_.store(0, std::memory_order_relaxed);
      generation_++;
      needWake = sleeping_ > 0;
    }
    if (needWake) {
      if (threads == 2) {
        wake_.notify_one();
      } else {
        wake_.notify_all();
      }
    }
    body();
    // A worker taking an index from here on finds it past the burst and leaves body alone.
    const int joined = std::min(next_.exchange(threads, std::memory_order_acq_rel), threads) - 1;
    waitDone(joined);
  }

  ~Pool() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_all();
    for (std::thread& worker : workers_) worker.join();
  }

 private:
  void waitDone(int target) {
    for (int spin = 0; spin < kDoneSpinIters; spin++) {
      if (done_.load(std::memory_order_acquire) == target) return;
      PauseCpu();
    }
    if (done_.load(std::memory_order_acquire) != target) {
      std::unique_lock<std::mutex> lock(mutex_);
      waitingDone_.store(1, std::memory_order_seq_cst);
      finished_.wait(lock, [&] { return done_.load(std::memory_order_seq_cst) == target; });
      waitingDone_.store(0, std::memory_order_relaxed);
    }
  }
  // A burst's caller learns how many workers joined only at its end, so their target is -1: always tell a waiting caller.
  void signalDone(int target) {
    if (done_.fetch_add(1, std::memory_order_seq_cst) + 1 == target || target < 0) {
      if (waitingDone_.load(std::memory_order_seq_cst) > 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        finished_.notify_all();
      }
    }
  }
  explicit Pool(int threads) {
    for (int i = 0; i < threads; i++) {
      workers_.emplace_back([this] {
        if (auto start = gWorkerStart.load(std::memory_order_acquire)) start();
        unsigned seen = 0;
        for (;;) {
          const std::function<void(int)>* task = nullptr;
          const std::function<void()>* burst = nullptr;
          int count = 0;
          int firstIdx = 0;
          {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!stopping_ && generation_ == seen) {
              sleeping_++;
              wake_.wait(lock, [&] { return stopping_ || generation_ != seen; });
              sleeping_--;
            }
            if (stopping_) return;
            seen = generation_;
            task = task_;
            burst = burst_;
            count = count_;
            firstIdx = next_.fetch_add(1, std::memory_order_relaxed);
          }
          if (burst) {
            if (firstIdx < count) {
              (*burst)();
              signalDone(-1);
            }
          } else if (firstIdx < count) {
            work(task, count, firstIdx);
          }
        }
      });
    }
  }
  // Claims the next index lock-free BEFORE marking done_, so run() never resets state while active.
  void work(const std::function<void(int)>* task, int count, int i) {
    while (i < count) {
      (*task)(i);
      int nextIdx = next_.fetch_add(1, std::memory_order_relaxed);
      signalDone(count);
      i = nextIdx;
    }
  }
  std::vector<std::thread> workers_;
  std::mutex runMutex_;
  std::mutex mutex_;
  std::condition_variable wake_, finished_;
  const std::function<void(int)>* task_ = nullptr;
  const std::function<void()>* burst_ = nullptr;
  int count_ = 0;
  int sleeping_ = 0;
  std::atomic<int> next_{0}, done_{0}, waitingDone_{0};
  unsigned generation_ = 0;
  bool stopping_ = false;
};

}  // namespace ProjectKey
