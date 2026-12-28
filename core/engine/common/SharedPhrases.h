#pragma once

#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>
#include "common/Utf8.h"

namespace ProjectKey {

// Optional metadata follows an explicit Mandarin reading. Stop at the first comment.
struct SharedPhrase {
  std::string word, reading, kana, shortcut;
  bool zhuyin = true, pinyin = true, speech = true;

  explicit SharedPhrase(const std::string& line) {
    std::istringstream fields(line);
    fields >> word >> reading;
    if (word.starts_with("\xef\xbb\xbf")) word.erase(0, 3);
    if (word.starts_with('#')) word.clear();
    for (std::string tag; fields >> tag && tag.starts_with('@');) {
      if (tag == "@zhuyin") pinyin = speech = false;
      if (tag == "@pinyin") zhuyin = speech = false;
      if (tag == "@nospeech") speech = false;
      if (tag.starts_with("@key=") && tag.size() <= 69 &&
          tag.find_first_not_of("abcdefghijklmnopqrstuvwxyz", 5) == std::string::npos)
        shortcut = tag.substr(5);
      if (tag.starts_with("@ja=")) kana = tag.substr(4);
    }
  }
};

inline std::string JapaneseAliases(const std::string& text) {
  std::istringstream lines(text);
  std::string result;
  for (std::string line; std::getline(lines, line);) {
    SharedPhrase phrase(line);
    if (phrase.word.empty() || phrase.kana.empty()) continue;
    std::string normalized;
    for (size_t i = 0; i < phrase.kana.size();) {
      size_t start = i;
      auto cp = NextCodePoint(phrase.kana, i);
      if (cp == '-') continue;
      if ((cp < 0x3041 || cp > 0x3096) && cp != 0x30fc) {
        normalized.clear();
        break;
      }
      if (!normalized.empty()) normalized += '-';
      normalized.append(phrase.kana, start, i - start);
    }
    if (!normalized.empty()) result += phrase.word + " " + normalized + "\n";
  }
  return result;
}

// The shape engine supplies its own character table. Never index a partial phrase.
inline std::unordered_map<std::string, std::vector<std::string>> ShapePhrases(
    const std::string& text, const std::unordered_map<char32_t, std::string>& codes, bool quick) {
  std::unordered_map<std::string, std::vector<std::string>> index;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    SharedPhrase phrase(line);
    if (!phrase.zhuyin || !phrase.pinyin) continue;
    std::string key;
    for (size_t i = 0; i < phrase.word.size();) {
      auto it = codes.find(NextCodePoint(phrase.word, i));
      if (it == codes.end() || it->second.empty()) { key.clear(); break; }
      const auto& code = it->second;
      if (!key.empty()) key += '-';
      key += quick && code.size() > 2 ? code.substr(0, 1) + code.back() : code;
    }
    if (!key.empty()) index[key].push_back(phrase.word);
  }
  return index;
}

}  // namespace ProjectKey
