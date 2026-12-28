#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>

#include "common/SharedPhrases.h"
#include "controller/PhraseLookup.h"

namespace ProjectKey {

inline std::string CangjieCode(char32_t cp) {
  // Upper bits are the code point, low 25 bits are five little-endian letters.
  static constexpr uint64_t table[] = {
#include "../../data/cangjie5.inc"
  };
  auto it = std::lower_bound(std::begin(table), std::end(table), uint64_t(cp) << 25);
  if (it == std::end(table) || (*it >> 25) != cp) return {};
  std::string result;
  for (auto bits = *it & 0x1ffffff; bits; bits >>= 5) result += char('a' - 1 + (bits & 31));
  return result;
}

// Shortcuts take precedence over full and quick Cangjie codes.
inline PhraseLookup::Index BuildPhraseIndex(const std::string& text) {
  PhraseLookup::Index index;
  auto add = [&](const std::string& key, const std::string& word) {
    auto& matches = index[key];
    if (std::find(matches.begin(), matches.end(), word) == matches.end()) matches.push_back(word);
  };
  std::unordered_map<char32_t, std::string> codes;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    SharedPhrase phrase(line);
    if (phrase.word.empty() || !phrase.zhuyin || !phrase.pinyin) continue;
    for (size_t i = 0; i < phrase.word.size();) {
      auto cp = NextCodePoint(phrase.word, i);
      if (!codes.contains(cp)) codes.emplace(cp, CangjieCode(cp));
    }
    if (!phrase.shortcut.empty()) {
      add(phrase.shortcut, phrase.word);
    }
  }
  for (bool quick : {false, true}) {
    for (auto& [key, words] : ShapePhrases(text, codes, quick)) {
      auto joined = key;
      std::erase(joined, '-');
      for (const auto& word : words) add(joined, word);
    }
  }
  return index;
}

}  // namespace ProjectKey
