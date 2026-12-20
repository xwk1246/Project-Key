#include "model/LatticeDecoder.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <exception>
#include <limits>
#include <numeric>
#include <unordered_map>

#include "model/Lexicon.h"
#include "common/Utf8.h"

namespace ProjectKey {

using Formosa::Gramambular2::LanguageModel;

namespace {

constexpr double kDoubtfulScoreGap = 0.75;
constexpr size_t kWordsPerNode = 10;
constexpr size_t kProposalWordsPerNode = 60;
constexpr size_t kWordsRankedByFollowing = 18;  // two pages, so right context can promote a second-page candidate
constexpr size_t kFollowingMemoSize = 256;
constexpr double kEndScore = -0.72;
constexpr uint32_t kNoWord = UINT32_MAX;
constexpr size_t kWordBeforeLength = 4;
constexpr size_t kSentenceBeforeLength = 62;
constexpr size_t kSentenceBeforeStep = 16;
constexpr size_t kRecurrenceBeforeLength = 64;
constexpr size_t kMaxSandhiCandidates = 3;
constexpr double kCoveredSingleBigramDiscount = 0.75;
constexpr double kCoveredSingleSplitPenalty = 0.3;
constexpr double kDetachedSuffixPenalty = 1.0;
// Log10 ratios: roughly 2:1 for local character evidence, 3:1 for
// the original walk, and 30:1 before protecting a split compound.
constexpr double kLocalEvidence = 0.3;
constexpr double kWalkEvidence = 0.5;
constexpr double kCompoundEvidence = 1.5;
constexpr double kPronounMargin = 5.0;
constexpr double kNoCharModel = 1e-4;
constexpr double kSoftSingleUserBoost = 1.0;
constexpr double kAnchoredSingleUserBoost = 2.5;  // toneless single char with exact 2-char Han context in UserChoices

uint64_t PairKey(uint32_t first, uint32_t second) {
  return (static_cast<uint64_t>(first) << 32) | static_cast<uint64_t>(second);
}

std::string_view StripToneMarker(std::string_view syllable) {
  for (std::string_view tone : {"ˊ", "ˇ", "ˋ", "˙"}) {
    if (syllable.ends_with(tone)) return syllable.substr(0, syllable.size() - tone.size());
  }
  return syllable;
}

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

struct InlineChars {
  static constexpr size_t kInlineCap = 8;
  uint32_t inlineBuf[kInlineCap]{};
  uint8_t inlineSize = 0;
  std::vector<uint32_t> overflow;

  bool empty() const { return inlineSize == 0 && overflow.empty(); }
  size_t size() const { return overflow.empty() ? inlineSize : overflow.size(); }
  const uint32_t* data() const { return overflow.empty() ? inlineBuf : overflow.data(); }
  uint32_t operator[](size_t i) const { return data()[i]; }
  uint32_t front() const { return data()[0]; }
  uint32_t back() const { return data()[size() - 1]; }
  const uint32_t* begin() const { return data(); }
  const uint32_t* end() const { return data() + size(); }

  void push_back(uint32_t cp) {
    if (!overflow.empty()) {
      overflow.push_back(cp);
    } else if (inlineSize < kInlineCap) {
      inlineBuf[inlineSize++] = cp;
    } else {
      overflow.assign(inlineBuf, inlineBuf + kInlineCap);
      overflow.push_back(cp);
    }
  }
};

InlineChars DecodeCodePoints(std::string_view s) {
  InlineChars out;
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i++]);
    int extra = c < 0x80 ? 0 : (c >> 5) == 0x6 ? 1 : (c >> 4) == 0xe ? 2 : (c >> 3) == 0x1e ? 3 : -1;
    if (extra < 0) {
      out.push_back(0xfffd);
      continue;
    }
    uint32_t cp = extra == 0 ? c : c & (0x3f >> extra);
    bool ok = true;
    for (int k = 0; k < extra; k++) {
      if (i >= s.size() || (static_cast<unsigned char>(s[i]) & 0xc0) != 0x80) {
        out.push_back(0xfffd);
        ok = false;
        break;
      }
      cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3f);
    }
    if (ok) out.push_back(cp);
  }
  return out;
}

