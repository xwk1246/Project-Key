#include "engines/japanese/JapaneseComposer.h"

#include "engines/japanese/JapanesePath.h"
#include "engines/japanese/JapaneseRerank.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <unordered_set>

#include "common/FileReads.h"
#include "common/Utf8.h"
#include "model/SingleKanji.h"
#include "model/InputMacro.h"

namespace ProjectKey {

namespace {

constexpr char kSeparator = '-';
constexpr char kLiteral[] = "_literal_";

double Now() {
  using namespace std::chrono;
  return duration<double>(system_clock::now().time_since_epoch()).count();
}

bool IsHiragana(std::string_view text) {
  std::string value(text);
  bool hiragana = !value.empty();
  for (size_t at = 0; at < value.size();) {
    char32_t c = NextCodePoint(value, at);
    hiragana = hiragana && ((c >= U'ぁ' && c <= U'ゖ') || c == U'ー');
  }
  return hiragana;
}

std::string Join(const std::vector<std::string>& units, size_t count) {
  std::string joined;
  for (size_t i = 0; i < count; i++) joined += units[i];
  return joined;
}

// The Zhuyin that writes a romaji spelling's sounds (shi: ㄒㄧ, tsu: ㄘㄨ, kya: ㄎㄧㄚ, -: ㄦ),
// with ㄒㄧㄚ beside ㄒㄚ for sha and ㄩ beside ㄧㄨ; none for a spelling with other letters.
std::vector<std::string> ZhuyinSpellings(const std::string& romaji) {
  static const std::pair<std::string, const char*> kSounds[] = {
      {"sh", "ㄒ"}, {"ch", "ㄑ"}, {"ts", "ㄘ"}, {"k", "ㄎ"}, {"g", "ㄍ"}, {"s", "ㄙ"}, {"z", "ㄗ"},
      {"t", "ㄊ"},  {"d", "ㄉ"},  {"n", "ㄋ"},  {"h", "ㄏ"}, {"b", "ㄅ"}, {"p", "ㄆ"}, {"m", "ㄇ"},
      {"r", "ㄌ"},  {"f", "ㄈ"},  {"j", "ㄐ"},  {"w", "ㄨ"}, {"y", "ㄧ"}, {"a", "ㄚ"}, {"i", "ㄧ"},
      {"u", "ㄨ"},  {"e", "ㄝ"},  {"o", "ㄛ"},  {"-", "ㄦ"}};
  std::string zhuyin;
  for (size_t at = 0; at < romaji.size();) {
    auto sound = std::find_if(std::begin(kSounds), std::end(kSounds),
                              [&](const auto& s) { return romaji.compare(at, s.first.size(), s.first) == 0; });
    if (sound == std::end(kSounds)) return {};
    zhuyin += sound->second;
    at += sound->first.size();
  }
  std::vector<std::string> spellings{zhuyin};
  constexpr size_t kSymbol = 3;  // bytes
  bool palatal = zhuyin.starts_with("ㄒ") || zhuyin.starts_with("ㄑ") || zhuyin.starts_with("ㄐ");
  if (palatal && zhuyin.size() > kSymbol && zhuyin.compare(kSymbol, kSymbol, "ㄧ") != 0 &&
      zhuyin.compare(kSymbol, kSymbol, "ㄝ") != 0) {
    spellings.push_back(zhuyin.substr(0, kSymbol) + "ㄧ" + zhuyin.substr(kSymbol));
  }
  for (size_t i = 0, count = spellings.size(); i < count; i++) {
    if (size_t at = spellings[i].find("ㄧㄨ"); at != std::string::npos) {
      spellings.push_back(std::string(spellings[i]).replace(at, 2 * kSymbol, "ㄩ"));
    }
  }
  return spellings;
}

// JIS かな on a US keyboard, as Mozc's ibus key_translator has it: what each character types.
constexpr std::pair<char, std::string_view> kKanaKeys[] = {
    {'`', "ろ"},  {'1', "ぬ"}, {'2', "ふ"}, {'3', "あ"}, {'4', "う"}, {'5', "え"}, {'6', "お"}, {'7', "や"},
    {'8', "ゆ"},  {'9', "よ"}, {'0', "わ"}, {'-', "ほ"}, {'=', "へ"}, {'q', "た"}, {'w', "て"}, {'e', "い"},
    {'r', "す"},  {'t', "か"}, {'y', "ん"}, {'u', "な"}, {'i', "に"}, {'o', "ら"}, {'p', "せ"}, {'[', "゛"},
    {']', "゜"},  {'\\', "む"}, {'a', "ち"}, {'s', "と"}, {'d', "し"}, {'f', "は"}, {'g', "き"}, {'h', "く"},
    {'j', "ま"},  {'k', "の"}, {'l', "り"}, {';', "れ"}, {'\'', "け"}, {'z', "つ"}, {'x', "さ"}, {'c', "そ"},
    {'v', "ひ"},  {'b', "こ"}, {'n', "み"}, {'m', "も"}, {',', "ね"}, {'.', "る"}, {'/', "め"}, {'~', "ろ"},
    {'!', "ぬ"},  {'@', "ふ"}, {'#', "ぁ"}, {'$', "ぅ"}, {'%', "ぇ"}, {'^', "ぉ"}, {'&', "ゃ"}, {'*', "ゅ"},
    {'(', "ょ"},  {')', "を"}, {'_', "ー"}, {'+', "へ"}, {'{', "゛"}, {':', "れ"}, {'"', "け"},
};

// The marks after a kana, as Mozc's kana.tsv joins them.
constexpr std::string_view kVoicedKana[][2] = {
    {"う゛", "ゔ"}, {"か゛", "が"}, {"き゛", "ぎ"}, {"く゛", "ぐ"}, {"け゛", "げ"}, {"こ゛", "ご"}, {"さ゛", "ざ"},
    {"し゛", "じ"}, {"す゛", "ず"}, {"せ゛", "ぜ"}, {"そ゛", "ぞ"}, {"た゛", "だ"}, {"ち゛", "ぢ"}, {"つ゛", "づ"},
    {"て゛", "で"}, {"と゛", "ど"}, {"は゛", "ば"}, {"ひ゛", "び"}, {"ふ゛", "ぶ"}, {"へ゛", "べ"}, {"ほ゛", "ぼ"},
    {"は゜", "ぱ"}, {"ひ゜", "ぴ"}, {"ふ゜", "ぷ"}, {"へ゜", "ぺ"}, {"ほ゜", "ぽ"},
};

// Half-width katakana conversion tables for F6-F10.
constexpr std::u32string_view kFullKana =
    U"ァアィイゥウェエォオカキクケコサシスセソタチッツテトナニヌネノハヒフヘホマミムメモャヤュユョヨラリルレロワヲンー。「」、・";
constexpr std::u32string_view kHalfKana = U"ｧｱｨｲｩｳｪｴｫｵｶｷｸｹｺｻｼｽｾｿﾀﾁｯﾂﾃﾄﾅﾆﾇﾈﾉﾊﾋﾌﾍﾎﾏﾐﾑﾒﾓｬﾔｭﾕｮﾖﾗﾘﾙﾚﾛﾜｦﾝｰ｡｢｣､･";
constexpr std::u32string_view kVoiced = U"ガギグゲゴザジズゼゾダヂヅデドバビブベボヴ";
constexpr std::u32string_view kVoicedBase = U"カキクケコサシスセソタチツテトハヒフヘホウ";
constexpr std::u32string_view kSemiVoiced = U"パピプペポ";
constexpr std::u32string_view kSemiVoicedBase = U"ハヒフヘホ";

std::map<std::string, std::string> BuildKanaTable(const Lexicon* mandarinLm, int mode) {
  std::map<std::string, std::string> table;
  if (mode == 3) {
    for (const auto& [key, kana] : kKanaKeys) table.emplace(kana, kana);
    for (const std::string_view kana : {"ぃ", "っ"}) table.emplace(kana, kana);
    for (const auto& voiced : kVoicedKana) table.emplace(voiced[0], voiced[1]);
    return table;
  }
  if (!mandarinLm) return table;
  constexpr size_t kPrefix = sizeof("_kana_") - 1;
  for (std::string_view row : mandarinLm->rowsStartingWith("_kana_")) {
    size_t space = row.find(' '), end = row.find(' ', space + 1);
    if (space == std::string_view::npos || end == std::string_view::npos) continue;
    std::string spelling(row.substr(kPrefix, space - kPrefix));
    std::string_view value = row.substr(space + 1, end - space - 1);
    if (!IsHiragana(value)) continue;
    if (mode == 1) {
      table.emplace(spelling, value);
    } else {
      for (const std::string& zhuyin : ZhuyinSpellings(spelling)) table.emplace(zhuyin, value);
    }
  }
  if (mode != 1) table.emplace("ㄣ", "ん");
  return table;
}

std::string LookupKana(const std::map<std::string, std::string>& table, const std::string& spelling) {
  auto found = table.find(spelling);
  return found == table.end() ? "" : found->second;
}

bool SpellKanaWithTable(const std::map<std::string, std::string>& table,
                        std::vector<std::string>& open, std::string& kana,
                        const std::string& unit) {
  open.push_back(unit);
  while (!open.empty()) {
    std::string spelling = Join(open, open.size());
    auto next = table.upper_bound(spelling);
    if (next != table.end() && next->first.starts_with(spelling)) return true;
    if (std::string whole = LookupKana(table, spelling); !whole.empty()) {
      kana += whole;
      open.clear();
      return true;
    }
    std::string head = LookupKana(table, Join(open, open.size() - 1));
    if (!head.empty()) {
      kana += head;
      open.erase(open.begin(), open.end() - 1);
    } else if (open.size() >= 2 && open[0] == open[1]) {
      kana += "っ";
      open.erase(open.begin());
    } else {
      open.pop_back();
      return false;
    }
  }
  return true;
}

const std::map<std::string, std::string>& CachedRomajiTable(const std::shared_ptr<Lexicon>& mandarinLm) {
  thread_local std::weak_ptr<Lexicon> cachedLm;
  thread_local std::map<std::string, std::string> cachedTable;
  if (!mandarinLm) {
    cachedLm.reset();
    cachedTable.clear();
    return cachedTable;
  }
  if (cachedLm.lock().get() != mandarinLm.get()) {
    cachedTable = BuildKanaTable(mandarinLm.get(), 1);
    cachedLm = mandarinLm;
  }
  return cachedTable;
}

// The dates and times a reading in kana stands for, as Mozc offers them: after its words in the candidates,
// and in turn with Shift+Tab (nextCompletion).
std::vector<std::string> DateTimeForms(std::string_view kana) {
  std::vector<std::string> forms;
  std::string day = kana == "きょう" ? "DATE_TODAY" : kana == "あした" ? "DATE_TOMORROW" : kana == "きのう" ? "DATE_YESTERDAY" : "";
  if (!day.empty()) {
    for (auto format : {"_MEDIUM_JAPANESE", "_MEDIUM", "_SHORT", "_WEEKDAY_JAPANESE"}) {
      forms.push_back(ConvertMacro("MACRO@" + day + format));
    }
  } else if (kana == "いま") {
    for (auto format : {"TIME_NOW_24", "TIME_NOW_JAPANESE", "TIME_NOW_12_JAPANESE"}) forms.push_back(ConvertMacro("MACRO@" + std::string(format)));
  }
  return forms;
}

}  // namespace

JapaneseComposer::JapaneseComposer(std::shared_ptr<Lexicon> japaneseLm,
                                   std::shared_ptr<Lexicon> mandarinLm,
                                   std::shared_ptr<const Bigram> bigram,
                                   std::shared_ptr<McBopomofo::UserOverrideModel> userModel,
                                   int japaneseMode,
                                   const Formosa::Mandarin::BopomofoKeyboardLayout* zhuyinLayout)
    : GridComposer(japaneseLm, japaneseLm, std::move(bigram), std::move(userModel), LatticeDecoder::kContextWeight,
                   LatticeDecoder::kTrigramWeight, nullptr, LatticeDecoder::kCharWeight, nullptr),
      mandarinLm_(std::move(mandarinLm)),
      japaneseMode_(japaneseMode),
      zhuyinLayout_(zhuyinLayout ? zhuyinLayout : Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout()) {
  loadKanaTable();
}

void JapaneseComposer::loadKanaTable() {
  kana_ = BuildKanaTable(mandarinLm_.get(), japaneseMode_);
}

std::optional<std::string> JapaneseComposer::RomajiToKana(const std::shared_ptr<Lexicon>& mandarinLm,
                                                          const std::string& keys) {
  if (keys.size() < 2 || !mandarinLm) return std::nullopt;
  const auto& table = CachedRomajiTable(mandarinLm);
  std::vector<std::string> open;
  std::string kana;
  for (char key : keys) {
    bool letter = (key >= 'a' && key <= 'z') || key == '-' ||
                  (key == '\'' && open == std::vector<std::string>{"n"});
    if (!letter || !SpellKanaWithTable(table, open, kana, std::string(1, key))) return std::nullopt;
  }
  if (open.empty()) return kana;
  std::string end = LookupKana(table, Join(open, open.size()));  // n: ん
  return end.empty() ? std::nullopt : std::optional(kana + end);
}

bool JapaneseComposer::HasJapaneseWords(Lexicon& japaneseLm, const std::string& kana) {
  std::vector<std::string> units;
  for (size_t at = 0; at < kana.size();) {
    size_t start = at;
    NextCodePoint(kana, at);
    units.push_back(kana.substr(start, at - start));
  }
  // Every kana is a word by itself in the lexicon, so a lone one counts only as a particle after a longer word.
  static const std::unordered_set<std::string> kParticles = {
      "は", "が", "を", "に", "で", "と", "も", "の", "へ", "や", "か", "ね", "よ"};
  size_t n = units.size();
  std::vector<char> reached(n + 1), afterWord(n + 1);
  reached[0] = 1;
  for (size_t i = 0; i < n; i++) {
    if (!reached[i]) continue;
    if (afterWord[i] && kParticles.contains(units[i])) reached[i + 1] = 1;
    std::string reading = units[i];
    for (size_t j = i + 1; j < n && j - i < 8; j++) {  // ReadingGrid's longest span
      reading += '-' + units[j];
      if (japaneseLm.hasUnigrams(reading)) reached[j + 1] = afterWord[j + 1] = 1;
    }
  }
  return n >= 2 && reached[n];
}

std::string JapaneseComposer::ConvertKanaText(std::shared_ptr<Lexicon> japaneseLm,
                                              std::shared_ptr<const Bigram> japaneseBigram,
                                              const std::string& kana) {
  JapaneseComposer composer(std::move(japaneseLm), nullptr, std::move(japaneseBigram));
  InsertKana(composer, kana);
  return composer.text();
}

void JapaneseComposer::InsertKana(IComposer& composer, const std::string& kana, std::string letters) {
  for (size_t at = 0; at < kana.size();) {
    size_t start = at;
    NextCodePoint(kana, at);
    std::string one = kana.substr(start, at - start);
    if (composer.insertSymbols(one, letters)) {
      letters.clear();
    } else {
      composer.insertLiteral(one);
    }
  }
}

bool JapaneseComposer::isReadingKey(char key) const {
  return Formosa::Mandarin::BopomofoReadingBuffer(zhuyinLayout_).isValidKey(key);
}

bool JapaneseComposer::isToneKey(char key) const {
  auto components = zhuyinLayout_->keyToComponents(key);
  return components.size() == 1 && Formosa::Mandarin::BopomofoSyllable(components[0]).hasToneMarker();
}

std::string JapaneseComposer::kanaUnit(const KeyEvent& event, char key) const {
  if (japaneseMode_ == 3) {
    bool letter = std::isalpha(static_cast<unsigned char>(key));
    char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(key)));
    if (letter && (event.shift || (key != lower && !event.capsLock))) {
      if (lower == 'e') return "ぃ";
      if (lower == 'z') return "っ";
    }
    auto found = std::find_if(std::begin(kKanaKeys), std::end(kKanaKeys),
                              [&](const auto& k) { return k.first == (letter ? lower : key); });
    return found == std::end(kKanaKeys) ? "" : std::string(found->second);
  }
  if (event.shift) return "";
  if (japaneseMode_ == 1) {
    bool letter = (key >= 'a' && key <= 'z') || key == '-' ||
                  (key == '\'' && romaji_ == std::vector<std::string>{"n"});
    return letter ? std::string(1, key) : "";
  }
  std::vector<Formosa::Mandarin::BPMF::Component> components = zhuyinLayout_->keyToComponents(key);
  return components.empty() ? "" : Formosa::Mandarin::BPMF(components[0]).composedString();
}

