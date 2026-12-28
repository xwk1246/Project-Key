#include "common/SharedPhrases.h"
#include "model/Lexicon.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <unordered_set>

#ifdef __GLIBC__
#include <malloc.h>
#elif defined(__APPLE__)
#include <malloc/malloc.h>
#endif

#include "common/PhraseFile.h"
#include "model/Big5.h"
#include "model/SingleKanji.h"
#include "model/CharModel.h"
#include "model/InputMacro.h"
#include "model/LatticeDecoder.h"
#include "Mandarin/Mandarin.h"
#include "common/Utf8.h"
#include "gramambular2/reading_grid.h"
#include "model/PinyinIndex.h"
#include "model/Punctuation.h"

namespace ProjectKey {

namespace {

constexpr char kSeparator = '-';
constexpr double kReadingFloorScore = -6.5;
// Matches FLOOR = -6.8 in tools/bigram-trainer/supplement.py while keeping scored readings like 血 ㄒㄩㄝˋ (-6.62) non-rare.
constexpr double kExactReadingFloor = -6.75;
constexpr double kReadingDeadzone = -1.5;
constexpr double kReadingMassWeight = 0.5;
constexpr double kRareMassRatio = -1.5;
constexpr double kRareFloorMassRatio = -2.4;
constexpr uint64_t kPriorRareBit = uint64_t{1} << 63;
constexpr uint64_t kPriorKeyMask = ~kPriorRareBit;
constexpr double kEmojiScore = -10.0;
constexpr char kEmojiGroups[] = "_emoji_groups";
constexpr char kEmojiGroupsAlone[] = "_emoji_groups_alone";
constexpr char kEmojiList[] = "_emoji_list_";
constexpr char kLiteral[] = "_literal_";
constexpr size_t kMaxAlternatives = 64;

bool IsSandhiExemptReading(std::string_view reading, std::string_view word) {
  return (word == "一" && (reading == "ㄧˊ" || reading == "ㄧˋ")) || (word == "不" && reading == "ㄅㄨˊ");
}

bool IsLiteral(const std::string& key) {
  if (key.rfind(kLiteral, 0) != 0 || key.size() < sizeof(kLiteral)) return false;
  std::string_view text = std::string_view(key).substr(sizeof(kLiteral) - 1);
  return text == "-" || text.find('-') == std::string_view::npos;
}

std::vector<std::string> Split(const std::string& text, char separator) {
  std::vector<std::string> parts;
  std::istringstream stream(text);
  std::string part;
  while (std::getline(stream, part, separator)) parts.push_back(part);
  return parts;
}

std::string StripBom(std::string text) {
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
  return text;
}

// A file can outlive its keyboard layout. Prefer portable Hanyu, then legacy spellings.
std::string PhraseGrid(Romanization layout, const std::string& reading) {
  auto grid = Reading::ToGridReading(Romanization::kHanyu, reading);
  if (grid.empty() && layout != Romanization::kNone && layout != Romanization::kHanyu)
    grid = Reading::ToGridReading(layout, reading);
  return grid;
}

bool IsRomanized(const std::string& reading) {
  char first = reading.empty() ? 0 : reading[0];
  return (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z');
}

std::vector<std::string> ExpandAlternatives(const std::string& reading) {
  std::vector<std::string> readings{""};
  for (size_t start = 0;;) {
    size_t end = reading.find(kSeparator, start);
    std::string syllable = reading.substr(start, end - start);
    size_t tail = syllable.size();
    if (tail > 0 && syllable[tail - 1] == LatticeDecoder::kAnyTone) {
      tail -= syllable.ends_with(Reading::kInitialSuffix) ? 2 : 1;
    } else if (tail >= 2 && static_cast<unsigned char>(syllable[tail - 2]) == 0xcb) {
      tail -= 2;
    }
    std::string tone = syllable.substr(tail);
    std::vector<std::string> next;
    for (size_t from = 0; from <= tail;) {
      size_t to = std::min(syllable.find(Reading::kOr, from), tail);
      for (const std::string& prefix : readings) {
        if (next.size() < kMaxAlternatives) {
          next.push_back(prefix + (start ? std::string(1, kSeparator) : "") + syllable.substr(from, to - from) + tone);
        }
      }
      from = to + 1;
    }
    readings = std::move(next);
    if (end == std::string::npos) break;
    start = end + 1;
  }
  return readings;
}

std::pair<int, std::string> FirstBadLine(const std::string& text, const std::string& name, Romanization romanization) {
  std::istringstream lines(text);
  std::string line;
  for (int number = 1; std::getline(lines, line); number++) {
    std::istringstream columns(line);
    std::string word, reading;
    if (!(columns >> word >> reading) || word[0] == '#' || reading[0] == '_') continue;
    std::istringstream syllables(reading);
    size_t count = 0;
    bool valid = true;
    for (std::string syllable; valid && std::getline(syllables, syllable, '-'); count++) {
      valid = !syllable.empty() && Formosa::Mandarin::BopomofoSyllable::FromComposedString(syllable).composedString() == syllable;
    }
    if (count > Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength) {
      return {number, name + "第 " + std::to_string(number) + " 行超過 " +
                          std::to_string(Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength) + " 個字，不會出現"};
    }
    std::string where = name + "第 " + std::to_string(number) + " 行的";
    if (IsRomanized(reading)) {
      if (PhraseGrid(romanization, reading).empty()) return {number, where + "拼音「" + reading + "」無法辨識，不會出現"};
    } else if (!valid) {
      return {number, where + "注音「" + reading + "」無法辨識，不會出現"};
    }
  }
  return {0, ""};
}

struct Utf8Char {
  std::string_view bytes;
  uint32_t cp = 0;
};

std::vector<Utf8Char> SplitUtf8Chars(std::string_view text) {
  std::vector<Utf8Char> chars;
  for (size_t i = 0; i < text.size();) {
    size_t start = i;
    uint32_t cp = NextCodePoint(text, i);
    chars.push_back({text.substr(start, i - start), cp});
  }
  return chars;
}

struct BestPhrase {
  size_t charCount = 0;
  double score = -std::numeric_limits<double>::infinity();
  std::string reading;
};

// Resolves word-only lines ("林曉楓") in user phrase files by inferring Zhuyin readings from the
// dictionary via multi-character sub-phrase DP (disambiguating polyphones) with single-character
// unigram/mass fallback. Scans `lexiconContent` on demand (zero persistent RAM) only when at least
// one word-only line is present.
void ResolveWordOnlyFiles(std::string& phrases, std::string& excluded, std::string_view lexiconContent,
                          const FileReads& pages, std::pair<int, std::string>& phrasesErr,
                          std::pair<int, std::string>& excludedErr) {
  constexpr size_t kMaxSpan = Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength;
  std::unordered_map<std::string, BestPhrase> bestPhrases;
  std::unordered_set<uint32_t> neededChars;
  size_t maxWordBytes = 0;
  bool hasWordOnly = false;

  auto collect = [&](const std::string& text) {
    std::istringstream lines(text);
    for (std::string line; std::getline(lines, line);) {
      std::istringstream columns(line);
      std::string word, reading;
      if (!(columns >> word) || word[0] == '#' || (columns >> reading)) continue;
      hasWordOnly = true;
      auto chars = SplitUtf8Chars(word);
      if (chars.empty() || chars.size() > kMaxSpan) continue;
      for (size_t i = 0; i < chars.size(); i++) {
        if (CharModel::IsHan(chars[i].cp)) neededChars.insert(chars[i].cp);
        std::string sub;
        for (size_t j = i; j < chars.size(); j++) {
          sub.append(chars[j].bytes);
          auto [it, inserted] = bestPhrases.try_emplace(sub);
          if (inserted) {
            it->second.charCount = j - i + 1;
            maxWordBytes = std::max(maxWordBytes, sub.size());
          }
        }
      }
    }
  };
  collect(phrases);
  collect(excluded);
  if (!hasWordOnly) return;

  std::unordered_map<uint32_t, std::unordered_map<std::string, double>> fallbackMass;
  if (!bestPhrases.empty() && !lexiconContent.empty()) {
    std::string lookupKey;
    std::vector<uint32_t> cps;
    std::vector<std::string_view> syls;
    size_t pos = 0;
#if defined(__linux__) || defined(__APPLE__)
    size_t released = 0;
#endif
    while (pos < lexiconContent.size()) {
#if defined(__linux__) || defined(__APPLE__)
      constexpr size_t chunk = 1 << 20;
      if (pos - released >= chunk) {
        pages.release(released, chunk);
        released += chunk;
      }
#endif
      size_t eol = lexiconContent.find('\n', pos);
      std::string_view line = lexiconContent.substr(pos, eol == std::string_view::npos ? std::string_view::npos : eol - pos);
      pos = eol == std::string_view::npos ? lexiconContent.size() : eol + 1;
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      if (line.empty() || line[0] == '#' || line[0] == '_') continue;
      size_t sp1 = line.find(' ');
      if (sp1 == std::string_view::npos) continue;
      size_t sp2 = line.find(' ', sp1 + 1);
      if (sp2 == std::string_view::npos) continue;
      std::string_view reading = line.substr(0, sp1);
      std::string_view word = line.substr(sp1 + 1, sp2 - sp1 - 1);
      std::string_view scoreStr = line.substr(sp2 + 1);
      if (reading.empty() || word.empty() || scoreStr.empty() || scoreStr.size() >= 32) continue;

      bool checkPhrase = word.size() <= maxWordBytes;
      bool checkMass = !neededChars.empty() && reading.find(kSeparator) != std::string_view::npos;
      if (!checkPhrase && !checkMass) continue;

      char scoreBuf[32];
      std::memcpy(scoreBuf, scoreStr.data(), scoreStr.size());
      scoreBuf[scoreStr.size()] = '\0';
      double score = std::strtod(scoreBuf, nullptr);
      if (!std::isfinite(score)) continue;

      if (checkPhrase) {
        lookupKey.assign(word);
        auto it = bestPhrases.find(lookupKey);
        if (it != bestPhrases.end()) {
          size_t sylCount = static_cast<size_t>(std::count(reading.begin(), reading.end(), kSeparator)) + 1;
          if (sylCount == it->second.charCount && score > it->second.score) {
            it->second.score = score;
            it->second.reading.assign(reading);
          }
        }
      }
      if (checkMass) {
        cps.clear();
        bool anyNeeded = false;
        for (size_t idx = 0; idx < word.size();) {
          uint32_t cp = NextCodePoint(word, idx);
          cps.push_back(cp);
          if (neededChars.count(cp)) anyNeeded = true;
        }
        if (anyNeeded) {
          syls.clear();
          for (size_t s = 0;;) {
            size_t d = reading.find(kSeparator, s);
            syls.push_back(reading.substr(s, d == std::string_view::npos ? std::string_view::npos : d - s));
            if (d == std::string_view::npos) break;
            s = d + 1;
          }
          if (syls.size() == cps.size()) {
            double mass = std::pow(10.0, score);
            for (size_t i = 0; i < cps.size(); i++) {
              if (neededChars.count(cps[i])) fallbackMass[cps[i]][std::string(syls[i])] += mass;
            }
          }
        }
      }
    }
    pages.release(0, lexiconContent.size());
  }

  auto resolveOne = [&](std::string& text, const std::string& name, std::pair<int, std::string>& err) {
    std::istringstream lines(text);
    std::string out;
    std::string line;
    for (int number = 1; std::getline(lines, line); number++) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::istringstream columns(line);
      std::string word, reading;
      if (!(columns >> word) || word[0] == '#' || (columns >> reading)) {
        out += line + '\n';
        continue;
      }
      auto chars = SplitUtf8Chars(word);
      if (chars.empty()) {
        out += line + '\n';
        continue;
      }
      if (chars.size() > kMaxSpan) {
        if (err.first == 0) {
          err = {number, name + "第 " + std::to_string(number) + " 行超過 " + std::to_string(kMaxSpan) + " 個字，不會出現"};
        }
        out += '\n';
        continue;
      }
      size_t n = chars.size();
      std::vector<double> dp(n + 1, -std::numeric_limits<double>::infinity());
      std::vector<size_t> prev(n + 1, 0);
      std::vector<std::string> segReading(n + 1);
      dp[0] = 0.0;
      for (size_t i = 0; i < n; i++) {
        if (!std::isfinite(dp[i])) continue;
        std::string sub;
        for (size_t j = i; j < n; j++) {
          sub.append(chars[j].bytes);
          auto it = bestPhrases.find(sub);
          std::string foundReading;
          double foundScore = -std::numeric_limits<double>::infinity();
          if (it != bestPhrases.end() && !it->second.reading.empty()) {
            foundReading = it->second.reading;
            foundScore = it->second.score;
          } else if (j == i) {
            auto mit = fallbackMass.find(chars[i].cp);
            if (mit != fallbackMass.end() && !mit->second.empty()) {
              double bestMass = -1.0;
              for (const auto& [syl, mass] : mit->second) {
                if (mass > bestMass) {
                  bestMass = mass;
                  foundReading = syl;
                }
              }
              foundScore = -10.0;
            }
          }
          if (!foundReading.empty()) {
            // Prefer multi-character dictionary sub-phrases over independent single characters.
            size_t len = j - i + 1;
            double cand = dp[i] + foundScore + (len > 1 ? 2.0 * static_cast<double>(len - 1) : 0.0);
            if (cand > dp[j + 1]) {
              dp[j + 1] = cand;
              prev[j + 1] = i;
              segReading[j + 1] = std::move(foundReading);
            }
          }
        }
      }
      if (!std::isfinite(dp[n])) {
        if (err.first == 0) {
          size_t furthest = 0;
          for (size_t i = n; i > 0; i--) {
            if (std::isfinite(dp[i])) {
              furthest = i;
              break;
            }
          }
          err = {number, name + "第 " + std::to_string(number) + " 行的「" + std::string(chars[furthest].bytes) +
                             "」查不到讀音，請手動附上注音，否則不會出現"};
        }
        out += '\n';
        continue;
      }
      std::vector<std::string> parts;
      for (size_t cur = n; cur > 0; cur = prev[cur]) parts.push_back(segReading[cur]);
      std::reverse(parts.begin(), parts.end());
      std::string inferred;
      for (size_t i = 0; i < parts.size(); i++) {
        if (i > 0) inferred += kSeparator;
        inferred += parts[i];
      }
      out += word + ' ' + inferred + '\n';
    }
    text = std::move(out);
  };
  resolveOne(phrases, "自訂詞", phrasesErr);
  resolveOne(excluded, "排除詞", excludedErr);
}

}  // namespace

Lexicon::Lexicon() {
  setMacroConverter([](const std::string& value) { return ConvertMacro(value); });
}

void Lexicon::loadLanguageModel(const char* path) {
  if (!path) return;
  McBopomofo::MemoryMappedFile file;
  bool opened = file.open(path);
  auto database = [&] {
    return opened ? std::make_unique<McBopomofo::ParselessPhraseDB>(file.data(), file.length(), /*validate_pragma=*/true)
                  : nullptr;
  };
  McBopomofoLM::loadLanguageModel(database());
  rows_ = database();
  file_ = std::move(file);
  pages_.open(path, file_.data());
  flat_.load(std::string(path) + ".pklx", opened ? std::string_view(file_.data(), file_.length()) : std::string_view{}, pages_);
  readingPriorsOnce_ = std::make_unique<std::once_flag>();
  singleReadings_.clear();
  priorSyllablePool_.clear();
  priorSyllableOffsets_.clear();
  readingPriors_.clear();
  japanesePriors_.clear();
  tonelessIndex_.reset();
}

void Lexicon::scanDictionary(const VisitEntry& visit) const {
  if (flat_.loaded()) {
    flat_.scan(visit);
    return;
  }
  if (!file_.data()) return;
  std::string_view content(file_.data(), file_.length());
  size_t pos = 0;
#if defined(__linux__) || defined(__APPLE__)
  size_t released = 0;
#endif
  while (pos < content.size()) {
#if defined(__linux__) || defined(__APPLE__)
    constexpr size_t chunk = 1 << 20;
    if (pos - released >= chunk) {
      pages_.release(released, chunk);
      released += chunk;
    }
#endif
    const size_t offset = pos;
    size_t eol = content.find('\n', pos);
    std::string_view line = content.substr(pos, eol == std::string_view::npos ? std::string_view::npos : eol - pos);
    pos = eol == std::string_view::npos ? content.size() : eol + 1;
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    if (line.empty() || line[0] == '#' || line[0] == '_') continue;
    size_t sp1 = line.find(' ');
    if (sp1 == std::string_view::npos) continue;
    std::string_view reading = line.substr(0, sp1);
    size_t sp2 = line.find(' ', sp1 + 1);
    if (sp2 == std::string_view::npos) continue;
    std::string_view word = line.substr(sp1 + 1, sp2 - sp1 - 1);
    std::string_view scoreStr = line.substr(sp2 + 1);
    if (reading.empty() || word.empty() || scoreStr.empty() || scoreStr.size() >= 32) continue;
    char scoreBuf[32];
    std::memcpy(scoreBuf, scoreStr.data(), scoreStr.size());
    scoreBuf[scoreStr.size()] = '\0';
    double score = std::strtod(scoreBuf, nullptr);
    if (!std::isfinite(score)) continue;
    visit(reading, word, score, static_cast<uint32_t>(offset), UINT32_MAX);
  }
}

void Lexicon::ensureReadingPriors() const {
  std::call_once(*readingPriorsOnce_, [this] { buildReadingPriors(); });
}

void Lexicon::buildReadingPriors() const {
  singleReadings_.clear();
  priorSyllablePool_.clear();
  priorSyllableOffsets_.clear();
  readingPriors_.clear();
  if (!file_.data() || file_.length() == 0) return;

  {
    struct Prior {
      uint16_t sylId = 0;
      float single = -std::numeric_limits<float>::infinity();
      double mass = 0;
    };
    std::vector<std::string> syllables;
    std::unordered_map<std::string, uint16_t> syllableIds;
    syllableIds.reserve(2048);
    auto internSyllable = [&](std::string_view reading) -> uint16_t {
      std::string key(reading);
      auto [it, inserted] = syllableIds.emplace(std::move(key), static_cast<uint16_t>(syllables.size()));
      if (inserted) syllables.push_back(it->first);
      return it->second;
    };

    std::unordered_map<uint32_t, std::vector<Prior>> scores;
    scores.reserve(16384);
    auto prior = [&](uint32_t cp, std::string_view reading) -> Prior& {
      uint16_t sid = internSyllable(reading);
      auto& entries = scores[cp];
      for (auto& entry : entries) {
        if (entry.sylId == sid) return entry;
      }
      entries.push_back(Prior{sid, -std::numeric_limits<float>::infinity(), 0.0});
      return entries.back();
    };

    std::vector<uint32_t> cps;
    std::vector<std::string_view> syls;
    scanDictionary([&](std::string_view reading, std::string_view word, double score, uint32_t, uint32_t) {
      if (reading.find(kSeparator) == std::string_view::npos &&
          (singleReadings_.empty() || singleReadings_.back() != reading)) {
        singleReadings_.emplace_back(reading);
      }
      if (reading.find(kSeparator) == std::string_view::npos) {
        size_t idx = 0;
        uint32_t cp = NextCodePoint(word, idx);
        if (idx == word.size() && CharModel::IsHan(cp)) {
          auto& entry = prior(cp, reading);
          entry.single = std::max(entry.single, static_cast<float>(score));
        }
      } else {
        cps.clear();
        for (size_t idx = 0; idx < word.size();) cps.push_back(NextCodePoint(word, idx));
        syls.clear();
        for (size_t s = 0;;) {
          size_t d = reading.find(kSeparator, s);
          syls.push_back(reading.substr(s, d == std::string_view::npos ? std::string_view::npos : d - s));
          if (d == std::string_view::npos) break;
          s = d + 1;
        }
        if (syls.size() == cps.size() && syls.size() >= 2) {
          double mass = std::pow(10.0, score);
          for (size_t i = 0; i < cps.size(); i++) {
            if (CharModel::IsHan(cps[i])) prior(cps[i], syls[i]).mass += mass;
          }
        }
      }
    });

    struct RawEntry {
      uint32_t cp;
      double penalty;
      bool rare;
    };
    std::vector<std::vector<RawEntry>> bySyllable(syllables.size());
    for (const auto& [cp, readings] : scores) {
      if (readings.size() <= 1) continue;
      size_t singles = 0;
      double bestSingle = -std::numeric_limits<double>::infinity();
      double bestMass = 0;
      for (const auto& entry : readings) {
        if (std::isfinite(entry.single)) ++singles;
        bestSingle = std::max(bestSingle, static_cast<double>(entry.single));
        bestMass = std::max(bestMass, entry.mass);
      }
      if (singles <= 1) continue;

      std::string utf8;
      if (cp < 0x10000) {
        utf8 = {static_cast<char>(0xE0 | (cp >> 12)), static_cast<char>(0x80 | ((cp >> 6) & 0x3F)),
                static_cast<char>(0x80 | (cp & 0x3F))};
      } else {
        utf8 = {static_cast<char>(0xF0 | (cp >> 18)), static_cast<char>(0x80 | ((cp >> 12) & 0x3F)),
                static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), static_cast<char>(0x80 | (cp & 0x3F))};
      }

      for (const auto& [sid, sf, myMass] : readings) {
        if (!std::isfinite(sf)) continue;
        double s = sf;
        bool rare = false;
        double penalty = 0.0;
        if (!IsSandhiExemptReading(syllables[sid], utf8)) {
          double raw = s - bestSingle;
          if (raw <= kReadingDeadzone || s <= kReadingFloorScore) {
            penalty = raw;
            if (bestMass > 0.0) {
              double massRatio = myMass > 0.0 ? std::log10(myMass / bestMass) : -LatticeDecoder::kReadingCap;
              if (s <= kReadingFloorScore) penalty = std::min(penalty, kReadingMassWeight * massRatio);
              // A floor reading (-6.8) of a mid-frequency character (bestSingle < -3.3) can never
              // reach raw <= -kReadingCap (-3.5), so also flag exact-floor readings (<= -6.75)
              // whose single-char gap passes the deadzone and whose phrase mass is vanishingly
              // small (<= 1/250 of main), without flagging scored readings like 血 ㄒㄩㄝˋ (-6.62).
              const bool rareGap = raw <= -LatticeDecoder::kReadingCap
                                       ? s <= kReadingFloorScore && massRatio <= kRareMassRatio
                                       : s <= kExactReadingFloor && raw <= kReadingDeadzone &&
                                             massRatio <= kRareFloorMassRatio;
              rare = rareGap &&
                     std::string_view("的得地哪誰").find(utf8) == std::string_view::npos;
            }
          }
        }
        bySyllable[sid].push_back(RawEntry{cp, std::min(0.0, penalty), rare});
      }
    }

    singleReadings_.shrink_to_fit();
    // Build sorted syllable table and compact sorted PackedPrior vector.
    std::vector<uint16_t> order(syllables.size());
    for (size_t i = 0; i < order.size(); i++) order[i] = static_cast<uint16_t>(i);
    std::sort(order.begin(), order.end(), [&](uint16_t a, uint16_t b) { return syllables[a] < syllables[b]; });
    std::vector<uint16_t> sortedId(syllables.size(), 0);
    priorSyllableOffsets_.reserve(syllables.size() + 1);
    for (size_t i = 0; i < order.size(); i++) {
      sortedId[order[i]] = static_cast<uint16_t>(i);
      priorSyllableOffsets_.push_back(static_cast<uint32_t>(priorSyllablePool_.size()));
      priorSyllablePool_.append(syllables[order[i]]);
    }
    priorSyllableOffsets_.push_back(static_cast<uint32_t>(priorSyllablePool_.size()));
    priorSyllablePool_.shrink_to_fit();
    priorSyllableOffsets_.shrink_to_fit();

    for (size_t sid = 0; sid < bySyllable.size(); sid++) {
      const auto& entries = bySyllable[sid];
      if (entries.empty()) continue;
      double maxPen = -std::numeric_limits<double>::infinity();
      for (const auto& entry : entries) maxPen = std::max(maxPen, entry.penalty);
      double shift = maxPen < 0.0 ? -maxPen : 0.0;
      uint64_t prefix = static_cast<uint64_t>(sortedId[sid]) << 21;
      for (const auto& entry : entries) {
        double norm = std::min(0.0, entry.penalty + shift);
        if (norm < -1e-4 || entry.rare) {
          uint64_t key = prefix | (entry.cp & 0x1FFFFFu) | (entry.rare ? kPriorRareBit : 0ull);
          readingPriors_.push_back(PackedPrior{key, static_cast<float>(norm)});
        }
      }
    }
    std::sort(readingPriors_.begin(), readingPriors_.end(),
              [](const PackedPrior& a, const PackedPrior& b) { return (a.key & kPriorKeyMask) < (b.key & kPriorKeyMask); });
    readingPriors_.shrink_to_fit();
  }
  releasePages();
#ifdef __GLIBC__
  malloc_trim(0);
#elif defined(__APPLE__)
  malloc_zone_pressure_relief(nullptr, 0);
#endif
}

