// Independent Pinyin/Romanization composition engine built directly on raw key atoms,
// confirmed letter-range locks, a 19-scheme syllable DAG, a lazy toneless syllable-ID trie,
// and the shared LatticeDecoder. Completely free of McBopomofo's ReadingGrid.
#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "model/Bigram.h"
#include "model/CharModel.h"
#include "engines/IComposer.h"
#include "model/LatticeDecoder.h"
#include "model/PersonalModel.h"
#include "model/SentenceModel.h"
#include "model/UserChoices.h"
#include "model/PinyinIndex.h"
#include "model/Reading.h"
#include "UserOverrideModel.h"

namespace ProjectKey {

class Lexicon;

class PinyinComposer final : public IComposer {
 public:
  PinyinComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram,
                 std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                 double contextWeight, double trigramWeight,
                 std::shared_ptr<const CharModel> chars, double charWeight,
                 std::shared_ptr<const PersonalModel> personal,
                 bool abbreviated, bool fuzzy, Romanization romanization);

  bool isEmpty() const override { return atoms_.empty(); }
  bool hasPendingReading() const override { return hasOpenSyllable_; }
  bool isReadingKey(char key) const override;
  bool isToneKey(char key) const override { return romanization_ != Romanization::kGwoyeu && key >= '1' && key <= '5'; }
  bool isSyllableKeys(const std::string& keys) const override;

  KeyResult typeReadingKey(char key, bool singleSyllable = false) override;
  KeyResult completeWithFirstTone() override;
  bool insertPunctuation(char key, bool control = false) override;
  bool hasPunctuation(char key, bool control = false) const override { return !punctuationReading(key, control).empty(); }
  std::string punctuationReading(char key, bool control = false) const override;
  bool insertSymbols(const std::string& reading, const std::string& letters = "") override;
  bool insertLiteral(const std::string& text) override;
  bool backspace() override;
  bool deleteForward() override;

  size_t overflow(size_t limit) const override;
  std::string popFront(size_t count) override;
  std::optional<size_t> undoChoice() override;

  size_t cursor() const override { return cursor_; }
  size_t readingCount() const override { return syllables_.size(); }
  void setCursor(size_t cursor) override;
  void clearPendingReading() override;
  void showSymbols() override;
  void endOpenSyllable() override;

