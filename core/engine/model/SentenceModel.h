// A small character-level GPT-2 (tools/lm-trainer) that scores whole sentences, so the
// composer can rerank its best paths by how the sentence reads as a whole rather than by the
// two words before each word. Supports FP16 (PKSM0001), per-row symmetric INT8 (PKSM0002),
// and Group-32 symmetric INT4 (PKSM0003) read-only memory-mapped weights, with Apple Accelerate
// on macOS/iOS and a multithreaded blocked SIMD-friendly path elsewhere.
#pragma once

#include "common/ScratchBuffer.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/FileReads.h"
#include "MemoryMappedFile.h"

#ifdef __APPLE__
#include <TargetConditionals.h>
#endif

namespace ProjectKey {

// A rerank run in the background (RefineCoordinator) goes stale once a newer one starts: the model then stops it
// before its next batch, or after any layer, by throwing Cancelled.
struct CancelToken {
  const std::atomic<uint64_t>* active = nullptr;
  uint64_t generation = 0;
  void* owner = nullptr;
  void (*checkpoint)(void*, uint64_t) = nullptr;
  const std::atomic<int64_t>* bidirDeadlineNs = nullptr;
  bool isStale() const { return active && active->load(std::memory_order_acquire) != generation; }
  bool isBidirExpired() const {
    if (!bidirDeadlineNs) return false;
    const int64_t limitNs = bidirDeadlineNs->load(std::memory_order_acquire);
    if (limitNs <= 0) return false;
    const auto nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count();
    return static_cast<int64_t>(nowNs) >= limitNs;
  }
};
struct Cancelled {};
struct BidirTimeout {};

#ifdef _WIN32
// Whether sentence models (causal and bidirectional) stream layer pages on Windows (see
// SentenceModel::run / scoreMaskedQueries); off by default now that the compact dual-Q4
// models stay resident during active typing (~109–114 MiB PeakWS, as on macOS desktop,
// released when idle via ReleaseModelPages). PROJECTKEY_LAYER_STREAM=1 enables streaming for
// both models (~35–37 MiB PeakWS); PROJECTKEY_LAYER_STREAM=0 explicitly disables streaming.
bool LayerStreamActive();
#endif

class SentenceModel {
 public:
  SentenceModel() = default;
  SentenceModel(const SentenceModel&) = delete;
  SentenceModel& operator=(const SentenceModel&) = delete;

  // File layout: tools/lm-trainer/export.py (PKSM0001 FP16, PKSM0002 per-row INT8,
  // PKSM0003 Group-32 INT4), plus bidirectional masked LM weights (PKBM0001 INT8,
  // PKBM0002 Group-32 INT4).
  static constexpr uint32_t kFlagSelfNormalized = 1u << 1;
  static constexpr uint32_t kFlagBidirectional = 1u << 2;
  // [CLS] and [SEP], which tools/lm-trainer/prepare.py puts around each sentence, [UNK] for rare characters,
  // and [MASK] for bidirectional masked scoring.
  static constexpr uint32_t kStartToken = 2, kEndToken = 3, kUnknownToken = 1, kMaskToken = 4;

  bool load(const std::string& path);
  bool isLoaded() const { return layers_ > 0; }
  bool isBidirectional() const { return bidir_ != nullptr; }
  int context() const { return context_; }
  uint32_t formatVersion() const { return formatVersion_; }
  uint32_t flags() const { return flags_; }
  // Advises the OS to drop read-only mapped weight pages between compositions.
  void releasePages() const;
  // The same as a composition ends, except on Windows, which keeps them for the next one: mapping them back took most
  // of a sentence's first passes. They go once typing pauses (ReleaseModelPages).
  void releaseComposedPages() const;
  // Called on each thread of the pool the matrix products share, as it starts, so that a platform can
  // schedule them like the thread that waits on them. Set it before the first call to a model.
  // Background batches can use eight physical cores when available.
  static void SetWorkerStart(void (*start)(), bool wideBatches = false);

  std::optional<uint32_t> tokenId(uint32_t codePoint) const;
  // Token ids for Han characters, or nullopt when one is outside the vocabulary.
  std::optional<std::vector<uint32_t>> encode(const std::vector<uint32_t>& codePoints) const;

