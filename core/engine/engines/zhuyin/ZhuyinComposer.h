// Pure Zhuyin (Bopomofo) composition engine: BopomofoReadingBuffer + ReadingGrid +
// toneless/abbreviated/fuzzy lookup feeding the shared LatticeDecoder.
// Zero dependencies on pinyin/ or japanese/. ZhuyinComposer.cpp has the composition; MixedInput.cpp the
// English and numbers among it.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "engines/GridComposer.h"
#include "model/CharModel.h"
#include "model/MixedWords.h"
#include "model/PersonalModel.h"
#include "model/SentenceModel.h"
#include "Mandarin/Mandarin.h"

namespace ProjectKey {

struct ZhuyinMixedConfig {
  std::shared_ptr<const MixedWords> mixedWords;
  std::function<bool(const std::string&)> isEnglish;
  bool englishEnabled = false;
  bool englishPhraseFirst = false;
  std::function<bool(const std::string&)> isEnglishPrefix = {};
};

class ZhuyinComposer final : public GridComposer {
 public:
  ZhuyinComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram = nullptr,
                 std::shared_ptr<McBopomofo::UserOverrideModel> userModel = nullptr,
                 double contextWeight = LatticeDecoder::kContextWeight,
                 double trigramWeight = LatticeDecoder::kTrigramWeight,
                 std::shared_ptr<const CharModel> chars = nullptr,
                 double charWeight = LatticeDecoder::kCharWeight,
                 std::shared_ptr<const PersonalModel> personal = nullptr,
                 bool abbreviated = true, bool omitTones = false, bool fuzzy = false,
                 const Formosa::Mandarin::BopomofoKeyboardLayout* layout =
                     Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout());

  struct Correction {
    size_t at;
    std::string original, reading, keys, word, raw;
    double score;
    uint64_t revision;
    size_t cursor;
  };
  bool canCorrect(size_t at) const;
  std::vector<Correction> corrections(size_t at) const;
  bool correct(const Correction& item);

  bool isEmpty() const override { return grid_.length() == 0 && reading_.isEmpty() && pendingKeys_.empty(); }
  bool hasPendingReading() const override { return !reading_.isEmpty(); }
  bool isReadingKey(char key) const override { return reading_.isValidKey(key); }
  bool isToneKey(char key) const override;
  bool consecutiveInitials(const std::string& keys) const;
  bool isSyllableKeys(const std::string& keys) const override;

  KeyResult typeReadingKey(char key, bool singleSyllable = false) override;
  KeyResult typeReadingKeyWithAlt(char key, char altKey, float altPenalty);
  KeyResult completeWithFirstTone() override;
  bool typeKeys(const std::string& keys) override;
  bool insertPunctuation(char key, bool control = false) override;
  bool hasPunctuation(char key, bool control = false) const override { return !punctuationReading(key, control).empty(); }
  std::string punctuationReading(char key, bool control = false) const override;
  bool insertSymbols(const std::string& reading, const std::string& letters = "") override;
  bool insertLiteral(const std::string& text) override;
  bool backspace() override;
  bool deleteForward() override;

  std::string popFront(size_t count) override;
  std::optional<size_t> undoChoice() override;

  void setCursor(size_t cursor) override;
  void clearPendingReading() override;
  void showSymbols() override;
  void endOpenSyllable() override;

