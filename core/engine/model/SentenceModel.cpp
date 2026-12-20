#include "model/SentenceModel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <numeric>
#include <thread>


#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#if defined(__linux__) || defined(__APPLE__)
#include <unistd.h>  // sysconf
#endif
#if defined(__APPLE__)
#include <sys/sysctl.h>
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && !defined(PK_NO_ACCELERATE)
#define ACCELERATE_NEW_LAPACK
#include <Accelerate/Accelerate.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
#define PK_USE_APPLE_ACCELERATE 1
#else
#define PK_USE_APPLE_ACCELERATE 0
#endif

// On desktop macOS keep clean, reclaimable model pages and the widening
// tile across keystrokes. Composer reset frees the tile, and the input
// method gives the pages back once typing pauses (ReleaseModelPages). Keep
// the smaller working set on memory-constrained Apple keyboards.
#if PK_USE_APPLE_ACCELERATE && TARGET_OS_OSX && defined(__aarch64__)
#define PK_KEEP_COMPOSITION_PAGES 1
#else
#define PK_KEEP_COMPOSITION_PAGES 0
#endif

#if (defined(__aarch64__) || defined(_M_ARM64)) && !PK_USE_APPLE_ACCELERATE
#define PK_ARM_NEON 1
#if defined(_MSC_VER)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#else
#define PK_ARM_NEON 0
#endif

#if (defined(__x86_64__) || defined(_M_X64)) && !PK_USE_APPLE_ACCELERATE
#define PK_X86_SIMD 1
#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#endif
#if defined(__GNUC__) || defined(__clang__)
#define PK_TARGET_AVX2_FMA __attribute__((target("avx2,fma")))
#define PK_TARGET_F16C __attribute__((target("avx2,fma,f16c")))
#else
#define PK_TARGET_AVX2_FMA
#define PK_TARGET_F16C
#endif
#else
#define PK_X86_SIMD 0
#endif

namespace ProjectKey {

namespace {

constexpr char kMagicV1[8] = {'P', 'K', 'S', 'M', '0', '0', '0', '1'};
constexpr char kMagicV2[8] = {'P', 'K', 'S', 'M', '0', '0', '0', '2'};
constexpr uint32_t kStart = 2, kEnd = 3;  // [CLS] and [SEP], as tools/lm-trainer/prepare.py wraps sentences
constexpr int kMaxVocab = 1 << 20;
constexpr int kMaxLayers = 64;
constexpr int kMaxEmbd = 4096;
constexpr int kMaxContext = 4096;
// Amortize per-layer page population and barriers across more prefixes
// on Linux x86 without increasing the cache eviction threshold.
constexpr size_t kCacheSlack = 32;
#if defined(__linux__) && defined(__x86_64__)
constexpr size_t kRunRows = 64;
#else
constexpr size_t kRunRows = 32;
#endif
#if PK_USE_APPLE_ACCELERATE
constexpr size_t kAccelerateTileFloats = 131072;  // 512 KiB widening tile for cblas_sgemm (was 4 MiB)
constexpr int kLogitChunk = 2048;                 // online log-sum-exp chunk for Accelerate path
#else
constexpr int kVocabTile = 72;                    // L1-resident tile (multiple of 3, 4, 8) for fused vocab matmul + logSumExp
constexpr int kMatMulKTile = 256;                 // K-tile keeping 16-col FP16/INT8 weight strip inside 32 KiB L1D
#endif
constexpr int kMaxPoolWorkers = 3;                // up to 4 total threads (1 per physical core on 4C/8T)
constexpr int kBarrierSpinIters = 1024;
constexpr int kDoneSpinIters = 128;
constexpr float kLayerNormEps = 1e-5f;
constexpr float kGeluSqrt2OverPi = 0.7978845608f;
constexpr float kGeluCoeff = 0.044715f;

float HalfToFloat(uint16_t h) {
  uint32_t sign = (h & 0x8000u) << 16, exponent = (h >> 10) & 0x1f, mantissa = h & 0x3ff, bits;
  if (exponent == 0) {
    if (mantissa == 0) {
      bits = sign;
    } else {  // subnormal: normalize it
      exponent = 127 - 15 + 1;
      while (!(mantissa & 0x400)) {
        mantissa <<= 1;
        exponent--;
      }
      bits = sign | exponent << 23 | (mantissa & 0x3ff) << 13;
    }
  } else if (exponent == 31) {
    bits = sign | 0x7f800000u | mantissa << 13;
  } else {
    bits = sign | (exponent + 127 - 15) << 23 | mantissa << 13;
  }
  float f;
  std::memcpy(&f, &bits, sizeof f);
  return f;
}

// The nearest half, ties to even as F16C and NEON round (Fabian Giesen's float_to_half_fast3_rtne).
uint16_t FloatToHalf(float f) {
  uint32_t bits;
  std::memcpy(&bits, &f, sizeof bits);
  const uint32_t sign = bits & 0x80000000u;
  bits ^= sign;
  uint16_t half;
  if (bits >= 0x47800000u) {  // 65536 and up: infinity, or NaN
    half = bits > 0x7f800000u ? 0x7e00 : 0x7c00;
  } else if (bits < 0x38800000u) {  // under 2^-14: adding 0.5 rounds it to a subnormal half
    float sum;
    std::memcpy(&sum, &bits, sizeof sum);
    sum += 0.5f;
    std::memcpy(&bits, &sum, sizeof bits);
    half = static_cast<uint16_t>(bits - 0x3f000000u);
  } else {
    const uint32_t odd = (bits >> 13) & 1;
    bits += 0xc8000fffu + odd;  // rebias the exponent from 127 to 15 and round
    half = static_cast<uint16_t>(bits >> 13);
  }
  return static_cast<uint16_t>(half | sign >> 16);
}

// HalfToFloat of every half, so the matrix products can widen the weights as they read them.
const float* Halves() {
  static const std::vector<float> table = [] {
    std::vector<float> values(1 << 16);
    for (size_t h = 0; h < values.size(); h++) values[h] = HalfToFloat(static_cast<uint16_t>(h));
    return values;
  }();
  return table.data();
}

std::atomic<void (*)()> gWorkerStart{nullptr};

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
int DetectPhysicalCores() {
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
    static Pool pool(std::clamp(DetectPhysicalCores() - 1, 0, kMaxPoolWorkers));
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

#if defined(_MSC_VER)
#define PK_RESTRICT __restrict
#else
#define PK_RESTRICT __restrict__
#endif

#if PK_X86_SIMD
struct CpuFeatures {
  bool avx2Fma = false;
  bool f16c = false;
};

const CpuFeatures& X86Features() {
  static const CpuFeatures features = [] {
    CpuFeatures f;
#if defined(_MSC_VER)
    int info0[4]{};
    __cpuid(info0, 0);
    if (info0[0] >= 7) {
      int info1[4]{}, info7[4]{};
      __cpuid(info1, 1);
      __cpuidex(info7, 7, 0);
      bool osxsave = (info1[2] & (1 << 27)) != 0 && (_xgetbv(0) & 0x6) == 0x6;
      bool fma = (info1[2] & (1 << 12)) != 0;
      bool f16c = (info1[2] & (1 << 29)) != 0;
      bool avx2 = (info7[1] & (1 << 5)) != 0;
      f.avx2Fma = osxsave && avx2 && fma;
      f.f16c = osxsave && f16c;
    }
#elif defined(__GNUC__) || defined(__clang__)
    f.avx2Fma = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma");
    f.f16c = __builtin_cpu_supports("avx2") && __builtin_cpu_supports("f16c");
#endif
    return f;
  }();
  return features;
}

PK_TARGET_AVX2_FMA inline float HorizontalSum256(__m256 v) {
  __m128 hi = _mm256_extractf128_ps(v, 1);
  __m128 lo = _mm256_castps256_ps128(v);
  __m128 sum4 = _mm_add_ps(lo, hi);
  __m128 sum2 = _mm_add_ps(sum4, _mm_movehdup_ps(sum4));
  __m128 sum1 = _mm_add_ss(sum2, _mm_movehl_ps(sum2, sum2));
  return _mm_cvtss_f32(sum1);
}

PK_TARGET_AVX2_FMA void AddScaledAvx2(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
  __m256 va = _mm256_set1_ps(a);
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256 y0 = _mm256_loadu_ps(y + i);
    __m256 y1 = _mm256_loadu_ps(y + i + 8);
    __m256 r0 = _mm256_loadu_ps(row + i);
    __m256 r1 = _mm256_loadu_ps(row + i + 8);
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, r0, y0));
    _mm256_storeu_ps(y + i + 8, _mm256_fmadd_ps(va, r1, y1));
  }
  for (; i + 8 <= n; i += 8) {
    __m256 vy = _mm256_loadu_ps(y + i);
    __m256 vr = _mm256_loadu_ps(row + i);
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, vr, vy));
  }
  for (; i < n; i++) y[i] += a * row[i];
}

PK_TARGET_AVX2_FMA float DotProductAvx2(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
  __m256 acc0 = _mm256_setzero_ps();
  __m256 acc1 = _mm256_setzero_ps();
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), acc0);
    acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i + 8), _mm256_loadu_ps(b + i + 8), acc1);
  }
  for (; i + 8 <= n; i += 8) {
    acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(a + i), _mm256_loadu_ps(b + i), acc0);
  }
  float dot = HorizontalSum256(_mm256_add_ps(acc0, acc1));
  for (; i < n; i++) dot += a[i] * b[i];
  return dot;
}

PK_TARGET_F16C void WidenFp16RowF16c(const uint16_t* PK_RESTRICT src, float* PK_RESTRICT dst, int count,
                                     const float* PK_RESTRICT halves) {
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    __m128i h = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
    _mm256_storeu_ps(dst + i, _mm256_cvtph_ps(h));
  }
  for (; i < count; i++) dst[i] = halves[src[i]];
}

PK_TARGET_F16C void NarrowFp16RowF16c(const float* PK_RESTRICT src, uint16_t* PK_RESTRICT dst, int count) {
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    _mm_storeu_si128(reinterpret_cast<__m128i*>(dst + i), _mm256_cvtps_ph(_mm256_loadu_ps(src + i), _MM_FROUND_TO_NEAREST_INT));
  }
  for (; i < count; i++) dst[i] = FloatToHalf(src[i]);
}

PK_TARGET_AVX2_FMA void DequantizeInt8RowAvx2(const int8_t* PK_RESTRICT src, float scale, float* PK_RESTRICT dst,
                                              int count) {
  __m256 vscale = _mm256_set1_ps(scale);
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + i));
    __m256i q32 = _mm256_cvtepi8_epi32(q8);
    _mm256_storeu_ps(dst + i, _mm256_mul_ps(_mm256_cvtepi32_ps(q32), vscale));
  }
  for (; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
}

PK_TARGET_F16C void AddScaledFp16Avx2(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n,
                                      const float* PK_RESTRICT halves) {
  __m256 va = _mm256_set1_ps(a);
  int i = 0;
  for (; i + 16 <= n; i += 16) {
    __m256 y0 = _mm256_loadu_ps(y + i);
    __m256 y1 = _mm256_loadu_ps(y + i + 8);
    __m256 r0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i)));
    __m256 r1 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i + 8)));
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, r0, y0));
    _mm256_storeu_ps(y + i + 8, _mm256_fmadd_ps(va, r1, y1));
  }
  for (; i + 8 <= n; i += 8) {
    __m256 vy = _mm256_loadu_ps(y + i);
    __m256 vr = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(row + i)));
    _mm256_storeu_ps(y + i, _mm256_fmadd_ps(va, vr, vy));
  }
  for (; i < n; i++) y[i] += a * halves[row[i]];
}

PK_TARGET_AVX2_FMA void LayerNormRowAvx2(const float* PK_RESTRICT xr, int n, const float* PK_RESTRICT w,
                                         const float* PK_RESTRICT b, float* PK_RESTRICT yr) {
  __m256 sumV = _mm256_setzero_ps();
  int i = 0;
  for (; i + 8 <= n; i += 8) sumV = _mm256_add_ps(sumV, _mm256_loadu_ps(xr + i));
  float mean = HorizontalSum256(sumV);
  for (; i < n; i++) mean += xr[i];
  mean /= static_cast<float>(n);

  __m256 vmean = _mm256_set1_ps(mean);
  __m256 varV = _mm256_setzero_ps();
  i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 d = _mm256_sub_ps(_mm256_loadu_ps(xr + i), vmean);
    varV = _mm256_fmadd_ps(d, d, varV);
  }
  float var = HorizontalSum256(varV);
  for (; i < n; i++) {
    float d = xr[i] - mean;
    var += d * d;
  }
  float scale = 1.0f / std::sqrt(var / static_cast<float>(n) + kLayerNormEps);
  __m256 vscale = _mm256_set1_ps(scale);
  i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 d = _mm256_mul_ps(_mm256_sub_ps(_mm256_loadu_ps(xr + i), vmean), vscale);
    _mm256_storeu_ps(yr + i, _mm256_fmadd_ps(d, _mm256_loadu_ps(w + i), _mm256_loadu_ps(b + i)));
  }
  for (; i < n; i++) yr[i] = (xr[i] - mean) * scale * w[i] + b[i];
}