  // Per calling thread, for replay tools. A batch can contain many new prefixes.
  struct InferenceStats {
    size_t batches = 0, prefixes = 0;
  };
  static InferenceStats& inferenceStats() {
    static thread_local InferenceStats stats;
    return stats;
  }

  struct Node {
    uint32_t slot = UINT32_MAX;       // index into Cache's key/value/output slabs
    float logSum = 0;                 // log of the softmax normalizer over that prediction
    const Node* parent = nullptr;
    int position = 0;
    unsigned used = 0;  // the call that last read it
    bool ephemeral = false;  // speculative branch (proposals/following): evicted before persistent prefixes
  };
  // Prefix of token ids -> its last position's state. Before a batch would take it past
  // kCacheSize + 32 nodes, the ones no sentence the call has still to read needs go, the
  // longest unread first, only until there is room (log10Probabilities).
  struct Cache {
    struct Scratch {
      ScratchBuffer<float> x, a, out, hidden;
      std::vector<float> weights, tokRow;
      ScratchBuffer<float> all, widened, maskedA;
      std::vector<float> posRow, headIn, headOut;
    };
    std::unordered_map<std::u32string, Node> nodes;
    // Per-node KV and output storage in contiguous ScratchBuffers so macOS returns them via munmap on clear().
    ScratchBuffer<float> keySlab;       // slot * layers * embd (halves moved scores by up to 0.016)
    ScratchBuffer<uint16_t> valueSlab;  // slot * layers * embd, as halves (fp16)
    ScratchBuffer<float> outputSlab;    // slot * embd, final hidden state predicting next token
    std::vector<uint32_t> freeSlots;
    uint32_t slotCount = 0;
    Scratch scratch;
    unsigned call = 0;
    size_t computed = 0;  // nodes run, for measurements
    const CancelToken* cancel = nullptr;  // while a background rerank reads through the cache
    void clear() {
      nodes.clear();
      ScratchBuffer<float>().swap(keySlab);
      ScratchBuffer<uint16_t>().swap(valueSlab);
      ScratchBuffer<float>().swap(outputSlab);
      ScratchBuffer<float>().swap(scratch.all);
      ScratchBuffer<float>().swap(scratch.widened);
      ScratchBuffer<float>().swap(scratch.maskedA);
      ScratchBuffer<float>().swap(scratch.x);
      ScratchBuffer<float>().swap(scratch.a);
      ScratchBuffer<float>().swap(scratch.out);
      ScratchBuffer<float>().swap(scratch.hidden);
      std::vector<float>().swap(scratch.weights);
      std::vector<float>().swap(scratch.tokRow);
      std::vector<float>().swap(scratch.posRow);
      std::vector<float>().swap(scratch.headIn);
      std::vector<float>().swap(scratch.headOut);
      freeSlots.clear();
      slotCount = 0;
    }
  };
  // A typed sentence reaches past 64 prefixes: 128 keeps hot prefixes cached while bounding
  // 12-layer KV slabs across desktop platforms; iOS keeps 64 to fit extension memory limits.
#if defined(__APPLE__) && TARGET_OS_IOS
  static constexpr size_t kCacheSize = 64;   // ~1.7 MiB of cached prefixes to fit iOS extension memory limits
#else
  static constexpr size_t kCacheSize = 128;
#endif

  // log10 P(sentence, then its end) for each encoded sentence. Set `ephemeral` for speculative
  // branches (proposals / candidate re-ranking) so they are evicted before persistent prefixes.
  std::vector<double> log10Probabilities(const std::vector<std::vector<uint32_t>>& sentences, Cache& cache,
                                         bool ephemeral = false) const;
  // log10 P(token | the sentence's first `length` tokens), from what log10Probabilities left in the cache
  // for that sentence: one dot product, so the composer can ask of every character a syllable could be.
  // The sentence is read again when the cache no longer has it; NaN past the model's context.
  double log10Next(const std::vector<uint32_t>& sentence, size_t length, uint32_t token, Cache& cache) const;

  // Score only edges whose parent is cached. With a normalized softmax the
  // remaining conditional probabilities cannot increase this log score.
  double cachedLog10Bound(const std::vector<uint32_t>& sentence, Cache& cache) const;