std::string JapaneseComposer::kanaOf(const std::string& spelling) const {
  return LookupKana(kana_, spelling);
}

void JapaneseComposer::insertKanaInternal(const std::string& kana, std::string letters) {
  for (size_t at = 0; at < kana.size();) {
    size_t start = at;
    NextCodePoint(kana, at);
    std::string one = kana.substr(start, at - start);
    if (lm_ && lm_->hasUnigrams(one)) {
      insertReading(one, letters);
      letters.clear();
    } else {
      insertReading(kLiteral + one);
    }
  }
}

void JapaneseComposer::putKana(size_t units, const std::string& kana) {
  for (size_t i = 0; i < romaji_.size(); i++) deleteReadingBeforeCursor();
  insertKanaInternal(kana, japaneseMode_ == 1 ? Join(romaji_, units) : "");
  romaji_.erase(romaji_.begin(), romaji_.begin() + units);
  for (const std::string& unit : romaji_) insertReading(kLiteral + unit);
  undoableChoices_.clear();
  walk();
}

void JapaneseComposer::typeKana(const std::string& unit) {
  if (isEmpty()) romaji_.clear();
  std::vector<std::string> open = romaji_;
  std::string kana;
  std::string typed = Join(romaji_, romaji_.size()) + unit, kept;
  while (!SpellKanaWithTable(kana_, open, kana, unit)) {
    std::string first = open.empty() ? unit : open.front();
    kana += first;
    kept += first;
    if (open.empty()) break;
    open.erase(open.begin());
  }
  for (size_t i = 0; i < romaji_.size(); i++) deleteReadingBeforeCursor();
  std::string letters = japaneseMode_ == 1
                            ? typed.substr(kept.size(), typed.size() - kept.size() - Join(open, open.size()).size())
                            : "";
  insertKanaInternal(kana, letters);
  for (const std::string& rest : open) insertReading(kLiteral + rest);
  romaji_ = std::move(open);
  undoableChoices_.clear();
  walk();
}

