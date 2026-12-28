#include "model/LatticeWalk.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "model/InputMacro.h"
#include "model/Lexicon.h"
#include "model/Reading.h"

namespace ProjectKey {

namespace {

constexpr size_t kWordBeforeLength = 4;
constexpr size_t kMaxSandhiCandidates = 3;
constexpr double kNoCharModel = 1e-4;
constexpr double kSoftSingleUserBoost = 1.0;
constexpr double kAnchoredSingleUserBoost = 2.5;  // toneless single char with exact 2-char Han context in UserChoices

// The reading a syllable that tone sandhi changed before `next` may be written with, or none.
std::string SandhiReading(const std::string& reading, const std::string& next) {
  if (reading == "ㄅㄨˊ" && next.ends_with("ˋ")) return "ㄅㄨˋ";
  if (reading.ends_with("ˊ") && (next.ends_with("ˇ") || next.ends_with("˙"))) {
    return std::string(Reading::StripTone(reading)) + "ˇ";
  }
  return {};
}

void ApplyReadingPrior(Lexicon& lexicon, const LatticeNode& node, const std::string& value, double& readingBonus,
                       bool& rare) {
  if ((node.unitCount == 1 || lexicon.isJapanese()) && !node.overridden &&
      !lexicon.isUserPhrase(node.reading, value)) {
    auto prior = lexicon.readingPrior(node.reading, value);
    readingBonus += LatticeDecoder::kReadingWeight * std::max(prior.penalty, -LatticeDecoder::kReadingCap);
    rare = prior.rare;
  }
}

}  // namespace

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

LatticeDecoder::Walk::Walk(LatticeDecoder& decoder, const Lattice& lattice, const CancelToken* cancel)
    : decoder_(decoder),
      lattice_(lattice),
      cancel_(cancel),
      boundary_(decoder.bigram_ ? decoder.bigram_->id(Bigram::kBoundary).value_or(kNoWord) : kNoWord),
      oneMinusContext_(1.0 - decoder.contextWeight_),
      logBackoff_(std::log10(oneMinusContext_)),
      trackChars_(decoder.scoresChars() || !decoder.recurBigrams_.empty()),
      now_(LatticeDecoder::Now()),
      today_(decoder.userChoices_ ? UserChoices::Today() : 0),
      endingAt_(lattice.length + 1),
      singleEndingAt_(lattice.length + 1, nullptr) {
  surfaces_.reserve(lattice.length * 24);
  choices_.reserve(lattice.length * 24);
  std::vector<WordIds>& wordIds = decoder_.wordIds_;
  wordIds.resize(lattice.nodes.size());
  for (size_t i = 0; i < lattice.nodes.size(); ++i) {
    const auto& owner = lattice.nodes[i].unigramOwner;
    auto& row = wordIds[i];
    if (owner.expired() || owner.owner_before(row.owner) || row.owner.owner_before(owner)) {
      row.owner = owner;
      row.ids.clear();
    }
  }
  readContext();
}

// What comes before the lattice, and the caches that changed learning makes stale.
void LatticeDecoder::Walk::readContext() {
  const std::string& hanBefore = decoder_.hanBefore_;
  size_t wordBeforeStart = hanBefore.size();
  for (size_t count = 0; wordBeforeStart > 0 && count < kWordBeforeLength; count++) {
    size_t at = wordBeforeStart - 1;
    while (at > 0 && (static_cast<unsigned char>(hanBefore[at]) & 0xC0) == 0x80) at--;
    wordBeforeStart = at;
  }
  std::string wordBefore = hanBefore.substr(wordBeforeStart);
  opening_ = wordBefore.empty() ? boundary_ : kNoWord;
  for (size_t at = 0; at < wordBefore.size() && opening_ == kNoWord;) {
    opening_ = idOf(wordBefore.substr(at));
    do at++; while (at < wordBefore.size() && (wordBefore[at] & 0xC0) == 0x80);
  }
  if (decoder_.scoresChars()) openingChars_ = DecodeCodePoints(wordBefore);
  if (decoder_.personal_ && decoder_.personal_->version() != decoder_.personalVersion_) {
    std::fill(decoder_.charCache_.begin(), decoder_.charCache_.end(), CharCacheEntry{});
    decoder_.charCacheCount_ = 0;
    decoder_.memo_.clear();
    decoder_.personalVersion_ = decoder_.personal_->version();
  }
  if (decoder_.userChoices_ && decoder_.userChoices_->version() != decoder_.userChoicesVersion_) {
    decoder_.memo_.clear();
    decoder_.userChoicesVersion_ = decoder_.userChoices_->version();
  }
}

const InlineChars& LatticeDecoder::Walk::EndChars() {
  static const InlineChars end = [] {
    InlineChars c;
    c.push_back(CharModel::kBoundary);
    return c;
  }();
  return end;
}

uint32_t LatticeDecoder::Walk::wordId(const LatticeNode& node, size_t k) {
  if (!decoder_.bigram_) return kNoWord;
  auto& ids = decoder_.wordIds_[&node - lattice_.nodes.data()].ids;
  const auto& words = node.unigrams();
  if (k >= kProposalWordsPerNode) return idOf(words[k].value());
  while (ids.size() <= k) ids.push_back(idOf(words[ids.size()].value()));
  return ids[k];
}

LatticeDecoder::Walk::UnigramTerms LatticeDecoder::Walk::unigramTerms(double unigramScore) const {
  if (!decoder_.bigram_) return {0.0, unigramScore};
  return {oneMinusContext_ * std::pow(10.0, unigramScore), unigramScore + logBackoff_};
}

LatticeDecoder::Walk::PairLookup LatticeDecoder::Walk::lookupPair(uint32_t second, uint32_t word, double unigramTerm,
                                                                  double noPairScore) const {
  if (!decoder_.bigram_ || second == kNoWord || word == kNoWord) return {false, 0.0, noPairScore};
  std::optional<double> pair = decoder_.bigram_->log10Probability(second, word);
  if (!pair) return {false, 0.0, noPairScore};
  double pairProb = std::pow(10.0, *pair);
  return {true, pairProb, std::log10(decoder_.contextWeight_ * pairProb + unigramTerm)};
}

double LatticeDecoder::Walk::scoreWithPair(uint32_t first, uint32_t second, uint32_t word, const PairLookup& pair,
                                           double unigramTerm) const {
  if (!pair.hasPair || first == kNoWord) return pair.pairOnlyScore;
  std::optional<double> triple = decoder_.bigram_->log10Probability(first, second, word);
  if (!triple) return pair.pairOnlyScore;
  const double oneMinusTrigram = 1.0 - decoder_.trigramWeight_;
  double context = decoder_.trigramWeight_ * std::pow(10.0, *triple) + oneMinusTrigram * pair.pairProb;
  return std::log10(decoder_.contextWeight_ * context + unigramTerm);
}

double LatticeDecoder::Walk::charScore(const InlineChars* beforeLast, const InlineChars& last,
                                       const InlineChars& chars) const {
  if (!decoder_.scoresChars()) return 0.0;
  ScratchBuffer<CharCacheEntry>& cache = decoder_.charCache_;
  if (cache.empty()) cache.resize(kCharCacheSlots);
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
      uint64_t entryKey = cache[at].key;
      if (entryKey == key) {
        total += cache[at].value;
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
      if (decoder_.charCacheCount_ > (kCharCacheSlots * 3) / 4) {
        std::fill(cache.begin(), cache.end(), CharCacheEntry{});
        decoder_.charCacheCount_ = 0;
        slot = bucket;
        emptySlot = true;
      }
      double p = decoder_.chars_ ? decoder_.chars_->probability(first, second, next) : kNoCharModel;
      if (decoder_.personal_) p = decoder_.personal_->blend(p, first, second, next);
      double logP = std::log10(p);
      if (emptySlot) decoder_.charCacheCount_++;
      cache[slot] = {key, logP};
      total += logP;
    }
    first = second;
    second = next;
  }
  return decoder_.charWeight_ * total;
}