std::vector<JapaneseNames::Name> Lexicon::japaneseNames(const std::string& reading) {
  auto names = names_.lookup(reading);
  for (auto& word : japaneseContext_.longWords(reading)) {
    if (std::none_of(names.begin(), names.end(), [&](const auto& name) { return name.text == word; })) {
      names.push_back({std::move(word), "複合詞"});
    }
  }
  if (!names.empty()) {
    for (const auto& excluded : excludedPhrases_.getUnigrams(reading)) {
      std::erase_if(names, [&](const auto& name) { return name.text == excluded.value(); });
    }
  }
  return names;
}

void Lexicon::setJapanese(const std::string& penaltiesPath) {
  japanese_ = true;
  std::call_once(*readingPriorsOnce_, [] {});  // Japanese reads japanesePriors_ instead
  names_.load(penaltiesPath.empty() ? "" : Utf8(Path(penaltiesPath).parent_path() / "jmnedict.tsv"));
  if (!penaltiesPath.empty()) japaneseContext_.load(Utf8(Path(penaltiesPath).parent_path() / "japanese-context.bin"));
  singleReadings_.clear();
  priorSyllablePool_.clear();
  priorSyllableOffsets_.clear();
  readingPriors_.clear();
  japanesePriors_.clear();
  std::ifstream file(Path(penaltiesPath), std::ios::binary);
  for (std::string line; !penaltiesPath.empty() && std::getline(file, line);) {
    size_t tab = line.rfind('\t');
    if (tab != std::string::npos && tab > 0) {
      japanesePriors_.emplace_back(line.substr(0, tab), static_cast<float>(std::atof(line.c_str() + tab + 1)));
    }
  }
  std::sort(japanesePriors_.begin(), japanesePriors_.end(),
            [](const auto& a, const auto& b) { return a.first < b.first; });
  japanesePriors_.shrink_to_fit();
}