// Fast 8-wide exp(x) for x <= 0 (relative error < 1e-7 over [-87, 0]).
PK_TARGET_AVX2_FMA inline __m256 FastExpNegAvx2(__m256 x) {
  const __m256 vMin = _mm256_set1_ps(-87.3365f);
  const __m256 vLog2E = _mm256_set1_ps(1.4426950408889634f);
  const __m256 vLn2Hi = _mm256_set1_ps(0.693359375f);
  const __m256 vLn2Lo = _mm256_set1_ps(-2.12194440e-4f);
  const __m256 c1 = _mm256_set1_ps(1.0f);
  const __m256 c2 = _mm256_set1_ps(0.5f);
  const __m256 c3 = _mm256_set1_ps(0.16666667f);
  const __m256 c4 = _mm256_set1_ps(0.041666668f);
  const __m256 c5 = _mm256_set1_ps(0.008333334f);
  const __m256 c6 = _mm256_set1_ps(0.0013888889f);
  __m256 mask = _mm256_cmp_ps(x, vMin, _CMP_GE_OQ);
  __m256 xc = _mm256_max_ps(x, vMin);
  __m256 kf = _mm256_round_ps(_mm256_mul_ps(xc, vLog2E), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
  __m256 r = _mm256_fnmadd_ps(kf, vLn2Hi, xc);
  r = _mm256_fnmadd_ps(kf, vLn2Lo, r);
  __m256 p = _mm256_fmadd_ps(c6, r, c5);
  p = _mm256_fmadd_ps(p, r, c4);
  p = _mm256_fmadd_ps(p, r, c3);
  p = _mm256_fmadd_ps(p, r, c2);
  p = _mm256_fmadd_ps(p, r, c1);
  p = _mm256_fmadd_ps(p, r, c1);
  __m256i ki = _mm256_add_epi32(_mm256_cvtps_epi32(kf), _mm256_set1_epi32(127));
  __m256 pow2 = _mm256_castsi256_ps(_mm256_slli_epi32(ki, 23));
  return _mm256_and_ps(mask, _mm256_mul_ps(p, pow2));
}

PK_TARGET_AVX2_FMA double SumExpNegAvx2(const float* PK_RESTRICT logits, float most, int count) {
  __m256 vmost = _mm256_set1_ps(most);
  __m256 acc = _mm256_setzero_ps();
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    acc = _mm256_add_ps(acc, FastExpNegAvx2(_mm256_sub_ps(_mm256_loadu_ps(logits + i), vmost)));
  }
  double sum = static_cast<double>(HorizontalSum256(acc));
  for (; i < count; i++) sum += std::exp(static_cast<double>(logits[i] - most));
  return sum;
}

template <int R>
PK_TARGET_F16C void MatMulStrip16Fp16Avx2(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                                          const float* PK_RESTRICT bias, float* PK_RESTRICT y, int col, int r0,
                                          int k0, int kEnd) {
  __m256 c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = _mm256_loadu_ps(bias + col);
      c1[rr] = _mm256_loadu_ps(bias + col + 8);
    } else {
      c0[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    const uint16_t* wk = w + static_cast<size_t>(k) * out + col;
    __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk)));
    __m256 w1 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 8)));
    for (int rr = 0; rr < R; rr++) {
      __m256 xv = _mm256_set1_ps(xr[rr][k]);
      c0[rr] = _mm256_fmadd_ps(xv, w0, c0[rr]);
      c1[rr] = _mm256_fmadd_ps(xv, w1, c1[rr]);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8, c1[rr]);
  }
}

PK_TARGET_F16C void MatMulBlockFp16Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                        const uint16_t* PK_RESTRICT w, const float* PK_RESTRICT bias,
                                        float* PK_RESTRICT y, int from, int to, const float* PK_RESTRICT halves) {
  int col = from;
  if (rows == 1) {
    for (; col + 32 <= to; col += 32) {
      __m256 c0 = _mm256_loadu_ps(bias + col);
      __m256 c1 = _mm256_loadu_ps(bias + col + 8);
      __m256 c2 = _mm256_loadu_ps(bias + col + 16);
      __m256 c3 = _mm256_loadu_ps(bias + col + 24);
      for (int k = 0; k < in; k++) {
        const uint16_t* wk = w + static_cast<size_t>(k) * out + col;
        __m256 xv = _mm256_set1_ps(x[k]);
        c0 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk))), c0);
        c1 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 8))), c1);
        c2 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 16))), c2);
        c3 = _mm256_fmadd_ps(xv, _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wk + 24))), c3);
      }
      _mm256_storeu_ps(y + col, c0);
      _mm256_storeu_ps(y + col + 8, c1);
      _mm256_storeu_ps(y + col + 16, c2);
      _mm256_storeu_ps(y + col + 24, c3);
    }
  }
  for (; col + 16 <= to; col += 16) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip16Fp16Avx2<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip16Fp16Avx2<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip16Fp16Avx2<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip16Fp16Avx2<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip16Fp16Avx2<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col + 8 <= to; col += 8) {
    __m256 b0 = _mm256_loadu_ps(bias + col);
    int r = 0;
    for (; r + 4 <= rows; r += 4) {
      __m256 c0 = b0, c1 = b0, c2 = b0, c3 = b0;
      const float* xr0 = x + static_cast<size_t>(r) * in;
      const float* xr1 = xr0 + in;
      const float* xr2 = xr1 + in;
      const float* xr3 = xr2 + in;
      for (int k = 0; k < in; k++) {
        __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col)));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr0[k]), w0, c0);
        c1 = _mm256_fmadd_ps(_mm256_set1_ps(xr1[k]), w0, c1);
        c2 = _mm256_fmadd_ps(_mm256_set1_ps(xr2[k]), w0, c2);
        c3 = _mm256_fmadd_ps(_mm256_set1_ps(xr3[k]), w0, c3);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 1) * out + col, c1);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 2) * out + col, c2);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 3) * out + col, c3);
    }
    for (; r < rows; r++) {
      __m256 c0 = b0;
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) {
        __m256 w0 = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col)));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr[k]), w0, c0);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * halves[w[static_cast<size_t>(k) * out + col]];
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

#if defined(__GNUC__) || defined(__clang__)
// Keep two vectors per prefix in the 32 ZMM registers. Share each widened weight
// across up to twelve prefixes, without quantizing activations or regrouping sums.
template <int R>
__attribute__((target("avx512f"))) void Project32(const float* x, int in, int out, const int8_t* w,
                                                 const float* bias, float* y) {
  __m512 lo[R], hi[R];
  for (int r = 0; r < R; ++r) {
    lo[r] = _mm512_loadu_ps(bias);
    hi[r] = _mm512_loadu_ps(bias + 16);
  }
  for (int k = 0; k < in; ++k) {
    const auto* q = reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out);
    const __m512 a = _mm512_cvtepi32_ps(_mm512_cvtepi8_epi32(_mm_loadu_si128(q)));
    const __m512 b = _mm512_cvtepi32_ps(_mm512_cvtepi8_epi32(_mm_loadu_si128(q + 1)));
    for (int r = 0; r < R; ++r) {
      const __m512 v = _mm512_set1_ps(x[r * in + k]);
      lo[r] = _mm512_fmadd_ps(v, a, lo[r]);
      hi[r] = _mm512_fmadd_ps(v, b, hi[r]);
    }
  }
  for (int r = 0; r < R; ++r) {
    _mm512_storeu_ps(y + r * out, lo[r]);
    _mm512_storeu_ps(y + r * out + 16, hi[r]);
  }
}
#endif

template <int R>
PK_TARGET_AVX2_FMA void MatMulStrip16Int8Avx2(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                                              const float* PK_RESTRICT bias,
                                              float* PK_RESTRICT y, int col, int r0, int k0, int kEnd) {
  __m256 c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = _mm256_loadu_ps(bias + col);
      c1[rr] = _mm256_loadu_ps(bias + col + 8);
    } else {
      c0[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = _mm256_loadu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    __m128i q = _mm_loadu_si128(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
    __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q));
    __m256 w1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(q, 8)));
    for (int rr = 0; rr < R; rr++) {
      __m256 xv = _mm256_set1_ps(xr[rr][k]);
      c0[rr] = _mm256_fmadd_ps(xv, w0, c0[rr]);
      c1[rr] = _mm256_fmadd_ps(xv, w1, c1[rr]);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    _mm256_storeu_ps(y + static_cast<size_t>(r0 + rr) * out + col + 8, c1[rr]);
  }
}

PK_TARGET_AVX2_FMA void MatMulBlockInt8Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                            const int8_t* PK_RESTRICT w,
                                            const float* PK_RESTRICT bias, float* PK_RESTRICT y, int from, int to) {
  int col = from;
  for (; col + 16 <= to; col += 16) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip16Int8Avx2<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip16Int8Avx2<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip16Int8Avx2<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip16Int8Avx2<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip16Int8Avx2<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col + 8 <= to; col += 8) {
    __m256 b0 = _mm256_loadu_ps(bias + col);
    int r = 0;
    for (; r + 4 <= rows; r += 4) {
      __m256 c0 = b0, c1 = b0, c2 = b0, c3 = b0;
      const float* xr0 = x + static_cast<size_t>(r) * in;
      const float* xr1 = xr0 + in;
      const float* xr2 = xr1 + in;
      const float* xr3 = xr2 + in;
      for (int k = 0; k < in; k++) {
        __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
        __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q8));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr0[k]), w0, c0);
        c1 = _mm256_fmadd_ps(_mm256_set1_ps(xr1[k]), w0, c1);
        c2 = _mm256_fmadd_ps(_mm256_set1_ps(xr2[k]), w0, c2);
        c3 = _mm256_fmadd_ps(_mm256_set1_ps(xr3[k]), w0, c3);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 1) * out + col, c1);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 2) * out + col, c2);
      _mm256_storeu_ps(y + static_cast<size_t>(r + 3) * out + col, c3);
    }
    for (; r < rows; r++) {
      __m256 c0 = b0;
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) {
        __m128i q8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(w + static_cast<size_t>(k) * out + col));
        __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q8));
        c0 = _mm256_fmadd_ps(_mm256_set1_ps(xr[k]), w0, c0);
      }
      _mm256_storeu_ps(y + static_cast<size_t>(r) * out + col, c0);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * static_cast<float>(w[static_cast<size_t>(k) * out + col]);
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R, int V>
PK_TARGET_F16C void MatMulTransposedTileFp16Avx2(const float* PK_RESTRICT x, int in, int out,
                                                 const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y,
                                                 int b0, int v0, const float* PK_RESTRICT halves) {
  const float* xp[R];
  const uint16_t* wp[V];
  __m256 acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = _mm256_setzero_ps();
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    __m256 wv[V];
    for (int v = 0; v < V; v++) wv[v] = _mm256_cvtph_ps(_mm_loadu_si128(reinterpret_cast<const __m128i*>(wp[v] + k)));
    for (int r = 0; r < R; r++) {
      __m256 vx = _mm256_loadu_ps(xp[r] + k);
      for (int v = 0; v < V; v++) acc[r][v] = _mm256_fmadd_ps(vx, wv[v], acc[r][v]);
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = HorizontalSum256(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * halves[wp[v][kt]];
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d;
    }
  }
}

PK_TARGET_F16C void MatMulTransposedBlockFp16Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                                  const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y, int from, int to,
                                                  const float* PK_RESTRICT halves) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 3 <= to; v += 3) MatMulTransposedTileFp16Avx2<4, 3>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<4, 1>(x, in, out, w, y, b, v, halves);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<3, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<3, 1>(x, in, out, w, y, b, v, halves);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<2, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<2, 1>(x, in, out, w, y, b, v, halves);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileFp16Avx2<1, 8>(x, in, out, w, y, b, v, halves);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Avx2<1, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Avx2<1, 1>(x, in, out, w, y, b, v, halves);
  }
}

template <int R, int V>
PK_TARGET_AVX2_FMA void MatMulTransposedTileInt8Avx2(const float* PK_RESTRICT x, int in, int out,
                                                     const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                                     float* PK_RESTRICT y, int b0, int v0) {
  const float* xp[R];
  const int8_t* wp[V];
  __m256 acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = _mm256_setzero_ps();
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    __m256 wv[V];
    for (int v = 0; v < V; v++) {
      wv[v] = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(wp[v] + k))));
    }
    for (int r = 0; r < R; r++) {
      __m256 vx = _mm256_loadu_ps(xp[r] + k);
      for (int v = 0; v < V; v++) acc[r][v] = _mm256_fmadd_ps(vx, wv[v], acc[r][v]);
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = HorizontalSum256(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * static_cast<float>(wp[v][kt]);
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d * scales[v0 + v];
    }
  }
}