double LatticeDecoder::Walk::recurBonus(const InlineChars* previousChars, const InlineChars& currentChars) const {
  const std::unordered_set<uint64_t>& recurring = decoder_.recurBigrams_;
  if (recurring.empty() || currentChars.empty()) return 0.0;
  double bonus = 0.0;
  if (previousChars && !previousChars->empty()) {
    if (recurring.count(PairKey(previousChars->back(), currentChars.front()))) bonus += kRecurBonus;
  }
  for (size_t i = 1; i < currentChars.size(); i++) {
    if (recurring.count(PairKey(currentChars[i - 1], currentChars[i]))) bonus += kRecurBonus;
  }
  return bonus;
}

double LatticeDecoder::Walk::transition(int previous, const Choice& choice) const {
  if (!lattice_.transition || previous < 0 || choice.node->overridden) return 0.0;
  return lattice_.transition(choices_[previous].label, choice.label);
}

double LatticeDecoder::Walk::fixedStep(int previous, const Choice& choice, bool fixedChar) const {
  const Choice& before = choices_[previous];
  return transition(previous, choice) + choice.readingBonus + softUserBoost(previous, choice) + persistentBoost(previous, choice) +
         recurBonus(&before.chars, choice.chars) +
         (fixedChar ? charScore(nullptr, before.chars, choice.chars) : 0.0);
}

