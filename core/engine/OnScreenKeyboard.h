// Shared layout, key-to-KeyEvent mapping, and visual metrics for the desktop
// on-screen keyboard (#38). Mirrors Project Key's iOS 4x10 key layout and
// PanelMetrics.h dark/light tokens so clicking keys feeds the exact same
// Controller::handleKey pipeline as a hardware keyboard.
#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

#include "controller/Controller.h"

namespace ProjectKey {

enum class OskPage { kZhuyin, kPinyin, kEnglish, kSymbols };

enum class OskKeyAction {
  kEngineKey,
  kDirectText,
  kToggleSymbols,
  kToggleEnglish,
  kToggleShift,
  kSpace,
  kBackspace,
  kReturn,
};

struct OskKey {
  std::string label;
  std::string subLabel;
  std::string input;
  OskKeyAction action = OskKeyAction::kEngineKey;
  bool isTone = false;
  bool isFunction = false;
  float weight = 1.0f;
};

struct OskTapResult {
  bool hasKeyEvent = false;
  KeyEvent keyEvent;
  std::string directText;
};

namespace OskMetrics {
constexpr float kPanelWidth = 656.0f;
constexpr float kCornerRadius = 14.0f;
constexpr float kChromeHeight = 30.0f;
constexpr float kProofHeight = 34.0f;
constexpr float kCandRowHeight = 44.0f;
constexpr float kKeyHeight = 44.0f;
constexpr float kKeyGap = 5.0f;
constexpr float kRowGap = 6.0f;
constexpr float kBodyPadX = 8.0f;
constexpr float kBodyPadTop = 8.0f;
constexpr float kBodyPadBottom = 9.0f;
constexpr float kKeyRadius = 7.0f;
constexpr int kMainRowCount = 4;
constexpr int kMainColumnCount = 10;

namespace Dark {
constexpr uint32_t kSurface = 0x2a3035;
constexpr uint32_t kKey = 0x32383e;
constexpr uint32_t kKeyHover = 0x3c434b;
constexpr uint32_t kKeyActive = 0x272d32;
constexpr uint32_t kKeyFn = 0x2b3137;
constexpr uint32_t kKeyFnHover = 0x353c44;
constexpr uint32_t kKeyTone = 0x2d363a;
constexpr uint32_t kSubLabel = 0x748089;
}  // namespace Dark

namespace Light {
constexpr uint32_t kBackground = 0xf1f3f5;
constexpr uint32_t kSurface = 0xe9edf0;
constexpr uint32_t kKey = 0xffffff;
constexpr uint32_t kKeyHover = 0xf7f9fa;
constexpr uint32_t kKeyActive = 0xe4e8ec;
constexpr uint32_t kKeyFn = 0xe3e7eb;
constexpr uint32_t kKeyFnHover = 0xd8dee4;
constexpr uint32_t kKeyTone = 0xedf5f3;
constexpr uint32_t kSubLabel = 0x7d8891;
}  // namespace Light
}  // namespace OskMetrics

inline const std::vector<std::string>& OskIdlePunctuations() {
  static const std::vector<std::string> kPunctuations = {
      "，", "。", "、", "？", "！", "「", "」", "（", "）",
  };
  return kPunctuations;
}

inline std::string OskApplyShift(const std::string& text, bool shifted) {
  if (!shifted || text.size() != 1) return text;
  unsigned char ch = static_cast<unsigned char>(text[0]);
  if (std::islower(ch)) return std::string(1, static_cast<char>(std::toupper(ch)));
  return text;
}

// 4 rows of 10 keys for the active page, aligned with platforms/ios/Keyboard/KeyboardViewController.mm.
inline std::vector<std::vector<OskKey>> OskMainRows(OskPage page, bool shifted) {
  if (page == OskPage::kZhuyin) {
    return {
        {{"ㄅ", "1", "1"}, {"ㄉ", "2", "2"}, {"ˇ", "3", "3", OskKeyAction::kEngineKey, true},
         {"ˋ", "4", "4", OskKeyAction::kEngineKey, true}, {"ㄓ", "5", "5"},
         {"ˊ", "6", "6", OskKeyAction::kEngineKey, true}, {"˙", "7", "7", OskKeyAction::kEngineKey, true},
         {"ㄚ", "8", "8"}, {"ㄞ", "9", "9"}, {"ㄢ", "0", "0"}},
        {{"ㄆ", "Q", "q"}, {"ㄊ", "W", "w"}, {"ㄍ", "E", "e"}, {"ㄐ", "R", "r"}, {"ㄔ", "T", "t"},
         {"ㄗ", "Y", "y"}, {"ㄧ", "U", "u"}, {"ㄛ", "I", "i"}, {"ㄟ", "O", "o"}, {"ㄣ", "P", "p"}},
        {{"ㄇ", "A", "a"}, {"ㄋ", "S", "s"}, {"ㄎ", "D", "d"}, {"ㄑ", "F", "f"}, {"ㄕ", "G", "g"},
         {"ㄘ", "H", "h"}, {"ㄨ", "J", "j"}, {"ㄜ", "K", "k"}, {"ㄠ", "L", "l"}, {"ㄤ", ";", ";"}},
        {{"ㄈ", "Z", "z"}, {"ㄌ", "X", "x"}, {"ㄏ", "C", "c"}, {"ㄒ", "V", "v"}, {"ㄖ", "B", "b"},
         {"ㄙ", "N", "n"}, {"ㄩ", "M", "m"}, {"ㄝ", ",", ","}, {"ㄡ", ".", "."}, {"ㄥ", "/", "/"}},
    };
  }

  if (page == OskPage::kPinyin) {
    return {
        {{"1", "", "1"}, {"2", "", "2"}, {"3", "", "3"}, {"4", "", "4"}, {"5", "", "5"},
         {"6", "", "6"}, {"7", "", "7"}, {"8", "", "8"}, {"9", "", "9"}, {"0", "", "0"}},
        {{"q", "", "q"}, {"w", "", "w"}, {"e", "", "e"}, {"r", "", "r"}, {"t", "", "t"},
         {"y", "", "y"}, {"u", "", "u"}, {"i", "", "i"}, {"o", "", "o"}, {"p", "", "p"}},
        {{"a", "", "a"}, {"s", "", "s"}, {"d", "", "d"}, {"f", "", "f"}, {"g", "", "g"},
         {"h", "", "h"}, {"j", "", "j"}, {"k", "", "k"}, {"l", "", "l"}, {";", "", ";"}},
        {{"'", "", "'"}, {"z", "", "z"}, {"x", "", "x"}, {"c", "", "c"}, {"v", "", "v"},
         {"b", "", "b"}, {"n", "", "n"}, {"m", "", "m"}, {"?", "", "?"}, {"!", "", "!"}},
    };
  }

  if (page == OskPage::kEnglish) {
    auto letter = [&](const char* ch) -> OskKey {
      std::string shown = OskApplyShift(ch, shifted);
      return {shown, "", shown, OskKeyAction::kDirectText};
    };
    return {
        {{"1", "", "1", OskKeyAction::kDirectText}, {"2", "", "2", OskKeyAction::kDirectText},
         {"3", "", "3", OskKeyAction::kDirectText}, {"4", "", "4", OskKeyAction::kDirectText},
         {"5", "", "5", OskKeyAction::kDirectText}, {"6", "", "6", OskKeyAction::kDirectText},
         {"7", "", "7", OskKeyAction::kDirectText}, {"8", "", "8", OskKeyAction::kDirectText},
         {"9", "", "9", OskKeyAction::kDirectText}, {"0", "", "0", OskKeyAction::kDirectText}},
        {letter("q"), letter("w"), letter("e"), letter("r"), letter("t"),
         letter("y"), letter("u"), letter("i"), letter("o"), letter("p")},
        {letter("a"), letter("s"), letter("d"), letter("f"), letter("g"),
         letter("h"), letter("j"), letter("k"), letter("l"), {"'", "", "'", OskKeyAction::kDirectText}},
        {{"⇧", "", "", OskKeyAction::kToggleShift, false, true}, letter("z"), letter("x"), letter("c"), letter("v"),
         letter("b"), letter("n"), letter("m"), {",", "", ",", OskKeyAction::kDirectText}, {".", "", ".", OskKeyAction::kDirectText}},
    };
  }

  // OskPage::kSymbols
  auto sym = [](const char* ch) -> OskKey { return {ch, "", ch, OskKeyAction::kDirectText}; };
  return {
      {sym("1"), sym("2"), sym("3"), sym("4"), sym("5"), sym("6"), sym("7"), sym("8"), sym("9"), sym("0")},
      {sym("＠"), sym("＃"), sym("＄"), sym("％"), sym("＆"), sym("－"), sym("＋"), sym("（"), sym("）"), sym("／")},
      {sym("＊"), sym("「"), sym("」"), sym("："), sym("；"), sym("、"), sym("～"), sym("『"), sym("』"), sym("＝")},
      {sym("，"), sym("。"), sym("？"), sym("！"), sym("…"), sym("—"), sym("《"), sym("》"), sym("〈"), sym("〉")},
  };
}

// 7-key bottom row matching Project Key's iOS layout and desktop UI prototype.
inline std::vector<OskKey> OskBottomRow(OskPage page, bool composing) {
  const bool isSymbols = page == OskPage::kSymbols;
  const bool isEnglish = page == OskPage::kEnglish;
  const bool isZhuyin = page == OskPage::kZhuyin;
  std::string spaceLabel = composing ? "空白 · 一聲 / 選字" : (isEnglish ? "Space" : "空白");
  std::string comma = isEnglish ? "," : "，";
  return {
      {isSymbols ? "ㄅㄆㄇ" : "?123", "", "", OskKeyAction::kToggleSymbols, false, true, 1.15f},
      {isEnglish ? "中" : "ABC", "", "", OskKeyAction::kToggleEnglish, false, true, 1.05f},
      {comma, "", comma, OskKeyAction::kDirectText, false, true, 0.85f},
      {spaceLabel, "", " ", OskKeyAction::kSpace, false, false, 3.30f},
      {isZhuyin ? "ㄦ" : "。", isZhuyin ? "-" : "", isZhuyin ? "-" : "。",
       isZhuyin ? OskKeyAction::kEngineKey : OskKeyAction::kDirectText, false, !isZhuyin, 0.95f},
      {"⌫", "", "", OskKeyAction::kBackspace, false, true, 1.25f},
      {composing ? "送出 ⏎" : "⏎", "", "\n", OskKeyAction::kReturn, false, !composing, 1.45f},
  };
}

// Converts an on-screen key tap into a Controller::handleKey event or direct text.
inline OskTapResult OskTapForKey(const OskKey& key, OskPage page, bool shifted) {
  OskTapResult result;
  switch (key.action) {
    case OskKeyAction::kEngineKey: {
      result.hasKeyEvent = true;
      result.keyEvent.key = Key::kCharacter;
      result.keyEvent.characters = (page == OskPage::kEnglish) ? OskApplyShift(key.input, shifted) : key.input;
      result.keyEvent.shift = shifted;
      if (key.input.size() == 1 && key.input[0] >= '1' && key.input[0] <= '9') {
        result.keyEvent.digitKey = key.input[0];
      }
      result.directText = result.keyEvent.characters;
      return result;
    }
    case OskKeyAction::kDirectText: {
      result.directText = (page == OskPage::kEnglish) ? OskApplyShift(key.input, shifted) : key.input;
      return result;
    }
    case OskKeyAction::kSpace: {
      result.hasKeyEvent = true;
      result.keyEvent.key = Key::kSpace;
      result.keyEvent.characters = " ";
      result.directText = " ";
      return result;
    }
    case OskKeyAction::kBackspace: {
      result.hasKeyEvent = true;
      result.keyEvent.key = Key::kBackspace;
      return result;
    }
    case OskKeyAction::kReturn: {
      result.hasKeyEvent = true;
      result.keyEvent.key = Key::kReturn;
      result.keyEvent.characters = "\r";
      result.directText = "\n";
      return result;
    }
    case OskKeyAction::kToggleSymbols:
    case OskKeyAction::kToggleEnglish:
    case OskKeyAction::kToggleShift:
      return result;
  }
  return result;
}

}  // namespace ProjectKey
