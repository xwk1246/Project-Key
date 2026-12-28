// Thin facade over the independent composition engines (ZhuyinComposer, PinyinComposer,
// JapaneseComposer) sharing IComposer + Lexicon + LatticeDecoder.
// Keeps external front ends, evaluators, and tests source-compatible with the original Composer API.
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
#include "model/Lexicon.h"
#include "Mandarin/Mandarin.h"
#include "model/PersonalModel.h"
#include "model/SentenceModel.h"
#include "model/UserChoices.h"
#include "UserOverrideModel.h"
#include "model/Reading.h"

namespace ProjectKey {

class Composer final : public IComposer {
 public:
  explicit Composer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram = nullptr,
                    std::shared_ptr<McBopomofo::UserOverrideModel> userModel = nullptr,
                    double contextWeight = kContextWeight, double trigramWeight = kTrigramWeight,
                    std::shared_ptr<const CharModel> chars = nullptr,
                    double charWeight = kCharWeight,
                    std::shared_ptr<const PersonalModel> personal = nullptr, bool abbreviated = true,
                    bool omitTones = false, bool fuzzy = false,
                    const Formosa::Mandarin::BopomofoKeyboardLayout* layout =
                        Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout(),
                    Romanization romanization = Romanization::kNone);
  ~Composer() override;
  Composer(Composer&&) noexcept;
  Composer& operator=(Composer&&) noexcept;

  static constexpr double kContextWeight = LatticeDecoder::kContextWeight;
  static constexpr double kTrigramWeight = LatticeDecoder::kTrigramWeight;
  static constexpr double kCharWeight = LatticeDecoder::kCharWeight;
  static constexpr char kAnyTone = LatticeDecoder::kAnyTone;
  static constexpr double kSentenceWeight = LatticeDecoder::kSentenceWeight;
  static constexpr double kChatSentenceWeight = LatticeDecoder::kChatSentenceWeight;
  static constexpr size_t kSentencePaths = LatticeDecoder::kSentencePaths;
  static constexpr int kSentenceJoins = LatticeDecoder::kSentenceJoins;
  static constexpr size_t kSentenceProposals = LatticeDecoder::kSentenceProposals;
  static constexpr double kSentenceProposalGain = LatticeDecoder::kSentenceProposalGain;
  static constexpr double kSentenceFunctionWorse = LatticeDecoder::kSentenceFunctionWorse;
  static constexpr double kSentenceProposalMargin = LatticeDecoder::kSentenceProposalMargin;
  static constexpr int kSentenceProposalRounds = LatticeDecoder::kSentenceProposalRounds;
  static constexpr double kSentencePairGap = LatticeDecoder::kSentencePairGap;
  static constexpr double kSentenceSkipGap = LatticeDecoder::kSentenceSkipGap;
  static constexpr double kSentenceSwapMargin = LatticeDecoder::kSentenceSwapMargin;
  static constexpr double kRareReadingSwap = LatticeDecoder::kRareReadingSwap;
  static constexpr double kReadingWeight = LatticeDecoder::kReadingWeight;
  static constexpr double kReadingCap = LatticeDecoder::kReadingCap;
  static constexpr double kRecurBonus = LatticeDecoder::kRecurBonus;
  static constexpr double kSentenceDoubtfulGap = LatticeDecoder::kSentenceDoubtfulGap;
  static constexpr double kSentencePathPruneGap = LatticeDecoder::kSentencePathPruneGap;
  static constexpr double kSandhiPenalty = LatticeDecoder::kSandhiPenalty;
  static constexpr double kWalkBeam = LatticeDecoder::kWalkBeam;

  bool isEmpty() const override { return impl_->isEmpty(); }
  bool hasPendingReading() const override { return impl_->hasPendingReading(); }
  bool isReadingKey(char key) const override { return impl_->isReadingKey(key); }
  bool isToneKey(char key) const override { return impl_->isToneKey(key); }
  bool isSyllableKeys(const std::string& keys) const override { return impl_->isSyllableKeys(keys); }

