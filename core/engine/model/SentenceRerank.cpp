#include "model/SentenceRerank.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "common/FileReads.h"
#include "common/Utf8.h"
#include "model/InputMacro.h"
#include "model/Lexicon.h"

namespace ProjectKey {

namespace {

constexpr size_t kSentenceBeforeStep = 16;
constexpr double kCoveredSingleBigramDiscount = 0.75;
constexpr double kCoveredSingleSplitPenalty = 0.3;
constexpr double kDetachedSuffixPenalty = 1.0;
// Log10 ratios: roughly 2:1 for local character evidence, 3:1 for
// the original walk, and 30:1 before protecting a split compound.
constexpr double kLocalEvidence = 0.3;
constexpr double kWalkEvidence = 0.5;
constexpr double kCompoundEvidence = 1.5;
constexpr double kPronounMargin = 5.0;
constexpr std::u32string_view kParticles = U"的得地";

bool Holds(std::u32string_view group, uint32_t point) {
  return group.find(static_cast<char32_t>(point)) != std::u32string_view::npos;
}

bool IsPronoun(const std::string& s) { return s == "他" || s == "她" || s == "它" || s == "牠" || s == "祂"; }

uint32_t HashSpanWord(std::string_view value, size_t start, size_t length) {
  uint32_t h = 2166136261u;
  for (unsigned char c : value) h = (h ^ c) * 16777619u;
  h = (h ^ static_cast<uint32_t>(start)) * 16777619u;
  h = (h ^ static_cast<uint32_t>(length)) * 16777619u;
  return h == 0 ? 1u : h;
}

}  // namespace

uint32_t UnreadToken(std::u32string_view text, size_t i) {
  auto isDigit = [&](size_t at) {
    return at < text.size() && ((text[at] >= U'0' && text[at] <= U'9') || (text[at] >= U'０' && text[at] <= U'９'));
  };
  auto digit = [&](size_t at) {  // or the point between two, as in 3.5
    return isDigit(at) || (at > 0 && at < text.size() && (text[at] == U'.' || text[at] == U'．') && isDigit(at - 1) && isDigit(at + 1));
  };
  if (digit(i)) {
    return i + 1 < text.size() && !digit(i + 1) ? SentenceModel::kStartToken : SentenceModel::kEndToken;
  }
  // Sentence-ending punctuation matches prepare.py's BREAK boundary ([SEP]); trailing pause
  // punctuation at the end of the composition is also mapped to [SEP] so clause-final particles
  // (e.g. 嗎/呢/吧/啊 before ？/！/。/， at composition end) are not penalized as before [UNK].
  constexpr std::u32string_view kSentenceEndPunct = U"。！？；!?;";
  if (Holds(kSentenceEndPunct, text[i])) return SentenceModel::kEndToken;
  constexpr std::u32string_view kTrailingClausePunct = U"，、：,:";
  if (i + 1 == text.size() && Holds(kTrailingClausePunct, text[i])) return SentenceModel::kEndToken;
  return SentenceModel::kUnknownToken;
}

size_t PrefixStart(size_t prefix, size_t text, int context) {
  size_t room = static_cast<size_t>(std::max(0, context - 1 - static_cast<int>(text)));
  size_t start = prefix > room ? prefix - room : 0;
  return std::min(prefix, (start + kSentenceBeforeStep - 1) / kSentenceBeforeStep * kSentenceBeforeStep);
}

LatticeDecoder::Rerank::Rerank(LatticeDecoder& decoder, Walk& walk, const std::vector<uint32_t>& prefix)
    : decoder_(decoder),
      walk_(walk),
      sentences_(*decoder.sentences_),
      prefix_(prefix),
      weight_(decoder.sentenceWeight()),
      startingAt_(walk.length() + 1),
      longWordAt_(walk.length(), -1) {
  for (size_t c = 0; c < walk.choices().size(); c++) startingAt_[walk.choices()[c].start].push_back(static_cast<int>(c));
  for (int c : walk.path()) {
    const Walk::Choice& word = choice(c);
    if (word.unitCount >= 3 && !word.node->punctuation && !word.node->overridden) longWordAt_[word.start] = c;
  }
}

void LatticeDecoder::Rerank::run(std::vector<bool>& doubtful, std::vector<SentenceAlternative>& alternatives) {
  scoreRemainders();
  gatherPaths();
  if (!scorePaths()) return;
  joinDifferences();
  tryProposals();
  applyBidirectional();
  size_t chosen = best_;
  if (decoder_.bigram_ && best_ != walkScored_ &&
      (fused_[best_] - fused_[walkScored_] < kSentenceSwapMargin ||
       (decoder_.chars_ && !decoder_.lexicon_->isJapanese() && weakReplacement()))) {
    chosen = walkScored_;
  }
  walk_.setPath(uniquePaths_[scored_[chosen]].indices);
  markAlternatives(chosen, doubtful, alternatives);
}

void LatticeDecoder::Rerank::scoreRemainders() {
  const std::vector<Walk::Choice>& choices = walk_.choices();
  const size_t n = walk_.length();
  slot_.resize(choices.size());
  for (size_t e = 0; e <= n; e++) {
    const std::vector<int>& ending = walk_.endingAt(e);
    for (size_t j = 0; j < ending.size(); j++) slot_[ending[j]] = static_cast<int>(j);
  }
  rest_.resize(choices.size());
  following_.resize(choices.size());
  const Walk::UnigramTerms endTerms = walk_.unigramTerms(kEndScore);
  struct Next {
    int next = -1;
    bool certain = false;
    Walk::PairLookup pair;
    double fixedAdd = 0.0;
  };
  std::vector<Next> nexts;
  for (int c = static_cast<int>(choices.size()) - 1; c >= 0; c--) {
    walk_.checkCancel();
    const Walk::Choice& word = choices[c];
    std::vector<double>& rest = rest_[c];
    rest.assign(word.states.size(), -INFINITY);
    following_[c].assign(word.states.size(), -1);
    const bool fixedChar = walk_.fixesCharContext(word);
    size_t end = word.start + word.length;
    if (end == n) {
      Walk::PairLookup endPair = walk_.lookupPair(word.id, walk_.boundary(), endTerms.term, endTerms.noPairScore);
      double fixedCharScore = fixedChar ? walk_.charScore(nullptr, word.chars, Walk::EndChars()) : 0.0;
      for (size_t k = 0; k < word.states.size(); k++) {
        if (!std::isfinite(word.states[k].best)) continue;
        int p = word.states[k].previous;
        uint32_t first = p >= 0 ? choices[p].id : walk_.opening();
        double cScore = fixedChar ? fixedCharScore : walk_.charScore(p >= 0 ? &choices[p].chars : &walk_.openingChars(), word.chars, Walk::EndChars());
        rest[k] = walk_.scoreWithPair(first, word.id, walk_.boundary(), endPair, endTerms.term) + cScore;
      }
      continue;
    }
    nexts.clear();
    nexts.reserve(startingAt_[end].size());
    for (int next : startingAt_[end]) {
      const Walk::Choice& nc = choices[next];
      if (walk_.learned(c, nc)) {
        nexts.push_back({next, true, {}, 0.0});
      } else {
        double fixedAdd = walk_.fixedStep(c, nc, fixedChar);
        nexts.push_back({next, false, walk_.lookupPair(word.id, nc.id, nc.unigramTerm, nc.noPairScore), fixedAdd});
      }
    }
    for (size_t k = 0; k < word.states.size(); k++) {
      if (!std::isfinite(word.states[k].best)) continue;
      int p = word.states[k].previous;
      uint32_t first = p >= 0 ? choices[p].id : walk_.opening();
      const InlineChars* beforeLast = fixedChar ? nullptr : (p >= 0 ? &choices[p].chars : &walk_.openingChars());
      for (const Next& item : nexts) {
        int next = item.next;
        double step = 0.0;
        if (!item.certain) {
          const Walk::Choice& nc = choices[next];
          step = walk_.scoreWithPair(first, word.id, nc.id, item.pair, nc.unigramTerm) + item.fixedAdd +
                 (fixedChar ? 0.0 : walk_.charScore(beforeLast, word.chars, nc.chars));
        }
        if (step + rest_[next][slot_[c]] > rest[k]) {
          rest[k] = step + rest_[next][slot_[c]];
          following_[c][k] = next;
        }
      }
    }
  }
}

std::vector<std::pair<double, LatticeDecoder::Rerank::Path>> LatticeDecoder::Rerank::pathsThroughWords() {
  const std::vector<Walk::Choice>& choices = walk_.choices();
  std::vector<std::pair<double, Path>> paths;
  throughTotal_.assign(choices.size(), -INFINITY);
  for (size_t c = 0; c < choices.size(); c++) {
    const std::vector<WalkState>& states = choices[c].states;
    if (states.empty()) continue;
    size_t k = 0;
    for (size_t j = 1; j < states.size(); j++) {
      if (states[j].best + rest_[c][j] > states[k].best + rest_[c][k]) k = j;
    }
    double total = states[k].best + rest_[c][k];
    if (!std::isfinite(total)) continue;
    throughTotal_[c] = total;
    Path through;
    for (int at = static_cast<int>(c), state = static_cast<int>(k); at >= 0;) {
      through.insert(through.begin(), at);
      const WalkState& s = choices[at].states[state];
      at = s.previous;
      state = s.back;
    }
    for (int at = static_cast<int>(c), state = static_cast<int>(k); following_[at][state] >= 0;) {
      int next = following_[at][state];
      state = slot_[at];
      at = next;
      through.push_back(at);
    }
    paths.emplace_back(total, std::move(through));
  }
  std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  return paths;
}

double LatticeDecoder::Rerank::adjustedWalk(double walkScore, const Path& path) const {
  double adjusted = walkScore;
  for (size_t i = 1; i < path.size(); i++) {
    const Walk::Choice& previous = choice(path[i - 1]);
    const Walk::Choice& current = choice(path[i]);
    if (current.unitCount != 1 || current.node->overridden ||
        previous.node->punctuation || current.node->punctuation || walk_.learned(path[i - 1], current)) {
      continue;
    }
    if (previous.unitCount != 1) {
      // A sentence model can prefer a common homophone detached from a longer
      // dictionary word (候選字 -> 候選 + 資). Require stronger evidence only
      // when the walk's prefix and input span are unchanged.
      int original = longWordAt_[previous.start];
      if (original >= 0 && !previous.node->overridden) {
        const Walk::Choice& word = choice(original);
        const std::string& whole = walk_.spelling(word);
        const std::string& head = walk_.spelling(previous);
        if (word.length == previous.length + current.length && word.unitCount == previous.unitCount + 1 &&
            whole.starts_with(head) && std::string_view(whole).substr(head.size()) != walk_.spelling(current)) {
          adjusted -= kDetachedSuffixPenalty;
        }
      }
      continue;
    }
    if (!walk_.isCovered(previous.start, current.start + current.length)) continue;
    if (decoder_.bigram_) {
      uint32_t first = i >= 2 ? choice(path[i - 2]).id : walk_.opening();
      double lift = decoder_.wordScore(first, previous.id, current.id, current.unigramScore) - (current.unigramScore + walk_.logBackoff());
      if (lift > 0) adjusted -= kCoveredSingleBigramDiscount * lift;
    }
    adjusted -= kCoveredSingleSplitPenalty;
  }
  return adjusted;
}

double LatticeDecoder::Rerank::walkScoreOf(const Path& path) const {
  double total = 0;
  for (size_t i = 0; i <= path.size(); i++) {
    const int previous = i > 0 ? path[i - 1] : -1;
    const InlineChars& last = previous >= 0 ? choice(previous).chars : walk_.openingChars();
    const InlineChars* beforeLast = i >= 2 ? &choice(path[i - 2]).chars : i == 1 ? &walk_.openingChars() : nullptr;
    const uint32_t second = previous >= 0 ? choice(previous).id : walk_.opening();
    const uint32_t first = i >= 2 ? choice(path[i - 2]).id : i == 1 ? walk_.opening() : kNoWord;
    if (i == path.size()) {
      total += walk_.score(first, second, walk_.boundary(), kEndScore) + walk_.charScore(beforeLast, last, Walk::EndChars());
      break;
    }
    const Walk::Choice& word = choice(path[i]);
    if (walk_.learned(previous, word)) continue;
    total += walk_.transition(previous, word) + walk_.score(first, second, word.id, word.unigramScore) + word.readingBonus + walk_.softUserBoost(previous, word) +
             walk_.persistentBoost(previous, word) + walk_.recurBonus(previous >= 0 ? &choice(previous).chars : nullptr, word.chars) +
             walk_.charScore(beforeLast, last, word.chars);
  }
  return adjustedWalk(total, path);
}

double LatticeDecoder::Rerank::rareSwaps(const Path& path) const {
  double total = 0;
  for (int c : path) {
    if (choice(c).rareReading) total += kRareReadingSwap;
  }
  return total;
}

std::u32string LatticeDecoder::Rerank::textOf(const Path& path) const {
  // Keep character IDs across segmentation boundaries. Distinct unknown
  // characters must not collapse to the same model token during dedup.
  std::u32string text;
  for (int at : path) {
    const Walk::Choice& word = choice(at);
    if (walk_.tracksChars() && !word.node->punctuation) {
      text.append(word.chars.begin(), word.chars.end());
    } else {
      const auto& value = walk_.spelling(word);
      for (size_t i = 0; i < value.size();) text.push_back(NextCodePoint(value, i));
    }
  }
  return text;
}

std::optional<LatticeDecoder::Rerank::Tokens> LatticeDecoder::Rerank::encode(std::u32string_view text) const {
  Tokens tokens;
  tokens.reserve(text.size());
  for (size_t i = 0; i < text.size(); i++) {
    auto token = sentences_.tokenId(text[i]);
    if (!token && !unread_.count(text[i])) return std::nullopt;
    tokens.push_back(token ? *token : UnreadToken(text, i));
  }
  return tokens;
}

void LatticeDecoder::Rerank::addPrefix(Tokens& tokens) const {
  tokens.insert(tokens.begin(), prefix_.begin() + static_cast<ptrdiff_t>(prefixFrom_), prefix_.end());
}

// The walk's words no path may change: those the user chose or taught, and those the model cannot read.
void LatticeDecoder::Rerank::protectSettledWords() {
  const Path& path = walk_.path();
  for (size_t i = 0; i < path.size(); i++) {
    const Walk::Choice& word = choice(path[i]);
    int prev = i > 0 ? path[i - 1] : -1;
    bool readable = true;
    for (uint32_t point : CharModel::CodePoints(walk_.spelling(word))) {
      if (sentences_.tokenId(point)) continue;
      readable = false;
      unread_.insert(point);
    }
    if (word.node->overridden || walk_.learned(prev, word) || walk_.persistentBoost(prev, word) >= 0.6 ||
        (walk_.userSuggested(prev, word) && walk_.persistentBoost(prev, word) > 0.0) || !readable) {
      protectedSpans_.push_back({word.start, word.length, walk_.spelling(word)});
    }
  }
}

bool LatticeDecoder::Rerank::honorsProtected(const Path& path) const {
  return std::all_of(protectedSpans_.begin(), protectedSpans_.end(), [&](const ProtectedSpan& guard) {
    return std::any_of(path.begin(), path.end(), [&](int c) {
      const Walk::Choice& word = choice(c);
      return word.start == guard.start && word.length == guard.length && walk_.spelling(word) == guard.value;
    });
  });
}

// The walk's paths, one for each text: segmentations of the same text share the best score.
void LatticeDecoder::Rerank::gatherPaths() {
  std::vector<std::pair<double, Path>> paths = pathsThroughWords();
  protectSettledWords();
  for (auto& [walkTotal, path] : paths) {
    if (!honorsProtected(path)) continue;
    auto text = textOf(path);
    double adjusted = adjustedWalk(walkTotal, path);
    auto [it, inserted] = seenText_.emplace(text, uniquePaths_.size());
    if (inserted) {
      uniquePaths_.push_back({adjusted, std::move(path), std::move(text)});
    } else if (adjusted > uniquePaths_[it->second].adjusted) {
      uniquePaths_[it->second].adjusted = adjusted;
      uniquePaths_[it->second].indices = std::move(path);
    }
  }
}

bool LatticeDecoder::Rerank::scorePaths() {
  const size_t kept = std::min(uniquePaths_.size(), kSentencePaths);
  if (kept == 0) return false;
  const auto walkText = textOf(walk_.path());
  size_t bestAdj = 0, secondAdj = 0;
  if (kept >= 2) {
    secondAdj = 1;
    if (uniquePaths_[1].adjusted > uniquePaths_[0].adjusted) std::swap(bestAdj, secondAdj);
    for (size_t i = 2; i < kept; i++) {
      if (uniquePaths_[i].adjusted > uniquePaths_[bestAdj].adjusted) {
        secondAdj = bestAdj;
        bestAdj = i;
      } else if (uniquePaths_[i].adjusted > uniquePaths_[secondAdj].adjusted) {
        secondAdj = i;
      }
    }
    skipModel_ = decoder_.bigram_ && uniquePaths_[bestAdj].text == walkText &&
                 uniquePaths_[bestAdj].adjusted - uniquePaths_[secondAdj].adjusted >= kSentenceSkipGap;
  }

  const double pruneFloor = uniquePaths_[bestAdj].adjusted - kSentencePathPruneGap;
  std::vector<Tokens> encoded;
  for (size_t i = 0; i < kept; i++) {
    const bool keep = uniquePaths_[i].text == walkText ||
                      (!skipModel_ && (i == bestAdj || i == secondAdj || uniquePaths_[i].adjusted >= pruneFloor));
    if (!keep) continue;
    std::optional<Tokens> tokens = encode(uniquePaths_[i].text);
    if (!tokens) continue;
    longest_ = std::max(longest_, tokens->size());
    encoded.push_back(std::move(*tokens));
    scored_.push_back(i);
  }
  walkScored_ = static_cast<size_t>(
      std::find_if(scored_.begin(), scored_.end(), [&](size_t i) { return uniquePaths_[i].text == walkText; }) - scored_.begin());
  if (walkScored_ == scored_.size() || (scored_.size() == 1 && !skipModel_)) return false;

  prefixFrom_ = PrefixStart(prefix_.size(), longest_, sentences_.context());
  for (Tokens& tokens : encoded) addPrefix(tokens);
  walk_.checkCancel();
#ifdef __linux__
  // The walk is complete. Avoid retaining the dictionary and model working sets together.
  if (decoder_.sentenceCache_.cancel && decoder_.sentenceCache_.cancel->checkpoint) {
    FileReads::DropCache();
    if (decoder_.lexicon_) decoder_.lexicon_->releasePages();
    if (decoder_.bigram_) decoder_.bigram_->releasePages();
    if (decoder_.chars_) decoder_.chars_->releasePages();
  }
#endif
  lm_ = sentences_.log10Probabilities(encoded, decoder_.sentenceCache_);
  walked_ = uniquePaths_[scored_[walkScored_]].indices;
  walkedTokens_ = std::move(encoded[walkScored_]);
  for (int c : walked_) walk_.clearRareReading(c);
  for (CandidatePath& path : uniquePaths_) path.adjusted -= rareSwaps(path.indices);
  fused_.resize(scored_.size());
  runnerUp_.assign(scored_.size(), false);
  for (size_t j = 0; j < scored_.size(); j++) fused_[j] = uniquePaths_[scored_[j]].adjusted + weight_ * lm_[j];
  best_ = static_cast<size_t>(std::max_element(fused_.begin(), fused_.end()) - fused_.begin());
  return true;
}

// Preserve proposal limits and tie order. Only discard a speculative
// path if even probability one for the suffix cannot meet the margin.
void LatticeDecoder::Rerank::prune(Trials& trials, double margin) const {
  size_t keptCount = 0;
  for (size_t i = 0; i < trials.tokens.size(); ++i) {
    const double bound = sentences_.cachedLog10Bound(trials.tokens[i], decoder_.sentenceCache_);
    if (trials.paths[i].adjusted + weight_ * bound - fused_[best_] < margin) continue;
    if (keptCount != i) {
      trials.paths[keptCount] = std::move(trials.paths[i]);
      trials.tokens[keptCount] = std::move(trials.tokens[i]);
    }
    ++keptCount;
  }
  trials.paths.resize(keptCount);
  trials.tokens.resize(keptCount);
}

bool LatticeDecoder::Rerank::acceptBest(Trials& trials, double margin) {
  // Keep every trial that could fall within kBidirectionalGap of best_ regardless of prefix cache warmth,
  // so retained bidirectional runner-ups never depend on what was typed earlier.
  prune(trials, decoder_.bidirectional_ ? -kBidirectionalGap : margin);
  std::vector<CandidatePath>& paths = trials.paths;
  if (paths.empty()) return false;
  std::vector<double> lm = sentences_.log10Probabilities(trials.tokens, decoder_.sentenceCache_, /*ephemeral=*/true);
  size_t top = 0;
  for (size_t j = 1; j < paths.size(); j++) {
    if (paths[j].adjusted + weight_ * lm[j] > paths[top].adjusted + weight_ * lm[top]) top = j;
  }
  double fused = paths[top].adjusted + weight_ * lm[top];
  const bool accepted = fused - fused_[best_] >= margin;
  // Retain up to 2 close runner-up trials within kBidirectionalGap when bidirectional reranking
  // is active: already scored by the unidirectional model, so right-context can review them at
  // zero extra unidirectional cost.
  if (decoder_.bidirectional_) {
    const double floor = std::max(fused_[best_], fused) - kBidirectionalGap;
    std::vector<size_t> order(paths.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      return paths[a].adjusted + weight_ * lm[a] > paths[b].adjusted + weight_ * lm[b];
    });
    size_t keptRunners = 0;
    for (size_t idx : order) {
      if (accepted && idx == top) continue;
      const double f = paths[idx].adjusted + weight_ * lm[idx];
      if (f < floor || keptRunners >= 2) break;
      if (seenText_.count(paths[idx].text)) continue;
      seenText_[paths[idx].text] = uniquePaths_.size();
      scored_.push_back(uniquePaths_.size());
      uniquePaths_.push_back(paths[idx]);
      lm_.push_back(lm[idx]);
      fused_.push_back(f);
      runnerUp_.push_back(true);
      ++keptRunners;
    }
  }
  if (!accepted) return false;
  seenText_[paths[top].text] = uniquePaths_.size();
  scored_.push_back(uniquePaths_.size());
  uniquePaths_.push_back(std::move(paths[top]));
  lm_.push_back(lm[top]);
  fused_.push_back(fused);
  runnerUp_.push_back(false);
  best_ = scored_.size() - 1;
  return true;
}

