// The search in every settings window (docs/settings-search.md): which settings a query means. Each
// window lists the settings it shows; what matches, how loosely and in what order is decided here only.
#pragma once

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "common/InterfaceMessages.h"
#include "common/SettingsSearchTerms.h"
#include "common/Utf8.h"

namespace ProjectKey {
namespace SettingsSearch {

// Text without case, width, spacing or punctuation. `starts` marks where a word begins.
struct Folded {
  std::u32string text;
  std::vector<bool> starts;
};

inline bool Latin(char32_t c) { return c < 0x80; }

inline Folded Fold(std::string_view source) {
  Folded out;
  bool apart = true;
  auto add = [&](char32_t c) {
    out.starts.push_back(apart || Latin(c) != Latin(out.text.back()));
    out.text += c;
    apart = false;
  };
  for (size_t i = 0; i < source.size();) {
    char32_t c = NextCodePoint(source, i);
    if (c >= 0xff01 && c <= 0xff5e) c -= 0xfee0;  // full width
    if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (c >= 0x30a1 && c <= 0x30f6) c -= 0x60;  // katakana
    if (c == U'臺') c = U'台';  // written either way, as 全形 and 全型
    if (c == U'型') c = U'形';
    if (c == U'紀') c = U'記';
    // macOS writes its keys as symbols.
    const char* key = c == U'⇧' ? "shift" : c == U'⌃' ? "ctrl" : c == U'⌥' ? "option" : c == U'⌘' ? "command"
                    : c == U'⇥' ? "tab" : c == U'⇪' ? "capslock" : c == U'⌦' ? "delete" : nullptr;
    if (key) {
      apart = true;
      for (; *key; key++) add(static_cast<unsigned char>(*key));
      apart = true;
      continue;
    }
    // \ and ~ are keys with settings of their own.
    bool symbol = c < 0x80 ? !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '\\' && c != '~'
                           : c == 0xa0 || c == 0xb7 || (c >= 0x2000 && c <= 0x206f) || (c >= 0x3000 && c <= 0x303f && c != U'々');
    if (symbol) apart = true;
    else add(c);
  }
  return out;
}

// How well text has the word as typed: 3 is all of it, 2 begins it, 1 begins a word, 0 is within one, -1 lacks it.
// One or two letters are within too many words to count there.
inline int Literal(const std::u32string& word, const Folded& in) {
  int best = -1;
  for (size_t at = in.text.find(word); at != in.text.npos; at = in.text.find(word, at + 1)) {
    int found = at == 0 ? (word.size() == in.text.size() ? 3 : 2) : in.starts[at] ? 1 : 0;
    if (found == 0 && word.size() <= 2 && Latin(word[0])) continue;
    best = std::max(best, found);
  }
  return best;
}

// What the word may differ by: 1 for each character it leaves out, 2 for a wrong, extra or swapped one.
// A Han character says as much as several letters, so fewer of them stand a difference.
inline int Allowance(const std::u32string& word) {
  if (std::all_of(word.begin(), word.end(), [](char32_t c) { return c >= '0' && c <= '9'; })) return 0;
  size_t size = word.size();
  auto letter = [](char32_t c) { return Latin(c) || (c >= 0x3041 && c <= 0x30ff); };  // a kana says little more
  if (std::all_of(word.begin(), word.end(), letter)) return size < 4 ? 0 : size < 8 ? 2 : 4;
  return size < 2 ? 0 : size == 2 ? 1 : size < 5 ? 2 : 4;
}

// The least the word differs by from any stretch of text; past the allowance, -1. Edit distance whose
// first row is free wherever a stretch may start: anywhere in Han, at a word's start in letters.
inline int Difference(const std::u32string& word, const Folded& in) {
  const int allowed = Allowance(word), never = 1000;
  if (allowed == 0) return -1;
  const size_t n = in.text.size();
  std::vector<int> before, last(n + 1), row(n + 1);
  for (size_t j = 0; j <= n; j++) last[j] = !Latin(word[0]) || (j < n && in.starts[j]) ? 0 : never;
  for (size_t i = 1; i <= word.size(); i++) {
    row[0] = last[0] + 2;
    for (size_t j = 1; j <= n; j++) {
      row[j] = std::min({last[j - 1] + (word[i - 1] == in.text[j - 1] ? 0 : 2), last[j] + 2, row[j - 1] + 1});
      if (i > 1 && j > 1 && word[i - 1] == in.text[j - 2] && word[i - 2] == in.text[j - 1]) row[j] = std::min(row[j], before[j - 2] + 2);
    }
    before = last;
    last.swap(row);
  }
  int least = *std::min_element(last.begin(), last.end());
  return least <= allowed ? least : -1;
}

// 設定 as a query says it, after a word (字體設定) or on its own.
inline constexpr const char32_t* kSettingWords[] = {U"設定", U"设置", U"设定"};

// Whether the word only makes the query a sentence.
inline bool Filler(const std::u32string& word) {
  static constexpr const char32_t* kFillers[] = {U"a", U"an", U"the", U"to", U"of", U"for", U"in", U"on", U"off", U"and", U"or", U"my",
                                                 U"how", U"do", U"i", U"turn", U"change", U"set", U"setting"};
  auto same = [&](const char32_t* other) { return word == other; };
  return std::any_of(std::begin(kFillers), std::end(kFillers), same) || std::any_of(std::begin(kSettingWords), std::end(kSettingWords), same);
}

// The query's words, all of which a setting has to match, without what only makes it a sentence.
inline std::vector<std::u32string> Words(std::string_view query) {
  std::vector<std::u32string> words;
  bool apart = true;
  for (size_t i = 0; i < query.size();) {
    size_t from = i;
    char32_t c = NextCodePoint(query, i);
    std::u32string part = Fold(query.substr(from, i - from)).text;  // empty for what separates words
    if (c == U'的' || c == U'の') part.clear();  // 候選字的顏色, 候補の色
    if (!part.empty()) {
      if (apart) words.emplace_back();
      words.back() += part;
    }
    apart = part.empty();
  }
  for (std::u32string& word : words) {
    for (const char32_t* setting : kSettingWords) {
      if (word.size() > 2 && word.ends_with(setting)) word.resize(word.size() - 2);
    }
    if (word.size() > 3 && std::all_of(word.begin(), word.end(), Latin) && word.back() == 's') word.pop_back();  // a plural
  }
  if (!std::all_of(words.begin(), words.end(), Filler)) std::erase_if(words, Filler);
  return words;
}

// Calls each with every part of text between separators.
template <typename Each>
void ForEachPart(std::string_view text, std::string_view separator, Each each) {
  while (!text.empty()) {
    std::string_view part = text.substr(0, text.find(separator));
    each(part);
    text.remove_prefix(std::min(text.size(), part.size() + separator.size()));
  }
}

// What a match counts by where it is, before how good it is: Literal's 0 to 3 more, Difference's 1 to 4 less.
struct Weight {
  int literal;
  int close;
};
inline constexpr Weight kTitle{20, 9}, kCalled{15, 4}, kOther{10, 4};

// How well one setting has each of the words, at best; -1 for not at all.
class Match {
 public:
  explicit Match(const std::vector<std::u32string>& words) : words_(words), literal_(words.size(), -1), close_(words.size(), -1) {}