  KeyResult typeReadingKey(char key, bool singleSyllable = false) override {
    return impl_->typeReadingKey(key, singleSyllable);
  }
  KeyResult completeWithFirstTone() override { return impl_->completeWithFirstTone(); }
  bool insertPunctuation(char key, bool control = false) override {
    return impl_->insertPunctuation(key, control);
  }
  bool hasPunctuation(char key, bool control = false) const override {
    return impl_->hasPunctuation(key, control);
  }
  std::string punctuationReading(char key, bool control = false) const override {
    return impl_->punctuationReading(key, control);
  }
  bool insertSymbols(const std::string& reading, const std::string& letters = "") override {
    return impl_->insertSymbols(reading, letters);
  }
  bool insertLiteral(const std::string& text) override { return impl_->insertLiteral(text); }
  bool backspace() override { return impl_->backspace(); }
  bool deleteForward() override { return impl_->deleteForward(); }

  size_t overflow(size_t limit) const override { return impl_->overflow(limit); }
  std::string popFront(size_t count) override { return impl_->popFront(count); }
  std::optional<size_t> undoChoice() override { return impl_->undoChoice(); }

  size_t cursor() const override { return impl_->cursor(); }
  size_t readingCount() const override { return impl_->readingCount(); }
  void setCursor(size_t cursor) override { impl_->setCursor(cursor); }
  void clearPendingReading() override { impl_->clearPendingReading(); }
  void showSymbols() override { impl_->showSymbols(); }
  void endOpenSyllable() override { impl_->endOpenSyllable(); }

  void setTextBefore(const std::string& text) override { impl_->setTextBefore(text); }
  void clear() override { impl_->clear(); }
  void setSentenceModel(std::shared_ptr<const SentenceModel> sentences) override {
    impl_->setSentenceModel(std::move(sentences));
  }
  void setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) override {
    impl_->setBidirectionalModel(std::move(bidirectional));
  }
  void setDeferredRerank(bool deferred) override { impl_->setDeferredRerank(deferred); }
  void setRerankOpen(bool rerankOpen) override { impl_->setRerankOpen(rerankOpen); }
  void setOpenWord(bool openWord) override { impl_->setOpenWord(openWord); }
  bool refinePending() const override { return impl_->refinePending(); }
  bool refine() override { return impl_->refine(); }
  RefineJob refineJob() override { return impl_->refineJob(); }
  void setUserChoices(std::shared_ptr<UserChoices> userChoices) override {
    impl_->setUserChoices(std::move(userChoices));
  }
  bool forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd = false) override {
    return impl_->forgetLearnedWord(segment, value, fromEnd);
  }
  void setProfile(Profile profile) override { impl_->setProfile(profile); }

  const std::vector<Segment>& segments() const override { return impl_->segments(); }
  std::string pendingReading() const override { return impl_->pendingReading(); }
  std::string shownReading() const override { return impl_->shownReading(); }
  std::string openSpelling() const override { return impl_->openSpelling(); }
  std::string text() const override { return impl_->text(); }
  std::string typedLetters(size_t index) const override { return impl_->typedLetters(index); }

  std::optional<std::pair<std::string, std::string>> wordIn(size_t from, size_t to) const override {
    return impl_->wordIn(from, to);
  }
  std::string ownReading(const std::string& reading, const std::string& word,
                         std::vector<std::string>* spelling = nullptr) const override {
    return impl_->ownReading(reading, word, spelling);
  }
  std::optional<Segment> segmentFrom(size_t start) const override { return impl_->segmentFrom(start); }
  std::vector<std::string> candidates(const Segment& segment, bool fromEnd = false) override {
    return impl_->candidates(segment, fromEnd);
  }
  std::string readingOf(const Segment& segment, const std::string& value, bool fromEnd = false) override {
    return impl_->readingOf(segment, value, fromEnd);
  }
  void reloadWords() override { impl_->reloadWords(); }
  bool choose(const Segment& segment, const std::string& value, bool fromEnd = false) override {
    return impl_->choose(segment, value, fromEnd);
  }

 private:
  std::unique_ptr<IComposer> impl_;
};

}  // namespace ProjectKey