std::vector<LatticeDecoder::Rerank::Difference> LatticeDecoder::Rerank::differences(const Path& current) const {
  std::vector<Difference> found;
  for (size_t w = 0, c = 0; w < walked_.size() && c < current.size();) {
    if (walked_[w] == current[c]) {
      w++;
      c++;
      continue;
    }
    Difference difference{w, 0, c, 0};
    size_t walkedEnd = choice(walked_[w]).start + choice(walked_[w]).length;
    size_t currentEnd = choice(current[c]).start + choice(current[c]).length;
    for (w++, c++; walkedEnd != currentEnd;) {
      if (walkedEnd < currentEnd) {
        walkedEnd += choice(walked_[w++]).length;
      } else {
        currentEnd += choice(current[c++]).length;
      }
    }
    difference.walkedTo = w;
    difference.currentTo = c;
    found.push_back(difference);
  }
  return found;
}

void LatticeDecoder::Rerank::addJoin(Trials& trials, Path joined) const {
  auto text = textOf(joined);
  if (seenText_.count(text)) return;
  std::optional<Tokens> tokens = encode(text);
  if (!tokens || tokens->size() > longest_) return;
  addPrefix(*tokens);
  double adjusted = walkScoreOf(joined) - rareSwaps(joined);
  trials.paths.push_back({adjusted, std::move(joined), std::move(text)});
  trials.tokens.push_back(std::move(*tokens));
}