  void setTextBefore(const std::string& text) override;
  void clear() override;
  void setSentenceModel(std::shared_ptr<const SentenceModel> sentences) override;
  void setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) override;
  void setRerankOpen(bool rerankOpen) override { rerankOpen_ = rerankOpen; }
  void setOpenWord(bool openWord) override { openWord_ = openWord; }
  bool refinePending() const override { return decoder_.refinePending() && !refined_; }
  bool refine() override;
  RefineJob refineJob() override;
  void setProfile(Profile profile) override;
  void setUserChoices(std::shared_ptr<UserChoices> userChoices) override;
  bool forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd = false) override;
  void setMixedConfig(ZhuyinMixedConfig config);
  // For a composer that only retypes another's keys to read the result: clear() keeps the words it looked up,
  // and it leaves the shared lexicon's pages and the allocator to the composer it serves.
  void setScratch(bool scratch) { scratch_ = scratch; }
  // Inline English: a capital typed before the keys (Shift+P, then "roject"), and whether the composition ends
  // in an English word that Space can follow with another.
  void setLeadingCapital(char capital);
  bool mixedActive() const;
  bool acceptsMixedCapital(char key) const;
  static bool isMixedPunctuation(char key) { return key == '@' || key == '_' || key == '+'; }
  bool typeMixedCapital(char key);
  bool insertMixedPunctuation(char key, const std::string& halfWidth = "");
  bool trailingPureEnglish() const;
  bool insertEnglishSpace();
  bool startsNumber(char key) const;
  bool continueNumber(char key);
  void finishNumber(std::string_view symbol = {});

  std::string pendingReading() const override { return readingShown_ ? "" : reading_.composedString(); }
  std::string domainOffer(size_t start) const;
  void restoreDomainKeys(const std::string& keys);
  std::string shownReading() const override { return readingShown_ ? reading_.composedString() : ""; }
  std::string openSpelling() const override { return reading_.composedString(); }

  std::optional<std::pair<std::string, std::string>> wordIn(size_t from, size_t to) const override;
  std::string ownReading(const std::string& reading, const std::string& word,
                         std::vector<std::string>* spelling = nullptr) const override;
  std::optional<Segment> segmentFrom(size_t start) const override;
  std::vector<std::string> candidates(const Segment& segment, bool fromEnd = false) override;
  std::string readingOf(const Segment& segment, const std::string& value, bool fromEnd = false) override;
  void reloadWords() override;
  bool choose(const Segment& segment, const std::string& value, bool fromEnd = false) override;

 private:
  struct MixedSlot {
    std::string display;           // shown in preedit (strips leadingCapital_ when hasLeadingCapital)
    std::string candidateDisplay;  // shown in candidates (full form, e.g. GitHub, Hello, CP值)
    std::string rawKeys;           // typed keys for this span (excluding leadingCapital_)
    std::vector<std::string> alternatives;
    std::string mergePrevWord;     // e.g. "up next" when slot is "next" after space-closed "up "
    std::string splitFirstKeys;    // e.g. "up " when slot is "up next"
    std::string splitFirstWord;    // e.g. "因"
    std::string splitSecondWord;   // e.g. "next"
    bool pureEnglish = false;
    bool hasLeadingCapital = false;
    bool locked = false;
    bool fallback = false;  // unknown alphanumeric fallback (can still yield to Zhuyin on Space)
    bool emoticon = false;  // recognized chat emoticon (-_-, ._., ;_;, O.O, o.o)
  };

  bool applyChoice(size_t start, const Candidate& candidate, const Segment& segment,
                   const std::string& correctedKeys = {});
  struct PendingAlt {
    char key = 0;
    float penalty = 0.0f;
  };
  struct SlotMeta {
    std::string rawKeys;  // empty for punctuation/emoji/literal barriers
    bool toned = false;
    bool overwritten = false;
    bool locked = false;
    bool isMixed = false;
    MixedSlot mixed;
    std::string altReading;
    float altPenalty = 0.0f;
    std::vector<PendingAlt> rawAlts;
  };

  struct RunnerUpOffer {
    size_t slotStart = 0;
    size_t slotCount = 0;
    bool includesOpen = false;
    MixedSlot mixed;
    bool domain = false;
  };

  KeyResult insertPendingSyllable(const Formosa::Mandarin::BopomofoReadingBuffer& untoned,
                                  const std::string& sylKeys, bool sylOverwritten, bool deferWalk = false);
  bool startsSyllable(char key) const;
  bool joinPrevious(const Formosa::Mandarin::BopomofoSyllable& toned,
                    const std::string& sylKeys, bool sylOverwritten);
  void showReading(bool ending = false);
  void hideReading();
  void endReading();
  bool trySpatialCorrection(char key, PendingAlt incoming);
  void attachSpatialAlt(size_t slot, const std::string& sylKeys, const std::vector<PendingAlt>& sylAlts);
  void repartitionAbbreviatedRun();
  bool rejoinAbbreviatedForTone(char toneKey);
  bool splitAbbreviatedForTone(const std::string& sylKeys, bool sylOverwritten, bool deferWalk);
  void replaceReadings(size_t start, size_t length, const std::string& reading);
  bool insertReading(const std::string& reading, const std::string& letters = "");
  bool insertReading(const std::string& reading, const std::string& letters, SlotMeta meta);
  void deleteReadingBeforeCursor();
  bool deleteReadingAfterCursor();
  Choices choices(const Segment& segment, bool fromEnd);
  void walk() override;
  Lattice walkLattice() const;
  void show(DecodeResult result);

  bool insertSpaceSlot();
  bool cachedIsEnglish(const std::string& text) const;
  bool cachedIsEnglishPrefix(const std::string& prefix) const;
  bool hasEnglishPrefix(const std::string& prefix) const;
  std::optional<std::string> englishOf(const std::string& typed, char cap) const;
  bool isZhuyinOnly(const std::string& keys) const;
  bool spellsSyllables(const std::string& keys, size_t through) const;
  std::string decodeSyllableReading(const std::string& keys) const;
  std::string decodeSyllableWord(const std::string& keys) const;
  std::string reorderedReading(std::string_view symbols, char tone) const;
  bool endsReordered(const std::string& keys) const;
  bool endsToned() const;
  std::string activeRunKeys() const;
  std::vector<std::string> zhuyinFallbackCandidates(const std::string& rawKeys, bool includeMultiSegment) const;
  void applyMixedAlternatives(MixedSlot& slot, char cap) const;
  void recordMixedChoice(const MixedSlot& slot, const std::string& chosen) const;
  void clearMixedSlotDisplay(size_t index);
  void reparseActiveRun(bool forceWalk = false, bool ending = false);
  enum class EdgeKind;
  struct Edge;
  struct KeyRun;
  void addZhuyinEdges(KeyRun& run) const;
  void addPhraseEdges(KeyRun& run) const;
  void addReorderedEdges(KeyRun& run) const;
  void addPunctuationRunEdges(KeyRun& run, size_t i) const;
  void addNumberSpanEdges(KeyRun& run, size_t start, size_t i, bool trailing, bool leadingMultiDot, bool splitField,
                          std::vector<bool>& numberChunkStarts) const;
  void addNumberEdges(KeyRun& run, size_t i, bool onlyDigits, std::vector<bool>& numberChunkStarts) const;
  void addFormattedNumberEdges(KeyRun& run, size_t i, const std::vector<std::vector<size_t>>& phrasesByFrom) const;
  void addTrailingNumberEdges(KeyRun& run, size_t k, std::vector<bool>& numberChunkStarts) const;
  void addMixedWordEdges(KeyRun& run, size_t i) const;
  void addEnglishEdges(KeyRun& run, size_t i) const;
  bool isZhuyinPunct(char key) const;
  bool isDigitJoinPunct(char key) const;
  bool isLiteralRunKey(char key) const;
  bool splitsDigitField(const KeyRun& run, size_t i) const;
  bool isCleanZhuyinSpan(const KeyRun& run, size_t from, size_t to) const;
  bool isSingleCorrectedOpen(std::string_view token) const;
  bool spellsCleanZhuyin(std::string_view token) const;
  bool hyphenatedEnglish(const std::string& word, bool live) const;
  void addInitialsEdge(KeyRun& run, size_t i) const;
  void addUnknownLatinEdges(KeyRun& run, size_t i) const;
  void addEmailEdge(KeyRun& run, size_t i, size_t j, const std::string& slice, char cap) const;
  void addIdentifierEdge(KeyRun& run, size_t i, size_t j, const std::string& slice, char cap) const;
  void addMixedCaseEdge(KeyRun& run, size_t i, size_t j, const std::string& slice, char cap) const;
  void addPunctuatedEdge(KeyRun& run, size_t i, size_t j, const std::string& typed, char cap) const;
  void addWordEdge(KeyRun& run, size_t i, size_t j, const std::string& typed, char cap) const;
  void addEnglishPrefixEdge(KeyRun& run, size_t i, char cap) const;
  std::vector<Edge> bestPath(const KeyRun& run) const;
  void insertPath(const KeyRun& run, const std::vector<Edge>& bestEdges);
  void offerRunnerUps(const KeyRun& run, const std::vector<Edge>& bestEdges, bool hasMixedEdge);
  bool isNumberSlot(size_t cursor) const;
  bool isLiteralRunSlot(size_t cursor) const;
  bool numberSpells(char tone) const;
  bool tryReparseWithKey(char key, const std::function<bool()>& accept);
  bool insertLiteralKey(char key, bool kept = false);
  void keepLiteralRun(size_t cursor);
  std::optional<std::pair<std::string, Candidate>> numberOffer(size_t at) const;

  std::shared_ptr<const CharModel> chars_;
  std::shared_ptr<const SentenceModel> sentences_;
  std::shared_ptr<const SentenceModel> bidirectional_;
  // The sentence model's reranks (refine, refineJob), apart from the key walks' decoder_: a rerank can then run on
  // another thread while keys are typed. Shared with a job, which can outlive the composer.
  std::shared_ptr<LatticeDecoder> refiner_;
  std::unique_ptr<LatticeDecoder> abbrevDecoder_;
  Profile profile_ = Profile::kDefault;
  double contextWeight_ = LatticeDecoder::kContextWeight;
  double trigramWeight_ = LatticeDecoder::kTrigramWeight;
  double charWeight_ = LatticeDecoder::kCharWeight;
  std::shared_ptr<const PersonalModel> personal_;
  bool refined_ = false;   // segments_ are refiner_'s rerank
  uint64_t revision_ = 0;  // of segments_, which a rerank done meanwhile must not replace

  bool openWord_ = false;
  bool abbreviated_;
  bool omitTones_;
  bool fuzzy_;
  std::vector<SlotMeta> meta_;
  Formosa::Mandarin::BopomofoReadingBuffer reading_;
  bool readingShown_ = false;
  bool rerankOpen_ = false;
  std::string pendingKeys_;
  std::vector<PendingAlt> pendingAlts_;
  PendingAlt incomingAlt_;
  bool replayingAlt_ = false;
  bool pendingOverwritten_ = false;
  bool pendingSoftSpace_ = false;
  char leadingCapital_ = 0;
  uint64_t nextMixedId_ = 0;
  ZhuyinMixedConfig mixedConfig_;
  std::vector<RunnerUpOffer> runnerUps_;
  std::unordered_map<char, std::string> mixedPunctReadings_;  // remembers half/full reading for unlocked @/_/+
  mutable std::unordered_map<std::string, bool> englishCache_;
  mutable std::unordered_map<std::string, bool> englishPrefixCache_;

  struct Choice {
    size_t start = 0, length = 0;
    std::vector<std::string> readings, letters;
    std::vector<SlotMeta> metas;
    std::string correctedReading = {};
  };
  std::vector<Choice> undoableChoices_;

  struct SinglePick {
    size_t pos = 0;
    std::string reading;
    std::string word;
  };
  std::vector<SinglePick> recentSinglePicks_;
  std::vector<SentenceAlternative> sentenceAlternatives_;
  bool keepMemo_ = false;
  bool scratch_ = false;
  bool deferWalks_ = false;    // typeKeys walks once, after the last key
  bool walkDeferred_ = false;
  // What zhuyinFallbackCandidates retypes the keys with, and its last answer, which a redraw asks for again.
  mutable std::unique_ptr<ZhuyinComposer> fallback_;
  struct FallbackWords {
    std::string keys;
    bool includeMultiSegment = false;
    // The user choices' version, standing in for userModel_, which has none: picks teach both.
    uint64_t learned = 0;
    std::vector<std::string> words;
  };
  mutable std::optional<FallbackWords> fallbackWords_;
};

}  // namespace ProjectKey
