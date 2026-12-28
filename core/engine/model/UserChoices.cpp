#include "model/UserChoices.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

#include "model/CharModel.h"
#include "common/LearningFile.h"
#include "common/Utf8.h"

namespace ProjectKey {

namespace {

// Mirror a fully toned Mandarin reading under the untoned Pinyin grid key.
// Never infer tones from initials or transfer an ambiguous spelling to exact Zhuyin.
std::string TonelessKey(const std::string& reading) {
  if (reading.empty() || static_cast<unsigned char>(reading[0]) != 0xe3) return {};
  if (reading.find_first_of("*/") != std::string::npos) return {};
  std::string key;
  for (size_t i = 0; i < reading.size();) {
    size_t start = i;
    auto cp = NextCodePoint(reading, i);
    if (cp == '-') key += "*-";
    else if (cp >= 0x3105 && cp <= 0x3129) key.append(reading, start, i - start);
    else if (cp != U'ˊ' && cp != U'ˇ' && cp != U'ˋ' && cp != U'˙') return {};
  }
  return key + '*';
}

constexpr int64_t kSecondsPerDay = 86400;
constexpr double kGlobalWeightFactor = 0.5;
constexpr double kSingleCharContextDelta = 1.0;
constexpr double kMultiCharContextDelta = 1.2;
constexpr double kNewWordInitialWeight = 1.5;
constexpr const char* kKanaKey = "ja:";  // before the previous reading, in the contexts of 日's picks
constexpr size_t kMinNewWordChars = 2;
constexpr size_t kMaxNewWordChars = 4;

std::string EntryKey(const std::string& contextKey, const std::string& reading, const std::string& word) {
  return contextKey + '\t' + reading + '\t' + word;
}

std::string TrailingTwoHan(const std::string& hanBefore) {
  std::vector<uint32_t> cps = CharModel::CodePoints(hanBefore);
  std::vector<uint32_t> han;
  for (uint32_t cp : cps) {
    if (CharModel::IsHan(cp)) han.push_back(cp);
  }
  if (han.size() < 2) return "";
  return EncodeUtf8(han[han.size() - 2]) + EncodeUtf8(han[han.size() - 1]);
}

bool IsAllHan(const std::string& text, size_t* charCount = nullptr) {
  std::vector<uint32_t> cps = CharModel::CodePoints(text);
  if (charCount) *charCount = cps.size();
  if (cps.empty()) return false;
  return std::all_of(cps.begin(), cps.end(), [](uint32_t cp) { return CharModel::IsHan(cp); });
}

}  // namespace

int64_t UserChoices::Today() {
  auto now = std::chrono::system_clock::now().time_since_epoch();
  return std::chrono::duration_cast<std::chrono::seconds>(now).count() / kSecondsPerDay;
}

double UserChoices::DecayedWeight(const Entry& entry, int64_t day) {
  int64_t age = std::max<int64_t>(0, day - entry.day);
  if (age == 0) return entry.weight;
  return entry.weight * std::pow(0.5, static_cast<double>(age) / kHalfLifeDays);
}

bool UserChoices::ContainsFunctionWord(const std::string& word) {
  static const std::unordered_set<uint32_t> kFunctionChars = [] {
    std::unordered_set<uint32_t> set;
    for (uint32_t cp : CharModel::CodePoints("的了是在再嗎呢吧啊喔耶囉啦欸也而就和或與及跟你我他她它們這那有沒要會很都還又給把被讓")) {
      set.insert(cp);
    }
    return set;
  }();
  for (uint32_t cp : CharModel::CodePoints(word)) {
    if (kFunctionChars.count(cp)) return true;
  }
  return false;
}

std::string UserChoices::BuildContextKey(const std::string& hanBefore, const std::string& nextSyllable,
                                         bool isSingleChar) {
  std::string twoHan = TrailingTwoHan(hanBefore);
  if (!twoHan.empty()) return twoHan;
  if (isSingleChar && !nextSyllable.empty()) return "^>" + nextSyllable;
  return "";
}

void UserChoices::clear() {
  entries_.clear();
  newWordsByReading_.clear();
  wordsByReading_.clear();
  toneless_.clear();
  version_++;
}

void UserChoices::rebuildNewWordsIndex() {
  newWordsByReading_.clear();
  wordsByReading_.clear();
  toneless_.clear();
  for (const auto& [key, entry] : entries_) {
    if (entry.contextKey == kNewWordKey) newWordsByReading_[entry.reading].push_back(key);
    wordsByReading_[entry.reading].push_back(key);
    if (entry.contextKey == kGlobalKey || entry.contextKey == kNewWordKey) {
      auto alias = TonelessKey(entry.reading);
      if (!alias.empty()) toneless_[alias].push_back(key);
    }
  }
}

bool UserChoices::load(const std::string& path) {
  LearningInput file;
  if (!OpenLearningFile(path, file)) return false;
  entries_.clear();
  newWordsByReading_.clear();
  wordsByReading_.clear();
  toneless_.clear();
  version_++;
  if (!file) return true;  // a missing file starts empty
  std::string line;
  while (std::getline(file, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line[0] == '#') {
      // Distinguish comment `# ...` from new-word entry `#\treading\tword\tweight\tday`.
      if (line.size() < 2 || line[1] != '\t') continue;
    }
    std::istringstream parts(line);
    std::string ctx, reading, word, weightStr, dayStr;
    if (!std::getline(parts, ctx, '\t') || !std::getline(parts, reading, '\t') || !std::getline(parts, word, '\t') ||
        !std::getline(parts, weightStr, '\t') || !std::getline(parts, dayStr, '\t')) {
      continue;
    }
    double weight = std::strtod(weightStr.c_str(), nullptr);
    int64_t day = std::strtoll(dayStr.c_str(), nullptr, 10);
    if (ctx.empty() || reading.empty() || word.empty() || !std::isfinite(weight) || weight < kMinWeight) continue;
    entries_[EntryKey(ctx, reading, word)] = {ctx, reading, word, weight, day};
  }
  rebuildNewWordsIndex();
  return true;
}

bool UserChoices::save(const std::string& path) const {
  return SaveLearningFile(path, [&](std::ostream& out) {
    std::vector<const Entry*> ordered;
    ordered.reserve(entries_.size());
    for (const auto& [k, entry] : entries_) ordered.push_back(&entry);
    std::sort(ordered.begin(), ordered.end(), [](const Entry* a, const Entry* b) {
      if (a->day != b->day) return a->day > b->day;
      return a->weight > b->weight;
    });
    for (const Entry* entry : ordered) {
      out << entry->contextKey << '\t' << entry->reading << '\t' << entry->word << '\t' << entry->weight << '\t'
          << entry->day << '\n';
    }
  });
}

void UserChoices::upsert(const std::string& contextKey, const std::string& reading, const std::string& word,
                         double delta, int64_t day) {
  std::string key = EntryKey(contextKey, reading, word);
  auto it = entries_.find(key);
  if (it == entries_.end()) {
    entries_.emplace(key, Entry{contextKey, reading, word, delta, day});
    if (contextKey == kNewWordKey) newWordsByReading_[reading].push_back(key);
    wordsByReading_[reading].push_back(key);
    if (contextKey == kGlobalKey || contextKey == kNewWordKey) {
      auto alias = TonelessKey(reading);
      if (!alias.empty()) toneless_[alias].push_back(key);
    }
  } else {
    double current = DecayedWeight(it->second, day);
    it->second.weight = current + delta;
    it->second.day = day;
  }
}

void UserChoices::halve(const std::string& contextKey, const std::string& reading, const std::string& word,
                        int64_t day) {
  if (word.empty()) return;
  std::string key = EntryKey(contextKey, reading, word);
  auto it = entries_.find(key);
  if (it == entries_.end()) return;
  double decayed = DecayedWeight(it->second, day) * 0.5;
  if (decayed < kMinWeight) {
    entries_.erase(it);
    rebuildNewWordsIndex();
  } else {
    it->second.weight = decayed;
    it->second.day = day;
  }
}

void UserChoices::prune(int64_t day) {
  bool removedAny = false;
  std::erase_if(entries_, [&](const auto& kv) {
    if (DecayedWeight(kv.second, day) >= kMinWeight) return false;
    removedAny = true;
    return true;
  });
  if (entries_.size() > kMaxEntries) {
    std::vector<std::pair<double, std::string>> ranked;
    ranked.reserve(entries_.size());
    for (const auto& [key, entry] : entries_) ranked.emplace_back(DecayedWeight(entry, day), key);
    std::sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    size_t removeCount = entries_.size() - kMaxEntries;
    for (size_t i = 0; i < removeCount; i++) {
      auto it = entries_.find(ranked[i].second);
      if (it != entries_.end()) {
        removedAny = true;
        entries_.erase(it);
      }
    }
  }
  if (removedAny) rebuildNewWordsIndex();
}

void UserChoices::merge(const std::vector<Entry>& entries, int64_t day) {
  for (const Entry& entry : entries) {
    if (entry.contextKey.starts_with(kKanaKey) && !replaceKana(entry.contextKey, entry.reading, entry.word, entry.day)) continue;
    upsert(entry.contextKey, entry.reading, entry.word, DecayedWeight(entry, day), day);
  }
  prune(day);
  version_++;
}

void UserChoices::observe(const std::string& hanBefore, const std::string& nextSyllable, const std::string& reading,
                          const std::string& chosenWord, const std::string& displacedWord, int64_t day) {
  if (reading.empty() || chosenWord.empty() || reading[0] == '_') return;
  size_t charCount = CharModel::CodePoints(chosenWord).size();
  bool isSingleChar = charCount <= 1;
  std::string ctxKey = BuildContextKey(hanBefore, nextSyllable, isSingleChar);

  if (isSingleChar) {
    // Single-character anti-pollution: never store globally without 2-char Han context or `^>next`.
    if (ctxKey.empty()) return;
    upsert(ctxKey, reading, chosenWord, kSingleCharContextDelta, day);
    if (!displacedWord.empty() && displacedWord != chosenWord) halve(ctxKey, reading, displacedWord, day);
  } else {
    if (!ctxKey.empty()) {
      upsert(ctxKey, reading, chosenWord, kMultiCharContextDelta, day);
      if (!displacedWord.empty() && displacedWord != chosenWord) halve(ctxKey, reading, displacedWord, day);
    }
    upsert(kGlobalKey, reading, chosenWord, kMultiCharContextDelta * kGlobalWeightFactor, day);
    if (!displacedWord.empty() && displacedWord != chosenWord) halve(kGlobalKey, reading, displacedWord, day);
  }
  prune(day);
  version_++;
}

bool UserChoices::replaceKana(const std::string& context, const std::string& reading, const std::string& word,
                              int64_t day) {
  auto other = [&](const auto& kv) {
    return kv.second.contextKey == context && kv.second.reading == reading && kv.second.word != word;
  };
  if (std::any_of(entries_.begin(), entries_.end(), [&](const auto& kv) { return other(kv) && kv.second.day > day; })) return false;
  if (std::erase_if(entries_, other)) rebuildNewWordsIndex();
  return true;
}

void UserChoices::observeKana(const std::string& previous, const std::string& reading, const std::string& word,
                              int64_t day) {
  if (reading.empty() || word.empty() || reading[0] == '_') return;
  const std::string context = kKanaKey + previous;
  replaceKana(context, reading, word, INT64_MAX);  // this pick is the latest, whatever the clock said before
  upsert(context, reading, word, kMultiCharContextDelta, day);
  prune(day);
  version_++;
}

std::string UserChoices::kanaChoice(const std::string& previous, const std::string& reading, int64_t day) const {
  auto bucket = wordsByReading_.find(reading);
  if (bucket == wordsByReading_.end()) return {};
  const std::string context = kKanaKey + previous;
  for (const std::string& key : bucket->second) {
    auto it = entries_.find(key);
    if (it != entries_.end() && it->second.contextKey == context && DecayedWeight(it->second, day) >= kMinWeight) return it->second.word;
  }
  return {};
}

bool UserChoices::learnNewWord(const std::string& reading, const std::string& word, bool shadowsStrongDictionaryWord,
                               int64_t day) {
  if (shadowsStrongDictionaryWord || reading.empty() || word.empty() || reading[0] == '_') return false;
  size_t charCount = 0;
  if (!IsAllHan(word, &charCount) || charCount < kMinNewWordChars || charCount > kMaxNewWordChars) return false;
  if (ContainsFunctionWord(word)) return false;
  upsert(kNewWordKey, reading, word, kNewWordInitialWeight, day);
  prune(day);
  version_++;
  return true;
}

double UserChoices::boost(const std::string& hanBefore, const std::string& nextSyllable, const std::string& reading,
                          const std::string& word, int64_t day) const {
  if (empty() || reading.empty() || word.empty()) return 0.0;
  size_t charCount = CharModel::CodePoints(word).size();
  bool isSingleChar = charCount <= 1;
  double totalWeight = 0.0;

  std::string ctxKey = BuildContextKey(hanBefore, nextSyllable, isSingleChar);
  if (!ctxKey.empty()) {
    auto it = entries_.find(EntryKey(ctxKey, reading, word));
    if (it != entries_.end()) totalWeight += DecayedWeight(it->second, day);
  }
  if (!isSingleChar) {
    // Transfer only reading-specific word weights. Context and Latin casing stay local.
    if (auto peer = peer_.lock(); peer && !reading.starts_with("latin:")) {
      for (auto key : {kGlobalKey, kNewWordKey}) {
        auto it = peer->entries_.find(EntryKey(key, reading, word));
        if (it != peer->entries_.end()) totalWeight += 0.5 * DecayedWeight(it->second, day);
      }
    }
    if (reading.ends_with('*')) {
      auto add = [&](const UserChoices& source, double factor) {
        auto bucket = source.toneless_.find(reading);
        if (bucket == source.toneless_.end()) return;
        for (const auto& key : bucket->second) {
          const auto& entry = source.entries_.at(key);
          if (entry.word == word) totalWeight += factor * DecayedWeight(entry, day);
        }
      };
      add(*this, 1.0);
      if (auto peer = peer_.lock()) add(*peer, 0.5);
    }
    auto gIt = entries_.find(EntryKey(kGlobalKey, reading, word));
    if (gIt != entries_.end()) totalWeight += DecayedWeight(gIt->second, day);
    auto nIt = entries_.find(EntryKey(kNewWordKey, reading, word));
    if (nIt != entries_.end()) totalWeight += DecayedWeight(nIt->second, day);
  }
  if (totalWeight < kMinWeight) return 0.0;
  return std::min(kMaxBoost, kBoostScale * std::log10(1.0 + totalWeight));
}

std::vector<std::string> UserChoices::newWordsFor(const std::string& reading, int64_t day) const {
  auto words = localNewWords(reading, day);
  if (auto peer = peer_.lock()) {
    for (auto& word : peer->localNewWords(reading, day))
      if (std::find(words.begin(), words.end(), word) == words.end()) words.push_back(std::move(word));
  }
  return words;
}

std::vector<std::string> UserChoices::localNewWords(const std::string& reading, int64_t day) const {
  auto bucket = newWordsByReading_.find(reading);
  auto aliases = toneless_.find(reading);
  if (bucket == newWordsByReading_.end() && aliases == toneless_.end()) return {};
  std::vector<std::pair<double, std::string>> hits;
  if (aliases != toneless_.end()) {
    for (const auto& key : aliases->second) {
      const auto& entry = entries_.at(key);
      double w = DecayedWeight(entry, day);
      if (entry.contextKey == kNewWordKey && w >= kMinWeight) hits.emplace_back(w, entry.word);
    }
  }
  if (bucket != newWordsByReading_.end()) for (const std::string& key : bucket->second) {
    auto it = entries_.find(key);
    if (it == entries_.end()) continue;
    double w = DecayedWeight(it->second, day);
    if (w >= kMinWeight) hits.emplace_back(w, it->second.word);
  }
  std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> result;
  result.reserve(hits.size());
  for (auto& [w, word] : hits)
    if (std::find(result.begin(), result.end(), word) == result.end()) result.push_back(std::move(word));
  return result;
}

std::vector<std::string> UserChoices::preferredWordsFor(const std::string& reading, int64_t day) const {
  auto bucket = wordsByReading_.find(reading);
  if (bucket == wordsByReading_.end()) return {};
  std::vector<std::string> result;
  std::unordered_set<std::string> seen;
  for (const std::string& key : bucket->second) {
    auto it = entries_.find(key);
    if (it == entries_.end()) continue;
    if (DecayedWeight(it->second, day) >= kMinWeight && seen.insert(it->second.word).second) {
      result.push_back(it->second.word);
    }
  }
  return result;
}

std::vector<UserChoices::Entry> UserChoices::entries() const {
  std::vector<Entry> result;
  result.reserve(entries_.size());
  for (const auto& [key, entry] : entries_) result.push_back(entry);
  return result;
}

bool UserChoices::forget(const std::string& reading, const std::string& word) {
  size_t before = entries_.size();
  std::erase_if(entries_, [&](const auto& kv) {
    return kv.second.reading == reading && kv.second.word == word;
  });
  if (entries_.size() == before) return false;
  rebuildNewWordsIndex();
  version_++;
  return true;
}

std::vector<std::string> UserChoices::recentNewWords(size_t limit, int64_t day) const {
  std::vector<std::pair<double, std::string>> hits;
  for (const auto& [key, entry] : entries_) {
    if (entry.contextKey != kNewWordKey) continue;
    double w = DecayedWeight(entry, day);
    if (w >= kMinWeight) hits.emplace_back(w + static_cast<double>(entry.day) * 1e-4, entry.word);
  }
  std::sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  std::vector<std::string> words;
  for (size_t i = 0; i < hits.size() && words.size() < limit; i++) {
    if (std::find(words.begin(), words.end(), hits[i].second) == words.end()) words.push_back(hits[i].second);
  }
  return words;
}

}  // namespace ProjectKey