// Each path through a word differs from the walk in one place. Tries the best with another's difference as well, or
// with one of its own taken back.
void LatticeDecoder::Rerank::joinDifferences() {
  const size_t singles = scored_.size();
  size_t base = best_;
  bool pairing = best_ == walkScored_;  // the walk leads: joins the closest of the others instead
  if (pairing) {
    for (size_t j = 0; j < singles; j++) {
      if (j != walkScored_ && fused_[walkScored_] - fused_[j] < kSentencePairGap &&
          (base == walkScored_ || fused_[j] > fused_[base])) {
        base = j;
      }
    }
  }
  for (int join = 0; join < kSentenceJoins && base != walkScored_; join++) {
    walk_.checkCancel();
    const Path& current = uniquePaths_[scored_[base]].indices;
    Trials joins;
    if (!pairing) {
      const std::vector<Difference> places = differences(current);
      for (const Difference& place : places) {
        if (places.size() < 2) break;
        Path reverted(current.begin(), current.begin() + static_cast<ptrdiff_t>(place.currentFrom));
        reverted.insert(reverted.end(), walked_.begin() + static_cast<ptrdiff_t>(place.walkedFrom),
                        walked_.begin() + static_cast<ptrdiff_t>(place.walkedTo));
        reverted.insert(reverted.end(), current.begin() + static_cast<ptrdiff_t>(place.currentTo), current.end());
        addJoin(joins, std::move(reverted));
      }
    }
    for (size_t j = 0; j < singles; j++) {
      if (j == walkScored_ || j == base) continue;
      if (fused_[walkScored_] - fused_[j] >= kSentencePairGap && (pairing || lm_[j] <= lm_[walkScored_])) continue;
      const Path& other = uniquePaths_[scored_[j]].indices;
      size_t head = 0, tail = 0;
      while (head < walked_.size() && head < other.size() && walked_[head] == other[head]) head++;
      while (tail < walked_.size() - head && tail < other.size() - head &&
             walked_[walked_.size() - 1 - tail] == other[other.size() - 1 - tail]) {
        tail++;
      }
      auto replacedFirst = walked_.begin() + static_cast<ptrdiff_t>(head);
      auto replacedLast = walked_.end() - static_cast<ptrdiff_t>(tail);
      if (replacedFirst == replacedLast) continue;
      auto at = std::search(current.begin(), current.end(), replacedFirst, replacedLast);
      if (at == current.end()) continue;
      Path joined(current.begin(), at);
      joined.insert(joined.end(), other.begin() + static_cast<ptrdiff_t>(head),
                    other.end() - static_cast<ptrdiff_t>(tail));
      joined.insert(joined.end(), at + (replacedLast - replacedFirst), current.end());
      addJoin(joins, std::move(joined));
    }
    if (!acceptBest(joins, kSentenceSwapMargin)) break;
    base = best_;
    pairing = false;
  }
}