void Lexicon::releasePages() const {
  flat_.release();
  pages_.release(0, file_.length());
  japaneseContext_.releasePages();
  names_.releasePages();
}

std::shared_ptr<const TonelessIndex> Lexicon::tonelessIndex() const {
  if (!tonelessIndex_) tonelessIndex_ = TonelessIndex::Build(*this);
  return tonelessIndex_;
}

Lexicon::ReadingPrior Lexicon::readingPrior(const std::string& reading, const std::string& value) const {
  if (reading.empty() || value.empty() || reading[0] == '_' || (!japanese_ && reading.find(kSeparator) != std::string::npos)) {
    return {};
  }
  if (japanese_) {
    if (japanesePriors_.empty()) return {};
    thread_local std::string key;
    key.clear();
    key.append(reading);
    key.push_back('\t');
    key.append(value);
    auto it = std::lower_bound(japanesePriors_.begin(), japanesePriors_.end(), key,
                               [](const auto& entry, const std::string& k) { return entry.first < k; });
    if (it != japanesePriors_.end() && it->first == key) return ReadingPrior{it->second, false};
    return {};
  }
  ensureReadingPriors();
  if (readingPriors_.empty() || priorSyllableOffsets_.size() < 2) return {};
  size_t idx = 0;
  uint32_t cp = NextCodePoint(value, idx);
  if (idx != value.size() || cp > 0x1FFFFFu) return {};

  // Binary search sorted syllables.
  size_t sylCount = priorSyllableOffsets_.size() - 1;
  size_t lo = 0, hi = sylCount;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    std::string_view s(priorSyllablePool_.data() + priorSyllableOffsets_[mid],
                       priorSyllableOffsets_[mid + 1] - priorSyllableOffsets_[mid]);
    int cmp = s.compare(reading);
    if (cmp == 0) {
      uint64_t target = (static_cast<uint64_t>(mid) << 21) | cp;
      auto it = std::lower_bound(readingPriors_.begin(), readingPriors_.end(), target,
                                 [](const PackedPrior& p, uint64_t k) { return (p.key & kPriorKeyMask) < k; });
      if (it != readingPriors_.end() && (it->key & kPriorKeyMask) == target) {
        return ReadingPrior{it->penalty, (it->key & kPriorRareBit) != 0};
      }
      return {};
    }
    if (cmp < 0) lo = mid + 1;
    else hi = mid;
  }
  return {};
}