bool JapaneseComposer::typeModeKey(const KeyEvent& event, char asciiKey) {
  if (japaneseMode_ == 1 && !event.shift && asciiKey >= '0' && asciiKey <= '9' &&
      (isEmpty() || text().find_first_not_of("0123456789-") == std::string::npos)) {
    return insertLiteral(std::string(1, asciiKey));
  }
  if (japaneseMode_ == 1 && asciiKey == '-' && text().size() == 3 &&
      text().find_first_not_of("0123456789") == std::string::npos) return insertLiteral("-");
  std::string unit = kanaUnit(event, asciiKey);
  if (unit.empty()) return false;
  typeKana(unit);
  return true;
}

void JapaneseComposer::flushPendingInput() {
  if (isEmpty()) romaji_.clear();
  if (romaji_.empty()) return;
  if (std::string kana = kanaOf(Join(romaji_, romaji_.size())); !kana.empty()) {
    putKana(romaji_.size(), kana);
  }
  romaji_.clear();
}

bool JapaneseComposer::supportsKanaForm(Key key) const {
  return key >= Key::kF6 && key <= Key::kF10 && (japaneseMode_ == 1 || key < Key::kF9);
}

std::string JapaneseComposer::convertKanaForm(Key key) const {
  std::u32string out;
  for (const Segment& segment : segments_) {
    std::string part;
    if (key == Key::kF9 || key == Key::kF10) {
      for (size_t i = segment.start; i < segment.start + segment.length; i++) part += typedLetters(i);
    } else if (!segment.reading.empty() && segment.reading[0] != '_') {
      std::copy_if(segment.reading.begin(), segment.reading.end(), std::back_inserter(part),
                   [](char c) { return c != '-'; });
    }
    if (part.empty()) part = segment.text;
    for (size_t at = 0; at < part.size();) {
      char32_t c = NextCodePoint(part, at);
      bool hiragana = c >= U'ぁ' && c <= U'ゖ';
      bool katakana = c >= U'ァ' && c <= U'ヶ';
      if (key == Key::kF6 && katakana) c -= 0x60;
      if ((key == Key::kF7 || key == Key::kF8) && hiragana) c += 0x60;
      if (key == Key::kF8) {
        if (size_t i = kVoiced.find(c); i != std::u32string_view::npos) {
          c = kVoicedBase[i];
          out += kHalfKana[kFullKana.find(c)];
          c = U'ﾞ';
        } else if (size_t j = kSemiVoiced.find(c); j != std::u32string_view::npos) {
          out += kHalfKana[kFullKana.find(kSemiVoicedBase[j])];
          c = U'ﾟ';
        } else if (size_t k = kFullKana.find(c); k != std::u32string_view::npos) {
          c = kHalfKana[k];
        }
      }
      if (key == Key::kF9 && c > U' ' && c < 0x7f) c += 0xfee0;
      out += c;
    }
  }
  std::string utf8;
  for (char32_t c : out) {
    if (c < 0x80) {
      utf8 += static_cast<char>(c);
    } else if (c < 0x800) {
      utf8 += {static_cast<char>(0xc0 | c >> 6), static_cast<char>(0x80 | (c & 0x3f))};
    } else if (c < 0x10000) {
      utf8 += {static_cast<char>(0xe0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 0x3f)),
               static_cast<char>(0x80 | (c & 0x3f))};
    } else {
      utf8 += {static_cast<char>(0xf0 | c >> 18), static_cast<char>(0x80 | (c >> 12 & 0x3f)),
               static_cast<char>(0x80 | (c >> 6 & 0x3f)), static_cast<char>(0x80 | (c & 0x3f))};
    }
  }
  return utf8;
}

