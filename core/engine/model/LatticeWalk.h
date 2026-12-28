// One decode of a lattice: the words that can cover it, what each costs after another, and the Viterbi walk that
// picks among them. Internal to LatticeDecoder, whose models, learning and caches it reads.
#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "model/LatticeDecoder.h"

namespace ProjectKey {

inline constexpr uint32_t kNoWord = UINT32_MAX;
inline constexpr double kEndScore = -0.72;
inline constexpr size_t kWordsPerNode = 10;
inline constexpr size_t kAbbrevWordsPerNode = 48;
inline constexpr size_t kProposalWordsPerNode = 60;

inline uint64_t PairKey(uint32_t first, uint32_t second) {
  return (static_cast<uint64_t>(first) << 32) | static_cast<uint64_t>(second);
}

// The code points of a word, without an allocation for all but the longest.
struct InlineChars {
  static constexpr size_t kInlineCap = 8;
  uint32_t inlineBuf[kInlineCap]{};
  uint8_t inlineSize = 0;
  std::vector<uint32_t> overflow;

  bool empty() const { return inlineSize == 0 && overflow.empty(); }
  size_t size() const { return overflow.empty() ? inlineSize : overflow.size(); }
  const uint32_t* data() const { return overflow.empty() ? inlineBuf : overflow.data(); }
  uint32_t operator[](size_t i) const { return data()[i]; }
  uint32_t front() const { return data()[0]; }
  uint32_t back() const { return data()[size() - 1]; }
  const uint32_t* begin() const { return data(); }
  const uint32_t* end() const { return data() + size(); }

  void push_back(uint32_t cp) {
    if (!overflow.empty()) {
      overflow.push_back(cp);
    } else if (inlineSize < kInlineCap) {
      inlineBuf[inlineSize++] = cp;
    } else {
      overflow.assign(inlineBuf, inlineBuf + kInlineCap);
      overflow.push_back(cp);
    }
  }
};

InlineChars DecodeCodePoints(std::string_view s);

class LatticeDecoder::Walk {
 public:
  // A word at its place in the lattice. Referred to by its index in choices().
  struct Choice {
    size_t start, length, unitCount;
    const LatticeNode* node;
    uint32_t surface;  // index in the lattice-local spelling table
    uint32_t id;
    double unigramScore;
    double unigramTerm;
    double noPairScore;
    double readingBonus;
    std::vector<WalkState> states;
    InlineChars chars;
    bool rareReading = false;
    bool macro = false;
    uint32_t label = 0;
  };

  struct PairLookup {
    bool hasPair = false;
    double pairProb = 0.0;
    double pairOnlyScore = 0.0;
  };

  // The parts of a word's score that do not depend on the words before it.
  struct UnigramTerms {
    double term, noPairScore;
  };

  Walk(LatticeDecoder& decoder, const Lattice& lattice, const CancelToken* cancel);

  void addWords();
  // Takes over the states of the previous walk up to the first unit that changed.
  void restoreMemo();
  // False when no words cover the lattice.
  bool findPath();
  void saveMemo();

  // Throws Cancelled once the decode is stale.
  void checkCancel() const {
    if (cancel_ && cancel_->isStale()) throw Cancelled{};
  }

  const Lattice& lattice() const { return lattice_; }
  size_t length() const { return lattice_.length; }
  const std::vector<Choice>& choices() const { return choices_; }
  const std::vector<int>& endingAt(size_t at) const { return endingAt_[at]; }
  const std::string& spelling(const Choice& choice) const { return *surfaces_[choice.surface]; }
  const std::string& spelling(int choice) const { return spelling(choices_[choice]); }
  const std::vector<int>& path() const { return path_; }
  void setPath(std::vector<int> path) { path_ = std::move(path); }

  // A word the walk left out, in place of the choice `like`. Returns its index.
  int addProposal(int like, const std::string& value, double unigramScore);
  void clearRareReading(int choice) { choices_[choice].rareReading = false; }

