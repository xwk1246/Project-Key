#include "model/LatticeDecoder.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <limits>
#include <numeric>

#include "common/Utf8.h"
#include "model/InputMacro.h"
#include "model/LatticeWalk.h"
#include "model/Lexicon.h"
#include "model/SentenceRerank.h"

namespace ProjectKey {

namespace {

constexpr double kDoubtfulScoreGap = 0.75;
constexpr size_t kWordsRankedByFollowing = 18;  // two pages, so right context can promote a second-page candidate
constexpr size_t kFollowingMemoSize = 256;
constexpr size_t kSentenceBeforeLength = 62;
constexpr size_t kRecurrenceBeforeLength = 64;

std::unordered_set<uint64_t> ExtractRecurrenceBigrams(const std::string& text) {
  std::unordered_set<uint64_t> pairs;
  size_t at = text.size();
  size_t hanSeen = 0;
  uint32_t rightHan = 0;
  while (at > 0 && hanSeen < kRecurrenceBeforeLength) {
    size_t start = at - 1;
    while (start > 0 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) start--;
    size_t probe = start;
    uint32_t cp = NextCodePoint(text, probe);
    if (probe != at || !CharModel::IsHan(cp)) {
      rightHan = 0;
    } else {
      if (rightHan != 0) pairs.insert(PairKey(cp, rightHan));
      rightHan = cp;
      hanSeen++;
    }
    at = start;
  }
  return pairs;
}

// Orders a segment's candidates: the user's own phrases first, then the word the walk chose, the first of them.
void SortCandidates(Lexicon& lexicon, const std::string& reading, bool overridden,
                    std::vector<std::pair<double, std::string>>& words) {
  for (auto& [score, value] : words) {
    if (lexicon.isUserPhrase(reading, value)) score = std::numeric_limits<double>::infinity();
  }
  if (!overridden && !std::isinf(words[0].first)) words[0].first = std::numeric_limits<double>::max();
  std::stable_sort(words.begin(), words.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
}

}  // namespace

LatticeDecoder::LatticeDecoder(std::shared_ptr<Lexicon> lexicon, std::shared_ptr<const Bigram> bigram,
                               std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                               double contextWeight, double trigramWeight,
                               std::shared_ptr<const CharModel> chars, double charWeight,
                               std::shared_ptr<const PersonalModel> personal)
    : lexicon_(std::move(lexicon)),
      bigram_(bigram && bigram->isLoaded() ? std::move(bigram) : nullptr),
      contextWeight_(contextWeight),
      trigramWeight_(trigramWeight),
      chars_(bigram_ && chars && chars->isLoaded() ? std::move(chars) : nullptr),
      charWeight_(charWeight),
      personal_(std::move(personal)),
      userModel_(std::move(userModel)) {}

void LatticeDecoder::setTextBefore(const std::string& text) {
  std::lock_guard<std::mutex> lock(refineMutex_);
  size_t start = text.size();
  for (size_t count = 0; start > 0 && count < kSentenceBeforeLength; count++) {
    size_t at = start - 1;
    while (at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80) at--;
    size_t end = at;
    uint32_t c = NextCodePoint(text, end);
    if (end != start || !CharModel::IsHan(c)) break;
    start = at;
  }
  hanBefore_ = text.substr(start);
  static const std::u32string soft = U"，、：「」『』（）〈〉《》“”‘’—…·－ 　";
  sentenceBefore_.clear();
  std::vector<uint32_t> points = CharModel::CodePoints(text);
  size_t han = 0;
  for (size_t i = points.size(); i > 0 && han < kSentenceBeforeLength; i--) {
    uint32_t c = points[i - 1];
    if (CharModel::IsHan(c)) {
      sentenceBefore_.push_back(c);
      han++;
    } else if (soft.find(static_cast<char32_t>(c)) == std::u32string::npos &&
               (sentenceBefore_.empty() || sentenceBefore_.back() != 0)) {
      sentenceBefore_.push_back(0);
    }
  }
  if (han == 0) sentenceBefore_.clear();
  std::reverse(sentenceBefore_.begin(), sentenceBefore_.end());
  recurBigrams_ = ExtractRecurrenceBigrams(text);
}

void LatticeDecoder::setSentenceModel(std::shared_ptr<const SentenceModel> sentences) {
  std::lock_guard<std::mutex> lock(refineMutex_);
  sentences_ = sentences && sentences->isLoaded() && !sentences->isBidirectional() ? std::move(sentences) : nullptr;
  sentenceCache_.clear();
  followingMemo_.clear();
  forgetRefined();
}

void LatticeDecoder::setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) {
  std::lock_guard<std::mutex> lock(refineMutex_);
  bidirectional_ = bidirectional && bidirectional->isLoaded() && bidirectional->isBidirectional()
                       ? std::move(bidirectional)
                       : nullptr;
  forgetRefined();
}

void LatticeDecoder::setUserChoices(std::shared_ptr<UserChoices> userChoices) {
  std::lock_guard<std::mutex> lock(refineMutex_);
  userChoices_ = std::move(userChoices);
  forgetRefined();
}

// Copy configuration from the foreground decoder, leaving context and caches behind.
std::shared_ptr<LatticeDecoder> LatticeDecoder::newRefiner() const {
  auto fresh = std::make_shared<LatticeDecoder>(lexicon_, bigram_, userModel_, contextWeight_, trigramWeight_,
                                                 chars_, charWeight_, personal_);
  fresh->profile_ = profile_;
  fresh->sentences_ = sentences_;
  fresh->bidirectional_ = bidirectional_;
  fresh->userChoices_ = userChoices_;
  return fresh;
}

void LatticeDecoder::clearMemory() {
  std::lock_guard<std::mutex> lock(refineMutex_);
  hanBefore_.clear();
  sentenceBefore_.clear();
  recurBigrams_.clear();
  refinePending_ = false;
  forgetRefined();
  sentenceCache_ = {};
  followingMemo_ = {};
  followingPathTokens_.clear();
  pendingFollowing_.clear();
  ScratchBuffer<CharCacheEntry>().swap(charCache_);
  charCacheCount_ = 0;
  std::vector<WordIds>().swap(wordIds_);
  std::vector<WalkMemo>().swap(memo_);
  std::vector<std::string>().swap(memoReadings_);
}

double LatticeDecoder::wordScore(uint32_t first, uint32_t second, uint32_t word, double unigramScore) const {
  std::optional<double> pair =
      second != kNoWord && word != kNoWord ? bigram_->log10Probability(second, word) : std::nullopt;
  if (!pair) return unigramScore + std::log10(1 - contextWeight_);
  double context = std::pow(10, *pair);
  if (std::optional<double> triple = first != kNoWord ? bigram_->log10Probability(first, second, word) : std::nullopt) {
    context = trigramWeight_ * std::pow(10, *triple) + (1 - trigramWeight_) * context;
  }
  return std::log10(contextWeight_ * context + (1 - contextWeight_) * std::pow(10, unigramScore));
}
DecodeResult LatticeDecoder::decode(const Lattice& lattice, const CancelToken* cancel) {
  // Only a refining decode can be in the background; the key walks, which never refine, take no lock.
  std::unique_lock<std::mutex> refining(refineMutex_, std::defer_lock);
  if (lattice.refining) refining.lock();
  // A cancelled decode leaves the memo with the states it took out of it (Walk::restoreMemo).
  struct Uncancel {
    SentenceModel::Cache& cache;
    std::vector<WalkMemo>& memo;
    ~Uncancel() {
      cache.cancel = nullptr;
      if (std::uncaught_exceptions()) memo.clear();
    }
  } uncancel{sentenceCache_, memo_};
  sentenceCache_.cancel = cancel;
  DecodeResult out;
  refinePending_ = false;
  followingPathTokens_.clear();
  pendingFollowing_.clear();
  const size_t n = lattice.length;
  if (n == 0 || lattice.nodes.empty()) {
    forgetRefined();
    return out;
  }

  Walk walk(*this, lattice, cancel);
  walk.addWords();
  walk.restoreMemo();
  if (!walk.findPath()) return out;

  static const bool rerankAllKeys = std::getenv("PK_RERANK_ALL_KEYS") != nullptr;
  const bool cascadeGated = lattice.readingShown && !lattice.isRomanized && !rerankAllKeys;
  // Deferred, a walk leaves the sentence model, its cache included, to the refining decoder: even a lone
  // syllable's words, ranked by it in rankCandidates().
  refinePending_ = deferRerank_ && !lattice.refining && sentences_ && !cascadeGated;
  const bool readsSentence = sentences_ && !cascadeGated && !refinePending_;
  std::vector<uint32_t> prefixTokens;
  if (readsSentence) prefixTokens = tokensBefore();
  std::vector<bool> doubtful(lattice.markDoubtful ? n : 0, false);
  const bool multiUnit = n > 1 || walk.choices()[walk.path()[0]].unitCount > 1;
  if (readsSentence && (multiUnit || !prefixTokens.empty())) {
    Rerank(*this, walk, prefixTokens).run(doubtful, out.sentenceAlternatives);
  }
  std::vector<size_t> tokenAt;
  if (readsSentence) {
    walk.checkCancel();
    tokenAt = readPath(walk, prefixTokens);
  }
  for (size_t i = 0; i < walk.path().size(); i++) rankCandidates(walk, i, doubtful, tokenAt, out);
  walk.saveMemo();
  out.refinePending = refinePending_;
  if (readsSentence) keepRefined(lattice, out);
  else holdRefined(lattice, out);
  return out;
}

std::vector<LatticeDecoder::Pick> LatticeDecoder::PicksOf(const Lattice& lattice) {
  std::vector<Pick> picks;
  for (const LatticeNode& node : lattice.nodes) {
    if (node.overridden) picks.push_back({node.start, node.length, node.overrideValue});
  }
  return picks;
}

void LatticeDecoder::keepRefined(const Lattice& lattice, const DecodeResult& result) {
  refined_ = {result.segments, result.segmentWords, PicksOf(lattice)};
}

void LatticeDecoder::popRefined(size_t count) {
  size_t gone = 0;
  while (gone < refined_.segments.size() && refined_.segments[gone].start < count) gone++;
  const auto drop = static_cast<ptrdiff_t>(gone);
  refined_.segments.erase(refined_.segments.begin(), refined_.segments.begin() + drop);
  refined_.segmentWords.erase(refined_.segmentWords.begin(), refined_.segmentWords.begin() + drop);
  std::erase_if(refined_.picks, [&](const Pick& pick) { return pick.start < count; });
  for (Segment& segment : refined_.segments) segment.start -= count;
  for (Pick& pick : refined_.picks) pick.start -= count;
}

// Puts the refined words back over the walk's, from the start to the last place where both end a word and nothing
// before was typed or picked anew. The word the new key goes on with stays the walk's.
// shortcut: words after a cursor moved back are not held, upgrade if typing mid-sentence is seen to flicker.
void LatticeDecoder::holdRefined(const Lattice& lattice, DecodeResult& result) const {
  if (refined_.segments.empty()) return;
  const std::vector<Pick> picks = PicksOf(lattice);
  size_t limit = lattice.length;
  const auto [now, then] = std::mismatch(picks.begin(), picks.end(), refined_.picks.begin(), refined_.picks.end());
  if (now != picks.end()) limit = std::min(limit, now->start);
  if (then != refined_.picks.end()) limit = std::min(limit, then->start);

  std::vector<Segment> held;
  size_t end = 0, keep = 0, replaced = 0, walked = 0;
  for (const Segment& segment : refined_.segments) {
    if (segment.start != end || end + segment.length > limit) break;
    // English among Zhuyin gets a new reading each time its keys are read again: its text tells it.
    auto node = std::find_if(lattice.nodes.begin(), lattice.nodes.end(), [&](const LatticeNode& n) {
      return n.start == segment.start && n.length == segment.length &&
             (n.reading == segment.reading ||
              (n.punctuation && !n.unigrams().empty() && n.unigrams().front().value() == segment.text));
    });
    if (node == lattice.nodes.end()) break;
    held.push_back(segment);
    held.back().reading = node->reading;
    end += segment.length;
    while (walked < result.segments.size() && result.segments[walked].start + result.segments[walked].length <= end) walked++;
    if (walked > 0 && result.segments[walked - 1].start + result.segments[walked - 1].length == end) {
      keep = held.size();
      replaced = walked;
    }
  }
  held.resize(keep);
  auto splice = [&](auto& into, auto first) {
    into.erase(into.begin(), into.begin() + static_cast<ptrdiff_t>(replaced));
    into.insert(into.begin(), first, first + static_cast<ptrdiff_t>(keep));
  };
  splice(result.segments, held.begin());
  splice(result.segmentWords, refined_.segmentWords.begin());
}

// The sentence model's tokens for the text before the lattice, back to the first character it does not know.
std::vector<uint32_t> LatticeDecoder::tokensBefore(const SentenceModel& model) const {
  std::vector<uint32_t> tokens;
  for (size_t i = sentenceBefore_.size(); i > 0; i--) {
    if (sentenceBefore_[i - 1] == 0) {
      tokens.push_back(SentenceModel::kStartToken);
      tokens.push_back(SentenceModel::kEndToken);
      continue;
    }
    auto token = model.tokenId(sentenceBefore_[i - 1]);
    if (!token) break;
    tokens.push_back(*token);
  }
  std::reverse(tokens.begin(), tokens.end());
  return tokens;
}

// Keeps the tokens of the path the walk ended with, for ranking candidates by what surrounds them. Returns where
// each segment's first character is among them.
std::vector<size_t> LatticeDecoder::readPath(const Walk& walk, const std::vector<uint32_t>& prefixTokens) {
  std::u32string points;
  std::vector<size_t> tokenAt;
  for (int p : walk.path()) {
    tokenAt.push_back(points.size());
    for (uint32_t point : CharModel::CodePoints(walk.spelling(p))) points.push_back(point);
  }
  const size_t from = PrefixStart(prefixTokens.size(), points.size(), sentences_->context());
  followingPathTokens_.assign(prefixTokens.begin() + static_cast<ptrdiff_t>(from), prefixTokens.end());
  for (size_t& at : tokenAt) at += followingPathTokens_.size();
  for (size_t i = 0; i < points.size(); i++) {
    auto token = sentences_->tokenId(points[i]);
    followingPathTokens_.push_back(token ? *token : UnreadToken(points, i));
  }
  followingSentenceWeight_ = sentenceWeight();
  pendingFollowing_.resize(walk.path().size());
  return tokenAt;
}

// Publishes segment `i` of the path with its candidates, ranked by the words around it. With the sentence model at
// hand (`tokenAt`, from readPath), the candidates are also ranked by how it reads each one's first character after
// the sentence so far: the pairs and triples around a syllable know too few of its homophones (就寄, 寄吧).
void LatticeDecoder::rankCandidates(Walk& walk, size_t i, const std::vector<bool>& sentenceDoubtful,
                                    const std::vector<size_t>& tokenAt, DecodeResult& out) {
  Lexicon& lexicon = *lexicon_;
  const std::vector<int>& path = walk.path();
  const std::vector<Walk::Choice>& choices = walk.choices();
  auto idAt = [&](long at) {
    return at == -1 ? walk.opening() : at < 0 ? kNoWord : at >= static_cast<long>(path.size()) ? walk.boundary() : choices[path[at]].id;
  };
  const Walk::Choice& choice = choices[path[i]];
  const std::string& text = walk.spelling(choice);
  const LatticeNode& node = *choice.node;
  const int beforeLast = i >= 2 ? path[i - 2] : -1, last = i >= 1 ? path[i - 1] : -1;
  const long at = static_cast<long>(i);
  uint32_t first = i > 0 ? idAt(at - 2) : kNoWord, previous = idAt(at - 1);
  const Walk::Choice* next = i + 1 < path.size() ? &choices[path[i + 1]] : nullptr;
  const Walk::Choice* afterNext = i + 2 < path.size() ? &choices[path[i + 2]] : nullptr;
  const InlineChars& lastChars = i >= 1 ? choices[last].chars : walk.openingChars();
  const InlineChars* beforeLastChars = i >= 2 ? &choices[beforeLast].chars : i == 1 ? &walk.openingChars() : nullptr;
  const InlineChars& afterNextChars = afterNext ? afterNext->chars : Walk::EndChars();
  auto local = [&](uint32_t word, double unigramScore, double readingBonus, const InlineChars& chars) {
    double total = walk.score(first, previous, word, unigramScore) + readingBonus + walk.charScore(beforeLastChars, lastChars, chars);
    total += walk.score(previous, word, idAt(at + 1), next ? next->unigramScore : kEndScore) +
             walk.charScore(&lastChars, chars, next ? next->chars : Walk::EndChars());
    if (next) {
      total += walk.score(word, next->id, idAt(at + 2), afterNext ? afterNext->unigramScore : kEndScore) +
               walk.charScore(&chars, next->chars, afterNextChars);
    }
    return total;
  };
  const double chosen = local(choice.id, choice.unigramScore, choice.readingBonus, choice.chars);
  std::vector<std::pair<double, std::string>> words{{chosen, text}};
  const auto& unigrams = node.unigrams();
  auto rank = [&](size_t from, size_t to) {
    for (size_t k = from; k < std::min(to, unigrams.size()); k++) {
      if (IsMacro(unigrams[k].rawValue())) continue;
      const std::string& value = unigrams[k].value();
      if (value == text) continue;
      InlineChars chars = scoresChars() ? DecodeCodePoints(value) : InlineChars{};
      double readingBonus = node.extraPenalty;
      if ((choice.unitCount == 1 || lexicon.isJapanese()) && !node.punctuation && !lexicon.isUserPhrase(node.reading, value)) {
        readingBonus += kReadingWeight * std::max(lexicon.readingPenalty(node.reading, value), -kReadingCap);
      }
      const double userLift = walk.userBoost(beforeLast, last, choice, value);
      words.emplace_back(local(walk.wordId(node, k), unigrams[k].score(), readingBonus, chars) + userLift, value);
    }
  };
  rank(0, kWordsPerNode);

  bool doubtful = false;
  if (!sentenceDoubtful.empty() && !node.overridden && !walk.learned(last, choice)) {
    const auto from = sentenceDoubtful.begin() + static_cast<ptrdiff_t>(choice.start);
    const auto to = from + static_cast<ptrdiff_t>(choice.length);
    doubtful = std::find(from, to, true) != to || std::any_of(words.begin(), words.end(), [&](const auto& word) {
                 return word.second != text && chosen - word.first < kDoubtfulScoreGap;
               });
  }

  if (!tokenAt.empty() && !node.punctuation) {
    rank(kWordsPerNode, kProposalWordsPerNode);
    // A character the model does not know counts as the least likely of those it does: [UNK] is every rare
    // character together, and likelier than most.
    std::vector<double> reads(words.size(), std::nan(""));
    double least = 0.0;
    for (size_t w = 0; w < words.size(); w++) {
      auto token = sentences_->tokenId(CharModel::CodePoints(words[w].second)[0]);
      if (token) reads[w] = sentences_->log10Next(followingPathTokens_, tokenAt[i], *token, sentenceCache_);
      if (!std::isnan(reads[w])) least = std::min(least, reads[w]);
    }
    for (size_t w = 0; w < words.size(); w++) words[w].first += followingSentenceWeight_ * (std::isnan(reads[w]) ? least : reads[w]);
    // Defer right-context re-ranking of the first two pages until candidates for this segment are requested.
    const size_t after = tokenAt[i] + CharModel::CodePoints(text).size();
    if (after < followingPathTokens_.size() && words.size() > 1) {
      pendingFollowing_[i] = {tokenAt[i], after, node.overridden, true, node.reading, words};
    }
  }
  SortCandidates(lexicon, node.reading, node.overridden, words);
  out.segments.push_back({text, node.reading, choice.start, choice.length, doubtful, node.overridden, choice.macro});
  std::vector<std::string>& order = out.segmentWords.emplace_back();
  if (!node.punctuation) {
    for (auto& [score, value] : words) order.push_back(std::move(value));
  }
}

bool LatticeDecoder::rankSegmentFollowing(size_t segmentIndex, std::vector<std::string>& segmentWords) const {
  std::lock_guard<std::mutex> lock(refineMutex_);
  if (!sentences_ || segmentIndex >= pendingFollowing_.size()) return false;
  PendingFollowing& pending = pendingFollowing_[segmentIndex];
  if (!pending.ready) return false;
  pending.ready = false;
  auto words = std::move(pending.words);
  pending.words.clear();
  if (words.size() <= 1 || pending.after >= followingPathTokens_.size()) return false;

  std::vector<size_t> order(words.size());
  std::iota(order.begin(), order.end(), size_t{0});
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return words[a].first > words[b].first; });

  std::vector<std::vector<uint32_t>> tried;
  std::vector<size_t> triedWord;
  std::u32string key(followingPathTokens_.begin(),
                     followingPathTokens_.begin() + static_cast<ptrdiff_t>(pending.tokenAt));
  key += static_cast<char32_t>(followingPathTokens_[pending.after]);
  for (size_t r = 0; r < std::min(order.size(), kWordsRankedByFollowing); r++) {
    std::optional<std::vector<uint32_t>> tokens = sentences_->encode(CharModel::CodePoints(words[order[r]].second));
    if (!tokens || pending.tokenAt + tokens->size() != pending.after) continue;
    key += static_cast<char32_t>(UINT32_MAX);
    key.append(tokens->begin(), tokens->end());
    tokens->insert(tokens->begin(), followingPathTokens_.begin(),
                   followingPathTokens_.begin() + static_cast<ptrdiff_t>(pending.tokenAt));
    tried.push_back(std::move(*tokens));
    triedWord.push_back(order[r]);
  }
  auto found = followingMemo_.find(key);
  if (found == followingMemo_.end() && tried.size() > 1) {
    if (followingMemo_.size() >= kFollowingMemoSize) followingMemo_.clear();
    sentences_->log10Probabilities(tried, sentenceCache_);  // leaves each one's states in the cache for log10Next
    std::vector<double> rest(tried.size());
    for (size_t k = 0; k < tried.size(); k++) {
      rest[k] = sentences_->log10Next(tried[k], pending.after, followingPathTokens_[pending.after], sentenceCache_);
      for (size_t j = pending.tokenAt + 1; j < pending.after; j++) {
        rest[k] += sentences_->log10Next(tried[k], j, tried[k][j], sentenceCache_);
      }
    }
    found = followingMemo_.emplace(std::move(key), std::move(rest)).first;
  }
  if (found == followingMemo_.end() ||
      std::any_of(found->second.begin(), found->second.end(), [](double rest) { return std::isnan(rest); })) {
    return false;
  }

  std::vector<double> scores;
  scores.reserve(triedWord.size());
  for (size_t word : triedWord) scores.push_back(words[word].first);
  std::vector<size_t> ranked(tried.size());
  std::iota(ranked.begin(), ranked.end(), size_t{0});
  std::stable_sort(ranked.begin(), ranked.end(), [&](size_t a, size_t b) {
    return scores[a] + followingSentenceWeight_ * found->second[a] >
           scores[b] + followingSentenceWeight_ * found->second[b];
  });
  for (size_t k = 0; k < ranked.size(); k++) words[triedWord[ranked[k]]].first = scores[k];

  SortCandidates(*lexicon_, pending.reading, pending.overridden, words);
  segmentWords.clear();
  segmentWords.reserve(words.size());
  for (auto& [wScore, value] : words) segmentWords.push_back(std::move(value));
  return true;
}

}  // namespace ProjectKey