void Lexicon::loadUserPhrases(const std::string& path, const std::string& excludedPath, Romanization romanization, const std::string& aliases) {
  auto inZhuyin = [&](const std::string& text) {
    if (japanese_) return text;
    std::istringstream lines(text);
    std::string zhuyin;
    for (std::string line; std::getline(lines, line);) {
      std::istringstream columns(line);
      std::string word, reading;
      std::string grid = columns >> word >> reading && word[0] != '#' && IsRomanized(reading)
                             ? PhraseGrid(romanization, reading)
                             : "";
      if (grid.empty()) {
        zhuyin += line + '\n';
        continue;
      }
      constexpr size_t kMaxUserReadings = 1024;
      for (const std::string& alternative : ExpandAlternatives(grid)) {
        std::vector<std::string> readings{""};
        std::istringstream syllables(alternative);
        for (std::string syllable; std::getline(syllables, syllable, kSeparator);) {
          std::vector<std::string> toned;
          if (!syllable.empty() && syllable.back() == LatticeDecoder::kAnyTone) {
            syllable.pop_back();
            for (const char* mark : {"", "ˊ", "ˇ", "ˋ", "˙"}) {
              if (languageModel_.hasUnigrams(syllable + mark)) toned.push_back(syllable + mark);
            }
          }
          if (toned.empty()) toned.push_back(syllable);
          std::vector<std::string> next;
          for (const std::string& before : readings) {
            for (const std::string& one : toned) {
              if (next.size() < kMaxUserReadings) next.push_back(before.empty() ? one : before + kSeparator + one);
            }
          }
          readings = std::move(next);
        }
        for (const std::string& one : readings) zhuyin += word + ' ' + one + '\n';
      }
    }
    return zhuyin;
  };
  std::string phrases = StripBom(ReadWholeFile(path)), excluded = StripBom(ReadWholeFile(excludedPath));
  std::pair<int, std::string> phrasesInferErr{0, ""}, excludedInferErr{0, ""};
  if (!japanese_) {
    std::string_view lexiconContent = file_.data() ? std::string_view(file_.data(), file_.length()) : std::string_view();
    auto filter = [&](std::string& text) {
      std::istringstream lines(text);
      text.clear();
      for (std::string line; std::getline(lines, line);) {
        SharedPhrase phrase(line);
        if (!phrase.word.empty() && !phrase.reading.empty()) {
          bool enabled = romanization == Romanization::kNone ? phrase.zhuyin : phrase.pinyin;
          line = enabled ? phrase.word + " " + phrase.reading : "";
        }
        text += line + '\n';
      }
    };
    filter(phrases);
    filter(excluded);
    ResolveWordOnlyFiles(phrases, excluded, lexiconContent, pages_, phrasesInferErr, excludedInferErr);
  }
  if (japanese_ && !aliases.empty()) phrases += "\n" + aliases;
  std::string phrasesText = inZhuyin(phrases), excludedText = inZhuyin(excluded);
  userPhrases_.close();
  excludedPhrases_.close();
  userPhrasesText_ = std::move(phrasesText);
  McBopomofoLM::loadUserPhrases(userPhrasesText_.data(), userPhrasesText_.size());
  excludedPhrasesText_ = std::move(excludedText);
  McBopomofoLM::loadExcludedPhrases(excludedPhrasesText_.data(), excludedPhrasesText_.size());
  if (!japanese_) {
    auto earlier = [](const std::pair<int, std::string>& a, const std::pair<int, std::string>& b) {
      if (a.first == 0) return b;
      if (b.first == 0) return a;
      return a.first <= b.first ? a : b;
    };
    auto pErr = earlier(phrasesInferErr, FirstBadLine(phrases, "自訂詞", romanization));
    if (!pErr.second.empty()) {
      userPhrasesProblem_ = pErr.second;
    } else {
      userPhrasesProblem_ = earlier(excludedInferErr, FirstBadLine(excluded, "排除詞", romanization)).second;
    }
  }
  userReadings_.clear();
  std::istringstream lines(userPhrasesText_);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream columns(line);
    std::string word, reading;
    if (!(columns >> word >> reading) || word[0] == '#') continue;
    userReadings_.push_back(reading);
  }
  std::sort(userReadings_.begin(), userReadings_.end());
  userReadings_.erase(std::unique(userReadings_.begin(), userReadings_.end()), userReadings_.end());
  tonelessIndex_.reset();
}

