// What the composers built on McBopomofo's ReadingGrid share (Zhuyin's and 日's): the grid with the
// letters typed for each reading, the walk's segments, and turning the grid into a Lattice for the
// shared LatticeDecoder. Pinyin builds its own lattice and does not use it.
#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engines/IComposer.h"
#include "model/Bigram.h"
#include "model/LatticeDecoder.h"
#include "model/Lexicon.h"
#include "model/UserChoices.h"
#include "UserOverrideModel.h"
#include "gramambular2/reading_grid.h"

namespace ProjectKey {

class GridComposer : public IComposer {
 public:
  size_t cursor() const override { return grid_.cursor(); }
  size_t readingCount() const override { return grid_.length(); }
  size_t overflow(size_t limit) const override;
  void setTextBefore(const std::string& text) override;
  void setDeferredRerank(bool deferred) override { decoder_.setDeferredRerank(deferred); }
  void setProfile(Profile profile) override { decoder_.setProfile(profile); }
  const std::vector<Segment>& segments() const override { return segments_; }
  std::string text() const override;
  std::string typedLetters(size_t index) const override { return index < typed_.size() ? typed_[index] : ""; }

 protected:
  using Candidate = Formosa::Gramambular2::ReadingGrid::Candidate;
  using Choices = std::vector<std::pair<size_t, Candidate>>;

  // dictionary: what the grid reads its words from; lm itself, or a model over it.
  GridComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<Formosa::Gramambular2::LanguageModel> dictionary,
               std::shared_ptr<const Bigram> bigram, std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
               double contextWeight, double trigramWeight, std::shared_ptr<const CharModel> chars, double charWeight,
               std::shared_ptr<const PersonalModel> personal);

  // Decodes the grid again into segments_ and segmentWords_.
  virtual void walk() = 0;

  // The readings from `from` up to `to`, joined as the grid joins a word's.
  std::string readingsBetween(size_t from, size_t to) const;
  // Whether the readings from `from` up to `to` are all of words, none of punctuation.
  bool spellsWords(size_t from, size_t to) const;
  // Adds to word and reading what wordIn's range takes of the segment, whose reading is `spelled`: false when its
  // text is not a character per reading, which leaves nothing to tell them apart by.
  bool appendPart(const Segment& segment, const std::string& spelled, size_t from, size_t to, std::string& word,
                  std::string& reading) const;
  // The user model and the user's choices learn a pick that is not `displaced`, what was there, after what the walk
  // has before it.
  void learnChoice(size_t start, size_t length, const std::string& reading, const std::string& value,
                   const std::string& displaced);
  // The spans a segment's candidates come from, longest first: those starting where it starts, or with
  // fromEnd those ending where it ends. add(from, to, skip) lists one span's candidates, leaving out skip:
  // the word the walk picked for the segment, put first when longer spans would push it down.
  void addSpanChoices(const Segment& segment, bool fromEnd, Choices& found,
                      const std::function<void(size_t from, size_t to, const Candidate* skip)>& add);
  // The grid's nodes as a Lattice of syllable coordinates. liftOverrides: an overridden node carries how much
  // the override raised it (LatticeNode::overrideLift) instead of its unigrams; otherwise both are kept, and
  // nodes without unigrams left out.
  Lattice gridLattice(bool liftOverrides) const;
  // Forgets the learned choice of value for the segment, by the reading it has there.
  bool forgetChoice(const Segment& segment, const std::string& value, bool fromEnd);
  // Hands back pages and memory the composition held, once it is cleared.
  void releaseMemory();

  std::shared_ptr<Lexicon> lm_;
  std::shared_ptr<Formosa::Gramambular2::LanguageModel> dictionary_;
  std::shared_ptr<const Bigram> bigram_;
  std::shared_ptr<McBopomofo::UserOverrideModel> userModel_;
  std::shared_ptr<UserChoices> userChoices_;
  LatticeDecoder decoder_;
  Formosa::Gramambular2::ReadingGrid grid_;
  std::vector<std::string> typed_;  // the letters typed for each reading
  std::vector<Segment> segments_;
  std::vector<std::vector<std::string>> segmentWords_;
};

}  // namespace ProjectKey
