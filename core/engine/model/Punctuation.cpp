#include "model/Punctuation.h"

#include <array>

#include "common/Utf8.h"
#include "model/Lexicon.h"

namespace ProjectKey::Punctuation {

namespace {

// Romanization / Shuangpin punctuation rules (all 19 schemes share the HanyuPinyin layout name).
// Sentence-ending marks (, . ; : ? !) stay single-candidate so they commit immediately without
// blocking Enter; ambiguous or bracket marks (/ < > " _ -) offer candidates selectable via Down.
constexpr std::array<std::string_view, 1> kHanyuPeriod = {"。"};
constexpr std::array<std::string_view, 4> kHanyuSlash = {"、", "/", "／", "÷"};
constexpr std::array<std::string_view, 8> kHanyuLess = {"《", "〈", "「", "『", "【", "〔", "＜", "<"};
constexpr std::array<std::string_view, 8> kHanyuGreater = {"》", "〉", "」", "』", "】", "〕", "＞", ">"};
constexpr std::array<std::string_view, 7> kHanyuQuote = {"「", "」", "『", "』", "“", "”", "\""};
constexpr std::array<std::string_view, 7> kHanyuQuoteClose = {"」", "「", "』", "『", "”", "“", "\""};
constexpr std::array<std::string_view, 7> kHanyuUnderscore = {"＿", "——", "……", "—", "…", "－", "─"};
constexpr std::array<std::string_view, 3> kHanyuHyphen = {"─", "—", "－"};

}  // namespace

std::span<const std::string_view> Marks(std::string_view reading) {
  if (reading == "_punctuation_HanyuPinyin_.") return kHanyuPeriod;
  if (reading == "_punctuation_HanyuPinyin_/") return kHanyuSlash;
  if (reading == "_punctuation_HanyuPinyin_<") return kHanyuLess;
  if (reading == "_punctuation_HanyuPinyin_>") return kHanyuGreater;
  if (reading == "_punctuation_HanyuPinyin_\"") return kHanyuQuote;
  if (reading == "_punctuation_HanyuPinyin_\"_close") return kHanyuQuoteClose;
  if (reading == "_punctuation_HanyuPinyin__") return kHanyuUnderscore;
  if (reading == "_punctuation_HanyuPinyin_-") return kHanyuHyphen;
  return {};
}

const std::string& UserReading(const std::string& reading) {
  static const std::string quote = "_punctuation_HanyuPinyin_\"";
  return reading == "_punctuation_HanyuPinyin_\"_close" ? quote : reading;
}

std::string Reading(Lexicon& lm, std::string_view layoutName, char key, bool control) {
  if (control && key != '?' && key != ':') {
    std::string reading = "_ctrl_punctuation_" + std::string(1, key);
    return lm.hasUnigrams(reading) ? reading : "";
  }
  std::string specific = "_punctuation_";
  specific.append(layoutName);
  specific.push_back('_');
  specific.push_back(key);
  if (lm.hasUnigrams(specific)) return specific;
  std::string generic = "_punctuation_";
  generic.push_back(key);
  return lm.hasUnigrams(generic) ? generic : "";
}

bool LeavesQuoteOpen(std::string_view text) {
  bool open = false;
  for (size_t i = 0; i < text.size();) {
    char32_t cp = NextCodePoint(text, i);
    if (cp == U'\n' || cp == U'\r') open = false;
    else if (cp == U'「') open = true;
    else if (cp == U'」') open = false;
  }
  return open;
}

}  // namespace ProjectKey::Punctuation