char JapaneseComposer::mapPunctuationKey(char key) const {
  if (japaneseMode_ != 3) return key;
  switch (key) {
    case '<': return ',';
    case '>': return '.';
    case '?': return '/';
    case '}': return '[';
    case '|': return ']';
    default: return key;
  }
}

std::string JapaneseComposer::punctuationReading(char key, bool control) const {
  if (!lm_) return "";
  if (control && key != '?' && key != ':') {
    std::string reading = "_ctrl_punctuation_" + std::string(1, key);
    return lm_->hasUnigrams(reading) ? reading : "";
  }
  for (const std::string& prefix :
       {"_punctuation_" + zhuyinLayout_->name() + "_", std::string("_punctuation_")}) {
    if (lm_->hasUnigrams(prefix + std::string(1, key))) return prefix + std::string(1, key);
  }
  return "";
}

bool JapaneseComposer::insertPunctuation(char key, bool control) {
  std::string reading = punctuationReading(key, control);
  return !reading.empty() && insertSymbols(reading);
}

bool JapaneseComposer::insertLiteral(const std::string& text) {
  return insertSymbols(kLiteral + text);
}

bool JapaneseComposer::insertSymbols(const std::string& reading, const std::string& letters) {
  if (!lm_ || !lm_->hasUnigrams(reading)) return false;
  insertReading(reading, letters);
  undoableChoices_.clear();
  walk();
  return true;
}

