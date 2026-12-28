// Shared Viterbi + Bigram/Trigram + CharModel + PersonalModel + SentenceModel
// lattice decoder used by both Zhuyin (syllable-indexed) and Pinyin (letter-indexed)
// composition engines. Independent of ReadingGrid.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "model/Bigram.h"
#include "model/CharModel.h"
#include "model/PersonalModel.h"
#include "common/ScratchBuffer.h"
#include "model/SentenceModel.h"
#include "model/UserChoices.h"
#include "UserOverrideModel.h"
#include "gramambular2/language_model.h"

namespace ProjectKey {

class Lexicon;

struct Segment {
  std::string text;
  std::string reading;  // joined with '-'; a syllable typed without a tone ends in '*'
  size_t start = 0;     // in composer units (readings for Zhuyin, syllables/segments for Pinyin)
  size_t length = 0;    // in composer units
  bool doubtful = false;
  bool chosen = false;  // picked from the candidates
  bool macro = false;   // resolved from a macro (excluded from personal learning)
  bool operator==(const Segment&) const = default;
};

struct SentenceAlternative {
  size_t start = 0;
  size_t length = 0;
  std::string text;
  std::string reading;
};

struct LatticeNode {
  size_t start = 0;      // start position in lattice coordinates [0, lattice.length)
  size_t length = 0;     // span length in lattice coordinates (> 0)
  size_t unitCount = 1;  // syllable count (1 = single-syllable word)
  std::string reading;   // canonical reading string (e.g. "ㄋㄧˇ-ㄏㄠˇ", "ㄕ*-ㄕ*", "_punctuation_,")
  bool overridden = false;
  bool overrideMacro = false;
  bool punctuation = false;
  double overrideScore = 0.0;
  double overrideLift = 0.0;
  std::string overrideValue;
  double extraPenalty = 0.0;  // additive penalty (e.g. Pinyin abbreviated split penalty)
  // Non-owning pointer to unigrams (fast path for ReadingGrid), or owned storage.
  const std::vector<Formosa::Gramambular2::LanguageModel::Unigram>* unigramsRef = nullptr;
  std::vector<Formosa::Gramambular2::LanguageModel::Unigram> unigramsOwned;
  // ReadingGrid nodes own immutable unigram arrays. Their identity lets the
  // decoder reuse integer word IDs across keypresses without owning the grid.
  std::weak_ptr<const void> unigramOwner;

  const std::vector<Formosa::Gramambular2::LanguageModel::Unigram>& unigrams() const {
    return unigramsRef ? *unigramsRef : unigramsOwned;
  }
};

struct Lattice {
  size_t length = 0;
  std::vector<LatticeNode> nodes;        // sorted by (start, length)
  std::vector<std::string> unitReadings; // per-unit reading keys (length == lattice.length when per-unit)
  bool allowPickExtension = true;        // Zhuyin: extend overridden char into longer phrases
  bool allowSandhi = true;               // Zhuyin: tone-3 / 不 sandhi candidates
  bool markDoubtful = true;              // Zhuyin: flag doubtful segments for proof preview
  bool softSingleToneless = true;        // toneless single-syllable userModel uses bounded boost
  bool isRomanized = false;              // affects cascade gating and toneless single boost
  bool readingShown = false;             // open syllable in the grid that holds back the rerank (Zhuyin cascade gate)
  bool keepMemo = false;                 // reuse prefix DP memo from previous walk
  // Optional language-specific transition features. Compute the label once
  // per word, then combine two labels on each edge of the lattice.
  std::function<uint32_t(const std::string&, const std::string&)> label;
  std::function<double(uint32_t, uint32_t)> transition;
  bool refining = false;                 // explicit refine() pass
};

struct DecodeResult {
  std::vector<Segment> segments;
  std::vector<std::vector<std::string>> segmentWords;
  std::vector<SentenceAlternative> sentenceAlternatives;
  bool refinePending = false;
};

enum class DecodeProfile { kDefault, kChat, kFormal };

class LatticeDecoder {
 public:
  static constexpr double kContextWeight = 0.3, kTrigramWeight = 0.5;
  static constexpr double kCharWeight = 0.2;
  static constexpr char kAnyTone = '*';