bool LatticeDecoder::Walk::isTonelessSingle(const Choice& choice) const {
  return lattice_.softSingleToneless && choice.unitCount == 1 &&
         (lattice_.isRomanized || (!choice.node->reading.empty() && choice.node->reading.back() == kAnyTone));
}

bool LatticeDecoder::Walk::userSuggested(int previous, const Choice& choice) const {
  if (!decoder_.userModel_ || choice.node->overridden || choice.node->punctuation) return false;
  const std::string empty;
  const Choice* before = previous >= 0 ? &choices_[previous] : nullptr;
  std::string key = UserKey(before ? before->node->reading : empty, before ? spelling(*before) : empty, choice.node->reading);
  return decoder_.userModel_->suggest(key, now_).candidate == spelling(choice);
}

double LatticeDecoder::Walk::userBoost(int beforeLast, int previous, const Choice& choice, const std::string& value) const {
  if (!decoder_.userChoices_ || choice.node->overridden || choice.node->punctuation) return 0.0;
  std::string ctxHan = previous >= 0 ? spelling(previous) : decoder_.hanBefore_;
  if (previous >= 0 && CharModel::CodePoints(ctxHan).size() < 2) {
    ctxHan = (beforeLast >= 0 ? spelling(beforeLast) : decoder_.hanBefore_) + ctxHan;
  }
  size_t endPos = choice.start + choice.length;
  std::string nextSyl = endPos < lattice_.unitReadings.size() ? lattice_.unitReadings[endPos] : "";
  return decoder_.userChoices_->boost(ctxHan, nextSyl, choice.node->reading, value, today_);
}

double LatticeDecoder::Walk::persistentBoost(int previous, const Choice& choice) const {
  const bool hasBefore = previous >= 0 && !choices_[previous].states.empty();
  return userBoost(hasBefore ? choices_[previous].states[0].previous : -1, previous, choice, spelling(choice));
}

double LatticeDecoder::Walk::softUserBoost(int previous, const Choice& choice) const {
  if (!isTonelessSingle(choice)) return 0.0;
  double pBoost = persistentBoost(previous, choice);
  bool suggested = userSuggested(previous, choice);
  if (pBoost > 0.0 && (suggested || pBoost >= 0.6)) return kAnchoredSingleUserBoost;
  return suggested ? kSoftSingleUserBoost : 0.0;
}