PK_TARGET_AVX2_FMA void MatMulTransposedBlockInt8Avx2(const float* PK_RESTRICT x, int rows, int in, int out,
                                                      const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                                      float* PK_RESTRICT y, int from, int to) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 3 <= to; v += 3) MatMulTransposedTileInt8Avx2<4, 3>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<4, 1>(x, in, out, w, scales, y, b, v);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<3, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<3, 1>(x, in, out, w, scales, y, b, v);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<2, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<2, 1>(x, in, out, w, scales, y, b, v);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileInt8Avx2<1, 8>(x, in, out, w, scales, y, b, v);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Avx2<1, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Avx2<1, 1>(x, in, out, w, scales, y, b, v);
  }
}

PK_TARGET_AVX2_FMA void GeluAvx2(float* PK_RESTRICT data, int n) {
  const __m256 vhalf = _mm256_set1_ps(0.5f);
  const __m256 vone = _mm256_set1_ps(1.0f);
  const __m256 vnegone = _mm256_set1_ps(-1.0f);
  const __m256 vsqrt2pi = _mm256_set1_ps(kGeluSqrt2OverPi);
  const __m256 vcoeff = _mm256_set1_ps(kGeluCoeff);
  const __m256 vboundHi = _mm256_set1_ps(4.85f);
  const __m256 vboundLo = _mm256_set1_ps(-4.85f);
  const __m256 c0 = _mm256_set1_ps(135135.0f);
  const __m256 c1 = _mm256_set1_ps(17325.0f);
  const __m256 c2 = _mm256_set1_ps(378.0f);
  const __m256 d1 = _mm256_set1_ps(62370.0f);
  const __m256 d2 = _mm256_set1_ps(3150.0f);
  const __m256 d3 = _mm256_set1_ps(28.0f);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    __m256 v = _mm256_loadu_ps(data + i);
    __m256 v2 = _mm256_mul_ps(v, v);
    __m256 inner = _mm256_mul_ps(vsqrt2pi, _mm256_fmadd_ps(_mm256_mul_ps(vcoeff, v2), v, v));
    __m256 z = _mm256_max_ps(vboundLo, _mm256_min_ps(vboundHi, inner));
    __m256 u = _mm256_mul_ps(z, z);
    __m256 polyN = _mm256_fmadd_ps(_mm256_fmadd_ps(_mm256_add_ps(c2, u), u, c1), u, c0);
    __m256 polyD = _mm256_fmadd_ps(_mm256_fmadd_ps(_mm256_fmadd_ps(d3, u, d2), u, d1), u, c0);
    __m256 t = _mm256_div_ps(_mm256_mul_ps(z, polyN), polyD);
    t = _mm256_max_ps(vnegone, _mm256_min_ps(vone, t));
    __m256 res = _mm256_mul_ps(_mm256_mul_ps(vhalf, v), _mm256_add_ps(vone, t));
    _mm256_storeu_ps(data + i, res);
  }
  for (; i < n; i++) {
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}
#endif

#if PK_ARM_NEON
void AddScaledNeon(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
  float32x4_t va = vdupq_n_f32(a);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vld1q_f32(row + i)));
    vst1q_f32(y + i + 4, vfmaq_f32(vld1q_f32(y + i + 4), va, vld1q_f32(row + i + 4)));
  }
  for (; i + 4 <= n; i += 4) vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vld1q_f32(row + i)));
  for (; i < n; i++) y[i] += a * row[i];
}

void AddScaledFp16Neon(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n,
                       const float* PK_RESTRICT halves) {
  float32x4_t va = vdupq_n_f32(a);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    float16x8_t half = vreinterpretq_f16_u16(vld1q_u16(row + i));
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vcvt_f32_f16(vget_low_f16(half))));
    vst1q_f32(y + i + 4, vfmaq_f32(vld1q_f32(y + i + 4), va, vcvt_f32_f16(vget_high_f16(half))));
  }
  for (; i + 4 <= n; i += 4) {
    float16x4_t half = vreinterpret_f16_u16(vld1_u16(row + i));
    vst1q_f32(y + i, vfmaq_f32(vld1q_f32(y + i), va, vcvt_f32_f16(half)));
  }
  for (; i < n; i++) y[i] += a * halves[row[i]];
}

float DotProductNeon(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
  float32x4_t acc0 = vdupq_n_f32(0.0f);
  float32x4_t acc1 = vdupq_n_f32(0.0f);
  int i = 0;
  for (; i + 8 <= n; i += 8) {
    acc0 = vfmaq_f32(acc0, vld1q_f32(a + i), vld1q_f32(b + i));
    acc1 = vfmaq_f32(acc1, vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
  }
  for (; i + 4 <= n; i += 4) acc0 = vfmaq_f32(acc0, vld1q_f32(a + i), vld1q_f32(b + i));
  float dot = vaddvq_f32(vaddq_f32(acc0, acc1));
  for (; i < n; i++) dot += a[i] * b[i];
  return dot;
}

inline float32x4_t FastExpNegNeon(float32x4_t x) {
  const float32x4_t vMin = vdupq_n_f32(-87.3365f);
  const float32x4_t vLog2E = vdupq_n_f32(1.4426950408889634f);
  const float32x4_t vLn2Hi = vdupq_n_f32(0.693359375f);
  const float32x4_t vLn2Lo = vdupq_n_f32(-2.12194440e-4f);
  const float32x4_t c1 = vdupq_n_f32(1.0f);
  const float32x4_t c2 = vdupq_n_f32(0.5f);
  const float32x4_t c3 = vdupq_n_f32(0.16666667f);
  const float32x4_t c4 = vdupq_n_f32(0.041666668f);
  const float32x4_t c5 = vdupq_n_f32(0.008333334f);
  const float32x4_t c6 = vdupq_n_f32(0.0013888889f);
  uint32x4_t mask = vcgeq_f32(x, vMin);
  float32x4_t xc = vmaxq_f32(x, vMin);
  float32x4_t kf = vrndnq_f32(vmulq_f32(xc, vLog2E));
  float32x4_t r = vfmsq_f32(xc, kf, vLn2Hi);
  r = vfmsq_f32(r, kf, vLn2Lo);
  float32x4_t p = vfmaq_f32(c5, c6, r);
  p = vfmaq_f32(c4, p, r);
  p = vfmaq_f32(c3, p, r);
  p = vfmaq_f32(c2, p, r);
  p = vfmaq_f32(c1, p, r);
  p = vfmaq_f32(c1, p, r);
  int32x4_t ki = vaddq_s32(vcvtq_s32_f32(kf), vdupq_n_s32(127));
  float32x4_t pow2 = vreinterpretq_f32_s32(vshlq_n_s32(ki, 23));
  return vreinterpretq_f32_u32(vandq_u32(mask, vreinterpretq_u32_f32(vmulq_f32(p, pow2))));
}

double SumExpNegNeon(const float* PK_RESTRICT logits, float most, int count) {
  float32x4_t vmost = vdupq_n_f32(most);
  float32x4_t acc = vdupq_n_f32(0.0f);
  int i = 0;
  for (; i + 4 <= count; i += 4) {
    acc = vaddq_f32(acc, FastExpNegNeon(vsubq_f32(vld1q_f32(logits + i), vmost)));
  }
  double sum = static_cast<double>(vaddvq_f32(acc));
  for (; i < count; i++) sum += std::exp(static_cast<double>(logits[i] - most));
  return sum;
}

void GeluNeon(float* PK_RESTRICT data, int n) {
  const float32x4_t vhalf = vdupq_n_f32(0.5f);
  const float32x4_t vone = vdupq_n_f32(1.0f);
  const float32x4_t vnegone = vdupq_n_f32(-1.0f);
  const float32x4_t vsqrt2pi = vdupq_n_f32(kGeluSqrt2OverPi);
  const float32x4_t vcoeff = vdupq_n_f32(kGeluCoeff);
  const float32x4_t vboundHi = vdupq_n_f32(4.85f);
  const float32x4_t vboundLo = vdupq_n_f32(-4.85f);
  const float32x4_t c0 = vdupq_n_f32(135135.0f);
  const float32x4_t c1 = vdupq_n_f32(17325.0f);
  const float32x4_t c2 = vdupq_n_f32(378.0f);
  const float32x4_t d1 = vdupq_n_f32(62370.0f);
  const float32x4_t d2 = vdupq_n_f32(3150.0f);
  const float32x4_t d3 = vdupq_n_f32(28.0f);
  int i = 0;
  for (; i + 4 <= n; i += 4) {
    float32x4_t v = vld1q_f32(data + i);
    float32x4_t v2 = vmulq_f32(v, v);
    float32x4_t inner = vmulq_f32(vsqrt2pi, vfmaq_f32(v, vmulq_f32(vcoeff, v2), v));
    float32x4_t z = vmaxq_f32(vboundLo, vminq_f32(vboundHi, inner));
    float32x4_t u = vmulq_f32(z, z);
    float32x4_t polyN = vfmaq_f32(c0, vfmaq_f32(c1, vaddq_f32(c2, u), u), u);
    float32x4_t polyD = vfmaq_f32(c0, vfmaq_f32(d1, vfmaq_f32(d2, d3, u), u), u);
    float32x4_t t = vdivq_f32(vmulq_f32(z, polyN), polyD);
    t = vmaxq_f32(vnegone, vminq_f32(vone, t));
    vst1q_f32(data + i, vmulq_f32(vmulq_f32(vhalf, v), vaddq_f32(vone, t)));
  }
  for (; i < n; i++) {
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}

template <int R>
void MatMulStrip8Fp16Neon(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                          const float* PK_RESTRICT bias, float* PK_RESTRICT y, int col, int r0, int k0, int kEnd) {
  float32x4_t c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = vld1q_f32(bias + col);
      c1[rr] = vld1q_f32(bias + col + 4);
    } else {
      c0[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    float16x8_t half = vreinterpretq_f16_u16(vld1q_u16(w + static_cast<size_t>(k) * out + col));
    float32x4_t w0 = vcvt_f32_f16(vget_low_f16(half));
    float32x4_t w1 = vcvt_f32_f16(vget_high_f16(half));
    for (int rr = 0; rr < R; rr++) {
      float xv = xr[rr][k];
      c0[rr] = vfmaq_n_f32(c0[rr], w0, xv);
      c1[rr] = vfmaq_n_f32(c1[rr], w1, xv);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4, c1[rr]);
  }
}

void MatMulBlockFp16Neon(const float* PK_RESTRICT x, int rows, int in, int out, const uint16_t* PK_RESTRICT w,
                         const float* PK_RESTRICT bias, float* PK_RESTRICT y, int from, int to,
                         const float* PK_RESTRICT halves) {
  int col = from;
  for (; col + 8 <= to; col += 8) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip8Fp16Neon<6>(x, in, out, w, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip8Fp16Neon<4>(x, in, out, w, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip8Fp16Neon<3>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip8Fp16Neon<2>(x, in, out, w, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip8Fp16Neon<1>(x, in, out, w, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * halves[w[static_cast<size_t>(k) * out + col]];
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R>
void MatMulStrip8Int8Neon(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                          const float* PK_RESTRICT scales, const float* PK_RESTRICT bias, float* PK_RESTRICT y,
                          int col, int r0, int k0, int kEnd) {
  float32x4_t c0[R], c1[R];
  const float* xr[R];
  for (int rr = 0; rr < R; rr++) {
    xr[rr] = x + static_cast<size_t>(r0 + rr) * in;
    if (k0 == 0) {
      c0[rr] = vld1q_f32(bias + col);
      c1[rr] = vld1q_f32(bias + col + 4);
    } else {
      c0[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col);
      c1[rr] = vld1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4);
    }
  }
  for (int k = k0; k < kEnd; k++) {
    int16x8_t q16 = vmovl_s8(vld1_s8(w + static_cast<size_t>(k) * out + col));
    float32x4_t w0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
    float32x4_t w1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    float sc = scales[k];
    for (int rr = 0; rr < R; rr++) {
      float xv = xr[rr][k] * sc;
      c0[rr] = vfmaq_n_f32(c0[rr], w0, xv);
      c1[rr] = vfmaq_n_f32(c1[rr], w1, xv);
    }
  }
  for (int rr = 0; rr < R; rr++) {
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col, c0[rr]);
    vst1q_f32(y + static_cast<size_t>(r0 + rr) * out + col + 4, c1[rr]);
  }
}

void MatMulBlockInt8Neon(const float* PK_RESTRICT x, int rows, int in, int out, const int8_t* PK_RESTRICT w,
                         const float* PK_RESTRICT scales, const float* PK_RESTRICT bias, float* PK_RESTRICT y,
                         int from, int to) {
  int col = from;
  for (; col + 8 <= to; col += 8) {
    for (int k0 = 0; k0 < in; k0 += kMatMulKTile) {
      const int kEnd = std::min(in, k0 + kMatMulKTile);
      int r = 0;
      for (; r + 6 <= rows; r += 6) MatMulStrip8Int8Neon<6>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
      for (; r + 4 <= rows; r += 4) MatMulStrip8Int8Neon<4>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
      if (r + 3 <= rows) { MatMulStrip8Int8Neon<3>(x, in, out, w, scales, bias, y, col, r, k0, kEnd); r += 3; }
      if (r + 2 <= rows) { MatMulStrip8Int8Neon<2>(x, in, out, w, scales, bias, y, col, r, k0, kEnd); r += 2; }
      if (r < rows) MatMulStrip8Int8Neon<1>(x, in, out, w, scales, bias, y, col, r, k0, kEnd);
    }
  }
  for (; col < to; col++) {
    for (int r = 0; r < rows; r++) {
      float acc = bias[col];
      const float* xr = x + static_cast<size_t>(r) * in;
      for (int k = 0; k < in; k++) acc += xr[k] * scales[k] * static_cast<float>(w[static_cast<size_t>(k) * out + col]);
      y[static_cast<size_t>(r) * out + col] = acc;
    }
  }
}

template <int R, int V>
void MatMulTransposedTileFp16Neon(const float* PK_RESTRICT x, int in, int out, const uint16_t* PK_RESTRICT w,
                                  float* PK_RESTRICT y, int b0, int v0, const float* PK_RESTRICT halves) {
  const float* xp[R];
  const uint16_t* wp[V];
  float32x4_t acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = vdupq_n_f32(0.0f);
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    float32x4_t wLo[V], wHi[V];
    for (int v = 0; v < V; v++) {
      float16x8_t h = vreinterpretq_f16_u16(vld1q_u16(wp[v] + k));
      wLo[v] = vcvt_f32_f16(vget_low_f16(h));
      wHi[v] = vcvt_f32_f16(vget_high_f16(h));
    }
    for (int r = 0; r < R; r++) {
      float32x4_t xLo = vld1q_f32(xp[r] + k);
      float32x4_t xHi = vld1q_f32(xp[r] + k + 4);
      for (int v = 0; v < V; v++) {
        acc[r][v] = vfmaq_f32(acc[r][v], xLo, wLo[v]);
        acc[r][v] = vfmaq_f32(acc[r][v], xHi, wHi[v]);
      }
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = vaddvq_f32(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * halves[wp[v][kt]];
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d;
    }
  }
}

void MatMulTransposedBlockFp16Neon(const float* PK_RESTRICT x, int rows, int in, int out,
                                   const uint16_t* PK_RESTRICT w, float* PK_RESTRICT y, int from, int to,
                                   const float* PK_RESTRICT halves) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<4, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<4, 1>(x, in, out, w, y, b, v, halves);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<3, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<3, 1>(x, in, out, w, y, b, v, halves);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<2, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<2, 1>(x, in, out, w, y, b, v, halves);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileFp16Neon<1, 8>(x, in, out, w, y, b, v, halves);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileFp16Neon<1, 4>(x, in, out, w, y, b, v, halves);
    for (; v < to; v++) MatMulTransposedTileFp16Neon<1, 1>(x, in, out, w, y, b, v, halves);
  }
}

template <int R, int V>
void MatMulTransposedTileInt8Neon(const float* PK_RESTRICT x, int in, int out, const int8_t* PK_RESTRICT w,
                                  const float* PK_RESTRICT scales, float* PK_RESTRICT y, int b0, int v0) {
  const float* xp[R];
  const int8_t* wp[V];
  float32x4_t acc[R][V];
  for (int r = 0; r < R; r++) xp[r] = x + static_cast<size_t>(b0 + r) * in;
  for (int v = 0; v < V; v++) wp[v] = w + static_cast<size_t>(v0 + v) * in;
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) acc[r][v] = vdupq_n_f32(0.0f);
  }
  int k = 0;
  for (; k + 8 <= in; k += 8) {
    float32x4_t wLo[V], wHi[V];
    for (int v = 0; v < V; v++) {
      int16x8_t q16 = vmovl_s8(vld1_s8(wp[v] + k));
      wLo[v] = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
      wHi[v] = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    }
    for (int r = 0; r < R; r++) {
      float32x4_t xLo = vld1q_f32(xp[r] + k);
      float32x4_t xHi = vld1q_f32(xp[r] + k + 4);
      for (int v = 0; v < V; v++) {
        acc[r][v] = vfmaq_f32(acc[r][v], xLo, wLo[v]);
        acc[r][v] = vfmaq_f32(acc[r][v], xHi, wHi[v]);
      }
    }
  }
  for (int r = 0; r < R; r++) {
    for (int v = 0; v < V; v++) {
      float d = vaddvq_f32(acc[r][v]);
      for (int kt = k; kt < in; kt++) d += xp[r][kt] * static_cast<float>(wp[v][kt]);
      y[static_cast<size_t>(b0 + r) * out + v0 + v] = d * scales[v0 + v];
    }
  }
}

void MatMulTransposedBlockInt8Neon(const float* PK_RESTRICT x, int rows, int in, int out,
                                   const int8_t* PK_RESTRICT w, const float* PK_RESTRICT scales,
                                   float* PK_RESTRICT y, int from, int to) {
  int b = 0;
  for (; b + 4 <= rows; b += 4) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<4, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<4, 1>(x, in, out, w, scales, y, b, v);
  }
  if (b + 3 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<3, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<3, 1>(x, in, out, w, scales, y, b, v);
    b += 3;
  }
  if (b + 2 <= rows) {
    int v = from;
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<2, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<2, 1>(x, in, out, w, scales, y, b, v);
    b += 2;
  }
  if (b < rows) {
    int v = from;
    for (; v + 8 <= to; v += 8) MatMulTransposedTileInt8Neon<1, 8>(x, in, out, w, scales, y, b, v);
    for (; v + 4 <= to; v += 4) MatMulTransposedTileInt8Neon<1, 4>(x, in, out, w, scales, y, b, v);
    for (; v < to; v++) MatMulTransposedTileInt8Neon<1, 1>(x, in, out, w, scales, y, b, v);
  }
}
#endif