  static constexpr double kSentenceWeight = 3.0;
  static constexpr double kChatSentenceWeight = 3.0;
  static constexpr double kBidirectionalWeight = 1.5;
  static constexpr double kBidirectionalGap = 3.5;
  static constexpr size_t kBidirectionalTopK = 4;
  static constexpr size_t kBidirectionalMaxDiff = 4;
  static constexpr size_t kBidirectionalMaxQueries = 8;
  static constexpr size_t kBidirectionalContext = 16;
  static constexpr size_t kSentencePaths = 24;
  static constexpr int kSentenceJoins = 3;
  static constexpr size_t kSentenceProposals = 16;
  static constexpr double kSentenceProposalGain = -1.5;
  static constexpr double kSentenceFunctionWorse = 2.0;
  static constexpr double kSentenceProposalMargin = 0.2;
  // One round of tries, in one batch of the model's (SentenceModel::run, 32 rows on every platform): a second round
  // and longer batches won 4 sentences of 5,700 for a quarter of the slowest keys' batches.
  static constexpr int kSentenceProposalRounds = 1;
  static constexpr size_t kSentenceTryPrefixes = 32;
  static constexpr double kSentencePairGap = 5.0;
  static constexpr double kSentenceSkipGap = 3.0;
  static constexpr double kSentenceSwapMargin = 0.05;
  static constexpr double kRareReadingSwap = 6.0;
  static constexpr double kReadingWeight = 0.7;
  static constexpr double kReadingCap = 3.5;
  static constexpr double kRecurBonus = 3.5;
  static constexpr double kSentenceDoubtfulGap = 1.8;
  static constexpr double kSentencePathPruneGap = 4.5;
  static constexpr double kSandhiPenalty = 3.5;
  static constexpr double kWalkBeam = 8.0;

  static std::string UserKey(const std::string& previousReading, const std::string& previousValue,
                             const std::string& reading) {
    return (previousReading.empty() ? "" : "(" + previousReading + "," + previousValue + ")") + "|" + reading;
  }
  // The user model's clock: what its observe and suggest take, in seconds.
  static double Now() {
    return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
  }

  LatticeDecoder(std::shared_ptr<Lexicon> lexicon, std::shared_ptr<const Bigram> bigram = nullptr,
                 std::shared_ptr<McBopomofo::UserOverrideModel> userModel = nullptr,
                 double contextWeight = kContextWeight, double trigramWeight = kTrigramWeight,
                 std::shared_ptr<const CharModel> chars = nullptr, double charWeight = kCharWeight,
                 std::shared_ptr<const PersonalModel> personal = nullptr);

  void setTextBefore(const std::string& text);
  const std::string& hanBefore() const { return hanBefore_; }
  void setSentenceModel(std::shared_ptr<const SentenceModel> sentences);
  void setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional);
  void setDeferredRerank(bool deferred) { deferRerank_ = deferred; }
  void setUserChoices(std::shared_ptr<UserChoices> userChoices);
  void setProfile(DecodeProfile profile) {
    std::lock_guard<std::mutex> lock(refineMutex_);
    profile_ = profile;
  }
  bool refinePending() const { return refinePending_; }
  void clearMemory();
  std::shared_ptr<LatticeDecoder> newRefiner() const;

  double wordScore(uint32_t first, uint32_t second, uint32_t word, double unigramScore) const;
  // A refining lattice (Lattice::refining) can be decoded on another thread than the key walks, with `cancel`:
  // the decode throws Cancelled once it goes stale.
  DecodeResult decode(const Lattice& lattice, const CancelToken* cancel = nullptr);
  // Keeps what the sentence model made of `lattice`, which the walks that leave the model for later then show of the
  // words typed before: else each key would show the walk's own until refine() put the model's back. decode() keeps
  // its own; this is for another decoder's.
  void keepRefined(const Lattice& lattice, const DecodeResult& result);
  // The first `count` units left the lattice.
  void popRefined(size_t count);
  void forgetRefined() { refined_ = {}; }
  // Lazily applies right-context sentence-model candidate ranking for a non-final segment when
  // its candidate list is opened, avoiding speculative forward passes during normal typing.
  bool rankSegmentFollowing(size_t segmentIndex, std::vector<std::string>& segmentWords) const;

