#include "engines/zhuyin/ZhuyinComposer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <unordered_set>

#include "engines/zhuyin/Domains.h"
#include "engines/zhuyin/ZhuyinModel.h"
#include "model/Punctuation.h"
#include "common/FileReads.h"
#include "common/Utf8.h"

namespace ProjectKey {

using Formosa::Gramambular2::ReadingGrid;
using Formosa::Mandarin::BopomofoKeyboardLayout;
using Formosa::Mandarin::BopomofoReadingBuffer;
using Formosa::Mandarin::BopomofoSyllable;

namespace {

constexpr std::string_view kClauseEnds = "，。？！、；,.?!;";

struct KeepMemo {
  explicit KeepMemo(bool& flag) : flag_(flag), was_(flag) { flag_ = true; }
  ~KeepMemo() { flag_ = was_; }
  bool& flag_;
  bool was_;
};

}  // namespace

ZhuyinComposer::ZhuyinComposer(std::shared_ptr<Lexicon> lm, std::shared_ptr<const Bigram> bigram,
                               std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                               double contextWeight, double trigramWeight,
                               std::shared_ptr<const CharModel> chars, double charWeight,
                               std::shared_ptr<const PersonalModel> personal,
                               bool abbreviated, bool omitTones, bool fuzzy,
                               const BopomofoKeyboardLayout* layout)
    : GridComposer(lm, std::make_shared<ZhuyinModel>(lm, abbreviated, fuzzy),
                   bigram && bigram->isLoaded() ? bigram : nullptr, userModel, contextWeight, trigramWeight,
                   bigram && bigram->isLoaded() && chars && chars->isLoaded() ? chars : nullptr, charWeight,
                   personal),
      chars_(bigram_ && chars && chars->isLoaded() ? chars : nullptr),
      refiner_(decoder_.newRefiner()),
      contextWeight_(contextWeight),
      trigramWeight_(trigramWeight),
      charWeight_(charWeight),
      personal_(std::move(personal)),
      abbreviated_(abbreviated),
      omitTones_(omitTones),
      fuzzy_(fuzzy),
      reading_(layout) {}

IComposer::KeyResult ZhuyinComposer::typeReadingKey(char key, bool singleSyllable) {
  KeepMemo keep(keepMemo_);
  if (startsNumber(key)) {
    undoableChoices_.clear();
    runnerUps_.clear();
    insertLiteralKey(key);
    walk();
    return KeyResult::kHandled;
  }
  if (!reading_.isValidKey(key)) return KeyResult::kInvalid;
  undoableChoices_.clear();
  bool shown = readingShown_;
  bool mixed = !singleSyllable && mixedActive();
  // A digit or punctuation typed into a literal run, or after Backspace shortened one, goes on with it even where the keys now spell Zhuyin.
  size_t at = grid_.cursor();
  auto digitSlot = [&](size_t cursor) { return isNumberSlot(cursor) && meta_[cursor - 1].rawKeys != "."; };
  bool insideLiteral = mixed && pendingKeys_.empty() && isLiteralRunSlot(at);
  bool insideNumber = insideLiteral && isNumberSlot(at) && (digitSlot(at) || (at >= 2 && digitSlot(at - 1)));
  // Non-digit keys typed between two literal slots leave both as they are: 1|8 with 你 is 1你8, ..|.. with 我 is ..我...
  if (insideLiteral && isLiteralRunSlot(at + 1)) keepLiteralRun(at);
  // Replacing a deleted leading digit/field before a kept separator (|,000 -> 3,000, |-12-27 -> 03-12-27).
  if (mixed && pendingKeys_.empty() && at == 0 && isLiteralRunSlot(1) && !digitSlot(1) && digitSlot(2) &&
      meta_[0].overwritten && std::isdigit(static_cast<unsigned char>(key)) && insertLiteralKey(key, /*kept=*/true)) {
    runnerUps_.clear();
    walk();
    return KeyResult::kHandled;
  }
  // Between two literal slots next to a digit (including an emptied middle field like 2026-|-27), keep digits and joiners literal.
  bool nearDigit = digitSlot(at) || digitSlot(at + 1) || (at >= 2 && isLiteralRunSlot(at) && digitSlot(at - 1)) ||
                   (isLiteralRunSlot(at + 1) && digitSlot(at + 2));
  if (insideLiteral && isLiteralRunSlot(at + 1) && nearDigit &&
      (std::isdigit(static_cast<unsigned char>(key)) || isDigitJoinPunct(key)) && insertLiteralKey(key, /*kept=*/true)) {
    runnerUps_.clear();
    walk();
    return KeyResult::kHandled;
  }
  if (insideNumber && IsNumberKey(key) && meta_[at - 1].overwritten && insertLiteralKey(key, /*kept=*/true)) {
    runnerUps_.clear();
    walk();
    return KeyResult::kHandled;
  }
  // After Backspace removed a trailing field down to a kept separator preceded by a digit (12/| -> 12/3).
  if (insideLiteral && !insideNumber && meta_[at - 1].overwritten && at >= 2 && digitSlot(at - 1) &&
      std::isdigit(static_cast<unsigned char>(key)) && insertLiteralKey(key, /*kept=*/true)) {
    runnerUps_.clear();
    walk();
    return KeyResult::kHandled;
  }
  if ((readingShown_ || !abbreviated_) && !reading_.isEmpty() && startsSyllable(key)) {
    if (singleSyllable) return KeyResult::kInvalid;
    if (!readingShown_) showReading(/*ending=*/true);
    if (readingShown_ && grid_.cursor() > 0) {
      SlotMeta closed{pendingKeys_, false, pendingOverwritten_, false, false, {}};
      closed.rawAlts = pendingAlts_;
      meta_[grid_.cursor() - 1] = std::move(closed);
    }
    shown = shown || readingShown_;
    endReading();
  }
  if (abbreviated_ && !singleSyllable && !mixed && isToneKey(key) && !reading_.isEmpty() && !reading_.hasToneMarkerOnly()) {
    rejoinAbbreviatedForTone(key);
  }
  BopomofoReadingBuffer untoned = reading_;
  hideReading();
  bool toneFirst = untoned.isEmpty() && isToneKey(key);
  reading_.combineKey(key);
  if (reading_.hasToneMarker() && !reading_.hasToneMarkerOnly()) {
    std::string sylKeys = pendingKeys_ + key;
    bool sylOver = pendingOverwritten_ || toneFirst;
    KeyResult res = insertPendingSyllable(untoned, sylKeys, sylOver, /*deferWalk=*/mixed);
    if (res == KeyResult::kHandled) {
      pendingKeys_.clear();
      pendingAlts_.clear();
      pendingOverwritten_ = false;
      pendingSoftSpace_ = false;
      if (mixed) reparseActiveRun(/*forceWalk=*/true);
      return KeyResult::kHandled;
    }
    if (mixed && (std::isalnum(static_cast<unsigned char>(key)) || isLiteralRunKey(key))) {
      std::string sylKeys = pendingKeys_ + key;
      bool canRecover = untoned.hasToneMarkerOnly() ||
                        (mixedConfig_.mixedWords &&
                         (mixedConfig_.mixedWords->hasPrefix(sylKeys) ||
                          mixedConfig_.mixedWords->officialCase(sylKeys)));
      bool hasMixedPrefixTail = false;
      if (!canRecover && mixedConfig_.mixedWords) {
        size_t cursor = grid_.cursor();
        size_t runStart = cursor;
        while (runStart > 0 && !meta_[runStart - 1].locked && !meta_[runStart - 1].rawKeys.empty()) runStart--;
        std::string runPlusKey;
        for (size_t s = runStart; s < cursor; s++) runPlusKey += meta_[s].rawKeys;
        runPlusKey += sylKeys;
        for (size_t i = 0; i < runPlusKey.size() && !hasMixedPrefixTail; i++) {
          if (i > 0 && runPlusKey[i - 1] != ' ' && !isToneKey(runPlusKey[i - 1])) continue;
          for (size_t split = i + 1; split < runPlusKey.size() && !hasMixedPrefixTail; split++) {
            if (!std::isalnum(static_cast<unsigned char>(runPlusKey[split - 1]))) break;
            if (!mixedConfig_.mixedWords->hasPrefix(runPlusKey.substr(i, split - i))) continue;
            std::string tail = runPlusKey.substr(split);
            for (size_t ts = 0; ts < tail.size(); ts++) {
              if (tail.size() - ts <= 4 && isSyllableKeys(tail.substr(ts))) {
                hasMixedPrefixTail = true;
                break;
              }
            }
          }
        }
      }
      bool reordered = endsReordered(activeRunKeys() + sylKeys);
      bool corrects = !abbreviated_ && !omitTones_;  // the run may end in a syllable a key corrected
      if (canRecover || hasMixedPrefixTail || reordered || corrects || isLiteralRunKey(key)) {
        BopomofoReadingBuffer failedReading = reading_;
        std::string savedPending = pendingKeys_;
        std::vector<PendingAlt> savedAlts = pendingAlts_;
        bool savedOver = pendingOverwritten_;
        bool savedSoft = pendingSoftSpace_;
        pendingKeys_ += key;
        pendingAlts_.push_back(incomingAlt_);
        pendingOverwritten_ = true;
        reparseActiveRun(/*forceWalk=*/true);
        bool matchedMixed = !meta_.empty() && grid_.cursor() > 0 && meta_[grid_.cursor() - 1].isMixed;
        bool matchedPrefix = mixedConfig_.mixedWords && mixedConfig_.mixedWords->hasPrefix(pendingKeys_);
        if (matchedMixed || matchedPrefix || hasMixedPrefixTail || reordered || endsToned() || isLiteralRunSlot(grid_.cursor())) {
          return KeyResult::kHandled;
        }
        if (!abbreviated_ && !omitTones_ && untoned.hasToneMarkerOnly() && savedPending.size() == 1 &&
            std::isdigit(static_cast<unsigned char>(savedPending[0])) && isDigitJoinPunct(key)) {
          reading_ = untoned;
          return KeyResult::kHandled;
        }
        reading_ = failedReading;
        pendingKeys_ = std::move(savedPending);
        pendingAlts_ = std::move(savedAlts);
        pendingOverwritten_ = savedOver;
        pendingSoftSpace_ = savedSoft;
        reparseActiveRun(/*forceWalk=*/true);
      }
    }
    return KeyResult::kInvalid;
  }
  if (ComponentCount(reading_.syllable()) <= ComponentCount(untoned.syllable()) || toneFirst ||
      reading_.hasToneMarkerOnly()) {
    pendingOverwritten_ = true;
  }
  pendingKeys_ += key;
  pendingAlts_.push_back(incomingAlt_);
  showReading();
  if (abbreviated_ && !singleSyllable && !mixed) repartitionAbbreviatedRun();
  if (mixed) {
    reparseActiveRun(/*forceWalk=*/shown || readingShown_);
  } else if (shown || readingShown_) {
    walk();
  }
  return KeyResult::kHandled;
}

bool ZhuyinComposer::trySpatialCorrection(char key, PendingAlt incoming) {
  if (reading_.isEmpty() || pendingKeys_.empty() || pendingOverwritten_ || reading_.hasToneMarkerOnly() ||
      pendingKeys_.size() > 3) {
    return false;
  }
  bool anyAlt = incoming.key != 0;
  for (const PendingAlt& alt : pendingAlts_) anyAlt = anyAlt || (alt.key != 0);
  if (!anyAlt) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  auto symbolPlace = [&](char k) -> int {
    if (k == ' ') return 4;
    if (!reading_.isValidKey(k)) return 0;
    BopomofoSyllable s = layout->syllableFromKeySequence(std::string(1, k));
    if (s.hasToneMarker()) return 4;
    if (s.hasVowel()) return 3;
    if (s.hasMiddleVowel()) return 2;
    if (s.hasConsonant()) return 1;
    return 0;
  };
  auto syllableLastPlace = [](const BopomofoSyllable& s) -> int {
    return s.hasVowel() ? 3 : s.hasMiddleVowel() ? 2 : s.hasConsonant() ? 1 : 0;
  };
  const int incomingPlace = symbolPlace(key);
  const int openLastPlace = syllableLastPlace(reading_.syllable());
  // Never merge an initial/earlier-or-equal place into the open syllable (preserves abbreviated input).
  if (incomingPlace == 0 || incomingPlace <= openLastPlace) return false;
  auto isValidSeq = [&](const std::string& seq, double* topScore) -> bool {
    std::string body = seq;
    bool tone1 = !body.empty() && body.back() == ' ';
    if (tone1) body.pop_back();
    if (body.empty()) return false;
    BopomofoSyllable syl = layout->syllableFromKeySequence(body);
    if (syl.isEmpty() || layout->keySequenceFromSyllable(syl) != body) return false;
    if (tone1 && syl.hasToneMarker()) return false;
    std::string lookup = syl.composedString() + (tone1 || syl.hasToneMarker() ? "" : std::string(1, kAnyTone));
    if (!dictionary_->hasUnigrams(lookup)) return false;
    if (topScore) {
      auto unigrams = dictionary_->getUnigrams(lookup);
      *topScore = unigrams.empty() ? -100.0 : unigrams.front().score();
    }
    return true;
  };
  const std::string baseSeq = pendingKeys_ + key;
  if (isValidSeq(baseSeq, nullptr)) return false;
  std::vector<PendingAlt> alts = pendingAlts_;
  if (alts.size() != pendingKeys_.size()) alts.resize(pendingKeys_.size());
  alts.push_back(incoming);
  std::string bestSeq;
  double bestScore = -std::numeric_limits<double>::infinity();
  float bestPenalty = std::numeric_limits<float>::infinity();
  for (size_t i = 0; i < baseSeq.size(); ++i) {
    if (alts[i].key == 0 || alts[i].key == baseSeq[i]) continue;
    if (alts[i].key == ' ' && i + 1 != baseSeq.size()) continue;
    std::string cand = baseSeq;
    cand[i] = alts[i].key;
    double unigramScore = 0.0;
    if (!isValidSeq(cand, &unigramScore)) continue;
    const double score = unigramScore - static_cast<double>(alts[i].penalty);
    if (bestSeq.empty() || score > bestScore + 1e-9 ||
        (std::fabs(score - bestScore) <= 1e-9 && alts[i].penalty < bestPenalty)) {
      bestSeq = std::move(cand);
      bestScore = score;
      bestPenalty = alts[i].penalty;
    }
  }
  if (bestSeq.empty()) return false;
  hideReading();
  reading_.clear();
  pendingKeys_.clear();
  pendingAlts_.clear();
  pendingOverwritten_ = false;
  pendingSoftSpace_ = false;
  replayingAlt_ = true;
  for (char c : bestSeq) {
    if (c == ' ') completeWithFirstTone();
    else typeReadingKey(c);
  }
  replayingAlt_ = false;
  return true;
}

void ZhuyinComposer::attachSpatialAlt(size_t slot, const std::string& sylKeys,
                                      const std::vector<PendingAlt>& sylAlts) {
  if (slot >= grid_.length() || slot >= meta_.size() || meta_[slot].locked || meta_[slot].isMixed) return;
  if (sylAlts.size() != sylKeys.size()) return;
  bool anyAlt = false;
  for (const PendingAlt& alt : sylAlts) anyAlt = anyAlt || (alt.key != 0 && alt.penalty <= 1.5f);
  if (!anyAlt) return;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  const std::string& primary = grid_.readings()[slot];
  std::string bestAlt;
  float bestPenalty = std::numeric_limits<float>::infinity();
  for (size_t i = 0; i < sylKeys.size(); ++i) {
    const PendingAlt& alt = sylAlts[i];
    if (alt.key == 0 || alt.key == sylKeys[i] || alt.penalty > 1.5f) continue;
    if (alt.key == ' ' && i + 1 != sylKeys.size()) continue;
    std::string seq = sylKeys;
    seq[i] = alt.key;
    bool tone1 = !seq.empty() && seq.back() == ' ';
    if (tone1) seq.pop_back();
    if (seq.empty()) continue;
    BopomofoSyllable syl = layout->syllableFromKeySequence(seq);
    if (syl.isEmpty() || layout->keySequenceFromSyllable(syl) != seq) continue;
    if (tone1 ? syl.hasToneMarker() : !syl.hasToneMarker()) continue;
    std::string altReading = syl.composedString();
    if (altReading == primary || !dictionary_->hasUnigrams(altReading)) continue;
    if (alt.penalty < bestPenalty) {
      bestPenalty = alt.penalty;
      bestAlt = std::move(altReading);
    }
  }
  if (bestAlt.empty()) return;
  meta_[slot].altReading = std::move(bestAlt);
  meta_[slot].altPenalty = bestPenalty + 0.25f;
}

IComposer::KeyResult ZhuyinComposer::typeReadingKeyWithAlt(char key, char altKey, float altPenalty) {
  PendingAlt incoming{};
  if (altKey != 0 && altKey != key && altPenalty >= 0.0f &&
      (reading_.isValidKey(altKey) || altKey == ' ')) {
    incoming = {altKey, altPenalty};
  }
  if (!replayingAlt_ && trySpatialCorrection(key, incoming)) {
    return KeyResult::kHandled;
  }
  const bool canFallbackEmpty = !replayingAlt_ && reading_.isEmpty() && incoming.key != 0 &&
                                incoming.key != ' ' && reading_.isValidKey(incoming.key);
  struct ScopedIncoming {
    PendingAlt& slot;
    ScopedIncoming(PendingAlt& s, PendingAlt v) : slot(s) { slot = v; }
    ~ScopedIncoming() { slot = {}; }
  } guard(incomingAlt_, incoming);
  KeyResult res = typeReadingKey(key);
  if (res == KeyResult::kInvalid && canFallbackEmpty) {
    incomingAlt_ = {};
    return typeReadingKey(incoming.key);
  }
  return res;
}

IComposer::KeyResult ZhuyinComposer::completeWithFirstTone() {
  KeepMemo keep(keepMemo_);
  if (reading_.isEmpty()) {
    size_t cur = grid_.cursor();
    if (isLiteralRunSlot(cur)) {
      if (meta_[cur - 1].overwritten) return KeyResult::kInvalid;
      if (!abbreviated_ && !omitTones_ && mixedActive() && cur >= 3) {
        // A syllable whose final punctuation key was hit twice before first-tone Space (ru// -> 經, wu,, -> 貼, 2.. -> 都, ETen be-- -> 兵).
        // Only absorb the immediately preceding untoned syllable, lone digit, or whole short mixed slot—never an English word's tail (it.. -> it.. ).
        bool doubledMark = isLiteralRunSlot(cur - 1) && !meta_[cur - 2].overwritten &&
                           isZhuyinPunct(meta_[cur - 1].rawKeys[0]) &&
                           meta_[cur - 1].rawKeys == meta_[cur - 2].rawKeys &&
                           !(isLiteralRunSlot(cur - 2) && meta_[cur - 3].rawKeys == meta_[cur - 1].rawKeys);
        if (doubledMark) {
          const SlotMeta& prev = meta_[cur - 3];
          bool loneDigit = isNumberSlot(cur - 2) && !(cur >= 4 && isNumberSlot(cur - 3)) && !prev.overwritten;
          bool untonedOpen = !prev.isMixed && !prev.toned && !isLiteralRunSlot(cur - 2) && !prev.rawKeys.empty();
          bool shortMixed = prev.isMixed && !prev.locked && !prev.mixed.hasLeadingCapital &&
                            prev.rawKeys.size() <= 2 && !prev.rawKeys.empty();
          if ((loneDigit || untonedOpen || shortMixed) &&
              isSyllableKeys(prev.rawKeys + meta_[cur - 1].rawKeys[0] + ' ')) {
            std::string expectedKeys = prev.rawKeys + meta_[cur - 1].rawKeys + meta_[cur - 1].rawKeys + ' ';
            if (tryReparseWithKey(' ', [&] {
                  return endsToned() && grid_.cursor() == cur - 2 && meta_[cur - 3].rawKeys == expectedKeys;
                })) {
              return KeyResult::kHandled;
            }
          }
        }
        // ETen doubled leading dot + digit before first-tone Space (..8  -> 插, ..9  -> 猜, ..0  -> 餐).
        bool doubledLeadingDot = isNumberSlot(cur) && isNumberSlot(cur - 1) && isNumberSlot(cur - 2) &&
                                 !meta_[cur - 2].overwritten && !meta_[cur - 3].overwritten &&
                                 std::isdigit(static_cast<unsigned char>(meta_[cur - 1].rawKeys[0])) &&
                                 meta_[cur - 2].rawKeys == "." && meta_[cur - 3].rawKeys == "." &&
                                 !(cur >= 4 && isLiteralRunSlot(cur - 3) && meta_[cur - 4].rawKeys == ".") &&
                                 isSyllableKeys("." + meta_[cur - 1].rawKeys + ' ');
        if (doubledLeadingDot) {
          std::string expectedKeys = ".." + meta_[cur - 1].rawKeys + ' ';
          if (tryReparseWithKey(' ', [&] {
                return endsToned() && grid_.cursor() == cur - 2 && meta_[cur - 3].rawKeys == expectedKeys;
              })) {
            return KeyResult::kHandled;
          }
        }
      }
      if (!isNumberSlot(cur) || !numberSpells(' ')) return KeyResult::kInvalid;
    }
    // Unknown-Latin fallback may still be a self-corrected Zhuyin syllable waiting for first tone (snowhmji -> snow磋).
    if (mixedActive() && pendingKeys_.empty() && grid_.cursor() == meta_.size() && !meta_.empty() &&
        meta_.back().isMixed && meta_.back().mixed.fallback && !abbreviated_ && !omitTones_) {
      if (tryReparseWithKey(' ', [&] {
            bool resolvedNonFallback = reading_.isEmpty() && pendingKeys_.empty() && grid_.cursor() > 0 &&
                                       meta_[grid_.cursor() - 1].isMixed && !meta_[grid_.cursor() - 1].mixed.fallback;
            return endsToned() || resolvedNonFallback;
          })) {
        return KeyResult::kHandled;
      }
      return KeyResult::kInvalid;
    }
    // A reordered syllable takes at most three symbols. Do not reinterpret just the end of a word.
    if (trailingPureEnglish() && grid_.cursor() == meta_.size() &&
        (meta_.back().mixed.rawKeys.size() > 3 || meta_.back().mixed.rawKeys.find('-') != std::string::npos))
      return KeyResult::kInvalid;
    // Symbols an English word took, which the first tone makes a syllable of out of order.
    if (!mixedActive() || !pendingKeys_.empty() || !endsReordered(activeRunKeys() + ' ')) return KeyResult::kInvalid;
    pendingKeys_ = " ";
    pendingAlts_.assign(1, {});
    pendingOverwritten_ = false;
    reparseActiveRun(/*forceWalk=*/true);
    return KeyResult::kHandled;
  }
  if (abbreviated_ && !mixedActive() && !reading_.isEmpty() && !reading_.hasToneMarkerOnly()) {
    rejoinAbbreviatedForTone(' ');
  }
  BopomofoReadingBuffer untoned = reading_;
  hideReading();
  std::string sylKeys = pendingKeys_ + ' ';
  bool sylOver = pendingOverwritten_;
  bool mixed = mixedActive();
  KeyResult res = insertPendingSyllable(untoned, sylKeys, sylOver, /*deferWalk=*/mixed);
  if (res == KeyResult::kHandled) {
    pendingKeys_.clear();
    pendingAlts_.clear();
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    if (mixed) reparseActiveRun(/*forceWalk=*/true);
  } else if (mixed && !abbreviated_ && !omitTones_) {
    // English took the symbols a key then corrected: the run read again may end in that syllable.
    std::string pending = pendingKeys_;
    std::vector<PendingAlt> savedAlts = pendingAlts_;
    bool over = pendingOverwritten_, soft = pendingSoftSpace_;
    pendingKeys_ += ' ';
    pendingAlts_.push_back({});
    reparseActiveRun(/*forceWalk=*/true);
    if (endsToned()) return KeyResult::kHandled;
    reading_ = untoned;
    pendingKeys_ = std::move(pending);
    pendingAlts_ = std::move(savedAlts);
    pendingOverwritten_ = over;
    pendingSoftSpace_ = soft;
    reparseActiveRun(/*forceWalk=*/true);
  }
  return res;
}

// What each key leaves the composition as is read only by the next one, never by the walk: walking once after the
// last gives the same words.
bool ZhuyinComposer::typeKeys(const std::string& keys) {
  deferWalks_ = true;
  bool valid = IComposer::typeKeys(keys);
  deferWalks_ = false;
  if (abbreviated_ && !mixedActive()) repartitionAbbreviatedRun();
  if (std::exchange(walkDeferred_, false)) walk();
  return valid;
}

// After reparseActiveRun, whether the run ends in a toned Zhuyin syllable, nothing left open.
bool ZhuyinComposer::endsToned() const {
  size_t cursor = grid_.cursor();
  return reading_.isEmpty() && pendingKeys_.empty() && cursor > 0 && !meta_[cursor - 1].isMixed &&
         meta_[cursor - 1].toned;
}

IComposer::KeyResult ZhuyinComposer::insertPendingSyllable(const BopomofoReadingBuffer& untoned,
                                                           const std::string& sylKeys, bool sylOverwritten,
                                                           bool deferWalk) {
  std::string syllable = reading_.composedString();
  if (joinPrevious(reading_.syllable(), sylKeys, sylOverwritten)) {
    reading_.clear();
    if (!deferWalk) walk();
    return KeyResult::kHandled;
  }
  reading_.clear();
  SlotMeta meta{sylKeys, true, sylOverwritten, false, false, {}};
  bool inserted = insertReading(syllable, "", meta);
  if (!inserted && syllable.ends_with("ˊ")) {
    std::string tone3 = std::string(Reading::StripTone(syllable)) + "ˇ";
    inserted = insertReading(tone3, "", meta);
  }
  if (!inserted && syllable.ends_with("˙") && grid_.cursor() > 0) {
    std::string anyBase = std::string(Reading::StripTone(syllable)) + kAnyTone;
    meta.toned = false;
    inserted = insertReading(anyBase, "", meta);
  }
  if (!inserted && abbreviated_ && splitAbbreviatedForTone(sylKeys, sylOverwritten, deferWalk)) {
    return KeyResult::kHandled;
  }
  if (!inserted) {
    reading_ = untoned;
    showReading();
    if (!readingShown_ && abbreviated_) reading_.clear();
  } else if (grid_.cursor() > 0) {
    std::vector<PendingAlt> sylAlts = pendingAlts_;
    if (sylAlts.size() != pendingKeys_.size()) sylAlts.resize(pendingKeys_.size());
    sylAlts.push_back(incomingAlt_);
    attachSpatialAlt(grid_.cursor() - 1, sylKeys, sylAlts);
  }
  if (!inserted || !deferWalk) walk();
  return inserted ? KeyResult::kHandled : KeyResult::kInvalid;
}

bool ZhuyinComposer::joinPrevious(const BopomofoSyllable& toned, const std::string& sylKeys, bool sylOverwritten) {
  if (abbreviated_) return false;
  auto hasWord = [this](const std::string& reading) {
    for (const auto& unigram : dictionary_->getUnigrams(reading)) {
      if (unigram.value() != reading) return true;
    }
    return false;
  };
  const std::vector<std::string>& readings = grid_.readings();
  size_t cursor = grid_.cursor();
  for (size_t count = std::min<size_t>(2, cursor); count > 0; count--) {
    BopomofoSyllable joined = toned;
    std::string typed = toned.composedString();
    bool fits = true;
    for (size_t i = cursor; fits && i > cursor - count; i--) {
      const std::string& previous = readings[i - 1];
      fits = previous.size() > 1 && previous.back() == kAnyTone && previous[0] != '_' &&
             previous.find(kSeparator) == std::string::npos && !meta_[i - 1].locked;
      if (!fits) break;
      BopomofoSyllable symbols = BopomofoSyllable::FromComposedString(previous.substr(0, previous.size() - 1));
      fits = !(symbols.hasConsonant() && joined.hasConsonant()) &&
             !(symbols.hasMiddleVowel() && joined.hasMiddleVowel()) &&
             !(symbols.hasVowel() && joined.hasVowel());
      joined = symbols + joined;
      typed = previous + kSeparator + typed;
    }
    if (!fits || (omitTones_ && hasWord(typed)) || !hasWord(joined.composedString())) continue;
    std::string mergedKeys;
    bool anyOverwritten = sylOverwritten;
    for (size_t i = cursor - count; i < cursor; i++) {
      mergedKeys += meta_[i].rawKeys;
      anyOverwritten = anyOverwritten || meta_[i].overwritten;
    }
    if (mixedActive() && mixedConfig_.mixedWords) {
      for (size_t i = cursor - count; i < cursor; i++) {
        if (!meta_[i].toned && mixedConfig_.mixedWords->hasPrefix(meta_[i].rawKeys)) {
          anyOverwritten = true;
          break;
        }
      }
    }
    mergedKeys += sylKeys;
    for (size_t i = 0; i < count; i++) deleteReadingBeforeCursor();
    return insertReading(joined.composedString(), "", SlotMeta{mergedKeys, true, anyOverwritten, false, false, {}});
  }
  return false;
}

bool ZhuyinComposer::startsSyllable(char key) const {
  if (!abbreviated_ && !dictionary_->hasUnigrams(reading_.syllable().composedString() + kAnyTone)) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  BopomofoSyllable open = reading_.syllable();
  BopomofoSyllable joined = layout->syllableFromKeySequence(layout->keySequenceFromSyllable(open) + key);
  if (joined.hasToneMarker()) return false;
  // A key that spells one syllable in order with the keys before it continues that syllable, whatever it
  // reads alone (許氏's n is ㄋ or ㄣ and e ㄧ or ㄝ: ne is ㄋㄧ, not ㄣ then ㄧ).
  if (layout->keySequenceFromSyllable(joined) == layout->keySequenceFromSyllable(open) + key &&
      dictionary_->hasUnigrams(joined.composedString() + kAnyTone)) {
    return false;
  }
  BopomofoSyllable typed = layout->syllableFromKeySequence(std::string(1, key));
  auto lastPlace = [](const BopomofoSyllable& s) { return s.hasVowel() ? 3 : s.hasMiddleVowel() ? 2 : s.hasConsonant() ? 1 : 0; };
  if (!abbreviated_ && !omitTones_ && lastPlace(typed) == lastPlace(open)) return false;
  if (lastPlace(typed) <= lastPlace(open)) return true;
  return !dictionary_->hasUnigrams(joined.composedString() + kAnyTone);
}

void ZhuyinComposer::showReading(bool ending) {
  bool early = abbreviated_ || openWord_ || ending;
  if (reading_.hasToneMarker() || !early) return;
  std::string reading;
  if (!reading_.syllable().isEmpty()) {
    reading = reading_.composedString() + kAnyTone;
  }
  SlotMeta openMeta{pendingKeys_, false, pendingOverwritten_, false, false, {}};
  openMeta.rawAlts = pendingAlts_;
  readingShown_ = !reading.empty() && dictionary_->hasUnigrams(reading) && insertReading(reading, "", std::move(openMeta));
}

bool ZhuyinComposer::rejoinAbbreviatedForTone(char toneKey) {
  if (!abbreviated_ || reading_.isEmpty() || reading_.hasToneMarkerOnly() || pendingKeys_.empty()) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  const size_t baseEnd = (readingShown_ && grid_.cursor() > 0) ? grid_.cursor() - 1 : grid_.cursor();
  const size_t maxCount = std::min<size_t>(2, baseEnd);
  for (size_t count = maxCount; count >= 1; --count) {
    bool ok = true;
    std::string prefixKeys;
    for (size_t s = baseEnd - count; s < baseEnd; ++s) {
      const SlotMeta& m = meta_[s];
      if (m.locked || m.isMixed || m.toned || m.overwritten || m.rawKeys.empty()) {
        ok = false;
        break;
      }
      prefixKeys += m.rawKeys;
    }
    if (!ok) continue;
    const std::string combinedKeys = prefixKeys + pendingKeys_;
    const std::string tonedSeq = toneKey == ' ' ? combinedKeys : combinedKeys + toneKey;
    BopomofoSyllable syl = layout->syllableFromKeySequence(tonedSeq);
    if (syl.isEmpty() || layout->keySequenceFromSyllable(syl) != tonedSeq) continue;
    if (toneKey == ' ' ? syl.hasToneMarker() : !syl.hasToneMarker()) continue;
    auto mergedUnigrams = lm_->getUnigrams(syl.composedString());
    if (mergedUnigrams.empty()) continue;

    // Do not rejoin into an ultra-rare syllable (e.g. ㄊㄨㄢ "湍" or ㄅㄧㄠˋ "鰾") when keeping the
    // existing abbreviated prefix + toned tail forms a far stronger dictionary phrase (e.g. 台灣, 不要).
    const std::string openSeq = toneKey == ' ' ? pendingKeys_ : pendingKeys_ + toneKey;
    BopomofoSyllable openSyl = layout->syllableFromKeySequence(openSeq);
    if (!openSyl.isEmpty() && layout->keySequenceFromSyllable(openSyl) == openSeq &&
        (toneKey == ' ' ? !openSyl.hasToneMarker() : openSyl.hasToneMarker())) {
      std::string splitPhrase;
      for (size_t s = baseEnd - count; s < baseEnd; ++s) {
        if (!splitPhrase.empty()) splitPhrase += kSeparator;
        splitPhrase += grid_.readings()[s];
      }
      splitPhrase += kSeparator + openSyl.composedString();
      auto splitUnigrams = dictionary_->getUnigrams(splitPhrase);
      if (!splitUnigrams.empty() && splitUnigrams.front().score() > mergedUnigrams.front().score() + 1.5) continue;
    }

    hideReading();
    std::vector<PendingAlt> combinedAlts;
    combinedAlts.reserve(combinedKeys.size());
    for (size_t s = baseEnd - count; s < baseEnd; ++s) {
      const SlotMeta& m = meta_[s];
      for (size_t k = 0; k < m.rawKeys.size(); ++k) {
        combinedAlts.push_back(k < m.rawAlts.size() ? m.rawAlts[k] : PendingAlt{});
      }
    }
    for (size_t k = 0; k < pendingKeys_.size(); ++k) {
      combinedAlts.push_back(k < pendingAlts_.size() ? pendingAlts_[k] : PendingAlt{});
    }
    grid_.setCursor(baseEnd);
    for (size_t i = 0; i < count; ++i) deleteReadingBeforeCursor();
    reading_.clear();
    for (char c : combinedKeys) reading_.combineKey(c);
    pendingKeys_ = combinedKeys;
    pendingAlts_ = std::move(combinedAlts);
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    return true;
  }
  return false;
}

bool ZhuyinComposer::splitAbbreviatedForTone(const std::string& sylKeys, bool sylOverwritten, bool deferWalk) {
  if (!abbreviated_ || pendingKeys_.size() < 3 || sylKeys.size() != pendingKeys_.size() + 1) return false;
  const char toneChar = sylKeys.back();
  if (toneChar != ' ' && !isToneKey(toneChar)) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  for (size_t split = 1; split < pendingKeys_.size(); ++split) {
    const std::string p1 = pendingKeys_.substr(0, split);
    const std::string p2 = pendingKeys_.substr(split);
    BopomofoSyllable syl1 = layout->syllableFromKeySequence(p1);
    if (syl1.isEmpty() || syl1.hasToneMarker() || layout->keySequenceFromSyllable(syl1) != p1) continue;
    const std::string r1 = syl1.composedString() + kAnyTone;
    if (!dictionary_->hasUnigrams(r1)) continue;
    const std::string toned2 = toneChar == ' ' ? p2 : p2 + toneChar;
    BopomofoSyllable syl2 = layout->syllableFromKeySequence(toned2);
    if (syl2.isEmpty() || layout->keySequenceFromSyllable(syl2) != toned2) continue;
    if (toneChar == ' ' ? syl2.hasToneMarker() : !syl2.hasToneMarker()) continue;
    const std::string r2 = syl2.composedString();
    if (!dictionary_->hasUnigrams(r2) || !dictionary_->hasUnigrams(r1 + kSeparator + r2)) continue;

    SlotMeta m1{p1, false, false, false, false, {}};
    for (size_t i = 0; i < split; ++i) m1.rawAlts.push_back(i < pendingAlts_.size() ? pendingAlts_[i] : PendingAlt{});
    if (!insertReading(r1, "", std::move(m1))) continue;
    const std::string keys2 = p2 + toneChar;
    SlotMeta m2{keys2, true, sylOverwritten, false, false, {}};
    if (!insertReading(r2, "", std::move(m2))) {
      deleteReadingBeforeCursor();
      continue;
    }
    if (grid_.cursor() > 0) {
      std::vector<PendingAlt> alts2;
      for (size_t i = split; i < pendingKeys_.size(); ++i) {
        alts2.push_back(i < pendingAlts_.size() ? pendingAlts_[i] : PendingAlt{});
      }
      alts2.push_back(incomingAlt_);
      attachSpatialAlt(grid_.cursor() - 1, keys2, alts2);
    }
    reading_.clear();
    pendingKeys_.clear();
    pendingAlts_.clear();
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    if (!deferWalk) walk();
    return true;
  }
  return false;
}

void ZhuyinComposer::repartitionAbbreviatedRun() {
  if (!abbreviated_ || deferWalks_ || replayingAlt_) return;
  if (!reading_.isEmpty() && !readingShown_) return;
  const size_t end = grid_.cursor();
  if (end == 0) return;

  constexpr size_t kMaxAbbrevRunKeys = 16;
  size_t runStart = end;
  size_t totalKeys = 0;
  while (runStart > 0) {
    const SlotMeta& m = meta_[runStart - 1];
    const std::string& r = grid_.readings()[runStart - 1];
    if (m.locked || m.isMixed || m.toned || m.overwritten || m.rawKeys.empty() || r.empty() || r[0] == '_') break;
    if (totalKeys + m.rawKeys.size() > kMaxAbbrevRunKeys) break;
    totalKeys += m.rawKeys.size();
    --runStart;
  }
  if (runStart == end || totalKeys <= 1) return;

  std::string rawKeys;
  rawKeys.reserve(totalKeys);
  std::vector<PendingAlt> rawAlts;
  rawAlts.reserve(totalKeys);
  std::vector<std::pair<size_t, size_t>> currentRanges;
  currentRanges.reserve(end - runStart);
  bool anyMultiSlot = false;
  for (size_t s = runStart; s < end; ++s) {
    const SlotMeta& m = meta_[s];
    const size_t from = rawKeys.size();
    rawKeys += m.rawKeys;
    for (size_t k = 0; k < m.rawKeys.size(); ++k) {
      rawAlts.push_back(k < m.rawAlts.size() ? m.rawAlts[k] : PendingAlt{});
    }
    if (m.rawKeys.size() >= 2) anyMultiSlot = true;
    currentRanges.emplace_back(from, rawKeys.size());
  }
  const size_t M = rawKeys.size();
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  std::vector<bool> canMergeNext(M, false);
  bool anyMergePair = false;
  for (size_t i = 0; i + 1 < M; ++i) {
    const std::string sub = rawKeys.substr(i, 2);
    BopomofoSyllable syl = layout->syllableFromKeySequence(sub);
    if (!syl.isEmpty() && !syl.hasToneMarker() && layout->keySequenceFromSyllable(syl) == sub &&
        dictionary_->hasUnigrams(syl.composedString() + kAnyTone)) {
      canMergeNext[i] = true;
      anyMergePair = true;
    }
  }
  if (!anyMergePair && !anyMultiSlot) return;

  struct SylEdge {
    size_t from = 0;
    size_t to = 0;
    std::string reading;
  };
  std::vector<std::vector<SylEdge>> edgesFrom(M);
  for (size_t i = 0; i < M; ++i) {
    const size_t maxLen = std::min<size_t>(3, M - i);
    for (size_t len = 1; len <= maxLen; ++len) {
      const std::string sub = rawKeys.substr(i, len);
      BopomofoSyllable syl = layout->syllableFromKeySequence(sub);
      if (syl.isEmpty() || syl.hasToneMarker() || layout->keySequenceFromSyllable(syl) != sub) continue;
      std::string r = syl.composedString() + kAnyTone;
      if (!dictionary_->hasUnigrams(r)) continue;
      edgesFrom[i].push_back({i, i + len, std::move(r)});
    }
  }

  struct AbbrevSpan {
    size_t start = 0;
    size_t length = 0;
    std::string reading;
    std::vector<std::pair<size_t, size_t>> ranges;
  };
  Lattice lattice;
  lattice.length = M;
  lattice.allowPickExtension = false;
  lattice.allowSandhi = false;
  lattice.markDoubtful = false;
  lattice.softSingleToneless = true;
  lattice.isRomanized = false;
  lattice.readingShown = true;  // never run SentenceModel synchronously during repartition
  lattice.keepMemo = false;

  constexpr double kAbbrevSplitPenalty = -0.35;
  constexpr size_t kMaxSpanSyllables = 4;
  std::vector<AbbrevSpan> spans;
  std::vector<std::pair<size_t, size_t>> pathRanges;
  auto dfs = [&](auto&& self, size_t origin, size_t pos, size_t depth, int breaks, const std::string& reading) -> void {
    if (depth > 0) {
      auto unigrams = dictionary_->getUnigrams(reading);
      if (!unigrams.empty()) {
        LatticeNode ln;
        ln.start = origin;
        ln.length = pos - origin;
        ln.unitCount = depth;
        ln.reading = reading;
        ln.extraPenalty = breaks * kAbbrevSplitPenalty;
        ln.unigramsOwned = std::move(unigrams);
        lattice.nodes.push_back(std::move(ln));
        spans.push_back({origin, pos - origin, reading, pathRanges});
      }
    }
    if (depth >= kMaxSpanSyllables || pos >= M) return;
    for (const SylEdge& e : edgesFrom[pos]) {
      const int edgeBreak = (e.to < M && canMergeNext[e.to - 1]) ? 1 : 0;
      const std::string nextReading = depth == 0 ? e.reading : reading + kSeparator + e.reading;
      if (depth > 0 && !dictionary_->hasUnigrams(nextReading)) continue;
      pathRanges.emplace_back(e.from, e.to);
      self(self, origin, e.to, depth + 1, breaks + edgeBreak, nextReading);
      pathRanges.pop_back();
    }
  };
  for (size_t origin = 0; origin < M; ++origin) dfs(dfs, origin, origin, 0, 0, "");
  if (lattice.nodes.empty()) return;

  std::stable_sort(lattice.nodes.begin(), lattice.nodes.end(), [](const LatticeNode& a, const LatticeNode& b) {
    return a.start != b.start ? a.start < b.start : a.length < b.length;
  });

  if (!abbrevDecoder_) {
    abbrevDecoder_ = std::make_unique<LatticeDecoder>(lm_, bigram_, userModel_, contextWeight_, trigramWeight_,
                                                      chars_, charWeight_, personal_);
    abbrevDecoder_->setProfile(profile_);
    if (userChoices_) abbrevDecoder_->setUserChoices(userChoices_);
  }
  std::string prefixHan = decoder_.hanBefore();
  for (const Segment& seg : segments_) {
    if (seg.start + seg.length <= runStart) prefixHan += seg.text;
  }
  abbrevDecoder_->setTextBefore(prefixHan);
  DecodeResult res = abbrevDecoder_->decode(lattice);
  if (res.segments.empty()) return;

  std::vector<std::pair<size_t, size_t>> newRanges;
  size_t covered = 0;
  for (const Segment& seg : res.segments) {
    const AbbrevSpan* matched = nullptr;
    for (const AbbrevSpan& sp : spans) {
      if (sp.start == seg.start && sp.length == seg.length && sp.reading == seg.reading) {
        matched = &sp;
        break;
      }
    }
    if (!matched || seg.start != covered) return;
    for (const auto& range : matched->ranges) newRanges.push_back(range);
    covered = seg.start + seg.length;
  }
  if (covered != M || newRanges.empty() || newRanges == currentRanges) return;

  const bool hadOpen = readingShown_;
  grid_.setCursor(end);
  for (size_t i = runStart; i < end; ++i) deleteReadingBeforeCursor();
  for (const auto& [from, to] : newRanges) {
    const std::string slice = rawKeys.substr(from, to - from);
    BopomofoSyllable syl = layout->syllableFromKeySequence(slice);
    SlotMeta m{slice, false, false, false, false, {}};
    m.rawAlts.assign(rawAlts.begin() + static_cast<ptrdiff_t>(from), rawAlts.begin() + static_cast<ptrdiff_t>(to));
    insertReading(syl.composedString() + kAnyTone, "", std::move(m));
  }
  reading_.clear();
  pendingKeys_.clear();
  pendingAlts_.clear();
  pendingOverwritten_ = false;
  pendingSoftSpace_ = false;
  if (hadOpen) {
    const auto [lastFrom, lastTo] = newRanges.back();
    pendingKeys_ = rawKeys.substr(lastFrom, lastTo - lastFrom);
    pendingAlts_.assign(rawAlts.begin() + static_cast<ptrdiff_t>(lastFrom),
                        rawAlts.begin() + static_cast<ptrdiff_t>(lastTo));
    for (char c : pendingKeys_) reading_.combineKey(c);
    readingShown_ = true;
  } else {
    readingShown_ = false;
  }
}

bool ZhuyinComposer::insertReading(const std::string& reading, const std::string& letters) {
  return insertReading(reading, letters, SlotMeta{});
}

bool ZhuyinComposer::insertReading(const std::string& reading, const std::string& letters, SlotMeta meta) {
  size_t at = grid_.cursor();
  if (!grid_.insertReading(reading)) return false;
  typed_.insert(typed_.begin() + static_cast<std::ptrdiff_t>(at), letters);
  meta_.insert(meta_.begin() + static_cast<std::ptrdiff_t>(at), std::move(meta));
  return true;
}

void ZhuyinComposer::clearMixedSlotDisplay(size_t index) {
  if (index >= grid_.readings().size()) return;
  const std::string& reading = grid_.readings()[index];
  if (IsMixedReading(reading)) static_cast<ZhuyinModel&>(*dictionary_).eraseMixedDisplay(reading);
}

void ZhuyinComposer::deleteReadingBeforeCursor() {
  size_t at = grid_.cursor();
  if (at > 0) clearMixedSlotDisplay(at - 1);
  if (!grid_.deleteReadingBeforeCursor()) return;
  typed_.erase(typed_.begin() + static_cast<std::ptrdiff_t>(at - 1));
  meta_.erase(meta_.begin() + static_cast<std::ptrdiff_t>(at - 1));
}

bool ZhuyinComposer::deleteReadingAfterCursor() {
  size_t at = grid_.cursor();
  clearMixedSlotDisplay(at);
  if (!grid_.deleteReadingAfterCursor()) return false;
  typed_.erase(typed_.begin() + static_cast<std::ptrdiff_t>(at));
  meta_.erase(meta_.begin() + static_cast<std::ptrdiff_t>(at));
  return true;
}

void ZhuyinComposer::hideReading() {
  if (readingShown_) deleteReadingBeforeCursor();
  readingShown_ = false;
}

void ZhuyinComposer::endReading() {
  readingShown_ = false;
  reading_.clear();
  pendingKeys_.clear();
  pendingAlts_.clear();
  pendingOverwritten_ = false;
  pendingSoftSpace_ = false;
}

// Whether the slot before `cursor` is a per-character literal slot from a number or consecutive punctuation run.
bool ZhuyinComposer::isLiteralRunSlot(size_t cursor) const {
  if (cursor == 0 || cursor > meta_.size()) return false;
  const SlotMeta& slot = meta_[cursor - 1];
  return !slot.locked && !slot.isMixed && slot.rawKeys.size() == 1 && grid_.readings()[cursor - 1] == kLiteral + slot.rawKeys &&
         isLiteralRunKey(slot.rawKeys[0]);
}

// Whether the slot before `cursor` is a digit or the point of a number still being typed.
bool ZhuyinComposer::isNumberSlot(size_t cursor) const {
  return isLiteralRunSlot(cursor) && IsNumberKey(meta_[cursor - 1].rawKeys[0]);
}

// Whether the tone makes the number before the cursor syllables, the last out of order (81 then 7: 吧; 05401 then Space: 站搬).
bool ZhuyinComposer::numberSpells(char tone) const {
  std::string keys(1, tone);
  for (size_t at = grid_.cursor(); isNumberSlot(at); at--) keys.insert(0, meta_[at - 1].rawKeys);
  std::vector<bool> reaches(keys.size() + 1);
  reaches[0] = true;
  for (size_t end = 2; end <= keys.size(); end++) {
    if (keys[end - 1] != ' ' && !isToneKey(keys[end - 1])) continue;
    for (size_t start = end >= 4 ? end - 4 : 0; start + 2 <= end && !reaches[end]; start++) {
      reaches[end] = reaches[start] && (!reorderedReading(std::string_view(keys).substr(start, end - start - 1), keys[end - 1]).empty() ||
                                        (end < keys.size() && isSyllableKeys(keys.substr(start, end - start))));
    }
  }
  return reaches.back();
}

// `kept`, the slot's overwritten: a digit or punctuation the user edited the run to.
bool ZhuyinComposer::insertLiteralKey(char key, bool kept) {
  std::string typed(1, key);
  return insertReading(kLiteral + typed, "", SlotMeta{typed, true, kept, false, false, {}});
}

// Keeps the digits/marks on both sides of the cursor as the literal run the user edited, though they may spell Zhuyin.
void ZhuyinComposer::keepLiteralRun(size_t cursor) {
  for (size_t at = cursor; isLiteralRunSlot(at); at--) meta_[at - 1].overwritten = true;
  for (size_t at = cursor + 1; isLiteralRunSlot(at); at++) meta_[at - 1].overwritten = true;
}

// The number a syllable's first keys are too and the word the others make: 10 and 億 for 變 typed 10u4, out of order.
std::optional<std::pair<std::string, GridComposer::Candidate>> ZhuyinComposer::numberOffer(size_t at) const {
  if (!mixedConfig_.englishEnabled || at >= meta_.size() || meta_[at].isMixed) return std::nullopt;
  const std::string& keys = meta_[at].rawKeys;
  size_t digits = keys.find_first_not_of("0123456789");
  if (digits == std::string::npos || digits < 2) return std::nullopt;
  std::string reading = decodeSyllableReading(keys.substr(digits));
  if (reading.empty()) return std::nullopt;
  std::string word = decodeSyllableWord(keys.substr(digits));
  // After a number ㄧˋ is 億, which its other words come before, unless the user excluded it.
  if (reading == "ㄧˋ") {
    for (const auto& unigram : dictionary_->getUnigrams(reading)) {
      if (unigram.value() == "億") word = "億";
    }
  }
  if (word.empty()) return std::nullopt;
  return std::pair{keys.substr(0, digits), Candidate(reading, word, word)};
}

// A digit that is no Zhuyin key where the point is one (倚天's 5 and 6, whose point is ㄔ): sent by itself, the number
// it begins could not go on.
bool ZhuyinComposer::startsNumber(char key) const {
  return isEmpty() && mixedActive() && IsNumberKey(key) && !reading_.isValidKey(key) && reading_.isValidKey('.');
}

bool ZhuyinComposer::tryReparseWithKey(char key, const std::function<bool()>& accept) {
  auto grid = grid_;
  auto typed = typed_;
  auto meta = meta_;
  auto runnerUps = runnerUps_;
  BopomofoReadingBuffer reading = reading_;
  std::string pending = pendingKeys_;
  std::vector<PendingAlt> savedAlts = pendingAlts_;
  bool over = pendingOverwritten_, soft = pendingSoftSpace_, shown = readingShown_;
  pendingKeys_ += key;
  pendingAlts_.push_back({});
  if (key == ' ' && pending.empty()) pendingOverwritten_ = false;
  reparseActiveRun(/*forceWalk=*/true);
  if (accept()) return true;
  grid_ = std::move(grid);
  typed_ = std::move(typed);
  meta_ = std::move(meta);
  for (size_t i = 0; i < meta_.size(); i++) {
    if (meta_[i].isMixed) static_cast<ZhuyinModel&>(*dictionary_).setMixedDisplay(grid_.readings()[i], meta_[i].mixed.display);
  }
  runnerUps_ = std::move(runnerUps);
  reading_ = reading;
  pendingKeys_ = std::move(pending);
  pendingAlts_ = std::move(savedAlts);
  pendingOverwritten_ = over;
  pendingSoftSpace_ = soft;
  readingShown_ = shown;
  walk();
  return false;
}

// A digit that is no Zhuyin key (倚天's 5 and 6), where it makes the keys before it a number.
bool ZhuyinComposer::continueNumber(char key) {
  if (key == '.' || !IsNumberKey(key) || !mixedActive() || isEmpty() ||
      !std::all_of(pendingKeys_.begin(), pendingKeys_.end(), [this](char c) { return isLiteralRunKey(c); })) return false;
  return tryReparseWithKey(key, [&] { return pendingKeys_.empty() && isLiteralRunSlot(grid_.cursor()); });
}

// What ends the composition or the sentence makes digits left as a syllable without its tone a number: 20 is ㄉㄢ.
// Before a symbol a lone digit is one too (8:30), where Return leaves it ㄚ; what ends a clause follows 啊 rather than 8.
void ZhuyinComposer::finishNumber(std::string_view symbol) {
  auto pendingDigits = [this] {
    return !pendingKeys_.empty() && std::all_of(pendingKeys_.begin(), pendingKeys_.end(), IsNumberKey);
  };
  if (!mixedActive() || !pendingDigits()) return;
  bool toneless = abbreviated_ || omitTones_;
  size_t at = grid_.cursor() - (readingShown_ ? 1 : 0);
  bool beforeNumber = !toneless && pendingKeys_.size() == 1 && pendingKeys_[0] != '.' &&
                      (isNumberSlot(grid_.cursor() + 1) ||
                       (isLiteralRunSlot(grid_.cursor() + 1) && isNumberSlot(grid_.cursor() + 2)));  // 1 typed before 2026 or ,000
  if (!beforeNumber) {
    // One key is no number of its own: reading ba and 0 again would only change the ba.
    const std::string before = at > 0 ? meta_[at - 1].rawKeys : std::string();
    bool afterMultiDot = at >= 2 && meta_[at - 1].rawKeys == "." && meta_[at - 2].rawKeys == ".";
    bool afterNumber = !before.empty() && before.back() != '.' &&
                       (std::all_of(before.begin(), before.end(), IsNumberKey) ||
                        (isLiteralRunSlot(at) && isDigitJoinPunct(before[0])));
    if (!toneless && (pendingKeys_.size() > 1 || afterMultiDot || afterNumber)) {
      reparseActiveRun(/*forceWalk=*/true, /*ending=*/true);
    }
    if (symbol.empty() || !mixedConfig_.englishEnabled || !pendingDigits() || pendingKeys_[0] == '.') return;
    // Without tones the key may be a word (簡拼's 1 is 不); a key that is none would be dropped.
    bool word = readingShown_ || (!reading_.hasToneMarker() && dictionary_->hasUnigrams(reading_.composedString() + kAnyTone));
    if (word && (toneless || pendingKeys_.size() > 1 || kClauseEnds.find(symbol) != std::string_view::npos)) return;
  }
  std::string digits = pendingKeys_;
  hideReading();
  endReading();
  for (char digit : digits) insertLiteralKey(digit, /*kept=*/true);
  if (beforeNumber) keepLiteralRun(grid_.cursor());
  runnerUps_.clear();
  walk();
}

void ZhuyinComposer::showSymbols() {
  finishNumber();
  // Return after a completed phrase can finish an acronym that also spells
  // an untoned syllable. Space and tone keys still finish the syllable.
  if (mixedConfig_.englishEnabled && mixedConfig_.mixedWords && !abbreviated_ && !omitTones_ &&
      grid_.cursor() == grid_.length() && grid_.length() > (readingShown_ ? 1u : 0u) &&
      pendingKeys_.size() >= 2 && !pendingOverwritten_) {
    auto word = mixedConfig_.mixedWords->officialCase(pendingKeys_);
    if (word && word->find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == std::string::npos &&
        lm_->hasUnigrams(kLiteral + *word)) {
      clearPendingReading();
      insertLiteral(*word);
      return;
    }
  }
  if (!readingShown_) return;
  hideReading();
  walk();
}

void ZhuyinComposer::setCursor(size_t cursor) {
  endReading();
  runnerUps_.clear();
  grid_.setCursor(std::min(cursor, grid_.length()));
}

void ZhuyinComposer::clearPendingReading() {
  if (reading_.isEmpty() && pendingKeys_.empty()) return;
  bool shown = readingShown_;
  hideReading();
  endReading();
  runnerUps_.clear();
  if (shown) walk();
}

void ZhuyinComposer::endOpenSyllable() {
  finishNumber();
  if (readingShown_ || reading_.isEmpty()) return;
  showReading(/*ending=*/true);
  if (!readingShown_) return;
  if (grid_.cursor() > 0) {
    meta_[grid_.cursor() - 1] = SlotMeta{pendingKeys_, false, pendingOverwritten_, false, false, {}};
  }
  endReading();
  walk();
}

std::string ZhuyinComposer::punctuationReading(char key, bool control) const {
  return Punctuation::Reading(*lm_, reading_.keyboardLayout()->name(), key, control);
}

bool ZhuyinComposer::insertPunctuation(char key, bool control) {
  std::string reading = punctuationReading(key, control);
  return !reading.empty() && insertSymbols(reading);
}

bool ZhuyinComposer::insertLiteral(const std::string& text) { return insertSymbols(kLiteral + text); }

bool ZhuyinComposer::acceptsMixedCapital(char key) const {
  if (!mixedActive() || isEmpty() || key < 'A' || key > 'Z') return false;
  if (grid_.cursor() != meta_.size()) return false;
  return leadingCapital_ != 0 || trailingPureEnglish() || !pendingKeys_.empty() || !reading_.isEmpty();
}

bool ZhuyinComposer::typeMixedCapital(char key) {
  if (!acceptsMixedCapital(key)) return false;
  std::string lit = kLiteral + std::string(1, key);
  if (!lm_->hasUnigrams(lit)) return false;
  KeepMemo keep(keepMemo_);
  undoableChoices_.clear();
  hideReading();
  if (!pendingKeys_.empty()) {
    std::string pending = pendingKeys_;
    std::string fallbackReading = kLiteral + pending;
    if (!lm_->hasUnigrams(fallbackReading)) {
      // Preserve raw keys without losing them even if literal unigram is absent.
      for (char c : pending) {
        std::string one = kLiteral + std::string(1, c);
        if (lm_->hasUnigrams(one)) insertReading(one, "", SlotMeta{std::string(1, c), false, true, false, false, {}});
      }
    } else {
      insertReading(fallbackReading, "", SlotMeta{pending, false, true, false, false, {}});
    }
    endReading();
  }
  if (!insertReading(lit, "", SlotMeta{std::string(1, key), true, false, false, false, {}})) return false;
  runnerUps_.clear();
  reparseActiveRun(/*forceWalk=*/true);
  return true;
}

bool ZhuyinComposer::insertMixedPunctuation(char key, const std::string& halfWidth) {
  std::string reading = halfWidth.empty() ? punctuationReading(key, false) : std::string(kLiteral) + halfWidth;
  if (!mixedActive() || reading.empty() || !lm_->hasUnigrams(reading)) return false;
  KeepMemo keep(keepMemo_);
  finishNumber(lm_->getUnigrams(reading).front().value());
  if (!pendingKeys_.empty()) {
    if (!readingShown_) showReading(/*ending=*/true);
    if (readingShown_ && grid_.cursor() > 0) {
      meta_[grid_.cursor() - 1] = SlotMeta{pendingKeys_, false, pendingOverwritten_, false, false, {}};
    } else {
      // Preserve unshowable pending keys (e.g. invalid Zhuyin or lone tone) so email/identifier parsing sees them.
      for (char c : pendingKeys_) {
        std::string one = kLiteral + std::string(1, c);
        if (lm_->hasUnigrams(one)) insertReading(one, "", SlotMeta{std::string(1, c), false, true, false, false, {}});
      }
    }
    endReading();
  } else {
    endReading();
  }
  mixedPunctReadings_[key] = reading;
  if (!insertReading(reading, "", SlotMeta{std::string(1, key), true, false, false, false, {}})) return false;
  undoableChoices_.clear();
  runnerUps_.clear();
  reparseActiveRun(/*forceWalk=*/true);
  return true;
}

bool ZhuyinComposer::insertSymbols(const std::string& reading, const std::string& letters) {
  if (!lm_->hasUnigrams(reading)) return false;
  finishNumber(lm_->getUnigrams(reading).front().value());
  if (!readingShown_) showReading(/*ending=*/true);
  if (readingShown_ && grid_.cursor() > 0) {
    meta_[grid_.cursor() - 1] = SlotMeta{pendingKeys_, false, pendingOverwritten_, false, false, {}};
  }
  endReading();
  insertReading(reading, letters, SlotMeta{"", true, false, true, false, {}});
  undoableChoices_.clear();
  runnerUps_.clear();
  walk();
  return true;
}

// Repeated initials normally correct the preceding key. In standard Zhuyin
// they cannot form one syllable, but may be intentional in shorthand modes.
bool ZhuyinComposer::consecutiveInitials(const std::string& keys) const {
  const auto* layout = reading_.keyboardLayout();
  return !abbreviated_ && !omitTones_ && layout == BopomofoKeyboardLayout::StandardLayout() &&
         std::all_of(keys.begin(), keys.end(), [layout](char c) {
           return c >= 'a' && c <= 'z' && layout->syllableFromKeySequence(std::string(1, c)).hasConsonant();
         });
}

bool ZhuyinComposer::isSyllableKeys(const std::string& keys) const {
  if (keys.empty()) return false;
  std::string typed = keys.back() == ' ' ? keys.substr(0, keys.size() - 1) : keys;
  if (typed.empty() || typed.find(' ') != std::string::npos) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  BopomofoSyllable syllable = layout->syllableFromKeySequence(typed);
  bool hasTone = syllable.hasToneMarker(), space = keys.back() == ' ';
  if (hasTone && space) return false;
  if (!syllable.hasConsonant() && !syllable.hasMiddleVowel() && !syllable.hasVowel()) return false;  // a tone alone, as 6 or 4
  if (!hasTone && !space && typed.size() == 1) return false;
  std::string reading = syllable.composedString() + (hasTone || space ? "" : std::string(1, kAnyTone));
  return layout->keySequenceFromSyllable(syllable) == typed && dictionary_->hasUnigrams(reading);
}

bool ZhuyinComposer::isToneKey(char key) const {
  std::vector<BopomofoSyllable::Component> components = reading_.keyboardLayout()->keyToComponents(key);
  return components.size() == 1 && BopomofoSyllable(components[0]).hasToneMarker();
}

std::string ZhuyinComposer::popFront(size_t count) {
  std::string text;
  for (const Segment& segment : segments_) {
    if (segment.start < count) text += segment.text;
  }
  if (count > 0) leadingCapital_ = 0;
  size_t cursor = grid_.cursor();
  grid_.setCursor(count);
  while (grid_.cursor() > 0) deleteReadingBeforeCursor();
  grid_.setCursor(cursor > count ? cursor - count : 0);
  recentSinglePicks_.clear();
  undoableChoices_.clear();
  runnerUps_.clear();
  decoder_.popRefined(count);
  setTextBefore(decoder_.hanBefore() + text);
  walk();
  return text;
}

std::optional<size_t> ZhuyinComposer::undoChoice() {
  if (undoableChoices_.empty()) return std::nullopt;
  Choice choice = std::move(undoableChoices_.back());
  undoableChoices_.pop_back();
  auto word = std::find_if(segments_.begin(), segments_.end(), [&](const Segment& segment) {
    return segment.chosen && segment.start == choice.start && segment.length == choice.length;
  });
  // An explicit single-character pick can be absorbed into a longer matching phrase.
  if (word == segments_.end() &&
      (choice.correctedReading.empty() || choice.start >= meta_.size() || !meta_[choice.start].locked ||
       grid_.readings()[choice.start] != choice.correctedReading)) return std::nullopt;
  size_t cursor = grid_.cursor();
  grid_.setCursor(choice.start + choice.length);
  for (size_t i = 0; i < choice.length; i++) deleteReadingBeforeCursor();
  for (size_t i = 0; i < choice.readings.size(); i++) {
    SlotMeta restored = i < choice.metas.size() ? std::move(choice.metas[i]) : SlotMeta{};
    restored.locked = false;
    insertReading(choice.readings[i], choice.letters[i], std::move(restored));
  }
  if (cursor >= choice.start + choice.length) cursor = cursor - choice.length + choice.readings.size();
  grid_.setCursor(std::min(cursor, grid_.length()));
  recentSinglePicks_.clear();
  runnerUps_.clear();
  walk();
  return choice.start;
}

bool ZhuyinComposer::backspace() {
  if (!reading_.isEmpty() || !pendingKeys_.empty()) {
    bool shown = readingShown_;
    hideReading();
    if (mixedActive() && !pendingKeys_.empty()) {
      pendingKeys_.pop_back();
      if (pendingAlts_.size() > pendingKeys_.size()) pendingAlts_.resize(pendingKeys_.size());
      reading_.clear();
      pendingOverwritten_ = false;
      pendingSoftSpace_ = false;
      for (char c : pendingKeys_) {
        if (c == kSoftSpace) {
          pendingSoftSpace_ = true;
          continue;
        }
        BopomofoReadingBuffer prev = reading_;
        bool tf = prev.isEmpty() && isToneKey(c);
        reading_.combineKey(c);
        if (ComponentCount(reading_.syllable()) <= ComponentCount(prev.syllable()) || tf ||
            reading_.hasToneMarkerOnly()) {
          pendingOverwritten_ = true;
        }
      }
      if (pendingKeys_.empty()) {
        runnerUps_.clear();
        walk();
        if (grid_.cursor() > 0) reparseActiveRun();
      } else {
        showReading();
        walk();
        reparseActiveRun();
      }
      return true;
    }
    reading_.backspace();
    pendingKeys_ = reading_.isEmpty() ? "" : reading_.keyboardLayout()->keySequenceFromSyllable(reading_.syllable());
    if (pendingAlts_.size() > pendingKeys_.size()) pendingAlts_.resize(pendingKeys_.size());
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    showReading();
    if (abbreviated_) repartitionAbbreviatedRun();
    if (shown || readingShown_) walk();
    return true;
  }
  if (grid_.length() == 0) return false;
  size_t cursor = grid_.cursor();
  if (mixedActive() && cursor > 0 && meta_[cursor - 1].isMixed && !meta_[cursor - 1].locked) {
    std::string& raw = meta_[cursor - 1].rawKeys;
    if (raw.size() <= 1) {
      deleteReadingBeforeCursor();
      if (grid_.length() == 0) leadingCapital_ = 0;
      runnerUps_.clear();
      walk();
      return true;
    }
    raw.pop_back();
    if (raw.empty()) {
      deleteReadingBeforeCursor();
      if (grid_.length() == 0) leadingCapital_ = 0;
      runnerUps_.clear();
      walk();
      return true;
    }
    if (meta_[cursor - 1].mixed.emoticon) {
      std::string newRaw = raw;
      MixedSlot mixed = std::move(meta_[cursor - 1].mixed);
      char cap = (mixed.hasLeadingCapital && cursor == 1) ? leadingCapital_ : 0;
      mixed.rawKeys = newRaw;
      mixed.alternatives = {cap ? std::string(1, cap) + newRaw : newRaw};
      applyMixedAlternatives(mixed, cap);
      deleteReadingBeforeCursor();
      std::string key = kMixedPrefix + std::to_string(nextMixedId_++);
      static_cast<ZhuyinModel&>(*dictionary_).setMixedDisplay(key, mixed.display);
      insertReading(key, "", SlotMeta{std::move(newRaw), true, /*overwritten=*/true, false, true, std::move(mixed)});
      runnerUps_.clear();
      walk();
      return true;
    }
    reparseActiveRun(/*forceWalk=*/true);
    return true;
  }
  // Up to three digits/marks may be a syllable with the wrong tone (106, then 4). A longer literal run, one the cursor
  // is inside, or one a word followed (12點) keeps its other characters though they may spell Zhuyin (2026, then 20).
  size_t end = isLiteralRunSlot(cursor) ? cursor : cursor - 1;
  size_t start = end;
  while (isLiteralRunSlot(start)) start--;
  if (end < cursor || end - start >= 4 || isLiteralRunSlot(cursor + 1)) {
    keepLiteralRun(end);
  }
  deleteReadingBeforeCursor();
  if (grid_.length() == 0) leadingCapital_ = 0;
  runnerUps_.clear();
  if (abbreviated_ && !mixedActive()) repartitionAbbreviatedRun();
  walk();
  if (mixedActive() && grid_.cursor() > 0) reparseActiveRun(/*forceWalk=*/false);
  return true;
}

bool ZhuyinComposer::deleteForward() {
  if (grid_.cursor() == grid_.length()) return false;
  keepLiteralRun(grid_.cursor());
  if (!deleteReadingAfterCursor()) return false;
  if (grid_.length() == 0) leadingCapital_ = 0;
  runnerUps_.clear();
  walk();
  return true;
}

void ZhuyinComposer::setTextBefore(const std::string& text) {
  refiner_->setTextBefore(text);
  GridComposer::setTextBefore(text);
}

void ZhuyinComposer::setProfile(Profile profile) {
  profile_ = profile;
  GridComposer::setProfile(profile);
  refiner_->setProfile(profile);
  if (abbrevDecoder_) abbrevDecoder_->setProfile(profile);
}

void ZhuyinComposer::setSentenceModel(std::shared_ptr<const SentenceModel> sentences) {
  sentences_ = sentences && sentences->isLoaded() && !sentences->isBidirectional() ? sentences : nullptr;
  decoder_.setSentenceModel(sentences_);
  refiner_->setSentenceModel(sentences_);
  walk();
}

void ZhuyinComposer::setBidirectionalModel(std::shared_ptr<const SentenceModel> bidirectional) {
  bidirectional_ = bidirectional && bidirectional->isLoaded() && bidirectional->isBidirectional()
                       ? std::move(bidirectional)
                       : nullptr;
  decoder_.setBidirectionalModel(bidirectional_);
  refiner_->setBidirectionalModel(bidirectional_);
  walk();
}

bool ZhuyinComposer::refine() {
  if (!refinePending()) return false;
  std::string before = text();
  Lattice lattice = walkLattice();
  lattice.keepMemo = lattice.refining = true;
  DecodeResult result = refiner_->decode(lattice);
  decoder_.keepRefined(lattice, result);
  show(std::move(result));
  refined_ = true;
  return text() != before;
}

namespace {

// The lattice of a rerank in the background, with the grid nodes whose unigrams it points into.
struct RefineSnapshot {
  Lattice lattice;
  std::vector<std::shared_ptr<const void>> owners;
};

}  // namespace

IComposer::RefineJob ZhuyinComposer::refineJob() {
  if (!refinePending()) return {};
  auto snapshot = std::make_shared<RefineSnapshot>();
  snapshot->lattice = walkLattice();
  snapshot->lattice.keepMemo = snapshot->lattice.refining = true;
  for (const LatticeNode& node : snapshot->lattice.nodes) {
    if (std::shared_ptr<const void> owner = node.unigramOwner.lock()) snapshot->owners.push_back(std::move(owner));
  }
  std::shared_ptr<const Lattice> lattice(snapshot, &snapshot->lattice);
  return [this, refiner = refiner_, lattice, revision = revision_](const CancelToken& cancel) -> std::function<bool()> {
    // On the job's thread only the lattice and refiner_ are read, which the composer's thread uses only under its lock.
    return [this, revision, lattice, result = refiner->decode(*lattice, &cancel)]() mutable {
      if (revision != revision_) return false;
      std::string before = text();
      decoder_.keepRefined(*lattice, result);
      show(std::move(result));
      refined_ = true;
      return text() != before;
    };
  };
}

void ZhuyinComposer::setUserChoices(std::shared_ptr<UserChoices> userChoices) {
  userChoices_ = std::move(userChoices);
  static_cast<ZhuyinModel&>(*dictionary_).setUserChoices(userChoices_);
  decoder_.setUserChoices(userChoices_);
  refiner_->setUserChoices(userChoices_);
  if (abbrevDecoder_) abbrevDecoder_->setUserChoices(userChoices_);
  walk();
}

void ZhuyinComposer::clear() {
  recentSinglePicks_.clear();
  undoableChoices_.clear();
  endReading();
  leadingCapital_ = 0;
  runnerUps_.clear();
  mixedPunctReadings_.clear();
  grid_.clear();
  typed_.clear();
  meta_.clear();
  segments_.clear();
  segmentWords_.clear();
  sentenceAlternatives_.clear();
  refined_ = false;
  revision_++;
  fallback_.reset();
  fallbackWords_.reset();
  auto& model = static_cast<ZhuyinModel&>(*dictionary_);
  model.clearMixedDisplays();
  if (scratch_) {
    model.forgetMacros();  // a date or time they give is looked up anew
  } else {
    model.clearLookups();
  }
  if (!FileReads::kComposersKeepPages && !scratch_) {
    if (chars_) chars_->releasePages();
    if (sentences_) sentences_->releaseComposedPages();
    if (bidirectional_) bidirectional_->releaseComposedPages();
  }
  // A running job owns its decoder until it exits. Never take its decode lock here.
  if (refiner_.use_count() > 1) refiner_ = decoder_.newRefiner();
  else refiner_->clearMemory();
  if (scratch_) {
    decoder_.clearMemory();
    if (abbrevDecoder_) abbrevDecoder_->clearMemory();
  } else {
    if (abbrevDecoder_) abbrevDecoder_->clearMemory();
    releaseMemory();
  }
}

void ZhuyinComposer::walk() {
  if (deferWalks_) {
    walkDeferred_ = true;
    return;
  }
#ifndef _WIN32
  // On Windows VirtualUnlock walks 18 MB of page tables in kernel mode on every walk(); clear() still releases pages when idle.
  if (lm_ && !FileReads::kComposersKeepPages && !scratch_) lm_->releasePages();
#endif
  if (grid_.length() == 0) static_cast<ZhuyinModel&>(*dictionary_).forgetMacros();
  show(decoder_.decode(walkLattice()));
  refined_ = false;
}

Lattice ZhuyinComposer::walkLattice() const {
  Lattice lattice = gridLattice(/*liftOverrides=*/true);
  lattice.allowPickExtension = true;
  lattice.allowSandhi = true;
  lattice.markDoubtful = true;
  lattice.softSingleToneless = true;
  lattice.isRomanized = false;
  lattice.readingShown = readingShown_ && !rerankOpen_;
  lattice.keepMemo = keepMemo_;
  bool hasAlt = false;
  for (size_t i = 0; i < grid_.length() && i < meta_.size(); ++i) {
    if (!meta_[i].altReading.empty() && !meta_[i].locked && !meta_[i].isMixed) {
      hasAlt = true;
      break;
    }
  }
  if (!hasAlt) return lattice;
  const auto& readings = grid_.readings();
  const auto& spans = grid_.spans();
  auto slotOverridden = [&](size_t idx) {
    const auto node = spans[idx].nodeOf(1);
    return node && node->isOverridden();
  };
  for (size_t i = 0; i < grid_.length() && i < meta_.size(); ++i) {
    if (meta_[i].altReading.empty() || meta_[i].locked || meta_[i].isMixed) continue;
    if (slotOverridden(i) || (!readings[i].empty() && readings[i][0] == '_')) continue;
    auto unigrams1 = dictionary_->getUnigrams(meta_[i].altReading);
    if (!unigrams1.empty()) {
      LatticeNode ln;
      ln.start = i;
      ln.length = 1;
      ln.unitCount = 1;
      ln.reading = meta_[i].altReading;
      ln.extraPenalty = -meta_[i].altPenalty;
      ln.unigramsOwned = std::move(unigrams1);
      lattice.nodes.push_back(std::move(ln));
    }
    const size_t minStart = i > 3 ? i - 3 : 0;
    for (size_t s = minStart; s <= i; ++s) {
      const size_t maxEnd = std::min(grid_.length(), s + 4);
      for (size_t e = std::max(i + 1, s + 2); e <= maxEnd; ++e) {
        if (const auto existing = spans[s].nodeOf(e - s); existing && existing->isOverridden()) continue;
        bool ok = true;
        std::string spanReading;
        for (size_t k = s; k < e; ++k) {
          if (k >= meta_.size() || meta_[k].locked || meta_[k].isMixed || slotOverridden(k) ||
              readings[k].empty() || readings[k][0] == '_') {
            ok = false;
            break;
          }
          if (k > s) spanReading += kSeparator;
          spanReading += (k == i) ? meta_[i].altReading : readings[k];
        }
        if (!ok || !dictionary_->hasUnigrams(spanReading)) continue;
        auto unigrams = dictionary_->getUnigrams(spanReading);
        if (unigrams.empty()) continue;
        LatticeNode ln;
        ln.start = s;
        ln.length = e - s;
        ln.unitCount = e - s;
        ln.reading = std::move(spanReading);
        ln.extraPenalty = -meta_[i].altPenalty;
        ln.unigramsOwned = std::move(unigrams);
        lattice.nodes.push_back(std::move(ln));
      }
    }
  }
  std::stable_sort(lattice.nodes.begin(), lattice.nodes.end(), [](const LatticeNode& a, const LatticeNode& b) {
    return a.start != b.start ? a.start < b.start : a.length < b.length;
  });
  return lattice;
}

void ZhuyinComposer::show(DecodeResult res) {
  revision_++;
  segments_ = std::move(res.segments);
  for (Segment& seg : segments_) {
    if (IsMixedReading(seg.reading)) seg.doubtful = false;
  }
  segmentWords_ = std::move(res.segmentWords);
  sentenceAlternatives_ = std::move(res.sentenceAlternatives);
}

std::optional<Segment> ZhuyinComposer::segmentFrom(size_t start) const {
  for (const Segment& segment : segments_) {
    if (start < segment.start || start >= segment.start + segment.length) continue;
    if (start == segment.start) return segment;
    std::string reading = segment.reading;
    for (size_t skip = start - segment.start; skip > 0; skip--) {
      reading.erase(0, reading.find(grid_.readingSeparator()) + grid_.readingSeparator().size());
    }
    return Segment{"", reading, start, segment.start + segment.length - start, false};
  }
  return std::nullopt;
}

GridComposer::Choices ZhuyinComposer::choices(const Segment& segment, bool fromEnd) {
  Choices found;
  auto add = [&](size_t from, size_t to, const Candidate* skip) {
    std::string typed = readingsBetween(from, to);
    std::vector<ReadingGrid::Candidate> own;
    for (const ReadingGrid::Candidate& candidate : grid_.candidatesAt(from)) {
      if (candidate.reading != typed) continue;
      if (skip && candidate.reading == skip->reading && candidate.value == skip->value) continue;
      own.push_back(candidate);
    }
    std::vector<ptrdiff_t> ranks(own.size(), 0);
    for (size_t i = 0; i < segments_.size(); i++) {
      if (segments_[i].start != from || segments_[i].start + segments_[i].length != to) continue;
      (refined_ ? *refiner_ : decoder_).rankSegmentFollowing(i, segmentWords_[i]);
      const std::vector<std::string>& order = segmentWords_[i];
      for (size_t k = 0; k < own.size(); k++) ranks[k] = std::find(order.begin(), order.end(), own[k].value) - order.begin();
    }
    std::vector<size_t> byRank(own.size());
    for (size_t k = 0; k < own.size(); k++) byRank[k] = k;
    std::stable_sort(byRank.begin(), byRank.end(), [&](size_t a, size_t b) { return ranks[a] < ranks[b]; });
    for (size_t k = 0; k < byRank.size(); k++) found.emplace_back(from, own[byRank[k]]);
  };
  size_t end = segment.start + segment.length;
  auto injectSentenceAlternatives = [&] {
    if (sentenceAlternatives_.empty() || found.empty()) return;
    std::vector<std::pair<size_t, ReadingGrid::Candidate>> promoted;
    std::vector<bool> taken(found.size(), false);
    for (const SentenceAlternative& alt : sentenceAlternatives_) {
      bool matchesAnchor = fromEnd ? (alt.start + alt.length == end) : (alt.start == segment.start);
      if (!matchesAnchor || alt.text == segment.text) continue;
      size_t matchIdx = found.size();
      for (size_t i = 0; i < found.size(); i++) {
        if (found[i].first == alt.start && found[i].second.value == alt.text) {
          matchIdx = i;
          break;
        }
      }
      if (matchIdx == 0) continue;
      if (matchIdx < found.size()) {
        if (!taken[matchIdx]) {
          taken[matchIdx] = true;
          promoted.emplace_back(found[matchIdx].first, found[matchIdx].second);
        }
      } else {
        promoted.emplace_back(alt.start, ReadingGrid::Candidate(alt.reading, alt.text, alt.text));
      }
    }
    if (promoted.empty()) return;
    std::vector<std::pair<size_t, ReadingGrid::Candidate>> reordered;
    reordered.reserve(found.size() + promoted.size());
    reordered.emplace_back(found[0].first, found[0].second);
    for (const auto& item : promoted) reordered.emplace_back(item.first, item.second);
    for (size_t i = 1; i < found.size(); i++) {
      if (!taken[i]) reordered.emplace_back(found[i].first, found[i].second);
    }
    found.swap(reordered);
  };
  addSpanChoices(segment, fromEnd, found, add);
  if (!segment.reading.empty() && segment.reading[0] != '_' &&
      segment.start + segment.length <= grid_.length() &&
      segment.reading != readingsBetween(segment.start, segment.start + segment.length)) {
    std::vector<std::pair<size_t, ReadingGrid::Candidate>> altFound;
    auto altUnigrams = dictionary_->getUnigrams(segment.reading);
    for (const auto& u : altUnigrams) {
      if (u.value() == segment.text) {
        altFound.emplace_back(segment.start, ReadingGrid::Candidate(segment.reading, u.value(), u.rawValue()));
        break;
      }
    }
    for (const auto& u : altUnigrams) {
      if (u.value() != segment.text) {
        altFound.emplace_back(segment.start, ReadingGrid::Candidate(segment.reading, u.value(), u.rawValue()));
      }
    }
    for (auto& existing : found) {
      bool dup = std::any_of(altFound.begin(), altFound.end(), [&](const auto& a) {
        return a.first == existing.first && a.second.value == existing.second.value;
      });
      if (!dup) altFound.push_back(std::move(existing));
    }
    found.swap(altFound);
  }
  injectSentenceAlternatives();
  return found;
}

void ZhuyinComposer::replaceReadings(size_t start, size_t length, const std::string& reading) {
  size_t cursor = grid_.cursor();
  grid_.setCursor(start + length);
  for (size_t i = 0; i < length; i++) deleteReadingBeforeCursor();
  size_t before = grid_.length();
  const std::string& separator = grid_.readingSeparator();
  for (size_t from = 0;;) {
    size_t to = reading.find(separator, from);
    insertReading(reading.substr(from, to - from));
    if (to == std::string::npos) break;
    from = to + separator.size();
  }
  if (cursor >= start + length) cursor = cursor - length + (grid_.length() - before);
  grid_.setCursor(std::min(cursor, grid_.length()));
}

// A rejected tone key can disappear from the parsed run before a dot is typed.
// Only repair a whole, unedited domain on explicit Down, never a partial range.
void ZhuyinComposer::restoreDomainKeys(const std::string& keys) {
  for (auto& offer : runnerUps_) {
    auto& slot = offer.mixed;
    if (!offer.domain || offer.slotStart || slot.hasLeadingCapital || keys.size() <= slot.rawKeys.size() ||
        keys.size() > kMaxDomainLength || DomainOf(keys) == DomainEnding::kNone) continue;
    size_t matched = 0;
    for (char key : keys) {
      if (matched < slot.rawKeys.size() && key == slot.rawKeys[matched]) ++matched;
    }
    if (matched != slot.rawKeys.size()) continue;
    slot.rawKeys = keys;
    slot.alternatives.clear();
    applyMixedAlternatives(slot, 0);
  }
}

std::string ZhuyinComposer::domainOffer(size_t start) const {
  for (const auto& offer : runnerUps_) {
    const size_t end = offer.slotStart + offer.slotCount + (offer.includesOpen && readingShown_ ? 1 : 0);
    if (offer.domain && start >= offer.slotStart && end == cursor()) return offer.mixed.candidateDisplay;
  }
  return {};
}

std::vector<std::string> ZhuyinComposer::candidates(const Segment& segment, bool fromEnd) {
  std::vector<std::string> values;
  std::unordered_set<std::string> seen;
  if (segment.length == 1 && segment.start < meta_.size() && meta_[segment.start].isMixed) {
    const MixedSlot& mixed = meta_[segment.start].mixed;
    for (const std::string& alt : mixed.alternatives) {
      if (seen.insert(alt).second) values.push_back(alt);
    }
    if (seen.insert(mixed.candidateDisplay).second) values.insert(values.begin(), mixed.candidateDisplay);
    for (const std::string& zh : zhuyinFallbackCandidates(ReplaceSoftSpaces(mixed.rawKeys), !mixed.pureEnglish)) {
      if (seen.insert(zh).second) values.push_back(zh);
    }
  } else if (segment.length) {
    for (const auto& [at, candidate] : choices(segment, fromEnd)) {
      if (seen.insert(candidate.value).second) values.push_back(candidate.value);
    }
  }
  for (const RunnerUpOffer& ru : runnerUps_) {
    size_t ruEnd = ru.slotStart + ru.slotCount + (ru.includesOpen && readingShown_ ? 1 : 0);
    if (segment.start >= ru.slotStart && segment.start + segment.length == ruEnd) {
      if (seen.insert(ru.mixed.candidateDisplay).second) {
        // The number or digit-punctuation run whose keys spell a word with its tone (284 is 大, 1/4 is 蹦) comes after that word's homophones.
        bool last = !ru.includesOpen &&
                    std::all_of(ru.mixed.rawKeys.begin(), ru.mixed.rawKeys.end(),
                                [this](char c) { return isLiteralRunKey(c); });
        values.insert(last ? values.end() : values.begin() + static_cast<ptrdiff_t>(std::min<size_t>(1, values.size())),
                      ru.mixed.candidateDisplay);
      }
    }
  }
  for (size_t at = segment.start; at < segment.start + segment.length; at++) {
    if (auto offer = numberOffer(at); offer && seen.insert(offer->first + offer->second.value).second) {
      values.push_back(offer->first + offer->second.value);
    }
  }
  return values;
}

std::optional<std::pair<std::string, std::string>> ZhuyinComposer::wordIn(size_t from, size_t to) const {
  if (!spellsWords(from, to)) return std::nullopt;
  std::string word, reading;
  for (const Segment& segment : segments_) {
    if (segment.start + segment.length <= from || segment.start >= to) continue;
    const std::string typed = readingsBetween(segment.start, segment.start + segment.length);
    std::string own = ownReading(typed, segment.text);
    if (own.empty()) return std::nullopt;
    if (fuzzy_) {
      auto words = lm_->getUnigrams(own);
      if (std::none_of(words.begin(), words.end(), [&](const auto& unigram) { return unigram.value() == segment.text; })) {
        return std::nullopt;
      }
    }
    if (!appendPart(segment, own, from, to, word, reading)) return std::nullopt;
  }
  return std::make_pair(word, reading);
}

std::string ZhuyinComposer::ownReading(const std::string& reading, const std::string& word,
                                       std::vector<std::string>*) const {
  if (reading.find(kAnyTone) == std::string::npos) return reading;
  auto& dictionary = static_cast<ZhuyinModel&>(*dictionary_);
  const auto& matches = dictionary.matches(reading);
  for (size_t i = 0; i < matches.words.size(); ++i) {
    if (matches.words[i].value() == word) return matches.readings[i];
  }
  return "";
}

std::string ZhuyinComposer::readingOf(const Segment& segment, const std::string& value, bool fromEnd) {
  for (const auto& [start, candidate] : choices(segment, fromEnd)) {
    if (candidate.value != value) continue;
    if (fuzzy_) {
      auto own = lm_->getUnigrams(candidate.reading);
      if (std::none_of(own.begin(), own.end(), [&](const auto& unigram) { return unigram.value() == value; })) return "";
    }
    return candidate.reading;
  }
  return "";
}

void ZhuyinComposer::reloadWords() {
  decoder_.forgetRefined();
  fallback_.reset();
  fallbackWords_.reset();
  std::vector<std::string> readings = grid_.readings();
  size_t cursor = grid_.cursor();
  auto model = std::make_shared<ZhuyinModel>(lm_, abbreviated_, fuzzy_);
  model->setUserChoices(userChoices_);
  model->copyMixedDisplaysFrom(static_cast<const ZhuyinModel&>(*dictionary_));
  dictionary_ = std::move(model);
  grid_ = ReadingGrid(dictionary_);
  std::vector<std::string> typed = std::move(typed_);
  std::vector<SlotMeta> metas = std::move(meta_);
  typed_.clear();
  meta_.clear();
  size_t kept = 0;
  for (size_t i = 0; i < readings.size(); i++) {
    SlotMeta m = i < metas.size() ? std::move(metas[i]) : SlotMeta{};
    bool lockedMixed = m.locked && m.isMixed;
    std::string display = m.mixed.display;
    if (insertReading(readings[i], typed[i], std::move(m))) {
      if (lockedMixed) {
        grid_.overrideCandidate(i, ReadingGrid::Candidate(readings[i], display, display));
      }
      if (i < cursor) kept++;
    }
  }
  grid_.setCursor(kept);
  walk();
}

bool ZhuyinComposer::forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd) {
  fallbackWords_.reset();
  if (!userChoices_) return false;
  if (segment.length == 1 && segment.start < meta_.size() && meta_[segment.start].isMixed) {
    MixedSlot& mixed = meta_[segment.start].mixed;
    std::string keys = ReplaceSoftSpaces(mixed.rawKeys);
    if (mixed.hasLeadingCapital && leadingCapital_) keys = std::string(1, leadingCapital_) + keys;
    std::string reading = "latin:" + LowercaseAscii(keys);
    if (!userChoices_->forget(reading, value)) return false;
    bool inActiveTail = !mixed.locked && grid_.cursor() > segment.start && reading_.isEmpty() && pendingKeys_.empty() &&
                        std::none_of(meta_.begin() + static_cast<std::ptrdiff_t>(segment.start),
                                     meta_.begin() + static_cast<std::ptrdiff_t>(grid_.cursor()),
                                     [](const SlotMeta& m) { return m.locked || m.rawKeys.empty(); });
    if (inActiveTail) {
      reparseActiveRun(/*forceWalk=*/true);
      return true;
    }
    if (mixed.pureEnglish) {
      char cap = (mixed.hasLeadingCapital && segment.start == 0) ? leadingCapital_ : 0;
      if (auto def = englishOf(ReplaceSoftSpaces(mixed.rawKeys), cap)) {
        auto it = std::find(mixed.alternatives.begin(), mixed.alternatives.end(), *def);
        if (it != mixed.alternatives.end()) std::rotate(mixed.alternatives.begin(), it, it + 1);
      }
      applyMixedAlternatives(mixed, cap);
      static_cast<ZhuyinModel&>(*dictionary_).setMixedDisplay(grid_.readings()[segment.start], mixed.display);
    }
    reloadWords();
    return true;
  }
  return forgetChoice(segment, value, fromEnd);
}