// y[0..n) += a * row[0..n), the loop every portable matrix product spends its time in.
void AddScaled(float* PK_RESTRICT y, const float* PK_RESTRICT row, float a, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    AddScaledAvx2(y, row, a, n);
    return;
  }
#elif PK_ARM_NEON
  AddScaledNeon(y, row, a, n);
  return;
#endif
  for (int i = 0; i < n; i++) y[i] += a * row[i];
}

#if !PK_USE_APPLE_ACCELERATE
void AddScaledFp16(float* PK_RESTRICT y, const uint16_t* PK_RESTRICT row, float a, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma && X86Features().f16c) {
    AddScaledFp16Avx2(y, row, a, n, Halves());
    return;
  }
#elif PK_ARM_NEON
  AddScaledFp16Neon(y, row, a, n, Halves());
  return;
#endif
  const float* halves = Halves();
  for (int i = 0; i < n; i++) y[i] += a * halves[row[i]];
}
#endif

float DotProduct(const float* PK_RESTRICT a, const float* PK_RESTRICT b, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) return DotProductAvx2(a, b, n);
#elif PK_ARM_NEON
  return DotProductNeon(a, b, n);
#endif
  float dot = 0.0f;
  for (int i = 0; i < n; i++) dot += a[i] * b[i];
  return dot;
}

#if !PK_USE_APPLE_ACCELERATE
double SumExpNeg(const float* PK_RESTRICT logits, float most, int count) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) return SumExpNegAvx2(logits, most, count);
#elif PK_ARM_NEON
  return SumExpNegNeon(logits, most, count);
#endif
  double sum = 0.0;
  for (int v = 0; v < count; v++) sum += std::exp(static_cast<double>(logits[v] - most));
  return sum;
}

void GeluRange(float* PK_RESTRICT data, int n) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    GeluAvx2(data, n);
    return;
  }
#elif PK_ARM_NEON
  GeluNeon(data, n);
  return;
#endif
  for (int i = 0; i < n; i++) {  // GPT-2's tanh approximation of GELU ("gelu_new")
    float v = data[i];
    data[i] = 0.5f * v * (1.0f + std::tanh(kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v)));
  }
}
#endif

void WidenFp16Row(const uint16_t* src, float* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    uint16x8_t raw = vld1q_u16(src + i);
    float16x8_t half = vreinterpretq_f16_u16(raw);
    vst1q_f32(dst + i, vcvt_f32_f16(vget_low_f16(half)));
    vst1q_f32(dst + i + 4, vcvt_f32_f16(vget_high_f16(half)));
  }
  const float* halves = Halves();
  for (; i < count; i++) dst[i] = halves[src[i]];
#elif PK_X86_SIMD
  const float* halves = Halves();
  if (X86Features().f16c) {
    WidenFp16RowF16c(src, dst, count, halves);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = halves[src[i]];
#else
  const float* halves = Halves();
  for (int i = 0; i < count; i++) dst[i] = halves[src[i]];
#endif
}

void NarrowFp16Row(const float* src, uint16_t* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  for (; i + 8 <= count; i += 8) {
    float16x8_t half = vcombine_f16(vcvt_f16_f32(vld1q_f32(src + i)), vcvt_f16_f32(vld1q_f32(src + i + 4)));
    vst1q_u16(dst + i, vreinterpretq_u16_f16(half));
  }
  for (; i < count; i++) dst[i] = FloatToHalf(src[i]);
#elif PK_X86_SIMD
  if (X86Features().f16c) {
    NarrowFp16RowF16c(src, dst, count);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = FloatToHalf(src[i]);
#else
  for (int i = 0; i < count; i++) dst[i] = FloatToHalf(src[i]);
#endif
}

void DequantizeInt8Row(const int8_t* src, float scale, float* dst, int count) {
#if (PK_USE_APPLE_ACCELERATE && defined(__aarch64__)) || PK_ARM_NEON
  int i = 0;
  float32x4_t vscale = vdupq_n_f32(scale);
  for (; i + 8 <= count; i += 8) {
    int8x8_t q8 = vld1_s8(src + i);
    int16x8_t q16 = vmovl_s8(q8);
    float32x4_t f0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q16)));
    float32x4_t f1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q16)));
    vst1q_f32(dst + i, vmulq_f32(f0, vscale));
    vst1q_f32(dst + i + 4, vmulq_f32(f1, vscale));
  }
  for (; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#elif PK_X86_SIMD
  if (X86Features().avx2Fma) {
    DequantizeInt8RowAvx2(src, scale, dst, count);
    return;
  }
  for (int i = 0; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#else
  for (int i = 0; i < count; i++) dst[i] = static_cast<float>(src[i]) * scale;
#endif
}

void LayerNormRow(const float* xr, int n, const float* w, const float* b, float* yr) {
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    LayerNormRowAvx2(xr, n, w, b, yr);
    return;
  }
#endif
  float mean = 0.0f, var = 0.0f;
  for (int i = 0; i < n; i++) mean += xr[i];
  mean /= static_cast<float>(n);
  for (int i = 0; i < n; i++) {
    float diff = xr[i] - mean;
    var += diff * diff;
  }
  float scale = 1.0f / std::sqrt(var / static_cast<float>(n) + kLayerNormEps);
  for (int i = 0; i < n; i++) yr[i] = (xr[i] - mean) * scale * w[i] + b[i];
}

#if PK_USE_APPLE_ACCELERATE
void LayerNorm(const float* x, int rows, int n, const std::vector<float>& w, const std::vector<float>& b, float* y) {
  for (int r = 0; r < rows; r++) {
    LayerNormRow(x + static_cast<size_t>(r) * n, n, w.data(), b.data(), y + static_cast<size_t>(r) * n);
  }
}
#endif

void MergeLogSumExp(double& rowMax, double& rowSum, double tileMax, double tileSum) {
  if (rowSum == 0.0) {
    rowMax = tileMax;
    rowSum = tileSum;
  } else if (tileMax > rowMax) {
    rowSum = rowSum * std::exp(rowMax - tileMax) + tileSum;
    rowMax = tileMax;
  } else {
    rowSum += tileSum * std::exp(tileMax - rowMax);
  }
}

#if !PK_USE_APPLE_ACCELERATE
// Partitions [0, total) across threads aligned to `align` (power of 2) so SIMD strips stay aligned.
std::pair<int, int> ThreadRange(int total, int tid, int numThreads, int align = 1) {
  const int units = (total + align - 1) / align;
  const int uFrom = (units * tid) / numThreads;
  const int uTo = (units * (tid + 1)) / numThreads;
  return {std::min(total, uFrom * align), std::min(total, uTo * align)};
}
#endif

bool ValidateDimensions(int vocab, int layers, int heads, int embd, int context) {
  return vocab > 4 && layers > 0 && heads > 0 && embd > 0 && (embd % heads == 0) && context > 1 &&
         vocab <= kMaxVocab && layers <= kMaxLayers && embd <= kMaxEmbd && context <= kMaxContext;
}

}  // namespace

void SentenceModel::SetWorkerStart(void (*start)()) {
  gWorkerStart.store(start, std::memory_order_release);
}