void Lexicon::loadEmoji(const std::string& path) {
  emojiGroups_.clear();
  std::ifstream file(Path(path), std::ios::binary);
  emojiData_ = StripBom(std::string(std::istreambuf_iterator<char>(file), {}));
  emojiEntries_.clear();
  for (size_t pos = 0; pos < emojiData_.size();) {
    size_t nl = emojiData_.find('\n', pos);
    size_t end = nl == std::string::npos ? emojiData_.size() : nl;
    size_t lineEnd = end;
    if (lineEnd > pos && emojiData_[lineEnd - 1] == '\r') --lineEnd;
    size_t t1 = emojiData_.find('\t', pos);
    if (t1 < lineEnd) {
      size_t t2 = emojiData_.find('\t', t1 + 1);
      if (t2 < lineEnd && emojiData_.find('\t', t2 + 1) >= lineEnd) {
        std::string_view kind(emojiData_.data() + pos, t1 - pos);
        if (kind == "G") {
          emojiGroups_.emplace_back(emojiData_.substr(t1 + 1, t2 - (t1 + 1)),
                                    Split(emojiData_.substr(t2 + 1, lineEnd - (t2 + 1)), ' '));
        } else if (kind == "K") {
          emojiEntries_.push_back(EmojiEntry{
              static_cast<uint32_t>(t1 + 1),
              static_cast<uint32_t>(t2 - (t1 + 1)),
              static_cast<uint32_t>(t2 + 1),
              static_cast<uint32_t>(lineEnd - (t2 + 1)),
          });
        }
      }
    }
    pos = nl == std::string::npos ? emojiData_.size() : nl + 1;
  }
  // Keep the last entry for duplicate keys (matching unordered_map::operator[]=).
  std::stable_sort(emojiEntries_.begin(), emojiEntries_.end(), [&](const EmojiEntry& a, const EmojiEntry& b) {
    return emojiSlice(a.keyOff, a.keyLen) < emojiSlice(b.keyOff, b.keyLen);
  });
  if (!emojiEntries_.empty()) {
    size_t write = 0;
    for (size_t i = 0; i < emojiEntries_.size(); i++) {
      if (i + 1 < emojiEntries_.size() &&
          emojiSlice(emojiEntries_[i].keyOff, emojiEntries_[i].keyLen) ==
              emojiSlice(emojiEntries_[i + 1].keyOff, emojiEntries_[i + 1].keyLen)) {
        continue;
      }
      emojiEntries_[write++] = emojiEntries_[i];
    }
    emojiEntries_.resize(write);
  }
  emojiEntries_.shrink_to_fit();
  tonelessIndex_.reset();
}