bool ZhuyinComposer::canCorrect(size_t at) const {
  return at < meta_.size() && !meta_[at].locked && !meta_[at].isMixed && !meta_[at].rawKeys.empty() && !isLiteralRunSlot(at + 1) &&
         reading_.isEmpty() && pendingKeys_.empty();
}

std::vector<ZhuyinComposer::Correction> ZhuyinComposer::corrections(size_t at) const {
  std::vector<Correction> result;
  if (!canCorrect(at)) return result;
  const auto* layout = reading_.keyboardLayout();
  const auto original = grid_.readings()[at];
  auto base = original;
  if (base.ends_with('*')) base.pop_back();
  auto bare = std::string(Reading::StripTone(base));
  auto encode = [&](const std::string& r) {
    return layout->keySequenceFromSyllable(BopomofoSyllable::FromComposedString(r));
  };
  const auto keys = encode(base);
  if (keys.empty() || keys.size() > 5) return result;
  std::unordered_set<std::string> seen{original};
  // At most 5 keys, 6 insertion points × 45 physical keys plus deletions, neighbours and tones.
  constexpr size_t kMaxCorrectionReadings = 32;
  size_t budget = 336, accepted = 0;
  uint32_t previous = UINT32_MAX;
  if (bigram_ && at && canCorrect(at - 1)) {
    for (const auto& seg : segments_)
      if (seg.start + seg.length == at) previous = bigram_->id(seg.text).value_or(UINT32_MAX);
  }
  auto offer = [&](const std::string& seq, bool tone) {
    if (!budget || accepted >= kMaxCorrectionReadings || seq.empty()) return;
    --budget;
    auto syl = layout->syllableFromKeySequence(seq);
    if (syl.isEmpty() || layout->keySequenceFromSyllable(syl) != seq) return;
    auto r = syl.composedString();
    if (Reading::StripTone(r).empty() || !seen.insert(r).second) return;
    auto words = lm_->getUnigrams(r);
    if (words.empty()) return;
    ++accepted;
    // Reward words attested alongside the unchanged neighbour, without a sentence walk.
    std::unordered_set<std::string> contextual;
    for (int direction : {-1, 1}) {
      if (direction < 0 && !at) continue;
      size_t n = direction < 0 ? at - 1 : at + 1;
      if (!canCorrect(n)) continue;
      const auto& other = grid_.readings()[n];
      auto pair = n < at ? other + "-" + r : r + "-" + other;
      auto adjacent = wordIn(n, n + 1);
      if (!adjacent || adjacent->first.empty()) continue;
      for (const auto& u : lm_->getUnigrams(pair)) {
        const auto& w = u.value();
        const auto& a = adjacent->first;
        if (n < at && w.starts_with(a)) contextual.insert(w.substr(a.size()));
        if (n > at && w.ends_with(a)) contextual.insert(w.substr(0, w.size() - a.size()));
      }
    }
    size_t first = result.size();
    std::unordered_set<std::string> values;
    for (const auto& u : words) {
      auto points = CharModel::CodePoints(u.value());
      if (points.size() != 1 || !CharModel::IsHan(points.front()) || !values.insert(u.value()).second) continue;
      double score = previous == UINT32_MAX ? u.score() :
          decoder_.wordScore(UINT32_MAX, previous, bigram_->id(u.value()).value_or(UINT32_MAX), u.score());
      result.push_back({at, original, r, seq + (syl.hasToneMarker() ? "" : " "), u.value(), u.rawValue(),
                        score + (tone ? 1.0 : 0.0) + (contextual.contains(u.value()) ? 3.0 : 0.0), revision_, cursor()});
      if (values.size() == 32) break;
    }
    if (result.size() > first + 3) {
      std::stable_sort(result.begin() + first, result.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
      result.resize(first + 3);
    }
  };
  for (auto tone : {"", "ˊ", "ˇ", "ˋ", "˙"}) offer(encode(bare + tone), true);
  // Physical US key positions, independent of the symbols assigned by the active layout.
  constexpr std::string_view rows[] = {"1234567890-=", "qwertyuiop[]", "asdfghjkl;'", "zxcvbnm,./"};
  constexpr int offsets[] = {0, 1, 2, 4};
  for (size_t i = 0; i < keys.size(); ++i) {
    offer(std::string(keys).erase(i, 1), false);
    for (int y = 0; y < 4; ++y) {
      auto x = rows[y].find(keys[i]);
      if (x == std::string_view::npos) continue;
      for (int row = std::max(0, y - 1); row <= std::min(3, y + 1); ++row) {
        for (int col = 0; col < static_cast<int>(rows[row].size()); ++col) {
          if (rows[row][col] != keys[i] && std::abs(4 * (static_cast<int>(x) - col) + offsets[y] - offsets[row]) <= 4)
            offer(std::string(keys).replace(i, 1, 1, rows[row][col]), false);
        }
      }
    }
  }
  // Interleave physical rows so a busy initial cannot exhaust the cap before the bottom row.
  for (size_t col = 0; col < rows[0].size() && accepted < kMaxCorrectionReadings; ++col)
    for (auto row : rows)
      if (col < row.size())
        for (size_t i = 0; i <= keys.size(); ++i) offer(std::string(keys).insert(i, 1, row[col]), false);
  std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.score > b.score; });
  if (result.size() > 48) result.resize(48);
  return result;
}