void LatticeDecoder::Walk::addWord(const LatticeNode& node, const std::string& value, double unigramScore,
                                   bool applyReadingPrior, size_t index, bool isMacro) {
  Lexicon& lexicon = *decoder_.lexicon_;
  const size_t start = node.start, length = node.length;
  if (node.unitCount >= 2 && !node.punctuation && !node.overridden && !lexicon.isJapanese()) {
    std::vector<uint32_t> points = CharModel::CodePoints(value);
    if (std::none_of(points.begin(), points.end(), CharModel::IsHan) && !lexicon.isUserPhrase(node.reading, value)) return;
  }
  endingAt_[start + length].push_back(static_cast<int>(choices_.size()));
  uint32_t id = node.punctuation ? boundary_ : index == SIZE_MAX ? idOf(value) : wordId(node, index);
  InlineChars chars = !trackChars_ ? InlineChars{} : node.punctuation ? EndChars() : DecodeCodePoints(value);
  double readingBonus = node.extraPenalty;
  bool rare = false;
  if (node.punctuation) {
    unigramScore = kEndScore;
  } else if (applyReadingPrior) {
    ApplyReadingPrior(lexicon, node, value, readingBonus, rare);
  }
  if (lattice_.allowPickExtension && !picks_.empty() && !node.overridden) {
    InlineChars decodedWord;
    if (!trackChars_ || node.punctuation) decodedWord = DecodeCodePoints(value);
    const InlineChars& word = (trackChars_ && !node.punctuation) ? chars : decodedWord;
    for (const Pick& pick : picks_) {
      bool inside = start <= pick.start && pick.start + pick.length <= start + length;
      if (inside && word.size() == length && pick.chars.size() == pick.length &&
          std::equal(pick.chars.begin(), pick.chars.end(), word.begin() + (pick.start - start))) {
        unigramScore += pick.lift;
      }
    }
  }
  const UnigramTerms terms = unigramTerms(unigramScore);
  choices_.push_back({start, length, node.unitCount, &node, surfaceId(value), id, unigramScore, terms.term, terms.noPairScore,
                      readingBonus, {}, std::move(chars), rare, isMacro});
  if (lattice_.label) choices_.back().label = lattice_.label(node.reading, spelling(choices_.back()));
}

// Admit user-remembered homophones ranked past kWordsPerNode on toneless/romanized spans
// (where merging all tones pushes common homophones like 寄 to #28 under ㄐㄧ*) into the
// Viterbi lattice so personal learning reaches them without admitting toned-Zhuyin macros/emoji.
void LatticeDecoder::Walk::addRememberedWords(const LatticeNode& node, size_t unigramCount) {
  const std::string& reading = node.reading;
  const auto& unigrams = node.unigrams();
  const auto& userChoices = decoder_.userChoices_;
  const auto& userModel = decoder_.userModel_;
  const bool tonelessSpan = lattice_.isRomanized || (!reading.empty() && reading.back() == kAnyTone);
  if (!tonelessSpan || unigramCount >= unigrams.size() || node.punctuation) return;
  std::unordered_set<std::string> remembered;
  if (userChoices && !userChoices->empty()) {
    for (std::string& w : userChoices->preferredWordsFor(reading, today_)) remembered.insert(std::move(w));
  }
  if (userModel) {
    if (node.start == 0) {
      std::string cand = userModel->suggest(UserKey("", "", reading), now_).candidate;
      if (!cand.empty()) remembered.insert(std::move(cand));
    } else {
      for (int prev : endingAt_[node.start]) {
        const Choice& before = choices_[prev];
        std::string cand = userModel->suggest(UserKey(before.node->reading, spelling(before), reading), now_).candidate;
        if (!cand.empty()) remembered.insert(std::move(cand));
      }
    }
  }
  if (remembered.empty()) return;
  for (size_t k = unigramCount; k < unigrams.size(); k++) {
    if (IsMacro(unigrams[k].rawValue())) continue;
    if (remembered.count(unigrams[k].value())) {
      addWord(node, unigrams[k].value(), unigrams[k].score(), /*applyReadingPrior=*/true, k);
    }
  }
}