std::vector<LatticeDecoder::Rerank::Proposal> LatticeDecoder::Rerank::proposals(const Path& current, const Tokens& currentTokens) {
  std::vector<Proposal> found;
  size_t at = prefix_.size() - prefixFrom_;
  for (size_t i = 0; i < current.size(); i++) {
    const Walk::Choice& mine = choice(current[i]);
    const std::string& myText = walk_.spelling(mine);
    const std::vector<uint32_t> minePoints = CharModel::CodePoints(myText);
    auto propose = [&](int other, const std::string& value, double score) {
      const std::vector<uint32_t> theirPoints = CharModel::CodePoints(value);
      if (theirPoints.size() != minePoints.size()) return;
      size_t differs = 0;
      while (differs < minePoints.size() && minePoints[differs] == theirPoints[differs]) differs++;
      if (differs == minePoints.size() || at + differs >= currentTokens.size()) return;
      auto token = sentences_.tokenId(theirPoints[differs]);
      if (!token) return;
      double gain = sentences_.log10Next(currentTokens, at + differs, *token, decoder_.sentenceCache_) -
                    sentences_.log10Next(currentTokens, at + differs, currentTokens[at + differs], decoder_.sentenceCache_);
      bool function = false;
      for (std::u32string_view group : {kParticles, std::u32string_view(U"在再")}) {
        function = function || (Holds(group, minePoints[differs]) && Holds(group, theirPoints[differs]) &&
                                std::equal(minePoints.begin() + static_cast<ptrdiff_t>(differs) + 1, minePoints.end(),
                                           theirPoints.begin() + static_cast<ptrdiff_t>(differs) + 1));
      }
      if (function && !std::isnan(gain)) {
        found.push_back({INFINITY, i, other, value, score});
      } else if (!skipModel_ && gain >= kSentenceProposalGain) {
        found.push_back({gain, i, other, value, score});
      }
    };
    std::unordered_set<std::string> walkedWords{myText};
    for (int other : startingAt_[mine.start]) {
      const Walk::Choice& word = choice(other);
      if (word.length != mine.length || !walkedWords.insert(walk_.spelling(word)).second) continue;
      propose(other, walk_.spelling(word), word.unigramScore);
    }
    if (!mine.node->overridden) {
      const auto& unigrams = mine.node->unigrams();
      for (size_t k = kWordsPerNode; k < unigrams.size() && k < kProposalWordsPerNode; k++) {
        if (IsMacro(unigrams[k].rawValue())) continue;
        if (walkedWords.insert(unigrams[k].value()).second) propose(-1, unigrams[k].value(), unigrams[k].score());
      }
    }
    const LatticeNode* lastUnit = walk_.singleEndingAt(mine.start + mine.length);
    if (minePoints.size() == mine.unitCount && mine.unitCount >= 2 && !mine.node->overridden && lastUnit &&
        !lastUnit->punctuation && Holds(kParticles, minePoints.back())) {
      for (const auto& unigram : lastUnit->unigrams()) {
        const std::vector<uint32_t> points = CharModel::CodePoints(unigram.value());
        if (points.size() != 1 || points[0] == minePoints.back() || !Holds(kParticles, points[0])) continue;
        std::string value = myText.substr(0, myText.size() - 3) + unigram.value();
        if (walkedWords.insert(value).second) propose(-1, value, mine.unigramScore);
      }
    }
    at += minePoints.size();
  }
  std::sort(found.begin(), found.end(), [](const Proposal& a, const Proposal& b) { return a.gain > b.gain; });
  return found;
}

void LatticeDecoder::Rerank::addTry(Trials& trials, const Proposal& proposal, const Path& current, size_t& functionBest) {
  const bool function = std::isinf(proposal.gain);
  const int mine = current[proposal.place];
  int word = proposal.choice;
  if (word < 0) {
    word = walk_.addProposal(mine, proposal.value, proposal.score);
    throughTotal_.push_back(-INFINITY);
  }
  Path tried = current;
  tried[proposal.place] = word;
  if (!honorsProtected(tried)) return;
  auto text = textOf(tried);
  double worse = choice(word).unigramScore + choice(word).readingBonus - choice(mine).unigramScore -
                 choice(mine).readingBonus;
  if (function) worse = -kSentenceFunctionWorse;
  double adjusted = std::all_of(tried.begin(), tried.end(), [&](int c) { return std::isfinite(throughTotal_[c]); }) && !function
                        ? walkScoreOf(tried) - rareSwaps(tried)
                        : uniquePaths_[scored_[best_]].adjusted + worse + rareSwaps(current) - rareSwaps(tried);
  if (auto seen = seenText_.find(text); seen != seenText_.end()) {
    CandidatePath& known = uniquePaths_[seen->second];
    auto read = std::find(scored_.begin(), scored_.end(), seen->second);
    if (read != scored_.end()) {
      size_t j = static_cast<size_t>(read - scored_.begin());
      if (function && adjusted + weight_ * lm_[j] - fused_[best_] >= kSentenceProposalMargin && adjusted > known.adjusted) {
        known.adjusted = adjusted;
        fused_[j] = adjusted + weight_ * lm_[j];
        runnerUp_[j] = false;
        functionBest = j;
      }
      return;
    }
    adjusted = function ? std::max(adjusted, known.adjusted) : known.adjusted;
  }
  if (std::any_of(trials.paths.begin(), trials.paths.end(), [&](const CandidatePath& other) { return other.text == text; })) return;
  std::optional<Tokens> tokens = encode(text);
  if (!tokens) return;
  addPrefix(*tokens);
  trials.paths.push_back({adjusted, std::move(tried), std::move(text)});
  trials.tokens.push_back(std::move(*tokens));
}

