// Independent Japanese (romaji / Zhuyin-kana / JIS kana) composition engine.
// Owns kana spelling tables, open romaji buffer, F6-F10 form conversion, and
// kana-grid decoding via the shared LatticeDecoder.
// Zero dependencies on zhuyin/ or pinyin/.
#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/Client.h"
#include "engines/GridComposer.h"
#include "model/SentenceModel.h"
#include "Mandarin/Mandarin.h"

namespace ProjectKey {

class JapaneseComposer final : public GridComposer {
 public:
  // japaneseMode: 1 = romaji, 2 = Zhuyin-kana, 3 = JIS kana.
  // mandarinLm provides McBopomofo's _kana_ romaji table (used by modes 1 and 2).
  JapaneseComposer(std::shared_ptr<Lexicon> japaneseLm,
                   std::shared_ptr<Lexicon> mandarinLm = nullptr,
                   std::shared_ptr<const Bigram> bigram = nullptr,
                   std::shared_ptr<McBopomofo::UserOverrideModel> userModel = nullptr,
                   int japaneseMode = 1,
                   const Formosa::Mandarin::BopomofoKeyboardLayout* zhuyinLayout =
                       Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout());

  // Cross-mode helpers used by Controller for Tab-offer detection/preview.
  static std::optional<std::string> RomajiToKana(const std::shared_ptr<Lexicon>& mandarinLm,
                                                 const std::string& keys);
  static bool HasJapaneseWords(Lexicon& japaneseLm, const std::string& kana);
  static std::string ConvertKanaText(std::shared_ptr<Lexicon> japaneseLm,
                                     std::shared_ptr<const Bigram> japaneseBigram,
                                     const std::string& kana);
  static void InsertKana(IComposer& composer, const std::string& kana, std::string letters = "");

  bool isEmpty() const override { return grid_.length() == 0; }
  bool hasPendingReading() const override { return false; }
  bool isReadingKey(char key) const override;
  bool isToneKey(char key) const override;
  bool isSyllableKeys(const std::string& keys) const override {
    (void)keys;
    return false;
  }

  KeyResult typeReadingKey(char key, bool singleSyllable = false) override {
    (void)key;
    (void)singleSyllable;
    return KeyResult::kInvalid;
  }
  KeyResult completeWithFirstTone() override { return KeyResult::kInvalid; }
  bool insertPunctuation(char key, bool control = false) override;
  bool hasPunctuation(char key, bool control = false) const override {
    return !punctuationReading(key, control).empty();
  }
  std::string punctuationReading(char key, bool control = false) const override;
  bool insertSymbols(const std::string& reading, const std::string& letters = "") override;
  bool insertLiteral(const std::string& text) override;
  bool backspace() override;
  bool deleteForward() override;

  std::string popFront(size_t count) override;
  std::optional<size_t> undoChoice() override;

  void setCursor(size_t cursor) override;
  void clearPendingReading() override { romaji_.clear(); }
  void showSymbols() override {}
  void endOpenSyllable() override {}

  void clear() override;
  // Japanese's own model (japanese-sentence.bin), which reranks JapanesePaths' best paths.
  void setSentenceModel(std::shared_ptr<const SentenceModel> sentences) override;
  void setOpenWord(bool openWord) override { (void)openWord; }
  bool refinePending() const override { return false; }
  bool refine() override { return false; }
  void setUserChoices(std::shared_ptr<UserChoices> userChoices) override;
  bool forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd = false) override;

  std::string pendingReading() const override { return ""; }
  std::string shownReading() const override { return ""; }
  std::string openSpelling() const override { return ""; }

  std::optional<std::pair<std::string, std::string>> wordIn(size_t from, size_t to) const override;
  std::string ownReading(const std::string& reading, const std::string& word,
                         std::vector<std::string>* spelling = nullptr) const override {
    (void)word;
    (void)spelling;
    return reading;
  }
  void setLearning(bool enabled) { learning_ = enabled; }
  void setTraditional(bool enabled) { traditional_ = enabled; }
  void beginConversion();
  std::string candidateNote(const Segment& segment, const std::string& word) const;
  std::string correction() const;
  std::string nextCompletion(const std::string& previous) const;
  bool cancelConversion();
  Segment initialConversion() const;
  std::optional<Segment> conversionSpan(size_t start, size_t end) const;
  std::optional<Segment> segmentFrom(size_t start) const override;
  std::vector<std::string> candidates(const Segment& segment, bool fromEnd = false) override;
  std::string readingOf(const Segment& segment, const std::string& value, bool fromEnd = false) override;
  void reloadWords() override;
  bool choose(const Segment& segment, const std::string& value, bool fromEnd = false) override;

  // The kana keys: a key typed as romaji, Zhuyin-kana or JIS kana, the romaji still open turned into kana,
  // F6 to F10's kana and width forms of the composition, and the punctuation key a JIS kana key stands for.
  bool typeModeKey(const KeyEvent& event, char asciiKey);
  void flushPendingInput();
  bool supportsKanaForm(Key key) const;
  std::string convertKanaForm(Key key) const;
  char mapPunctuationKey(char key) const;

 private:
  void loadKanaTable();
  std::string kanaUnit(const KeyEvent& event, char key) const;
  std::string kanaOf(const std::string& spelling) const;
  void putKana(size_t units, const std::string& kana);
  void typeKana(const std::string& unit);
  void insertKanaInternal(const std::string& kana, std::string letters);
  bool insertReading(const std::string& reading, const std::string& letters = "");
  void deleteReadingBeforeCursor();
  bool deleteReadingAfterCursor();
  Choices choices(const Segment& segment, bool fromEnd);
  void walk() override;

  std::shared_ptr<Lexicon> mandarinLm_;

  void addNames(Lattice& lattice) const;
  void useLearned();
  void rankByContext(const Segment& segment, std::vector<std::string>& values) const;
  std::shared_ptr<const SentenceModel> sentences_;
  SentenceModel::Cache sentenceCache_;
  bool learning_ = true;
  bool traditional_ = false;
  bool converting_ = false;
  int japaneseMode_ = 1;
  const Formosa::Mandarin::BopomofoKeyboardLayout* zhuyinLayout_ = nullptr;
  std::map<std::string, std::string> kana_;
  std::vector<std::string> romaji_;

  struct Choice {
    size_t start = 0, length = 0;
    std::vector<std::string> readings, letters;
  };
  std::vector<Choice> undoableChoices_;
};

}  // namespace ProjectKey
