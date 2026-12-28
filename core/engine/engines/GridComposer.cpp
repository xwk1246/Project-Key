#include "engines/GridComposer.h"

#include <algorithm>
#include <optional>

#include "common/FileReads.h"
#include "model/InputMacro.h"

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

bool GridComposer::spellsWords(size_t from, size_t to) const {
  const std::vector<std::string>& readings = grid_.readings();
  if (from >= to || to > readings.size()) return false;
  return std::none_of(readings.begin() + static_cast<std::ptrdiff_t>(from), readings.begin() + static_cast<std::ptrdiff_t>(to),
                      [](const std::string& reading) { return reading[0] == '_'; });
}

bool GridComposer::appendPart(const Segment& segment, const std::string& spelled, size_t from, size_t to,
                              std::string& word, std::string& reading) const {
  const std::string& separator = grid_.readingSeparator();
  std::vector<std::string> syllables;
  for (size_t at = 0;;) {
    size_t end = spelled.find(separator, at);
    syllables.push_back(spelled.substr(at, end - at));
    if (end == std::string::npos) break;
    at = end + separator.size();
  }
  if (syllables.size() != segment.length) return false;
  std::vector<size_t> starts;
  for (size_t at = 0; at < segment.text.size();) {
    starts.push_back(at);
    NextCodePoint(segment.text, at);
  }
  starts.push_back(segment.text.size());
  if (starts.size() - 1 != segment.length) return false;
  size_t first = std::max(from, segment.start) - segment.start;
  size_t last = std::min(to, segment.start + segment.length) - segment.start;
  word += segment.text.substr(starts[first], starts[last] - starts[first]);
  for (size_t i = first; i < last; i++) reading += (reading.empty() ? "" : separator) + syllables[i];
  return true;
}

void GridComposer::learnChoice(size_t start, size_t length, const std::string& reading, const std::string& value,
                               const std::string& displaced) {
  std::string previousReading, previousValue, hanContext = decoder_.hanBefore();
  for (const Segment& before : segments_) {
    if (before.start + before.length <= start) hanContext += before.text;
    if (before.start + before.length == start) {
      previousReading = before.reading;
      previousValue = before.text;
    }
  }
  if (userModel_) {
    userModel_->observe(LatticeDecoder::UserKey(previousReading, previousValue, reading), value, LatticeDecoder::Now());
  }
  if (userChoices_ && lm_->isJapanese()) {
    userChoices_->observeKana(previousReading, reading, value);
  } else if (userChoices_) {
    const auto& readings = grid_.readings();
    std::string nextSyl = (start + length < readings.size()) ? readings[start + length] : "";
    userChoices_->observe(hanContext, nextSyl, reading, value, displaced);
  }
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
  auto hasWildcard = [&](size_t from, size_t to) {
    const std::vector<std::string>& all = grid_.readings();
    for (size_t i = from; i < to && i < all.size(); ++i) {
      if (!all[i].empty() && all[i].back() == IComposer::kAnyTone) return true;
    }
    return false;
  };
  const bool deferWildcardLonger = segment.length >= 2;
  if (!fromEnd) {
    for (size_t to = maxEnd; to > end; to--) {
      if (!deferWildcardLonger || !hasWildcard(segment.start, to)) add(segment.start, to, nullptr);
    }
    if (end > segment.start) add(segment.start, end, chosen ? &*chosen : nullptr);
    if (deferWildcardLonger) {
      for (size_t to = maxEnd; to > end; to--) {
        if (hasWildcard(segment.start, to)) add(segment.start, to, nullptr);
      }
    }
    for (size_t to = end; to > segment.start + 1; to--) add(segment.start, to - 1, nullptr);
    return;
  }
  for (size_t from = longest; from < segment.start; from++) {
    if (!deferWildcardLonger || !hasWildcard(from, end)) add(from, end, nullptr);
  }
  if (segment.start < end) add(segment.start, end, chosen ? &*chosen : nullptr);
  if (deferWildcardLonger) {
    for (size_t from = longest; from < segment.start; from++) {
      if (hasWildcard(from, end)) add(from, end, nullptr);
    }
  }
  for (size_t from = segment.start + 1; from < end; from++) {
    add(from, end, nullptr);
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
        const auto current = node->currentUnigram();
        ln.overrideValue = current.value();
        ln.overrideMacro = IsMacro(current.rawValue());
        ln.overrideScore = node->score();
        if (liftOverrides) ln.overrideLift = node->score() - current.score();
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
  decoder_.forgetRefined();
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
