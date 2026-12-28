#include "model/SentenceModel.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <numeric>

#include "model/SentenceKernels.h"
#include "model/ThreadPool.h"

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
#include <TargetConditionals.h>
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

namespace ProjectKey {

namespace {

constexpr char kMagicV1[8] = {'P', 'K', 'S', 'M', '0', '0', '0', '1'};
constexpr char kMagicV2[8] = {'P', 'K', 'S', 'M', '0', '0', '0', '2'};
constexpr char kMagicV3[8] = {'P', 'K', 'S', 'M', '0', '0', '0', '3'};
constexpr char kMagicPkbm[8] = {'P', 'K', 'B', 'M', '0', '0', '0', '1'};
constexpr char kMagicPkbmV2[8] = {'P', 'K', 'B', 'M', '0', '0', '0', '2'};
constexpr size_t kQ4BlockBytes = 18;  // 2-byte FP16 scale + 16-byte packed 32x4-bit weights (low=0..15, high=16..31)
constexpr uint32_t kStart = 2, kEnd = 3;  // [CLS] and [SEP], as tools/lm-trainer/prepare.py wraps sentences
constexpr int kMaxVocab = 1 << 20;
constexpr int kMaxLayers = 64;
constexpr int kMaxEmbd = 4096;
constexpr int kMaxContext = 4096;
// Amortize per-layer page population and barriers across more prefixes
// on Linux x86 without increasing the cache eviction threshold.
constexpr size_t kCacheSlack = 32;
// Keep one context of hot prefixes for incremental reads. makeRoom protects
// every ancestor still needed by a live branch, even beyond this target.
#if defined(__APPLE__) && TARGET_OS_IOS
constexpr size_t kPrefixBudget = 48 + kCacheSlack;
#elif defined(__APPLE__)
constexpr size_t kPrefixBudget = 80 + kCacheSlack;
#else
constexpr size_t kPrefixBudget = 64;
#endif
constexpr size_t kPrefixRows = 32;
#if defined(__linux__) && defined(__x86_64__)
constexpr size_t kRunRows = 64;
#else
constexpr size_t kRunRows = 32;
#endif
#if PK_USE_APPLE_ACCELERATE
#if TARGET_OS_OSX
constexpr size_t kAccelerateTileFloats = 524288;  // 2 MiB widening tile on desktop macOS (freed on clear)
#else
constexpr size_t kAccelerateTileFloats = 131072;  // 512 KiB widening tile on memory-constrained Apple keyboards
#endif
constexpr int kLogitChunk = 2048;                 // online log-sum-exp chunk for Accelerate path
#else
constexpr int kVocabTile = 72;                    // L1-resident tile (multiple of 3, 4, 8) for fused vocab matmul + logSumExp
#endif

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

#ifdef _WIN32
// On Windows desktop keep both compact Q4 models' clean, read-only pages resident during active
// typing (as macOS desktop does, ~109–114 MiB PeakWS while eliminating ~20 ms soft page faults
// on ambiguous sentences) and release them when typing pauses (ReleaseModelPages).
// PROJECTKEY_LAYER_STREAM=1 opts into per-layer streaming for both models (~35–37 MiB PeakWS).
bool LayerStreamActive() {
  static const bool enabled = [] {
    const char* value = std::getenv("PROJECTKEY_LAYER_STREAM");
    return value && value[0] == '1';
  }();
  return enabled;
}
#endif

void SentenceModel::SetWorkerStart(void (*start)(), bool wideBatches) {
  gWideBatches.store(wideBatches);
  gWorkerStart.store(start, std::memory_order_release);
}

void SentenceModel::releasePages() const {
  // The pages stay in the system's file cache, so the next composition maps them back cheaply.
  pages_.release(0, file_.length());
}

void SentenceModel::releaseComposedPages() const {
#ifdef _WIN32
  if (!LayerStreamActive()) return;
#endif
  releasePages();
}

#if PK_USE_APPLE_ACCELERATE
namespace {
// The rows of weight from `from` on, count of them, as floats: what cblas_sgemm reads.
void Widen(const uint16_t* fp16, const int8_t* int8, const uint8_t* q4, const std::vector<float>& scales,
           int cols, int from, int count, float* dst) {
  if (fp16) {
    WidenFp16Row(fp16 + static_cast<size_t>(from) * cols, dst, count * cols);
    return;
  }
  if (q4) {
    const size_t rowBytes = static_cast<size_t>(cols >> 5) * kQ4BlockBytes;
    for (int r = 0; r < count; ++r) {
      DequantizeQ4Row(q4 + static_cast<size_t>(from + r) * rowBytes, cols, dst + static_cast<size_t>(r) * cols);
    }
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

bool SentenceModel::loadQuantized(const uint8_t* base, size_t size, bool q4) {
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
  if (q4 && (embd % 32 != 0)) return false;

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
  auto takeBlockMatrix = [&](int rows, int cols) -> WeightMatrix {
    if (!q4) return takeInt8Matrix(rows, cols);
    WeightMatrix matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    size_t bytes = static_cast<size_t>(rows) * static_cast<size_t>(cols >> 5) * kQ4BlockBytes;
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    matrix.q4 = base + offset;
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
    layer.attnW = takeBlockMatrix(embd, 3 * embd);
    layer.attnB = takeFloatVec(3 * e);
    layer.projW = takeBlockMatrix(embd, embd);
    layer.projB = takeFloatVec(e);
    layer.ln2w = takeFloatVec(e);
    layer.ln2b = takeFloatVec(e);
    layer.fcW = takeBlockMatrix(embd, 4 * embd);
    layer.fcB = takeFloatVec(4 * e);
    layer.fcProjW = takeBlockMatrix(4 * embd, embd);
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
  formatVersion_ = q4 ? 5 : 2;
  flags_ = flags;
  selfNormLogZ_ = selfNormLogZ;
  return true;
}

bool SentenceModel::load(const std::string& path) {
  layers_ = 0;
  formatVersion_ = 0;
  flags_ = 0;
  selfNormLogZ_ = 0.0f;
  bidir_.reset();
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
    loaded = loadQuantized(base, file_.length(), /*q4=*/false);
  } else if (std::memcmp(base, kMagicV3, sizeof(kMagicV3)) == 0) {
    loaded = loadQuantized(base, file_.length(), /*q4=*/true);
  } else if (std::memcmp(base, kMagicPkbm, sizeof(kMagicPkbm)) == 0) {
    loaded = loadPkbm(base, file_.length(), /*q4=*/false);
  } else if (std::memcmp(base, kMagicPkbmV2, sizeof(kMagicPkbmV2)) == 0) {
    loaded = loadPkbm(base, file_.length(), /*q4=*/true);
  }
  if (!loaded) {
    layers_ = 0;
    blocks_.clear();
    bidir_.reset();
    ids_.clear();
    file_.close();
    pages_.close();
    return false;
  }
  if (!isBidirectional()) computeRoot();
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
    if (cpu.avx512) from = MatMulBlockInt8Avx512(x, rows, in, out, int8, bias, y, from, to);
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

void MatMulColsRangeQ4(const float* x, int rows, int in, int out, const uint8_t* q4, const float* bias, float* y,
                       int from, int to) {
  if (from >= to) return;
#if PK_X86_SIMD
  if (X86Features().avx2Fma) {
    MatMulBlockQ4Avx2(x, rows, in, out, q4, bias, y, from, to, Halves());
    return;
  }
#elif PK_ARM_NEON
  MatMulBlockQ4Neon(x, rows, in, out, q4, bias, y, from, to, Halves());
  return;
#endif
  const float* halves = Halves();
  const int groups = out >> 5;
  float row[32];
  for (int col = from; col + 32 <= to; col += 32) {
    const int g = col >> 5;
    for (int b = 0; b < rows; ++b) {
      std::copy_n(bias + col, 32, y + static_cast<size_t>(b) * out + col);
    }
    for (int k = 0; k < in; ++k) {
      const uint8_t* blk = q4 + (static_cast<size_t>(k) * groups + g) * kQ4BlockBytes;
      const float s = halves[Q4ScaleBits(blk)];
      for (int i = 0; i < 16; ++i) {
        const uint8_t byte = blk[2 + i];
        row[i] = s * static_cast<float>(static_cast<int>(byte & 0x0F) - 8);
        row[16 + i] = s * static_cast<float>(static_cast<int>(byte >> 4) - 8);
      }
      for (int b = 0; b < rows; ++b) {
        AddScaled(y + static_cast<size_t>(b) * out + col, row, x[static_cast<size_t>(b) * in + k], 32);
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

std::pair<size_t, size_t> SentenceModel::weightByteRange(const WeightMatrix& w) const {
  const char* p = w.fp16 ? reinterpret_cast<const char*>(w.fp16)
                         : w.q4 ? reinterpret_cast<const char*>(w.q4)
                                : reinterpret_cast<const char*>(w.int8);
  const size_t from = static_cast<size_t>(p - file_.data());
  const size_t bytes = w.fp16 ? static_cast<size_t>(w.rows) * w.cols * sizeof(uint16_t)
                              : w.q4 ? static_cast<size_t>(w.rows) * static_cast<size_t>(w.cols >> 5) * kQ4BlockBytes
                                     : static_cast<size_t>(w.rows) * w.cols * sizeof(int8_t);
  return {from, from + bytes};
}

// The AVX INT8 kernels MatMulColsRange picks take each input already multiplied by its weight row's scale. Doing it
// where the input is produced, before the existing barrier, does it once instead of once per output strip. The other
// kernels scale the weights instead.
void SentenceModel::scaleInput([[maybe_unused]] float* input, [[maybe_unused]] const WeightMatrix& w,
                               [[maybe_unused]] int begin, [[maybe_unused]] int end) {
#if PK_X86_SIMD
  if (w.int8 && X86Features().avx2Fma) {
    for (int i = begin; i < end; ++i) input[i] *= w.scales[i];
  }
#endif
}

void SentenceModel::matMulColsRange(const float* x, int rows, int in, int out, const WeightMatrix& weight,
                                    const std::vector<float>& bias, float* y, int from, int to) {
  if (weight.q4) {
    MatMulColsRangeQ4(x, rows, in, out, weight.q4, bias.data(), y, from, to);
  } else {
    const float* scales = weight.scales.empty() ? nullptr : weight.scales.data();
    MatMulColsRange(x, rows, in, out, weight.fp16, weight.int8, scales, bias.data(), y, from, to);
  }
}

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
        Widen(weight.fp16, weight.int8, weight.q4, weight.scales, out, from, count, w);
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
  Pool::Shared().run(blocks, [&](int block) {
    int from = block * kBlock, to = std::min(out, from + kBlock);
    matMulColsRange(x, rows, in, out, weight, bias, y, from, to);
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
        Widen(weight.fp16, weight.int8, weight.q4, weight.scales, in, fromRow + off, count, w);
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
      const size_t capacity = cache.cancel && cache.cancel->checkpoint ? kPrefixBudget + kPrefixRows : kCacheSize + kRunRows;
      size_t initial = std::max(slots, capacity + static_cast<size_t>(context_));
#if defined(__linux__) || (defined(__APPLE__) && TARGET_OS_OSX)
      // ScratchBuffer is mmap-backed here, so reserving extra virtual capacity costs no physical
      // pages until touched and avoids 2x slab reallocation spikes on ambiguous sentences.
      initial = std::max<size_t>(initial, 512);
#endif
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
  if (buf.x.empty() && cache.cancel && cache.cancel->checkpoint) {
    buf.x.reserve(kPrefixRows * e);
    buf.a.reserve(kPrefixRows * e);
    buf.out.reserve(kPrefixRows * e);
    buf.hidden.reserve(kPrefixRows * 4 * e);
  }
  buf.x.resize(xSize);
  buf.a.resize(xSize);
  buf.out.resize(xSize);
  buf.hidden.resize(static_cast<size_t>(rows) * 4 * e);
  buf.tokRow.resize(static_cast<size_t>(e));
  buf.weights.resize(static_cast<size_t>(context_));
  ScratchBuffer<float>& x = buf.x;
  ScratchBuffer<float>& a = buf.a;
  // QKV is dead before the feed-forward expansion. Attention consumes
  // QKV only, so it can overwrite the normalized input after projection.
  ScratchBuffer<float>& qkv = buf.hidden;
  ScratchBuffer<float>& attended = buf.a;
  ScratchBuffer<float>& out = buf.out;
  ScratchBuffer<float>& hidden = buf.hidden;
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

#if defined(_WIN32)
  // Stream the layers' pages on Windows as the Linux/Apple path does: a layer's pages go back to
  // the system once it has run and the next layer's are prefetched, keeping only the active layer
  // resident instead of the whole weight file. VirtualUnlock only removes pages from the working
  // set without invalidating addresses, so concurrent worker threads stay safe.
  const bool streamLayers = LayerStreamActive();
#endif
#if (!PK_KEEP_COMPOSITION_PAGES && (defined(__linux__) || defined(__APPLE__))) || defined(_WIN32)
  // Both formats store the four matrices in order. Treat them and their small
  // intervening biases/scales as one page range per layer.
  auto layerPages = [&](const Layer& layer, auto use) {
#if defined(_WIN32)
    static const size_t page = [] {
      SYSTEM_INFO info{};
      GetSystemInfo(&info);
      return static_cast<size_t>(info.dwPageSize);
    }();
#else
    static const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
#endif
    const size_t from = weightByteRange(layer.attnW).first & ~(page - 1);
    const size_t to = weightByteRange(layer.fcProjW).second;
    if (from < to && to <= file_.length()) use(from, to - from);
  };
  // The sparse embedding lookups can bring most of the vocabulary into RSS.
  // It isn't needed again until the last layer has left memory.
#if defined(_WIN32)
  if (streamLayers)
#endif
  pages_.release(0, weightByteRange(tokenEmbedding_).second);
#endif

#if PK_USE_APPLE_ACCELERATE
  std::vector<float>& weights = buf.weights;
#if !defined(__aarch64__)
  float* head = tokRow.data();  // token embedding lookup is done; tokRow has embd_ >= headSize floats
#endif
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
#if defined(__aarch64__)
          AddScaledFp16Neon(o, vh, weight, headSize, Halves());
#else
          WidenFp16Row(vh, head, headSize);
          AddScaled(o, head, weight, headSize);
#endif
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
    if (cache.cancel && cache.cancel->isStale()) return false;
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
  std::array<float, kLogitChunk> shifted;
  std::array<float, kLogitChunk> exps;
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

  // Under four rows the extra barriers and the narrower projection strips cost what eight threads would gain.
  const int maxPool = std::min(Pool::Shared().maxThreads(), rows >= 4 && cache.cancel ? kWideThreads : kDefaultThreads);
  const int chunks = rows == 1 && skipSoftmax ? 1 : maxPool;  // per stage, one per thread
  std::array<std::array<double, kRunRows>, kWideThreads> chunkMax{};
  std::array<std::array<double, kRunRows>, kWideThreads> chunkSum{};

#if defined(__linux__) || defined(__APPLE__)
  auto populateLayerPages = [&](const Layer& layer) {
    layerPages(layer, [&](size_t from, size_t length) { pages_.populate(from, length); });
  };
  // Then the next layer's, so that only one layer's pages are in at a time.
  auto releaseLayerPages = [&](const Layer& layer, const Layer* next) {
    layerPages(layer, [&](size_t from, size_t length) { pages_.release(from, length); });
    if (next) populateLayerPages(*next);
    else if (!skipSoftmax) pages_.populate(0, weightByteRange(tokenEmbedding_).second);
  };
#elif defined(_WIN32)
  // PrefetchVirtualMemory brings the next layer's pages into standby/memory before the first touch.
  auto prefetch = [&](size_t from, size_t length) {
    WIN32_MEMORY_RANGE_ENTRY range{const_cast<char*>(file_.data()) + from, length};
    PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
  };
  auto populateLayerPages = [&](const Layer& layer) {
    if (streamLayers) layerPages(layer, prefetch);
  };
  auto releaseLayerPages = [&](const Layer& layer, const Layer* next) {
    if (!streamLayers) return;
    layerPages(layer, [&](size_t from, size_t length) { pages_.release(from, length); });
    if (next) populateLayerPages(*next);
    else if (!skipSoftmax) prefetch(0, weightByteRange(tokenEmbedding_).second);
  };
#else
  auto populateLayerPages = [](const Layer&) {};
  auto releaseLayerPages = [](const Layer&, const Layer*) {};
#endif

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
        scaleInput(a.data() + static_cast<size_t>(r) * e, blocks_[0].attnW, 0, e);
      }
    });

    const int colAlign = blocks_[0].attnW.q4 ? 32 : 16;
    for (int l = 0; l < layers_; l++) {
      const Layer& layer = blocks_[l];
      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(3 * e, c, chunks, colAlign);
        matMulColsRange(a.data(), rows, e, 3 * e, layer.attnW, layer.attnB, qkv.data(), from, to);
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
          scaleInput(attended.data() + static_cast<size_t>(r) * e, layer.projW, h * headSize, (h + 1) * headSize);
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(e, c, chunks, colAlign);
        matMulColsRange(attended.data(), rows, e, e, layer.projW, layer.projB, out.data(), from, to);
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
        for (int r = rFrom; r < rTo; r++) {
          float* xr = x.data() + static_cast<size_t>(r) * e;
          const float* orow = out.data() + static_cast<size_t>(r) * e;
          for (int i = 0; i < e; i++) xr[i] += orow[i];
          LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), a.data() + static_cast<size_t>(r) * e);
          scaleInput(a.data() + static_cast<size_t>(r) * e, layer.fcW, 0, e);
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(4 * e, c, chunks, colAlign);
        matMulColsRange(a.data(), rows, e, 4 * e, layer.fcW, layer.fcB, hidden.data(), from, to);
        // GELU on the columns just written, while they are in this thread's cache.
        if (from < to) {
          for (int r = 0; r < rows; r++) {
            float* row = hidden.data() + static_cast<size_t>(r) * 4 * e;
            GeluRange(row + from, to - from);
            scaleInput(row, layer.fcProjW, from, to);
          }
        }
      });

      stages.run(stage++, chunks, [&](int c) {
        const auto [from, to] = ThreadRange(e, c, chunks, colAlign);
        matMulColsRange(hidden.data(), rows, 4 * e, e, layer.fcProjW, layer.fcProjB, out.data(), from, to);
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
          if (l + 1 < layers_) scaleInput(a.data() + static_cast<size_t>(r) * e, blocks_[l + 1].attnW, 0, e);
        }
        if (c == 0) releaseLayerPages(layer, l + 1 < layers_ ? &blocks_[l + 1] : nullptr);
        if (c == 0 && cache.cancel) stale.store(cache.cancel->isStale(), std::memory_order_relaxed);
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
  if (!isLoaded() || isBidirectional() || sentences.empty()) return result;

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
    const size_t limit = cache.cancel && cache.cancel->checkpoint ? kPrefixBudget : kCacheSize + kCacheSlack;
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
#if defined(__linux__)
    releasePages();
#endif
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
      if (!ephemeral && cache.cancel && cache.cancel->checkpoint) {
        cache.cancel->checkpoint(cache.cancel->owner, cache.cancel->generation);
      }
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
        if (batch.size() == (cache.cancel && cache.cancel->checkpoint ? kPrefixRows : kRunRows)) flush(k);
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
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
#if defined(_WIN32)
  if (LayerStreamActive())
#endif
  releasePages();  // the token rows, which the layers' pages have gone before (run)
#endif
#endif
  return result;
}

double SentenceModel::log10Next(const std::vector<uint32_t>& sentence, size_t length, uint32_t token, Cache& cache) const {
  if (!isLoaded() || isBidirectional()) return std::nan("");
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
  if (!isLoaded() || isBidirectional() || (flags_ & kFlagSelfNormalized)) return std::numeric_limits<double>::infinity();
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

bool SentenceModel::loadPkbm(const uint8_t* base, size_t size, bool q4) {
  size_t offset = sizeof(kMagicPkbm);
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
  if (!ValidateDimensions(vocab, layers, heads, embd, context)) return false;
  if (q4 && (embd % 32 != 0)) return false;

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
  auto takeBlockMatrix = [&](int rows, int cols) -> WeightMatrix {
    if (!q4) return takeInt8Matrix(rows, cols);
    WeightMatrix matrix;
    matrix.rows = rows;
    matrix.cols = cols;
    size_t bytes = static_cast<size_t>(rows) * static_cast<size_t>(cols >> 5) * kQ4BlockBytes;
    if (!ok || bytes > size - offset) {
      ok = false;
      return {};
    }
    matrix.q4 = base + offset;
    offset += bytes;
    return matrix;
  };

  size_t e = static_cast<size_t>(embd);
  auto head = std::make_unique<BidirectionalHead>();
  tokenEmbedding_ = takeInt8Matrix(vocab, embd);
  // Keep position embeddings directly in the mapped file instead of copying context*embd floats to heap.
  positionEmbedding_.clear();
  {
    const size_t posBytes = static_cast<size_t>(context) * e * sizeof(float);
    if (!ok || posBytes > size - offset) {
      ok = false;
    } else {
      head->posEmbBytes = base + offset;
      offset += posBytes;
    }
  }
  head->embLnW = takeFloatVec(e);
  head->embLnB = takeFloatVec(e);
  blocks_.clear();
  blocks_.reserve(static_cast<size_t>(layers));
  for (int l = 0; l < layers && ok; ++l) {
    Layer layer;
    layer.attnW = takeBlockMatrix(embd, 3 * embd);
    layer.attnB = takeFloatVec(3 * e);
    layer.projW = takeBlockMatrix(embd, embd);
    layer.projB = takeFloatVec(e);
    layer.ln1w = takeFloatVec(e);
    layer.ln1b = takeFloatVec(e);
    layer.fcW = takeBlockMatrix(embd, 4 * embd);
    layer.fcB = takeFloatVec(4 * e);
    layer.fcProjW = takeBlockMatrix(4 * embd, embd);
    layer.fcProjB = takeFloatVec(e);
    layer.ln2w = takeFloatVec(e);
    layer.ln2b = takeFloatVec(e);
    blocks_.push_back(std::move(layer));
  }
  head->headW = takeBlockMatrix(embd, embd);
  head->headB = takeFloatVec(e);
  head->headLnW = takeFloatVec(e);
  head->headLnB = takeFloatVec(e);
  head->outB = takeFloatVec(static_cast<size_t>(vocab));
  if (!ok) return false;

  bidir_ = std::move(head);
  indexTokens(codePoints);
  vocab_ = vocab;
  heads_ = heads;
  embd_ = embd;
  context_ = context;
  layers_ = layers;
  formatVersion_ = q4 ? 4 : 3;
  flags_ = kFlagBidirectional;
  selfNormLogZ_ = 0.0f;
  return true;
}

std::vector<std::vector<double>> SentenceModel::scoreMaskedQueries(
    const std::vector<std::vector<uint32_t>>& seqs,
    const std::vector<int>& maskPos,
    const std::vector<std::vector<uint32_t>>& targetTokens,
    const CancelToken* cancel,
    bool normalize,
    Cache::Scratch* externalScratch) const {
  std::vector<std::vector<double>> results(seqs.size());
  if (maskPos.size() != seqs.size() || targetTokens.size() != seqs.size()) return results;
  for (size_t i = 0; i < seqs.size(); ++i) results[i].assign(targetTokens[i].size(), 0.0);
  if (!isLoaded() || !bidir_ || seqs.empty()) return results;

  const int e = embd_, headSize = e / heads_;
  const float invSqrtHead = 1.0f / std::sqrt(static_cast<float>(headSize));
  const double invLn10 = 1.0 / std::log(10.0);
  const BidirectionalHead& head = *bidir_;

#if defined(_WIN32)
  const bool streamLayers = LayerStreamActive();
#endif
#if (!PK_KEEP_COMPOSITION_PAGES && (defined(__linux__) || defined(__APPLE__))) || defined(_WIN32)
  auto pageSize = []() -> size_t {
#if defined(_WIN32)
    static const size_t page = [] {
      SYSTEM_INFO info{};
      GetSystemInfo(&info);
      return static_cast<size_t>(info.dwPageSize);
    }();
    return page;
#else
    static const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    return page;
#endif
  };
  auto releaseRange = [&](size_t from, size_t to) {
    const size_t page = pageSize();
    // Round inward so an adjacent matrix sharing a boundary page is not needlessly evicted.
    const size_t alignedFrom = (from + page - 1) & ~(page - 1);
    const size_t alignedTo = std::min(to, file_.length()) & ~(page - 1);
    if (alignedFrom < alignedTo) pages_.release(alignedFrom, alignedTo - alignedFrom);
  };
  auto populateRange = [&](size_t from, size_t to) {
    const size_t page = pageSize();
    const size_t alignedFrom = from & ~(page - 1);
    const size_t clampedTo = std::min(to, file_.length());
    if (alignedFrom >= clampedTo) return;
#if defined(_WIN32)
    if (!streamLayers) return;
    WIN32_MEMORY_RANGE_ENTRY range{const_cast<char*>(file_.data()) + alignedFrom, clampedTo - alignedFrom};
    PrefetchVirtualMemory(GetCurrentProcess(), 1, &range, 0);
#elif !PK_KEEP_COMPOSITION_PAGES
    pages_.populate(alignedFrom, clampedTo - alignedFrom);
#endif
  };
  auto releaseMatrix = [&](const WeightMatrix& first, const WeightMatrix& last) {
#if defined(_WIN32)
    if (!streamLayers) return;
#endif
    releaseRange(weightByteRange(first).first, weightByteRange(last).second);
  };
  auto populateMatrix = [&](const WeightMatrix& first, const WeightMatrix& last) {
    populateRange(weightByteRange(first).first, weightByteRange(last).second);
  };
  struct PageReleaseGuard {
    const SentenceModel& model;
    bool active;
    ~PageReleaseGuard() {
      if (active) model.releasePages();
    }
  } pageGuard{
      *this,
#if defined(_WIN32)
      streamLayers
#else
      true
#endif
  };
#else
  [[maybe_unused]] auto releaseMatrix = [](const WeightMatrix&, const WeightMatrix&) {};
  [[maybe_unused]] auto populateMatrix = [](const WeightMatrix&, const WeightMatrix&) {};
  [[maybe_unused]] auto releaseRange = [](size_t, size_t) {};
  [[maybe_unused]] auto populateRange = [](size_t, size_t) {};
#endif

  // Bound peak activation buffers (x + a + out + hidden <= ~3.3 MiB for 160 rows at embd=768)
  // while keeping multi-candidate long sentences within 1-2 sweeps to stay well inside settleRefine's deadline.
  constexpr size_t kChunkSeqs = 16;
  constexpr int kMaxChunkRows = 160;
  [[maybe_unused]] constexpr int kVocabSlices = 3;
  Cache::Scratch localScratch;
  Cache::Scratch& buf = externalScratch ? *externalScratch : localScratch;
  buf.tokRow.resize(static_cast<size_t>(e));
  buf.posRow.resize(static_cast<size_t>(e));
  std::vector<float>& tokRow = buf.tokRow;
  std::vector<float>& posRow = buf.posRow;
  ScratchBuffer<float>& x = buf.x;
  ScratchBuffer<float>& a = buf.a;
  ScratchBuffer<float>& out = buf.out;
  ScratchBuffer<float>& hidden = buf.hidden;
  ScratchBuffer<float>& maskedA = buf.maskedA;
#if PK_USE_APPLE_ACCELERATE
  const size_t tileFloats =
      std::max(static_cast<size_t>(4) * e, std::min(static_cast<size_t>(4) * e * e, kAccelerateTileFloats));
  buf.widened.resize(tileFloats);
  ScratchBuffer<float>& widened = buf.widened;
  ScratchBuffer<float>& all = buf.all;
  buf.weights.resize(static_cast<size_t>(context_));
  std::vector<float>& weights = buf.weights;
  buf.headIn.resize(kChunkSeqs * static_cast<size_t>(e));
  buf.headOut.resize(kChunkSeqs * static_cast<size_t>(e));
  std::vector<float>& maskedIn = buf.headIn;
  std::vector<float>& maskedOut = buf.headOut;
#else
  buf.headIn.resize(kChunkSeqs * static_cast<size_t>(e));
  buf.headOut.resize(kChunkSeqs * static_cast<size_t>(e));
  std::vector<float>& headInBatch = buf.headIn;
  std::vector<float>& headOutBatch = buf.headOut;
#endif

  for (size_t chunkStart = 0; chunkStart < seqs.size();) {
    if (cancel) {
      if (cancel->isStale()) throw Cancelled{};
      if (cancel->isBidirExpired()) throw BidirTimeout{};
    }
    std::array<int, kChunkSeqs> seqStart{}, seqLen{}, mRow{};
    size_t B = 0;
    int totalRows = 0;
    while (chunkStart + B < seqs.size() && B < kChunkSeqs) {
      const int len = static_cast<int>(std::min(seqs[chunkStart + B].size(), static_cast<size_t>(context_)));
      if (B > 0 && totalRows + len > kMaxChunkRows) break;
      seqStart[B] = totalRows;
      seqLen[B] = len;
      mRow[B] = totalRows + std::clamp(maskPos[chunkStart + B], 0, std::max(0, len - 1));
      totalRows += len;
      ++B;
    }
    if (totalRows == 0) {
      chunkStart += B;
      continue;
    }

    x.resize(static_cast<size_t>(totalRows) * e);
    a.resize(static_cast<size_t>(totalRows) * e);
    out.resize(static_cast<size_t>(totalRows) * e);
    hidden.resize(static_cast<size_t>(totalRows) * 4 * e);
    maskedA.resize(B * e);
    float* qkv = hidden.data();
    float* attended = a.data();

    std::vector<int> rowSeq(static_cast<size_t>(totalRows));
    for (size_t b = 0; b < B; ++b) {
      const auto& s = seqs[chunkStart + b];
      for (int t = 0; t < seqLen[b]; ++t) {
        const int r = seqStart[b] + t;
        rowSeq[r] = static_cast<int>(b);
        const uint32_t tok = s[t] < static_cast<uint32_t>(vocab_) ? s[t] : kUnknownToken;
        DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(tok) * e, tokenEmbedding_.scales[tok],
                          tokRow.data(), e);
        // As bytes: the file does not align its floats.
        std::copy_n(head.posEmbBytes + static_cast<size_t>(t) * e * sizeof(float), static_cast<size_t>(e) * sizeof(float),
                    reinterpret_cast<uint8_t*>(posRow.data()));
        float* dst = x.data() + static_cast<size_t>(r) * e;
        for (int i = 0; i < e; ++i) dst[i] = tokRow[i] + posRow[i];
      }
    }
#if (!PK_KEEP_COMPOSITION_PAGES && (defined(__linux__) || defined(__APPLE__))) || defined(_WIN32)
#if defined(_WIN32)
    if (streamLayers)
#endif
    pages_.release(0, weightByteRange(blocks_[0].attnW).first);
#endif

#if PK_USE_APPLE_ACCELERATE
    for (int r = 0; r < totalRows; ++r) {
      float* xr = x.data() + static_cast<size_t>(r) * e;
      LayerNormRow(xr, e, head.embLnW.data(), head.embLnB.data(), xr, 1e-12f);
    }
    auto applyGelu = [&](float* values, size_t count) {
      for (size_t offset = 0; offset < count; offset += widened.size()) {
        const int hCount = static_cast<int>(std::min(widened.size(), count - offset));
        float* slice = values + offset;
        for (int i = 0; i < hCount; ++i) {
          float v = slice[i];
          widened[i] = kGeluSqrt2OverPi * (v + kGeluCoeff * v * v * v);
        }
        vvtanhf(widened.data(), widened.data(), &hCount);
        for (int i = 0; i < hCount; ++i) slice[i] = 0.5f * slice[i] * (1.0f + widened[i]);
      }
    };
    for (int l = 0; l < layers_; ++l) {
      const Layer& layer = blocks_[l];
      // Only the masked rows are read after the last layer: past its keys and values, compute just those.
      const bool last = l + 1 == layers_;
      const int rows = last ? static_cast<int>(B) : totalRows;
      auto rowAt = [&](int i) { return last ? mRow[i] : i; };
      matMul(x.data(), totalRows, layer.attnW, layer.attnB, qkv, &widened);
      for (int i = 0; i < rows; ++i) {
        const int r = rowAt(i);
        const int b = rowSeq[r];
        const int s0 = seqStart[b];
        const int len = seqLen[b];
        for (int h = 0; h < heads_; ++h) {
          const float* qh = qkv + static_cast<size_t>(r) * 3 * e + static_cast<size_t>(h) * headSize;
          float most = -std::numeric_limits<float>::infinity();
          for (int k = 0; k < len; ++k) {
            const float* kh = qkv + static_cast<size_t>(s0 + k) * 3 * e + e + static_cast<size_t>(h) * headSize;
            float score = DotProduct(qh, kh, headSize) * invSqrtHead;
            weights[k] = score;
            most = std::max(most, score);
          }
          float sum = 0.0f;
          for (int k = 0; k < len; ++k) sum += weights[k] = std::exp(weights[k] - most);
          const float invSum = 1.0f / sum;
          float* o = attended + static_cast<size_t>(i) * e + static_cast<size_t>(h) * headSize;
          std::fill(o, o + headSize, 0.0f);
          for (int k = 0; k < len; ++k) {
            const float* vh = qkv + static_cast<size_t>(s0 + k) * 3 * e + 2 * e + static_cast<size_t>(h) * headSize;
            AddScaled(o, vh, weights[k] * invSum, headSize);
          }
        }
      }
      matMul(attended, rows, layer.projW, layer.projB, out.data(), &widened);
#if !PK_KEEP_COMPOSITION_PAGES
      releaseMatrix(layer.attnW, layer.projW);
#endif
      for (int r = 0; r < rows; ++r) {
        float* xr = x.data() + static_cast<size_t>(rowAt(r)) * e;
        float* ar = a.data() + static_cast<size_t>(r) * e;
        const float* orow = out.data() + static_cast<size_t>(r) * e;
        for (int i = 0; i < e; ++i) xr[i] += orow[i];
        LayerNormRow(xr, e, layer.ln1w.data(), layer.ln1b.data(), xr, 1e-12f);
        if (last) std::copy_n(xr, e, ar);
      }
      matMul(last ? a.data() : x.data(), rows, layer.fcW, layer.fcB, hidden.data(), &widened);
#if !PK_KEEP_COMPOSITION_PAGES
      releaseMatrix(layer.fcW, layer.fcW);
#endif
      applyGelu(hidden.data(), static_cast<size_t>(rows) * 4 * e);
      matMul(hidden.data(), rows, layer.fcProjW, layer.fcProjB, out.data(), &widened);
      if (!last) {
        for (int r = 0; r < totalRows; ++r) {
          float* xr = x.data() + static_cast<size_t>(r) * e;
          const float* orow = out.data() + static_cast<size_t>(r) * e;
          for (int i = 0; i < e; ++i) xr[i] += orow[i];
          LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), xr, 1e-12f);
        }
      } else {
        for (size_t b = 0; b < B; ++b) {
          float* xr = x.data() + static_cast<size_t>(mRow[b]) * e;
          const float* orow = out.data() + b * static_cast<size_t>(e);
          for (int i = 0; i < e; ++i) xr[i] += orow[i];
          LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), maskedIn.data() + b * e, 1e-12f);
        }
        matMul(maskedIn.data(), static_cast<int>(B), head.headW, head.headB, maskedOut.data(), &widened);
        applyGelu(maskedOut.data(), B * static_cast<size_t>(e));
        for (size_t b = 0; b < B; ++b) {
          LayerNormRow(maskedOut.data() + b * e, e, head.headLnW.data(), head.headLnB.data(),
                       maskedA.data() + b * e, 1e-12f);
        }
      }
#if !PK_KEEP_COMPOSITION_PAGES
      releaseMatrix(layer.fcProjW, layer.fcProjW);
#endif
      if (cancel) {
        if (cancel->isStale()) throw Cancelled{};
        if (cancel->isBidirExpired()) throw BidirTimeout{};
      }
    }

    std::array<double, kChunkSeqs> rowMax{};
    std::array<double, kChunkSeqs> rowSum{};
    rowMax.fill(-std::numeric_limits<double>::infinity());
    if (normalize) {
      const int logitChunk = std::min(vocab_, kLogitChunk);
      const size_t logitsSize = B * static_cast<size_t>(logitChunk);
      if (logitsSize > hidden.size()) all.resize(logitsSize);
      float* logitsBuf = logitsSize <= hidden.size() ? hidden.data() : all.data();
      std::array<float, kLogitChunk> shifted;
      std::array<float, kLogitChunk> exps;
      for (int from = 0; from < vocab_; from += logitChunk) {
        const int count = std::min(logitChunk, vocab_ - from);
        matMulTransposedSlice(maskedA.data(), static_cast<int>(B), tokenEmbedding_, from, count, logitsBuf, &widened);
        for (size_t b = 0; b < B; ++b) {
          float* logits = logitsBuf + b * static_cast<size_t>(count);
          vDSP_vadd(logits, 1, head.outB.data() + from, 1, logits, 1, static_cast<vDSP_Length>(count));
          float most = 0.0f;
          vDSP_maxv(logits, 1, &most, static_cast<vDSP_Length>(count));
          float negMost = -most;
          vDSP_vsadd(logits, 1, &negMost, shifted.data(), 1, static_cast<vDSP_Length>(count));
          vvexpf(exps.data(), shifted.data(), &count);
          float sum = 0.0f;
          vDSP_sve(exps.data(), 1, &sum, static_cast<vDSP_Length>(count));
          MergeLogSumExp(rowMax[b], rowSum[b], static_cast<double>(most), static_cast<double>(sum));
        }
      }
    }
    for (size_t b = 0; b < B; ++b) {
      const double logSum = normalize ? (rowMax[b] + std::log(rowSum[b])) : 0.0;
      const float* h = maskedA.data() + b * e;
      const auto& tgts = targetTokens[chunkStart + b];
      for (size_t k = 0; k < tgts.size(); ++k) {
        const uint32_t tok = tgts[k] < static_cast<uint32_t>(vocab_) ? tgts[k] : kUnknownToken;
        DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(tok) * e, tokenEmbedding_.scales[tok],
                          tokRow.data(), e);
        const double bias = static_cast<double>(head.outB[tok]);
        results[chunkStart + b][k] = (static_cast<double>(DotProduct(h, tokRow.data(), e)) + bias - logSum) * invLn10;
      }
    }
#else
    const int maxPool =
        std::min(Pool::Shared().maxThreads(), cancel ? kWideThreads : kDefaultThreads);
    const int chunks = totalRows <= 1 ? 1 : maxPool;
    std::array<std::array<double, kChunkSeqs>, kWideThreads> chunkMax{};
    std::array<std::array<double, kChunkSeqs>, kWideThreads> chunkSum{};
    for (auto& arr : chunkMax) arr.fill(-std::numeric_limits<double>::infinity());

    const bool isQ4 = blocks_[0].attnW.q4 != nullptr;
    constexpr int kStagesPerLayer = 7;
    const int vocabStages = normalize ? kVocabSlices : 0;
    BurstStages stages(1 + layers_ * kStagesPerLayer + vocabStages);
    std::atomic<bool> stale{false};
    std::atomic<bool> timedOut{false};
    const size_t tokEmbBase =
        static_cast<size_t>(reinterpret_cast<const char*>(tokenEmbedding_.int8) - file_.data());
    Pool::Shared().runBurst(chunks, [&] {
      int stage = 0;
      std::vector<float> localWeights(static_cast<size_t>(context_));

      stages.run(stage++, chunks, [&](int c) {
        if (c == 0) {
          if (isQ4) populateMatrix(blocks_[0].attnW, blocks_[0].fcProjW);
          else populateMatrix(blocks_[0].attnW, blocks_[0].projW);
        }
        const auto [rFrom, rTo] = ThreadRange(totalRows, c, chunks, 1);
        for (int r = rFrom; r < rTo; ++r) {
          float* xr = x.data() + static_cast<size_t>(r) * e;
          float* ar = a.data() + static_cast<size_t>(r) * e;
          LayerNormRow(xr, e, head.embLnW.data(), head.embLnB.data(), xr, 1e-12f);
          std::copy_n(xr, e, ar);
          scaleInput(ar, blocks_[0].attnW, 0, e);
        }
      });

      const int colAlign = isQ4 ? 32 : 16;
      for (int l = 0; l < layers_; ++l) {
        const Layer& layer = blocks_[l];
        // Only the masked rows are read after the last layer: past its keys and values, it computes just those,
        // row i of a, out and hidden being the i-th masked one.
        const bool last = l + 1 == layers_;
        const int rows = last ? static_cast<int>(B) : totalRows;
        auto rowAt = [&](int i) { return last ? mRow[i] : i; };
        stages.run(stage++, chunks, [&](int c) {
          const auto [from, to] = ThreadRange(3 * e, c, chunks, colAlign);
          matMulColsRange(a.data(), totalRows, e, 3 * e, layer.attnW, layer.attnB, qkv, from, to);
        });

        // Full bidirectional multi-head self-attention within each sequence [seqStart[b], seqStart[b]+seqLen[b]).
        stages.run(stage++, chunks, [&](int c) {
          const auto [from, to] = ThreadRange(rows * heads_, c, chunks, 1);
          for (int item = from; item < to; ++item) {
            const int i = item / heads_;
            const int r = rowAt(i);
            const int h = item % heads_;
            const int b = rowSeq[r];
            const int s0 = seqStart[b];
            const int len = seqLen[b];
            const float* qh = qkv + static_cast<size_t>(r) * 3 * e + static_cast<size_t>(h) * headSize;
            float most = -std::numeric_limits<float>::infinity();
            for (int k = 0; k < len; ++k) {
              const float* kh = qkv + static_cast<size_t>(s0 + k) * 3 * e + e + static_cast<size_t>(h) * headSize;
              float score = DotProduct(qh, kh, headSize) * invSqrtHead;
              localWeights[k] = score;
              most = std::max(most, score);
            }
            float sum = 0.0f;
            for (int k = 0; k < len; ++k) sum += localWeights[k] = std::exp(localWeights[k] - most);
            const float invSum = 1.0f / sum;
            float* o = attended + static_cast<size_t>(i) * e + static_cast<size_t>(h) * headSize;
            std::fill(o, o + headSize, 0.0f);
            for (int k = 0; k < len; ++k) {
              const float* vh = qkv + static_cast<size_t>(s0 + k) * 3 * e + 2 * e + static_cast<size_t>(h) * headSize;
              AddScaled(o, vh, localWeights[k] * invSum, headSize);
            }
            scaleInput(attended + static_cast<size_t>(i) * e, layer.projW, h * headSize, (h + 1) * headSize);
          }
        });

        stages.run(stage++, chunks, [&](int c) {
          const auto [from, to] = ThreadRange(e, c, chunks, colAlign);
          matMulColsRange(attended, rows, e, e, layer.projW, layer.projB, out.data(), from, to);
        });

        stages.run(stage++, chunks, [&](int c) {
          if (c == 0 && !isQ4) {
            releaseMatrix(layer.attnW, layer.projW);
            populateMatrix(layer.fcW, layer.fcW);
          }
          const auto [rFrom, rTo] = ThreadRange(rows, c, chunks, 1);
          for (int r = rFrom; r < rTo; ++r) {
            float* xr = x.data() + static_cast<size_t>(rowAt(r)) * e;
            float* ar = a.data() + static_cast<size_t>(r) * e;
            const float* orow = out.data() + static_cast<size_t>(r) * e;
            for (int i = 0; i < e; ++i) xr[i] += orow[i];
            LayerNormRow(xr, e, layer.ln1w.data(), layer.ln1b.data(), xr, 1e-12f);
            std::copy_n(xr, e, ar);
            scaleInput(ar, layer.fcW, 0, e);
          }
        });

        stages.run(stage++, chunks, [&](int c) {
          const auto [from, to] = ThreadRange(4 * e, c, chunks, colAlign);
          matMulColsRange(a.data(), rows, e, 4 * e, layer.fcW, layer.fcB, hidden.data(), from, to);
          if (from < to) {
            for (int r = 0; r < rows; ++r) {
              float* row = hidden.data() + static_cast<size_t>(r) * 4 * e;
              GeluRange(row + from, to - from);
              scaleInput(row, layer.fcProjW, from, to);
            }
          }
        });

        stages.run(stage++, chunks, [&](int c) {
          if (c == 0 && !isQ4) {
            releaseMatrix(layer.fcW, layer.fcW);
            populateMatrix(layer.fcProjW, layer.fcProjW);
          }
          const auto [from, to] = ThreadRange(e, c, chunks, colAlign);
          matMulColsRange(hidden.data(), rows, 4 * e, e, layer.fcProjW, layer.fcProjB, out.data(), from, to);
        });

        stages.run(stage++, chunks, [&](int c) {
          if (!last) {
            const auto [rFrom, rTo] = ThreadRange(totalRows, c, chunks, 1);
            for (int r = rFrom; r < rTo; ++r) {
              float* xr = x.data() + static_cast<size_t>(r) * e;
              float* ar = a.data() + static_cast<size_t>(r) * e;
              const float* orow = out.data() + static_cast<size_t>(r) * e;
              for (int i = 0; i < e; ++i) xr[i] += orow[i];
              LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), xr, 1e-12f);
              std::copy_n(xr, e, ar);
              scaleInput(ar, blocks_[l + 1].attnW, 0, e);
            }
            if (c == 0) {
              if (isQ4) {
                releaseMatrix(layer.attnW, layer.fcProjW);
                populateMatrix(blocks_[l + 1].attnW, blocks_[l + 1].fcProjW);
              } else {
                releaseMatrix(layer.fcProjW, layer.fcProjW);
                populateMatrix(blocks_[l + 1].attnW, blocks_[l + 1].projW);
              }
            }
          } else if (c == 0) {
            if (isQ4) releaseMatrix(layer.attnW, layer.fcProjW);
            else releaseMatrix(layer.fcProjW, layer.fcProjW);
            populateMatrix(head.headW, head.headW);
            // Final layer: batch the B masked rows through the BERT MLM transform together.
            for (size_t b = 0; b < B; ++b) {
              float* xr = x.data() + static_cast<size_t>(mRow[b]) * e;
              const float* orow = out.data() + b * static_cast<size_t>(e);
              for (int i = 0; i < e; ++i) xr[i] += orow[i];
              float* hi = headInBatch.data() + b * static_cast<size_t>(e);
              LayerNormRow(xr, e, layer.ln2w.data(), layer.ln2b.data(), hi, 1e-12f);
              scaleInput(hi, head.headW, 0, e);
            }
            matMulColsRange(headInBatch.data(), static_cast<int>(B), e, e, head.headW, head.headB,
                            headOutBatch.data(), 0, e);
            for (size_t b = 0; b < B; ++b) {
              float* ho = headOutBatch.data() + b * static_cast<size_t>(e);
              GeluRange(ho, e);
              LayerNormRow(ho, e, head.headLnW.data(), head.headLnB.data(), maskedA.data() + b * e, 1e-12f);
            }
            releaseMatrix(head.headW, head.headW);
            if (normalize) {
              const int slice0End = std::min(vocab_, (vocab_ + kVocabSlices - 1) / kVocabSlices);
              populateRange(tokEmbBase, tokEmbBase + static_cast<size_t>(slice0End) * e);
            }
          }
          if (c == 0 && cancel) {
            if (cancel->isStale()) stale.store(true, std::memory_order_relaxed);
            else if (cancel->isBidirExpired()) timedOut.store(true, std::memory_order_relaxed);
          }
        });
        if (stale.load(std::memory_order_relaxed) || timedOut.load(std::memory_order_relaxed)) return;
      }

      // Stream tokenEmbedding in kVocabSlices slices (~2.1 MiB each) only when logSumExp is needed.
      for (int s = 0; s < vocabStages; ++s) {
        const int sliceBegin = (vocab_ * s) / kVocabSlices;
        const int sliceEnd = (vocab_ * (s + 1)) / kVocabSlices;
        const int sliceLen = sliceEnd - sliceBegin;
        stages.run(stage++, chunks, [&](int c) {
          if (sliceLen > 0) {
            const auto [relFrom, relTo] = ThreadRange(sliceLen, c, chunks, 8);
            const int vFrom = sliceBegin + relFrom;
            const int vTo = sliceBegin + relTo;
            float tileLogits[kChunkSeqs * kVocabTile];
            for (int off = vFrom; off < vTo; off += kVocabTile) {
              const int count = std::min(kVocabTile, vTo - off);
              const int8_t* int8Slice = tokenEmbedding_.int8 + static_cast<size_t>(off) * e;
              const float* scalesSlice = tokenEmbedding_.scales.data() + off;
              MatMulTransposedRange(maskedA.data(), static_cast<int>(B), e, count, nullptr, int8Slice, scalesSlice,
                                    tileLogits, 0, count);
              for (size_t b = 0; b < B; ++b) {
                float* logits = tileLogits + b * count;
                for (int v = 0; v < count; ++v) logits[v] += head.outB[off + v];
                float most = logits[0];
                for (int v = 1; v < count; ++v) most = std::max(most, logits[v]);
                double sum = SumExpNeg(logits, most, count);
                MergeLogSumExp(chunkMax[c][b], chunkSum[c][b], static_cast<double>(most), sum);
              }
            }
          }
          if (c == 0) {
            if (s > 0) {
              const int prevBegin = (vocab_ * (s - 1)) / kVocabSlices;
              const int prevEnd = (vocab_ * s) / kVocabSlices;
#if defined(_WIN32)
              if (streamLayers)
#endif
              releaseRange(tokEmbBase + static_cast<size_t>(prevBegin) * e,
                           tokEmbBase + static_cast<size_t>(prevEnd) * e);
            }
            if (s + 1 < kVocabSlices) {
              const int nextBegin = (vocab_ * (s + 1)) / kVocabSlices;
              const int nextEnd = (vocab_ * (s + 2)) / kVocabSlices;
              populateRange(tokEmbBase + static_cast<size_t>(nextBegin) * e,
                            tokEmbBase + static_cast<size_t>(nextEnd) * e);
            }
          }
        });
      }
    });
    if (stale.load(std::memory_order_relaxed)) throw Cancelled{};
    if (timedOut.load(std::memory_order_relaxed)) throw BidirTimeout{};

    for (size_t b = 0; b < B; ++b) {
      double logSum = 0.0;
      if (normalize) {
        double rowMax = -std::numeric_limits<double>::infinity();
        double rowSum = 0.0;
        for (int c = 0; c < chunks; ++c) {
          if (chunkSum[c][b] > 0.0) MergeLogSumExp(rowMax, rowSum, chunkMax[c][b], chunkSum[c][b]);
        }
        logSum = rowMax + std::log(rowSum);
      }
      const float* h = maskedA.data() + b * e;
      const auto& tgts = targetTokens[chunkStart + b];
      for (size_t k = 0; k < tgts.size(); ++k) {
        const uint32_t tok = tgts[k] < static_cast<uint32_t>(vocab_) ? tgts[k] : kUnknownToken;
        DequantizeInt8Row(tokenEmbedding_.int8 + static_cast<size_t>(tok) * e, tokenEmbedding_.scales[tok],
                          tokRow.data(), e);
        const double bias = static_cast<double>(head.outB[tok]);
        results[chunkStart + b][k] = (static_cast<double>(DotProduct(h, tokRow.data(), e)) + bias - logSum) * invLn10;
      }
    }
#endif
    chunkStart += B;
  }
  return results;
}

}  // namespace ProjectKey