const Lexicon::EmojiEntry* Lexicon::findEmoji(std::string_view reading) const {
  auto it = std::lower_bound(emojiEntries_.begin(), emojiEntries_.end(), reading,
                             [&](const EmojiEntry& e, std::string_view k) { return emojiSlice(e.keyOff, e.keyLen) < k; });
  if (it != emojiEntries_.end() && emojiSlice(it->keyOff, it->keyLen) == reading) return &*it;
  return nullptr;
}

std::vector<Formosa::Gramambular2::LanguageModel::Unigram> Lexicon::getUnigrams(const std::string& key) {
  using Unigram = Formosa::Gramambular2::LanguageModel::Unigram;
  std::vector<Unigram> unigrams;
  auto list = [&unigrams](const std::vector<std::string>& values) {
    for (size_t i = 0; i < values.size(); i++) unigrams.emplace_back(values[i], -1e-4 * static_cast<double>(i));
    return unigrams;
  };
  if (key == kEmojiGroups || key == kEmojiGroupsAlone) {
    std::vector<std::string> names;
    if (key == kEmojiGroups) {
      for (const Unigram& symbol : McBopomofoLM::getUnigrams("_punctuation_~")) names.push_back(symbol.value());
    }
    for (const auto& group : emojiGroups_) names.push_back(group.first);
    return list(names);
  }
  if (key.rfind(kEmojiList, 0) == 0) {
    size_t group = std::strtoul(key.c_str() + sizeof(kEmojiList) - 1, nullptr, 10);
    return group < emojiGroups_.size() ? list(emojiGroups_[group].second) : unigrams;
  }
  if (IsLiteral(key)) return {Unigram(key.substr(sizeof(kLiteral) - 1), 0)};
  if (!japanese_) {
    if (auto marks = Punctuation::Marks(key); !marks.empty()) {
      const std::string& userKey = Punctuation::UserReading(key);
      std::unordered_set<std::string> excludedValues;
      for (const Unigram& u : excludedPhrases_.getUnigrams(userKey)) excludedValues.insert(u.value());
      std::unordered_set<std::string> inserted;
      unigrams = filterAndTransformUnigrams(userPhrases_.getUnigrams(userKey), excludedValues, inserted);
      std::vector<Unigram> built;
      built.reserve(marks.size());
      for (std::string_view mark : marks) built.emplace_back(std::string(mark), 0.0);
      auto rest = filterAndTransformUnigrams(built, excludedValues, inserted);
      unigrams.insert(unigrams.end(), std::make_move_iterator(rest.begin()), std::make_move_iterator(rest.end()));
      return unigrams;
    }
  }
  // Keep the upstream precedence and score adjustment for user overlays.
  if (!flat_.loaded() || key == " " || userPhrases_.hasUnigrams(key) || excludedPhrases_.hasUnigrams(key)) {
    unigrams = McBopomofoLM::getUnigrams(key);
  } else {
    const auto range = flat_.find(key);
    unigrams.reserve(range.end - range.first);
    for (uint32_t i = range.first; i < range.end; ++i) {
      const auto item = flat_.entry(i);
      unigrams.emplace_back(std::string(item.value), item.score);
    }
    std::unordered_set<std::string> inserted;
    unigrams = filterAndTransformUnigrams(unigrams, {}, inserted);
  }
  if (!japanese_) {
    auto hidden = [&](const Unigram& unigram) {
      return IsSimplifiedCharacter(unigram.value()) && !isUserPhrase(key, unigram.value());
    };
    // hasUnigrams() promises a word: a reading left with none (the rest excluded) keeps them.
    if (!std::all_of(unigrams.begin(), unigrams.end(), hidden)) std::erase_if(unigrams, hidden);
  }
  for (Unigram& unigram : unigrams) {
    if (!japanese_ && IsOutsideBig5Character(unigram.value()) && !isUserPhrase(key, unigram.value())) {
      unigram = Unigram(unigram.value(), unigram.score() - kOutsideBig5Penalty, unigram.rawValue());
    }
  }
  for (size_t i = 0; juche_ && i < unigrams.size(); i++) {
    const std::string& raw = unigrams[i].rawValue();
    if (!IsMacro(raw) || !(raw.ends_with("_MEDIUM_JAPANESE") || raw.ends_with("_YEAR_JAPANESE"))) continue;
    std::string macro = raw.substr(0, raw.size() - std::string_view("JAPANESE").size()) + "JUCHE";
    std::string value = convertMacro(macro);
    if (value == macro) continue;
    Unigram juche(value, unigrams[i].score(), macro);
    unigrams.insert(unigrams.begin() + static_cast<ptrdiff_t>(++i), std::move(juche));
  }
  if (japanese_ && !key.empty() && key[0] != '_') {
    std::string hiragana, katakana;
    for (size_t at = 0; at < key.size();) {
      char32_t c = NextCodePoint(key, at);
      if (c == U'-') continue;
      for (std::string* form : {&hiragana, &katakana}) {
        char32_t kana = form == &katakana && c >= U'ぁ' && c <= U'ゖ' ? c + 0x60 : c;
        *form += {static_cast<char>(0xe0 | kana >> 12), static_cast<char>(0x80 | (kana >> 6 & 0x3f)),
                  static_cast<char>(0x80 | (kana & 0x3f))};
      }
    }
    auto kanji = SingleKanji::Lookup(hiragana);
    bool manualOnly = unigrams.empty();
    if (manualOnly && kanji.empty()) return unigrams;
    for (const std::string& form : {hiragana, katakana}) {
      bool known = std::any_of(unigrams.begin(), unigrams.end(), [&form](const Unigram& unigram) { return unigram.value() == form; });
      if (!known) unigrams.emplace_back(form, manualOnly ? SingleKanji::kManualScore : kEmojiScore);
    }
    // Keep the normal dictionary order. Manual alternatives must be present
    // in the grid for overrideCandidate, but never compete on frequency.
    if (!kanji.empty()) {
      std::unordered_set<std::string> seen;
      for (const auto& word : unigrams) seen.insert(word.value());
      for (const auto& word : excludedPhrases_.getUnigrams(key)) seen.insert(word.value());
      for (size_t pos = 0; pos < kanji.size();) {
        auto word = EncodeUtf8(NextCodePoint(kanji, pos));
        if (seen.insert(word).second) unigrams.emplace_back(word, SingleKanji::kManualScore);
      }
    }
  }
  const EmojiEntry* offered = findEmoji(key);
  if (!offered) return unigrams;
  std::string_view vals = emojiSlice(offered->valOff, offered->valLen);
  for (size_t s = 0; s < vals.size();) {
    size_t sp = vals.find(' ', s);
    std::string_view emoji = vals.substr(s, sp == std::string_view::npos ? std::string_view::npos : sp - s);
    s = sp == std::string_view::npos ? vals.size() : sp + 1;
    if (emoji.empty()) continue;
    bool known = std::any_of(unigrams.begin(), unigrams.end(), [emoji](const Unigram& unigram) { return unigram.value() == emoji; });
    if (!known) unigrams.emplace_back(std::string(emoji), kEmojiScore);
  }
  return unigrams;
}

