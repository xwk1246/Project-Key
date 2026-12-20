#pragma once
#include <algorithm>
#include <functional>
#include <optional>

#include "OnScreenKeyboard.h"
#include "common/Client.h"

namespace ProjectKey {

// The on-screen keyboard's layout and clicks for Windows and Linux, in logical pixels: the macOS
// panel's (platforms/macos/Sources/OnScreenKeyboardPanel.mm), so it looks the same everywhere. From
// the top: the bar (the page's badge and name, then the 拼音／注音 switch, 釘選 where the platform
// can, and ✕), the proof row while composing, the first candidates or else punctuation, the
// unfolded candidates, the 4x10 keys and the bottom row.
struct DesktopKeyboard {
  static constexpr float kChromeButtonHeight = 22, kChromeButtonGap = 4, kExpandButtonWidth = 32;
  static constexpr float kCandidatePadX = 10, kCandidateGap = 3, kCandidateRadius = 8, kProofPadX = 14;
  static constexpr float kPunctuationWidth = 34, kPunctuationHeight = 32, kPunctuationGap = 4;
  static constexpr float kDrawerRowHeight = 36, kDrawerGap = 5, kDrawerPad = 8;
  static constexpr int kDrawerColumns = 6, kDrawerRows = 3, kInlineCandidates = 6;
  // The fonts' sizes, which the platforms measure text in.
  static constexpr float kCandidateSize = 18, kCandidateNumberSize = 11.5f;

  enum class Hit { kNone, kDrag, kLayoutSwitch, kPin, kClose, kExpand, kCandidate, kPunctuation, kKey };
  struct Item {
    Hit kind = Hit::kNone;
    float x = 0, y = 0, w = 0, h = 0;
    int row = -1, index = -1;
    OskKey key;
    std::string text;
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
  };
  // What a click did that the platform carries out: type tap, choose candidate (row, index), unfold
  // the candidates (kExpand), close, or pin.
  struct Click {
    Hit kind = Hit::kNone;
    int row = -1, index = -1;
    std::optional<OskTapResult> tap;
  };
  struct PageMeta {
    const char *badge, *title, *switchLabel;
  };
  // A text's width in the panel's font of that size; mono for the candidates' numbers.
  using Measure = std::function<float(const std::string& text, float size, bool mono)>;

  OskPage page = OskPage::kZhuyin, languagePage = OskPage::kZhuyin;
  bool shifted = false;
  bool pinnable = false;  // the platform can keep it above other windows or not
  bool pinned = true;
  std::optional<PanelContent> content;  // what the candidate window would show
  std::vector<Item> items;
  int hovered = -1;

  static PageMeta MetaFor(OskPage page) {
    switch (page) {
      case OskPage::kZhuyin: return {"ㄅ", "大千注音", "拼音"};
      case OskPage::kPinyin: return {"拼", "漢語拼音", "注音"};
      case OskPage::kEnglish: return {"A", "英文 ABC", "拼音"};
      case OskPage::kSymbols: return {"符", "標點符號", "注音"};
    }
    return {"ㄅ", "大千注音", "拼音"};
  }

  void open(bool romanized) {
    page = languagePage = romanized ? OskPage::kPinyin : OskPage::kZhuyin;
    shifted = false;
    hovered = -1;
  }

  bool composing() const {
    return content && (!content->segments.empty() || !content->pendingReading.empty() || !content->rows.empty());
  }

  size_t candidateCount() const {
    size_t count = 0;
    if (content) for (const auto& row : content->rows) count += row.size();
    return count;
  }

  float drawerHeight() const {
    if (!composing() || !content->expanded) return 0;
    size_t count = candidateCount();
    if (!count) return 0;
    size_t rows = std::min<size_t>(kDrawerRows, (count + kDrawerColumns - 1) / kDrawerColumns);
    return kDrawerPad * 2 + rows * kDrawerRowHeight + (rows - 1) * kDrawerGap;
  }

  float candidateTop() const { return OskMetrics::kChromeHeight + (composing() ? OskMetrics::kProofHeight : 0); }
  float keysTop() const { return candidateTop() + OskMetrics::kCandRowHeight + drawerHeight(); }

  float height() const {
    using namespace OskMetrics;
    return keysTop() + kBodyPadTop + (kMainRowCount + 1) * kKeyHeight + kMainRowCount * kRowGap + kBodyPadBottom;
  }

