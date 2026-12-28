// Stress test for the thread pool in model/ThreadPool.h (class Pool), which runs the sentence
// model's matrix products. Usage: PoolStressTest [seconds, default 60] [spinning threads, default 0] [wide]
//
// Runs of random size back to back, with spinning threads taking cores from the pool's workers so
// that one is late. A worker late from one call must take an index of the next call only with that
// call's task, and every block must run exactly once: the test exits 1 when one ran twice or not
// at all, and 3 when run() does not return for 10 seconds. The build script runs it for a few seconds.
#undef NDEBUG
#include "model/SentenceModel.h"
#include "model/ThreadPool.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace {

using Clock = std::chrono::steady_clock;

constexpr int kMaxCount = 64;
// Static, so a worker that is late cannot touch freed memory; a late run of an index shows up as a count of 2.
std::atomic<int> ran[kMaxCount];

// About what a block of a matrix product costs, in a few sizes: from nothing to some microseconds.
void burn(int rounds) {
  volatile float x = 1.0f;
  for (int i = 0; i < rounds; i++) x = x * 1.0000001f + 0.5f;
}

}  // namespace

int main(int argc, char** argv) {
  int seconds = argc > 1 ? std::atoi(argv[1]) : 60;
  int spinners = argc > 2 ? std::atoi(argv[2]) : 0;
  const bool wide = argc > 3 && std::string(argv[3]) == "wide";
  ProjectKey::SentenceModel::SetWorkerStart(nullptr, wide);
  const int threads = ProjectKey::Pool::Shared().maxThreads();

  std::atomic<uint64_t> calls{0}, repeated{0}, missed{0};
  std::atomic<bool> finished{false};
  std::atomic<int> currentCount{0};

  // The pool's own threads sit idle between calls, as they do under the composer; the spinners
  // take cores from them, which is what makes a worker late.
  std::vector<std::thread> hogs;
  for (int i = 0; i < spinners; i++) {
    hogs.emplace_back([&] {
      volatile uint64_t n = 0;
      while (!finished) n = n + 1;
    });
  }

  std::thread watchdog([&] {
    uint64_t seen = ~0ull;
    Clock::time_point since = Clock::now();
    while (!finished) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      if (calls != seen) {
        seen = calls;
        since = Clock::now();
      } else if (Clock::now() - since > std::chrono::seconds(10)) {
        std::printf("HANG: no run() returned for 10 s after %llu calls (count %d); repeated tasks so far %llu, missed %llu\n",
                    static_cast<unsigned long long>(calls.load()), currentCount.load(),
                    static_cast<unsigned long long>(repeated.load()), static_cast<unsigned long long>(missed.load()));
        std::fflush(stdout);
        std::_Exit(3);
      }
    }
  });

  std::mt19937 random(12345);
  const int rounds[] = {0, 0, 20, 200, 2000};
  Clock::time_point start = Clock::now(), reported = start;
  int shown = 0;
  while (Clock::now() - start < std::chrono::seconds(seconds)) {
    int count = 2 + static_cast<int>(random() % (kMaxCount - 1));  // run() with one block runs inline
    int work = rounds[random() % 5];
    for (int i = 0; i < count; i++) ran[i] = 0;
    currentCount = count;
    // A new std::function each call, as MatMul passes its lambda.
    std::function<void(int)> task = [&](int block) {
      ran[block]++;
      burn(work);
    };
    if (random() % 2) {
      ProjectKey::Pool::Shared().run(count, task);
    } else {
      // A burst (SentenceModel::run): stages in order, each chunk of each once, a stage begun only once the last is done.
      const int stageCount = 1 + static_cast<int>(random() % 6);
      ProjectKey::BurstStages stages(stageCount);
      std::atomic<int> finished[8] = {};
      ProjectKey::Pool::Shared().runBurst(1 + static_cast<int>(random() % threads), [&] {
        for (int s = 0; s < stageCount; s++) {
          stages.run(s, count, [&](int chunk) {
            if (s > 0 && finished[s - 1].load() != count) missed++;  // started before the last stage was done
            burn(work);
            if (s == stageCount - 1) ran[chunk]++;
            finished[s]++;
          });
        }
      });
    }
    for (int i = 0; i < count; i++) {
      int n = ran[i];
      if (n == 1) continue;
      (n > 1 ? repeated : missed)++;
      if (shown++ < 5) std::printf("call %llu: block %d of %d ran %d times\n", static_cast<unsigned long long>(calls.load()), i, count, n);
    }
    calls++;
    if (Clock::now() - reported > std::chrono::seconds(5)) {
      reported = Clock::now();
      std::printf("%llu calls, %llu repeated, %llu missed\n", static_cast<unsigned long long>(calls.load()),
                  static_cast<unsigned long long>(repeated.load()), static_cast<unsigned long long>(missed.load()));
      std::fflush(stdout);
    }
  }
  finished = true;
  watchdog.join();
  for (std::thread& hog : hogs) hog.join();
  // Concurrent callers must also serialize cleanly without clobbering task_/count_/done_.
  if (!repeated && !missed) {
    constexpr int kCallers = 4, kRounds = 200;
    std::atomic<uint64_t> concurrentErrors{0};
    std::vector<std::thread> callers;
    for (int t = 0; t < kCallers; t++) {
      callers.emplace_back([&, t] {
        std::mt19937 localRand(9000 + t);
        for (int r = 0; r < kRounds; r++) {
          int count = 2 + static_cast<int>(localRand() % 30);
          std::vector<std::atomic<int>> localRan(count);
          for (auto& a : localRan) a.store(0, std::memory_order_relaxed);
          if (t % 2) {
            ProjectKey::BurstStages stages(1);
            ProjectKey::Pool::Shared().runBurst(threads, [&] {
              stages.run(0, count, [&](int chunk) { localRan[chunk].fetch_add(1, std::memory_order_relaxed); });
            });
          } else {
            ProjectKey::Pool::Shared().run(count, [&](int idx) {
              localRan[idx].fetch_add(1, std::memory_order_relaxed);
            });
          }
          for (int i = 0; i < count; i++) {
            if (localRan[i].load(std::memory_order_relaxed) != 1) concurrentErrors++;
          }
        }
      });
    }
    for (std::thread& c : callers) c.join();
    if (concurrentErrors) {
      std::printf("pool: %llu concurrent-caller errors\n", static_cast<unsigned long long>(concurrentErrors.load()));
      return 1;
    }
  }
  std::printf("pool: %llu calls in %d s with %d spinning threads: %llu blocks ran twice or more, %llu did not run\n",
              static_cast<unsigned long long>(calls.load()), seconds, spinners, static_cast<unsigned long long>(repeated.load()),
              static_cast<unsigned long long>(missed.load()));
  return repeated || missed ? 1 : 0;
}