void SentenceModel::releasePages() const {
  // The pages stay in the system's file cache, so the next composition maps them back cheaply.
  pages_.release(0, file_.length());
}

#if PK_USE_APPLE_ACCELERATE
namespace {
// The rows of weight from `from` on, count of them, as floats: what cblas_sgemm reads.
void Widen(const uint16_t* fp16, const int8_t* int8, const std::vector<float>& scales, int cols, int from, int count, float* dst) {
  if (fp16) {
    WidenFp16Row(fp16 + static_cast<size_t>(from) * cols, dst, count * cols);
    return;
  }
  for (int r = 0; r < count; r++) {
    DequantizeInt8Row(int8 + static_cast<size_t>(from + r) * cols, scales[from + r], dst + static_cast<size_t>(r) * cols, cols);
  }
}
}  // namespace
#endif

bool SentenceModel::loadFp16(const uint8_t* base, size_t size) {
  size_t offset = sizeof(kMagicV1);
  auto readBytes = [&](void* dst, size_t bytes) -> bool {
    if (bytes > size - offset) return false;
    std::memcpy(dst, base + offset, bytes);
    offset += bytes;
    return true;
  };
  uint32_t header[5]{};
  if (!readBytes(header, sizeof(header))) return false;
  int vocab = static_cast<int>(header[0]), layers = static_cast<int>(header[1]),
      heads = static_cast<int>(header[2]), embd = static_cast<int>(header[3]),
      context = static_cast<int>(header[4]);
  if (!ValidateDimensions(vocab, layers, heads, embd, context)) return false;

  std::vector<uint32_t> codePoints(vocab);
  if (!readBytes(codePoints.data(), static_cast<size_t>(vocab) * sizeof(uint32_t))) return false;

  bool ok = true;
  auto takeHalfMatrix = [&](int rows, int cols) -> WeightMatrix {
    size_t count = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    size_t bytes = count * sizeof(uint16_t);
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    WeightMatrix matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    matrix.fp16 = reinterpret_cast<const uint16_t*>(base + offset);
    offset += bytes;
    return matrix;
  };
  auto takeFloatFromHalf = [&](size_t count) -> std::vector<float> {
    size_t bytes = count * sizeof(uint16_t);
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    const uint16_t* src = reinterpret_cast<const uint16_t*>(base + offset);
    offset += bytes;
    std::vector<float> values(count);
    for (size_t i = 0; i < count; i++) values[i] = HalfToFloat(src[i]);
    return values;
  };

  size_t e = static_cast<size_t>(embd);
  tokenEmbedding_ = takeHalfMatrix(vocab, embd);
  positionEmbedding_ = takeFloatFromHalf(static_cast<size_t>(context) * e);
  blocks_.clear();
  blocks_.reserve(static_cast<size_t>(layers));
  for (int l = 0; l < layers && ok; l++) {
    Layer layer;
    layer.ln1w = takeFloatFromHalf(e);
    layer.ln1b = takeFloatFromHalf(e);
    layer.attnW = takeHalfMatrix(embd, 3 * embd);
    layer.attnB = takeFloatFromHalf(3 * e);
    layer.projW = takeHalfMatrix(embd, embd);
    layer.projB = takeFloatFromHalf(e);
    layer.ln2w = takeFloatFromHalf(e);
    layer.ln2b = takeFloatFromHalf(e);
    layer.fcW = takeHalfMatrix(embd, 4 * embd);
    layer.fcB = takeFloatFromHalf(4 * e);
    layer.fcProjW = takeHalfMatrix(4 * embd, embd);
    layer.fcProjB = takeFloatFromHalf(e);
    blocks_.push_back(std::move(layer));
  }
  lnfW_ = takeFloatFromHalf(e);
  lnfB_ = takeFloatFromHalf(e);
  if (!ok) return false;

  indexTokens(codePoints);
  vocab_ = vocab;
  heads_ = heads;
  embd_ = embd;
  context_ = context;
  layers_ = layers;
  formatVersion_ = 1;
  flags_ = 0;
  selfNormLogZ_ = 0.0f;
  return true;
}

bool SentenceModel::loadInt8(const uint8_t* base, size_t size) {
  size_t offset = sizeof(kMagicV2);
  auto readBytes = [&](void* dst, size_t bytes) -> bool {
    if (bytes > size - offset) return false;
    std::memcpy(dst, base + offset, bytes);
    offset += bytes;
    return true;
  };
  uint32_t header[6]{};
  if (!readBytes(header, sizeof(header))) return false;
  int vocab = static_cast<int>(header[0]), layers = static_cast<int>(header[1]),
      heads = static_cast<int>(header[2]), embd = static_cast<int>(header[3]),
      context = static_cast<int>(header[4]);
  uint32_t flags = header[5];
  if (!ValidateDimensions(vocab, layers, heads, embd, context)) return false;

  std::vector<uint32_t> codePoints(vocab);
  if (!readBytes(codePoints.data(), static_cast<size_t>(vocab) * sizeof(uint32_t))) return false;

  bool ok = true;
  auto takeFloatVec = [&](size_t count) -> std::vector<float> {
    size_t bytes = count * sizeof(float);
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    std::vector<float> values(count);
    std::memcpy(values.data(), base + offset, bytes);
    offset += bytes;
    return values;
  };
  auto takeInt8Matrix = [&](int rows, int cols) -> WeightMatrix {
    WeightMatrix matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    matrix.scales = takeFloatVec(static_cast<size_t>(rows));
    size_t bytes = static_cast<size_t>(rows) * static_cast<size_t>(cols);
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    matrix.int8 = reinterpret_cast<const int8_t*>(base + offset);
    offset += bytes;
    return matrix;
  };

  size_t e = static_cast<size_t>(embd);
  tokenEmbedding_ = takeInt8Matrix(vocab, embd);
  positionEmbedding_ = takeFloatVec(static_cast<size_t>(context) * e);
  blocks_.clear();
  blocks_.reserve(static_cast<size_t>(layers));
  for (int l = 0; l < layers && ok; l++) {
    Layer layer;
    layer.ln1w = takeFloatVec(e);
    layer.ln1b = takeFloatVec(e);
    layer.attnW = takeInt8Matrix(embd, 3 * embd);
    layer.attnB = takeFloatVec(3 * e);
    layer.projW = takeInt8Matrix(embd, embd);
    layer.projB = takeFloatVec(e);
    layer.ln2w = takeFloatVec(e);
    layer.ln2b = takeFloatVec(e);
    layer.fcW = takeInt8Matrix(embd, 4 * embd);
    layer.fcB = takeFloatVec(4 * e);
    layer.fcProjW = takeInt8Matrix(4 * embd, embd);
    layer.fcProjB = takeFloatVec(e);
    blocks_.push_back(std::move(layer));
  }
  lnfW_ = takeFloatVec(e);
  lnfB_ = takeFloatVec(e);
  float selfNormLogZ = 0.0f;
  if ((flags & kFlagSelfNormalized) != 0) {
    if (!ok || sizeof(float) > size - offset) return false;
    std::memcpy(&selfNormLogZ, base + offset, sizeof(float));
    offset += sizeof(float);
  }
  if (!ok) return false;

  indexTokens(codePoints);
  vocab_ = vocab;
  heads_ = heads;
  embd_ = embd;
  context_ = context;
  layers_ = layers;
  formatVersion_ = 2;
  flags_ = flags;
  selfNormLogZ_ = selfNormLogZ;
  return true;
}

bool SentenceModel::load(const std::string& path) {
  layers_ = 0;
  formatVersion_ = 0;
  flags_ = 0;
  selfNormLogZ_ = 0.0f;
  std::vector<uint16_t>().swap(hanIds_);
  ids_.clear();
  // The weights stay in the mapped file, as Bigram's tables do.
  file_.close();
  pages_.close();
  if (!file_.open(path.c_str()) || file_.length() < sizeof(kMagicV1)) {
    file_.close();
    return false;
  }
  pages_.open(path.c_str(), file_.data());
  const uint8_t* base = reinterpret_cast<const uint8_t*>(file_.data());
  bool loaded = false;
  if (std::memcmp(base, kMagicV1, sizeof(kMagicV1)) == 0) {
    loaded = loadFp16(base, file_.length());
  } else if (std::memcmp(base, kMagicV2, sizeof(kMagicV2)) == 0) {
    loaded = loadInt8(base, file_.length());
  }
  if (!loaded) {
    layers_ = 0;
    blocks_.clear();
    ids_.clear();
    file_.close();
    pages_.close();
    return false;
  }
  computeRoot();
  releasePages();  // header, biases and scales are in memory; drop clean file pages from startup RSS
  return true;
}

void SentenceModel::indexTokens(const std::vector<uint32_t>& codePoints) {
  ids_.reserve(codePoints.size());
  for (size_t i = 0; i < codePoints.size(); ++i) {
    if (codePoints[i]) ids_.emplace_back(codePoints[i], static_cast<uint32_t>(i));
  }
  std::sort(ids_.begin(), ids_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  // Only build the direct table when it saves space over sorted pairs.
  constexpr size_t count = 0xA000 - 0x4E00;
  const auto first = std::lower_bound(ids_.begin(), ids_.end(), std::pair<uint32_t, uint32_t>{0x4E00, 0});
  const auto last = std::lower_bound(first, ids_.end(), std::pair<uint32_t, uint32_t>{0xA000, 0});
  if (codePoints.size() <= UINT16_MAX &&
      static_cast<size_t>(last - first) * sizeof(ids_[0]) >= count * sizeof(uint16_t)) {
    hanIds_.assign(count, UINT16_MAX);
    for (auto it = first; it != last; ++it) {
      auto& id = hanIds_[it->first - 0x4E00];
      if (id == UINT16_MAX) id = static_cast<uint16_t>(it->second);
    }
    ids_.erase(first, last);
  }
  ids_.shrink_to_fit();
}

std::optional<uint32_t> SentenceModel::tokenId(uint32_t c) const {
  const uint32_t index = c - 0x4E00;
  if (index < hanIds_.size()) {
    if (hanIds_[index] == UINT16_MAX) return std::nullopt;
    return hanIds_[index];
  }
  auto it = std::lower_bound(ids_.begin(), ids_.end(), c,
                             [](const auto& entry, uint32_t key) { return entry.first < key; });
  if (it == ids_.end() || it->first != c) return std::nullopt;
  return it->second;
}

std::optional<std::vector<uint32_t>> SentenceModel::encode(const std::vector<uint32_t>& codePoints) const {
  std::vector<uint32_t> tokens;
  tokens.reserve(codePoints.size());
  for (uint32_t c : codePoints) {
    auto id = tokenId(c);
    if (!id) return std::nullopt;
    tokens.push_back(*id);
  }
  return tokens;
}

namespace {

void MatMulColsRange(const float* x, int rows, int in, int out, const uint16_t* fp16, const int8_t* int8,
                     const float* scales, const float* bias, float* y, int from, int to) {
  if (from >= to) return;
#if PK_X86_SIMD
  const CpuFeatures& cpu = X86Features();
  if (fp16 && cpu.avx2Fma && cpu.f16c) {
    MatMulBlockFp16Avx2(x, rows, in, out, fp16, bias, y, from, to, Halves());
    return;
  }
  if (!fp16 && cpu.avx2Fma) {
#if defined(__GNUC__) || defined(__clang__)
    if (__builtin_cpu_supports("avx512f")) {
      for (; from + 32 <= to; from += 32) {
        int r = 0;
        auto project = [&]<int R>() {
          for (; r + R <= rows; r += R) {
            Project32<R>(x + r * in, in, out, int8 + from, bias + from, y + r * out + from);
          }
        };
        project.operator()<12>();
        project.operator()<8>();
        project.operator()<4>();
        project.operator()<2>();
        project.operator()<1>();
      }
    }
#endif
    if (from < to) MatMulBlockInt8Avx2(x, rows, in, out, int8, bias, y, from, to);
    return;
  }
#elif PK_ARM_NEON
  if (fp16) {
    MatMulBlockFp16Neon(x, rows, in, out, fp16, bias, y, from, to, Halves());
    return;
  }
  MatMulBlockInt8Neon(x, rows, in, out, int8, scales, bias, y, from, to);
  return;
#endif
  constexpr int kBlock = 64;
  float row[kBlock];
  for (int blockFrom = from; blockFrom < to; blockFrom += kBlock) {
    int blockTo = std::min(to, blockFrom + kBlock);
    int width = blockTo - blockFrom;
    for (int b = 0; b < rows; b++) {
      std::memcpy(y + static_cast<size_t>(b) * out + blockFrom, bias + blockFrom,
                  static_cast<size_t>(width) * sizeof(float));
    }
    for (int k = 0; k < in; k++) {
      if (fp16) {
        WidenFp16Row(fp16 + static_cast<size_t>(k) * out + blockFrom, row, width);
      } else {
        DequantizeInt8Row(int8 + static_cast<size_t>(k) * out + blockFrom, scales[k], row, width);
      }
      for (int b = 0; b < rows; b++) {
        AddScaled(y + static_cast<size_t>(b) * out + blockFrom, row, x[static_cast<size_t>(b) * in + k], width);
      }
    }
  }
}

void MatMulTransposedRange(const float* x, int rows, int in, int out, const uint16_t* fp16Slice,
                           const int8_t* int8Slice, const float* scalesSlice, float* y, int from, int to) {
  if (from >= to) return;
#if PK_X86_SIMD
  const CpuFeatures& cpu = X86Features();
  if (fp16Slice && cpu.avx2Fma && cpu.f16c) {
    MatMulTransposedBlockFp16Avx2(x, rows, in, out, fp16Slice, y, from, to, Halves());
    return;
  }
  if (!fp16Slice && cpu.avx2Fma) {
    MatMulTransposedBlockInt8Avx2(x, rows, in, out, int8Slice, scalesSlice, y, from, to);
    return;
  }
#elif PK_ARM_NEON
  if (fp16Slice) {
    MatMulTransposedBlockFp16Neon(x, rows, in, out, fp16Slice, y, from, to, Halves());
    return;
  }
  MatMulTransposedBlockInt8Neon(x, rows, in, out, int8Slice, scalesSlice, y, from, to);
  return;
#endif
  std::vector<float> row(static_cast<size_t>(in));
  for (int v = from; v < to; v++) {
    if (fp16Slice) {
      WidenFp16Row(fp16Slice + static_cast<size_t>(v) * in, row.data(), in);
    } else {
      DequantizeInt8Row(int8Slice + static_cast<size_t>(v) * in, scalesSlice[v], row.data(), in);
    }
    for (int b = 0; b < rows; b++) {
      const float* xb = x + static_cast<size_t>(b) * in;
      y[static_cast<size_t>(b) * out + v] = DotProduct(xb, row.data(), in);
    }
  }
}

}  // namespace

void SentenceModel::matMul(const float* x, int rows, const WeightMatrix& weight, const std::vector<float>& bias,
                           float* y, ScratchBuffer<float>* scratch) const {
  const int in = weight.rows;
  const int out = weight.cols;
#if PK_USE_APPLE_ACCELERATE
  if (scratch) {
    if (__builtin_available(macOS 13.3, iOS 16.4, *)) {
      float* w = scratch->data();
      const int chunk = std::max(1, static_cast<int>(scratch->size()) / out);
      for (int from = 0; from < in; from += chunk) {
        int count = std::min(chunk, in - from);
        Widen(weight.fp16, weight.int8, weight.scales, out, from, count, w);
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, rows, out, count, 1.0f, x + from, in, w, out,
                    from == 0 ? 0.0f : 1.0f, y, out);
      }
      for (int b = 0; b < rows; b++) {
        vDSP_vadd(y + static_cast<size_t>(b) * out, 1, bias.data(), 1, y + static_cast<size_t>(b) * out, 1,
                  static_cast<vDSP_Length>(out));
      }
      return;
    }
  }
#else
  (void)scratch;
#endif
  constexpr int kBlock = 64;
  int blocks = (out + kBlock - 1) / kBlock;
  const float* scales = weight.scales.empty() ? nullptr : weight.scales.data();
  Pool::Shared().run(blocks, [&](int block) {
    int from = block * kBlock, to = std::min(out, from + kBlock);
    MatMulColsRange(x, rows, in, out, weight.fp16, weight.int8, scales, bias.data(), y, from, to);
  });
}