// The tries in order of gain while the prefixes they add to the current path fit one batch, the first
// always. Counted against that path, and before prune() drops by what the cache holds, so that the tries
// kept depend on neither the platform nor which reads came before.
void LatticeDecoder::Rerank::limitTries(Trials& trials, const Tokens& currentTokens) const {
  std::unordered_set<std::u32string> added;
  size_t fits = 0;
  for (; fits < trials.tokens.size(); fits++) {
    const Tokens& tokens = trials.tokens[fits];
    const size_t usable = std::min(tokens.size(), static_cast<size_t>(sentences_.context()) - 1);
    size_t shared = 0;
    while (shared < usable && shared < currentTokens.size() && tokens[shared] == currentTokens[shared]) shared++;
    std::vector<std::u32string> mine;
    for (size_t depth = shared + 1; depth <= usable; depth++) {
      std::u32string prefix(tokens.begin(), tokens.begin() + static_cast<ptrdiff_t>(depth));
      if (!added.count(prefix)) mine.push_back(std::move(prefix));
    }
    if (fits > 0 && added.size() + mine.size() > kSentenceTryPrefixes) break;
    added.insert(mine.begin(), mine.end());
  }
  trials.paths.resize(fits);
  trials.tokens.resize(fits);
}

void LatticeDecoder::Rerank::tryProposals() {
  for (int round = 0; round < kSentenceProposalRounds; round++) {
    walk_.checkCancel();
    const Path current = uniquePaths_[scored_[best_]].indices;
    std::optional<Tokens> currentTokens = encode(uniquePaths_[scored_[best_]].text);
    if (!currentTokens) break;
    addPrefix(*currentTokens);
    Trials tries;
    size_t functionBest = best_;
    for (const Proposal& proposal : proposals(current, *currentTokens)) {
      if (tries.paths.size() >= kSentenceProposals) break;
      addTry(tries, proposal, current, functionBest);
    }
    if (functionBest != best_) {
      best_ = functionBest;
      continue;
    }
    limitTries(tries, *currentTokens);
    if (!acceptBest(tries, kSentenceProposalMargin)) break;
  }
}