bool Lexicon::isUserPhrase(const std::string& reading, const std::string& value) {
  auto own = userPhrases_.getUnigrams(Punctuation::UserReading(reading));
  return std::any_of(own.begin(), own.end(), [&](const auto& unigram) { return unigram.value() == value; });
}

bool Lexicon::hasUnigrams(const std::string& key) {
  if (key == kEmojiGroups || key == kEmojiGroupsAlone) return !emojiGroups_.empty();
  if (key.rfind(kEmojiList, 0) == 0) return std::strtoul(key.c_str() + sizeof(kEmojiList) - 1, nullptr, 10) < emojiGroups_.size();
  if (key.rfind(kLiteral, 0) == 0) return IsLiteral(key);
  if (!japanese_ && !Punctuation::Marks(key).empty()) {
    return !excludedPhrases_.hasUnigrams(Punctuation::UserReading(key)) || !getUnigrams(key).empty();
  }
  if (flat_.loaded() && key != " " && !excludedPhrases_.hasUnigrams(key)) {
    const auto range = flat_.find(key);
    return range.first != range.end || userPhrases_.hasUnigrams(key) || findEmoji(key) != nullptr;
  }
  return McBopomofoLM::hasUnigrams(key) || findEmoji(key) != nullptr;
}

std::vector<std::string> Lexicon::matchingReadings(const std::string& prefix, size_t length) const {
  std::vector<std::string> result;
  if (flat_.loaded() && (length != 1 || singleReadings_.empty())) {
    flat_.readings(prefix, length, result);
    for (auto it = std::lower_bound(userReadings_.begin(), userReadings_.end(), prefix);
         it != userReadings_.end() && it->starts_with(prefix); ++it) {
      if (result.empty() || result.back() != *it) result.push_back(*it);
    }
  } else {
    const auto rows = length == 1 ? singleReadingsStartingWith(prefix) : rowsStartingWith(prefix);
    for (auto row : rows) {
      auto key = row.substr(0, row.find(' '));
      if (result.empty() || result.back() != key) result.emplace_back(key);
    }
  }
  return result;
}