bool JapaneseComposer::insertReading(const std::string& reading, const std::string& letters) {
  size_t at = grid_.cursor();
  if (!grid_.insertReading(reading)) return false;
  typed_.insert(typed_.begin() + at, letters);
  return true;
}

void JapaneseComposer::deleteReadingBeforeCursor() {
  size_t at = grid_.cursor();
  if (grid_.deleteReadingBeforeCursor() && at > 0 && at <= typed_.size()) {
    typed_.erase(typed_.begin() + at - 1);
  }
}

bool JapaneseComposer::deleteReadingAfterCursor() {
  size_t at = grid_.cursor();
  if (!grid_.deleteReadingAfterCursor()) return false;
  if (at < typed_.size()) typed_.erase(typed_.begin() + at);
  return true;
}

bool JapaneseComposer::backspace() {
  if (grid_.length() == 0) return false;
  if (!romaji_.empty()) romaji_.pop_back();
  deleteReadingBeforeCursor();
  walk();
  return true;
}

bool JapaneseComposer::deleteForward() {
  if (!deleteReadingAfterCursor()) return false;
  walk();
  return true;
}

std::string JapaneseComposer::popFront(size_t count) {
  std::string out;
  for (const Segment& segment : segments_) {
    if (segment.start < count) out += segment.text;
  }
  size_t cursor = grid_.cursor();
  grid_.setCursor(count);
  while (grid_.cursor() > 0) deleteReadingBeforeCursor();
  grid_.setCursor(cursor - count);
  undoableChoices_.clear();
  setTextBefore(decoder_.hanBefore() + out);
  walk();
  return out;
}

std::optional<size_t> JapaneseComposer::undoChoice() {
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
  for (size_t i = 0; i < choice.readings.size(); i++) insertReading(choice.readings[i], choice.letters[i]);
  if (cursor >= choice.start + choice.length) cursor = cursor - choice.length + choice.readings.size();
  grid_.setCursor(std::min(cursor, grid_.length()));
  walk();
  return choice.start;
}

void JapaneseComposer::setCursor(size_t cursor) {
  grid_.setCursor(std::min(cursor, grid_.length()));
}

void JapaneseComposer::setUserChoices(std::shared_ptr<UserChoices> userChoices) {
  userChoices_ = std::move(userChoices);
  decoder_.setUserChoices(userChoices_);
  walk();
}

void JapaneseComposer::clear() {
  converting_ = false;
  romaji_.clear();
  undoableChoices_.clear();
  grid_.clear();
  typed_.clear();
  segments_.clear();
  segmentWords_.clear();
  sentenceCache_.clear();
  releaseMemory();
}

