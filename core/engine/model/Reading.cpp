#include "model/Reading.h"

#include <algorithm>
#include <array>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace ProjectKey {

using Formosa::Mandarin::BopomofoSyllable;

namespace {

constexpr const char* kTable =
#include "model/RomanizationTable.inc"
    ;

struct Spellings {
  std::unordered_map<std::string, std::vector<std::string>> whole;      // letters -> the syllables they spell
  std::vector<std::pair<std::string, std::string>> initials;            // letters and the initial they spell, in table order
  std::unordered_set<std::string> prefixes;                             // of every spelling, whole or initial
  std::unordered_map<std::string, std::vector<std::string>> spelledBy;  // a syllable -> its spellings, toneless
  std::unordered_map<std::string, std::string> toned;                   // 國語羅馬字: syllable + tone mark -> first spelling
  std::unordered_map<std::string, std::string> initialSpelled;          // an initial -> its first spelling
};

const std::array<Spellings, kRomanizations>& Tables() {
  static const std::array<Spellings, kRomanizations> tables = [] {
    std::array<Spellings, kRomanizations> made;
    std::istringstream rows(kTable);
    std::string row;
    while (std::getline(rows, row)) {
      std::istringstream fields(row);
      std::string syllable;
      if (!(fields >> syllable)) continue;
      bool initial = syllable[0] == '*';
      if (initial) syllable.erase(0, 1);
      for (size_t system = 0; system < kRomanizations; system++) {
        std::string column;
        fields >> column;
        if (column == "-") continue;
        Spellings& spellings = made[system];
        std::istringstream tones(column);
        std::string group;
        for (int tone = 1; std::getline(tones, group, '|'); tone++) {
          std::istringstream alternatives(group);
          std::string letters;
          while (std::getline(alternatives, letters, ',')) {
            for (size_t length = 1; length <= letters.size(); length++) spellings.prefixes.insert(letters.substr(0, length));
            if (!initial) {
              spellings.whole[letters].push_back(syllable + Reading::ToneMark(tone));
              if (tone == 1) spellings.spelledBy[syllable].push_back(letters);
              spellings.toned.emplace(syllable + Reading::ToneMark(tone), letters);
            } else {
              spellings.initialSpelled.emplace(syllable, letters);
              spellings.initials.emplace_back(letters, syllable);
            }
          }
        }
      }
    }
    return made;
  }();
  return tables;
}

const Spellings& SpellingsOf(Romanization romanization) { return Tables()[static_cast<size_t>(romanization) - 1]; }

std::string TakeTone(std::string& symbols) {
  for (const std::string mark : {"ˊ", "ˇ", "ˋ", "˙"}) {
    if (symbols.ends_with(mark)) {
      symbols.erase(symbols.size() - mark.size());
      return mark;
    }
  }
  return "";
}

}  // namespace

const char* Reading::ToneMark(int tone) {
  static const char* const kMarks[] = {"", "", "ˊ", "ˇ", "ˋ", "˙"};
  return tone >= 2 && tone <= 5 ? kMarks[tone] : "";
}

bool Reading::IsPrefix(Romanization r, const std::string& letters) {
  if (r == Romanization::kNone || letters.empty()) return false;
  return SpellingsOf(r).prefixes.count(letters) > 0;
}

const std::vector<std::string>& Reading::WholeSyllables(Romanization r, const std::string& letters) {
  static const std::vector<std::string> kEmpty;
  if (r == Romanization::kNone || letters.empty()) return kEmpty;
  const auto& whole = SpellingsOf(r).whole;
  auto it = whole.find(letters);
  return it != whole.end() ? it->second : kEmpty;
}

std::vector<std::string> Reading::AllSpellings(Romanization r) {
  std::vector<std::string> spellings;
  if (r == Romanization::kNone) return spellings;
  const auto& whole = SpellingsOf(r).whole;
  spellings.reserve(whole.size());
  for (const auto& [letters, syllables] : whole) {
    if (!letters.empty() && !syllables.empty()) spellings.push_back(letters);
  }
  std::sort(spellings.begin(), spellings.end());
  return spellings;
}

std::vector<std::string> Reading::InitialsFor(Romanization r, const std::string& letters) {
  std::vector<std::string> initials;
  if (r == Romanization::kNone || letters.empty()) return initials;
  const Spellings& spellings = SpellingsOf(r);
  for (bool exact : {true, false}) {
    for (const auto& [spelling, initial] : spellings.initials) {
      if ((exact ? spelling == letters : spelling.starts_with(letters)) &&
          std::find(initials.begin(), initials.end(), initial) == initials.end()) {
        initials.push_back(initial);
      }
    }
  }
  return initials;
}

std::vector<std::string> Reading::CompletionSyllables(Romanization r, const std::string& letters) {
  std::vector<std::string> found;
  if (r == Romanization::kNone || letters.empty()) return found;
  for (const auto& [symbols, spellings] : SpellingsOf(r).spelledBy) {
    if (std::any_of(spellings.begin(), spellings.end(), [&](const std::string& s) { return s.starts_with(letters); })) {
      found.push_back(symbols);
    }
  }
  std::sort(found.begin(), found.end());
  return found;
}

size_t Reading::MaxSpellingLength(Romanization r) {
  if (r == Romanization::kNone) return 0;
  if (IsShuangpin(r)) return 2;
  static const std::array<size_t, kRomanizations> kMax = [] {
    std::array<size_t, kRomanizations> out{};
    const auto& tables = Tables();
    for (size_t i = 0; i < kRomanizations; i++) {
      size_t m = 0;
      for (const std::string& p : tables[i].prefixes) m = std::max(m, p.size());
      out[i] = m;
    }
    return out;
  }();
  return kMax[static_cast<size_t>(r) - 1];
}