void LatticeDecoder::Walk::addSandhiWords(const LatticeNode& node, size_t unigramCount) {
  const size_t end = node.start + node.length;
  if (!lattice_.allowSandhi || !decoder_.bigram_ || node.unitCount != 1 || node.punctuation || end >= lattice_.unitReadings.size()) return;
  const std::string sandhiReading = SandhiReading(node.reading, lattice_.unitReadings[end]);
  if (sandhiReading.empty()) return;
  const auto sandhiUnigrams = decoder_.lexicon_->getUnigrams(sandhiReading);
  const auto& unigrams = node.unigrams();
  std::string_view sandhiAdded[kMaxSandhiCandidates]{};
  size_t added = 0;
  for (const auto& su : sandhiUnigrams) {
    if (added >= kMaxSandhiCandidates) break;
    const std::string& val = su.value();
    const auto walked = unigrams.begin() + static_cast<ptrdiff_t>(unigramCount);
    const bool duplicate = std::any_of(unigrams.begin(), walked, [&](const auto& unigram) { return unigram.value() == val; }) ||
                           std::find(sandhiAdded, sandhiAdded + added, val) != sandhiAdded + added;
    if (duplicate) continue;
    sandhiAdded[added++] = val;
    addWord(node, temporary_.emplace_back(val), su.score() - kSandhiPenalty, /*applyReadingPrior=*/false);
  }
}

void LatticeDecoder::Walk::addWords() {
  if (lattice_.allowPickExtension) {
    for (const LatticeNode& node : lattice_.nodes) {
      if (node.overridden && !node.overrideMacro) {
        picks_.push_back({node.start, node.length, DecodeCodePoints(node.overrideValue), node.overrideLift});
      }
    }
  }
  const bool onlyUnigrams = !decoder_.bigram_ && !decoder_.userModel_ && !decoder_.personal_ && !decoder_.userChoices_ &&
                            decoder_.recurBigrams_.empty();
  for (const LatticeNode& node : lattice_.nodes) {
    checkCancel();
    const size_t end = node.start + node.length;
    if (!node.punctuation && node.unitCount == 2) {
      coveredPairs_.insert(PairKey(static_cast<uint32_t>(node.start), static_cast<uint32_t>(end)));
    }
    if (!node.punctuation && node.unitCount == 1 && !singleEndingAt_[end]) singleEndingAt_[end] = &node;

    if (node.overridden) {
      addWord(node, node.overrideValue, node.overrideScore, /*applyReadingPrior=*/false, SIZE_MAX, node.overrideMacro);
      continue;
    }
    const auto& unigrams = node.unigrams();
    if (onlyUnigrams) {
      bool added = false;
      for (const auto& unigram : unigrams) {
        if (IsMacro(unigram.rawValue())) continue;
        addWord(node, unigram.value(), unigram.score(), /*applyReadingPrior=*/false);
        added = true;
        break;
      }
      if (!added && node.unitCount == 1 && !unigrams.empty()) {
        addWord(node, unigrams[0].value(), unigrams[0].score(), /*applyReadingPrior=*/false, 0, /*isMacro=*/true);
      }
      continue;
    }
    const size_t choicesBefore = choices_.size();
    const bool wildcardPhrase =
        node.unitCount >= 2 && !node.punctuation && node.reading.find(kAnyTone) != std::string::npos;
    const size_t wordLimit = wildcardPhrase ? kAbbrevWordsPerNode : kWordsPerNode;
    size_t added = 0, scanned = 0;
    for (; scanned < unigrams.size() && added < wordLimit; scanned++) {
      if (IsMacro(unigrams[scanned].rawValue())) continue;
      addWord(node, unigrams[scanned].value(), unigrams[scanned].score(), /*applyReadingPrior=*/true, scanned);
      added++;
    }
    addRememberedWords(node, scanned);
    addSandhiWords(node, scanned);
    if (choices_.size() == choicesBefore && node.unitCount == 1 && !unigrams.empty()) {
      addWord(node, unigrams[0].value(), unigrams[0].score(), /*applyReadingPrior=*/false, 0, /*isMacro=*/true);
    }
  }
}