// y[rows][countRows] = x[rows][weight.cols] * weight[fromRow..fromRow+countRows)^T.
void SentenceModel::matMulTransposedSlice(const float* x, int rows, const WeightMatrix& weight, int fromRow,
                                          int countRows, float* y, ScratchBuffer<float>* scratch) const {
  const int out = countRows;
  const int in = weight.cols;
#if PK_USE_APPLE_ACCELERATE
  if (scratch) {
    if (__builtin_available(macOS 13.3, iOS 16.4, *)) {
      float* w = scratch->data();
      const int chunk = std::max(1, static_cast<int>(scratch->size()) / in);
      for (int off = 0; off < out; off += chunk) {
        int count = std::min(chunk, out - off);
        Widen(weight.fp16, weight.int8, weight.scales, in, fromRow + off, count, w);
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, rows, count, in, 1.0f, x, in, w, in, 0.0f, y + off, out);
      }
      return;
    }
  }
#else
  (void)scratch;
#endif
  constexpr int kVocabBlock = 256;
  int blocks = (out + kVocabBlock - 1) / kVocabBlock;
  const uint16_t* fp16Slice = weight.fp16 ? weight.fp16 + static_cast<size_t>(fromRow) * in : nullptr;
  const int8_t* int8Slice = weight.int8 ? weight.int8 + static_cast<size_t>(fromRow) * in : nullptr;
  const float* scalesSlice = weight.scales.empty() ? nullptr : weight.scales.data() + fromRow;
  Pool::Shared().run(blocks, [&](int block) {
    int from = block * kVocabBlock, to = std::min(out, from + kVocabBlock);
    MatMulTransposedRange(x, rows, in, out, fp16Slice, int8Slice, scalesSlice, y, from, to);
  });
}

void SentenceModel::assignSlots(Node* const* nodes, int rows, Cache& cache) const {
  for (int r = 0; r < rows; r++) {
    Node& node = *nodes[r];
    if (node.slot != UINT32_MAX) continue;
    if (!cache.freeSlots.empty()) {
      node.slot = cache.freeSlots.back();
      cache.freeSlots.pop_back();
    } else {
      node.slot = cache.slotCount++;
    }
  }
  const size_t kvStride = static_cast<size_t>(layers_) * embd_;
  if (static_cast<size_t>(cache.slotCount) * kvStride > cache.keySlab.size()) {
    const size_t slots = cache.slotCount;
    if (cache.keySlab.capacity() == 0) {
      const size_t initial = std::max(slots, kCacheSize + static_cast<size_t>(context_) + kRunRows);
      cache.keySlab.reserve(initial * kvStride);
      cache.valueSlab.reserve(initial * kvStride);
      cache.outputSlab.reserve(initial * embd_);
    }
    cache.keySlab.resize(slots * kvStride);
    cache.valueSlab.resize(slots * kvStride);
    cache.outputSlab.resize(slots * embd_);
  }
}

SentenceModel::Node& SentenceModel::root(Cache& cache) const {
  auto [at, added] = cache.nodes.try_emplace(std::u32string(1, kStart));
  Node& node = at->second;
  if (added) {
    Node* seeded = &node;
    assignSlots(&seeded, 1, cache);
    const size_t kvStride = rootKeys_.size();
    std::memcpy(cache.keySlab.data() + node.slot * kvStride, rootKeys_.data(), kvStride * sizeof(float));
    std::memcpy(cache.valueSlab.data() + node.slot * kvStride, rootValues_.data(), kvStride * sizeof(uint16_t));
    std::memcpy(cache.outputSlab.data() + static_cast<size_t>(node.slot) * embd_, rootOutput_.data(),
                rootOutput_.size() * sizeof(float));
    node.logSum = rootLogSum_;
    node.used = cache.call;
  }
  return node;
}

void SentenceModel::computeRoot() {
  // With a second row, as a composition's first read had: Accelerate sums a single row differently.
  Cache cache;
  Node& node = cache.nodes[std::u32string(1, kStart)];
  Node& after = cache.nodes[std::u32string{kStart, kEnd}];
  after.parent = &node;
  after.position = 1;
  Node* nodes[] = {&node, &after};
  const uint32_t tokens[] = {kStart, kEnd};
  run(nodes, tokens, 2, cache);
  const size_t kvStride = static_cast<size_t>(layers_) * embd_;
  rootKeys_.assign(cache.keySlab.data() + node.slot * kvStride, cache.keySlab.data() + (node.slot + 1) * kvStride);
  rootValues_.assign(cache.valueSlab.data() + node.slot * kvStride, cache.valueSlab.data() + (node.slot + 1) * kvStride);
  rootOutput_.assign(cache.outputSlab.data() + static_cast<size_t>(node.slot) * embd_,
                     cache.outputSlab.data() + static_cast<size_t>(node.slot + 1) * embd_);
  rootLogSum_ = node.logSum;
}

// Runs each node's position; a parent is in the cache already or earlier in the batch, whose keys
// and values for a layer are all in place before any node attends in that layer.
bool SentenceModel::run(Node* const* nodes, const uint32_t* tokens, int rows, Cache& cache) const {
  Cache::Scratch& buf = cache.scratch;
  const int e = embd_, headSize = e / heads_;
  const size_t kvStride = static_cast<size_t>(layers_) * e;
  const float invSqrtHead = 1.0f / std::sqrt(static_cast<float>(headSize));
  const size_t xSize = static_cast<size_t>(rows) * e;
  buf.x.resize(xSize);
  buf.a.resize(xSize);
  buf.out.resize(xSize);
  buf.hidden.resize(static_cast<size_t>(rows) * 4 * e);
  buf.tokRow.resize(static_cast<size_t>(e));
  buf.weights.resize(static_cast<size_t>(context_));
  std::vector<float>& x = buf.x;
  std::vector<float>& a = buf.a;
  // QKV is dead before the feed-forward expansion. Attention consumes
  // QKV only, so it can overwrite the normalized input after projection.
  std::vector<float>& qkv = buf.hidden;
  std::vector<float>& attended = buf.a;
  std::vector<float>& out = buf.out;
  std::vector<float>& hidden = buf.hidden;
  std::vector<float>& tokRow = buf.tokRow;
  assignSlots(nodes, rows, cache);
  for (int r = 0; r < rows; r++) {
    const Node& node = *nodes[r];
    const float* tokPtr = nullptr;
    if (tokenEmbedding_.fp16) {
      WidenFp16Row(tokenEmbedding_.fp16 + static_cast<size_t>(tokens[r]) * e, tokRow.data(), e);
      tokPtr = tokRow.data();
    } else {
      DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(tokens[r]) * e, tokenEmbedding_.scales[tokens[r]],
                        tokRow.data(), e);
      tokPtr = tokRow.data();
    }
    const float* posPtr = positionEmbedding_.data() + static_cast<size_t>(node.position) * e;
    float* dst = x.data() + static_cast<size_t>(r) * e;
    for (int i = 0; i < e; i++) dst[i] = tokPtr[i] + posPtr[i];
  }
  float* const keySlab = cache.keySlab.data();
  uint16_t* const valueSlab = cache.valueSlab.data();
  float* const outputSlab = cache.outputSlab.data();
  static const bool forceExactSoftmax = std::getenv("PK_EXACT_SOFTMAX") != nullptr;
  const bool skipSoftmax = (flags_ & kFlagSelfNormalized) != 0 && !forceExactSoftmax;

#if !PK_KEEP_COMPOSITION_PAGES && (defined(__linux__) || defined(__APPLE__))
  // Both formats store the four matrices in order. Treat them and their small
  // intervening biases/scales as one page range per layer.
  auto address = [&](const WeightMatrix& w) {
    const char* p = w.fp16 ? reinterpret_cast<const char*>(w.fp16) : reinterpret_cast<const char*>(w.int8);
    return static_cast<size_t>(p - file_.data());
  };
  auto endOf = [&](const WeightMatrix& w) {
    return address(w) + static_cast<size_t>(w.rows) * w.cols * (w.fp16 ? sizeof(uint16_t) : sizeof(int8_t));
  };
  auto layerPages = [&](const Layer& layer, auto use) {
    static const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const size_t from = address(layer.attnW) & ~(page - 1);
    const size_t to = endOf(layer.fcProjW);
    if (from < to && to <= file_.length()) use(from, to - from);
  };
  // The sparse embedding lookups can bring most of the vocabulary into RSS.
  // It isn't needed again until the last layer has left memory.
  pages_.release(0, endOf(tokenEmbedding_));
#endif