std::string Reading::DisplaySpelling(Romanization r, const std::string& rawKeys) {
  if (!IsShuangpin(r) || rawKeys.empty()) return rawKeys;
  std::string body = rawKeys;
  std::string toneSuffix;
  if (body.size() >= 2 && (body.back() == '1' || ToneOf(body.back()))) {
    if (body.back() != '1') toneSuffix.push_back(body.back());
    body.pop_back();
  }
  const auto& whole = WholeSyllables(r, body);
  if (!whole.empty()) {
    std::string spelled = Spell(Romanization::kHanyu, whole[0]);
    if (!spelled.empty()) return spelled + toneSuffix;
  }
  auto initials = InitialsFor(r, body);
  if (!initials.empty()) {
    std::string spelled = Spell(Romanization::kHanyu, initials[0] + std::string(kInitialSuffix));
    if (!spelled.empty()) return spelled + toneSuffix;
  }
  return rawKeys;
}

std::vector<BopomofoSyllable> Reading::Parse(Romanization romanization, const std::string& letters, bool* whole) {
  const Spellings& spellings = SpellingsOf(romanization);
  std::vector<BopomofoSyllable> found;
  auto syllables = spellings.whole.find(letters);
  if (syllables != spellings.whole.end()) {
    for (const std::string& symbols : syllables->second) found.push_back(BopomofoSyllable::FromComposedString(symbols));
  } else if (!letters.empty()) {
    for (const std::string& initial : InitialsFor(romanization, letters)) {
      found.push_back(BopomofoSyllable::FromComposedString(initial));
    }
  }
  if (whole) *whole = syllables != spellings.whole.end();
  return found;
}

std::string Reading::inputSpelling(Romanization romanization, std::string syllable) {
  if (romanization == Romanization::kGwoyeu) return Spell(romanization, syllable);
  TakeTone(syllable);
  const auto& table = SpellingsOf(romanization).spelledBy;
  auto it = table.find(syllable);
  return it == table.end() ? "" : it->second.front();
}

std::string Reading::Spell(Romanization romanization, const std::string& syllable) {
  if (romanization == Romanization::kNone) return "";
  if (romanization >= Romanization::kMicrosoft) romanization = Romanization::kHanyu;
  const Spellings& spellings = SpellingsOf(romanization);
  std::string symbols = syllable;
  bool anyTone = !symbols.empty() && symbols.back() == '*';
  bool initialOnly = symbols.ends_with(kInitialSuffix);
  if (anyTone) symbols.resize(symbols.size() - (initialOnly ? 2 : 1));
  std::string tone = TakeTone(symbols);
  std::vector<std::string> alternatives;
  std::istringstream parts(symbols);
  for (std::string part; std::getline(parts, part, kOr);) alternatives.push_back(part);
  if (alternatives.empty()) return "";
  if (romanization == Romanization::kGwoyeu && !anyTone) {
    auto spelled = spellings.toned.find(alternatives[0] + tone);
    return spelled == spellings.toned.end() ? "" : spelled->second;
  }
  if (initialOnly) {
    auto initial = spellings.initialSpelled.find(alternatives[0]);
    return initial == spellings.initialSpelled.end() ? "" : initial->second;
  }
  std::string letters;
  if (auto spelled = spellings.spelledBy.find(alternatives[0]); spelled != spellings.spelledBy.end()) {
    letters = spelled->second[0];
    for (const std::string& candidate : spelled->second) {
      bool shared = std::all_of(alternatives.begin() + 1, alternatives.end(), [&](const std::string& other) {
        auto others = spellings.spelledBy.find(other);
        return others != spellings.spelledBy.end() &&
               std::find(others->second.begin(), others->second.end(), candidate) != others->second.end();
      });
      if (shared) {
        letters = candidate;
        break;
      }
    }
  } else if (auto initial = spellings.initialSpelled.find(alternatives[0]); initial != spellings.initialSpelled.end()) {
    letters = initial->second;
  } else {
    return "";
  }
  for (int digit = 2; digit <= 5; digit++) {
    if (!anyTone && tone == ToneMark(digit)) letters += static_cast<char>('0' + digit);
  }
  return letters;
}

std::string Reading::ToGridReading(Romanization romanization, std::string reading) {
  if (romanization == Romanization::kNone) return "";
  if (romanization >= Romanization::kMicrosoft) romanization = Romanization::kHanyu;
  for (char& c : reading) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  std::string grid;
  std::istringstream syllables(reading);
  for (std::string letters; std::getline(syllables, letters, '-');) {
    if (letters.empty()) return "";
    char last = letters.back();
    bool toned = last == '1' || ToneOf(last);
    if (toned) letters.pop_back();
    const auto& whole = WholeSyllables(romanization, letters);
    if (whole.empty()) return "";
    std::string first = whole[0];
    std::string inherentTone = TakeTone(first);
    bool spelled = !inherentTone.empty();
    if (toned && spelled) return "";
    std::string symbols = first;
    for (size_t i = 1; i < whole.size(); i++) {
      std::string other = whole[i];
      TakeTone(other);
      symbols += kOr + other;
    }
    std::string tone = toned ? ToneMark(ToneOf(last)) : spelled ? inherentTone : "*";
    grid += (grid.empty() ? "" : "-") + symbols + tone;
  }
  return grid;
}

}  // namespace ProjectKey
