// Compact lazy-built toneless syllable-ID trie index and 19-scheme syllable DAG
// for the independent Pinyin composition pipeline.
// Zero memory / startup cost for Zhuyin-only users: built lazily on first Pinyin use.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "engines/pinyin/Reading.h"

namespace ProjectKey {

class Lexicon;
class UserChoices;

using SyllableId = uint16_t;

struct SyllableOption {
  SyllableId sid = 0;
  uint8_t tone = 0;  // 0 = any tone, 1..5 = exact tone (1=first, 2=ˊ, 3=ˇ, 4=ˋ, 5=˙)
};

// Static table of all Mandarin toneless Bopomofo syllables (~420) and 21 initials.
class SyllableTable {
 public:
  static const SyllableTable& Instance();

  SyllableId idOf(std::string_view tonelessZhuyin) const;
  const std::string& zhuyinOf(SyllableId id) const;
  uint8_t initialOf(SyllableId id) const;
  uint8_t initialIdOf(std::string_view initialZhuyin) const;
  const std::vector<SyllableId>& fuzzyNeighbors(SyllableId id) const;
  const std::vector<uint8_t>& fuzzyInitials(uint8_t initialId) const;
  size_t size() const { return entries_.size(); }

  // Splits a Bopomofo syllable into (toneless, tone 1..5).
  static std::pair<std::string_view, uint8_t> SplitTone(std::string_view tonedSyllable);
  static const char* ToneMark(uint8_t tone);

 private:
  struct Entry {
    std::string zhuyin;
    uint8_t initialId = 0;
    std::vector<SyllableId> fuzzy;
  };
  SyllableTable();
  std::vector<Entry> entries_;  // 1-based; index 0 is invalid
  std::vector<std::vector<uint8_t>> fuzzyInitials_;
};

// A single edge in the Pinyin syllable DAG spanning atom range [from, to).
struct SyllableEdge {
  size_t from = 0;
  size_t to = 0;
  std::vector<SyllableOption> exact;  // whole syllables (or prefix completions)
  std::vector<uint8_t> initials;      // 簡拼 initial-only wildcards (1..21)
  uint8_t initialTone = 0;            // 0 = any tone, 1..5 = explicit tone digit on initial
  bool isInitial = false;             // true for 簡拼 initial-only edge
  bool isCompletion = false;          // true for incomplete prefix completion (e.g. "tia")
  bool hasExplicitTone = false;       // true if user typed tone digit 1..5 or Gwoyeu tone 2..4
  double penalty = 0.0;               // additive log10 penalty (0 for whole syllable)
  std::string rawKeys;                // raw keys typed for this syllable (without trailing ')
  std::string displaySpelling;        // preedit display spelling (Hanyu for Shuangpin, raw otherwise)
  std::string canonicalReading;       // grid-compatible reading tag (e.g. "ㄕ*", "ㄖ**", "ㄇㄚ", "ㄐㄧㄥ/ㄑㄧㄥ*")
};

struct SyllableDAG {
  size_t length = 0;
  std::vector<std::vector<SyllableEdge>> edgesFrom;
};

// Builds a syllable DAG over a contiguous run of Pinyin key atoms (letters, tone digits, ', Shuangpin ;).
// `cursorPos` is the current atom cursor offset within `keys` (or SIZE_MAX if outside this run).
SyllableDAG BuildSyllableDAG(std::string_view keys, Romanization scheme, bool abbreviated, size_t cursorPos = SIZE_MAX);

struct MatchedWord {
  std::string word;
  std::string rawValue;
  std::string tonedReading;
  double score = 0.0;
  bool isUser = false;
  bool isFuzzy = false;
};

// A candidate word span harvested by intersecting a SyllableDAG with TonelessIndex.
struct HarvestedSpan {
  size_t from = 0;
  size_t to = 0;
  size_t syllableCount = 0;
  double splitPenalty = 0.0;
  std::string canonicalReading;              // '-' joined canonical readings of the syllable path
  std::vector<std::string> syllableLetters;  // display spelling for each syllable in the path
  std::vector<size_t> syllableEnds;          // atom end offsets for each syllable in the path
  std::vector<MatchedWord> words;            // sorted best-first
};

class TonelessIndex {
 public:
  static constexpr size_t kMaxWordSyllables = 8;
  static constexpr double kFuzzyPenalty = 1.5;

