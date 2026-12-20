// The sentence model's rerank of a composition (IComposer::refineJob), on one background thread so that no key
// waits for it. The newest job wins: it replaces a queued one, and one already running goes stale and stops at
// its next check (CancelToken). A finished job's result reaches the main thread through the front end's post,
// which calls deliver() there. Every member but the worker's own runs on the main thread.
#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#ifdef __APPLE__
#include <pthread/qos.h>
#endif

#include "engines/IComposer.h"
#include "model/SentenceModel.h"

namespace ProjectKey {

class RefineCoordinator {
 public:
  using Apply = std::function<bool()>;  // shows a job's result; true if the text changed

  RefineCoordinator() = default;
  RefineCoordinator(const RefineCoordinator&) = delete;
  RefineCoordinator& operator=(const RefineCoordinator&) = delete;
  ~RefineCoordinator() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
      active_.fetch_add(1, std::memory_order_acq_rel);
    }
    changed_.notify_all();
    if (worker_.joinable()) worker_.join();
  }

  // The front end's way to have deliver() called on the main thread soon, from any thread. Until it is set,
  // nothing runs in the background: Controller reranks synchronously, in refine().
  void setPost(std::function<void()> post) {
    std::lock_guard<std::mutex> lock(mutex_);
    post_ = std::move(post);
    if (post_ && !worker_.joinable()) worker_ = std::thread([this] { work(); });
  }
  bool background() const { return worker_.joinable(); }

  // Queues the job in place of any other, for ready to get its result in deliver(). Its generation, never 0.
  uint64_t submit(IComposer::RefineJob job, std::function<void(Apply)> ready) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint64_t generation = active_.fetch_add(1, std::memory_order_acq_rel) + 1;
    queued_ = std::move(job);
    queuedGeneration_ = generation;
    finished_ = nullptr;
    ready_ = std::move(ready);
    changed_.notify_all();
    return generation;
  }
  // Whether the job of `generation` is the newest, queued, running or finished but not yet delivered.
  bool current(uint64_t generation) const {
    return generation != 0 && active_.load(std::memory_order_acquire) == generation;
  }

  // Drops the job of `generation` if it is the newest, queued, running or finished: its ready is never called.
  // Each controller drops only its own: the coordinator is the Environment's, shared by every controller. A
  // stale job may outlive its controller: it reads only its lattice and the decoder it holds.
  void drop(uint64_t generation) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (current(generation)) invalidate();
  }
  // Until no job is queued or runs: a stale one stops within one batch of the model's two layers.
  void waitIdle() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return !running_ && !queued_; });
  }
  // Every controller's job, before what any job reads changes: the learned words, the lexicon.
  void cancel() {
    std::lock_guard<std::mutex> lock(mutex_);
    invalidate();
  }
  void cancelAndWait() {
    cancel();
    waitIdle();
  }

  // The result of the job of `generation`, waiting up to `limit` for it to finish; empty when it did not, or
  // went stale. The worker is then idle if the result is there; otherwise the job may still run.
  Apply join(uint64_t generation, std::chrono::steady_clock::duration limit) {
    using Clock = std::chrono::steady_clock;
    std::unique_lock<std::mutex> lock(mutex_);
    auto settled = [&] { return finished_ || !current(generation) || (!running_ && !queued_); };
    // In short waits: macOS wakes a timed wait up to half its length late, 40 ms for 30.
    const Clock::time_point deadline = Clock::now() + limit;
    for (Clock::time_point now = Clock::now(); !settled() && now < deadline; now = Clock::now()) {
      changed_.wait_for(lock, std::min<Clock::duration>(deadline - now, std::chrono::milliseconds(1)));
    }
    if (!finished_ || finishedGeneration_ != generation || !current(generation)) return nullptr;
    ready_ = nullptr;
    return std::exchange(finished_, nullptr);
  }

  // From post, on the main thread: hands the newest job's result to its ready.
  void deliver() {
    Apply apply;
    std::function<void(Apply)> ready;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (!finished_ || !ready_ || !current(finishedGeneration_)) return;
      apply = std::exchange(finished_, nullptr);
      ready = std::exchange(ready_, nullptr);
    }
    ready(std::move(apply));
  }

 private:
  void invalidate() {  // under mutex_
    active_.fetch_add(1, std::memory_order_acq_rel);
    queued_ = nullptr;
    finished_ = nullptr;
    ready_ = nullptr;
  }

  void work() {
#ifdef __APPLE__
    // A key may wait for it: work the user is waiting on, which macOS runs ahead of default and utility work.
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
      changed_.wait(lock, [&] { return stopping_ || queued_; });
      if (stopping_) return;
      IComposer::RefineJob job = std::exchange(queued_, nullptr);
      const CancelToken token{&active_, queuedGeneration_};
      running_ = true;
      lock.unlock();
      Apply apply;
      try {
        if (!token.isStale()) apply = job(token);
      } catch (const Cancelled&) {
      }
      job = nullptr;
      lock.lock();
      running_ = false;
      std::function<void()> post;
      if (apply && !token.isStale()) {
        finished_ = std::move(apply);
        finishedGeneration_ = token.generation;
        post = post_;
      }
      apply = nullptr;
      changed_.notify_all();
      if (post) {
        lock.unlock();
        post();
        lock.lock();
      }
    }
  }

  std::mutex mutex_;
  std::condition_variable changed_;
  std::atomic<uint64_t> active_{0};  // the newest job's generation
  std::function<void()> post_;
  IComposer::RefineJob queued_;
  uint64_t queuedGeneration_ = 0;
  bool running_ = false;
  Apply finished_;
  uint64_t finishedGeneration_ = 0;
  std::function<void(Apply)> ready_;
  bool stopping_ = false;
  std::thread worker_;
};

}  // namespace ProjectKey
