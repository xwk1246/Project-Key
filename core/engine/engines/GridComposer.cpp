#include "engines/GridComposer.h"

#include <algorithm>
#include <optional>

#include "common/FileReads.h"

#ifdef __GLIBC__
#include <malloc.h>
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#endif

namespace ProjectKey {

using Formosa::Gramambular2::ReadingGrid;

GridComposer::GridComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<Formosa::Gramambular2::LanguageModel> dictionary,
                           std::shared_ptr<const Bigram> bigram,
                           std::shared_ptr<McBopomofo::UserOverrideModel> userModel, double contextWeight,
                           double trigramWeight, std::shared_ptr<const CharModel> chars, double charWeight,
                           std::shared_ptr<const PersonalModel> personal)
    : lm_(std::move(lm)),
      dictionary_(std::move(dictionary)),
      bigram_(std::move(bigram)),
      userModel_(std::move(userModel)),
      decoder_(lm_, bigram_, userModel_, contextWeight, trigramWeight, std::move(chars), charWeight,
               std::move(personal)),
      grid_(dictionary_) {}

size_t GridComposer::overflow(size_t limit) const {
  size_t count = 0;
  for (size_t i = 0; i + 1 < segments_.size() && grid_.length() - count > limit; i++) {
    count = segments_[i].start + segments_[i].length;
  }
  return count;
}

void GridComposer::setTextBefore(const std::string& text) {
  decoder_.setTextBefore(text);
  walk();
}

std::string GridComposer::text() const {
  std::string result;
  for (const Segment& segment : segments_) result += segment.text;
  return result;
}

std::string GridComposer::readingsBetween(size_t from, size_t to) const {
  const std::vector<std::string>& readings = grid_.readings();
  std::string typed = readings[from];
  for (size_t i = from + 1; i < to; i++) typed += grid_.readingSeparator() + readings[i];
  return typed;
}

void GridComposer::addSpanChoices(const Segment& segment, bool fromEnd, Choices& found,
                                  const std::function<void(size_t, size_t, const Candidate*)>& add) {
  size_t end = segment.start + segment.length;
  const std::vector<ReadingGrid::Span>& spans = grid_.spans();
  const auto node = segment.start < spans.size() ? spans[segment.start].nodeOf(segment.length) : nullptr;
  size_t readings = grid_.readings().size();
  size_t maxEnd = std::min(readings, segment.start + ReadingGrid::kMaximumSpanLength);
  size_t longest = end > ReadingGrid::kMaximumSpanLength ? end - ReadingGrid::kMaximumSpanLength : 0;
  bool longer = fromEnd ? longest < segment.start : end < maxEnd;
  bool leadChosen = longer && !segment.text.empty() && !segment.reading.empty() && segment.reading[0] != '_' &&
                    !(node && node->isOverridden());
  std::optional<Candidate> chosen;
  if (leadChosen) {
    std::string typed = readingsBetween(segment.start, end);
    for (const Candidate& candidate : grid_.candidatesAt(segment.start)) {
      if (candidate.reading == typed && candidate.value == segment.text) {
        chosen.emplace(candidate);
        found.emplace_back(segment.start, candidate);
        break;
      }
    }
  }
  if (!fromEnd) {
    for (size_t to = maxEnd; to > end; to--) add(segment.start, to, nullptr);
    for (size_t to = end; to > segment.start; to--) add(segment.start, to, to == end && chosen ? &*chosen : nullptr);
    return;
  }
  for (size_t from = longest; from < segment.start; from++) add(from, end, nullptr);
  for (size_t from = segment.start; from < end; from++) {
    add(from, end, from == segment.start && chosen ? &*chosen : nullptr);
  }
}

Lattice GridComposer::gridLattice(bool liftOverrides) const {
  const std::vector<ReadingGrid::Span>& spans = grid_.spans();
  Lattice lattice;
  lattice.length = spans.size();
  lattice.unitReadings = grid_.readings();
  lattice.nodes.reserve(spans.size() * 3);
  for (size_t start = 0; start < spans.size(); start++) {
    for (size_t length = 1; length <= spans[start].maxLength(); length++) {
      const ReadingGrid::NodePtr& node = spans[start].nodeOf(length);
      if (!node || (!liftOverrides && node->unigrams().empty())) continue;
      LatticeNode ln;
      ln.start = start;
      ln.length = length;
      ln.unitCount = length;
      ln.reading = node->reading();
      ln.punctuation = !ln.reading.empty() && ln.reading[0] == '_';
      ln.overridden = node->isOverridden();
      if (ln.overridden) {
        ln.overrideValue = node->value();
        ln.overrideScore = node->score();
        if (liftOverrides) ln.overrideLift = node->score() - node->currentUnigram().score();
      }
      if (!ln.overridden || !liftOverrides) {
        ln.unigramsRef = &node->unigrams();
        ln.unigramOwner = node;
      }
      lattice.nodes.push_back(std::move(ln));
    }
  }
  return lattice;
}

bool GridComposer::forgetChoice(const Segment& segment, const std::string& value, bool fromEnd) {
  if (!userChoices_) return false;
  std::string reading = readingOf(segment, value, fromEnd);
  if (reading.empty()) reading = segment.reading;
  if (!userChoices_->forget(reading, value)) return false;
  walk();
  return true;
}

void GridComposer::releaseMemory() {
  if (!FileReads::kComposersKeepPages) {
    if (bigram_) bigram_->releasePages();
    if (lm_) lm_->releasePages();
  }
  FileReads::DropCache();
  decoder_.clearMemory();
#ifdef __GLIBC__
  malloc_trim(0);
#elif defined(__APPLE__)
  malloc_zone_pressure_relief(nullptr, 0);
#endif
}

}  // namespace ProjectKey