bool LatticeDecoder::Rerank::applyLocalSpanBidirectional(const SentenceModel& bidir,
                                                         const std::vector<size_t>& allCands,
                                                         const std::vector<uint32_t>& leftPrefix) {
  const std::u32string& bestText = uniquePaths_[scored_[best_]].text;
  const Path& bestPath = uniquePaths_[scored_[best_]].indices;
  const size_t targetLen = bestText.size();
  constexpr size_t kMaxLocalSpan = 3;
  constexpr size_t kMinSpanGap = 2;
  constexpr size_t kMaxClusters = 3;

  struct LocalCand {
    size_t scoredIdx;
    size_t from, to;  // [from, to) differing char range against bestText
  };
  std::vector<LocalCand> singles;
  for (size_t j : allCands) {
    if (j == best_) continue;
    const std::u32string& txt = uniquePaths_[scored_[j]].text;
    size_t first = targetLen, last = 0;
    for (size_t p = 0; p < targetLen; ++p) {
      if (txt[p] != bestText[p]) {
        if (first == targetLen) first = p;
        last = p + 1;
      }
    }
    if (first < last && last - first <= kMaxLocalSpan) {
      singles.push_back({j, first, last});
    }
  }
  if (singles.size() < 2) return false;
  std::sort(singles.begin(), singles.end(),
            [](const LocalCand& a, const LocalCand& b) { return a.from != b.from ? a.from < b.from : a.to < b.to; });

  struct Cluster {
    size_t from, to;
    std::vector<size_t> alts;  // scored_ indices (excluding best_)
  };
  std::vector<Cluster> clusters;
  for (const LocalCand& sc : singles) {
    if (!clusters.empty() && sc.from < clusters.back().to + kMinSpanGap) {
      clusters.back().to = std::max(clusters.back().to, sc.to);
      clusters.back().alts.push_back(sc.scoredIdx);
    } else {
      clusters.push_back({sc.from, sc.to, {sc.scoredIdx}});
    }
  }
  // Require >= 2 disjoint local spans so single-span sentences keep the joint path.
  if (clusters.size() < 2) return false;
  // Drop overly wide merged clusters and prioritize clusters with the strongest alternative.
  clusters.erase(std::remove_if(clusters.begin(), clusters.end(),
                                [&](const Cluster& cl) { return cl.to - cl.from > kMaxLocalSpan; }),
                 clusters.end());
  if (clusters.size() < 2) return false;
  for (Cluster& cl : clusters) {
    std::sort(cl.alts.begin(), cl.alts.end(), [&](size_t a, size_t b) { return fused_[a] > fused_[b]; });
    if (cl.alts.size() > 2) cl.alts.resize(2);
  }
  if (clusters.size() > kMaxClusters) {
    std::sort(clusters.begin(), clusters.end(),
              [&](const Cluster& a, const Cluster& b) { return fused_[a.alts[0]] > fused_[b.alts[0]]; });
    clusters.resize(kMaxClusters);
    std::sort(clusters.begin(), clusters.end(),
              [](const Cluster& a, const Cluster& b) { return a.from < b.from; });
  }

  const size_t offset = 1 + leftPrefix.size();
  struct Ref {
    size_t clIdx;
    size_t optIdx;  // 0 = best_, 1..alts.size() = alt
    size_t uniqIdx;
    size_t tgtIdx;
  };
  std::unordered_map<std::u32string, size_t> uniqMap;
  std::vector<std::vector<uint32_t>> uniqSeqs;
  std::vector<int> uniqPos;
  std::vector<std::vector<uint32_t>> uniqTargets;
  std::vector<Ref> refs;

  std::vector<uint32_t> enc(targetLen);
  auto encodeText = [&](const std::u32string& txt) {
    for (size_t p = 0; p < targetLen; ++p) {
      auto tid = bidir.tokenId(txt[p]);
      enc[p] = tid ? *tid : UnreadToken(txt, p);
    }
  };
  auto addMasked = [&](size_t clIdx, size_t optIdx, size_t p) {
    std::vector<uint32_t> seq;
    seq.reserve(offset + targetLen + 1);
    seq.push_back(SentenceModel::kStartToken);
    seq.insert(seq.end(), leftPrefix.begin(), leftPrefix.end());
    seq.insert(seq.end(), enc.begin(), enc.end());
    seq.push_back(SentenceModel::kEndToken);
    const uint32_t tgt = seq[offset + p];
    seq[offset + p] = SentenceModel::kMaskToken;
    std::u32string key(seq.begin(), seq.end());
    auto [it, inserted] = uniqMap.emplace(std::move(key), uniqSeqs.size());
    size_t uid = it->second;
    if (inserted) {
      uniqSeqs.push_back(std::move(seq));
      uniqPos.push_back(static_cast<int>(offset + p));
      uniqTargets.emplace_back();
    }
    auto& tgts = uniqTargets[uid];
    size_t tidx = static_cast<size_t>(std::find(tgts.begin(), tgts.end(), tgt) - tgts.begin());
    if (tidx == tgts.size()) tgts.push_back(tgt);
    refs.push_back({clIdx, optIdx, uid, tidx});
  };

  size_t activeClusters = 0;
  for (size_t k = 0; k < clusters.size(); ++k) {
    const size_t prevUniq = uniqSeqs.size();
    const size_t prevRefs = refs.size();
    const Cluster& cl = clusters[k];
    encodeText(bestText);
    for (size_t p = cl.from; p < cl.to; ++p) addMasked(k, 0, p);
    for (size_t ai = 0; ai < cl.alts.size(); ++ai) {
      encodeText(uniquePaths_[scored_[cl.alts[ai]]].text);
      for (size_t p = cl.from; p < cl.to; ++p) addMasked(k, ai + 1, p);
    }
    if (uniqSeqs.size() > kBidirectionalMaxQueries) {
      // Roll back this cluster so total queries stay within budget.
      for (size_t u = prevUniq; u < uniqSeqs.size(); ++u) {
        uniqMap.erase(std::u32string(uniqSeqs[u].begin(), uniqSeqs[u].end()));
      }
      uniqSeqs.resize(prevUniq);
      uniqPos.resize(prevUniq);
      uniqTargets.resize(prevUniq);
      refs.resize(prevRefs);
      break;
    }
    activeClusters = k + 1;
  }
  if (activeClusters < 2 || uniqSeqs.empty()) return false;
  if (decoder_.sentenceCache_.cancel && decoder_.sentenceCache_.cancel->isBidirExpired()) return true;

  const bool normalize = uniqSeqs.size() > 1;
  std::vector<std::vector<double>> scores;
  try {
    scores = bidir.scoreMaskedQueries(uniqSeqs, uniqPos, uniqTargets, decoder_.sentenceCache_.cancel,
                                       normalize, &decoder_.sentenceCache_.scratch);
  } catch (const BidirTimeout&) {
    return true;
  }

  std::vector<std::vector<double>> clMlm(activeClusters);
  for (size_t k = 0; k < activeClusters; ++k) clMlm[k].assign(1 + clusters[k].alts.size(), 0.0);
  for (const Ref& r : refs) clMlm[r.clIdx][r.optIdx] += scores[r.uniqIdx][r.tgtIdx];

  // Track walkScored_'s bidirectional score per cluster so shared edits never inflate lead over walk_.
  const std::u32string& walkText = uniquePaths_[scored_[walkScored_]].text;
  std::vector<bool> walkClusterMatched(activeClusters, false);
  std::vector<double> walkClusterBonus(activeClusters, 0.0);
  for (size_t k = 0; k < activeClusters; ++k) {
    const Cluster& cl = clusters[k];
    const size_t spanLen = cl.to - cl.from;
    if (walkText.size() == targetLen) {
      if (walkText.compare(cl.from, spanLen, bestText, cl.from, spanLen) == 0) {
        walkClusterMatched[k] = true;
        walkClusterBonus[k] = 0.0;
      } else {
        for (size_t ai = 0; ai < cl.alts.size(); ++ai) {
          const std::u32string& altTxt = uniquePaths_[scored_[cl.alts[ai]]].text;
          if (walkText.compare(cl.from, spanLen, altTxt, cl.from, spanLen) == 0) {
            walkClusterMatched[k] = true;
            walkClusterBonus[k] = std::max(0.0, kBidirectionalWeight * (clMlm[k][ai + 1] - clMlm[k][0]));
            break;
          }
        }
      }
    }
  }

  struct WinEdit {
    size_t clIdx;
    size_t candIdx;
    size_t bFrom, bTo, cFrom, cTo;
    double bidirGain;
    double netGain;
  };
  std::vector<WinEdit> wins;
  size_t bestSingle = best_;
  size_t bestSingleCluster = 0;
  double bestSingleGain = 0.0;
  double bestSingleDelta = 0.0;
  for (size_t k = 0; k < activeClusters; ++k) {
    const Cluster& cl = clusters[k];
    size_t localBestOpt = 0;
    double localBestGain = 0.0;
    double localBestBidir = 0.0;
    for (size_t ai = 0; ai < cl.alts.size(); ++ai) {
      const size_t j = cl.alts[ai];
      const double bidirDelta = kBidirectionalWeight * (clMlm[k][ai + 1] - clMlm[k][0]);
      // A runner-up that missed the unidirectional margin may win only if bidir actually favors it.
      if (runnerUp_[j] && bidirDelta <= 0.0) continue;
      const double net = (fused_[j] - fused_[best_]) + bidirDelta;
      if (net > localBestGain) {
        localBestGain = net;
        localBestOpt = ai + 1;
        localBestBidir = bidirDelta;
      }
    }
    if (localBestOpt > 0) {
      const size_t j = cl.alts[localBestOpt - 1];
      if (localBestGain > bestSingleGain) {
        bestSingleGain = localBestGain;
        bestSingle = j;
        bestSingleCluster = k;
        bestSingleDelta = std::max(0.0, localBestBidir);
      }
      // Compute exact word-index diff range against bestPath for multi-edit splicing.
      const Path& candPath = uniquePaths_[scored_[j]].indices;
      size_t head = 0, tail = 0;
      while (head < bestPath.size() && head < candPath.size() && bestPath[head] == candPath[head]) ++head;
      while (tail < bestPath.size() - head && tail < candPath.size() - head &&
             bestPath[bestPath.size() - 1 - tail] == candPath[candPath.size() - 1 - tail]) {
        ++tail;
      }
      if (head < bestPath.size() - tail) {
        wins.push_back({k, j, head, bestPath.size() - tail, head, candPath.size() - tail, localBestBidir, localBestGain});
      }
    }
  }

  if (wins.empty()) return true;

  // Try composing multiple winning disjoint edits on long sentences.
  if (wins.size() >= 2) {
    std::sort(wins.begin(), wins.end(), [](const WinEdit& a, const WinEdit& b) { return a.bFrom < b.bFrom; });
    bool nonOverlapping = true;
    for (size_t i = 1; i < wins.size(); ++i) {
      if (wins[i - 1].bTo > wins[i].bFrom) {
        nonOverlapping = false;
        break;
      }
    }
    if (nonOverlapping) {
      Path composed;
      size_t cursor = 0;
      double totalBidirDelta = 0.0;
      double walkComposedDelta = 0.0;
      for (const WinEdit& w : wins) {
        const Path& cp = uniquePaths_[scored_[w.candIdx]].indices;
        composed.insert(composed.end(), bestPath.begin() + static_cast<ptrdiff_t>(cursor),
                        bestPath.begin() + static_cast<ptrdiff_t>(w.bFrom));
        composed.insert(composed.end(), cp.begin() + static_cast<ptrdiff_t>(w.cFrom),
                        cp.begin() + static_cast<ptrdiff_t>(w.cTo));
        cursor = w.bTo;
        const double wGain = std::max(0.0, w.bidirGain);
        totalBidirDelta += wGain;
        walkComposedDelta += walkClusterMatched[w.clIdx] ? walkClusterBonus[w.clIdx] : wGain;
      }
      composed.insert(composed.end(), bestPath.begin() + static_cast<ptrdiff_t>(cursor), bestPath.end());
      if (honorsProtected(composed)) {
        auto composedText = textOf(composed);
        if (composedText.size() == targetLen) {
          auto seenIt = seenText_.find(composedText);
          auto scIt = seenIt != seenText_.end() ? std::find(scored_.begin(), scored_.end(), seenIt->second) : scored_.end();
          if (scIt != scored_.end()) {
            // Adopt an already-scored candidate when the composed edits match it.
            const size_t existingScored = static_cast<size_t>(scIt - scored_.begin());
            if (fused_[existingScored] + totalBidirDelta > fused_[best_] + bestSingleGain) {
              fused_[existingScored] += totalBidirDelta;
              if (weight_ > 0.0) lm_[existingScored] += totalBidirDelta / weight_;
              runnerUp_[existingScored] = false;
              if (existingScored != walkScored_ && walkComposedDelta > 0.0) {
                fused_[walkScored_] += walkComposedDelta;
                if (weight_ > 0.0) lm_[walkScored_] += walkComposedDelta / weight_;
              }
              best_ = existingScored;
              return true;
            }
          } else {
            std::optional<Tokens> tok = encode(composedText);
            if (tok) {
              addPrefix(*tok);
              const double adj = walkScoreOf(composed) - rareSwaps(composed);
              const double lm = sentences_.log10Probabilities({*tok}, decoder_.sentenceCache_, /*ephemeral=*/true)[0];
              const double compFused = adj + weight_ * lm + totalBidirDelta;
              if (compFused > fused_[best_] + bestSingleGain) {
                size_t pathIdx;
                if (seenIt != seenText_.end()) {
                  pathIdx = seenIt->second;
                  uniquePaths_[pathIdx].adjusted = adj;
                  uniquePaths_[pathIdx].indices = std::move(composed);
                } else {
                  pathIdx = uniquePaths_.size();
                  seenText_[composedText] = pathIdx;
                  uniquePaths_.push_back({adj, std::move(composed), std::move(composedText)});
                }
                scored_.push_back(pathIdx);
                lm_.push_back(lm + (weight_ > 0.0 ? totalBidirDelta / weight_ : 0.0));
                fused_.push_back(compFused);
                runnerUp_.push_back(false);
                if (walkComposedDelta > 0.0) {
                  fused_[walkScored_] += walkComposedDelta;
                  if (weight_ > 0.0) lm_[walkScored_] += walkComposedDelta / weight_;
                }
                best_ = scored_.size() - 1;
                return true;
              }
            }
          }
        }
      }
    }
  }

  // Fallback: adopt the strongest single winning cluster candidate.
  fused_[bestSingle] += bestSingleDelta;
  if (weight_ > 0.0) lm_[bestSingle] += bestSingleDelta / weight_;
  if (bestSingle != walkScored_) {
    const double walkSingleDelta =
        walkClusterMatched[bestSingleCluster] ? walkClusterBonus[bestSingleCluster] : bestSingleDelta;
    if (walkSingleDelta > 0.0) {
      fused_[walkScored_] += walkSingleDelta;
      if (weight_ > 0.0) lm_[walkScored_] += walkSingleDelta / weight_;
    }
  }
  best_ = bestSingle;
  return true;
}