 private:
  class Walk;    // model/LatticeWalk.h
  class Rerank;  // model/SentenceRerank.h

  struct WordIds {
    std::weak_ptr<const void> owner;
    std::vector<uint32_t> ids;
  };
  std::vector<WordIds> wordIds_;
  struct WalkState {
    int previous;
    int back;
    double best;
  };
  struct WalkMemo {
    size_t start, length;
    std::string value;
    uint32_t id;
    double unigramScore, readingBonus;
    std::vector<WalkState> states;
  };
  static constexpr size_t kCharCacheSlots = 1 << 14;
  struct CharCacheEntry {
    uint64_t key = UINT64_MAX;
    double value = 0.0;
  };

  bool scoresChars() const { return chars_ || personal_; }
  double sentenceWeight() const { return profile_ == DecodeProfile::kChat ? kChatSentenceWeight : kSentenceWeight; }

  // The steps of decode().
  std::vector<uint32_t> tokensBefore(const SentenceModel& model) const;
  std::vector<uint32_t> tokensBefore() const { return tokensBefore(*sentences_); }
  std::vector<size_t> readPath(const Walk& walk, const std::vector<uint32_t>& prefixTokens);
  void rankCandidates(Walk& walk, size_t i, const std::vector<bool>& sentenceDoubtful,
                      const std::vector<size_t>& tokenAt, DecodeResult& out);

  void holdRefined(const Lattice& lattice, DecodeResult& result) const;

  std::shared_ptr<Lexicon> lexicon_;
  std::shared_ptr<const Bigram> bigram_;
  double contextWeight_;
  double trigramWeight_;
  std::shared_ptr<const CharModel> chars_;
  double charWeight_;
  std::shared_ptr<const PersonalModel> personal_;
  uint64_t personalVersion_ = 0;
  mutable ScratchBuffer<CharCacheEntry> charCache_;
  mutable size_t charCacheCount_ = 0;
  std::shared_ptr<McBopomofo::UserOverrideModel> userModel_;
  std::shared_ptr<UserChoices> userChoices_;
  uint64_t userChoicesVersion_ = 0;
  std::shared_ptr<const SentenceModel> sentences_;
  std::shared_ptr<const SentenceModel> bidirectional_;
  bool deferRerank_ = false;
  bool refinePending_ = false;
  mutable SentenceModel::Cache sentenceCache_;
  struct PendingFollowing {
    size_t tokenAt = 0;
    size_t after = 0;
    bool overridden = false;
    bool ready = false;
    std::string reading;
    std::vector<std::pair<double, std::string>> words;
  };
  std::vector<uint32_t> followingPathTokens_;
  double followingSentenceWeight_ = kSentenceWeight;
  mutable std::vector<PendingFollowing> pendingFollowing_;
  // What the sentence model made of each word of a page and the character after it (decode).
  mutable std::unordered_map<std::u32string, std::vector<double>> followingMemo_;
  std::string hanBefore_;
  std::vector<uint32_t> sentenceBefore_;
  std::unordered_set<uint64_t> recurBigrams_;
  DecodeProfile profile_ = DecodeProfile::kDefault;
  struct Pick {
    size_t start, length;
    std::string value;
    bool operator==(const Pick&) const = default;
  };
  static std::vector<Pick> PicksOf(const Lattice& lattice);
  struct Refined {
    std::vector<Segment> segments;
    std::vector<std::vector<std::string>> segmentWords;
    std::vector<Pick> picks;
  };
  Refined refined_;
  std::vector<WalkMemo> memo_;
  std::vector<std::string> memoReadings_;
  DecodeProfile memoProfile_ = DecodeProfile::kDefault;
  // Held by a refining decode, and by everything else but a key walk: a decoder that refines in the background
  // (ZhuyinComposer's) is otherwise only used by the main thread.
  mutable std::mutex refineMutex_;
};

}  // namespace ProjectKey