double Now() {
  return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

uint32_t HashSpanWord(std::string_view value, size_t start, size_t length) {
  uint32_t h = 2166136261u;
  for (unsigned char c : value) h = (h ^ c) * 16777619u;
  h = (h ^ static_cast<uint32_t>(start)) * 16777619u;
  h = (h ^ static_cast<uint32_t>(length)) * 16777619u;
  return h == 0 ? 1u : h;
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
  sentences_ = sentences && sentences->isLoaded() ? std::move(sentences) : nullptr;
  sentenceCache_.clear();
  followingMemo_.clear();
}

void LatticeDecoder::setUserChoices(std::shared_ptr<UserChoices> userChoices) {
  std::lock_guard<std::mutex> lock(refineMutex_);
  userChoices_ = std::move(userChoices);
}

// Copy configuration from the foreground decoder, leaving context and caches behind.
std::shared_ptr<LatticeDecoder> LatticeDecoder::newRefiner() const {
  auto fresh = std::make_shared<LatticeDecoder>(lexicon_, bigram_, userModel_, contextWeight_, trigramWeight_,
                                                 chars_, charWeight_, personal_);
  fresh->profile_ = profile_;
  fresh->sentences_ = sentences_;
  fresh->userChoices_ = userChoices_;
  return fresh;
}

void LatticeDecoder::clearMemory() {
  std::lock_guard<std::mutex> lock(refineMutex_);
  hanBefore_.clear();
  sentenceBefore_.clear();
  recurBigrams_.clear();
  refinePending_ = false;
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
  // A cancelled decode leaves the memo with the states it took out of it (Restore prefix DP memo).
  struct Uncancel {
    SentenceModel::Cache& cache;
    std::vector<WalkMemo>& memo;
    ~Uncancel() {
      cache.cancel = nullptr;
      if (std::uncaught_exceptions()) memo.clear();
    }
  } uncancel{sentenceCache_, memo_};
  sentenceCache_.cancel = cancel;
  // Between the rerank's stages, besides the model's own checks (SentenceModel::Cache::cancel).
  auto checkCancel = [cancel] {
    if (cancel && cancel->isStale()) throw Cancelled{};
  };
  DecodeResult out;
  refinePending_ = false;
  followingPathTokens_.clear();
  pendingFollowing_.clear();
  const size_t n = lattice.length;
  if (n == 0 || lattice.nodes.empty()) return out;

  using State = WalkState;
  struct Choice {
    size_t start, length, unitCount;
    const LatticeNode* node;
    uint32_t surface;  // index in the lattice-local spelling table
    uint32_t id;
    double unigramScore;
    double unigramTerm;
    double noPairScore;
    double readingBonus;
    std::vector<State> states;
    InlineChars chars;
    bool rareReading = false;
    uint32_t label = 0;
  };

  // Fixed candidates belong to the lattice. Only transient sandhi and
  // proposal strings need owning storage beyond the producing loop.
  std::vector<const std::string*> surfaces;
  surfaces.reserve(n * 24);
  std::deque<std::string> temporary;
  auto surfaceId = [&](const std::string& value) {
    surfaces.push_back(&value);
    return static_cast<uint32_t>(surfaces.size() - 1);
  };
  auto spelling = [&](const Choice& choice) -> const std::string& { return *surfaces[choice.surface]; };

  const uint32_t boundary = bigram_ ? bigram_->id(Bigram::kBoundary).value_or(kNoWord) : kNoWord;
  auto idOf = [&](const std::string& value) { return bigram_ ? bigram_->id(value).value_or(kNoWord) : kNoWord; };

  wordIds_.resize(lattice.nodes.size());
  for (size_t i = 0; i < lattice.nodes.size(); ++i) {
    const auto& owner = lattice.nodes[i].unigramOwner;
    auto& row = wordIds_[i];
    if (owner.expired() || owner.owner_before(row.owner) || row.owner.owner_before(owner)) {
      row.owner = owner;
      row.ids.clear();
    }
  }
  auto wordId = [&](const LatticeNode& node, size_t k) {
    if (!bigram_) return kNoWord;
    auto& ids = wordIds_[&node - lattice.nodes.data()].ids;
    const auto& words = node.unigrams();
    if (k >= kProposalWordsPerNode) return idOf(words[k].value());
    while (ids.size() <= k) ids.push_back(idOf(words[ids.size()].value()));
    return ids[k];
  };

  const double oneMinusContext = 1.0 - contextWeight_;
  const double logBackoff = std::log10(oneMinusContext);
  const double oneMinusTrigram = 1.0 - trigramWeight_;

  struct PairLookup {
    bool hasPair = false;
    double pairProb = 0.0;
    double pairOnlyScore = 0.0;
  };
  auto lookupPair = [&](uint32_t second, uint32_t word, double unigramTerm, double noPairScore) -> PairLookup {
    if (!bigram_ || second == kNoWord || word == kNoWord) return {false, 0.0, noPairScore};
    std::optional<double> pair = bigram_->log10Probability(second, word);
    if (!pair) return {false, 0.0, noPairScore};
    double pairProb = std::pow(10.0, *pair);
    return {true, pairProb, std::log10(contextWeight_ * pairProb + unigramTerm)};
  };
  auto scoreWithPair = [&](uint32_t first, uint32_t second, uint32_t word, const PairLookup& pair, double unigramTerm) {
    if (!pair.hasPair || first == kNoWord) return pair.pairOnlyScore;
    std::optional<double> triple = bigram_->log10Probability(first, second, word);
    if (!triple) return pair.pairOnlyScore;
    double context = trigramWeight_ * std::pow(10.0, *triple) + oneMinusTrigram * pair.pairProb;
    return std::log10(contextWeight_ * context + unigramTerm);
  };
  auto score = [&](uint32_t first, uint32_t second, uint32_t word, double unigramScore) {
    return bigram_ ? wordScore(first, second, word, unigramScore) : unigramScore;
  };

  static const InlineChars kEndChars = [] {
    InlineChars c;
    c.push_back(CharModel::kBoundary);
    return c;
  }();

  auto charScore = [&](const InlineChars* beforeLast, const InlineChars& last, const InlineChars& chars) {
    if (!scoresChars()) return 0.0;
    if (charCache_.empty()) charCache_.resize(kCharCacheSlots);
    uint32_t first = CharModel::kBoundary, second = CharModel::kBoundary;
    for (const InlineChars* part : {beforeLast, &last}) {
      if (!part) continue;
      for (uint32_t c : *part) {
        first = second;
        second = c;
      }
    }
    double total = 0;
    constexpr size_t kMask = kCharCacheSlots - 1;
    for (uint32_t next : chars) {
      uint64_t key = (static_cast<uint64_t>(first) << CharModel::kBits | second) << CharModel::kBits | next;
      uint64_t h = key * 0x9E3779B97F4A7C15ULL;
      size_t bucket = static_cast<size_t>((h >> 32) ^ h) & kMask;
      size_t slot = bucket;
      bool hit = false;
      bool emptySlot = false;
      for (size_t probe = 0; probe < 8; probe++) {
        size_t at = (bucket + probe) & kMask;
        uint64_t entryKey = charCache_[at].key;
        if (entryKey == key) {
          total += charCache_[at].value;
          hit = true;
          break;
        }
        if (entryKey == UINT64_MAX) {
          slot = at;
          emptySlot = true;
          break;
        }
      }
      if (!hit) {
        if (charCacheCount_ > (kCharCacheSlots * 3) / 4) {
          std::fill(charCache_.begin(), charCache_.end(), CharCacheEntry{});
          charCacheCount_ = 0;
          slot = bucket;
          emptySlot = true;
        }
        double p = chars_ ? chars_->probability(first, second, next) : kNoCharModel;
        if (personal_) p = personal_->blend(p, first, second, next);
        double logP = std::log10(p);
        if (emptySlot) charCacheCount_++;
        charCache_[slot] = {key, logP};
        total += logP;
      }
      first = second;
      second = next;
    }
    return charWeight_ * total;
  };

  Lexicon& lexicon = *lexicon_;
  const bool trackChars = scoresChars() || !recurBigrams_.empty();
  auto recurBonus = [&](const InlineChars* previousChars, const InlineChars& currentChars) {
    if (recurBigrams_.empty() || currentChars.empty()) return 0.0;
    double bonus = 0.0;
    if (previousChars && !previousChars->empty()) {
      if (recurBigrams_.count(PairKey(previousChars->back(), currentChars.front()))) bonus += kRecurBonus;
    }
    for (size_t i = 1; i < currentChars.size(); i++) {
      if (recurBigrams_.count(PairKey(currentChars[i - 1], currentChars[i]))) bonus += kRecurBonus;
    }
    return bonus;
  };

  // Context preparation.
  size_t wordBeforeStart = hanBefore_.size();
  for (size_t count = 0; wordBeforeStart > 0 && count < kWordBeforeLength; count++) {
    size_t at = wordBeforeStart - 1;
    while (at > 0 && (static_cast<unsigned char>(hanBefore_[at]) & 0xC0) == 0x80) at--;
    wordBeforeStart = at;
  }
  std::string wordBefore = hanBefore_.substr(wordBeforeStart);
  uint32_t opening = wordBefore.empty() ? boundary : kNoWord;
  for (size_t at = 0; at < wordBefore.size() && opening == kNoWord;) {
    opening = idOf(wordBefore.substr(at));
    do at++; while (at < wordBefore.size() && (wordBefore[at] & 0xC0) == 0x80);
  }
  InlineChars openingChars = scoresChars() ? DecodeCodePoints(wordBefore) : InlineChars{};
  if (personal_ && personal_->version() != personalVersion_) {
    std::fill(charCache_.begin(), charCache_.end(), CharCacheEntry{});
    charCacheCount_ = 0;
    memo_.clear();
    personalVersion_ = personal_->version();
  }
  if (userChoices_ && userChoices_->version() != userChoicesVersion_) {
    memo_.clear();
    userChoicesVersion_ = userChoices_->version();
  }

  std::vector<Choice> choices;
  std::vector<std::vector<int>> endingAt(n + 1);
  std::vector<int> path;
  std::vector<bool> sentenceDoubtful;
  const double now = Now();
  const int64_t today = userChoices_ ? UserChoices::Today() : 0;

  auto isTonelessSingle = [&](const Choice& choice) {
    return lattice.softSingleToneless && choice.unitCount == 1 &&
           (lattice.isRomanized || (!choice.node->reading.empty() && choice.node->reading.back() == kAnyTone));
  };
  auto userSuggested = [&](int previous, const Choice& choice) {
    if (!userModel_ || choice.node->overridden || choice.node->punctuation) return false;
    const std::string empty;
    const Choice* before = previous >= 0 ? &choices[previous] : nullptr;
    std::string key = LatticeDecoder::UserKey(before ? before->node->reading : empty, before ? spelling(*before) : empty, choice.node->reading);
    return userModel_->suggest(key, now).candidate == spelling(choice);
  };
  auto learned = [&](int previous, const Choice& choice) {
    return !isTonelessSingle(choice) && userSuggested(previous, choice);
  };
  auto persistentBoost = [&](int previous, const Choice& choice) {
    if (!userChoices_ || choice.node->overridden || choice.node->punctuation) return 0.0;
    std::string ctxHan = previous >= 0 ? spelling(choices[previous]) : hanBefore_;
    if (previous >= 0 && CharModel::CodePoints(ctxHan).size() < 2) {
      int prevPrev = -1;
      if (!choices[previous].states.empty()) prevPrev = choices[previous].states[0].previous;
      ctxHan = (prevPrev >= 0 ? spelling(choices[prevPrev]) : hanBefore_) + ctxHan;
    }
    size_t endPos = choice.start + choice.length;
    std::string nextSyl = endPos < lattice.unitReadings.size() ? lattice.unitReadings[endPos] : "";
    return userChoices_->boost(ctxHan, nextSyl, choice.node->reading, spelling(choice), today);
  };
  auto transition = [&](int previous, const Choice& choice) {
    if (!lattice.transition || previous < 0 || choice.node->overridden) return 0.0;
    return lattice.transition(choices[previous].label, choice.label);
  };
  auto softUserBoost = [&](int previous, const Choice& choice) {
    if (!isTonelessSingle(choice)) return 0.0;
    double pBoost = persistentBoost(previous, choice);
    bool suggested = userSuggested(previous, choice);
    if (pBoost > 0.0 && (suggested || pBoost >= 0.6)) return kAnchoredSingleUserBoost;
    return suggested ? kSoftSingleUserBoost : 0.0;
  };

  // Precompute covered 2-unit spans for 1+1 discount, and single-unit nodes ending at each position for particle proposals.
  std::unordered_set<uint64_t> coveredPairs;
  std::vector<const LatticeNode*> singleEndingAt(n + 1, nullptr);

  struct Pick {
    size_t start, length;
    InlineChars chars;
    double lift;
  };
  std::vector<Pick> picks;
  if (lattice.allowPickExtension) {
    for (const LatticeNode& node : lattice.nodes) {
      if (node.overridden) {
        picks.push_back({node.start, node.length, DecodeCodePoints(node.overrideValue), node.overrideLift});
      }
    }
  }

  choices.reserve(n * 24);
  for (const LatticeNode& node : lattice.nodes) {
    checkCancel();
    const size_t start = node.start;
    const size_t length = node.length;
    const size_t unitCount = node.unitCount;
    const std::string& reading = node.reading;
    const bool punctuation = node.punctuation;
    if (!punctuation && unitCount == 2) coveredPairs.insert(PairKey(static_cast<uint32_t>(start), static_cast<uint32_t>(start + length)));
    if (!punctuation && unitCount == 1 && !singleEndingAt[start + length]) singleEndingAt[start + length] = &node;

    auto add = [&](const std::string& value, double unigramScore, bool applyReadingPrior, size_t index = SIZE_MAX) {
      if (unitCount >= 2 && !punctuation && !node.overridden && !lexicon.isJapanese()) {
        std::vector<uint32_t> points = CharModel::CodePoints(value);
        if (std::none_of(points.begin(), points.end(), CharModel::IsHan) && !lexicon.isUserPhrase(reading, value)) return;
      }
      endingAt[start + length].push_back(static_cast<int>(choices.size()));
      uint32_t id = punctuation ? boundary : index == SIZE_MAX ? idOf(value) : wordId(node, index);
      InlineChars chars = !trackChars ? InlineChars{} : punctuation ? kEndChars : DecodeCodePoints(value);
      double readingBonus = node.extraPenalty;
      bool rare = false;
      if (punctuation) {
        unigramScore = kEndScore;
      } else if (applyReadingPrior && (unitCount == 1 || lexicon.isJapanese()) && !node.overridden &&
                 !lexicon.isUserPhrase(reading, value)) {
        auto prior = lexicon.readingPrior(reading, value);
        readingBonus += kReadingWeight * std::max(prior.penalty, -kReadingCap);
        rare = prior.rare;
      }
      if (lattice.allowPickExtension && !picks.empty() && !node.overridden) {
        InlineChars decodedWord;
        if (!trackChars || punctuation) decodedWord = DecodeCodePoints(value);
        const InlineChars& word = (trackChars && !punctuation) ? chars : decodedWord;
        for (const Pick& pick : picks) {
          bool inside = start <= pick.start && pick.start + pick.length <= start + length;
          if (inside && word.size() == length && pick.chars.size() == pick.length &&
              std::equal(pick.chars.begin(), pick.chars.end(), word.begin() + (pick.start - start))) {
            unigramScore += pick.lift;
          }
        }
      }
      double unigramTerm = bigram_ ? oneMinusContext * std::pow(10.0, unigramScore) : 0.0;
      double noPairScore = bigram_ ? (unigramScore + logBackoff) : unigramScore;
      choices.push_back({start, length, unitCount, &node, surfaceId(value), id, unigramScore, unigramTerm, noPairScore,
                         readingBonus, {}, std::move(chars), rare});
      if (lattice.label) choices.back().label = lattice.label(node.reading, spelling(choices.back()));
    };

    if (node.overridden) {
      add(node.overrideValue, node.overrideScore, /*applyReadingPrior=*/false);
    } else if (!bigram_ && !userModel_ && !personal_ && !userChoices_ && recurBigrams_.empty()) {
      const auto& unigrams = node.unigrams();
      if (!unigrams.empty()) add(unigrams[0].value(), unigrams[0].score(), /*applyReadingPrior=*/false);
    } else {
      const auto& unigrams = node.unigrams();
      const size_t unigramCount = std::min(kWordsPerNode, unigrams.size());
      for (size_t k = 0; k < unigramCount; k++) {
        add(unigrams[k].value(), unigrams[k].score(), /*applyReadingPrior=*/true, k);
      }
      // Admit user-remembered homophones ranked past kWordsPerNode on toneless/romanized spans
      // (where merging all tones pushes common homophones like 寄 to #28 under ㄐㄧ*) into the
      // Viterbi lattice so personal learning reaches them without admitting toned-Zhuyin macros/emoji.
      const bool tonelessSpan = lattice.isRomanized || (!reading.empty() && reading.back() == kAnyTone);
      if (tonelessSpan && unigramCount < unigrams.size() && !punctuation && ((userChoices_ && !userChoices_->empty()) || userModel_)) {
        std::unordered_set<std::string> remembered;
        if (userChoices_ && !userChoices_->empty()) {
          for (std::string& w : userChoices_->preferredWordsFor(reading, today)) remembered.insert(std::move(w));
        }
        if (userModel_) {
          if (start == 0) {
            std::string cand = userModel_->suggest(LatticeDecoder::UserKey("", "", reading), now).candidate;
            if (!cand.empty()) remembered.insert(std::move(cand));
          } else {
            for (int prev : endingAt[start]) {
              const Choice& before = choices[prev];
              std::string cand = userModel_->suggest(LatticeDecoder::UserKey(before.node->reading, spelling(before), reading), now).candidate;
              if (!cand.empty()) remembered.insert(std::move(cand));
            }
          }
        }
        if (!remembered.empty()) {
          for (size_t k = unigramCount; k < unigrams.size(); k++) {
            if (remembered.count(unigrams[k].value())) {
              add(unigrams[k].value(), unigrams[k].score(), /*applyReadingPrior=*/true, k);
            }
          }
        }
      }
      if (lattice.allowSandhi && bigram_ && unitCount == 1 && !punctuation && start + length < lattice.unitReadings.size()) {
        const std::string& nextReading = lattice.unitReadings[start + length];
        std::string sandhiReading;
        if (reading == "ㄅㄨˊ" && nextReading.ends_with("ˋ")) {
          sandhiReading = "ㄅㄨˋ";
        } else if (reading.ends_with("ˊ") && (nextReading.ends_with("ˇ") || nextReading.ends_with("˙"))) {
          sandhiReading = std::string(StripToneMarker(reading)) + "ˇ";
        }
        if (!sandhiReading.empty()) {
          const auto sandhiUnigrams = lexicon.getUnigrams(sandhiReading);
          std::string_view sandhiAdded[kMaxSandhiCandidates]{};
          size_t added = 0;
          for (const auto& su : sandhiUnigrams) {
            if (added >= kMaxSandhiCandidates) break;
            const std::string& val = su.value();
            bool duplicate = false;
            for (size_t k = 0; k < unigramCount; k++) {
              if (unigrams[k].value() == val) {
                duplicate = true;
                break;
              }
            }
            if (!duplicate) {
              for (size_t s = 0; s < added; s++) {
                if (sandhiAdded[s] == val) {
                  duplicate = true;
                  break;
                }
              }
            }
            if (!duplicate) {
              sandhiAdded[added++] = val;
              add(temporary.emplace_back(val), su.score() - kSandhiPenalty, /*applyReadingPrior=*/false);
            }
          }
        }
      }
    }
  }

  // Restore prefix DP memo.
  static const bool noMemo = std::getenv("PK_NO_WALK_MEMO") != nullptr;
  if (!lattice.keepMemo || memoProfile_ != profile_ || noMemo || lattice.unitReadings.size() != n) memo_.clear();
  if (!memo_.empty()) {
    size_t same = 0;
    while (same < n && same < memoReadings_.size() && lattice.unitReadings[same] == memoReadings_[same]) same++;
    std::vector<int> newIndex(memo_.size(), -1);
    std::vector<size_t> kept(n + 1, 0);
    size_t group = 0;
    for (size_t c = 0; c < choices.size(); c++) {
      Choice& choice = choices[c];
      const size_t end = choice.start + choice.length;
      if (end >= same) continue;
      const std::vector<int>& before = endingAt[choice.start];
      if (choice.start > 0 && kept[choice.start] != before.size()) continue;
      while (group < memo_.size() &&
             (memo_[group].start < choice.start ||
              (memo_[group].start == choice.start && memo_[group].length < choice.length))) {
        group++;
      }
      size_t m = group;
      while (m < memo_.size() && memo_[m].start == choice.start && memo_[m].length == choice.length &&
             (memo_[m].id != choice.id ||
              ((choice.id == kNoWord || choice.id == boundary) && memo_[m].value != spelling(choice)))) {
        m++;
      }
      if (m >= memo_.size() || memo_[m].start != choice.start || memo_[m].length != choice.length) continue;
      WalkMemo& old = memo_[m];
      if (old.id != choice.id || old.unigramScore != choice.unigramScore || old.readingBonus != choice.readingBonus) continue;
      bool sameBefore = choice.start == 0 ? old.states.size() == 1 : old.states.size() == before.size();
      for (size_t k = 0; sameBefore && choice.start > 0 && k < before.size(); k++) {
        sameBefore = old.states[k].previous >= 0 && newIndex[old.states[k].previous] == before[k];
      }
      if (!sameBefore) continue;
      choice.states = std::move(old.states);
      for (size_t k = 0; choice.start > 0 && k < before.size(); k++) choice.states[k].previous = before[k];
      newIndex[m] = static_cast<int>(c);
      kept[end]++;
    }
  }

  // Forward Viterbi pass with beam pruning.
  static const double beam = std::getenv("PK_WALK_BEAM") ? std::atof(std::getenv("PK_WALK_BEAM")) : kWalkBeam;
  std::vector<double> floors(n + 1, NAN);
  auto floorAt = [&](size_t at) {
    if (std::isnan(floors[at])) {
      double best = -INFINITY;
      for (int previous : endingAt[at]) {
        for (const State& state : choices[previous].states) best = std::max(best, state.best);
      }
      floors[at] = best - beam;
    }
    return floors[at];
  };

  for (Choice& choice : choices) {
    checkCancel();
    if (!choice.states.empty()) continue;
    if (choice.start == 0) {
      double first = learned(-1, choice)
                         ? 0
                         : score(kNoWord, opening, choice.id, choice.unigramScore) + choice.readingBonus +
                               softUserBoost(-1, choice) + persistentBoost(-1, choice) +
                               charScore(nullptr, openingChars, choice.chars) + recurBonus(nullptr, choice.chars);
      choice.states.push_back({-1, -1, first});
      continue;
    }
    choice.states.reserve(endingAt[choice.start].size());
    const double floor = floorAt(choice.start);
    for (int previous : endingAt[choice.start]) {
      const Choice& before = choices[previous];
      State state{previous, -1, -INFINITY};
      if (std::none_of(before.states.begin(), before.states.end(), [&](const State& s) { return s.best >= floor; })) {
        choice.states.push_back(state);
        continue;
      }
      bool certain = learned(previous, choice);
      if (certain) {
        for (size_t k = 0; k < before.states.size(); k++) {
          if (before.states[k].best > state.best) {
            state.best = before.states[k].best;
            state.back = static_cast<int>(k);
          }
        }
        choice.states.push_back(state);
        continue;
      }
      PairLookup pair = lookupPair(before.id, choice.id, choice.unigramTerm, choice.noPairScore);
      bool fixedChar = !scoresChars() || before.chars.size() >= 2;
      double fixedAdd = transition(previous, choice) + choice.readingBonus + softUserBoost(previous, choice) + persistentBoost(previous, choice) +
                        recurBonus(&before.chars, choice.chars) +
                        (fixedChar ? charScore(nullptr, before.chars, choice.chars) : 0.0);
      for (size_t k = 0; k < before.states.size(); k++) {
        if (before.states[k].best < floor) continue;
        int beforeLast = before.states[k].previous;
        uint32_t first = beforeLast >= 0 ? choices[beforeLast].id : opening;
        double wordTerm = scoreWithPair(first, before.id, choice.id, pair, choice.unigramTerm);
        double cScore = fixedChar ? 0.0 : charScore(beforeLast >= 0 ? &choices[beforeLast].chars : &openingChars, before.chars, choice.chars);
        double total = before.states[k].best + wordTerm + fixedAdd + cScore;
        if (total > state.best) {
          state.best = total;
          state.back = static_cast<int>(k);
        }
      }
      choice.states.push_back(state);
    }
  }

  int last = -1, lastState = -1;
  double lastScore = -INFINITY;
  for (int end : endingAt[n]) {
    for (size_t k = 0; k < choices[end].states.size(); k++) {
      const State& state = choices[end].states[k];
      if (!std::isfinite(state.best)) continue;
      uint32_t first = state.previous >= 0 ? choices[state.previous].id : opening;
      double total = state.best + score(first, choices[end].id, boundary, kEndScore) +
                     charScore(state.previous >= 0 ? &choices[state.previous].chars : &openingChars, choices[end].chars, kEndChars);
      if (total > lastScore) {
        lastScore = total;
        last = end;
        lastState = static_cast<int>(k);
      }
    }
  }
  for (int at = last, k = lastState; at >= 0;) {
    path.push_back(at);
    const State& state = choices[at].states[k];
    at = state.previous;
    k = state.back;
  }
  std::reverse(path.begin(), path.end());
  if (path.empty()) return out;

  // SentenceModel reranking.
  static const bool rerankAllKeys = std::getenv("PK_RERANK_ALL_KEYS") != nullptr;
  bool cascadeGated = lattice.readingShown && !lattice.isRomanized && !rerankAllKeys;
  bool multiUnit = path.size() > 1 || (path.size() == 1 && choices[path[0]].unitCount > 1) || n > 1;
  // Deferred, a walk leaves the sentence model, its cache included, to the refining decoder: even a lone
  // syllable's words, ranked by it below.
  if (deferRerank_ && !lattice.refining && sentences_ && !cascadeGated) {
    refinePending_ = true;
    cascadeGated = true;
  }
  std::vector<uint32_t> prefixTokens;
  if (sentences_ && !cascadeGated && !sentenceBefore_.empty()) {
    for (size_t i = sentenceBefore_.size(); i > 0; i--) {
      if (sentenceBefore_[i - 1] == 0) {
        prefixTokens.push_back(SentenceModel::kStartToken);
        prefixTokens.push_back(SentenceModel::kEndToken);
        continue;
      }
      auto token = sentences_->tokenId(sentenceBefore_[i - 1]);
      if (!token) break;
      prefixTokens.push_back(*token);
    }
    std::reverse(prefixTokens.begin(), prefixTokens.end());
  }
  sentenceDoubtful.assign(lattice.markDoubtful ? n : 0, false);

  if (sentences_ && !cascadeGated && (multiUnit || !prefixTokens.empty())) {
    std::vector<int> slot(choices.size());
    for (size_t e = 0; e <= n; e++) {
      for (size_t j = 0; j < endingAt[e].size(); j++) slot[endingAt[e][j]] = static_cast<int>(j);
    }
    std::vector<std::vector<int>> startingAt(n + 1);
    for (size_t c = 0; c < choices.size(); c++) startingAt[choices[c].start].push_back(static_cast<int>(c));

    std::vector<std::vector<double>> rest(choices.size());
    std::vector<std::vector<int>> following(choices.size());
    const double endNoPairScore = bigram_ ? (kEndScore + logBackoff) : kEndScore;
    const double endUnigramTerm = bigram_ ? oneMinusContext * std::pow(10.0, kEndScore) : 0.0;
    struct NextPrecomp {
      int next = -1;
      bool certain = false;
      PairLookup pair;
      double fixedAdd = 0.0;
    };
    std::vector<NextPrecomp> nextCache;
    for (int c = static_cast<int>(choices.size()) - 1; c >= 0; c--) {
      checkCancel();
      const Choice& choice = choices[c];
      rest[c].assign(choice.states.size(), -INFINITY);
      following[c].assign(choice.states.size(), -1);
      size_t end = choice.start + choice.length;
      if (end == n) {
        PairLookup endPair = lookupPair(choice.id, boundary, endUnigramTerm, endNoPairScore);
        bool fixedChar = !scoresChars() || choice.chars.size() >= 2;
        double fixedCharScore = fixedChar ? charScore(nullptr, choice.chars, kEndChars) : 0.0;
        for (size_t k = 0; k < choice.states.size(); k++) {
          if (!std::isfinite(choice.states[k].best)) continue;
          int p = choice.states[k].previous;
          uint32_t first = p >= 0 ? choices[p].id : opening;
          double cScore = fixedChar ? fixedCharScore : charScore(p >= 0 ? &choices[p].chars : &openingChars, choice.chars, kEndChars);
          rest[c][k] = scoreWithPair(first, choice.id, boundary, endPair, endUnigramTerm) + cScore;
        }
        continue;
      }
      const bool fixedChar = !scoresChars() || choice.chars.size() >= 2;
      nextCache.clear();
      nextCache.reserve(startingAt[end].size());
      for (int next : startingAt[end]) {
        const Choice& nc = choices[next];
        if (learned(c, nc)) {
          nextCache.push_back({next, true, {}, 0.0});
        } else {
          double fixedAdd = transition(c, nc) + nc.readingBonus + softUserBoost(c, nc) + persistentBoost(c, nc) +
                            recurBonus(&choice.chars, nc.chars) +
                            (fixedChar ? charScore(nullptr, choice.chars, nc.chars) : 0.0);
          nextCache.push_back({next, false, lookupPair(choice.id, nc.id, nc.unigramTerm, nc.noPairScore), fixedAdd});
        }
      }
      for (size_t k = 0; k < choice.states.size(); k++) {
        if (!std::isfinite(choice.states[k].best)) continue;
        int p = choice.states[k].previous;
        uint32_t first = p >= 0 ? choices[p].id : opening;
        const InlineChars* beforeLast = fixedChar ? nullptr : (p >= 0 ? &choices[p].chars : &openingChars);
        for (const NextPrecomp& item : nextCache) {
          int next = item.next;
          double step = 0.0;
          if (!item.certain) {
            const Choice& nc = choices[next];
            step = scoreWithPair(first, choice.id, nc.id, item.pair, nc.unigramTerm) + item.fixedAdd +
                   (fixedChar ? 0.0 : charScore(beforeLast, choice.chars, nc.chars));
          }
          if (step + rest[next][slot[c]] > rest[c][k]) {
            rest[c][k] = step + rest[next][slot[c]];
            following[c][k] = next;
          }
        }
      }
    }

    const size_t walkedChoices = choices.size();
    std::vector<std::pair<double, std::vector<int>>> paths;
    std::vector<double> throughTotal(choices.size(), -INFINITY);
    for (size_t c = 0; c < choices.size(); c++) {
      if (choices[c].states.empty()) continue;
      size_t k = 0;
      for (size_t j = 1; j < choices[c].states.size(); j++) {
        if (choices[c].states[j].best + rest[c][j] > choices[c].states[k].best + rest[c][k]) k = j;
      }
      double total = choices[c].states[k].best + rest[c][k];
      if (!std::isfinite(total)) continue;
      throughTotal[c] = total;
      std::vector<int> through;
      for (int at = static_cast<int>(c), state = static_cast<int>(k); at >= 0;) {
        through.insert(through.begin(), at);
        const State& s = choices[at].states[state];
        at = s.previous;
        state = s.back;
      }
      for (int at = static_cast<int>(c), state = static_cast<int>(k); following[at][state] >= 0;) {
        int next = following[at][state];
        state = slot[at];
        at = next;
        through.push_back(at);
      }
      paths.emplace_back(total, std::move(through));
    }
    std::sort(paths.begin(), paths.end(), [](const auto& a, const auto& b) { return a.first > b.first; });

    const double backoff = std::log10(1 - contextWeight_);
    // A sentence model can prefer a common homophone detached from a longer
    // dictionary word (候選字 -> 候選 + 資). Require stronger evidence only
    // when the walk's prefix and input span are unchanged.
    std::vector<int> longWordAt(n, -1);
    for (int c : path) {
      const Choice& word = choices[c];
      if (word.unitCount >= 3 && !word.node->punctuation && !word.node->overridden)
        longWordAt[word.start] = c;
    }
    auto adjustedWalk = [&](double walkScore, const std::vector<int>& candidate) {
      double adjusted = walkScore;
      for (size_t i = 1; i < candidate.size(); i++) {
        const Choice& previous = choices[candidate[i - 1]];
        const Choice& current = choices[candidate[i]];
        if (current.unitCount != 1 || current.node->overridden ||
            previous.node->punctuation || current.node->punctuation || learned(candidate[i - 1], current)) {
          continue;
        }
        if (previous.unitCount != 1) {
          int original = longWordAt[previous.start];
          if (original >= 0 && !previous.node->overridden) {
            const Choice& word = choices[original];
            if (word.length == previous.length + current.length && word.unitCount == previous.unitCount + 1 &&
                spelling(word).starts_with(spelling(previous)) && std::string_view(spelling(word)).substr(spelling(previous).size()) != spelling(current))
              adjusted -= kDetachedSuffixPenalty;
          }
          continue;
        }
        uint64_t spanKey = PairKey(static_cast<uint32_t>(previous.start),
                                   static_cast<uint32_t>(current.start + current.length));
        if (!coveredPairs.count(spanKey)) continue;
        if (bigram_) {
          uint32_t first = i >= 2 ? choices[candidate[i - 2]].id : opening;
          double lift = wordScore(first, previous.id, current.id, current.unigramScore) - (current.unigramScore + backoff);
          if (lift > 0) adjusted -= kCoveredSingleBigramDiscount * lift;
        }
        adjusted -= kCoveredSingleSplitPenalty;
      }
      return adjusted;
    };

    auto walkScoreOf = [&](const std::vector<int>& candidate) {
      double total = 0;
      for (size_t i = 0; i <= candidate.size(); i++) {
        const int previous = i > 0 ? candidate[i - 1] : -1;
        const InlineChars& last = previous >= 0 ? choices[previous].chars : openingChars;
        const InlineChars* beforeLast = i >= 2 ? &choices[candidate[i - 2]].chars : i == 1 ? &openingChars : nullptr;
        const uint32_t second = previous >= 0 ? choices[previous].id : opening;
        const uint32_t first = i >= 2 ? choices[candidate[i - 2]].id : i == 1 ? opening : kNoWord;
        if (i == candidate.size()) {
          total += score(first, second, boundary, kEndScore) + charScore(beforeLast, last, kEndChars);
          break;
        }
        const Choice& choice = choices[candidate[i]];
        if (learned(previous, choice)) continue;
        total += transition(previous, choice) + score(first, second, choice.id, choice.unigramScore) + choice.readingBonus + softUserBoost(previous, choice) +
                 persistentBoost(previous, choice) + recurBonus(previous >= 0 ? &choices[previous].chars : nullptr, choice.chars) +
                 charScore(beforeLast, last, choice.chars);
      }
      return adjustedWalk(total, candidate);
    };

    auto textOf = [&](const std::vector<int>& candidate) {
      // Keep character IDs across segmentation boundaries. Distinct unknown
      // characters must not collapse to the same model token during dedup.
      std::u32string text;
      for (int at : candidate) {
        const Choice& ch = choices[at];
        if (trackChars && !ch.node->punctuation) {
          text.append(ch.chars.begin(), ch.chars.end());
        } else {
          const auto& value = spelling(ch);
          for (size_t i = 0; i < value.size();) text.push_back(NextCodePoint(value, i));
        }
      }
      return text;
    };

    struct ProtectedSpan {
      size_t start, length;
      std::string value;
    };
    std::vector<ProtectedSpan> protectedSpans;
    std::unordered_set<uint32_t> unread;
    for (size_t i = 0; i < path.size(); i++) {
      const Choice& ch = choices[path[i]];
      int prev = i > 0 ? path[i - 1] : -1;
      bool readable = true;
      for (uint32_t point : CharModel::CodePoints(spelling(ch))) {
        if (sentences_->tokenId(point)) continue;
        readable = false;
        unread.insert(point);
      }
      if (ch.node->overridden || learned(prev, ch) || persistentBoost(prev, ch) >= 0.6 ||
          (userSuggested(prev, ch) && persistentBoost(prev, ch) > 0.0) || !readable) {
        protectedSpans.push_back({ch.start, ch.length, spelling(ch)});
      }
    }

    auto encode = [&](std::u32string_view text) -> std::optional<std::vector<uint32_t>> {
      std::vector<uint32_t> tokens;
      tokens.reserve(text.size());
      for (uint32_t point : text) {
        auto token = sentences_->tokenId(point);
        if (!token && !unread.count(point)) return std::nullopt;
        tokens.push_back(token ? *token : SentenceModel::kUnknownToken);
      }
      return tokens;
    };

    auto honorsProtected = [&](const std::vector<int>& candidate) {
      for (const ProtectedSpan& guard : protectedSpans) {
        bool kept = false;
        for (int idx : candidate) {
          const Choice& ch = choices[idx];
          if (ch.start == guard.start && ch.length == guard.length && spelling(ch) == guard.value) {
            kept = true;
            break;
          }
        }
        if (!kept) return false;
      }
      return true;
    };

    struct CandidatePath {
      double adjusted;
      std::vector<int> indices;
      std::u32string text;
    };
    std::vector<CandidatePath> uniquePaths;
    std::unordered_map<std::u32string, size_t> seenText;
    for (auto& [walkTotal, candidate] : paths) {
      if (!protectedSpans.empty() && !honorsProtected(candidate)) continue;
      auto text = textOf(candidate);
      double adjusted = adjustedWalk(walkTotal, candidate);
      auto [it, inserted] = seenText.emplace(text, uniquePaths.size());
      if (inserted) {
        uniquePaths.push_back({adjusted, std::move(candidate), std::move(text)});
      } else if (adjusted > uniquePaths[it->second].adjusted) {
        uniquePaths[it->second].adjusted = adjusted;
        uniquePaths[it->second].indices = std::move(candidate);
      }
    }

    const size_t kept = std::min(uniquePaths.size(), kSentencePaths);
    const auto walkText = textOf(path);
    bool skipSentenceModel = false;
    size_t bestAdj = 0, secondAdj = 0;
    if (kept >= 2) {
      secondAdj = 1;
      if (uniquePaths[1].adjusted > uniquePaths[0].adjusted) std::swap(bestAdj, secondAdj);
      for (size_t i = 2; i < kept; i++) {
        if (uniquePaths[i].adjusted > uniquePaths[bestAdj].adjusted) {
          secondAdj = bestAdj;
          bestAdj = i;
        } else if (uniquePaths[i].adjusted > uniquePaths[secondAdj].adjusted) {
          secondAdj = i;
        }
      }
      if (bigram_ && uniquePaths[bestAdj].text == walkText &&
          uniquePaths[bestAdj].adjusted - uniquePaths[secondAdj].adjusted >= kSentenceSkipGap) {
        skipSentenceModel = true;
      }
    }

    if (kept > 0) {
      const double pruneFloor = uniquePaths[bestAdj].adjusted - kSentencePathPruneGap;
      std::vector<std::vector<uint32_t>> encoded;
      std::vector<size_t> scored;
      size_t longest = 0;
      for (size_t i = 0; i < kept; i++) {
        const bool keep = uniquePaths[i].text == walkText ||
                          (!skipSentenceModel && (i == bestAdj || i == secondAdj || uniquePaths[i].adjusted >= pruneFloor));
        if (!keep) continue;
        std::optional<std::vector<uint32_t>> tokens = encode(uniquePaths[i].text);
        if (!tokens) continue;
        longest = std::max(longest, tokens->size());
        encoded.push_back(std::move(*tokens));
        scored.push_back(i);
      }
      size_t walkScoredPos = scored.size();
      for (size_t j = 0; j < scored.size(); j++) {
        if (uniquePaths[scored[j]].text == walkText) {
          walkScoredPos = j;
          break;
        }
      }
      if (walkScoredPos < scored.size() && (scored.size() > 1 || skipSentenceModel)) {
        size_t prefixFrom = prefixTokens.size();
        if (!prefixTokens.empty()) {
          size_t room = static_cast<size_t>(std::max(0, sentences_->context() - 1 - static_cast<int>(longest)));
          size_t start = prefixTokens.size() > room ? prefixTokens.size() - room : 0;
          start = std::min(prefixTokens.size(), (start + kSentenceBeforeStep - 1) / kSentenceBeforeStep * kSentenceBeforeStep);
          prefixFrom = start;
          if (start < prefixTokens.size()) {
            for (std::vector<uint32_t>& tokens : encoded) {
              tokens.insert(tokens.begin(), prefixTokens.begin() + static_cast<ptrdiff_t>(start), prefixTokens.end());
            }
          }
        }
        const size_t prefixLength = prefixTokens.size() - prefixFrom;
        checkCancel();
        std::vector<double> lm = sentences_->log10Probabilities(encoded, sentenceCache_);
        const double weight = profile_ == DecodeProfile::kChat ? kChatSentenceWeight : kSentenceWeight;
        const std::vector<int> walked = uniquePaths[scored[walkScoredPos]].indices;
        for (int c : walked) choices[c].rareReading = false;
        auto rareSwaps = [&](const std::vector<int>& indices) {
          double total = 0;
          for (int c : indices) {
            if (choices[c].rareReading) total += kRareReadingSwap;
          }
          return total;
        };
        for (CandidatePath& candidate : uniquePaths) candidate.adjusted -= rareSwaps(candidate.indices);
        std::vector<double> fused(scored.size());
        for (size_t j = 0; j < scored.size(); j++) fused[j] = uniquePaths[scored[j]].adjusted + weight * lm[j];
        size_t best = 0;
        for (size_t j = 1; j < scored.size(); j++) {
          if (fused[j] > fused[best]) best = j;
        }

        const size_t singles = scored.size();
        size_t base = best;
        bool pairing = best == walkScoredPos;
        if (pairing) {
          for (size_t j = 0; j < singles; j++) {
            if (j != walkScoredPos && fused[walkScoredPos] - fused[j] < kSentencePairGap &&
                (base == walkScoredPos || fused[j] > fused[base])) {
              base = j;
            }
          }
        }
        // Preserve proposal limits and tie order. Only discard a speculative
        // path if even probability one for the suffix cannot meet the margin.
        auto prune = [&](std::vector<CandidatePath>& pathsToScore, std::vector<std::vector<uint32_t>>& tokens,
                         double margin) {
          size_t keptCount = 0;
          for (size_t i = 0; i < tokens.size(); ++i) {
            const double bound = sentences_->cachedLog10Bound(tokens[i], sentenceCache_);
            if (pathsToScore[i].adjusted + weight * bound - fused[best] < margin) continue;
            if (keptCount != i) {
              pathsToScore[keptCount] = std::move(pathsToScore[i]);
              tokens[keptCount] = std::move(tokens[i]);
            }
            ++keptCount;
          }
          pathsToScore.resize(keptCount);
          tokens.resize(keptCount);
        };
        for (int join = 0; join < kSentenceJoins && base != walkScoredPos; join++) {
          checkCancel();
          const std::vector<int>& current = uniquePaths[scored[base]].indices;
          std::vector<CandidatePath> joins;
          std::vector<std::vector<uint32_t>> joinTokens;
          struct Place {
            size_t walkedFrom, walkedTo, currentFrom, currentTo;
          };
          std::vector<Place> places;
          for (size_t w = 0, c = 0; !pairing && w < walked.size() && c < current.size();) {
            if (walked[w] == current[c]) {
              w++;
              c++;
              continue;
            }
            Place place{w, 0, c, 0};
            size_t walkedEnd = choices[walked[w]].start + choices[walked[w]].length;
            size_t currentEnd = choices[current[c]].start + choices[current[c]].length;
            for (w++, c++; walkedEnd != currentEnd;) {
              if (walkedEnd < currentEnd) {
                walkedEnd += choices[walked[w++]].length;
              } else {
                currentEnd += choices[current[c++]].length;
              }
            }
            place.walkedTo = w;
            place.currentTo = c;
            places.push_back(place);
          }
          for (const Place& place : places) {
            if (places.size() < 2) break;
            std::vector<int> reverted(current.begin(), current.begin() + static_cast<ptrdiff_t>(place.currentFrom));
            reverted.insert(reverted.end(), walked.begin() + static_cast<ptrdiff_t>(place.walkedFrom),
                            walked.begin() + static_cast<ptrdiff_t>(place.walkedTo));
            reverted.insert(reverted.end(), current.begin() + static_cast<ptrdiff_t>(place.currentTo), current.end());
            auto text = textOf(reverted);
            if (seenText.count(text)) continue;
            std::optional<std::vector<uint32_t>> tokens = encode(text);
            if (!tokens || tokens->size() > longest) continue;
            tokens->insert(tokens->begin(), prefixTokens.begin() + static_cast<ptrdiff_t>(prefixFrom), prefixTokens.end());
            double adjusted = walkScoreOf(reverted) - rareSwaps(reverted);
            joins.push_back({adjusted, std::move(reverted), std::move(text)});
            joinTokens.push_back(std::move(*tokens));
          }
          for (size_t j = 0; j < singles; j++) {
            if (j == walkScoredPos || j == base) continue;
            if (fused[walkScoredPos] - fused[j] >= kSentencePairGap && (pairing || lm[j] <= lm[walkScoredPos])) continue;
            const std::vector<int>& other = uniquePaths[scored[j]].indices;
            size_t head = 0, tail = 0;
            while (head < walked.size() && head < other.size() && walked[head] == other[head]) head++;
            while (tail < walked.size() - head && tail < other.size() - head &&
                   walked[walked.size() - 1 - tail] == other[other.size() - 1 - tail]) {
              tail++;
            }
            auto replacedFirst = walked.begin() + static_cast<ptrdiff_t>(head);
            auto replacedLast = walked.end() - static_cast<ptrdiff_t>(tail);
            if (replacedFirst == replacedLast) continue;
            auto at = std::search(current.begin(), current.end(), replacedFirst, replacedLast);
            if (at == current.end()) continue;
            std::vector<int> joined(current.begin(), at);
            joined.insert(joined.end(), other.begin() + static_cast<ptrdiff_t>(head),
                          other.end() - static_cast<ptrdiff_t>(tail));
            joined.insert(joined.end(), at + (replacedLast - replacedFirst), current.end());
            auto text = textOf(joined);
            if (seenText.count(text)) continue;
            std::optional<std::vector<uint32_t>> tokens = encode(text);
            if (!tokens || tokens->size() > longest) continue;
            tokens->insert(tokens->begin(), prefixTokens.begin() + static_cast<ptrdiff_t>(prefixFrom), prefixTokens.end());
            double adjusted = walkScoreOf(joined) - rareSwaps(joined);
            joins.push_back({adjusted, std::move(joined), std::move(text)});
            joinTokens.push_back(std::move(*tokens));
          }
          prune(joins, joinTokens, kSentenceSwapMargin);
          if (joins.empty()) break;
          std::vector<double> joinLm = sentences_->log10Probabilities(joinTokens, sentenceCache_, /*ephemeral=*/true);
          size_t bestJoin = 0;
          for (size_t j = 1; j < joins.size(); j++) {
            if (joins[j].adjusted + weight * joinLm[j] > joins[bestJoin].adjusted + weight * joinLm[bestJoin]) bestJoin = j;
          }
          double joinedFused = joins[bestJoin].adjusted + weight * joinLm[bestJoin];
          if (joinedFused - fused[best] < kSentenceSwapMargin) break;
          seenText.emplace(joins[bestJoin].text, uniquePaths.size());
          scored.push_back(uniquePaths.size());
          uniquePaths.push_back(std::move(joins[bestJoin]));
          lm.push_back(joinLm[bestJoin]);
          fused.push_back(joinedFused);
          best = base = scored.size() - 1;
          pairing = false;
        }

        for (int round = 0; round < kSentenceProposalRounds; round++) {
          checkCancel();
          const std::vector<int> current = uniquePaths[scored[best]].indices;
          std::optional<std::vector<uint32_t>> currentTokens = encode(uniquePaths[scored[best]].text);
          if (!currentTokens) break;
          currentTokens->insert(currentTokens->begin(), prefixTokens.begin() + static_cast<ptrdiff_t>(prefixFrom),
                                prefixTokens.end());
          struct Proposal {
            double gain;
            size_t place;
            int choice;
            std::string value;
            double score;
          };
          std::vector<Proposal> proposals;
          size_t at = prefixLength;
          for (size_t i = 0; i < current.size(); i++) {
            const Choice& mine = choices[current[i]];
            const std::vector<uint32_t> minePoints = CharModel::CodePoints(spelling(mine));
            auto propose = [&](int other, const std::string& value, double pScore) {
              const std::vector<uint32_t> theirPoints = CharModel::CodePoints(value);
              if (theirPoints.size() != minePoints.size()) return;
              size_t differs = 0;
              while (differs < minePoints.size() && minePoints[differs] == theirPoints[differs]) differs++;
              if (differs == minePoints.size() || at + differs >= currentTokens->size()) return;
              auto token = sentences_->tokenId(theirPoints[differs]);
              if (!token) return;
              double gain = sentences_->log10Next(*currentTokens, at + differs, *token, sentenceCache_) -
                            sentences_->log10Next(*currentTokens, at + differs, (*currentTokens)[at + differs], sentenceCache_);
              bool function = false;
              for (std::u32string_view group : {U"的得地", U"在再"}) {
                function = function || (group.find(static_cast<char32_t>(minePoints[differs])) != std::u32string_view::npos &&
                                        group.find(static_cast<char32_t>(theirPoints[differs])) != std::u32string_view::npos &&
                                        std::equal(minePoints.begin() + static_cast<ptrdiff_t>(differs) + 1, minePoints.end(),
                                                   theirPoints.begin() + static_cast<ptrdiff_t>(differs) + 1));
              }
              if (function && !std::isnan(gain)) {
                proposals.push_back({INFINITY, i, other, value, pScore});
              } else if (!skipSentenceModel && gain >= kSentenceProposalGain) {
                proposals.push_back({gain, i, other, value, pScore});
              }
            };
            std::unordered_set<std::string> walkedWords{spelling(mine)};
            for (int other : startingAt[mine.start]) {
              if (static_cast<size_t>(other) >= walkedChoices || choices[other].length != mine.length ||
                  !walkedWords.insert(spelling(choices[other])).second) {
                continue;
              }
              propose(other, spelling(choices[other]), choices[other].unigramScore);
            }
            if (!mine.node->overridden) {
              const auto& unigrams = mine.node->unigrams();
              for (size_t k = kWordsPerNode; k < unigrams.size() && k < kProposalWordsPerNode; k++) {
                if (walkedWords.insert(unigrams[k].value()).second) propose(-1, unigrams[k].value(), unigrams[k].score());
              }
            }
            const std::u32string_view particles = U"的得地";
            const LatticeNode* lastUnit = singleEndingAt[mine.start + mine.length];
            if (minePoints.size() == mine.unitCount && mine.unitCount >= 2 && !mine.node->overridden && lastUnit &&
                !lastUnit->punctuation &&
                particles.find(static_cast<char32_t>(minePoints.back())) != std::u32string_view::npos) {
              for (const auto& unigram : lastUnit->unigrams()) {
                const std::vector<uint32_t> points = CharModel::CodePoints(unigram.value());
                if (points.size() != 1 || points[0] == minePoints.back() ||
                    particles.find(static_cast<char32_t>(points[0])) == std::u32string_view::npos) {
                  continue;
                }
                std::string value = spelling(mine).substr(0, spelling(mine).size() - 3) + unigram.value();
                if (walkedWords.insert(value).second) propose(-1, value, mine.unigramScore);
              }
            }
            at += minePoints.size();
          }
          std::sort(proposals.begin(), proposals.end(), [](const Proposal& a, const Proposal& b) { return a.gain > b.gain; });
          std::vector<CandidatePath> tries;
          std::vector<std::vector<uint32_t>> tryTokens;
          size_t functionBest = best;
          for (const Proposal& proposal : proposals) {
            if (tries.size() >= kSentenceProposals) break;
            std::vector<int> tried = current;
            int choice = proposal.choice;
            if (choice < 0) {
              Choice word = choices[current[proposal.place]];
              word.surface = surfaceId(temporary.emplace_back(proposal.value));
              word.id = idOf(proposal.value);
              word.unigramScore = proposal.score;
              word.unigramTerm = bigram_ ? oneMinusContext * std::pow(10.0, proposal.score) : 0.0;
              word.noPairScore = bigram_ ? proposal.score + logBackoff : proposal.score;
              word.readingBonus = word.node->extraPenalty;
              word.rareReading = word.unitCount == 1 && lexicon.readingPrior(word.node->reading, proposal.value).rare;
              word.states.clear();
              if (!word.chars.empty()) word.chars = DecodeCodePoints(proposal.value);
              choice = static_cast<int>(choices.size());
              choices.push_back(std::move(word));
              throughTotal.push_back(-INFINITY);
            }
            tried[proposal.place] = choice;
            if (!protectedSpans.empty() && !honorsProtected(tried)) continue;
            auto text = textOf(tried);
            const int mine = current[proposal.place];
            double worse = choices[choice].unigramScore + choices[choice].readingBonus - choices[mine].unigramScore -
                           choices[mine].readingBonus;
            if (std::isinf(proposal.gain)) worse = -kSentenceFunctionWorse;
            double adjusted = std::all_of(tried.begin(), tried.end(), [&](int c) { return std::isfinite(throughTotal[c]); }) &&
                                      !std::isinf(proposal.gain)
                                  ? walkScoreOf(tried) - rareSwaps(tried)
                                  : uniquePaths[scored[best]].adjusted + worse + rareSwaps(current) - rareSwaps(tried);
            if (auto seen = seenText.find(text); seen != seenText.end()) {
              auto read = std::find(scored.begin(), scored.end(), seen->second);
              if (read != scored.end()) {
                size_t j = static_cast<size_t>(read - scored.begin());
                if (std::isinf(proposal.gain) && adjusted + weight * lm[j] - fused[best] >= kSentenceProposalMargin &&
                    adjusted > uniquePaths[*read].adjusted) {
                  uniquePaths[*read].adjusted = adjusted;
                  fused[j] = adjusted + weight * lm[j];
                  functionBest = j;
                }
                continue;
              }
              adjusted = std::isinf(proposal.gain) ? std::max(adjusted, uniquePaths[seen->second].adjusted)
                                                   : uniquePaths[seen->second].adjusted;
            }
            if (std::any_of(tries.begin(), tries.end(), [&](const CandidatePath& other) { return other.text == text; })) continue;
            std::optional<std::vector<uint32_t>> tokens = encode(text);
            if (!tokens) continue;
            tokens->insert(tokens->begin(), prefixTokens.begin() + static_cast<ptrdiff_t>(prefixFrom), prefixTokens.end());
            tries.push_back({adjusted, std::move(tried), std::move(text)});
            tryTokens.push_back(std::move(*tokens));
          }
          if (functionBest != best) {
            best = functionBest;
            continue;
          }
          // The tries in order of gain while the prefixes they add to the current path fit one batch, the first
          // always. Counted against that path, and before prune() drops by what the cache holds, so that the tries
          // kept depend on neither the platform nor which reads came before.
          std::unordered_set<std::u32string> added;
          size_t fits = 0;
          for (; fits < tryTokens.size(); fits++) {
            const std::vector<uint32_t>& tokens = tryTokens[fits];
            const size_t usable = std::min(tokens.size(), static_cast<size_t>(sentences_->context()) - 1);
            size_t shared = 0;
            while (shared < usable && shared < currentTokens->size() && tokens[shared] == (*currentTokens)[shared]) shared++;
            std::vector<std::u32string> mine;
            for (size_t depth = shared + 1; depth <= usable; depth++) {
              std::u32string prefix(tokens.begin(), tokens.begin() + static_cast<ptrdiff_t>(depth));
              if (!added.count(prefix)) mine.push_back(std::move(prefix));
            }
            if (fits > 0 && added.size() + mine.size() > kSentenceTryPrefixes) break;
            added.insert(mine.begin(), mine.end());
          }
          tries.resize(fits);
          tryTokens.resize(fits);
          prune(tries, tryTokens, kSentenceProposalMargin);
          if (tries.empty()) break;
          std::vector<double> tryLm = sentences_->log10Probabilities(tryTokens, sentenceCache_, /*ephemeral=*/true);
          size_t bestTry = 0;
          for (size_t j = 1; j < tries.size(); j++) {
            if (tries[j].adjusted + weight * tryLm[j] > tries[bestTry].adjusted + weight * tryLm[bestTry]) bestTry = j;
          }
          double triedFused = tries[bestTry].adjusted + weight * tryLm[bestTry];
          if (triedFused - fused[best] < kSentenceProposalMargin) break;
          seenText[tries[bestTry].text] = uniquePaths.size();
          scored.push_back(uniquePaths.size());
          uniquePaths.push_back(std::move(tries[bestTry]));
          lm.push_back(tryLm[bestTry]);
          fused.push_back(triedFused);
          best = scored.size() - 1;
        }

        // Compare only the region that changed. A fluent suffix can mask an
        // unlikely substitution in an otherwise settled sentence.
        auto weakReplacement = [&]() {
          checkCancel();
          const auto& original = uniquePaths[scored[walkScoredPos]];
          const auto& proposed = uniquePaths[scored[best]];
          const auto& other = proposed.indices;
          size_t first = 0, end = walked.size(), otherEnd = other.size();
          while (first < end && first < otherEnd && walked[first] == other[first]) ++first;
          while (end > first && otherEnd > first && walked[end - 1] == other[otherEnd - 1]) {
            --end;
            --otherEnd;
          }
          if (first == end || first == otherEnd) return false;
          const Choice& from = choices[walked[first]];
          const Choice& to = choices[other[first]];
          const double lead = fused[best] - fused[walkScoredPos];
          const double cost = original.adjusted - proposed.adjusted;
          if (end - first == 2 && otherEnd - first == 1) {
            // Do not merge two words when even the sentence model prefers the original.
            return lead < kSentenceProposalMargin && lm[best] < lm[walkScoredPos];
          }
          if (end - first != 1) return false;
          if (otherEnd - first == 2) {
            // Protect a compound when only its first syllable is detached.
            const auto& tail = choices[other[first + 1]];
            return to.unitCount == 1 && from.unitCount == tail.unitCount + 1 && spelling(from).ends_with(spelling(tail)) &&
                   cost > kCompoundEvidence && lead < kSentenceDoubtfulGap;
          }
          if (otherEnd - first != 1 || from.unitCount != to.unitCount) return false;
          if (from.unitCount > 1) {
            return std::abs(cost) < kSentenceProposalMargin && lead < 1.0;
          }
          // At the start of a sentence there is no antecedent to resolve a
          // third-person pronoun. Keep the walk's choice for an isolated swap.
          auto pronoun = [](const std::string& s) {
            return s == "他" || s == "她" || s == "它" || s == "牠" || s == "祂";
          };
          if (!first && !prefixLength && pronoun(spelling(from)) && pronoun(spelling(to)))
            return lead < kPronounMargin;
          if (lead >= kSentenceDoubtfulGap || cost < kWalkEvidence || end == walked.size() ||
              from.chars.size() != 1 || to.chars.size() != 1) return false;
          // Leave grammatical particles available for contextual corrections.
          if (spelling(from) == "的" || spelling(from) == "得" || spelling(from) == "地" || spelling(from) == "了") return false;
          // A substitution can change only its own trigram and the next two.
          auto localScore = [&](const std::vector<int>& indices) {
            double total = 0;
            for (size_t i = first; i < std::min(end + 2, indices.size()); ++i) {
              const auto& prev = i ? choices[indices[i - 1]].chars : openingChars;
              const auto* before = i >= 2 ? &choices[indices[i - 2]].chars : i ? &openingChars : nullptr;
              total += charScore(before, prev, choices[indices[i]].chars);
            }
            return total;
          };
          if (localScore(walked) - localScore(other) <= charWeight_ * kLocalEvidence) return false;
          const auto& tokens = encoded[walkScoredPos];
          size_t at = prefixLength;
          for (size_t i = 0; i < first; i++) at += choices[walked[i]].chars.size();
          auto alt = sentences_->tokenId(to.chars[0]);
          if (!alt || at >= tokens.size() || at >= static_cast<size_t>(sentences_->context() - 1)) return false;
          const double gain = sentences_->log10Next(tokens, at, *alt, sentenceCache_) -
                              sentences_->log10Next(tokens, at, tokens[at], sentenceCache_);
          // 在/再 proposals bypass the normal gain check. When local models
          // disagree with that proposal, require positive evidence at the edit.
          bool forcedPair = (spelling(from) == "在" && spelling(to) == "再") || (spelling(from) == "再" && spelling(to) == "在");
          return gain < (forcedPair ? kLocalEvidence : -kLocalEvidence);
        };
        size_t chosenPos = best;
        if (bigram_ && best != walkScoredPos &&
            (fused[best] - fused[walkScoredPos] < kSentenceSwapMargin ||
             (chars_ && !lexicon.isJapanese() && weakReplacement()))) {
          chosenPos = walkScoredPos;
        }
        path = uniquePaths[scored[chosenPos]].indices;

        std::vector<size_t> alts;
        for (size_t j = 0; j < scored.size(); j++) {
          if (j != chosenPos && fused[chosenPos] - fused[j] < kSentenceDoubtfulGap) alts.push_back(j);
        }
        std::sort(alts.begin(), alts.end(), [&](size_t a, size_t b) { return fused[a] > fused[b]; });
        if (!alts.empty()) {
          auto perUnitMarks = [&](const std::vector<int>& candidate) {
            std::vector<uint32_t> syms(n, 0);
            for (int idx : candidate) {
              const Choice& ch = choices[idx];
              InlineChars decoded;
              const InlineChars* cps = &ch.chars;
              if (!trackChars) {
                decoded = DecodeCodePoints(spelling(ch));
                cps = &decoded;
              }
              if (cps->size() == ch.length) {
                for (size_t k = 0; k < ch.length; k++) syms[ch.start + k] = (*cps)[k];
              } else {
                uint32_t tag = HashSpanWord(spelling(ch), ch.start, ch.length);
                for (size_t k = 0; k < ch.length; k++) syms[ch.start + k] = tag;
              }
            }
            return syms;
          };
          std::vector<uint32_t> bestSyms = perUnitMarks(path);
          for (size_t altIdx : alts) {
            const std::vector<int>& altPath = uniquePaths[scored[altIdx]].indices;
            std::vector<uint32_t> altSyms = perUnitMarks(altPath);
            std::vector<bool> altDiff(n, false);
            for (size_t pos = 0; pos < n; pos++) {
              if (bestSyms[pos] != altSyms[pos]) {
                if (!sentenceDoubtful.empty()) sentenceDoubtful[pos] = true;
                altDiff[pos] = true;
              }
            }
            for (int idx : altPath) {
              const Choice& alt = choices[idx];
              bool overlapsDiff = false;
              for (size_t pos = alt.start; pos < alt.start + alt.length; pos++) {
                if (altDiff[pos]) {
                  overlapsDiff = true;
                  break;
                }
              }
              if (overlapsDiff && !alt.node->punctuation) {
                bool dup = std::any_of(out.sentenceAlternatives.begin(), out.sentenceAlternatives.end(),
                                       [&](const SentenceAlternative& s) {
                                         return s.start == alt.start && s.length == alt.length && s.text == spelling(alt);
                                       });
                if (!dup) out.sentenceAlternatives.push_back({alt.start, alt.length, spelling(alt), alt.node->reading});
              }
            }
          }
        }
      }
    }
  }

  // Publish segments & contextual candidate rankings.
  auto idAt = [&](long i) {
    return i == -1 ? opening : i < 0 ? kNoWord : i >= static_cast<long>(path.size()) ? boundary : choices[path[i]].id;
  };
  // With the sentence model at hand, the candidates are also ranked by how it reads each one's first character after
  // the sentence so far: the pairs and triples around a syllable know too few of its homophones (就寄, 寄吧).
  const bool ranksBySentence = sentences_ && !cascadeGated;
  if (ranksBySentence) checkCancel();
  std::vector<uint32_t> pathTokens;
  std::vector<size_t> tokenAt;  // of each segment's first character
  if (ranksBySentence) {
    std::vector<uint32_t> points;
    for (int p : path) {
      tokenAt.push_back(points.size());
      for (uint32_t point : CharModel::CodePoints(spelling(choices[p]))) points.push_back(point);
    }
    size_t room = static_cast<size_t>(std::max(0, sentences_->context() - 1 - static_cast<int>(points.size())));
    size_t from = prefixTokens.size() > room ? prefixTokens.size() - room : 0;
    from = std::min(prefixTokens.size(), (from + kSentenceBeforeStep - 1) / kSentenceBeforeStep * kSentenceBeforeStep);
    pathTokens.assign(prefixTokens.begin() + static_cast<ptrdiff_t>(from), prefixTokens.end());
    for (size_t& at : tokenAt) at += pathTokens.size();
    for (uint32_t point : points) {
      auto token = sentences_->tokenId(point);
      pathTokens.push_back(token ? *token : SentenceModel::kUnknownToken);
    }
  }
  const double sentenceWeight = profile_ == DecodeProfile::kChat ? kChatSentenceWeight : kSentenceWeight;
  if (ranksBySentence) {
    followingPathTokens_ = pathTokens;
    followingSentenceWeight_ = sentenceWeight;
    pendingFollowing_.resize(path.size());
  }
  for (size_t i = 0; i < path.size(); i++) {
    const Choice& choice = choices[path[i]];
    long at = static_cast<long>(i);
    uint32_t first = i > 0 ? idAt(at - 2) : kNoWord, previous = idAt(at - 1);
    bool hasNext = i + 1 < path.size();
    const Choice* next = hasNext ? &choices[path[i + 1]] : nullptr;
    const InlineChars& lastChars = i >= 1 ? choices[path[i - 1]].chars : openingChars;
    const InlineChars* beforeLastChars = i >= 2 ? &choices[path[i - 2]].chars : i == 1 ? &openingChars : nullptr;
    const InlineChars& afterNextChars = i + 2 < path.size() ? choices[path[i + 2]].chars : kEndChars;
    auto local = [&](uint32_t word, double unigramScore, double readingBonus, const InlineChars& chars) {
      double total = score(first, previous, word, unigramScore) + readingBonus + charScore(beforeLastChars, lastChars, chars);
      total += score(previous, word, idAt(at + 1), next ? next->unigramScore : kEndScore) +
               charScore(&lastChars, chars, next ? next->chars : kEndChars);
      if (next) {
        total += score(word, next->id, idAt(at + 2), i + 2 < path.size() ? choices[path[i + 2]].unigramScore : kEndScore) +
                 charScore(&chars, next->chars, afterNextChars);
      }
      return total;
    };
    double chosen = local(choice.id, choice.unigramScore, choice.readingBonus, choice.chars);
    std::vector<std::pair<double, std::string>> words{{chosen, spelling(choice)}};
    const auto& unigrams = choice.node->unigrams();
    auto rank = [&](size_t k) {
      const std::string& value = unigrams[k].value();
      if (value == spelling(choice)) return;
      InlineChars chars = scoresChars() ? DecodeCodePoints(value) : InlineChars{};
      double altReadingBonus = choice.node->extraPenalty;
      if ((choice.unitCount == 1 || lexicon.isJapanese()) && !choice.node->punctuation &&
          !lexicon.isUserPhrase(choice.node->reading, value)) {
        altReadingBonus += kReadingWeight * std::max(lexicon.readingPenalty(choice.node->reading, value), -kReadingCap);
      }
      double userLift = 0.0;
      if (userChoices_ && !choice.node->overridden && !choice.node->punctuation) {
        std::string ctxHan = i > 0 ? spelling(choices[path[i - 1]]) : hanBefore_;
        if (i > 0 && CharModel::CodePoints(ctxHan).size() < 2) {
          ctxHan = (i > 1 ? spelling(choices[path[i - 2]]) : hanBefore_) + ctxHan;
        }
        size_t endPos = choice.start + choice.length;
        std::string nextSyl = endPos < lattice.unitReadings.size() ? lattice.unitReadings[endPos] : "";
        userLift = userChoices_->boost(ctxHan, nextSyl, choice.node->reading, value, today);
      }
      words.emplace_back(local(wordId(*choice.node, k), unigrams[k].score(), altReadingBonus, chars) + userLift, value);
    };
    for (size_t k = 0; k < std::min(kWordsPerNode, unigrams.size()); k++) rank(k);
    bool doubtful = false;
    if (!sentenceDoubtful.empty() && !choice.node->overridden && !learned(i > 0 ? path[i - 1] : -1, choice)) {
      auto firstPos = sentenceDoubtful.begin() + static_cast<ptrdiff_t>(choice.start);
      doubtful = std::find(firstPos, firstPos + static_cast<ptrdiff_t>(choice.length), true) !=
                     firstPos + static_cast<ptrdiff_t>(choice.length) ||
                 std::any_of(words.begin(), words.end(), [&](const auto& word) {
                   return word.second != spelling(choice) && chosen - word.first < kDoubtfulScoreGap;
                 });
    }
    if (ranksBySentence && !choice.node->punctuation) {
      for (size_t k = kWordsPerNode; k < std::min(kProposalWordsPerNode, unigrams.size()); k++) rank(k);
      // A character the model does not know counts as the least likely of those it does: [UNK] is every rare
      // character together, and likelier than most.
      std::vector<double> next(words.size(), std::nan(""));
      double least = 0.0;
      for (size_t w = 0; w < words.size(); w++) {
        auto token = sentences_->tokenId(CharModel::CodePoints(words[w].second)[0]);
        if (token) next[w] = sentences_->log10Next(pathTokens, tokenAt[i], *token, sentenceCache_);
        if (!std::isnan(next[w])) least = std::min(least, next[w]);
      }
      for (size_t w = 0; w < words.size(); w++) words[w].first += sentenceWeight * (std::isnan(next[w]) ? least : next[w]);
      // Defer right-context re-ranking of the first two pages until candidates for this segment are requested.
      const size_t after = tokenAt[i] + CharModel::CodePoints(spelling(choice)).size();
      if (after < pathTokens.size() && words.size() > 1) {
        pendingFollowing_[i] = {tokenAt[i], after, choice.node->overridden, true, choice.node->reading, words};
      }
    }
    for (auto& [wScore, value] : words) {
      if (lexicon.isUserPhrase(choice.node->reading, value)) wScore = std::numeric_limits<double>::infinity();
    }
    if (!choice.node->overridden && !std::isinf(words[0].first)) {
      words[0].first = std::numeric_limits<double>::max();
    }
    std::stable_sort(words.begin(), words.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    out.segments.push_back({spelling(choice), choice.node->reading, choice.start, choice.length, doubtful, choice.node->overridden});
    std::vector<std::string>& order = out.segmentWords.emplace_back();
    if (!choice.node->punctuation) {
      for (auto& [wScore, value] : words) order.push_back(std::move(value));
    }
  }

  // Save prefix DP memo.
  if (lattice.unitReadings.size() == n) {
    memoReadings_ = lattice.unitReadings;
    memoProfile_ = profile_;
    memo_.clear();
    memo_.reserve(choices.size());
    for (Choice& choice : choices) {
      if (choice.states.empty()) continue;
      memo_.push_back({choice.start, choice.length, choice.id == kNoWord || choice.id == boundary ? spelling(choice) : std::string{},
                       choice.id, choice.unigramScore,
                       choice.readingBonus, std::move(choice.states)});
    }
  } else {
    memo_.clear();
    memoReadings_.clear();
  }

  out.refinePending = refinePending_;
  return out;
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

  Lexicon& lexicon = *lexicon_;
  for (auto& [wScore, value] : words) {
    if (lexicon.isUserPhrase(pending.reading, value)) wScore = std::numeric_limits<double>::infinity();
  }
  if (!pending.overridden && !std::isinf(words[0].first)) {
    words[0].first = std::numeric_limits<double>::max();
  }
  std::stable_sort(words.begin(), words.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  segmentWords.clear();
  segmentWords.reserve(words.size());
  for (auto& [wScore, value] : words) segmentWords.push_back(std::move(value));
  return true;
}

}  // namespace ProjectKey