  // Bidirectional masked LM scoring (PKBM0001/PKBM0002): for each masked sequence seqs[i] wrapped with
  // kStartToken ... kMaskToken at maskPos[i] ... kEndToken, returns log10 P(tok | seqs[i]) for each tok in
  // targetTokens[i]. Set normalize=false when all targets come from one masked sequence and only relative scores
  // matter, skipping the full-vocabulary softmax.
  std::vector<std::vector<double>> scoreMaskedQueries(
      const std::vector<std::vector<uint32_t>>& seqs,
      const std::vector<int>& maskPos,
      const std::vector<std::vector<uint32_t>>& targetTokens,
      const CancelToken* cancel = nullptr,
      bool normalize = true,
      Cache::Scratch* scratch = nullptr) const;

 private:
  double cachedNext(const Node& node, uint32_t token, Cache& cache) const;
  struct WeightMatrix {
    int rows = 0;
    int cols = 0;
    const uint16_t* fp16 = nullptr;   // PKSM0001 read-only mmap pointer
    const int8_t* int8 = nullptr;     // PKSM0002 / PKBM0001 read-only mmap pointer
    const uint8_t* q4 = nullptr;      // PKSM0003 / PKBM0002 Group-32 INT4 (18 bytes per 32 cols) read-only mmap pointer
    std::vector<float> scales;        // per-row scale for int8 (length = rows)
  };

  struct Layer {
    std::vector<float> ln1w, ln1b, attnB, projB, ln2w, ln2b, fcB, fcProjB;
    WeightMatrix attnW, projW, fcW, fcProjW;
  };

  struct BidirectionalHead {
    const uint8_t* posEmbBytes = nullptr;  // read-only mmap pointer to float32[context * embd]
    std::vector<float> embLnW, embLnB;
    WeightMatrix headW;
    std::vector<float> headB, headLnW, headLnB, outB;
  };

  bool loadFp16(const uint8_t* base, size_t size);
  bool loadQuantized(const uint8_t* base, size_t size, bool q4);
  bool loadPkbm(const uint8_t* base, size_t size, bool q4);
  static void matMulColsRange(const float* x, int rows, int in, int out, const WeightMatrix& weight,
                              const std::vector<float>& bias, float* y, int from, int to);
  // False when the cache's CancelToken went stale part way: the nodes' states are then incomplete.
  bool run(Node* const* nodes, const uint32_t* tokens, int rows, Cache& cache) const;
  void assignSlots(Node* const* nodes, int rows, Cache& cache) const;
  // The cache's [CLS] node, copied from what load() read: every composition starts there.
  Node& root(Cache& cache) const;
  void computeRoot();
  std::pair<size_t, size_t> weightByteRange(const WeightMatrix& w) const;
  // Readies input[begin..end) for the column kernels to multiply by `w`: once for each input, where it is produced.
  static void scaleInput(float* input, const WeightMatrix& w, int begin, int end);
  void matMul(const float* x, int rows, const WeightMatrix& weight, const std::vector<float>& bias, float* y,
              ScratchBuffer<float>* scratch) const;
  void matMulTransposedSlice(const float* x, int rows, const WeightMatrix& weight, int fromRow, int countRows, float* y,
                             ScratchBuffer<float>* scratch) const;

  McBopomofo::MemoryMappedFile file_;
  FileReads pages_;  // only to give file_'s pages back (FileReads::release)
  int vocab_ = 0, layers_ = 0, heads_ = 0, embd_ = 0, context_ = 0;
  uint32_t formatVersion_ = 0;
  uint32_t flags_ = 0;
  float selfNormLogZ_ = 0.0f;
  void indexTokens(const std::vector<uint32_t>& codePoints);
  std::vector<uint16_t> hanIds_;  // U+4E00 to U+9FFF, UINT16_MAX means absent
  std::vector<std::pair<uint32_t, uint32_t>> ids_;  // sorted (code point, token id)
  WeightMatrix tokenEmbedding_;
  std::vector<float> positionEmbedding_, lnfW_, lnfB_;
  std::vector<Layer> blocks_;
  std::unique_ptr<BidirectionalHead> bidir_;
  std::vector<float> rootKeys_, rootOutput_;
  std::vector<uint16_t> rootValues_;
  float rootLogSum_ = 0;

};

}  // namespace ProjectKey