  void layout(const Measure& measure) {
    using namespace OskMetrics;
    items.clear();
    const float width = kPanelWidth;
    const bool typing = composing();

    // The bar's buttons, from the right; the rest of it moves the window.
    float buttonY = (kChromeHeight - kChromeButtonHeight) / 2, right = width - 10;
    auto button = [&](Hit kind, float w) {
      right -= w;
      items.push_back({kind, right, buttonY, w, kChromeButtonHeight});
      right -= kChromeButtonGap;
    };
    button(Hit::kClose, 24);
    if (pinnable) button(Hit::kPin, 38);
    button(Hit::kLayoutSwitch, 38);
    items.push_back({Hit::kDrag, 0, 0, right, kChromeHeight});

    float y = candidateTop();
    if (typing) {
      Item expand{Hit::kExpand, width - 8 - kExpandButtonWidth, y + (kCandRowHeight - 32) / 2, kExpandButtonWidth, 32};
      if (content->rows.size() > 1 || !content->pageLabel.empty() || content->expanded) items.push_back(expand);
      const std::vector<std::string> none;
      const auto& first = content->rows.empty() ? none : content->rows[0];
      float x = 8, maxX = expand.x - 6;
      for (size_t i = 0; i < std::min<size_t>(first.size(), kInlineCandidates); i++) {
        float w = kCandidatePadX * 2 + measure(std::to_string(i + 1), kCandidateNumberSize, true) + 5 +
                  measure(first[i], kCandidateSize, false);
        if (x + w > maxX) break;
        items.push_back({Hit::kCandidate, x, y + 5, w, kCandRowHeight - 10, 0, static_cast<int>(i), {}, first[i]});
        x += w + kCandidateGap;
      }
    } else {
      float x = 8;
      const auto& punctuations = OskIdlePunctuations();
      for (size_t i = 0; i < punctuations.size(); i++) {
        items.push_back({Hit::kPunctuation, x, y + (kCandRowHeight - kPunctuationHeight) / 2, kPunctuationWidth,
                         kPunctuationHeight, -1, static_cast<int>(i), {}, punctuations[i]});
        x += kPunctuationWidth + kPunctuationGap;
      }
    }
    y += kCandRowHeight;

    if (float drawer = drawerHeight()) {
      float w = (width - kDrawerPad * 2 - (kDrawerColumns - 1) * kDrawerGap) / kDrawerColumns;
      int flat = 0;
      for (size_t r = 0; r < content->rows.size(); r++) {
        for (size_t c = 0; c < content->rows[r].size() && flat / kDrawerColumns < kDrawerRows; c++, flat++) {
          int gridRow = flat / kDrawerColumns, gridColumn = flat % kDrawerColumns;
          items.push_back({Hit::kCandidate, kDrawerPad + gridColumn * (w + kDrawerGap),
                           y + kDrawerPad + gridRow * (kDrawerRowHeight + kDrawerGap), w, kDrawerRowHeight,
                           static_cast<int>(r), static_cast<int>(c), {}, content->rows[r][c]});
        }
      }
      y += drawer;
    }

    y += kBodyPadTop;
    const float available = width - kBodyPadX * 2;
    const float keyWidth = (available - (kMainColumnCount - 1) * kKeyGap) / kMainColumnCount;
    auto rows = OskMainRows(page, shifted);
    for (size_t r = 0; r < rows.size(); r++) {
      float x = kBodyPadX;
      for (size_t c = 0; c < rows[r].size(); c++) {
        items.push_back({Hit::kKey, x, y, keyWidth, kKeyHeight, static_cast<int>(r), static_cast<int>(c), rows[r][c]});
        x += keyWidth + kKeyGap;
      }
      y += kKeyHeight + kRowGap;
    }
    auto bottom = OskBottomRow(page, typing);
    float total = 0;
    for (const auto& key : bottom) total += key.weight;
    const float room = available - (bottom.size() - 1) * kKeyGap;
    float x = kBodyPadX;
    for (size_t i = 0; i < bottom.size(); i++) {
      float w = room * bottom[i].weight / total;
      items.push_back({Hit::kKey, x, y, w, kKeyHeight, kMainRowCount, static_cast<int>(i), bottom[i]});
      x += w + kKeyGap;
    }
  }

  int itemAt(float x, float y) const {
    for (size_t i = 0; i < items.size(); i++) {
      if (items[i].contains(x, y)) return static_cast<int>(i);
    }
    return -1;
  }

  // Pages and Shift change here; the caller lays out again after any click.
  Click click(float x, float y) {
    int at = itemAt(x, y);
    if (at < 0) return {};
    const Item item = items[at];
    switch (item.kind) {
      case Hit::kKey: return {Hit::kKey, -1, -1, press(item.key)};
      case Hit::kPunctuation: {
        OskTapResult tap;
        tap.directText = item.text;
        return {Hit::kPunctuation, -1, -1, tap};
      }
      case Hit::kLayoutSwitch:
        page = languagePage = page == OskPage::kPinyin ? OskPage::kZhuyin : OskPage::kPinyin;
        return {Hit::kLayoutSwitch};
      case Hit::kPin:
        pinned = !pinned;
        return {Hit::kPin};
      default: return {item.kind, item.row, item.index};
    }
  }

 private:
  std::optional<OskTapResult> press(const OskKey& key) {
    switch (key.action) {
      case OskKeyAction::kToggleSymbols:
        page = page == OskPage::kSymbols ? languagePage : OskPage::kSymbols;
        shifted = false;
        return std::nullopt;
      case OskKeyAction::kToggleEnglish:
        if (page == OskPage::kZhuyin || page == OskPage::kPinyin) languagePage = page;
        page = page == OskPage::kEnglish ? languagePage : OskPage::kEnglish;
        shifted = false;
        return std::nullopt;
      case OskKeyAction::kToggleShift:
        shifted = !shifted;
        return std::nullopt;
      default: {
        OskTapResult tap = OskTapForKey(key, page, shifted);
        if (page == OskPage::kEnglish) shifted = false;  // one capital, as on macOS
        return tap;
      }
    }
  }
};

}  // namespace ProjectKey
