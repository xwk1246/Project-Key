// What Controller's source files share about keys and the text they type.
#pragma once

#include <cctype>
#include <string>

#include "common/Client.h"
#include "common/Utf8.h"
#include "engines/IComposer.h"
#include "model/CharModel.h"

namespace ProjectKey {

inline std::string Lowercase(std::string s) {
  for (size_t i = 0; i < s.size(); i++) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c >= 'A' && c <= 'Z') {
      s[i] = static_cast<char>(c - 'A' + 'a');
    } else if (c == 0xC3 && i + 1 < s.size()) {
      // UTF-8 Latin-1 uppercase (U+00C0..U+00D6, U+00D8..U+00DE), including German Ä Ö Ü.
      unsigned char next = static_cast<unsigned char>(s[i + 1]);
      if ((next >= 0x80 && next <= 0x96) || (next >= 0x98 && next <= 0x9E)) {
        s[i + 1] = static_cast<char>(next + 0x20);
      }
      i++;
    }
  }
  return s;
}

// The single ASCII character a key types, or 0.
inline char SingleCharacter(const KeyEvent& event) {
  return event.characters.size() == 1 && static_cast<unsigned char>(event.characters[0]) < 128 ? event.characters[0] : 0;
}

// Whether text outside ASCII is a character, unlike a function key's, which macOS names in Unicode's private use area.
inline bool IsTypedCharacter(const std::string& text) {
  size_t i = 0;
  char32_t cp = text.empty() ? 0 : NextCodePoint(text, i);
  return cp >= 0xa0 && (cp < 0xe000 || cp > 0xf8ff);
}

// The keys at the end of `run` that are whole Zhuyin syllables, and how many spaces follow them; empty when none are.
inline std::string ZhuyinAtEnd(const IComposer& composer, const std::string& run, size_t* trailingSpaces) {
  size_t spaces = 0;
  while (spaces < run.size() && run[run.size() - 1 - spaces] == ' ') spaces++;
  if (trailingSpaces) *trailingSpaces = spaces;
  // Syllables end at a tone key, or at a space for the first tone (the last may have none); walk back
  // from the end while they are whole.
  std::string body = run.substr(0, run.size() - spaces);
  size_t start = body.size();
  while (start > 0) {
    size_t begin = start - 1;
    while (begin > 0 && body[begin - 1] != ' ' && !composer.isToneKey(body[begin - 1])) begin--;
    if (!composer.isSyllableKeys(body.substr(begin, start - begin))) break;
    start = begin;
  }
  return body.substr(start);
}

// The full-width form of a printable ASCII character: U+FF01 to U+FF5E, and U+3000 for the space.
inline std::string FullWidth(char c) {
  if (c == ' ') return "\xe3\x80\x80";
  char32_t cp = 0xff01 + (c - '!');
  return {static_cast<char>(0xe0 | cp >> 12), static_cast<char>(0x80 | (cp >> 6 & 0x3f)), static_cast<char>(0x80 | (cp & 0x3f))};
}

// The half-width form of a mark: the ASCII of U+FF01 to U+FF5E, and . for 。; empty for one without (「 、 —).
inline std::string HalfWidthPunctuation(const std::string& mark) {
  if (mark == "\xe3\x80\x82") return ".";  // 。
  if (mark.size() != 3 || static_cast<unsigned char>(mark[0]) != 0xef) return "";
  char32_t cp = (mark[0] & 0x0f) << 12 | (mark[1] & 0x3f) << 6 | (mark[2] & 0x3f);
  if (cp < 0xff01 || cp > 0xff5e) return "";
  return std::string(1, static_cast<char>('!' + (cp - 0xff01)));
}

// 中英間加空格 (#74): text with a space put between a Han character and an ASCII letter or digit next to it,
// either way round, also after the end of before (what is known to be before the caret); spaces, punctuation
// and words such as ARM64 stay as they are. Text with a URL or an e-mail address goes as it is, as where
// those end among Han characters is unclear.
inline std::string CjkSpaced(const std::string& text, const std::string& before = {}) {
  if (text.find("://") != std::string::npos || text.find('@') != std::string::npos) return text;
  enum class Kind { kOther, kHan, kAlnum };
  auto kindOf = [](char32_t c) {
    return CharModel::IsHan(c) ? Kind::kHan : c < 0x80 && std::isalnum(static_cast<int>(c)) ? Kind::kAlnum : Kind::kOther;
  };
  Kind last = Kind::kOther;
  if (!before.empty()) {
    size_t at = before.size() - 1;
    while (at > 0 && (static_cast<unsigned char>(before[at]) & 0xc0) == 0x80) at--;
    last = kindOf(NextCodePoint(before, at));
  }
  std::string spaced;
  for (size_t i = 0; i < text.size();) {
    size_t start = i;
    Kind kind = kindOf(NextCodePoint(text, i));
    if ((last == Kind::kHan && kind == Kind::kAlnum) || (last == Kind::kAlnum && kind == Kind::kHan)) spaced += ' ';
    spaced.append(text, start, i - start);
    last = kind;
  }
  return spaced;
}

}  // namespace ProjectKey
