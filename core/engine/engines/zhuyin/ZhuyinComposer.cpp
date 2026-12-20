#include "engines/zhuyin/ZhuyinComposer.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <limits>
#include <unordered_map>
#include <unordered_set>

#include "model/InputMacro.h"
#include "common/FileReads.h"
#include "common/Utf8.h"

namespace ProjectKey {

using Formosa::Gramambular2::LanguageModel;
using Formosa::Gramambular2::ReadingGrid;
using Formosa::Mandarin::BopomofoKeyboardLayout;
using Formosa::Mandarin::BopomofoReadingBuffer;
using Formosa::Mandarin::BopomofoSyllable;

namespace {

constexpr char kSeparator = '-';
constexpr char kLiteral[] = "_literal_";
constexpr char kMixedPrefix[] = "_mixed_";
constexpr char kSoftSpace = '\x1f';
constexpr double kFuzzyPenalty = 1.5;
constexpr size_t kMaxFuzzyReadings = 16;
constexpr size_t kMaxEnglishCache = 512;
constexpr std::pair<std::string_view, std::string_view> kFuzzyInitials[] = {{"ㄓ", "ㄗ"}, {"ㄔ", "ㄘ"}, {"ㄕ", "ㄙ"}};
constexpr std::pair<std::string_view, std::string_view> kFuzzyFinals[] = {{"ㄣ", "ㄥ"}, {"ㄢ", "ㄤ"}};

// A domain typed in mixed input (#68): its period and hyphen are Zhuyin keys, so only these endings make
// one. In Zhuyin typed with tones ㄡ ends a syllable and a tone follows it, never a letter.
constexpr std::string_view kTopLevelDomains[] = {"ai", "app", "biz", "ca", "cc", "cn", "co", "com", "de", "dev",
                                                 "edu", "eu", "fr", "gov", "hk", "info", "io", "jp", "kr", "me",
                                                 "mo", "net", "org", "sg", "tv", "tw", "uk", "us", "xyz"};
// IANA's, these included. A domain ending with one of the others is only offered, as the Zhuyin its keys
// spell stays first.
constexpr std::string_view kAllTopLevelDomains[] = {
#include "engines/zhuyin/TopLevelDomains.inc"
};
// Domain names' own limits, longer than an English word's 32 keys.
constexpr size_t kMaxDomainLength = 253;
constexpr size_t kMaxDomainLabel = 63;

enum class DomainEnding { kNone, kCommon, kOther };

DomainEnding TopLevelDomainOf(std::string_view label) {
  if (std::find(std::begin(kTopLevelDomains), std::end(kTopLevelDomains), label) != std::end(kTopLevelDomains)) {
    return DomainEnding::kCommon;
  }
  bool listed = std::binary_search(std::begin(kAllTopLevelDomains), std::end(kAllTopLevelDomains), label);
  return listed ? DomainEnding::kOther : DomainEnding::kNone;
}

// Labels of letters, digits and inner hyphens, two or more, the last a top-level domain: example.com.tw.
DomainEnding DomainOf(std::string_view text) {
  if (text.size() > kMaxDomainLength) return DomainEnding::kNone;
  size_t labels = 0;
  for (size_t start = 0;; labels++) {
    size_t end = std::min(text.find('.', start), text.size());
    std::string_view label = text.substr(start, end - start);
    if (label.empty() || label.size() > kMaxDomainLabel || label.front() == '-' || label.back() == '-') {
      return DomainEnding::kNone;
    }
    for (char c : label) {
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return DomainEnding::kNone;
    }
    if (end == text.size()) return labels >= 1 ? TopLevelDomainOf(label) : DomainEnding::kNone;
    start = end + 1;
  }
}

int ComponentCount(const BopomofoSyllable& syllable) {
  return !!syllable.consonantComponent() + !!syllable.middleVowelComponent() + !!syllable.vowelComponent() +
         !!syllable.toneMarkerComponent();
}

std::string LowercaseAscii(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

std::string ReplaceSoftSpaces(std::string s) {
  for (char& c : s) {
    if (c == kSoftSpace) c = ' ';
  }
  return s;
}

bool IsMixedReading(std::string_view reading) {
  return reading.starts_with(kMixedPrefix) && reading.find(kSeparator) == std::string_view::npos;
}

bool HasMixedFragment(std::string_view reading) {
  return reading.find(kMixedPrefix) != std::string_view::npos;
}

double Now() {
  return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string_view StripToneMarker(std::string_view syllable) {
  for (std::string_view tone : {"ˊ", "ˇ", "ˋ", "˙"}) {
    if (syllable.ends_with(tone)) return syllable.substr(0, syllable.size() - tone.size());
  }
  return syllable;
}

std::vector<std::string> FuzzySyllables(const std::string& syllable) {
  size_t cut = syllable.size();
  for (const std::string_view tone : {"ˊ", "ˇ", "ˋ", "˙", "*"}) {
    if (syllable.ends_with(tone)) cut -= tone.size();
  }
  std::string tail = syllable.substr(cut);
  std::vector<std::string> alternatives{syllable.substr(0, cut)};
  for (const auto& [a, b] : kFuzzyInitials) {
    for (size_t i = 0, n = alternatives.size(); i < n; i++) {
      std::string_view from = alternatives[i].starts_with(a) ? a : alternatives[i].starts_with(b) ? b : "";
      if (!from.empty()) alternatives.push_back(std::string(from == a ? b : a) + alternatives[i].substr(from.size()));
    }
  }
  for (const auto& [a, b] : kFuzzyFinals) {
    for (size_t i = 0, n = alternatives.size(); i < n; i++) {
      std::string_view from = alternatives[i].ends_with(a) ? a : alternatives[i].ends_with(b) ? b : "";
      if (!from.empty()) {
        alternatives.push_back(alternatives[i].substr(0, alternatives[i].size() - from.size()) + std::string(from == a ? b : a));
      }
    }
  }
  for (std::string& alternative : alternatives) alternative += tail;
  return alternatives;
}

std::vector<std::string> FuzzyReadings(const std::string& reading) {
  std::vector<std::vector<std::string>> syllables;
  size_t count = 1;
  for (size_t start = 0;;) {
    size_t end = reading.find(kSeparator, start);
    syllables.push_back(FuzzySyllables(reading.substr(start, end - start)));
    count *= syllables.back().size();
    if (end == std::string::npos) break;
    start = end + 1;
  }
  if (count == 1 || count > kMaxFuzzyReadings) return {};
  std::vector<std::string> readings{""};
  for (size_t i = 0; i < syllables.size(); i++) {
    std::vector<std::string> next;
    for (const std::string& prefix : readings) {
      for (const std::string& syllable : syllables[i]) next.push_back(i ? prefix + kSeparator + syllable : syllable);
    }
    readings = std::move(next);
  }
  readings.erase(readings.begin());
  return readings;
}

// Pure Zhuyin language-model wrapper supporting toneless (*), abbreviated lone symbols,
// fuzzy sounds (翹舌 / 前後鼻音), and learned new words from UserChoices.
class ZhuyinModel : public LanguageModel {
 public:
  ZhuyinModel(std::shared_ptr<Lexicon> lm, bool abbreviated, bool fuzzy)
      : lm_(std::move(lm)), abbreviated_(abbreviated), fuzzy_(fuzzy) {}

  std::vector<Unigram> getUnigrams(const std::string& reading) override {
    if (HasMixedFragment(reading)) return lookup(reading);
    if (!fuzzy_ || reading.empty() || reading[0] == '_') return lookup(reading);
    auto cached = fuzzyCache_.find(reading);
    if (cached != fuzzyCache_.end()) return cached->second;
    std::vector<Unigram> unigrams = lookup(reading);
    std::unordered_set<std::string> values;
    for (const Unigram& unigram : unigrams) values.insert(unigram.value());
    for (const std::string& variant : FuzzyReadings(reading)) {
      for (const Unigram& unigram : lookup(variant)) {
        if (values.insert(unigram.value()).second) {
          unigrams.emplace_back(unigram.value(), unigram.score() - kFuzzyPenalty, unigram.rawValue());
        }
      }
    }
    std::stable_sort(unigrams.begin(), unigrams.end(), [](const Unigram& a, const Unigram& b) { return a.score() > b.score(); });
    if (fuzzyCache_.size() >= kCacheSize) fuzzyCache_.clear();
    if (std::any_of(unigrams.begin(), unigrams.end(), IsMacro)) macroReadings_.push_back(reading);
    return fuzzyCache_.emplace(reading, std::move(unigrams)).first->second;
  }

  void setUserChoices(std::shared_ptr<UserChoices> choices) {
    userChoices_ = std::move(choices);
    fuzzyCache_.clear();
    clearMatches();
    hasWords_.clear();
  }

  std::vector<Unigram> lookup(const std::string& reading) {
    if (HasMixedFragment(reading)) {
      if (!IsMixedReading(reading)) return {};
      auto it = mixedDisplays_.find(reading);
      return it != mixedDisplays_.end() ? std::vector<Unigram>{Unigram(it->second, 0.0)} : std::vector<Unigram>{};
    }
    if (reading.find(IComposer::kAnyTone) == std::string::npos || reading[0] == '_') {
      std::vector<Unigram> unigrams = lm_->getUnigrams(reading);
      if (userChoices_ && !reading.empty() && reading[0] != '_') {
        constexpr double kLearnedNewWordScore = -1.0;
        std::vector<std::string> learnedWords = userChoices_->newWordsFor(reading);
        for (auto it = learnedWords.rbegin(); it != learnedWords.rend(); ++it) {
          bool exists = std::any_of(unigrams.begin(), unigrams.end(), [&](const Unigram& u) { return u.value() == *it; });
          if (!exists) unigrams.emplace(unigrams.begin(), *it, kLearnedNewWordScore);
        }
      }
      return unigrams;
    }
    return matches(reading).words;
  }

  // The grid needs the distinct words. Learning needs the first matching
  // reading for each word. Keep those together in the same score order.
  struct MatchesByWord {
    std::vector<Unigram> words;
    std::vector<std::string> readings;
  };

  const MatchesByWord& matches(const std::string& reading) {
    auto cached = matchCache_.find(reading);
    if (cached != matchCache_.end()) return cached->second;
    std::vector<Typed> typed;
    for (size_t start = 0;;) {
      size_t end = reading.find(kSeparator, start);
      typed.push_back(Typed::Of(reading.substr(start, end - start), abbreviated_));
      if (end == std::string::npos) break;
      start = end + 1;
    }
    std::vector<std::pair<std::string, Unigram>> found;
    const std::string prefix = reading.substr(0, reading.find(IComposer::kAnyTone));
    for (const auto& toned : lm_->matchingReadings(prefix, typed.size())) {
      if (!Matches(typed, toned)) continue;
      for (Unigram& unigram : lm_->getUnigrams(toned)) {
        if (unigram.value() != toned) found.emplace_back(toned, std::move(unigram));
      }
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.second.score() > b.second.score(); });
    // A partial syllable may match thousands of entries. Keep the current
    // result intact even when it alone exceeds the reuse budget.
    if (matchCache_.size() >= kCacheSize || cachedWords_ + found.size() > kCacheSize) clearMatches();
    auto& result = matchCache_[reading];
    result.words.reserve(found.size());
    result.readings.reserve(found.size());
    std::unordered_set<std::string> values;
    bool macro = false;
    for (auto& [key, unigram] : found) {
      macro |= IsMacro(unigram);
      if (!values.insert(unigram.value()).second) continue;
      result.words.push_back(std::move(unigram));
      result.readings.push_back(std::move(key));
    }
    if (macro) macroReadings_.push_back(reading);
    cachedWords_ += result.words.capacity();
    return result;
  }

  bool hasUnigrams(const std::string& reading) override {
    if (HasMixedFragment(reading)) return IsMixedReading(reading) && mixedDisplays_.count(reading) > 0;
    if (!fuzzy_ && reading.find(IComposer::kAnyTone) == std::string::npos) {
      if (lm_->hasUnigrams(reading)) return true;
      return userChoices_ && !reading.empty() && reading[0] != '_' && !userChoices_->newWordsFor(reading).empty();
    }
    // A reading with a toneless syllable, as lookup has it. Whether it has words is kept apart from the words: an
    // open syllable (ㄓ*) matches thousands, which empty matches' budget, so every key would look them all up again.
    if (!fuzzy_ && reading[0] != '_') {
      auto known = hasWords_.find(reading);
      if (known != hasWords_.end()) return known->second;
      bool any = !matches(reading).words.empty();
      if (hasWords_.size() >= kCacheSize) hasWords_.clear();
      return hasWords_.emplace(reading, any).first->second;
    }
    return !getUnigrams(reading).empty();
  }

  void setMixedDisplay(const std::string& key, const std::string& display) { mixedDisplays_[key] = display; }
  void eraseMixedDisplay(const std::string& key) { mixedDisplays_.erase(key); }
  void clearMixedDisplays() { decltype(mixedDisplays_)().swap(mixedDisplays_); }
  void copyMixedDisplaysFrom(const ZhuyinModel& other) { mixedDisplays_ = other.mixedDisplays_; }

  void clearLookups() {
    decltype(fuzzyCache_)().swap(fuzzyCache_);
    clearMatches();
    decltype(hasWords_)().swap(hasWords_);
    decltype(macroReadings_)().swap(macroReadings_);
  }

  void forgetMacros() {
    for (const std::string& reading : macroReadings_) {
      fuzzyCache_.erase(reading);
      if (auto it = matchCache_.find(reading); it != matchCache_.end()) {
        cachedWords_ -= it->second.words.capacity();
        matchCache_.erase(it);
      }
    }
    macroReadings_.clear();
  }

 private:
  static constexpr size_t kCacheSize = 4096;
  static bool IsMacro(const Unigram& unigram) { return unigram.rawValue().starts_with(kMacroPrefix); }

  struct Typed {
    std::string symbols;
    bool anyTone = false, anySyllable = false;

    static Typed Of(const std::string& syllable, bool abbreviated) {
      if (syllable.empty() || syllable.back() != IComposer::kAnyTone) return {syllable};
      std::string symbols = syllable.substr(0, syllable.size() - 1);
      BopomofoSyllable parsed = BopomofoSyllable::FromComposedString(symbols);
      int parts = !!parsed.consonantComponent() + !!parsed.middleVowelComponent() + !!parsed.vowelComponent();
      return {symbols, true, abbreviated && parts == 1};
    }

    bool matches(std::string_view syllable) const {
      if (!anyTone) return syllable == symbols;
      if (syllable.substr(0, symbols.size()) != symbols) return false;
      std::string_view rest = syllable.substr(symbols.size());
      return anySyllable || rest.empty() || rest == "ˊ" || rest == "ˇ" || rest == "ˋ" || rest == "˙";
    }
  };

  static bool Matches(const std::vector<Typed>& typed, std::string_view key) {
    size_t start = 0;
    for (size_t i = 0; i < typed.size(); i++) {
      size_t end = key.find(kSeparator, start);
      bool last = i + 1 == typed.size();
      if ((end == std::string_view::npos) != last) return false;
      if (!typed[i].matches(key.substr(start, last ? std::string_view::npos : end - start))) return false;
      start = end + 1;
    }
    return true;
  }

  std::shared_ptr<Lexicon> lm_;
  std::shared_ptr<UserChoices> userChoices_;
  bool abbreviated_, fuzzy_;
  std::unordered_map<std::string, std::vector<Unigram>> fuzzyCache_;
  std::unordered_map<std::string, MatchesByWord> matchCache_;
  size_t cachedWords_ = 0;
  std::unordered_map<std::string, bool> hasWords_;
  void clearMatches() {
    decltype(matchCache_)().swap(matchCache_);
    cachedWords_ = 0;
  }
  std::vector<std::string> macroReadings_;
  std::unordered_map<std::string, std::string> mixedDisplays_;
};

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
      abbreviated_(abbreviated),
      omitTones_(omitTones),
      fuzzy_(fuzzy),
      reading_(layout) {}

IComposer::KeyResult ZhuyinComposer::typeReadingKey(char key, bool singleSyllable) {
  KeepMemo keep(keepMemo_);
  if (!reading_.isValidKey(key)) return KeyResult::kInvalid;
  undoableChoices_.clear();
  bool shown = readingShown_;
  bool mixed = !singleSyllable && mixedActive();
  if ((readingShown_ || !abbreviated_) && !reading_.isEmpty() && startsSyllable(key)) {
    if (singleSyllable) return KeyResult::kInvalid;
    if (!readingShown_) showReading(/*ending=*/true);
    if (readingShown_ && grid_.cursor() > 0) {
      meta_[grid_.cursor() - 1] = SlotMeta{pendingKeys_, false, pendingOverwritten_, false, false, {}};
    }
    shown = shown || readingShown_;
    endReading();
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
      pendingOverwritten_ = false;
      pendingSoftSpace_ = false;
      if (mixed) reparseActiveRun(/*forceWalk=*/true);
      return KeyResult::kHandled;
    }
    if (mixed && std::isalnum(static_cast<unsigned char>(key))) {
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
      if (canRecover || hasMixedPrefixTail || reordered || corrects) {
        std::string savedPending = pendingKeys_;
        bool savedOver = pendingOverwritten_;
        bool savedSoft = pendingSoftSpace_;
        pendingKeys_ += key;
        pendingOverwritten_ = true;
        reparseActiveRun(/*forceWalk=*/true);
        bool matchedMixed = !meta_.empty() && grid_.cursor() > 0 && meta_[grid_.cursor() - 1].isMixed;
        bool matchedPrefix = mixedConfig_.mixedWords && mixedConfig_.mixedWords->hasPrefix(pendingKeys_);
        if (matchedMixed || matchedPrefix || hasMixedPrefixTail || reordered || endsToned()) return KeyResult::kHandled;
        reading_ = untoned;
        pendingKeys_ = std::move(savedPending);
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
  showReading();
  if (mixed) {
    reparseActiveRun(/*forceWalk=*/shown || readingShown_);
  } else if (shown || readingShown_) {
    walk();
  }
  return KeyResult::kHandled;
}

IComposer::KeyResult ZhuyinComposer::completeWithFirstTone() {
  KeepMemo keep(keepMemo_);
  if (reading_.isEmpty()) {
    // Space after a hyphenated word must not reinterpret its last letters as a first-tone syllable.
    if (trailingPureEnglish() && grid_.cursor() == meta_.size() &&
        meta_.back().mixed.rawKeys.find('-') != std::string::npos) return KeyResult::kInvalid;
    // Symbols an English word took, which the first tone makes a syllable of out of order.
    if (!mixedActive() || !pendingKeys_.empty() || !endsReordered(activeRunKeys() + ' ')) return KeyResult::kInvalid;
    pendingKeys_ = " ";
    pendingOverwritten_ = false;
    reparseActiveRun(/*forceWalk=*/true);
    return KeyResult::kHandled;
  }
  BopomofoReadingBuffer untoned = reading_;
  hideReading();
  std::string sylKeys = pendingKeys_ + ' ';
  bool sylOver = pendingOverwritten_;
  bool mixed = mixedActive();
  KeyResult res = insertPendingSyllable(untoned, sylKeys, sylOver, /*deferWalk=*/mixed);
  if (res == KeyResult::kHandled) {
    pendingKeys_.clear();
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    if (mixed) reparseActiveRun(/*forceWalk=*/true);
  } else if (mixed && !abbreviated_ && !omitTones_) {
    // English took the symbols a key then corrected: the run read again may end in that syllable.
    std::string pending = pendingKeys_;
    bool over = pendingOverwritten_, soft = pendingSoftSpace_;
    pendingKeys_ += ' ';
    reparseActiveRun(/*forceWalk=*/true);
    if (endsToned()) return KeyResult::kHandled;
    reading_ = untoned;
    pendingKeys_ = std::move(pending);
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
    std::string tone3 = std::string(StripToneMarker(syllable)) + "ˇ";
    inserted = insertReading(tone3, "", meta);
  }
  if (!inserted && syllable.ends_with("˙") && grid_.cursor() > 0) {
    std::string anyBase = std::string(StripToneMarker(syllable)) + kAnyTone;
    meta.toned = false;
    inserted = insertReading(anyBase, "", meta);
  }
  if (!inserted) {
    reading_ = untoned;
    showReading();
    if (!readingShown_ && abbreviated_) reading_.clear();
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
  readingShown_ = !reading.empty() && dictionary_->hasUnigrams(reading) && insertReading(reading);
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
  pendingOverwritten_ = false;
  pendingSoftSpace_ = false;
}

void ZhuyinComposer::showSymbols() {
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
  if (control && key != '?' && key != ':') {
    std::string reading = "_ctrl_punctuation_" + std::string(1, key);
    return lm_->hasUnigrams(reading) ? reading : "";
  }
  for (const std::string& prefix : {"_punctuation_" + reading_.keyboardLayout()->name() + "_", std::string("_punctuation_")}) {
    if (lm_->hasUnigrams(prefix + std::string(1, key))) return prefix + std::string(1, key);
  }
  return "";
}

bool ZhuyinComposer::insertPunctuation(char key, bool control) {
  std::string reading = punctuationReading(key, control);
  return !reading.empty() && insertSymbols(reading);
}

bool ZhuyinComposer::insertLiteral(const std::string& text) { return insertSymbols(kLiteral + text); }

bool ZhuyinComposer::insertSymbols(const std::string& reading, const std::string& letters) {
  if (!lm_->hasUnigrams(reading)) return false;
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

bool ZhuyinComposer::isSyllableKeys(const std::string& keys) const {
  if (keys.empty()) return false;
  std::string typed = keys.back() == ' ' ? keys.substr(0, keys.size() - 1) : keys;
  if (typed.empty() || typed.find(' ') != std::string::npos) return false;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  BopomofoSyllable syllable = layout->syllableFromKeySequence(typed);
  bool hasTone = syllable.hasToneMarker(), space = keys.back() == ' ';
  if (hasTone && space) return false;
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
  grid_.setCursor(cursor - count);
  recentSinglePicks_.clear();
  undoableChoices_.clear();
  runnerUps_.clear();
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
  if (word == segments_.end()) return std::nullopt;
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
  if (reading_.isEmpty() && pendingSoftSpace_ && pendingKeys_ == std::string(1, kSoftSpace)) {
    pendingKeys_.clear();
    pendingSoftSpace_ = false;
  }
  if (!reading_.isEmpty() || !pendingKeys_.empty()) {
    bool shown = readingShown_;
    hideReading();
    if (mixedActive() && !pendingKeys_.empty()) {
      pendingKeys_.pop_back();
      while (!pendingKeys_.empty() && pendingKeys_.back() == kSoftSpace) pendingKeys_.pop_back();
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
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;
    showReading();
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
    while (!raw.empty() && raw.back() == kSoftSpace) raw.pop_back();
    if (raw.empty()) {
      deleteReadingBeforeCursor();
      if (grid_.length() == 0) leadingCapital_ = 0;
      runnerUps_.clear();
      walk();
      return true;
    }
    reparseActiveRun(/*forceWalk=*/true);
    return true;
  }
  deleteReadingBeforeCursor();
  if (grid_.length() == 0) leadingCapital_ = 0;
  runnerUps_.clear();
  walk();
  if (mixedActive() && grid_.cursor() > 0) reparseActiveRun(/*forceWalk=*/false);
  return true;
}

bool ZhuyinComposer::deleteForward() {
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
  GridComposer::setProfile(profile);
  refiner_->setProfile(profile);
}

void ZhuyinComposer::setSentenceModel(std::shared_ptr<const SentenceModel> sentences) {
  sentences_ = sentences && sentences->isLoaded() ? sentences : nullptr;
  decoder_.setSentenceModel(sentences_);
  refiner_->setSentenceModel(sentences_);
  walk();
}

bool ZhuyinComposer::refine() {
  if (!refinePending()) return false;
  std::string before = text();
  Lattice lattice = walkLattice();
  lattice.keepMemo = lattice.refining = true;
  show(refiner_->decode(lattice));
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
    return [this, revision, result = refiner->decode(*lattice, &cancel)]() mutable {
      if (revision != revision_) return false;
      std::string before = text();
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
  walk();
}

void ZhuyinComposer::clear() {
  recentSinglePicks_.clear();
  undoableChoices_.clear();
  endReading();
  leadingCapital_ = 0;
  runnerUps_.clear();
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
    if (sentences_) sentences_->releasePages();
  }
  // A running job owns its decoder until it exits. Never take its decode lock here.
  if (refiner_.use_count() > 1) refiner_ = decoder_.newRefiner();
  else refiner_->clearMemory();
  if (scratch_) {
    decoder_.clearMemory();
  } else {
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
  lattice.readingShown = readingShown_;
  lattice.keepMemo = keepMemo_;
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
  } else {
    for (const auto& [at, candidate] : choices(segment, fromEnd)) {
      if (seen.insert(candidate.value).second) values.push_back(candidate.value);
    }
  }
  for (const RunnerUpOffer& ru : runnerUps_) {
    size_t ruEnd = ru.slotStart + ru.slotCount + (ru.includesOpen && readingShown_ ? 1 : 0);
    if (segment.start >= ru.slotStart && segment.start + segment.length == ruEnd) {
      if (seen.insert(ru.mixed.candidateDisplay).second) {
        values.insert(values.begin() + static_cast<ptrdiff_t>(std::min<size_t>(1, values.size())),
                      ru.mixed.candidateDisplay);
      }
    }
  }
  return values;
}

std::optional<std::pair<std::string, std::string>> ZhuyinComposer::wordIn(size_t from, size_t to) const {
  const std::vector<std::string>& readings = grid_.readings();
  if (from >= to || to > readings.size()) return std::nullopt;
  for (size_t i = from; i < to; i++) {
    if (readings[i][0] == '_') return std::nullopt;
  }
  const std::string& separator = grid_.readingSeparator();
  std::string word, reading;
  for (const Segment& segment : segments_) {
    if (segment.start + segment.length <= from || segment.start >= to) continue;
    std::string typed;
    for (size_t i = segment.start; i < segment.start + segment.length; i++) {
      typed += (i > segment.start ? separator : "") + readings[i];
    }
    std::string own = ownReading(typed, segment.text);
    if (own.empty()) return std::nullopt;
    if (fuzzy_) {
      auto words = lm_->getUnigrams(own);
      if (std::none_of(words.begin(), words.end(), [&](const auto& unigram) { return unigram.value() == segment.text; })) {
        return std::nullopt;
      }
    }
    std::vector<std::string> syllables;
    for (size_t at = 0;;) {
      size_t end = own.find(separator, at);
      syllables.push_back(own.substr(at, end - at));
      if (end == std::string::npos) break;
      at = end + separator.size();
    }
    if (syllables.size() != segment.length) return std::nullopt;
    std::vector<size_t> starts;
    for (size_t at = 0; at < segment.text.size();) {
      starts.push_back(at);
      NextCodePoint(segment.text, at);
    }
    starts.push_back(segment.text.size());
    if (starts.size() - 1 != segment.length) return std::nullopt;
    size_t first = std::max(from, segment.start) - segment.start;
    size_t last = std::min(to, segment.start + segment.length) - segment.start;
    word += segment.text.substr(starts[first], starts[last] - starts[first]);
    for (size_t i = first; i < last; i++) reading += (reading.empty() ? "" : separator) + syllables[i];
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

bool ZhuyinComposer::choose(const Segment& segment, const std::string& value, bool fromEnd) {
  fallbackWords_.reset();  // a pick teaches the user model, which the fallback's words follow
  auto insertLockedMixed = [&](size_t at, size_t eraseCount, MixedSlot mixed) {
    auto& model = static_cast<ZhuyinModel&>(*dictionary_);
    grid_.setCursor(at + eraseCount);
    for (size_t i = 0; i < eraseCount; i++) deleteReadingBeforeCursor();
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

  std::string displaced = segment.text;
  for (const auto& [start, candidate] : choices(segment, fromEnd)) {
    if (candidate.value != value) continue;
    size_t length = std::count(candidate.reading.begin(), candidate.reading.end(), kSeparator) + 1;
    std::string typed = grid_.readings()[start];
    for (size_t i = start + 1; i < start + length; i++) typed += grid_.readingSeparator() + grid_.readings()[i];
    Choice undo{start, length, {}, {}, {}};
    for (size_t i = start; i < start + length; i++) {
      undo.readings.push_back(grid_.readings()[i]);
      undo.letters.push_back(typedLetters(i));
      undo.metas.push_back(i < meta_.size() ? meta_[i] : SlotMeta{});
    }
    if (typed != candidate.reading) {
      replaceReadings(start, length, candidate.reading);
      for (size_t i = 0; i < length && i < undo.metas.size() && start + i < meta_.size(); i++) {
        meta_[start + i].rawKeys = undo.metas[i].rawKeys;
        meta_[start + i].toned = true;
        meta_[start + i].overwritten = undo.metas[i].overwritten;
      }
    }
    if (grid_.overrideCandidate(start, candidate)) {
      for (size_t i = start; i < start + length && i < meta_.size(); i++) meta_[i].locked = true;
      undoableChoices_.push_back(std::move(undo));
      endReading();
      runnerUps_.clear();
      walk();
      std::string previousReading, previousValue, hanContext = decoder_.hanBefore();
      for (const Segment& before : segments_) {
        if (before.start + before.length <= start) hanContext += before.text;
        if (before.start + before.length == start) {
          previousReading = before.reading;
          previousValue = before.text;
        }
      }
      if (candidate.reading[0] == '_') return true;
      bool isDefaultPick = (start == segment.start && length == segment.length && value == displaced);
      if (isDefaultPick) return true;
      if (userModel_) {
        userModel_->observe(LatticeDecoder::UserKey(previousReading, previousValue, candidate.reading), value, Now());
      }
      if (userChoices_) {
        const auto& gridR = grid_.readings();
        std::string nextSyl = (start + length < gridR.size()) ? gridR[start + length] : "";
        userChoices_->observe(hanContext, nextSyl, candidate.reading, value, displaced);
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
  }
  return false;
}

void ZhuyinComposer::setMixedConfig(ZhuyinMixedConfig config) {
  mixedConfig_ = std::move(config);
  englishCache_.clear();
}

void ZhuyinComposer::setLeadingCapital(char capital) {
  if (isEmpty()) leadingCapital_ = capital;
}

bool ZhuyinComposer::trailingPureEnglish() const {
  return reading_.isEmpty() && pendingKeys_.empty() && !meta_.empty() && meta_.back().isMixed &&
         meta_.back().mixed.pureEnglish;
}

bool ZhuyinComposer::insertEnglishSpace() {
  if (!mixedActive() || !reading_.isEmpty() || !pendingKeys_.empty()) return false;
  size_t cursor = grid_.cursor();
  if (cursor == 0 || cursor > meta_.size()) return false;
  if (!meta_[cursor - 1].isMixed || !meta_[cursor - 1].mixed.pureEnglish) return false;
  pendingKeys_ = std::string(1, kSoftSpace);
  pendingSoftSpace_ = true;
  pendingOverwritten_ = false;
  return true;
}

bool ZhuyinComposer::mixedActive() const {
  return mixedConfig_.mixedWords != nullptr || (mixedConfig_.englishEnabled && mixedConfig_.isEnglish != nullptr);
}

bool ZhuyinComposer::cachedIsEnglish(const std::string& text) const {
  if (!mixedConfig_.isEnglish || text.empty()) return false;
  auto it = englishCache_.find(text);
  if (it != englishCache_.end()) return it->second;
  bool ok = mixedConfig_.isEnglish(text);
  if (englishCache_.size() >= kMaxEnglishCache) englishCache_.clear();
  return englishCache_.emplace(text, ok).first->second;
}

bool ZhuyinComposer::isZhuyinOnly(const std::string& keys) const {
  for (size_t start = 0; start <= keys.size();) {
    size_t end = keys.find(' ', start);
    if (end == std::string::npos) end = keys.size();
    std::string word = keys.substr(start, end - start);
    if (!word.empty() && !isSyllableKeys(word + " ") && !isSyllableKeys(word)) return false;
    start = end + 1;
  }
  return true;
}

// Whether keys split into Zhuyin syllables, one-key ones (ㄧ, ㄕ) included, through `through` keys or
// with the last one running past it.
bool ZhuyinComposer::spellsSyllables(const std::string& keys, size_t through) const {
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  auto isSyllable = [&](const std::string& piece) {
    if (isSyllableKeys(piece)) return true;
    if (piece.size() != 1) return false;
    BopomofoSyllable lone = layout->syllableFromKeySequence(piece);
    return !lone.isEmpty() && layout->keySequenceFromSyllable(lone) == piece &&
           dictionary_->hasUnigrams(lone.composedString() + kAnyTone);
  };
  size_t limit = std::min(keys.size(), through + 3);
  std::vector<bool> reaches(limit + 1);
  reaches[0] = true;
  for (size_t end = 1; end <= limit; end++) {
    for (size_t start = end >= 4 ? end - 4 : 0; start < end && !reaches[end]; start++) {
      reaches[end] = reaches[start] && isSyllable(keys.substr(start, end - start));
    }
    if (end >= through && reaches[end]) return true;
  }
  return false;
}

std::string ZhuyinComposer::decodeSyllableReading(const std::string& keys) const {
  if (keys.empty()) return "";
  std::string body = keys.back() == ' ' ? keys.substr(0, keys.size() - 1) : keys;
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  BopomofoSyllable syl = layout->syllableFromKeySequence(body);
  if (syl.isEmpty() || layout->keySequenceFromSyllable(syl) != body) return "";
  std::string reading = syl.composedString();
  return dictionary_->hasUnigrams(reading) ? reading : "";
}

std::string ZhuyinComposer::decodeSyllableWord(const std::string& keys) const {
  std::string reading = decodeSyllableReading(keys);
  if (reading.empty()) return "";
  auto unigrams = dictionary_->getUnigrams(reading);
  return unigrams.empty() ? "" : unigrams.front().value();
}

// The syllable that symbols typed out of order make with the tone after them, as joinPrevious joins them
// without English: ㄠㄧㄅ then ˇ is ㄅㄧㄠˇ. Empty for symbols in order, which make the usual syllable,
// two in one place, or a key with more than one symbol.
std::string ZhuyinComposer::reorderedReading(std::string_view symbols, char tone) const {
  if (abbreviated_ || omitTones_ || symbols.size() < 2 || symbols.size() > 3 || (tone != ' ' && !isToneKey(tone))) return "";
  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  BopomofoSyllable joined;
  for (char key : symbols) {
    std::vector<BopomofoSyllable::Component> components = layout->keyToComponents(key);
    if (components.size() != 1) return "";
    BopomofoSyllable symbol(components[0]);
    if (symbol.hasToneMarker() || (symbol.hasConsonant() && joined.hasConsonant()) ||
        (symbol.hasMiddleVowel() && joined.hasMiddleVowel()) || (symbol.hasVowel() && joined.hasVowel())) {
      return "";
    }
    joined += symbol;
  }
  if (layout->keySequenceFromSyllable(joined) == symbols) return "";
  if (tone != ' ') joined += BopomofoSyllable(layout->keyToComponents(tone)[0]);
  std::string reading = joined.composedString();
  return dictionary_->hasUnigrams(reading) ? reading : "";
}

// Whether the keys end in symbols out of order and the tone that makes them one syllable.
bool ZhuyinComposer::endsReordered(const std::string& keys) const {
  for (size_t count = 2; count <= 3 && count < keys.size(); count++) {
    if (!reorderedReading(std::string_view(keys).substr(keys.size() - 1 - count, count), keys.back()).empty()) return true;
  }
  return false;
}

// The keys of the slots before the cursor that reparseActiveRun decodes again.
std::string ZhuyinComposer::activeRunKeys() const {
  size_t start = grid_.cursor();
  while (start > 0 && !meta_[start - 1].locked && !meta_[start - 1].rawKeys.empty()) start--;
  std::string keys;
  for (size_t s = start; s < grid_.cursor(); s++) keys += meta_[s].rawKeys;
  return keys;
}

std::optional<std::string> ZhuyinComposer::englishOf(const std::string& typed, char cap) const {
  return MixedWords::ResolveEnglish(
      typed, cap, mixedConfig_.mixedWords.get(),
      [this](const std::string& text) { return mixedConfig_.isEnglish && cachedIsEnglish(text); });
}

std::vector<std::string> ZhuyinComposer::zhuyinFallbackCandidates(const std::string& rawKeys,
                                                                   bool includeMultiSegment) const {
  if (rawKeys.empty()) return {};
  uint64_t learned = userChoices_ ? userChoices_->version() : 0;
  if (fallbackWords_ && fallbackWords_->keys == rawKeys && fallbackWords_->includeMultiSegment == includeMultiSegment &&
      fallbackWords_->learned == learned) {
    return fallbackWords_->words;
  }
  if (!fallback_) {
    fallback_ = std::make_unique<ZhuyinComposer>(lm_, bigram_, userModel_, LatticeDecoder::kContextWeight,
                                                 LatticeDecoder::kTrigramWeight, chars_, LatticeDecoder::kCharWeight,
                                                 nullptr, abbreviated_, omitTones_, fuzzy_, reading_.keyboardLayout());
    fallback_->setScratch(true);
  }
  ZhuyinComposer& temp = *fallback_;
  temp.clear();
  std::vector<std::string> out;
  if (temp.typeKeys(rawKeys)) {
    temp.endOpenSyllable();
    if (!temp.hasPendingReading() && !temp.segments_.empty() && (includeMultiSegment || temp.segments_.size() == 1)) {
      std::unordered_set<std::string> seen;
      auto push = [&](const std::string& s) {
        if (!s.empty() && seen.insert(s).second) out.push_back(s);
      };
      push(temp.text());
      for (const std::string& w : temp.candidates(temp.segments_.back(), false)) push(w);
    }
  }
  fallbackWords_ = FallbackWords{rawKeys, includeMultiSegment, learned, out};
  return out;
}

void ZhuyinComposer::applyMixedAlternatives(MixedSlot& slot, char cap) const {
  std::vector<std::string> deduped;
  std::unordered_set<std::string> seen;
  auto add = [&](const std::string& s) {
    if (!s.empty() && seen.insert(s).second) deduped.push_back(s);
  };
  for (const std::string& alt : slot.alternatives) add(alt);
  if (!slot.mergePrevWord.empty()) add(slot.mergePrevWord);
  if (!slot.splitSecondWord.empty()) add(slot.splitFirstWord + slot.splitSecondWord);
  if (slot.pureEnglish) {
    std::string typed = ReplaceSoftSpaces(slot.rawKeys);
    add(cap ? std::string(1, cap) + typed : typed);
  }
  slot.alternatives = std::move(deduped);
  if (!cap && slot.pureEnglish && userChoices_ && !slot.alternatives.empty()) {
    std::string key = "latin:" + LowercaseAscii(ReplaceSoftSpaces(slot.rawKeys));
    double best = 0.0;
    for (auto it = slot.alternatives.begin(); it != slot.alternatives.end(); ++it) {
      double boost = userChoices_->boost("", "", key, *it);
      if (boost > best) {
        best = boost;
        std::rotate(slot.alternatives.begin(), it, it + 1);
      }
    }
  }
  if (!slot.alternatives.empty()) {
    slot.candidateDisplay = slot.alternatives.front();
    slot.display = (cap && slot.candidateDisplay.size() > 1) ? slot.candidateDisplay.substr(1) : slot.candidateDisplay;
  }
}

void ZhuyinComposer::recordMixedChoice(const MixedSlot& slot, const std::string& chosen) const {
  if (!userChoices_ || !slot.pureEnglish || slot.hasLeadingCapital || slot.alternatives.empty()) return;
  std::string keys = ReplaceSoftSpaces(slot.rawKeys);
  std::string key = "latin:" + LowercaseAscii(keys);
  userChoices_->observe("", "", key, chosen, slot.alternatives.front());
}

void ZhuyinComposer::reparseActiveRun(bool forceWalk) {
  bool wasShown = readingShown_;
  hideReading();
  size_t cursor = grid_.cursor();
  size_t runStart = cursor;
  while (runStart > 0 && !meta_[runStart - 1].locked && !meta_[runStart - 1].rawKeys.empty()) runStart--;
  bool hasCap = (runStart == 0 && leadingCapital_ != 0);

  bool allCleanToned = true;
  for (size_t s = runStart; s < cursor; s++) {
    if (meta_[s].isMixed || !meta_[s].toned || meta_[s].overwritten ||
        meta_[s].rawKeys.find(kSoftSpace) != std::string::npos) {
      allCleanToned = false;
      break;
    }
  }
  if (!hasCap && !pendingSoftSpace_ && !pendingOverwritten_ && pendingKeys_.size() == 1 && allCleanToned) {
    runnerUps_.clear();
    showReading();
    if (forceWalk || readingShown_ != wasShown) walk();
    return;
  }

  std::string rawKeys;
  bool hasMixedSlotInRun = false;
  for (size_t s = runStart; s < cursor; s++) {
    rawKeys += meta_[s].rawKeys;
    if (meta_[s].isMixed) hasMixedSlotInRun = true;
  }
  rawKeys += pendingKeys_;
  const size_t N = rawKeys.size();
  if (N == 0) {
    runnerUps_.clear();
    showReading();
    if (forceWalk || readingShown_ != wasShown) walk();
    return;
  }

  enum class EdgeKind { kZhuyin, kZhuyinPhrase, kOpenZhuyin, kNumber, kMixed, kEnglish, kSkipSoftSpace, kSkip };
  struct Edge {
    size_t from = 0;
    size_t to = 0;
    EdgeKind kind = EdgeKind::kZhuyin;
    double score = 0.0;
    std::vector<std::string> readings;
    std::vector<std::string> subKeys;
    std::vector<bool> subToned;
    std::vector<bool> subOverwritten;
    bool toned = false;
    bool overwritten = false;
    bool hasTrailingSpace = false;
    bool spacePhrase = false;
    bool offerOnly = false;  // a runner-up only, never in the best path
    MixedSlot mixed;
  };

  const BopomofoKeyboardLayout* layout = reading_.keyboardLayout();
  auto bufStartsSyllable = [&](const BopomofoReadingBuffer& buf, char key) {
    BopomofoSyllable open = buf.syllable();
    if (!abbreviated_ && !dictionary_->hasUnigrams(open.composedString() + kAnyTone)) return false;
    BopomofoSyllable joined = layout->syllableFromKeySequence(layout->keySequenceFromSyllable(open) + key);
    if (joined.hasToneMarker()) return false;
    if (layout->keySequenceFromSyllable(joined) == layout->keySequenceFromSyllable(open) + key &&
        dictionary_->hasUnigrams(joined.composedString() + kAnyTone)) {
      return false;  // as startsSyllable
    }
    BopomofoSyllable typed = layout->syllableFromKeySequence(std::string(1, key));
    auto lastPlace = [](const BopomofoSyllable& s) {
      return s.hasVowel() ? 3 : s.hasMiddleVowel() ? 2 : s.hasConsonant() ? 1 : 0;
    };
    if (!abbreviated_ && !omitTones_ && lastPlace(typed) == lastPlace(open)) return false;
    if (lastPlace(typed) <= lastPlace(open)) return true;
    return !dictionary_->hasUnigrams(joined.composedString() + kAnyTone);
  };

  std::vector<Edge> singleZhuyin(N);
  std::vector<bool> hasSingleZhuyin(N, false);
  std::vector<Edge> edges;
  edges.reserve(N * 4);

  for (size_t i = 0; i < N; i++) {
    if (rawKeys[i] == kSoftSpace) {
      Edge e;
      e.from = i;
      e.to = i + 1;
      e.kind = EdgeKind::kSkipSoftSpace;
      e.score = -0.5;
      edges.push_back(std::move(e));
      continue;
    }
    BopomofoReadingBuffer buf(layout);
    size_t pos = i;
    bool toned = false;
    bool over = false;
    while (pos < N) {
      char c = rawKeys[pos];
      if (c == kSoftSpace) break;
      if (c == ' ') {
        if (buf.isEmpty()) break;
        pos++;
        toned = true;
        break;
      }
      if (!buf.isValidKey(c)) break;
      if (!buf.isEmpty() && bufStartsSyllable(buf, c)) break;
      BopomofoReadingBuffer prev = buf;
      bool tf = prev.isEmpty() && isToneKey(c);
      buf.combineKey(c);
      pos++;
      if (buf.hasToneMarker() && !buf.hasToneMarkerOnly()) {
        toned = true;
        over = over || tf;
        break;
      }
      if (ComponentCount(buf.syllable()) <= ComponentCount(prev.syllable()) || tf || buf.hasToneMarkerOnly()) {
        over = true;
      }
    }
    if (pos == i || buf.isEmpty() || buf.hasToneMarkerOnly()) {
      Edge skip;
      skip.from = i;
      skip.to = i + 1;
      skip.kind = EdgeKind::kSkip;
      skip.score = -25.0;
      edges.push_back(std::move(skip));
      continue;
    }
    std::string syl = buf.composedString();
    std::string reading;
    bool valid = false;
    bool resolvedToned = toned;
    if (toned) {
      reading = syl;
      valid = dictionary_->hasUnigrams(reading);
      if (!valid && syl.ends_with("ˊ")) {
        std::string tone3 = std::string(StripToneMarker(syl)) + "ˇ";
        if (dictionary_->hasUnigrams(tone3)) {
          reading = std::move(tone3);
          valid = true;
        }
      }
      if (!valid && syl.ends_with("˙") && (runStart > 0 || i > 0)) {
        std::string anyBase = std::string(StripToneMarker(syl)) + kAnyTone;
        if (dictionary_->hasUnigrams(anyBase)) {
          reading = std::move(anyBase);
          resolvedToned = false;
          valid = true;
        }
      }
      if (!valid) {
        Edge skip;
        skip.from = i;
        skip.to = i + 1;
        skip.kind = EdgeKind::kSkip;
        skip.score = -25.0;
        edges.push_back(std::move(skip));
        continue;
      }
      Edge e;
      e.from = i;
      e.to = pos;
      e.kind = EdgeKind::kZhuyin;
      e.score = over ? -6.0 : 0.04 * static_cast<double>(pos - i);
      e.toned = resolvedToned;
      e.overwritten = over;
      e.hasTrailingSpace = (rawKeys[pos - 1] == ' ');
      e.readings = {reading};
      e.subKeys = {rawKeys.substr(i, pos - i)};
      e.subToned = {resolvedToned};
      e.subOverwritten = {over};
      singleZhuyin[i] = e;
      hasSingleZhuyin[i] = true;
      edges.push_back(std::move(e));
    } else {
      reading = syl + kAnyTone;
      bool hasUni = dictionary_->hasUnigrams(reading);
      if (pos < N && !hasUni) {
        Edge skip;
        skip.from = i;
        skip.to = i + 1;
        skip.kind = EdgeKind::kSkip;
        skip.score = -25.0;
        edges.push_back(std::move(skip));
        continue;
      }
      bool isOpenEnd = (pos == N);
      Edge e;
      e.from = i;
      e.to = pos;
      e.kind = isOpenEnd ? EdgeKind::kOpenZhuyin : EdgeKind::kZhuyin;
      if (!over && (pos - i == 1 || hasUni)) {
        e.score = isOpenEnd ? -0.05 : (!abbreviated_ && !omitTones_) ? -12.0 : -2.5;
      } else {
        e.score = (over && hasUni) ? -12.0 : -20.0;
      }
      e.toned = false;
      e.overwritten = over;
      e.readings = {reading};
      e.subKeys = {rawKeys.substr(i, pos - i)};
      e.subToned = {false};
      e.subOverwritten = {over};
      if (pos - i == 1 || hasUni) {
        singleZhuyin[i] = e;
        hasSingleZhuyin[i] = true;
      }
      edges.push_back(std::move(e));
    }
  }

  // Where a key replaces the one in its place (neither 簡拼 nor 省略聲調), a syllable one key corrected (ㄏㄠ,
  // then ㄡ and the tone), as the reading buffer takes it, even through symbols that make no syllable (ㄐㄧㄞ
  // before ㄤ): the edge above marks it overwritten, as it does English's letters (hello).
  for (size_t i = 0; i < N && !abbreviated_ && !omitTones_; i++) {
    BopomofoReadingBuffer buf(layout);
    size_t pos = i;
    int replaced = 0;
    bool toned = false, repeated = false;
    for (; pos < N && !toned; pos++) {
      char c = rawKeys[pos];
      if (c == ' ' && !buf.isEmpty()) {
        toned = true;
        continue;
      }
      if (!buf.isValidKey(c) || (buf.isEmpty() && isToneKey(c))) break;
      BopomofoSyllable before = buf.syllable();
      buf.combineKey(c);
      toned = buf.hasToneMarker();
      repeated = repeated || (!toned && buf.syllable() == before);  // more keys than a fix
      if (!toned && ComponentCount(buf.syllable()) <= ComponentCount(before)) replaced++;
    }
    std::string reading = buf.composedString();
    if (!toned || replaced != 1 || repeated || !dictionary_->hasUnigrams(reading)) continue;
    Edge e;
    e.from = i;
    e.to = pos;
    e.kind = EdgeKind::kZhuyin;
    e.score = -0.5;
    e.toned = e.overwritten = true;
    e.hasTrailingSpace = rawKeys[pos - 1] == ' ';
    e.readings = {reading};
    e.subKeys = {rawKeys.substr(i, pos - i)};
    e.subToned = {true};
    e.subOverwritten = {true};
    edges.push_back(std::move(e));
  }

  // Multi-syllable Zhuyin phrase edges (preserve dictionary phrases & abbreviated phrases like 我們/目前).
  for (size_t i = 0; i < N; i++) {
    if (!hasSingleZhuyin[i]) continue;
    std::string cleanJoined;
    std::vector<std::string> readings;
    std::vector<std::string> subKeys;
    std::vector<bool> subToned;
    std::vector<bool> subOver;
    bool allCleanToned = true;
    bool anyOver = false;
    bool anyUntoned = false;
    size_t cur = i;
    for (int len = 1; len <= 4 && cur < N && hasSingleZhuyin[cur]; len++) {
      const Edge& se = singleZhuyin[cur];
      readings.push_back(se.readings[0]);
      subKeys.push_back(se.subKeys[0]);
      subToned.push_back(se.toned);
      subOver.push_back(se.overwritten);
      if (!se.toned || se.overwritten) allCleanToned = false;
      if (se.overwritten) anyOver = true;
      if (!se.toned) anyUntoned = true;
      cleanJoined += (len > 1 ? std::string(1, kSeparator) : "") + se.readings[0];
      cur = se.to;
      if (len >= 2) {
        if (allCleanToned && dictionary_->hasUnigrams(cleanJoined)) {
          Edge pe;
          pe.from = i;
          pe.to = cur;
          pe.kind = EdgeKind::kZhuyinPhrase;
          pe.score = 0.5 * static_cast<double>(len - 1) + 0.04 * static_cast<double>(cur - i);
          pe.toned = true;
          pe.hasTrailingSpace = se.hasTrailingSpace;
          pe.readings = readings;
          pe.subKeys = subKeys;
          pe.subToned = subToned;
          pe.subOverwritten = subOver;
          edges.push_back(std::move(pe));
        } else if ((abbreviated_ || omitTones_) && !anyOver && anyUntoned && len <= 3) {
          auto u = dictionary_->getUnigrams(cleanJoined);
          if (!u.empty()) {
            Edge pe;
            pe.from = i;
            pe.to = cur;
            pe.kind = EdgeKind::kZhuyinPhrase;
            pe.score = u.front().score() >= -4.1 ? -0.05 : -1.8;
            pe.toned = false;
            pe.hasTrailingSpace = se.hasTrailingSpace;
            pe.readings = readings;
            pe.subKeys = subKeys;
            pe.subToned = subToned;
            pe.subOverwritten = subOver;
            edges.push_back(std::move(pe));
          }
        }
      }
    }
  }

  // Symbols typed out of order before a tone (ㄠㄧㄅ then ˇ), one syllable as without English.
  std::vector<int> reorderedAt(N, -1);
  std::vector<size_t> reorderedFirst(N + 1, N);  // the first key of the longest one that ends at a key
  for (size_t to = 3; to <= N; to++) {
    for (size_t count = 2; count <= 3 && count < to; count++) {
      size_t from = to - 1 - count;
      std::string reading = reorderedReading(std::string_view(rawKeys).substr(from, count), rawKeys[to - 1]);
      if (reading.empty()) continue;
      Edge e;
      e.from = from;
      e.to = to;
      e.kind = EdgeKind::kZhuyin;
      // Below a mixed word's, as p and 圖 (P圖) are also ㄣㄊㄨˊ out of order; above English cut short.
      e.score = -0.35 + 0.04 * static_cast<double>(to - from);
      e.toned = true;
      e.hasTrailingSpace = rawKeys[to - 1] == ' ';
      e.readings = {reading};
      e.subKeys = {rawKeys.substr(from, to - from)};
      e.subToned = {true};
      e.subOverwritten = {false};
      reorderedAt[from] = static_cast<int>(edges.size());
      reorderedFirst[to] = std::min(reorderedFirst[to], from);
      edges.push_back(std::move(e));
    }
  }

  // Track which boundaries can start an English or MixedWord run.
  std::vector<bool> canStartRun(N + 1, false);
  canStartRun[0] = true;
  for (const Edge& e : edges) {
    if ((e.kind == EdgeKind::kZhuyin || e.kind == EdgeKind::kZhuyinPhrase) && e.toned && !e.overwritten) {
      canStartRun[e.to] = true;
    } else if (e.kind == EdgeKind::kSkipSoftSpace) {
      canStartRun[e.to] = true;
    }
  }

  // Preserve digits otherwise overwritten by a following complete syllable (12 + 2u03).
  // Only consecutive numeric initials (ㄅ ㄉ ㄓ) can safely be recovered here.
  // A vowel or tone may belong to a real reading. Never split all-digit syllables like 187.
  if (mixedConfig_.englishEnabled && !abbreviated_ && !omitTones_ && layout == BopomofoKeyboardLayout::StandardLayout()) {
    for (size_t i = 0; i + 2 < N; ++i) {
      if (!canStartRun[i] || (i == 0 && hasCap) || (hasSingleZhuyin[i] && !singleZhuyin[i].overwritten)) continue;
      for (size_t j = i; j + 1 < N && j - i < 32 && std::string_view("125").find(rawKeys[j]) != std::string_view::npos; ++j) {
        size_t next = j + 1;
        if (next - i < 2 || !hasSingleZhuyin[next]) continue;
        if (!layout->syllableFromKeySequence(rawKeys.substr(next, 1)).hasConsonant()) continue;
        const Edge& syllable = singleZhuyin[next];
        if (!syllable.toned || syllable.overwritten ||
            rawKeys.find_first_not_of("0123456789 ", next) >= syllable.to) continue;
        Edge number;
        number.from = i;
        number.to = next;
        number.kind = EdgeKind::kNumber;
        number.score = -0.25;
        edges.push_back(std::move(number));
      }
    }
  }

  // MixedWord edges: prefix + 1..4 clean toned Zhuyin syllables (e.g. cp+ㄓˊ -> CP值, 3c+ㄔㄢˇ-ㄆㄧㄣˇ -> 3C產品).
  if (mixedConfig_.mixedWords) {
    for (size_t i = 0; i < N; i++) {
      if (!canStartRun[i] || rawKeys[i] == kSoftSpace) continue;
      char cap = (i == 0 && hasCap) ? leadingCapital_ : 0;
      size_t firstSplit = cap ? i : i + 1;
      for (size_t split = firstSplit; split < N && split - i <= 12; split++) {
        if (split > i && !std::isalnum(static_cast<unsigned char>(rawKeys[split - 1]))) break;
        std::string rawPrefix = rawKeys.substr(i, split - i);
        std::string prefix = cap ? static_cast<char>(std::tolower(static_cast<unsigned char>(cap))) + rawPrefix : rawPrefix;
        if (!mixedConfig_.mixedWords->hasPrefix(prefix)) continue;
        std::string reading;
        size_t cur = split;
        for (int len = 1; len <= 4 && cur < N; len++) {
          // A syllable in order, or out of order (USB then ㄧㄒㄢˋ is USB線) unless the letter before it
          // is one of its symbols too (c then ㄟㄨˋ is ㄏㄨㄟˋ, not C位).
          bool inOrder = hasSingleZhuyin[cur] && singleZhuyin[cur].toned && !singleZhuyin[cur].overwritten;
          if (!inOrder && (reorderedAt[cur] < 0 || reorderedFirst[edges[static_cast<size_t>(reorderedAt[cur])].to] < cur)) break;
          const Edge& se = inOrder ? singleZhuyin[cur] : edges[static_cast<size_t>(reorderedAt[cur])];
          std::string syl = se.readings[0];
          if (!syl.empty() && syl.back() == kAnyTone) break;
          reading += (len > 1 ? std::string(1, kSeparator) : "") + syl;
          cur = se.to;
          std::vector<std::string> matches = mixedConfig_.mixedWords->matches(prefix, reading);
          if (!matches.empty()) {
            bool prefixIsBrand = mixedConfig_.mixedWords->officialCase(prefix).has_value();
            bool prefixIsEngWord = prefixIsBrand || (rawPrefix.size() >= 3 && englishOf(rawPrefix, cap).has_value());
            Edge me;
            me.from = i;
            me.to = cur;
            me.kind = EdgeKind::kMixed;
            me.score = (cap != 0 ? 0.6 : -0.3) + (prefixIsBrand ? 0.25 : 0.0) +
                       (prefixIsEngWord ? 0.45 : 0.0) + (len >= 2 ? 0.9 : 0.0) +
                       0.04 * static_cast<double>(cur - i);
            me.mixed.rawKeys = rawKeys.substr(i, cur - i);
            me.mixed.pureEnglish = false;
            me.mixed.hasLeadingCapital = (cap != 0);
            for (std::string m : matches) {
              if (cap && !m.empty() && std::isalpha(static_cast<unsigned char>(m[0]))) m[0] = cap;
              me.mixed.alternatives.push_back(std::move(m));
            }
            applyMixedAlternatives(me.mixed, cap);
            canStartRun[cur] = true;
            edges.push_back(std::move(me));
          }
        }
      }
    }
  }

  // #88: '-' is also ㄦ. Require English on both sides except at the live end of the run.
  auto hyphenated = [&](const std::string& word, bool live) {
    if (word.front() == '-' || word.find("--") != std::string::npos) return false;
    if (mixedConfig_.mixedWords) {
      std::string compact = word;
      std::erase(compact, '-');
      auto canonical = mixedConfig_.mixedWords->officialCase(compact);
      if (canonical && LowercaseAscii(*canonical) == word) return true;  // yt-dlp, Type-C
    }
    // A single initial (e-mail, x-ray) needs a complete word after it before it can outweigh ㄦ.
    bool initial = word[1] == '-' && word[0] >= 'a' && word[0] <= 'z';
    for (size_t start = initial ? 2 : 0;;) {
      size_t end = word.find('-', start);
      std::string part = word.substr(start, end - start);
      if (!englishOf(part, 0)) {
        return live && !(initial && start == 2) && end == std::string::npos &&
               part.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos;
      }
      if (end == std::string::npos) return true;
      start = end + 1;
    }
  };

  // English edges (from state 0 -> state 1).
  if (mixedConfig_.englishEnabled) {
    for (size_t i = 0; i < N; i++) {
      if (!canStartRun[i] || rawKeys[i] == kSoftSpace) continue;
      char cap = (i == 0 && hasCap) ? leadingCapital_ : 0;
      bool dotted = false, spaced = false;
      for (size_t j = i + 1; j <= N && j - i <= kMaxDomainLength; j++) {
        char lastCh = rawKeys[j - 1];
        bool okCh = (lastCh >= 'a' && lastCh <= 'z') || (lastCh >= '0' && lastCh <= '9') ||
                    lastCh == ' ' || lastCh == kSoftSpace || lastCh == '.' || lastCh == '-';
        if (!okCh) break;
        dotted = dotted || lastCh == '.';
        spaced = spaced || lastCh == ' ' || lastCh == kSoftSpace;
        if (j - i > 32 && (!dotted || spaced)) break;  // past an English word's length, only a domain goes on
        if (lastCh == ' ' || lastCh == kSoftSpace || lastCh == '.' || (lastCh == '-' && j != N)) continue;
        std::string slice = rawKeys.substr(i, j - i);
        bool hasSoft = slice.find(kSoftSpace) != std::string::npos;
        std::string typed = ReplaceSoftSpaces(slice);
        if (typed.find("  ") != std::string::npos) break;
        std::string full = cap ? static_cast<char>(std::tolower(static_cast<unsigned char>(cap))) + typed : typed;
        if (full.size() < 2) continue;
        if (typed.find_first_of(".-") != std::string::npos) {
          DomainEnding ending = DomainOf(full);
          // The whole composition a period and a top-level domain (.com), as when a domain already sent
          // goes on, is offered.
          if (ending == DomainEnding::kNone && runStart == 0 && i == 0 && j == N && full.front() == '.' &&
              full.find_first_of(".-", 1) == std::string::npos &&
              TopLevelDomainOf(std::string_view(full).substr(1)) != DomainEnding::kNone) {
            ending = DomainEnding::kOther;
          }
          bool compound = !dotted && !spaced && hyphenated(full, j == N);
          if (!compound && ending == DomainEnding::kNone) continue;
          // Typed without tones, keys that are Zhuyin syllables all through are Chinese (g.hk is 手冊,
          // ut.ai50 一籌莫展) unless a label is an English word of four letters or more (jig is 我手); the domain then stays a
          // runner-up.
          bool zhuyin = !compound && (abbreviated_ || omitTones_) && !cap && spellsSyllables(rawKeys.substr(i), j - i);
          for (size_t start = 0; zhuyin;) {
            size_t end = full.find_first_of(".-", start);
            if (end == std::string::npos) break;  // the top-level domain
            if (end - start >= 4 && englishOf(full.substr(start, end - start), 0)) zhuyin = false;
            start = end + 1;
          }
          // As typed, not a brand's case (github.com).
          Edge de;
          de.from = i;
          de.to = j;
          de.kind = EdgeKind::kEnglish;
          de.score = zhuyin ? -13.0 : (cap ? 0.35 : 0.05) + 0.03 * static_cast<double>(std::min<size_t>(j - i, 12));
          de.offerOnly = ending == DomainEnding::kOther;
          de.mixed.rawKeys = slice;
          de.mixed.pureEnglish = true;
          de.mixed.hasLeadingCapital = (cap != 0);
          applyMixedAlternatives(de.mixed, cap);
          edges.push_back(std::move(de));
          continue;
        }
        // Keys that spell Zhuyin stay Zhuyin, unless typing goes on with neither a tone nor Space after them:
        // with tones typed, no toneless syllable sits mid-sentence (AI then 課, Go then 寫).
        bool goesOnToneless = !abbreviated_ && !omitTones_ && !cap && j < N && rawKeys[j] != ' ' &&
                              rawKeys[j] != kSoftSpace && !isToneKey(rawKeys[j]);
        if (isZhuyinOnly(full) && !goesOnToneless) continue;

        // If soft space separates words, require each word after soft space to have length >= 2.
        if (hasSoft) {
          bool shortWord = false;
          for (size_t ws = 0; ws <= typed.size();) {
            size_t we = typed.find(' ', ws);
            if (we == std::string::npos) we = typed.size();
            if (we - ws < 2) {
              shortWord = true;
              break;
            }
            ws = we + 1;
          }
          if (shortWord) continue;
        }

        std::optional<std::string> eng = englishOf(typed, cap);
        bool isBrand = mixedConfig_.mixedWords && mixedConfig_.mixedWords->officialCase(full).has_value();
        // Soft-space joined words keep each one's case (hello GitHub), and a brand among them makes the phrase
        // one, so it is not split around the space (GitHub Copilot, not GitHubCopilot).
        if (hasSoft && !cap && !isBrand) {
          std::string assembled;
          bool allWords = true, anyBrand = false;
          for (size_t ws = 0; ws <= typed.size();) {
            size_t we = typed.find(' ', ws);
            if (we == std::string::npos) we = typed.size();
            std::string tok = typed.substr(ws, we - ws);
            std::optional<std::string> w = englishOf(tok, 0);
            if (!w) {
              allWords = false;
              break;
            }
            anyBrand = anyBrand || (mixedConfig_.mixedWords && mixedConfig_.mixedWords->officialCase(tok).has_value());
            if (!assembled.empty()) assembled += ' ';
            assembled += *w;
            ws = we + 1;
          }
          if (allWords && !assembled.empty()) {
            eng = std::move(assembled);
            isBrand = anyBrand;
          }
        }
        if (!eng) continue;

        // Check if this is a real-space multi-word phrase whose first word is a space-closed Zhuyin syllable,
        // in order or not (mv then Space is ㄒㄩ).
        size_t firstSpace = slice.find(' ');
        bool leadingZhuyinSpace = !hasSoft && !cap && firstSpace != std::string::npos &&
                                  (isSyllableKeys(slice.substr(0, firstSpace + 1)) ||
                                   !reorderedReading(std::string_view(slice).substr(0, firstSpace), ' ').empty());

        bool cleanZhuyinChain2 = !leadingZhuyinSpace && !isBrand && !cap && j == N && j - i == 2 &&
                                 hasSingleZhuyin[i] && !singleZhuyin[i].overwritten &&
                                 singleZhuyin[i].to < j && hasSingleZhuyin[singleZhuyin[i].to] &&
                                 !singleZhuyin[singleZhuyin[i].to].overwritten &&
                                 singleZhuyin[singleZhuyin[i].to].to == j;

        Edge ee;
        ee.from = i;
        ee.to = j;
        ee.kind = EdgeKind::kEnglish;
        ee.spacePhrase = leadingZhuyinSpace;
        if (leadingZhuyinSpace) {
          ee.score = mixedConfig_.englishPhraseFirst ? 0.5 : -1.5;
          std::string firstKeys = slice.substr(0, firstSpace + 1);
          std::string firstWord = decodeSyllableWord(firstKeys);
          std::string restKeys = slice.substr(firstSpace + 1);
          std::optional<std::string> restEng = isZhuyinOnly(restKeys) ? std::nullopt : englishOf(restKeys, 0);
          if (!firstWord.empty() && restEng) {
            ee.mixed.splitFirstKeys = firstKeys;
            ee.mixed.splitFirstWord = firstWord;
            ee.mixed.splitSecondWord = *restEng;
          }
        } else if (cleanZhuyinChain2) {
          ee.score = -13.0;
        } else {
          double base = (full.size() >= 3) ? (cap ? 0.35 : 0.05) : -1.0;
          ee.score = base + (isBrand && (full.size() >= 3 || cap) ? 0.25 : 0.0) +
                     0.03 * static_cast<double>(std::min<size_t>(j - i, 12));
        }
        ee.mixed.rawKeys = slice;
        ee.mixed.pureEnglish = true;
        ee.mixed.hasLeadingCapital = (cap != 0);
        ee.mixed.alternatives.push_back(*eng);
        applyMixedAlternatives(ee.mixed, cap);
        edges.push_back(std::move(ee));
      }
    }
  }

  // Index edges by start position.
  std::vector<std::vector<size_t>> byFrom(N);
  for (size_t idx = 0; idx < edges.size(); idx++) {
    if (!edges[idx].offerOnly) byFrom[edges[idx].from].push_back(idx);
  }

  // 2-state DP: state 0 = not ending in kEnglish, state 1 = ending in kEnglish.
  constexpr double kNegInf = -std::numeric_limits<double>::infinity();
  std::vector<std::array<double, 2>> dp(N + 1, {kNegInf, kNegInf});
  std::vector<std::array<int, 2>> prevEdge(N + 1, {-1, -1});
  std::vector<std::array<int, 2>> prevState(N + 1, {0, 0});
  dp[0][0] = 0.0;

  for (size_t p = 0; p < N; p++) {
    for (int st = 0; st < 2; st++) {
      if (dp[p][st] == kNegInf) continue;
      for (size_t eIdx : byFrom[p]) {
        const Edge& e = edges[eIdx];
        if (st == 1 && e.kind == EdgeKind::kEnglish) continue;
        int nextSt = (e.kind == EdgeKind::kEnglish) ? 1 : 0;
        double cand = dp[p][st] + e.score;
        if (cand > dp[e.to][nextSt]) {
          dp[e.to][nextSt] = cand;
          prevEdge[e.to][nextSt] = static_cast<int>(eIdx);
          prevState[e.to][nextSt] = st;
        }
      }
    }
  }

  int bestEndState = dp[N][1] > dp[N][0] ? 1 : 0;
  if (dp[N][bestEndState] == kNegInf) {
    runnerUps_.clear();
    showReading();
    if (forceWalk || readingShown_ != wasShown) walk();
    return;
  }

  std::vector<Edge> bestEdges;
  for (size_t p = N, st = static_cast<size_t>(bestEndState); p > 0;) {
    int eIdx = prevEdge[p][st];
    if (eIdx < 0) break;
    bestEdges.push_back(edges[static_cast<size_t>(eIdx)]);
    st = static_cast<size_t>(prevState[p][st]);
    p = bestEdges.back().from;
  }
  std::reverse(bestEdges.begin(), bestEdges.end());

  // Annotate mergePrevWord on trailing kEnglish when immediately preceded by a space-closed Zhuyin word.
  for (size_t idx = 1; idx < bestEdges.size(); idx++) {
    if (bestEdges[idx].kind == EdgeKind::kEnglish && bestEdges[idx - 1].kind == EdgeKind::kZhuyin &&
        bestEdges[idx - 1].hasTrailingSpace && bestEdges[idx - 1].subKeys.size() == 1) {
      std::string combined = bestEdges[idx - 1].subKeys[0] + ReplaceSoftSpaces(bestEdges[idx].mixed.rawKeys);
      if (auto merged = englishOf(combined, 0)) {
        bestEdges[idx].mixed.mergePrevWord = *merged;
        applyMixedAlternatives(bestEdges[idx].mixed, 0);
      }
    }
  }

  bool hasMixedEdge = std::any_of(bestEdges.begin(), bestEdges.end(), [](const Edge& e) {
    return e.kind == EdgeKind::kNumber || e.kind == EdgeKind::kMixed || e.kind == EdgeKind::kEnglish;
  });
  bool gridChanged = hasMixedEdge || hasMixedSlotInRun;

  if (gridChanged) {
    grid_.setCursor(cursor);
    for (size_t s = runStart; s < cursor; s++) deleteReadingBeforeCursor();
    reading_.clear();
    pendingKeys_.clear();
    pendingOverwritten_ = false;
    pendingSoftSpace_ = false;

    std::string carry;
    for (size_t idx = 0; idx < bestEdges.size(); idx++) {
      const Edge& e = bestEdges[idx];
      bool last = (idx + 1 == bestEdges.size());
      if (e.kind == EdgeKind::kSkipSoftSpace) {
        if (!last) carry += kSoftSpace;
        continue;
      }
      if (e.kind == EdgeKind::kSkip) {
        std::string slice = rawKeys.substr(e.from, e.to - e.from);
        if (last) {
          for (char c : slice) {
            if (reading_.isValidKey(c)) reading_.combineKey(c);
          }
          pendingKeys_ = carry + slice;
          pendingOverwritten_ = true;
          pendingSoftSpace_ = (pendingKeys_.find(kSoftSpace) != std::string::npos);
          carry.clear();
        } else {
          carry += slice;
        }
        continue;
      }
      if (e.kind == EdgeKind::kOpenZhuyin) {
        std::string slice = rawKeys.substr(e.from, e.to - e.from);
        for (char c : slice) reading_.combineKey(c);
        pendingKeys_ = carry + slice;
        pendingOverwritten_ = e.overwritten;
        pendingSoftSpace_ = (pendingKeys_.find(kSoftSpace) != std::string::npos);
        carry.clear();
        continue;
      }
      if (e.kind == EdgeKind::kZhuyin || e.kind == EdgeKind::kZhuyinPhrase) {
        for (size_t k = 0; k < e.readings.size(); k++) {
          std::string rk = (k == 0 ? carry : std::string()) + e.subKeys[k];
          if (k == 0) carry.clear();
          insertReading(e.readings[k], "", SlotMeta{rk, e.subToned[k], e.subOverwritten[k], false, false, {}});
        }
        continue;
      }
      if (e.kind == EdgeKind::kNumber) {
        // Keep each digit editable even after the following syllable is deleted.
        for (size_t j = e.from; j < e.to; ++j) {
          insertReading(kLiteral + rawKeys.substr(j, 1), "", SlotMeta{"", true, false, true, false, {}});
        }
        carry.clear();
        continue;
      }
      MixedSlot m = e.mixed;
      // Separate English edges cannot share a phrase when one contains a hyphen.
      if (m.pureEnglish && carry.size() == 1 && carry.front() == kSoftSpace && trailingPureEnglish() &&
          (meta_.back().mixed.rawKeys.find('-') != std::string::npos || m.rawKeys.find('-') != std::string::npos)) {
        m.display.insert(0, " ");
        m.candidateDisplay.insert(0, " ");
        for (auto& alternative : m.alternatives) alternative.insert(0, " ");
      }
      m.rawKeys = carry + rawKeys.substr(e.from, e.to - e.from);
      carry.clear();
      std::string key = kMixedPrefix + std::to_string(nextMixedId_++);
      static_cast<ZhuyinModel&>(*dictionary_).setMixedDisplay(key, m.display);
      insertReading(key, "", SlotMeta{m.rawKeys, true, false, false, true, std::move(m)});
    }
  }

  showReading();

  // Compute runner-up English/mixed offers when pure Zhuyin won up to N, and offer-only ones always.
  runnerUps_.clear();
  if (!bestEdges.empty()) {
    std::unordered_map<size_t, size_t> slotAtKey;
    size_t slot = runStart;
    for (const Edge& e : bestEdges) {
      if (e.kind == EdgeKind::kZhuyin || e.kind == EdgeKind::kZhuyinPhrase) {
        size_t keyPos = e.from;
        for (size_t k = 0; k < e.readings.size(); k++) {
          slotAtKey[keyPos] = slot + k;
          if (k < e.subKeys.size()) keyPos += e.subKeys[k].size();
        }
        slot += e.readings.size();
      } else {
        slotAtKey[e.from] = slot;
        if (e.kind == EdgeKind::kMixed || e.kind == EdgeKind::kEnglish) slot += 1;
        if (e.kind == EdgeKind::kNumber) slot += e.to - e.from;  // one slot per digit
      }
    }
    bool openAtEnd = (bestEdges.back().kind == EdgeKind::kOpenZhuyin) && readingShown_;
    auto offerBest = [&](bool offerOnly) {
      double bestRuScore = kNegInf;
      const Edge* bestRu = nullptr;
      for (const Edge& e : edges) {
        if ((e.kind != EdgeKind::kMixed && e.kind != EdgeKind::kEnglish) || e.to != N) continue;
        if (e.offerOnly != offerOnly || !slotAtKey.count(e.from)) continue;
        if (offerOnly && slot <= slotAtKey[e.from] && !openAtEnd) continue;
        if (e.score > bestRuScore) {
          bestRuScore = e.score;
          bestRu = &e;
        }
      }
      if (bestRu) {
        size_t startSlot = slotAtKey[bestRu->from];
        size_t count = slot > startSlot ? slot - startSlot : 0;
        if (count > 0 || openAtEnd) {
          runnerUps_.push_back({startSlot, count, openAtEnd, bestRu->mixed});
        }
      }
    };
    if (!hasMixedEdge) offerBest(false);
    offerBest(true);
  }

  if (forceWalk || gridChanged || readingShown_ != wasShown) walk();
}

}  // namespace ProjectKey