void LatticeDecoder::Rerank::applyBidirectional() {
  const SentenceModel* bidir = decoder_.bidirectional_.get();
  if (!bidir || scored_.size() < 2) return;
  walk_.checkCancel();

  const size_t targetLen = uniquePaths_[scored_[best_]].text.size();
  const int maxSeqChars = bidir->context() - 2;  // reserve [CLS] and [SEP]
  if (targetLen == 0 || static_cast<int>(targetLen) > maxSeqChars) return;

  std::vector<size_t> cands;
  cands.reserve(scored_.size());
  bool walkInCands = false;
  for (size_t j = 0; j < scored_.size(); ++j) {
    if (uniquePaths_[scored_[j]].text.size() != targetLen) continue;
    if (j == best_ || fused_[best_] - fused_[j] <= kBidirectionalGap) {
      cands.push_back(j);
      if (j == walkScored_) walkInCands = true;
    }
  }
  if (cands.size() < 2) return;

  // Encode left context using the bidirectional model's own vocabulary, capped to keep attention bounded.
  std::vector<uint32_t> leftPrefix;
  const std::vector<uint32_t> bidirBefore = decoder_.tokensBefore(*bidir);
  if (!bidirBefore.empty()) {
    const size_t room = std::min(kBidirectionalContext, static_cast<size_t>(std::max(0, maxSeqChars - static_cast<int>(targetLen))));
    const size_t take = std::min(bidirBefore.size(), room);
    if (take > 0) {
      leftPrefix.assign(bidirBefore.end() - static_cast<ptrdiff_t>(take), bidirBefore.end());
    }
  }
  // Standalone 1-2 char inputs with no left context lack bidirectional signal and are prone to
  // homophone over-correction (e.g., 試了->是了, 詞態->慈泰, 零股->鈴鼓).
  if (targetLen + leftPrefix.size() < 3) return;

  // On long / multi-ambiguity sentences with >= 2 disjoint local spans, score each span
  // independently and allow composing multiple winning local edits (breaking the kBidirectionalTopK cap).
  if (applyLocalSpanBidirectional(*bidir, cands, leftPrefix)) return;

  if (cands.size() > kBidirectionalTopK) {
    // Keep best_ at index 0 so retained runner-ups (whose fused score can sit slightly above best_
    // within kSentenceProposalMargin) and walkScored_ restoration can never evict best_.
    std::sort(cands.begin(), cands.end(), [&](size_t a, size_t b) {
      if (a == best_ || b == best_) return a == best_ && b != best_;
      return fused_[a] > fused_[b];
    });
    cands.resize(kBidirectionalTopK);
    // Keep walkScored_ whenever it was within kBidirectionalGap so the bidirectional bonus
    // cannot widen best_'s lead over an unscored walk path and bypass swap guards.
    if (walkInCands && std::find(cands.begin(), cands.end(), walkScored_) == cands.end()) {
      cands.back() = walkScored_;
    }
  }

  std::vector<size_t> diffPos;
  for (size_t p = 0; p < targetLen; ++p) {
    char32_t firstCh = uniquePaths_[scored_[cands[0]]].text[p];
    for (size_t k = 1; k < cands.size(); ++k) {
      if (uniquePaths_[scored_[cands[k]]].text[p] != firstCh) {
        diffPos.push_back(p);
        break;
      }
    }
  }
  if (diffPos.empty() || diffPos.size() > kBidirectionalMaxDiff) return;
  const size_t offset = 1 + leftPrefix.size();  // [CLS] + leftPrefix

  struct Ref {
    size_t candIdx;
    size_t uniqIdx;
    size_t tgtIdx;
  };
  std::unordered_map<std::u32string, size_t> uniqMap;
  std::vector<std::vector<uint32_t>> uniqSeqs;
  std::vector<int> uniqPos;
  std::vector<std::vector<uint32_t>> uniqTargets;
  std::vector<Ref> refs;
  refs.reserve(cands.size() * diffPos.size());

  std::vector<uint32_t> enc(targetLen);
  for (size_t ci = 0; ci < cands.size(); ++ci) {
    const std::u32string& txt = uniquePaths_[scored_[cands[ci]]].text;
    for (size_t p = 0; p < targetLen; ++p) {
      auto tid = bidir->tokenId(txt[p]);
      enc[p] = tid ? *tid : UnreadToken(txt, p);
    }
    for (size_t p : diffPos) {
      std::vector<uint32_t> seq;
      seq.reserve(offset + targetLen + 1);
      seq.push_back(SentenceModel::kStartToken);
      seq.insert(seq.end(), leftPrefix.begin(), leftPrefix.end());
      seq.insert(seq.end(), enc.begin(), enc.end());
      seq.push_back(SentenceModel::kEndToken);
      const uint32_t tgt = seq[offset + p];
      seq[offset + p] = SentenceModel::kMaskToken;

      std::u32string key(seq.begin(), seq.end());
      auto [it, inserted] = uniqMap.emplace(std::move(key), uniqSeqs.size());
      size_t uid = it->second;
      if (inserted) {
        uniqSeqs.push_back(std::move(seq));
        uniqPos.push_back(static_cast<int>(offset + p));
        uniqTargets.emplace_back();
      }
      auto& tgts = uniqTargets[uid];
      size_t tidx = static_cast<size_t>(std::find(tgts.begin(), tgts.end(), tgt) - tgts.begin());
      if (tidx == tgts.size()) tgts.push_back(tgt);
      refs.push_back({ci, uid, tidx});
    }
  }

  if (uniqSeqs.empty() || uniqSeqs.size() > kBidirectionalMaxQueries) return;
  if (decoder_.sentenceCache_.cancel && decoder_.sentenceCache_.cancel->isBidirExpired()) return;

  const bool normalize = uniqSeqs.size() > 1;
  std::vector<std::vector<double>> scores;
  try {
    scores = bidir->scoreMaskedQueries(uniqSeqs, uniqPos, uniqTargets, decoder_.sentenceCache_.cancel,
                                       normalize, &decoder_.sentenceCache_.scratch);
  } catch (const BidirTimeout&) {
    return;
  }
  std::vector<double> candMlm(cands.size(), 0.0);
  for (const Ref& r : refs) candMlm[r.candIdx] += scores[r.uniqIdx][r.tgtIdx];

  // Shift by minMlm so every scored candidate gets a non-negative bonus >= 0.
  // Pairwise differences among cands stay exact while excluded lower-scoring paths cannot overtake them.
  const double minMlm = *std::min_element(candMlm.begin(), candMlm.end());
  double bestMlm = minMlm;
  for (size_t ci = 0; ci < cands.size(); ++ci) {
    if (cands[ci] == best_) {
      bestMlm = candMlm[ci];
      break;
    }
  }
  size_t bestCand = best_;
  double bestScore = -INFINITY, bestDelta = 0.0;
  for (size_t ci = 0; ci < cands.size(); ++ci) {
    const size_t j = cands[ci];
    const double delta = kBidirectionalWeight * (candMlm[ci] - minMlm);
    fused_[j] += delta;
    if (weight_ > 0.0) lm_[j] += delta / weight_;
    // A runner-up that missed the unidirectional margin may win only if bidir actually favors it over best_.
    if (j != best_ && runnerUp_[j] && candMlm[ci] <= bestMlm) continue;
    if (fused_[j] > bestScore) {
      bestScore = fused_[j];
      bestDelta = delta;
      bestCand = j;
    }
  }
  if (!walkInCands) {
    // The walk was not compared, so the bonus says nothing against it: the winner keeps the lead over it
    // that it had before, which is what the swap guards in run() judge.
    fused_[walkScored_] += bestDelta;
    if (weight_ > 0.0) lm_[walkScored_] += bestDelta / weight_;
  }
  best_ = bestCand;
}

