// Big5 (CP950), Taiwan's 常用 and 次常用 國字: of the dictionary's single characters outside it, those only
// Simplified Chinese writes (写) are not offered, and the rest (㝍, 烟, 坂) are listed after the characters in it.
#pragma once

#include <bitset>
#include <string_view>

#include "common/Utf8.h"
#include "model/CharModel.h"

namespace ProjectKey {

// The dictionary's scores run from 0 to -8, so this puts such a character after every word of its reading.
inline constexpr double kOutsideBig5Penalty = 8.0;

// The characters of a generated table, all in the BMP.
inline std::bitset<0x10000> CharacterSet(std::string_view table) {
  std::bitset<0x10000> chars;
  for (size_t at = 0; at < table.size();) chars.set(NextCodePoint(table, at));
  return chars;
}

// Whether `word` is one Han character Big5 lacks. Words of several characters keep their place, as many
// are Taiwan's own: 游錫堃, 核苷酸.
inline bool IsOutsideBig5Character(std::string_view word) {
  static const std::bitset<0x10000> big5 = CharacterSet(
#include "model/Big5Chars.inc"
  );
  if (word.empty()) return false;
  size_t at = 0;
  char32_t c = NextCodePoint(word, at);
  return at == word.size() && CharModel::IsHan(c) && (c >= big5.size() || !big5.test(c));
}

// Whether `word` is one character only Simplified Chinese writes (个, 国). 簡體中文 output needs none of
// them: it is converted from the Traditional characters.
inline bool IsSimplifiedCharacter(std::string_view word) {
  static const std::bitset<0x10000> simplified = CharacterSet(
#include "model/SimplifiedChars.inc"
  );
  if (word.empty()) return false;
  size_t at = 0;
  char32_t c = NextCodePoint(word, at);
  return at == word.size() && c < simplified.size() && simplified.test(c);
}

}  // namespace ProjectKey