bool ZhuyinComposer::correct(const Correction& item) {
  if (item.revision != revision_ || item.cursor != cursor()) return false;
  for (const auto& c : corrections(item.at)) {
    if (c.original != item.original || c.reading != item.reading || c.word != item.word) continue;
    auto old = wordIn(c.at, c.at + 1);
    Segment segment{old ? old->first : "", c.original, c.at, 1, false};
    fallbackWords_.reset();
    return applyChoice(c.at, Candidate(c.reading, c.word, c.raw), segment, c.keys);
  }
  return false;
}

bool ZhuyinComposer::choose(const Segment& segment, const std::string& value, bool fromEnd) {
  fallbackWords_.reset();  // a pick teaches the user model, which the fallback's words follow
  auto insertLockedMixed = [&](size_t at, size_t eraseCount, MixedSlot mixed) {
    auto& model = static_cast<ZhuyinModel&>(*dictionary_);
    grid_.setCursor(at + eraseCount);
    for (size_t i = 0; i < eraseCount; i++) deleteReadingBeforeCursor();
    if (std::all_of(mixed.rawKeys.begin(), mixed.rawKeys.end(),
                    [this](char c) { return isLiteralRunKey(c); })) {
      for (char ch : mixed.rawKeys) insertLiteralKey(ch, /*kept=*/true);
      runnerUps_.clear();
      walk();
      return;
    }
    std::string key = kMixedPrefix + std::to_string(nextMixedId_++);
    mixed.locked = true;
    std::string display = mixed.display;
    model.setMixedDisplay(key, display);
    SlotMeta slot{mixed.rawKeys, true, false, true, true, std::move(mixed)};
    insertReading(key, "", std::move(slot));
    grid_.overrideCandidate(at, ReadingGrid::Candidate(key, display, display));
    grid_.setCursor(at + 1);
    runnerUps_.clear();
    walk();
  };
  // A runner-up English/mixed offer ending with the segment (我們 -> ja, example歐此 -> example.shop).
  auto chooseRunnerUp = [&] {
    for (const RunnerUpOffer& ru : runnerUps_) {
      size_t ruEnd = ru.slotStart + ru.slotCount + (ru.includesOpen && readingShown_ ? 1 : 0);
      if (segment.start >= ru.slotStart && segment.start + segment.length == ruEnd &&
          value == ru.mixed.candidateDisplay) {
        size_t gridLenBefore = grid_.length();
        bool hadShown = readingShown_;
        size_t totalToErase = ruEnd - ru.slotStart;
        hideReading();
        endReading();
        size_t eraseCount = (hadShown && ruEnd == gridLenBefore && totalToErase > 0) ? totalToErase - 1 : totalToErase;
        insertLockedMixed(ru.slotStart, eraseCount, ru.mixed);
        return true;
      }
    }
    return false;
  };

  if (segment.length == 1 && segment.start < meta_.size() && meta_[segment.start].isMixed) {
    MixedSlot slot = meta_[segment.start].mixed;
    // Subcase 1a: merge with previous space-closed Zhuyin word (e.g. 因 + next -> up next).
    if (!slot.mergePrevWord.empty() && value == slot.mergePrevWord && segment.start > 0) {
      MixedSlot merged;
      merged.rawKeys = meta_[segment.start - 1].rawKeys + slot.rawKeys;
      merged.candidateDisplay = value;
      merged.display = value;
      merged.alternatives = {value};
      merged.pureEnglish = true;
      insertLockedMixed(segment.start - 1, 2, std::move(merged));
      return true;
    }
    // Subcase 1b: split multi-word English whose first word is also a space-closed Zhuyin syllable (up next -> 因 + next).
    if (!slot.splitSecondWord.empty() && value == slot.splitFirstWord + slot.splitSecondWord) {
      std::string firstReading = decodeSyllableReading(slot.splitFirstKeys);
      if (!firstReading.empty()) {
        grid_.setCursor(segment.start + 1);
        deleteReadingBeforeCursor();
        insertReading(firstReading, "", SlotMeta{slot.splitFirstKeys, true, false, true, false, {}});
        grid_.overrideCandidate(segment.start, ReadingGrid::Candidate(firstReading, slot.splitFirstWord, slot.splitFirstWord));
        MixedSlot tail;
        tail.rawKeys = slot.rawKeys.size() > slot.splitFirstKeys.size()
                           ? slot.rawKeys.substr(slot.splitFirstKeys.size())
                           : slot.rawKeys;
        tail.candidateDisplay = slot.splitSecondWord;
        tail.display = slot.splitSecondWord;
        tail.alternatives = {slot.splitSecondWord};
        tail.pureEnglish = true;
        insertLockedMixed(segment.start + 1, 0, std::move(tail));
        return true;
      }
    }
    // Subcase 1c: pick an alternative form (or confirm the winning English/mixed candidate).
    auto altIt = std::find(slot.alternatives.begin(), slot.alternatives.end(), value);
    if (altIt != slot.alternatives.end() || value == slot.candidateDisplay) {
      recordMixedChoice(slot, value);
      slot.candidateDisplay = value;
      slot.display = (slot.hasLeadingCapital && value.size() > 1) ? value.substr(1) : value;
      insertLockedMixed(segment.start, 1, std::move(slot));
      return true;
    }
    if (chooseRunnerUp()) return true;
    // Subcase 1d: fall back to Zhuyin decoding of the raw keys (e.g. CP值 -> 很直).
    ZhuyinComposer temp(lm_, bigram_, userModel_, LatticeDecoder::kContextWeight, LatticeDecoder::kTrigramWeight,
                        chars_, LatticeDecoder::kCharWeight, nullptr, abbreviated_, omitTones_, fuzzy_,
                        reading_.keyboardLayout());
    std::string raw = ReplaceSoftSpaces(slot.rawKeys);
    bool ok = !raw.empty();
    for (char c : raw) {
      auto kr = (c == ' ') ? temp.completeWithFirstTone() : temp.typeReadingKey(c);
      if (kr == KeyResult::kInvalid) {
        ok = false;
        break;
      }
    }
    if (ok) {
      temp.endOpenSyllable();
      if (!temp.hasPendingReading() && !temp.grid_.readings().empty()) {
        grid_.setCursor(segment.start + 1);
        deleteReadingBeforeCursor();
        size_t inserted = temp.grid_.readings().size();
        for (size_t i = 0; i < inserted; i++) {
          SlotMeta m = i < temp.meta_.size() ? temp.meta_[i] : SlotMeta{};
          m.locked = true;
          insertReading(temp.grid_.readings()[i], i < temp.typed_.size() ? temp.typed_[i] : "", std::move(m));
        }
        if (value == temp.text()) {
          for (const Segment& seg : temp.segments_) {
            grid_.overrideCandidate(segment.start + seg.start, ReadingGrid::Candidate(seg.reading, seg.text, seg.text));
          }
        } else {
          bool overridden = false;
          for (size_t pos = segment.start; pos < segment.start + inserted && !overridden; pos++) {
            for (const ReadingGrid::Candidate& cand : grid_.candidatesAt(pos)) {
              if (cand.value == value) {
                overridden = grid_.overrideCandidate(pos, cand,
                                                     ReadingGrid::Node::OverrideType::kOverrideValueWithHighScore);
                break;
              }
            }
          }
        }
        grid_.setCursor(segment.start + inserted);
        runnerUps_.clear();
        walk();
        return true;
      }
    }
    return false;
  }

  // Case 2: a runner-up on a winning Zhuyin segment.
  if (chooseRunnerUp()) return true;
  for (size_t at = segment.start; at < segment.start + segment.length; at++) {
    auto offer = numberOffer(at);
    if (!offer || value != offer->first + offer->second.value) continue;
    const auto& [number, word] = *offer;
    std::string rest = meta_[at].rawKeys.substr(number.size());
    std::string reading;
    for (char digit : number) reading += kLiteral + std::string(1, digit) + kSeparator;
    replaceReadings(at, 1, reading + word.reading);
    for (char digit : number) meta_[at++] = SlotMeta{std::string(1, digit), true, /*overwritten=*/true, false, false, {}};
    meta_[at] = SlotMeta{rest, true, false, /*locked=*/true, false, {}};
    grid_.overrideCandidate(at, word);
    recentSinglePicks_.clear();
    undoableChoices_.clear();
    endReading();
    runnerUps_.clear();
    walk();
    return true;
  }

  for (const auto& [start, candidate] : choices(segment, fromEnd)) {
    if (candidate.value != value) continue;
    return applyChoice(start, candidate, segment);
  }
  return false;
}

