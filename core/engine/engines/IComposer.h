// Pure polymorphic interface shared by all independent composition engines
// (ZhuyinComposer, PinyinComposer, JapaneseComposer).
// Keeps Controller and external front ends decoupled from language-specific
// buffer, segmentation, and lattice-building internals. What only one engine does
// (日's kana keys, Zhuyin's inline English, 拼音's spellings) stays on that engine.
#pragma once

#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "model/LatticeDecoder.h"
#include "model/SentenceModel.h"
#include "model/UserChoices.h"

namespace ProjectKey {

class IComposer {
 public:
  using Profile = DecodeProfile;
  static constexpr char kAnyTone = LatticeDecoder::kAnyTone;

  // The syllables of a candidate's reading: '-' joins them, but is the key itself in a mark's (_literal_-).
  static size_t SyllableCount(const std::string& reading) {
    return reading.starts_with('_') ? 1 : static_cast<size_t>(std::count(reading.begin(), reading.end(), '-')) + 1;
  }

  enum class KeyResult { kHandled, kInvalid };

  virtual ~IComposer() = default;

  // State queries.
  virtual bool isEmpty() const = 0;
  virtual bool hasPendingReading() const = 0;
  virtual bool isReadingKey(char key) const = 0;
  virtual bool isToneKey(char key) const = 0;
  virtual bool isSyllableKeys(const std::string& keys) const = 0;

  // Editing operations.
  virtual KeyResult typeReadingKey(char key, bool singleSyllable = false) = 0;
  virtual KeyResult completeWithFirstTone() = 0;
  // Types keys one after another, Space ending a syllable with the first tone; false if any was not a reading key.
  virtual bool typeKeys(const std::string& keys) {
    bool valid = true;
    for (char key : keys) valid = (key == ' ' ? completeWithFirstTone() : typeReadingKey(key)) != KeyResult::kInvalid && valid;
    return valid;
  }
  virtual bool insertPunctuation(char key, bool control = false) = 0;
  virtual bool hasPunctuation(char key, bool control = false) const = 0;
  // The reading of the marks a punctuation key types, as the language model has them; empty for none.
  virtual std::string punctuationReading(char key, bool control = false) const = 0;
  virtual bool insertSymbols(const std::string& reading, const std::string& letters = "") = 0;
  virtual bool insertLiteral(const std::string& text) = 0;
  virtual bool backspace() = 0;
  virtual bool deleteForward() = 0;
  virtual size_t overflow(size_t limit) const = 0;
  virtual std::string popFront(size_t count) = 0;
  virtual std::optional<size_t> undoChoice() = 0;

  // Cursor & open syllable lifecycle.
  virtual size_t cursor() const = 0;
  virtual size_t readingCount() const = 0;
  virtual void setCursor(size_t cursor) = 0;
  virtual void clearPendingReading() = 0;
  virtual void showSymbols() = 0;
  virtual void endOpenSyllable() = 0;

  // Context & model configuration.
  virtual void setTextBefore(const std::string& text) = 0;
  virtual void clear() = 0;
  virtual void setSentenceModel(std::shared_ptr<const SentenceModel> sentences) = 0;
  virtual void setBidirectionalModel(std::shared_ptr<const SentenceModel>) {}
  virtual void setDeferredRerank(bool deferred) = 0;
  // Whether a syllable still open is reranked with the rest: once a key, too much for the thread that takes the keys.
  virtual void setRerankOpen(bool) {}
  virtual void setOpenWord(bool openWord) = 0;
  virtual bool refinePending() const = 0;
  virtual bool refine() = 0;
  // The rerank refine() would do, as a job for another thread (RefineCoordinator) that touches nothing of the
  // composer's. It returns what shows its result, to call on the composer's thread: true if the text changed, and
  // nothing shown if the composition changed in the meantime. Empty when there is nothing to rerank, or when the
  // composer reranks only in refine().
  using RefineJob = std::function<std::function<bool()>(const CancelToken&)>;
  virtual RefineJob refineJob() { return {}; }
  virtual void setUserChoices(std::shared_ptr<UserChoices> userChoices) = 0;
  virtual bool forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd = false) = 0;
  virtual void setProfile(Profile profile) = 0;

  // Composition output & preedit inspection.
  virtual const std::vector<Segment>& segments() const = 0;
  virtual std::string pendingReading() const = 0;
  virtual std::string shownReading() const = 0;
  virtual std::string openSpelling() const = 0;
  virtual std::string text() const = 0;
  virtual std::string typedLetters(size_t index) const = 0;

  // Dictionary & candidate selection.
  virtual std::optional<std::pair<std::string, std::string>> wordIn(size_t from, size_t to) const = 0;
  virtual std::string ownReading(const std::string& reading, const std::string& word,
                                 std::vector<std::string>* spelling = nullptr) const = 0;
  virtual std::optional<Segment> segmentFrom(size_t start) const = 0;
  virtual std::vector<std::string> candidates(const Segment& segment, bool fromEnd = false) = 0;
  virtual std::string readingOf(const Segment& segment, const std::string& value, bool fromEnd = false) = 0;
  virtual void reloadWords() = 0;
  virtual bool choose(const Segment& segment, const std::string& value, bool fromEnd = false) = 0;
};

}  // namespace ProjectKey