std::vector<std::string_view> Lexicon::singleReadingsStartingWith(const std::string& prefix) const {
  std::vector<std::string_view> keys;
  if (singleReadings_.empty() || prefix.empty() || prefix.front() == '_') {
    // Before the prior table is built, avoid forcing a dictionary scan.
    for (auto row : rowsStartingWith(prefix)) {
      auto key = row.substr(0, row.find(' '));
      if (key.find(kSeparator) == std::string_view::npos && (keys.empty() || keys.back() != key)) keys.push_back(key);
    }
    return keys;
  }
  auto append = [&](const std::vector<std::string>& list) {
    for (auto it = std::lower_bound(list.begin(), list.end(), prefix);
         it != list.end() && it->starts_with(prefix); ++it) {
      if (it->find(kSeparator) == std::string::npos) keys.push_back(*it);
    }
  };
  append(singleReadings_);
  append(userReadings_);
  return keys;
}

std::vector<std::string_view> Lexicon::rowsStartingWith(const std::string& prefix) const {
  std::vector<std::string_view> rows = rows_ ? rows_->findRows(prefix) : std::vector<std::string_view>{};
  for (auto it = std::lower_bound(userReadings_.begin(), userReadings_.end(), prefix);
       it != userReadings_.end() && it->compare(0, prefix.size(), prefix) == 0; ++it) {
    rows.push_back(*it);
  }
  return rows;
}

}  // namespace ProjectKey