  void Add(std::string_view source, Weight weight) {
    const Folded text = Fold(source);
    for (size_t i = 0; i < words_.size(); i++) {
      if (int found = Literal(words_[i], text); found >= 0) literal_[i] = std::max(literal_[i], weight.literal + found);
      else if (int off = Difference(words_[i], text); off >= 0) close_[i] = std::max(close_[i], weight.close - off);
    }
  }

  // The scores of all the words together; -1 when one is missing.
  int literal() const { return Sum(literal_); }
  int close() const {
    std::vector<int> either(words_.size());
    for (size_t i = 0; i < either.size(); i++) either[i] = std::max(literal_[i], close_[i]);
    return Sum(either);
  }

 private:
  static int Sum(const std::vector<int>& scores) {
    int sum = 0;
    for (int score : scores) {
      if (score < 0) return -1;
      sum += score;
    }
    return sum;
  }

  const std::vector<std::u32string>& words_;
  std::vector<int> literal_, close_;
};

// The text in every language of the interface.
inline void AddTranslated(Match& match, const std::string& source, Weight weight) {
  match.Add(source, weight);
  for (int language = 1; language < static_cast<int>(std::size(Interface::messages[0])); language++) {
    const char* shown = Interface::Translate(source.c_str(), language);
    if (shown != source.c_str()) match.Add(shown, weight);
  }
}

// What else each region calls the setting of this title.
inline void AddCalled(Match& match, std::string_view title) {
  const Folded name = Fold(title);
  for (const Term& term : kTerms) {
    if (name.text.find(Fold(term.title).text) == name.text.npos) continue;
    for (const char* names : term.names) ForEachPart(names, "、", [&](std::string_view called) { match.Add(called, kCalled); });
  }
}

}  // namespace SettingsSearch

// A setting's line for FindSettings: its title, then what else it says. A line break within one of them
// would make it two settings.
inline std::string SettingLine(const std::vector<std::string>& texts) {
  std::string line;
  for (const std::string& text : texts) line += (line.empty() ? "" : "\t") + text;
  std::replace(line.begin(), line.end(), '\n', '\t');
  return line + '\n';
}

// The settings a query means, best first, as their lines' numbers. A line of `settings` is one setting:
// its title, then what else it says (page, group, detail, options), separated by tabs, as the Traditional
// Chinese the interface messages have. Every language of the interface matches, whichever one shows.
inline std::vector<size_t> FindSettings(std::string_view query, std::string_view settings) {
  using namespace SettingsSearch;
  const std::vector<std::u32string> words = Words(query);
  if (words.empty()) return {};

  struct Found {
    size_t line;
    int score;
  };
  std::vector<Found> literal, close;
  size_t line = 0;
  ForEachPart(settings, "\n", [&](std::string_view setting) {
    Match match(words);
    bool title = true;
    ForEachPart(setting, "\t", [&](std::string_view text) {
      AddTranslated(match, std::string(text), title ? kTitle : kOther);
      if (title) AddCalled(match, text);
      title = false;
    });
    if (int score = match.literal(); score >= 0) literal.push_back({line, score});
    else if (score = match.close(); score >= 0) close.push_back({line, score});
    line++;
  });
  // A loose match is a guess, worth showing only where nothing has the words as typed.
  std::vector<Found>& found = literal.empty() ? close : literal;
  std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.score > b.score; });
  std::vector<size_t> lines;
  for (const Found& each : found) lines.push_back(each.line);
  return lines;
}

}  // namespace ProjectKey