  void setTextBefore(const std::string& text) override;
  void clear() override;
  void setSentenceModel(std::shared_ptr<const SentenceModel> sentences) override;
  void setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) override;
  void setDeferredRerank(bool deferred) override { decoder_.setDeferredRerank(deferred); }
  void setOpenWord(bool openWord) override { openWord_ = openWord; }
  bool refinePending() const override { return decoder_.refinePending(); }
  bool refine() override;
  void setUserChoices(std::shared_ptr<UserChoices> userChoices) override;
  bool forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd = false) override;
  void setProfile(Profile profile) override { decoder_.setProfile(profile); }

  const std::vector<Segment>& segments() const override { return segments_; }
  std::string pendingReading() const override { return pendingRaw_; }
  std::string shownReading() const override { return shownRaw_; }
  std::string openSpelling() const override;
  std::string text() const override;
  std::string typedLetters(size_t index) const override { return index < syllables_.size() ? syllables_[index].letters : ""; }
  // The keys typed for a syllable, a tone's included: 雙拼's as Setting::kShuangpinKeys shows them.
  std::string typedKeys(size_t index) const;

  std::optional<std::pair<std::string, std::string>> wordIn(size_t from, size_t to) const override;
  std::string ownReading(const std::string& reading, const std::string& word,
                         std::vector<std::string>* spelling = nullptr) const override;
  std::optional<Segment> segmentFrom(size_t start) const override;
  std::vector<std::string> candidates(const Segment& segment, bool fromEnd = false) override;
  std::string readingOf(const Segment& segment, const std::string& value, bool fromEnd = false) override;
  void reloadWords() override;
  bool choose(const Segment& segment, const std::string& value, bool fromEnd = false) override;

  // Returns display syllable letters for `word` at `segment` (used by Controller::spell when
  // highlighting an alternative candidate with a different syllable cut, e.g. 辦公室 vs 幫手).
  std::vector<std::string> candidateSpelling(const Segment& segment, const std::string& word, bool fromEnd = false) const;

 private:
  struct Atom {
    bool isSpecial = false;
    char key = 0;
    std::string reading;  // valid when isSpecial
  };

  struct Lock {
    size_t atomStart = 0;
    size_t atomEnd = 0;
    std::string text;
    std::string reading;
    std::vector<size_t> sylEnds;  // atom end offsets for each syllable in the locked word
    bool isMacro = false;
  };

  struct SyllableSpan {
    size_t atomStart = 0;
    size_t atomEnd = 0;
    std::string reading;
    std::string letters;
    bool isSpecial = false;
    bool isChosen = false;
  };

  struct CandidateInfo {
    size_t atomStart = 0;
    size_t atomEnd = 0;
    std::string text;
    std::string canonicalReading;
    std::string tonedReading;
    std::vector<std::string> syllableLetters;
    std::vector<size_t> syllableEnds;
    bool isSpecial = false;
    bool isFuzzy = false;
    bool isMacro = false;
  };

  struct UndoEntry {
    size_t startSyllable = 0;
    std::vector<Lock> previousLocks;
    std::vector<Atom> previousAtoms;
    size_t previousAtomCursor = 0;
  };

  struct RunInfo {
    size_t atomStart = 0;
    size_t atomEnd = 0;
    SyllableDAG dag;
    std::vector<HarvestedSpan> spans;
  };

  bool isLockedAtom(size_t atomPos) const;
  const Lock* lockContaining(size_t atomPos) const;
  const Lock* lockEndingAt(size_t atomPos) const;
  std::pair<size_t, size_t> freeRunBounds(size_t atomPos) const;
  bool canParseRun(std::string_view runKeys, size_t localCursor, size_t* pendingStartOut = nullptr) const;
  std::string openKeySlice() const;
  std::vector<CandidateInfo> gatherCandidates(const Segment& segment, bool fromEnd) const;
  void walk();

  std::shared_ptr<Lexicon> lm_;
  std::shared_ptr<const Bigram> bigram_;
  std::shared_ptr<const CharModel> chars_;
  std::shared_ptr<McBopomofo::UserOverrideModel> userModel_;
  std::shared_ptr<UserChoices> userChoices_;
  std::shared_ptr<const SentenceModel> sentences_;
  std::shared_ptr<const SentenceModel> bidirectional_;
  LatticeDecoder decoder_;

  bool abbreviated_;
  bool fuzzy_;
  Romanization romanization_;
  bool openWord_ = false;
  bool refining_ = false;
  bool keepMemo_ = false;

  // Source of truth: raw key/special atoms + confirmed letter-range locks.
  std::vector<Atom> atoms_;
  size_t atomCursor_ = 0;
  std::vector<Lock> locks_;
  std::vector<UndoEntry> undoStack_;

  // Open syllable tracking (at atomCursor_).
  bool hasOpenSyllable_ = false;
  bool symbolsHidden_ = false;
  std::string pendingRaw_;  // trailing unmatched prefix shown as pendingReading()
  std::string shownRaw_;    // open syllable keys shown as shownReading()

  // Decoded view in syllable coordinates.
  std::vector<SyllableSpan> syllables_;
  std::vector<Segment> segments_;
  std::vector<std::pair<size_t, size_t>> segmentAtomSpans_;
  mutable std::vector<std::vector<std::string>> segmentWords_;
  std::vector<SentenceAlternative> sentenceAlternatives_;
  std::vector<RunInfo> runs_;
  size_t cursor_ = 0;

  // Consecutive single-char manual overrides for auto new-word learning.
  struct SinglePick {
    size_t pos = 0;
    std::string reading;
    std::string word;
  };
  std::vector<SinglePick> recentSinglePicks_;
};

}  // namespace ProjectKey
