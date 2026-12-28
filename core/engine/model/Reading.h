// Romanization spelling tables and static parsers for all 19 supported Mandarin
// romanization & Shuangpin schemes. Completely independent of BopomofoReadingBuffer.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "Mandarin/Mandarin.h"

namespace ProjectKey {

// The romanizations Setting::kKeyboardLayout offers after the Zhuyin layouts, from 5 on in this order.
enum class Romanization {
  kNone,
  kHanyu,
  kSecondary,
  kYale,
  kHualuo,
  kUniversal,
  kWadeGiles,
  kGwoyeu,     // 國語羅馬字: the spelling carries the tone
  kLatinxua,   // 拉丁化新文字
  kPostal,     // 郵政式: a spelling may stand for several syllables
  kEFEO,       // 法式
  kLessing,    // 德式 (Lessing-Othmer)
  kMicrosoft,  // 雙拼 from here on: two keys a syllable
  kSogou,
  kXiaohe,
  kZiranma,
  kZiguang,
  kZhinengABC,
  kPinyinJiajia,
  kGuobiao,
};
inline constexpr int kRomanizations = static_cast<int>(Romanization::kGuobiao);

class Reading {
 public:
  // Between the syllables a spelling stands for in a canonical reading (郵政式 king: ㄐㄧㄥ/ㄑㄧㄥ).
  static constexpr char kOr = '/';
  // A romanized initial matches any final and tone (r = ㄖ**). A complete spelling
  // without a tone only matches other tones (ri = ㄖ*).
  static constexpr char kInitialSuffix[] = "**";

  // The syllables `letters` spell, toneless except for Gwoyeu's tones 2-4, or else the initials
  // whose spelling they begin (簡拼: Hanyu `z` for ㄗ and ㄓ). `whole` tells which.
  static std::vector<Formosa::Mandarin::BopomofoSyllable> Parse(Romanization romanization, const std::string& letters,
                                                                bool* whole = nullptr);

  // Dictionary keys need the layout's actual keys, even when preedit displays full pinyin for 雙拼.
  static std::string inputSpelling(Romanization romanization, std::string syllable);
  // The letters that spell a canonical syllable (symbols split by kOr, then a tone mark or '*'),
  // with the digit of a typed tone 2 to 5; 雙拼 shows 漢語拼音's. Empty for none.
  static std::string Spell(Romanization romanization, const std::string& syllable);

  // Converts a user phrase file's hyphenated romanized reading (`xiao3-jian4`) into canonical
  // Zhuyin grid notation (`ㄒㄧㄠˇ-ㄐㄧㄢˋ`, untoned syllables ending in `*`). Empty if invalid.
  static std::string ToGridReading(Romanization romanization, std::string reading);

  // The tone a digit types after the letters: 2 to 5; 0 for any other key.
  static int ToneOf(char key) { return key >= '2' && key <= '5' ? key - '0' : 0; }
  // The mark of tone 2 to 5 (ˊ, ˇ, ˋ, ˙); empty for the first.
  static const char* ToneMark(int tone);
  // The Zhuyin syllable without its tone mark.
  static std::string_view StripTone(std::string_view syllable) {
    for (std::string_view tone : {"ˊ", "ˇ", "ˋ", "˙"}) {
      if (syllable.ends_with(tone)) return syllable.substr(0, syllable.size() - tone.size());
    }
    return syllable;
  }

  // Read-only romanization table accessors for the Pinyin syllable DAG.
  static bool IsShuangpin(Romanization r) { return r >= Romanization::kMicrosoft; }
  static bool IsPrefix(Romanization r, const std::string& letters);
  // Whole syllables spelled by `letters` (toneless Zhuyin, or with tone mark for Gwoyeu tones 2-4).
  static const std::vector<std::string>& WholeSyllables(Romanization r, const std::string& letters);
  // Every valid whole-syllable spelling in `r` (e.g. ~410 Hanyu Pinyin spellings or Shuangpin pairs).
  static std::vector<std::string> AllSpellings(Romanization r);
  // Initials whose spelling starts with `letters` (exact matches first), for 簡拼.
  static std::vector<std::string> InitialsFor(Romanization r, const std::string& letters);
  // Toneless Zhuyin syllables whose spelling starts with `letters`, for incomplete prefix completions.
  static std::vector<std::string> CompletionSyllables(Romanization r, const std::string& letters);
  // Maximum spelling length in `r`.
  static size_t MaxSpellingLength(Romanization r);
  // Human-readable preedit spelling for a raw syllable key sequence (expands Shuangpin to Hanyu Pinyin).
  static std::string DisplaySpelling(Romanization r, const std::string& rawKeys);
};

}  // namespace ProjectKey