std::optional<std::pair<std::string, std::string>> JapaneseComposer::wordIn(size_t from, size_t to) const {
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
    if (typed.empty()) return std::nullopt;
    std::vector<std::string> syllables;
    for (size_t at = 0;;) {
      size_t end = typed.find(separator, at);
      syllables.push_back(typed.substr(at, end - at));
      if (end == std::string::npos) break;
      at = end + separator.size();
    }
    if (syllables.size() != segment.length) return std::nullopt;
    // Japanese words do not map one character per kana (漢字 = か-ん-じ), so whole-segment selection takes the whole word.
    if (segment.start >= from && segment.start + segment.length <= to) {
      word += segment.text;
      reading += (reading.empty() ? "" : separator) + typed;
      continue;
    }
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

std::optional<Segment> JapaneseComposer::segmentFrom(size_t start) const {
  for (const Segment& segment : segments_) {
    if (segment.start == start) return segment;
  }
  return std::nullopt;
}

std::string JapaneseComposer::correction() const {
  struct Correction { std::string_view error, word, reading; };
  static constexpr Correction corrections[] = {
#include "model/JapaneseCorrections.inc"
  };
  auto kana = convertKanaForm(Key::kF6);
  for (const auto& entry : corrections) {
    if (entry.error == kana) return std::string(entry.word);
  }
  // Only try transpositions when some letters could not form kana. A
  // correctly spelt reading keeps normal prefix completion precedence.
  if (japaneseMode_ != 1 || !mandarinLm_ || kana.find_first_of("abcdefghijklmnopqrstuvwxyz") == kana.npos) return {};
  std::string keys = convertKanaForm(Key::kF10);
  if (keys.size() > 24 || keys.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != keys.npos) return {};
  std::string result;
  double best = -10;
  for (size_t i = 1; i < keys.size(); ++i) {
    std::swap(keys[i - 1], keys[i]);
    auto spelling = RomajiToKana(mandarinLm_, keys);
    std::swap(keys[i - 1], keys[i]);
    if (!spelling) continue;
    std::string reading;
    for (size_t pos = 0; pos < spelling->size();) {
      if (pos) reading += '-';
      AppendUtf8(reading, NextCodePoint(*spelling, pos));
    }
    auto words = lm_->getUnigrams(reading);
    if (!words.empty() && words.front().score() > best) {
      best = words.front().score();
      result = words.front().value();
    }
  }
  return result;
}

std::string JapaneseComposer::candidateNote(const Segment& segment, const std::string& word) const {
  if (segment.reading == "は-し" && word == "端") return "端・はし（邊緣）";
  if (segment.reading == "は-し" && word == "橋") return "橋・はし（橋梁）";
  if (segment.reading == "は-し" && word == "箸") return "箸・はし（筷子）";
  // No 人名 or 地名: most words are also someone's name or a place (今日 is a given name, 森 a surname).
  return {};
}

// Preview without inserting the untyped suffix into the grid, so Esc can
// restore the original input.
std::string JapaneseComposer::nextCompletion(const std::string& previous) const {
  if (!lm_) return {};
  auto input = convertKanaForm(Key::kF6);
  std::vector<std::string> forms = DateTimeForms(input);
  if (forms.empty() && !input.empty() && input.find_first_not_of("0123456789-") == std::string::npos) {
    if (input.size() == 8 && input[3] == '-') input.erase(3, 1);
    if (input.find('-') != std::string::npos) return {};
    forms = lm_->japaneseContext().addresses(input);
    std::string digits;
    for (char digit : input) AppendUtf8(digits, U"〇一二三四五六七八九"[digit - '0']);
    forms.push_back(digits);
    for (size_t i = input.size(); i > 3; i -= 3) input.insert(i - 3, ",");
    forms.push_back(input);
  }
  if (!forms.empty()) {
    auto it = std::find(forms.begin(), forms.end(), previous);
    return it == forms.end() || ++it == forms.end() ? forms.front() : *it;
  }
  if (grid_.length() < 2 || grid_.length() >= Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength ||
      grid_.cursor() != grid_.length()) return {};
  for (const auto& segment : segments_) {
    if (segment.chosen || segment.reading.starts_with('_')) return {};
  }
  std::vector<std::pair<double, std::string_view>> ranked;
  for (auto row : lm_->rowsStartingWith(readingsBetween(0, grid_.length()) + "-")) {
    size_t space = row.find(' ');
    if (space == row.npos) {
      ranked.emplace_back(0, row);
      continue;
    }
    size_t last = row.rfind(' ');
    if (last == space) continue;
    // strtod: Apple's libc++ has from_chars for doubles only from macOS and iOS 26.
    std::string number(row.substr(last + 1));
    char* end = nullptr;
    double score = std::strtod(number.c_str(), &end);
    if (end == number.c_str() || *end) continue;
    ranked.emplace_back(score, row.substr(0, space));
  }
  std::stable_sort(ranked.begin(), ranked.end(), [](auto a, auto b) { return a.first > b.first; });
  std::unordered_set<std::string_view> checked;
  std::string first;
  bool next = previous.empty();
  for (auto [score, reading] : ranked) {
    if (!checked.insert(reading).second) continue;
    auto words = lm_->getUnigrams(std::string(reading));
    if (words.empty()) continue;
    const auto& value = words.front().value();
    if (first.empty()) first = value;
    if (next && value != previous) return value;
    if (value == previous) next = true;
    if (checked.size() >= 12) break;
  }
  return first;
}

void JapaneseComposer::beginConversion() {
  if (traditional_ && !converting_) {
    converting_ = true;
    walk();
  }
}

bool JapaneseComposer::cancelConversion() {
  if (!converting_) return false;
  converting_ = false;
  walk();
  return true;
}

Segment JapaneseComposer::initialConversion() const {
  // A decoder can split はし into は + し. Offer the full spelling when
  // available, stopping at the last explicit selection.
  size_t end = grid_.length();
  size_t boundary = 0;
  for (const auto& segment : segments_) {
    if (segment.chosen) boundary = segment.start + segment.length;
  }
  for (const auto& segment : segments_) {
    if (segment.start < boundary) continue;
    if (auto span = conversionSpan(segment.start, end)) return *span;
  }
  return segments_.back();
}

std::optional<Segment> JapaneseComposer::conversionSpan(size_t start, size_t end) const {
  if (start >= end || end > grid_.length()) return {};
  if (end - start <= Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength) {
    const auto& node = grid_.spans()[start].nodeOf(end - start);
    if (node) return Segment{node->value(), node->reading(), start, end - start, false, node->isOverridden()};
  }
  auto reading = readingsBetween(start, end);
  auto names = lm_->japaneseNames(reading);
  if (names.empty()) return {};
  return Segment{names.front().text, reading, start, end - start};
}

// Each conversion list replaces exactly one highlighted reading. Never let a
// suffix candidate silently consume a previously chosen neighbouring word.
GridComposer::Choices JapaneseComposer::choices(const Segment& segment, bool) {
  Choices found;
  if (!segment.length || segment.start + segment.length > grid_.length()) return found;
  // Then the shorter words from the same start, longest first, as 中 lists them: picking one goes on to the
  // rest (Controller::pick). Not their kana, which typing gives.
  auto addShorter = [&] {
    const auto& span = grid_.spans()[segment.start];
    for (size_t length = std::min(segment.length - 1, Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength); length; --length) {
      const auto& node = span.nodeOf(length);
      if (!node) continue;
      std::string kana = node->reading();
      std::erase(kana, '-');
      for (const auto& word : node->unigrams()) {
        std::string hiragana;
        for (size_t at = 0; at < word.value().size();) {
          auto cp = NextCodePoint(word.value(), at);
          AppendUtf8(hiragana, cp >= U'ァ' && cp <= U'ヶ' ? cp - 0x60 : cp);
        }
        if (hiragana != kana) found.emplace_back(segment.start, Candidate(node->reading(), word.value(), word.rawValue()));
      }
    }
  };
  auto names = lm_->japaneseNames(segment.reading);
  for (const auto& name : names) found.emplace_back(segment.start, Candidate(segment.reading, name.text));
  if (segment.length > Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength) {
    addShorter();
    return found;
  }
  const auto& node = grid_.spans()[segment.start].nodeOf(segment.length);
  if (!node) {
    addShorter();
    return found;
  }
  Choices extra;
  extra.swap(found);
  for (size_t i = 0; i < segments_.size(); ++i) {
    if (segments_[i].start != segment.start || segments_[i].length != segment.length) continue;
    for (const auto& value : segmentWords_[i]) {
      for (const auto& word : node->unigrams()) {
        if (word.value() == value) {
          found.emplace_back(segment.start, Candidate(node->reading(), value, word.rawValue()));
          break;
        }
      }
    }
    break;
  }
  for (const auto& word : node->unigrams()) {
    found.emplace_back(segment.start, Candidate(node->reading(), word.value(), word.rawValue()));
  }
  for (const auto& entry : extra) found.push_back(entry);
  // Not the lattice's words: choose() writes one in as it is.
  std::string kana = segment.reading;
  std::erase(kana, '-');
  for (auto& form : DateTimeForms(kana)) found.emplace_back(segment.start, Candidate(segment.reading, std::move(form)));
  addShorter();
  return found;
}

std::vector<std::string> JapaneseComposer::candidates(const Segment& segment, bool fromEnd) {
  std::vector<std::string> values;
  std::unordered_set<std::string> seen;
  for (const auto& [at, candidate] : choices(segment, fromEnd)) {
    if (seen.insert(candidate.value).second) values.push_back(candidate.value);
  }
  rankByContext(segment, values);
  return values;
}

// Use the neighbouring segments to break close ties. Keep manual alternatives
// behind the ordinary list and never change a locked segment or user entry.
void JapaneseComposer::rankByContext(const Segment& segment, std::vector<std::string>& values) const {
  if (segment.chosen || values.size() < 2 || segments_.size() < 2) return;
  const auto& model = lm_->japaneseContext();
  JapaneseContext::Entry left, right;
  for (const auto& other : segments_) {
    if (other.start + other.length == segment.start) left = model.lookup(other.reading, other.text);
    if (other.start == segment.start + segment.length) right = model.lookup(other.reading, other.text);
  }
  if (!left.known && !right.known) return;
  std::vector<std::pair<int, size_t>> order;
  for (size_t i = 0; i < values.size() && i < 12; ++i) {
    auto entry = model.lookup(segment.reading, values[i]);
    if (!entry.known || lm_->isUserPhrase(segment.reading, values[i])) break;
    order.emplace_back(model.cost(left, entry) + model.cost(entry, right) + 8 * static_cast<int>(i), i);
  }
  std::sort(order.begin(), order.end());
  std::vector<std::string> sorted;
  for (auto [cost, index] : order) sorted.push_back(std::move(values[index]));
  std::move(sorted.begin(), sorted.end(), values.begin());
}

std::string JapaneseComposer::readingOf(const Segment& segment, const std::string& value, bool fromEnd) {
  for (const auto& [start, candidate] : choices(segment, fromEnd)) {
    if (candidate.value == value) return candidate.reading;
  }
  return "";
}

void JapaneseComposer::reloadWords() {
  std::vector<std::string> readings = grid_.readings();
  size_t cursor = grid_.cursor();
  grid_ = Formosa::Gramambular2::ReadingGrid(lm_);
  std::vector<std::string> typed = std::move(typed_);
  typed_.clear();
  size_t kept = 0;
  for (size_t i = 0; i < readings.size(); i++) {
    if (insertReading(readings[i], typed[i]) && i < cursor) kept++;
  }
  grid_.setCursor(kept);
  walk();
}

bool JapaneseComposer::forgetLearnedWord(const Segment& segment, const std::string& value, bool fromEnd) {
  return forgetChoice(segment, value, fromEnd);
}

bool JapaneseComposer::choose(const Segment& segment, const std::string& value, bool fromEnd) {
  std::string displaced = segment.text;
  for (const auto& [start, candidate] : choices(segment, fromEnd)) {
    if (candidate.value != value) continue;
    size_t length = std::count(candidate.reading.begin(), candidate.reading.end(), kSeparator) + 1;
    Choice undo{start, length, {}, {}};
    for (size_t i = start; i < start + length; i++) {
      undo.readings.push_back(grid_.readings()[i]);
      undo.letters.push_back(typedLetters(i));
    }
    if (length > Formosa::Gramambular2::ReadingGrid::kMaximumSpanLength ||
        !grid_.overrideCandidate(start, candidate)) {
      // Unbounded names are explicit choices, not automatic homophones.
      // Keep one editable unit per character, preserving surrounding text.
      size_t cursor = grid_.cursor();
      grid_.setCursor(start + length);
      for (size_t i = 0; i < length; ++i) deleteReadingBeforeCursor();
      std::string letters = Join(undo.letters, undo.letters.size());
      for (size_t at = 0; at < value.size();) {
        auto cp = NextCodePoint(value, at);
        insertReading(kLiteral + EncodeUtf8(cp), letters);
        letters.clear();
      }
      size_t inserted = grid_.cursor() - start;
      grid_.setCursor(cursor >= start + length ? cursor - length + inserted : std::min(cursor, start + inserted));
      walk();
      return true;
    } else {
      undoableChoices_.push_back(std::move(undo));
      walk();
      std::string previousReading, previousValue, hanContext = decoder_.hanBefore();
      for (const Segment& before : segments_) {
        if (before.start + before.length <= start) hanContext += before.text;
        if (before.start + before.length == start) {
          previousReading = before.reading;
          previousValue = before.text;
        }
      }
      if (!candidate.reading.empty() && candidate.reading[0] == '_') return true;
      bool isDefaultPick = (start == segment.start && length == segment.length && value == displaced);
      if (isDefaultPick || !learning_) return true;
      if (userModel_) {
        userModel_->observe(LatticeDecoder::UserKey(previousReading, previousValue, candidate.reading), value, Now());
      }
      if (userChoices_) {
        const auto& gridR = grid_.readings();
        std::string nextSyl = (start + length < gridR.size()) ? gridR[start + length] : "";
        userChoices_->observe(hanContext, nextSyl, candidate.reading, value, displaced);
      }
      return true;
    }
  }
  return false;
}

// Long compounds have lexical costs. Admit names without cost data only
// when unambiguous, and never cross a locked choice.
void JapaneseComposer::addNames(Lattice& lattice) const {
  if (lattice.length < 9) return;
  std::vector<bool> locked(lattice.length);
  for (const auto& node : lattice.nodes) {
    if (node.overridden || node.punctuation) {
      std::fill_n(locked.begin() + node.start, node.length, true);
    }
  }
  const size_t original = lattice.nodes.size();
  for (size_t start = 0; start + 9 <= lattice.length; ++start) {
    std::string reading, kana;
    for (size_t end = start; end < lattice.length && !locked[end]; ++end) {
      if (end != start) reading += '-';
      reading += lattice.unitReadings[end];
      kana += lattice.unitReadings[end];
      size_t length = end - start + 1;
      if (length < 9) continue;
      if (!lm_->hasNamePrefix(kana)) break;
      auto names = lm_->japaneseNames(reading);
      if (names.empty()) continue;
      LatticeNode node;
      node.start = start;
      node.unitCount = node.length = length;
      node.reading = reading;
      for (const auto& name : names) {
        // Pure script conversions remain available manually. They should
        // not suppress a mixed-script sentence with the same reading.
        std::string normalized;
        for (size_t at = 0; at < name.text.size();) {
          auto cp = NextCodePoint(name.text, at);
          AppendUtf8(normalized, cp >= U'ァ' && cp <= U'ヶ' ? cp - 0x60 : cp);
        }
        if (normalized == kana && names.size() > 1) continue;
        auto entry = lm_->japaneseContext().lookup(reading, name.text);
        if (entry.known) node.unigramsOwned.emplace_back(name.text, -6.0 - entry.lexical / 3000.0);
        else if (names.size() == 1 && !name.types.empty()) node.unigramsOwned.emplace_back(name.text, -9.5);
      }
      if (node.unigramsOwned.empty()) continue;
      lattice.nodes.push_back(std::move(node));
    }
  }
  if (original != lattice.nodes.size()) {
    std::stable_sort(lattice.nodes.begin(), lattice.nodes.end(), [](const auto& a, const auto& b) {
      return std::tie(a.start, a.length) < std::tie(b.start, b.length);
    });
  }
}

void JapaneseComposer::setSentenceModel(std::shared_ptr<const SentenceModel> sentences) {
  sentences_ = std::move(sentences);
  sentenceCache_.clear();
  walk();
}

void JapaneseComposer::walk() {
  if (lm_ && !FileReads::kComposersKeepPages) lm_->releasePages();
  segments_.clear();
  segmentWords_.clear();
  if (grid_.length() == 0) return;
  Lattice lattice = gridLattice(/*liftOverrides=*/false);
  std::erase_if(lattice.nodes, [](const auto& node) {
    return !node.overridden && !node.unigrams().empty() &&
           node.unigrams().front().score() == SingleKanji::kManualScore;
  });
  // Reward an exact dictionary match without favouring arbitrary long
  // fragments inside sentences. Leave explicit choices and kana alone.
  for (auto& node : lattice.nodes) {
    if (node.length == lattice.length && node.length >= 3 && !node.overridden &&
        !node.punctuation && node.unigrams().front().score() > -10) {
      node.extraPenalty += 1.5;
    }
  }
  addNames(lattice);
  const auto& context = lm_->japaneseContext();
  if (context.loaded() && grid_.length() > 1) {
    lattice.label = [&context](const std::string& reading, const std::string& word) {
      auto entry = context.lookup(reading, word);
      return entry.known ? 1U + (entry.left | (entry.right << 12)) : 0U;
    };
    lattice.transition = [&context](uint32_t from, uint32_t to) {
      if (!from || !to) return 0.0;
      return context.transition((from - 1) >> 12, (to - 1) & 4095);
    };
  }
  lattice.allowSandhi = false;
  lattice.allowPickExtension = true;
  lattice.markDoubtful = true;
  DecodeResult decoded = decoder_.decode(lattice);
  segments_ = std::move(decoded.segments);
  segmentWords_ = std::move(decoded.segmentWords);
  // Short standalone readings depend heavily on sentence-initial usage.
  bool protectedPath = lattice.length <= 3 && segments_.size() == 1;
  std::string lastReading, lastWord;
  for (const auto& segment : segments_) {
    if (segment.chosen || (segment.length > 8 && !context.lookup(segment.reading, segment.text).known) ||
        lm_->isUserPhrase(segment.reading, segment.text) ||
        (userModel_ && userModel_->suggest(LatticeDecoder::UserKey(lastReading, lastWord, segment.reading), Now()).candidate == segment.text)) {
      protectedPath = true;
      break;
    }
    lastReading = segment.reading;
    lastWord = segment.text;
  }
  if (!protectedPath) {
    auto paths = JapanesePaths(context, lattice, segments_, sentences_ ? JapaneseRerank::kPaths : 1);
    if (!paths.empty()) {
      auto path = std::move(paths[sentences_ ? JapaneseRerank(*sentences_).choose(paths, sentenceCache_) : 0].segments);
      // Keep lexical context for a final homophone after a particle when
      // both models agree on all preceding words and boundaries.
      if (path.size() >= 3 && path.size() == segments_.size() &&
          path[path.size() - 2].text == "を" &&
          std::equal(path.begin(), path.end() - 1, segments_.begin(), [](const auto& a, const auto& b) {
            return a.text == b.text && a.length == b.length;
          })) path = segments_;
      std::vector<std::vector<std::string>> ranked;
      size_t i = 0;
      for (auto& word : path) {
        while (i < segments_.size() && segments_[i].start < word.start) ++i;
        if (i < segments_.size() && segments_[i].start == word.start && segments_[i].length == word.length) {
          word.doubtful = segments_[i].doubtful || word.text != segments_[i].text;
          auto& words = segmentWords_[i];
          std::erase(words, word.text);
          words.insert(words.begin(), word.text);
          ranked.push_back(std::move(words));
        } else {
          ranked.push_back({word.text});
        }
      }
      segments_ = std::move(path);
      segmentWords_ = std::move(ranked);
    }
  }
  if (traditional_ && !converting_) {
    for (auto& segment : segments_) {
      if (segment.reading.empty() || segment.reading.front() == '_' || segment.chosen) continue;
      segment.text = segment.reading;
      std::erase(segment.text, '-');
    }
  }
}

}  // namespace ProjectKey