bool ZhuyinComposer::applyChoice(size_t start, const Candidate& candidate, const Segment& segment,
                                 const std::string& correctedKeys) {
  const auto& value = candidate.value;
  auto displaced = segment.text;
  size_t length = SyllableCount(candidate.reading);
  std::string typed = grid_.readings()[start];
  for (size_t i = start + 1; i < start + length; i++) typed += grid_.readingSeparator() + grid_.readings()[i];
  Choice undo{start, length, {}, {}, {}};
  for (size_t i = start; i < start + length; i++) {
    undo.readings.push_back(grid_.readings()[i]);
    undo.letters.push_back(typedLetters(i));
    undo.metas.push_back(i < meta_.size() ? meta_[i] : SlotMeta{});
  }
  if (!correctedKeys.empty()) undo.correctedReading = candidate.reading;
  if (typed != candidate.reading) {
    replaceReadings(start, length, candidate.reading);
    for (size_t i = 0; i < length && i < undo.metas.size() && start + i < meta_.size(); i++) {
      meta_[start + i].rawKeys = correctedKeys.empty() ? undo.metas[i].rawKeys : correctedKeys;
      meta_[start + i].toned = true;
      meta_[start + i].overwritten = correctedKeys.empty() && undo.metas[i].overwritten;
    }
  }
  if (grid_.overrideCandidate(start, candidate)) {
    for (size_t i = start; i < start + length && i < meta_.size(); i++) meta_[i].locked = true;
    undoableChoices_.push_back(std::move(undo));
    endReading();
    runnerUps_.clear();
    walk();
    if (candidate.reading[0] == '_' || IsMacro(candidate.rawValue)) {
      recentSinglePicks_.clear();
      return true;
    }
    bool isDefaultPick = (start == segment.start && length == segment.length && value == displaced);
    if (correctedKeys.empty() && isDefaultPick) return true;
    learnChoice(start, length, candidate.reading, value, displaced);
    if (userChoices_) {
      if (length == 1 && CharModel::CodePoints(value).size() == 1) {
        if (!recentSinglePicks_.empty() && recentSinglePicks_.back().pos + 1 != start) {
          recentSinglePicks_.clear();
        }
        recentSinglePicks_.push_back({start, candidate.reading, value});
        if (recentSinglePicks_.size() > 4) recentSinglePicks_.erase(recentSinglePicks_.begin());
        if (recentSinglePicks_.size() >= 2) {
          std::string joinedReading, joinedWord;
          for (size_t i = 0; i < recentSinglePicks_.size(); i++) {
            if (i > 0) joinedReading += kSeparator;
            joinedReading += recentSinglePicks_[i].reading;
            joinedWord += recentSinglePicks_[i].word;
          }
          bool strongDict = false;
          for (const auto& u : lm_->getUnigrams(joinedReading)) {
            if (u.score() > -4.5) {
              strongDict = true;
              break;
            }
          }
          userChoices_->learnNewWord(joinedReading, joinedWord, strongDict);
        }
      } else {
        recentSinglePicks_.clear();
      }
    }
    return true;
  }
  if (!correctedKeys.empty()) {
    replaceReadings(start, 1, undo.readings.front());
    meta_[start] = std::move(undo.metas.front());
    typed_[start] = std::move(undo.letters.front());
    walk();
  }
  return false;
}

}  // namespace ProjectKey