#if PK_USE_APPLE_ACCELERATE
  std::vector<float>& weights = buf.weights;
  std::vector<float> head(static_cast<size_t>(headSize));
  const size_t tileFloats =
      std::max(static_cast<size_t>(4) * e, std::min(static_cast<size_t>(4) * e * e, kAccelerateTileFloats));
  buf.widened.resize(tileFloats);
  ScratchBuffer<float>* scratch = &buf.widened;
  // Between the two feed-forward projections the widening tile is idle.
  // Small models can have a tile shorter than the batch, so use slices.
  auto& geluInner = buf.widened;
  for (int l = 0; l < layers_; l++) {
    const Layer& layer = blocks_[l];
    LayerNorm(x.data(), rows, e, layer.ln1w, layer.ln1b, a.data());
    matMul(a.data(), rows, layer.attnW, layer.attnB, qkv.data(), scratch);
    for (int r = 0; r < rows; r++) {
      const size_t kvBase = static_cast<size_t>(nodes[r]->slot) * kvStride + static_cast<size_t>(l) * e;
      std::memcpy(keySlab + kvBase, &qkv[static_cast<size_t>(r) * 3 * e + e], static_cast<size_t>(e) * sizeof(float));
      NarrowFp16Row(&qkv[static_cast<size_t>(r) * 3 * e + 2 * e], valueSlab + kvBase, e);
    }
    for (int r = 0; r < rows; r++) {
      const float* q = &qkv[static_cast<size_t>(r) * 3 * e];
      for (int h = 0; h < heads_; h++) {
        float most = -std::numeric_limits<float>::infinity();
        int count = 0;
        for (const Node* at = nodes[r]; at; at = at->parent, count++) {
          const float* kh = keySlab + static_cast<size_t>(at->slot) * kvStride + static_cast<size_t>(l) * e +
                            static_cast<size_t>(h) * headSize;
          const float* qh = &q[static_cast<size_t>(h) * headSize];
          float dot = DotProduct(qh, kh, headSize);
          weights[count] = dot * invSqrtHead;
          most = std::max(most, weights[count]);
        }
        float sum = 0.0f;
        for (int k = 0; k < count; k++) sum += weights[k] = std::exp(weights[k] - most);
        float invSum = 1.0f / sum;
        float* o = &attended[static_cast<size_t>(r) * e + static_cast<size_t>(h) * headSize];
        std::fill(o, o + headSize, 0.0f);
        int k = 0;
        for (const Node* at = nodes[r]; at; at = at->parent, k++) {
          float weight = weights[k] * invSum;
          const uint16_t* vh = valueSlab + static_cast<size_t>(at->slot) * kvStride + static_cast<size_t>(l) * e +
                               static_cast<size_t>(h) * headSize;
          WidenFp16Row(vh, head.data(), headSize);
          AddScaled(o, head.data(), weight, headSize);
        }
      }
    }
    matMul(attended.data(), rows, layer.projW, layer.projB, out.data(), scratch);
    for (size_t i = 0; i < xSize; i++) x[i] += out[i];
    LayerNorm(x.data(), rows, e, layer.ln2w, layer.ln2b, a.data());
    matMul(a.data(), rows, layer.fcW, layer.fcB, hidden.data(), scratch);
    for (size_t offset = 0; offset < hidden.size(); offset += geluInner.size()) {
      const int hCount = static_cast<int>(std::min(geluInner.size(), hidden.size() - offset));
      float* values = hidden.data() + offset;
      for (int i = 0; i < hCount; i++) {
        float v = values[i];
        geluInner[i] = kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v);
      }
      vvtanhf(geluInner.data(), geluInner.data(), &hCount);
      for (int i = 0; i < hCount; i++) values[i] = 0.5f * values[i] * (1.0f + geluInner[i]);
    }
    matMul(hidden.data(), rows, layer.fcProjW, layer.fcProjB, out.data(), scratch);
    for (size_t i = 0; i < xSize; i++) x[i] += out[i];
#if !PK_KEEP_COMPOSITION_PAGES
    layerPages(layer, [&](size_t from, size_t length) { pages_.release(from, length); });
#endif
    if (l % 2 == 1 && cache.cancel && cache.cancel->isStale()) return false;
  }
  LayerNorm(x.data(), rows, e, lnfW_, lnfB_, a.data());
  if (skipSoftmax) {
    for (int r = 0; r < rows; r++) {
      nodes[r]->logSum = selfNormLogZ_;
      std::memcpy(outputSlab + static_cast<size_t>(nodes[r]->slot) * e, a.data() + static_cast<size_t>(r) * e,
                  static_cast<size_t>(e) * sizeof(float));
    }
    return true;
  }
  const int logitChunk = std::min(vocab_, kLogitChunk);
  // The last feed-forward layer has finished. Reuse its storage for logits
  // when it fits, without changing the softmax reduction boundaries.
  const size_t logitsSize = static_cast<size_t>(rows) * logitChunk;
  if (logitsSize > hidden.size()) buf.all.resize(logitsSize);
  float* all = logitsSize <= hidden.size() ? hidden.data() : buf.all.data();
  std::vector<double> rowMax(static_cast<size_t>(rows), -std::numeric_limits<double>::infinity());
  std::vector<double> rowSum(static_cast<size_t>(rows), 0.0);
  std::vector<float> shifted(static_cast<size_t>(logitChunk));
  std::vector<float> exps(static_cast<size_t>(logitChunk));
  for (int from = 0; from < vocab_; from += logitChunk) {
    const int count = std::min(logitChunk, vocab_ - from);
    matMulTransposedSlice(a.data(), rows, tokenEmbedding_, from, count, all, scratch);
    for (int r = 0; r < rows; r++) {
      const float* logits = &all[static_cast<size_t>(r) * count];
      float most = 0.0f;
      vDSP_maxv(logits, 1, &most, static_cast<vDSP_Length>(count));
      float negMost = -most;
      vDSP_vsadd(logits, 1, &negMost, shifted.data(), 1, static_cast<vDSP_Length>(count));
      vvexpf(exps.data(), shifted.data(), &count);
      float sum = 0.0f;
      vDSP_sve(exps.data(), 1, &sum, static_cast<vDSP_Length>(count));
      MergeLogSumExp(rowMax[r], rowSum[r], static_cast<double>(most), static_cast<double>(sum));
    }
  }
  for (int r = 0; r < rows; r++) {
    nodes[r]->logSum = static_cast<float>(rowMax[r] + std::log(rowSum[r]));
    std::memcpy(outputSlab + static_cast<size_t>(nodes[r]->slot) * e, a.data() + static_cast<size_t>(r) * e,
                static_cast<size_t>(e) * sizeof(float));
  }
  return true;
#else
  // Pre-collect each row's ancestor slot chain once so attention avoids repeated pointer chasing.
  std::array<int, kRunRows> chainOffsets{};
  std::array<int, kRunRows> chainLens{};
  int totalChain = 0;
  for (int r = 0; r < rows; r++) {
    chainOffsets[r] = totalChain;
    int len = 0;
    for (const Node* at = nodes[r]; at; at = at->parent) len++;
    chainLens[r] = len;
    totalChain += len;
  }
  std::vector<uint32_t> chainSlots(static_cast<size_t>(totalChain));
  for (int r = 0; r < rows; r++) {
    int atIdx = chainOffsets[r];
    for (const Node* at = nodes[r]; at; at = at->parent) chainSlots[atIdx++] = at->slot;
  }

  const int maxPool = Pool::Shared().maxThreads();
  const int chunks = rows == 1 ? (skipSoftmax ? 1 : std::min(2, maxPool)) : maxPool;  // per stage, one per thread
  std::array<std::array<double, kRunRows>, kMaxPoolWorkers + 1> chunkMax{};
  std::array<std::array<double, kRunRows>, kMaxPoolWorkers + 1> chunkSum{};

#if defined(__linux__) || defined(__APPLE__)
  auto populateLayerPages = [&](const Layer& layer) {
    layerPages(layer, [&](size_t from, size_t length) { pages_.populate(from, length); });
  };
  // Then the next layer's, so that only one layer's pages are in at a time.
  auto releaseLayerPages = [&](const Layer& layer, const Layer* next) {
    layerPages(layer, [&](size_t from, size_t length) { pages_.release(from, length); });
    if (next) populateLayerPages(*next);
    else if (!skipSoftmax) pages_.populate(0, endOf(tokenEmbedding_));
  };
#else
  auto populateLayerPages = [](const Layer&) {};
  auto releaseLayerPages = [](const Layer&, const Layer*) {};
#endif

  // AVX projections multiply each input by its weight row scale before FMA.
  // Do this once where the input is produced, before the existing barrier,
  // instead of once per output strip. Scalar kernels scale the weights instead.
  auto prepare = [](float* input, const WeightMatrix& w, int begin, int end) {
#if PK_X86_SIMD
    if (w.int8 && X86Features().avx2Fma) {
      for (int i = begin; i < end; ++i) input[i] *= w.scales[i];
    }
#else
    (void)input;
    (void)w;
    (void)begin;
    (void)end;
#endif
  };

  // One wakeup for the whole forward pass and the fused vocab logSumExp; each stage splits its work into `chunks`.
  constexpr int kStagesPerLayer = 8;
  BurstStages stages(1 + layers_ * kStagesPerLayer + 1);
  // Read by one thread in a stage's work, and by all after its barrier: every thread leaves at the same layer.
  std::atomic<bool> stale{false};
  Pool::Shared().runBurst(chunks, [&] {
    int stage = 0;
    std::vector<float> localWeights(static_cast<size_t>(context_));

    stages.run(stage++, chunks, [&](int c) {  // the first layer's LayerNorm
      if (c == 0) populateLayerPages(blocks_[0]);
      const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
      for (int r = rFrom; r < rTo; r++) {
        LayerNormRow(x.data() + static_cast<size_t>(r) * e, e, blocks_[0].ln1w.data(), blocks_[0].ln1b.data(),
                     a.data() + static_cast<size_t>(r) * e);
        prepare(a.data() + static_cast<size_t>(r) * e, blocks_[0].attnW, 0, e);
      }
    });

    for (int l = 0; l < layers_; l++) {
      const Layer& layer = blocks_[l];
      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(3 * e, c, chunks, 16);
        const float* scales = layer.attnW.scales.empty() ? nullptr : layer.attnW.scales.data();
        MatMulColsRange(a.data(), rows, e, 3 * e, layer.attnW.fp16, layer.attnW.int8, scales, layer.attnB.data(),
                        qkv.data(), from, to);
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
        for (int r = rFrom; r < rTo; r++) {
          const size_t kvBase = static_cast<size_t>(nodes[r]->slot) * kvStride + static_cast<size_t>(l) * e;
          std::memcpy(keySlab + kvBase, &qkv[static_cast<size_t>(r) * 3 * e + e], static_cast<size_t>(e) * sizeof(float));
          NarrowFp16Row(&qkv[static_cast<size_t>(r) * 3 * e + 2 * e], valueSlab + kvBase, e);
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(rows * heads_, c, chunks, 1);
        for (int item = from; item < to; item++) {
          const int r = item / heads_;
          const int h = item % heads_;
          const float* qh = &qkv[static_cast<size_t>(r) * 3 * e + static_cast<size_t>(h) * headSize];
          const int cOff = chainOffsets[r];
          const int count = chainLens[r];
          float most = -std::numeric_limits<float>::infinity();
          for (int k = 0; k < count; k++) {
            const size_t kvBase = static_cast<size_t>(chainSlots[cOff + k]) * kvStride + static_cast<size_t>(l) * e +
                                  static_cast<size_t>(h) * headSize;
            float score = DotProduct(qh, keySlab + kvBase, headSize) * invSqrtHead;
            localWeights[k] = score;
            most = std::max(most, score);
          }
          float sum = 0.0f;
          for (int k = 0; k < count; k++) sum += localWeights[k] = std::exp(localWeights[k] - most);
          const float invSum = 1.0f / sum;
          float* o = &attended[static_cast<size_t>(r) * e + static_cast<size_t>(h) * headSize];
          std::fill(o, o + headSize, 0.0f);
          for (int k = 0; k < count; k++) {
            const size_t kvBase = static_cast<size_t>(chainSlots[cOff + k]) * kvStride + static_cast<size_t>(l) * e +
                                  static_cast<size_t>(h) * headSize;
            AddScaledFp16(o, valueSlab + kvBase, localWeights[k] * invSum, headSize);
          }
          prepare(attended.data() + static_cast<size_t>(r) * e, layer.projW, h * headSize, (h + 1) * headSize);
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(e, c, chunks, 16);
        const float* scales = layer.projW.scales.empty() ? nullptr : layer.projW.scales.data();
        MatMulColsRange(attended.data(), rows, e, e, layer.projW.fp16, layer.projW.int8, scales, layer.projB.data(),
                        out.data(), from, to);
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
        for (int r = rFrom; r < rTo; r++) {
          float* xr = x.data() + static_cast<size_t>(r) * e;
          const float* orow = out.data() + static_cast<size_t>(r) * e;
          for (int i = 0; i < e; i++) xr[i] += orow[i];
          LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), a.data() + static_cast<size_t>(r) * e);
          prepare(a.data() + static_cast<size_t>(r) * e, layer.fcW, 0, e);
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(4 * e, c, chunks, 16);
        const float* scales = layer.fcW.scales.empty() ? nullptr : layer.fcW.scales.data();
        MatMulColsRange(a.data(), rows, e, 4 * e, layer.fcW.fp16, layer.fcW.int8, scales, layer.fcB.data(),
                        hidden.data(), from, to);
        // GELU on the columns just written, while they are in this thread's cache.
        if (from < to) {
          for (int r = 0; r < rows; r++) {
            float* row = hidden.data() + static_cast<size_t>(r) * 4 * e;
            GeluRange(row + from, to - from);
            prepare(row, layer.fcProjW, from, to);
          }
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(e, c, chunks, 16);
        const float* scales = layer.fcProjW.scales.empty() ? nullptr : layer.fcProjW.scales.data();
        MatMulColsRange(hidden.data(), rows, 4 * e, e, layer.fcProjW.fp16, layer.fcProjW.int8, scales,
                        layer.fcProjB.data(), out.data(), from, to);
      });

      const std::vector<float>& nextLnW = (l + 1 < layers_) ? blocks_[l + 1].ln1w : lnfW_;
      const std::vector<float>& nextLnB = (l + 1 < layers_) ? blocks_[l + 1].ln1b : lnfB_;
      stages.run(stage++, chunks, [&](int c) {
        const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
        for (int r = rFrom; r < rTo; r++) {
          float* xr = x.data() + static_cast<size_t>(r) * e;
          const float* orow = out.data() + static_cast<size_t>(r) * e;
          for (int i = 0; i < e; i++) xr[i] += orow[i];
          LayerNormRow(xr, e, nextLnW.data(), nextLnB.data(), a.data() + static_cast<size_t>(r) * e);
          if (l + 1 < layers_) prepare(a.data() + static_cast<size_t>(r) * e, blocks_[l + 1].attnW, 0, e);
        }
        if (c == 0) releaseLayerPages(layer, l + 1 < layers_ ? &blocks_[l + 1] : nullptr);
        if (c == 0 && l % 2 == 1 && cache.cancel) stale.store(cache.cancel->isStale(), std::memory_order_relaxed);
      });
      if (stale.load(std::memory_order_relaxed)) return;
    }

    if (skipSoftmax) return;
    // Fused L1-tiled vocab projection + online logSumExp over each chunk's part of the vocabulary.
    stages.run(stage++, chunks, [&](int c) {
      const auto [vFrom, vTo] = ThreadRange(vocab_, c, chunks, 8);
      std::array<double, kRunRows> localSum{};
      std::array<double, kRunRows>& localMax = chunkMax[c];
      localMax.fill(-std::numeric_limits<double>::infinity());
      float tileLogits[kRunRows * kVocabTile];
      for (int off = vFrom; off < vTo; off += kVocabTile) {
        const int count = std::min(kVocabTile, vTo - off);
        const uint16_t* fp16Slice = tokenEmbedding_.fp16 ? tokenEmbedding_.fp16 + static_cast<size_t>(off) * e : nullptr;
        const int8_t* int8Slice = tokenEmbedding_.int8 ? tokenEmbedding_.int8 + static_cast<size_t>(off) * e : nullptr;
        const float* scalesSlice = tokenEmbedding_.scales.empty() ? nullptr : tokenEmbedding_.scales.data() + off;
        MatMulTransposedRange(a.data(), rows, e, count, fp16Slice, int8Slice, scalesSlice, tileLogits, 0, count);
        for (int r = 0; r < rows; r++) {
          const float* logits = tileLogits + static_cast<size_t>(r) * count;
          float most = logits[0];
          for (int v = 1; v < count; v++) most = std::max(most, logits[v]);
          double sum = SumExpNeg(logits, most, count);
          MergeLogSumExp(localMax[r], localSum[r], static_cast<double>(most), sum);
        }
      }
      chunkSum[c] = localSum;
    });
  });
  if (stale.load(std::memory_order_relaxed)) return false;

  for (int r = 0; r < rows; r++) {
    if (skipSoftmax) {
      nodes[r]->logSum = selfNormLogZ_;
    } else {
      double rowMax = -std::numeric_limits<double>::infinity();
      double rowSum = 0.0;
      for (int c = 0; c < chunks; c++) {
        if (chunkSum[c][r] > 0.0) MergeLogSumExp(rowMax, rowSum, chunkMax[c][r], chunkSum[c][r]);
      }
      nodes[r]->logSum = static_cast<float>(rowMax + std::log(rowSum));
    }
    std::memcpy(outputSlab + static_cast<size_t>(nodes[r]->slot) * e, a.data() + static_cast<size_t>(r) * e,
                static_cast<size_t>(e) * sizeof(float));
  }
  return true;