  // Whether words carry their characters; without a use for them they are left empty.
  bool tracksChars() const { return trackChars_; }
  uint32_t boundary() const { return boundary_; }
  uint32_t opening() const { return opening_; }
  const InlineChars& openingChars() const { return openingChars_; }
  static const InlineChars& EndChars();
  // The first single-unit node that ends there, if any.
  const LatticeNode* singleEndingAt(size_t at) const { return singleEndingAt_[at]; }
  // Whether a two-unit word also covers this span.
  bool isCovered(size_t start, size_t end) const {
    return coveredPairs_.count(PairKey(static_cast<uint32_t>(start), static_cast<uint32_t>(end)));
  }
  uint32_t wordId(const LatticeNode& node, size_t k);

  // What a word without a pair costs beside its own score.
  double logBackoff() const { return logBackoff_; }
  UnigramTerms unigramTerms(double unigramScore) const;
  PairLookup lookupPair(uint32_t second, uint32_t word, double unigramTerm, double noPairScore) const;
  double scoreWithPair(uint32_t first, uint32_t second, uint32_t word, const PairLookup& pair, double unigramTerm) const;
  double score(uint32_t first, uint32_t second, uint32_t word, double unigramScore) const {
    return decoder_.bigram_ ? decoder_.wordScore(first, second, word, unigramScore) : unigramScore;
  }
  double charScore(const InlineChars* beforeLast, const InlineChars& last, const InlineChars& chars) const;
  double recurBonus(const InlineChars* previousChars, const InlineChars& currentChars) const;
  double transition(int previous, const Choice& choice) const;
  // What a step from `previous` costs whatever came before it. `fixedChar`: `previous` alone is the character
  // model's whole context.
  double fixedStep(int previous, const Choice& choice, bool fixedChar) const;
  bool fixesCharContext(const Choice& choice) const { return !decoder_.scoresChars() || choice.chars.size() >= 2; }

  // What the user's own choices say of a word after `previous` (-1: the text before the lattice).
  bool userSuggested(int previous, const Choice& choice) const;
  bool learned(int previous, const Choice& choice) const {
    return !isTonelessSingle(choice) && userSuggested(previous, choice);
  }
  double persistentBoost(int previous, const Choice& choice) const;
  double softUserBoost(int previous, const Choice& choice) const;
  // UserChoices' boost for `value` in the place of `choice`.
  double userBoost(int beforeLast, int previous, const Choice& choice, const std::string& value) const;

 private:
  // A character the user picked, which lifts the longer words that hold it there.
  struct Pick {
    size_t start, length;
    InlineChars chars;
    double lift;
  };

  bool isTonelessSingle(const Choice& choice) const;
  uint32_t idOf(const std::string& value) const {
    return decoder_.bigram_ ? decoder_.bigram_->id(value).value_or(kNoWord) : kNoWord;
  }
  uint32_t surfaceId(const std::string& value) {
    surfaces_.push_back(&value);
    return static_cast<uint32_t>(surfaces_.size() - 1);
  }
  void readContext();
  void addWord(const LatticeNode& node, const std::string& value, double unigramScore, bool applyReadingPrior,
               size_t index = SIZE_MAX, bool isMacro = false);
  void addRememberedWords(const LatticeNode& node, size_t unigramCount);
  void addSandhiWords(const LatticeNode& node, size_t unigramCount);
  void reach(Choice& choice, double floor);

  LatticeDecoder& decoder_;
  const Lattice& lattice_;
  const CancelToken* cancel_;

  // Fixed candidates belong to the lattice. Only transient sandhi and
  // proposal strings need owning storage beyond the producing loop.
  std::vector<const std::string*> surfaces_;
  std::deque<std::string> temporary_;
  const uint32_t boundary_;
  const double oneMinusContext_;
  const double logBackoff_;
  const bool trackChars_;
  const double now_;
  const int64_t today_;
  uint32_t opening_ = kNoWord;
  InlineChars openingChars_;
  std::vector<Pick> picks_;

  std::vector<Choice> choices_;
  std::vector<std::vector<int>> endingAt_;
  std::unordered_set<uint64_t> coveredPairs_;
  std::vector<const LatticeNode*> singleEndingAt_;
  std::vector<int> path_;
};

}  // namespace ProjectKey