  static std::shared_ptr<TonelessIndex> Build(const Lexicon& lexicon);

  // Intersects `dag` with the trie starting at `startPos`, returning all valid word spans
  // (1..kMaxWordSyllables syllables) beginning at `startPos`.
  // `maxEnd` caps the furthest atom offset explored (for respecting confirmed locks / barriers).
  std::vector<HarvestedSpan> harvestFrom(const SyllableDAG& dag, size_t startPos, size_t maxEnd,
                                         bool fuzzy, size_t maxWordsPerSpan, const Lexicon& lexicon,
                                         const UserChoices* userChoices = nullptr) const;

  // Checks if at least one word exists for a single SyllableEdge (used for tone validation & isSyllableKeys).
  bool hasWordsForEdge(const SyllableEdge& edge, bool fuzzy, const Lexicon& lexicon,
                       const UserChoices* userChoices = nullptr) const;

  // Looks up the likeliest toned dictionary reading of `word` matching a canonical reading
  // (e.g. "ㄋㄧ*-ㄏㄠ*" or "ㄅㄢ*-ㄍ**-ㄙ/ㄕ**"). Empty if not found.
  std::string ownReading(const std::string& canonicalReading, const std::string& word,
                         const Lexicon& lexicon) const;

  // Looks up words for exact toneless/toned syllables (other tones fallback, etc.).
  std::vector<MatchedWord> lookupExactPath(const std::vector<const SyllableEdge*>& path, bool fuzzy,
                                           bool ignoreTones, size_t maxWords, const Lexicon& lexicon,
                                           const UserChoices* userChoices = nullptr) const;

 private:
  struct TrieNode {
    uint32_t childStart = 0;
    uint16_t childCount = 0;
    uint32_t postingStart = 0;
    uint16_t postingCount = 0;
  };
  struct TrieEdge {
    uint8_t initialId = 0;
    SyllableId sid = 0;
    uint32_t target = 0;
  };
  struct Posting {
    // Binary (reading ID, word ID), legacy (byte offset, UINT32_MAX),
    // or overlay (UINT32_MAX, index into extras_).
    uint32_t lineOffset = UINT32_MAX;
    uint32_t extraIndex = 0;
    float score = 0.0f;
    uint32_t packedTones = 0;
    uint8_t flags = 0;
  };
  struct ExtraEntry {
    std::string reading;
    std::string word;
    std::string rawValue;
  };

  static constexpr uint8_t kFlagUser = 1 << 0;
  static constexpr uint8_t kFlagEmoji = 1 << 1;
  static constexpr uint8_t kFlagMacro = 1 << 2;

  uint32_t findChild(uint32_t nodeIdx, SyllableId sid) const;
  std::pair<uint32_t, uint32_t> findInitialRange(uint32_t nodeIdx, uint8_t initialId) const;
  bool decodePosting(const Posting& p, const Lexicon& lexicon, std::string& readingOut,
                     std::string& wordOut, std::string& rawOut) const;
  void collectPostings(uint32_t nodeIdx, const uint8_t* tones, size_t depth, bool ignoreTones,
                       double penalty, bool isFuzzy, size_t maxWords, const Lexicon& lexicon,
                       std::vector<MatchedWord>& out) const;

  std::vector<TrieNode> nodes_;
  std::vector<TrieEdge> edges_;
  std::vector<Posting> postings_;
  std::vector<ExtraEntry> extras_;
};

}  // namespace ProjectKey