int LatticeDecoder::Walk::addProposal(int like, const std::string& value, double unigramScore) {
  Choice word = choices_[like];
  word.surface = surfaceId(temporary_.emplace_back(value));
  word.id = idOf(value);
  word.unigramScore = unigramScore;
  const UnigramTerms terms = unigramTerms(unigramScore);
  word.unigramTerm = terms.term;
  word.noPairScore = terms.noPairScore;
  word.readingBonus = word.node->extraPenalty;
  word.rareReading = false;
  if (!word.node->punctuation) {
    ApplyReadingPrior(*decoder_.lexicon_, *word.node, value, word.readingBonus, word.rareReading);
  }
  word.macro = false;
  word.states.clear();
  if (!word.chars.empty()) word.chars = DecodeCodePoints(value);
  choices_.push_back(std::move(word));
  return static_cast<int>(choices_.size()) - 1;
}

void LatticeDecoder::Walk::restoreMemo() {
  static const bool noMemo = std::getenv("PK_NO_WALK_MEMO") != nullptr;
  std::vector<WalkMemo>& memo = decoder_.memo_;
  const std::vector<std::string>& memoReadings = decoder_.memoReadings_;
  const size_t n = length();
  if (!lattice_.keepMemo || decoder_.memoProfile_ != decoder_.profile_ || noMemo || lattice_.unitReadings.size() != n) memo.clear();
  if (memo.empty()) return;
  size_t same = 0;
  while (same < n && same < memoReadings.size() && lattice_.unitReadings[same] == memoReadings[same]) same++;
  std::vector<int> newIndex(memo.size(), -1);
  std::vector<size_t> kept(n + 1, 0);
  size_t group = 0;
  for (size_t c = 0; c < choices_.size(); c++) {
    Choice& choice = choices_[c];
    const size_t end = choice.start + choice.length;
    if (end >= same) continue;
    const std::vector<int>& before = endingAt_[choice.start];
    if (choice.start > 0 && kept[choice.start] != before.size()) continue;
    while (group < memo.size() &&
           (memo[group].start < choice.start ||
            (memo[group].start == choice.start && memo[group].length < choice.length))) {
      group++;
    }
    size_t m = group;
    while (m < memo.size() && memo[m].start == choice.start && memo[m].length == choice.length &&
           (memo[m].id != choice.id ||
            ((choice.id == kNoWord || choice.id == boundary_) && memo[m].value != spelling(choice)))) {
      m++;
    }
    if (m >= memo.size() || memo[m].start != choice.start || memo[m].length != choice.length) continue;
    WalkMemo& old = memo[m];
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

void LatticeDecoder::Walk::saveMemo() {
  std::vector<WalkMemo>& memo = decoder_.memo_;
  memo.clear();
  if (lattice_.unitReadings.size() != length()) {
    decoder_.memoReadings_.clear();
    return;
  }
  decoder_.memoReadings_ = lattice_.unitReadings;
  decoder_.memoProfile_ = decoder_.profile_;
  memo.reserve(choices_.size());
  for (Choice& choice : choices_) {
    if (choice.states.empty()) continue;
    memo.push_back({choice.start, choice.length, choice.id == kNoWord || choice.id == boundary_ ? spelling(choice) : std::string{},
                    choice.id, choice.unigramScore,
                    choice.readingBonus, std::move(choice.states)});
  }
}

// The best score of `choice` after each word that ends where it starts.
void LatticeDecoder::Walk::reach(Choice& choice, double floor) {
  const std::vector<int>& ending = endingAt_[choice.start];
  choice.states.reserve(ending.size());
  for (int previous : ending) {
    const Choice& before = choices_[previous];
    WalkState state{previous, -1, -INFINITY};
    if (std::none_of(before.states.begin(), before.states.end(), [&](const WalkState& s) { return s.best >= floor; })) {
      choice.states.push_back(state);
      continue;
    }
    if (learned(previous, choice)) {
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
    const bool fixedChar = fixesCharContext(before);
    const double fixedAdd = fixedStep(previous, choice, fixedChar);
    for (size_t k = 0; k < before.states.size(); k++) {
      if (before.states[k].best < floor) continue;
      int beforeLast = before.states[k].previous;
      uint32_t first = beforeLast >= 0 ? choices_[beforeLast].id : opening_;
      double wordTerm = scoreWithPair(first, before.id, choice.id, pair, choice.unigramTerm);
      double cScore = fixedChar ? 0.0 : charScore(beforeLast >= 0 ? &choices_[beforeLast].chars : &openingChars_, before.chars, choice.chars);
      double total = before.states[k].best + wordTerm + fixedAdd + cScore;
      if (total > state.best) {
        state.best = total;
        state.back = static_cast<int>(k);
      }
    }
    choice.states.push_back(state);
  }
}

// Forward Viterbi pass with beam pruning.
bool LatticeDecoder::Walk::findPath() {
  static const double beam = std::getenv("PK_WALK_BEAM") ? std::atof(std::getenv("PK_WALK_BEAM")) : kWalkBeam;
  const size_t n = length();
  std::vector<double> floors(n + 1, NAN);
  auto floorAt = [&](size_t at) {
    if (std::isnan(floors[at])) {
      double best = -INFINITY;
      for (int previous : endingAt_[at]) {
        for (const WalkState& state : choices_[previous].states) best = std::max(best, state.best);
      }
      floors[at] = best - beam;
    }
    return floors[at];
  };

  for (Choice& choice : choices_) {
    checkCancel();
    if (!choice.states.empty()) continue;
    if (choice.start > 0) {
      reach(choice, floorAt(choice.start));
      continue;
    }
    double first = learned(-1, choice)
                       ? 0
                       : score(kNoWord, opening_, choice.id, choice.unigramScore) + choice.readingBonus +
                             softUserBoost(-1, choice) + persistentBoost(-1, choice) +
                             charScore(nullptr, openingChars_, choice.chars) + recurBonus(nullptr, choice.chars);
    choice.states.push_back({-1, -1, first});
  }

  int last = -1, lastState = -1;
  double lastScore = -INFINITY;
  for (int end : endingAt_[n]) {
    for (size_t k = 0; k < choices_[end].states.size(); k++) {
      const WalkState& state = choices_[end].states[k];
      if (!std::isfinite(state.best)) continue;
      uint32_t first = state.previous >= 0 ? choices_[state.previous].id : opening_;
      double total = state.best + score(first, choices_[end].id, boundary_, kEndScore) +
                     charScore(state.previous >= 0 ? &choices_[state.previous].chars : &openingChars_, choices_[end].chars, EndChars());
      if (total > lastScore) {
        lastScore = total;
        last = end;
        lastState = static_cast<int>(k);
      }
    }
  }
  for (int at = last, k = lastState; at >= 0;) {
    path_.push_back(at);
    const WalkState& state = choices_[at].states[k];
    at = state.previous;
    k = state.back;
  }
  std::reverse(path_.begin(), path_.end());
  return !path_.empty();
}

}  // namespace ProjectKey