// Compare only the region that changed. A fluent suffix can mask an
// unlikely substitution in an otherwise settled sentence.
bool LatticeDecoder::Rerank::weakReplacement() const {
  walk_.checkCancel();
  const CandidatePath& original = uniquePaths_[scored_[walkScored_]];
  const CandidatePath& proposed = uniquePaths_[scored_[best_]];
  const Path& other = proposed.indices;
  size_t first = 0, end = walked_.size(), otherEnd = other.size();
  while (first < end && first < otherEnd && walked_[first] == other[first]) ++first;
  while (end > first && otherEnd > first && walked_[end - 1] == other[otherEnd - 1]) {
    --end;
    --otherEnd;
  }
  if (first == end || first == otherEnd) return false;
  const Walk::Choice& from = choice(walked_[first]);
  const Walk::Choice& to = choice(other[first]);
  const std::string& fromText = walk_.spelling(from);
  const std::string& toText = walk_.spelling(to);
  const double lead = fused_[best_] - fused_[walkScored_];
  const double cost = original.adjusted - proposed.adjusted;
  if (end - first == 2 && otherEnd - first == 1) {
    // Do not merge two words when even the sentence model prefers the original.
    return lead < kSentenceProposalMargin && lm_[best_] < lm_[walkScored_];
  }
  if (end - first != 1) return false;
  if (otherEnd - first == 2) {
    // Protect a compound when only its first syllable is detached.
    const Walk::Choice& tail = choice(other[first + 1]);
    return to.unitCount == 1 && from.unitCount == tail.unitCount + 1 && fromText.ends_with(walk_.spelling(tail)) &&
           cost > kCompoundEvidence && lead < kSentenceDoubtfulGap;
  }
  if (otherEnd - first != 1 || from.unitCount != to.unitCount) return false;
  if (from.unitCount > 1) {
    return std::abs(cost) < kSentenceProposalMargin && lead < 1.0;
  }
  // At the start of a sentence there is no antecedent to resolve a
  // third-person pronoun. Keep the walk's choice for an isolated swap.
  const size_t prefixLength = prefix_.size() - prefixFrom_;
  if (!first && !prefixLength && IsPronoun(fromText) && IsPronoun(toText)) return lead < kPronounMargin;
  if (lead >= kSentenceDoubtfulGap || cost < kWalkEvidence || end == walked_.size() ||
      from.chars.size() != 1 || to.chars.size() != 1) return false;
  // Leave grammatical particles available for contextual corrections.
  if (Holds(kParticles, from.chars[0]) || fromText == "了") return false;
  // A substitution can change only its own trigram and the next two.
  auto localScore = [&](const Path& path) {
    double total = 0;
    for (size_t i = first; i < std::min(end + 2, path.size()); ++i) {
      const auto& prev = i ? choice(path[i - 1]).chars : walk_.openingChars();
      const auto* before = i >= 2 ? &choice(path[i - 2]).chars : i ? &walk_.openingChars() : nullptr;
      total += walk_.charScore(before, prev, choice(path[i]).chars);
    }
    return total;
  };
  if (localScore(walked_) - localScore(other) <= decoder_.charWeight_ * kLocalEvidence) return false;
  size_t at = prefixLength;
  for (size_t i = 0; i < first; i++) at += choice(walked_[i]).chars.size();
  auto alt = sentences_.tokenId(to.chars[0]);
  if (!alt || at >= walkedTokens_.size() || at >= static_cast<size_t>(sentences_.context() - 1)) return false;
  const double gain = sentences_.log10Next(walkedTokens_, at, *alt, decoder_.sentenceCache_) -
                      sentences_.log10Next(walkedTokens_, at, walkedTokens_[at], decoder_.sentenceCache_);
  // 在/再 proposals bypass the normal gain check. When local models
  // disagree with that proposal, require positive evidence at the edit.
  bool forcedPair = (fromText == "在" && toText == "再") || (fromText == "再" && toText == "在");
  return gain < (forcedPair ? kLocalEvidence : -kLocalEvidence);
}

// A mark for each unit, the same where two paths put the same character or word.
std::vector<uint32_t> LatticeDecoder::Rerank::unitMarks(const Path& path) const {
  std::vector<uint32_t> marks(walk_.length(), 0);
  for (int c : path) {
    const Walk::Choice& word = choice(c);
    InlineChars decoded;
    if (!walk_.tracksChars()) decoded = DecodeCodePoints(walk_.spelling(word));
    const InlineChars& chars = walk_.tracksChars() ? word.chars : decoded;
    const uint32_t tag = chars.size() == word.length ? 0 : HashSpanWord(walk_.spelling(word), word.start, word.length);
    for (size_t k = 0; k < word.length; k++) marks[word.start + k] = chars.size() == word.length ? chars[k] : tag;
  }
  return marks;
}

void LatticeDecoder::Rerank::markAlternatives(size_t chosen, std::vector<bool>& doubtful,
                                              std::vector<SentenceAlternative>& alternatives) const {
  std::vector<size_t> close;
  for (size_t j = 0; j < scored_.size(); j++) {
    if (j != chosen && fused_[chosen] - fused_[j] < kSentenceDoubtfulGap) close.push_back(j);
  }
  if (close.empty()) return;
  std::sort(close.begin(), close.end(), [&](size_t a, size_t b) { return fused_[a] > fused_[b]; });
  const std::vector<uint32_t> chosenMarks = unitMarks(walk_.path());
  for (size_t j : close) {
    const Path& other = uniquePaths_[scored_[j]].indices;
    const std::vector<uint32_t> marks = unitMarks(other);
    if (!doubtful.empty()) {
      for (size_t at = 0; at < marks.size(); at++) {
        if (marks[at] != chosenMarks[at]) doubtful[at] = true;
      }
    }
    for (int c : other) {
      const Walk::Choice& word = choice(c);
      const auto from = marks.begin() + static_cast<ptrdiff_t>(word.start);
      const bool same = std::equal(from, from + static_cast<ptrdiff_t>(word.length),
                                   chosenMarks.begin() + static_cast<ptrdiff_t>(word.start));
      if (same || word.node->punctuation) continue;
      const std::string& text = walk_.spelling(word);
      const bool listed = std::any_of(alternatives.begin(), alternatives.end(), [&](const SentenceAlternative& s) {
        return s.start == word.start && s.length == word.length && s.text == text;
      });
      if (!listed) alternatives.push_back({word.start, word.length, text, word.node->reading});
    }
  }
}

}  // namespace ProjectKey