#endif
}

std::vector<double> SentenceModel::log10Probabilities(const std::vector<std::vector<uint32_t>>& sentences,
                                                      Cache& cache, bool ephemeral) const {
  std::vector<double> result(sentences.size(), 0.0);
  if (!isLoaded() || sentences.empty()) return result;

  cache.call++;
  root(cache);
  // In token order each sentence's new prefixes follow the last one's, so a parent is cached or earlier in the
  // batch, and the sentences that read a node come one after another: once they are read, it can go.
  std::vector<size_t> order(sentences.size());
  std::iota(order.begin(), order.end(), size_t{0});
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return sentences[a] < sentences[b]; });
  std::vector<Node*> batch;
  std::vector<uint32_t> tokens;
  size_t scored = 0;
  std::vector<std::unordered_map<std::u32string, Node>::iterator> picked;
  // Before the batch takes its slots, drops what no sentence still to be scored (order[scored] on) reads until
  // kCacheSize + kCacheSlack nodes are left with the batch: first speculative ones, then what this call has not read,
  // then what it has; in each, the longest unread first, then the deepest. A call so holds at most
  // kCacheSize + context + kRunRows nodes, and all but the ones it drops stay for the next call.
  auto makeRoom = [&] {
    const size_t limit = kCacheSize + kCacheSlack;
    if (cache.nodes.size() <= limit) return;
    const auto first = order.begin() + static_cast<ptrdiff_t>(scored);
    auto ahead = [&](const std::u32string& prefix) {  // if any sentence from first on starts with it, the first not before it does
      auto at = std::lower_bound(first, order.end(), prefix, [&](size_t s, const std::u32string& p) {
        return std::lexicographical_compare(sentences[s].begin(), sentences[s].end(), p.begin() + 1, p.end());
      });
      return at != order.end() && sentences[*at].size() + 1 >= prefix.size() &&
             std::equal(prefix.begin() + 1, prefix.end(), sentences[*at].begin());
    };
    // A node's descendants are picked with it and sort before it, so none outlives its parent.
    auto dropIf = [&](auto pred) {
      picked.clear();
      for (auto it = cache.nodes.begin(); it != cache.nodes.end(); ++it) {
        if (pred(*it)) picked.push_back(it);
      }
      std::sort(picked.begin(), picked.end(), [](const auto& a, const auto& b) {
        return a->second.used != b->second.used ? a->second.used < b->second.used : a->second.position > b->second.position;
      });
      for (auto it : picked) {
        if (cache.nodes.size() <= limit) break;
        if (it->second.slot != UINT32_MAX) cache.freeSlots.push_back(it->second.slot);
        cache.nodes.erase(it);
      }
    };
    dropIf([&](const auto& entry) { return entry.second.ephemeral && !ahead(entry.first); });
    if (cache.nodes.size() > limit) dropIf([&](const auto& entry) { return entry.second.used != cache.call && !ahead(entry.first); });
    if (cache.nodes.size() > limit) dropIf([&](const auto& entry) { return !ahead(entry.first); });
  };
  // A stale rerank leaves the cache as its last finished batch did.
  auto dropBatch = [&] {
    for (auto it = cache.nodes.begin(); it != cache.nodes.end();) {
      if (std::find(batch.begin(), batch.end(), &it->second) == batch.end()) {
        ++it;
        continue;
      }
      if (it->second.slot != UINT32_MAX) cache.freeSlots.push_back(it->second.slot);
      it = cache.nodes.erase(it);
    }
    throw Cancelled{};
  };
  // Runs the batch and scores the sentences before order[until].
  auto flush = [&](size_t until) {
    if (!batch.empty()) {
      if (cache.cancel && cache.cancel->isStale()) dropBatch();
      makeRoom();
      // On Linux each run populates and releases the model one layer at a time.
      ++inferenceStats().batches;
      inferenceStats().prefixes += batch.size();
      if (!run(batch.data(), tokens.data(), static_cast<int>(batch.size()), cache)) dropBatch();
    }
    cache.computed += batch.size();
    batch.clear();
    tokens.clear();
    cache.scratch.tokRow.resize(static_cast<size_t>(embd_));
    std::vector<float>& tokRow = cache.scratch.tokRow;
    const float* const outputSlab = cache.outputSlab.data();
    for (; scored < until; scored++) {
      const size_t s = order[scored];
      std::u32string prefix(1, kStart);
      double total = 0.0;
      size_t usable = std::min(sentences[s].size(), static_cast<size_t>(context_) - 1);
      for (size_t i = 0; i <= usable; i++) {
        Node& node = cache.nodes.at(prefix);
        const float* nodeOut = outputSlab + static_cast<size_t>(node.slot) * embd_;
        uint32_t next = i < usable ? sentences[s][i] : kEnd;
        float dot = 0.0f;
        if (tokenEmbedding_.fp16) {
          WidenFp16Row(tokenEmbedding_.fp16 + static_cast<size_t>(next) * embd_, tokRow.data(), embd_);
          dot = DotProduct(nodeOut, tokRow.data(), embd_);
        } else {
          DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(next) * embd_, tokenEmbedding_.scales[next],
                            tokRow.data(), embd_);
          dot = DotProduct(nodeOut, tokRow.data(), embd_);
        }
        total += dot - node.logSum;
        if (i < usable) prefix += static_cast<char32_t>(next);
      }
      result[s] = total / std::log(10.0);
    }
  };
  for (size_t k = 0; k < order.size(); k++) {
    const std::vector<uint32_t>& sentence = sentences[order[k]];
    std::u32string prefix(1, kStart);
    const Node* parent = nullptr;
    for (size_t depth = 0, usable = std::min(sentence.size(), static_cast<size_t>(context_) - 1); depth <= usable; depth++) {
      if (depth > 0) prefix += static_cast<char32_t>(sentence[depth - 1]);
      auto [at, added] = cache.nodes.try_emplace(prefix);
      Node& node = at->second;
      node.used = cache.call;
      if (added) {
        node.ephemeral = ephemeral;
        node.position = static_cast<int>(depth);
        node.parent = parent;
        batch.push_back(&node);
        tokens.push_back(prefix.back());
        if (batch.size() == kRunRows) flush(k);
      } else if (!ephemeral) {
        node.ephemeral = false;
      }
      parent = &node;
    }
  }
  flush(order.size());
#if !PK_KEEP_COMPOSITION_PAGES
  // Release transient widened/logit scratch buffers immediately so they do not stay resident while composing.
  ScratchBuffer<float>().swap(cache.scratch.widened);
  ScratchBuffer<float>().swap(cache.scratch.all);
#if defined(__linux__) || defined(__APPLE__)
  releasePages();  // the token rows, which the layers' pages have gone before (run)
#endif
#endif
  return result;
}

double SentenceModel::log10Next(const std::vector<uint32_t>& sentence, size_t length, uint32_t token, Cache& cache) const {
  if (!isLoaded()) return std::nan("");
  root(cache);
  std::u32string prefix(1, kStart);
  for (size_t i = 0; i < length && i < sentence.size(); i++) prefix += static_cast<char32_t>(sentence[i]);
  auto found = cache.nodes.find(prefix);
  // A later read past kCacheSize may have dropped this sentence's nodes: read it again.
  if (found == cache.nodes.end() && length < static_cast<size_t>(context_)) {
    log10Probabilities({sentence}, cache);
    found = cache.nodes.find(prefix);
  }
  if (found == cache.nodes.end() || found->second.slot == UINT32_MAX || token >= static_cast<uint32_t>(vocab_)) return std::nan("");
  return cachedNext(found->second, token, cache);
}

double SentenceModel::cachedLog10Bound(const std::vector<uint32_t>& sentence, Cache& cache) const {
  if (!isLoaded() || (flags_ & kFlagSelfNormalized)) return std::numeric_limits<double>::infinity();
  root(cache);
  const size_t usable = std::min(sentence.size(), static_cast<size_t>(context_ - 1));
  std::u32string prefix(1, kStart);
  double score = 0;
  for (size_t i = 0; i < usable; ++i) {
    const auto found = cache.nodes.find(prefix);
    if (found == cache.nodes.end() || found->second.slot == UINT32_MAX) break;
    if (sentence[i] >= static_cast<uint32_t>(vocab_)) return std::numeric_limits<double>::infinity();
    score += cachedNext(found->second, sentence[i], cache);
    prefix += static_cast<char32_t>(sentence[i]);
  }
  // Allow for rounding differences between the dot and batched projection.
  return score + 0.001 * (usable + 1);
}

double SentenceModel::cachedNext(const Node& node, uint32_t token, Cache& cache) const {
  cache.scratch.tokRow.resize(static_cast<size_t>(embd_));
  float* row = cache.scratch.tokRow.data();
  if (tokenEmbedding_.fp16) {
    WidenFp16Row(tokenEmbedding_.fp16 + static_cast<size_t>(token) * embd_, row, embd_);
  } else {
    DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(token) * embd_, tokenEmbedding_.scales[token], row, embd_);
  }
  const float* nodeOut = cache.outputSlab.data() + static_cast<size_t>(node.slot) * embd_;
  return (DotProduct(nodeOut, row, embd_) - node.logSum) / std::log(10.0);
}

}  // namespace ProjectKey
