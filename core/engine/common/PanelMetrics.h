// The candidate window's and 中／英 badge's metrics, colors and motion, the
// same on macOS, Windows and Linux (docs/design/candidate-window, round 03).
// Lengths are device-independent pixels. Each platform keeps its own fonts,
// font sizes and corner radii, which follow the system's look.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "common/Utf8.h"

namespace ProjectKey::Metrics {

constexpr float kGapToText = 8, kAnchorInset = 16;
// Keycap after the proof text: 20px tall, 6px side padding, 10px from the text.
constexpr float kKeyGap = 10, kKeyHeight = 20, kKeyPadding = 6, kKeyRadius = 5, kKeyLip = 1.5;
// Candidate row: padding 6 on the left, top and bottom; cells padding 5 11 6, 25px line, 5px label gap, 2px apart.
constexpr float kRowTop = 6, kRowBottom = 6, kRowLeft = 6;
constexpr float kCellTop = 5, kCellBottom = 6, kCellSide = 11, kCellLine = 25, kLabelGap = 5, kCellGap = 2;
constexpr float kCellHeight = kCellTop + kCellLine + kCellBottom;
constexpr float kSingleRowHeight = kRowTop + kCellHeight + kRowBottom;

// Keep the window height stable when deleting leaves only the proof.
// Spelling adds a line above the sentence. Marks sit in the bottom padding.
constexpr float kProofLeft = 19, kProofRight = 19, kProofLine = 20;
constexpr float kProofPad = (kSingleRowHeight - kProofLine) / 2;
constexpr float kMarkGap = 3, kMarkHeight = 2, kMarkInset = 1;
constexpr float ProofRowHeight(bool hasSpelling) {
  return kSingleRowHeight + (hasSpelling ? kProofLine : 0);
}

// Setting::kInputWindowScale: independent scale percent for the separate input window (80% to 200%).
inline constexpr int kMinInputWindowScale = 80, kDefaultInputWindowScale = 100, kMaxInputWindowScale = 200;
inline float InputWindowScale(int percent) {
  if (percent <= 0) return 1.f;
  return static_cast<float>(std::clamp(percent, kMinInputWindowScale, kMaxInputWindowScale)) / 100.f;
}

constexpr float kPageLeft = 6;  // after the grid's last column
// A chevron at the first row's end: down while folded with more rows (instead of the page
// label), up after the page label while unfolded. 10 x 5, 1.5px strokes, 8px after the label,
// centered in the row and as far from the window's right edge as from the row's top and bottom.
constexpr float kChevronWidth = 10, kChevronHeight = 5, kChevronLine = 1.5f, kChevronGap = 8;
constexpr float kChevronMiddle = kRowTop + kCellHeight / 2;  // below the row's top
constexpr float kChevronInset = kChevronMiddle - kChevronHeight / 2;
// The row shown while typing (selectedRow -1) looks as when choosing from it: digits, and the
// guess (selection) highlighted.
// The Tab hint's own window (Environment::hintWindow), this far from the candidate
// window, on the side away from the text.
constexpr float kHintGap = 6;
// Gap from the candidates to the separate proof window.
constexpr float kProofWindowGap = 6;
// 中／英 badge.
constexpr float kBadgeSide = 30, kBadgePadding = 11;
// Dictation in the badge (DictationView): while recording, kVoiceBars rounded bars in the text
// color, centered on the badge's middle and kBarMin to kBarMax tall as the voice is loud; its
// label kBarLabelGap after them.
constexpr int kVoiceBars = 5;
constexpr float kBarWidth = 3, kBarGap = 3, kBarMin = 3, kBarMax = 16, kBarLabelGap = 8;
constexpr float kBarsWidth = kVoiceBars * kBarWidth + (kVoiceBars - 1) * kBarGap;
// The badge's content as wide as it is: bars (when there are), then the label labelWidth wide.
inline float DictationWidth(bool bars, float labelWidth) {
  return (bars ? kBarsWidth : 0) + (bars && labelWidth > 0 ? kBarLabelGap : 0) + labelWidth;
}
// While transcribing, the label breathes: its alpha eases from 1 to kBreathLow and back every
// kBreathMs, elapsedMs after transcribing began. Held at 1 where the system asks for less motion.
constexpr int kBreathMs = 1600;
constexpr float kBreathLow = 0.35f;
inline float BreathAlpha(float elapsedMs) {
  return kBreathLow + (1 - kBreathLow) * (0.5f + 0.5f * std::cos(6.2831853f * elapsedMs / kBreathMs));
}
// Motion: the selection slides, the grid grows and folds; the badge fades, and so do the
// candidate and hint windows as they open and close.
constexpr int kSlideMs = 120, kResizeMs = 160, kBadgeFadeInMs = 120, kBadgeHoldMs = 800, kBadgeFadeOutMs = 250;
constexpr int kWindowFadeMs = 120;

// Right edge of the grid's last column, without a trailing inter-cell gap.
constexpr float GridRight(float columnWidth, int gridColumns) {
  return gridColumns > 0 ? kRowLeft + gridColumns * columnWidth + (gridColumns - 1) * kCellGap : kRowLeft;
}

inline bool IsEmojiBaseCodePoint(char32_t cp) {
  return (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF) ||
         (cp >= 0x231A && cp <= 0x23FF) || (cp >= 0x2B00 && cp <= 0x2BFF) ||
         cp == 0x00A9 || cp == 0x00AE || cp == 0x203C || cp == 0x2049 ||
         cp == 0x2122 || cp == 0x2139 || (cp >= 0x2194 && cp <= 0x2199) ||
         cp == 0x21A9 || cp == 0x21AA || cp == 0x24C2 || cp == 0x25AA || cp == 0x25AB ||
         cp == 0x25B6 || cp == 0x25C0 || (cp >= 0x25FB && cp <= 0x25FE) ||
         cp == 0x2934 || cp == 0x2935 || cp == 0x3030 || cp == 0x303D ||
         cp == 0x3297 || cp == 0x3299 || cp == 0x20E3;
}

inline bool IsSingleEmoji(std::string_view text) {
  if (text.empty()) return false;
  char32_t cps[16];
  size_t n = 0;
  bool hasBase = false;
  bool hasKeycap = false;
  for (size_t i = 0; i < text.size();) {
    if (n >= 16) return false;
    char32_t cp = NextCodePoint(text, i);
    cps[n++] = cp;
    if (IsEmojiBaseCodePoint(cp)) hasBase = true;
    if (cp == 0x20E3) hasKeycap = true;
  }
  if (!hasBase) return false;
  if (n == 2 && cps[0] >= 0x1F1E6 && cps[0] <= 0x1F1FF && cps[1] >= 0x1F1E6 && cps[1] <= 0x1F1FF) return true;
  if (hasKeycap && n <= 3) return true;
  for (size_t i = 1; i < n;) {
    char32_t cp = cps[i];
    if (cp == 0x200D) {
      if (i + 1 >= n) return false;
      i += 2;
    } else if (cp == 0xFE0E || cp == 0xFE0F || cp == 0x20E3 ||
               (cp >= 0x1F3FB && cp <= 0x1F3FF) || (cp >= 0xE0020 && cp <= 0xE007F)) {
      i++;
    } else {
      return false;
    }
  }
  return true;
}

// Full-width em count for candidates whose grid span is known without font shaping:
// 1 for any single code point or single emoji grapheme, N for pure full-width CJK/Kana/Bopomofo text,
// 0 to fall back to font metrics.
inline int EstimatedFullWidthUnits(std::string_view text) {
  if (text.empty()) return 0;
  if (IsSingleEmoji(text)) return 1;
  int count = 0;
  bool allFull = true;
  for (size_t i = 0; i < text.size();) {
    char32_t cp = NextCodePoint(text, i);
    bool full = (cp >= 0x3000 && cp <= 0x312F) || (cp >= 0x31A0 && cp <= 0x31BF) ||
                (cp >= 0x3200 && cp <= 0x33FF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
                (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0xF900 && cp <= 0xFAFF) ||
                (cp >= 0xFF01 && cp <= 0xFF60) || (cp >= 0x20000 && cp <= 0x3FFFF);
    if (!full) allFull = false;
    count++;
    if (!allFull && count > 1) return 0;
  }
  return count;
}

inline int EstimatedColumns(int units, float cellPadding, float emWidth, float columnWidth, int maxColumns) {
  if (units <= 2) return 1;
  int span = static_cast<int>(std::ceil((cellPadding + static_cast<float>(units) * emWidth + kCellGap) / (columnWidth + kCellGap)));
  return std::clamp(span, 1, maxColumns);
}

// Where a row's cells sit. Unfolded they take their grid columns (a span of columnWidth), so the
// rows below line up; folded, the one row shown packs each cell at its own natural width, with no
// slack inside a cell for the grid's sake.
struct CellBox {
  float left, width;
  float top = 0;  // below its row's top: 0 but in a column (ColumnCells)
};
inline std::vector<CellBox> RowCells(const std::vector<int>& spans, const std::vector<float>& naturalWidths, float columnWidth, bool onGrid) {
  std::vector<CellBox> cells;
  float left = kRowLeft;
  for (size_t i = 0; i < spans.size(); i++) {
    float width = onGrid ? spans[i] * columnWidth + (spans[i] - 1) * kCellGap : naturalWidths[i];
    cells.push_back({left, width});
    left += width + kCellGap;
  }
  return cells;
}

// 直式 (PanelContent::vertical): the row's cells one under another, all as wide as the widest and
// at least minWidth, the page line's (PageLineWidth), so the column fills the window.
inline std::vector<CellBox> ColumnCells(const std::vector<float>& naturalWidths, float minWidth = 0) {
  float width = std::max(minWidth, naturalWidths.empty() ? 0 : *std::max_element(naturalWidths.begin(), naturalWidths.end()));
  std::vector<CellBox> cells;
  for (size_t i = 0; i < naturalWidths.size(); i++) cells.push_back({kRowLeft, width, i * (kCellHeight + kCellGap)});
  return cells;
}

// 直式's page label, with no grid to unfold and no chevron: on a line of its own under the column,
// its right edge as far in as the cells' text (kCellSide).
constexpr float kPageLine = 18;

// The visible frames keep their own widths. Their shared extent lets the desktop
// move them together when there is not enough room to the right of the caret.
struct PopupSpan {
  int left, width;
  int right() const { return left + width; }
};

inline PopupSpan AlignedPopups(int anchor, int screenWidth, int candidates, int proof, int hint) {
  int width = std::max({candidates, proof, hint});
  return {std::clamp(anchor, 0, std::max(0, screenWidth - width)), width};
}

inline int FullPageHeight(bool vertical, int columns, double scale, int gridRows = 1) {
  int count = std::max(1, vertical ? columns : gridRows);
  float rows = kSingleRowHeight + (count - 1) * (kCellHeight + kCellGap);
  if (vertical) rows += kPageLine;
  return static_cast<int>(std::ceil(rows * scale));
}

// Above the caret, a paged column leaves a short page's unused slots at the bottom, so the first
// candidate stays on the same line while paging. A single page sits on the text.
inline int CandidateTopOffset(bool above, bool pagedColumn, int fullPage, int height) {
  if (!above) return 0;
  return pagedColumn ? -std::max(fullPage, height) : -height;
}

inline int PlacementHeight(bool vertical, int columns, float scale, float proofHeight, int actual, int gridRows = 1) {
  int reserve = FullPageHeight(vertical, columns, scale, gridRows) + static_cast<int>(std::lround(kProofWindowGap * scale) + std::ceil(proofHeight * scale));
  return std::max(actual, reserve);
}

inline bool PlaceAbove(int above, int below, int needed) {
  return below < needed && above > below;
}

inline int PanelY(bool above, int lineTop, int lineBottom, int gap, int height) {
  return above ? lineTop - gap - height : lineBottom + gap;
}

inline float PageLineWidth(float labelWidth) {
  return kCellSide + labelWidth + kCellSide;
}

// Glides from the window as shown, mid-animation included, to its target, so the
// window follows the caret. Pin the chosen edge (AppKit’s Y axis points up).
template <typename T>
struct PanelResize {
  struct Bounds {
    T x, y, width, height;
  };
  Bounds target, from;
  bool pinMaxY;

  bool changes() const {
    return from.x != target.x || from.y != target.y || from.width != target.width || from.height != target.height;
  }

  Bounds at(double progress) const {
    auto mix = [progress](T from, T to) -> T {
      double value = from + (to - from) * progress;
      if constexpr (std::is_integral_v<T>) return static_cast<T>(std::lround(value));
      return static_cast<T>(value);
    };
    T height = mix(from.height, target.height);
    T y = pinMaxY ? mix(from.y + from.height, target.y + target.height) - height : mix(from.y, target.y);
    return {mix(from.x, target.x), y, mix(from.width, target.width), height};
  }
};

// Height of the rows shown: each row's line, or a column's lines, apart by kCellGap, and the padding;
// with pageLine, 直式's page line after them (its top is RowsHeight(rows) - kRowBottom).
inline float RowsHeight(const std::vector<std::vector<CellBox>>& rows, bool pageLine = false) {
  if (rows.empty()) return 0;
  float last = rows.back().empty() ? 0 : rows.back().back().top;
  return kSingleRowHeight + (rows.size() - 1) * (kCellHeight + kCellGap) + last + (pageLine ? kPageLine : 0);
}

// Right edge of the cells: unfolded with a page label, the whole grid, as wide as its rows below
// need; otherwise the widest row shown, without a trailing inter-cell gap.
inline float CellsRight(const std::vector<std::vector<CellBox>>& rows, bool paged, bool expanded, float columnWidth, int gridColumns) {
  if (paged && expanded) return GridRight(columnWidth, gridColumns);
  float right = kRowLeft;
  for (const std::vector<CellBox>& row : rows) {
    if (!row.empty()) right = std::max(right, row.back().left + row.back().width);
  }
  return right;
}

// Widest page label for the current total page count (e.g. "1/26" -> "99/99", "1/6" -> "9/9"),
// so the tail does not change as the page does within one list.
inline std::string ReservedPageLabel(std::string_view pageLabel) {
  size_t slash = pageLabel.find('/');
  size_t digits = slash == std::string_view::npos ? 0 : pageLabel.size() - slash - 1;
  if (digits == 0) digits = 1;
  std::string widest(digits, '9');
  return widest + "/" + widest;
}

// What a click on the candidate rows (or keyboard symbol table) lands on.
// Values only append (Windows Protocol::kClickMessage encodes Kind in the low byte).
struct PanelHit {
  enum Kind {
    kNone = 0,
    kCandidate = 1,
    kChevron = 2,
    kSymbolTab = 3,
    kSymbolKey = 4,
    kSymbolPin = 5,
    kSymbolClose = 6,
    kSymbolActionTab = 7,
    kSymbolActionEnter = 8,
  } kind = kNone;
  int row = 0, index = 0;  // kCandidate: in PanelContent::rows; kSymbolTab/kSymbolKey: tab/slot index
};

// rows: where each shown candidate sits. x is from the window's left, y from the top of the rows.
// The chevron's target is all of the first row from chevronLeft (CellsRight), page label included.
inline PanelHit HitCandidates(const std::vector<std::vector<CellBox>>& rows, bool hasChevron, float chevronLeft, float x, float y) {
  for (int r = 0; r < static_cast<int>(rows.size()); r++) {
    float top = kRowTop + r * (kCellHeight + kCellGap);
    if (r == 0 && hasChevron && x >= chevronLeft && y >= top && y < top + kCellHeight) return {PanelHit::kChevron, 0, 0};
    for (int i = 0; i < static_cast<int>(rows[r].size()); i++) {
      const CellBox& box = rows[r][i];
      if (y >= top + box.top && y < top + box.top + kCellHeight && x >= box.left && x < box.left + box.width) return {PanelHit::kCandidate, r, i};
    }
  }
  return {};
}

// sRGB colors, 0xRRGGBB, from the prototype's dark theme. In their own
// namespace so macOS can name its NSColors after them.
namespace Colors {
constexpr uint32_t kBackground = 0x23282c, kLine = 0x343b40, kText = 0xe8ecee, kMuted = 0x8e9aa3;
constexpr uint32_t kAccent = 0x14806f, kAccentSoft = 0x3fb9a3;
// The selection while the Delete that excludes a word waits for a second press.
constexpr uint32_t kDanger = 0xb3382c;
constexpr float kDoubtMarkAlpha = 0.7f;
// While typing, the guess sits on a highlight of kText at this alpha, not the accent of a choice.
constexpr float kGuessAlpha = 0.12f;
// A candidate under the pointer, not selected, sits on kText at this alpha.
constexpr float kHoverAlpha = 0.07f;
// The light theme (macOS 淺色): the same accent and danger; the soft accent darker, to read on white.
namespace Light {
constexpr uint32_t kBackground = 0xf7f8f9, kLine = 0xdde2e6, kText = 0x1d2226, kMuted = 0x66717a, kAccentSoft = 0x14806f;
}  // namespace Light

// Setting::kThemeColor: 主題色. The presets, kTeal (the colors above) first, then the system's
// accent color and Setting::kCustomThemeColor.
enum ThemeColor { kTeal, kBlue, kPurple, kPink, kOrange, kGreen, kGraphite, kSystemTheme, kCustomTheme };
// Setting::kBadgeColor: 切換提示色, the mode badge's color. ThemeColor's choices (kCustomTheme for
// Setting::kCustomBadgeColor), then the theme's own and the text color (白).
enum BadgeColor { kFollowTheme = kCustomTheme + 1, kMonochrome };
constexpr uint32_t kNoColor = 0xffffffff;  // a system without an accent color

// The accent under white text, and the soft accent of the dark and light windows.
struct Theme {
  uint32_t accent, accentSoft, lightAccentSoft;
  bool operator==(const Theme&) const = default;
};

inline double ContrastRatio(uint32_t a, uint32_t b) {
  auto luminance = [](uint32_t color) {
    double sum = 0;
    for (auto [shift, weight] : {std::pair{16, 0.2126}, {8, 0.7152}, {0, 0.0722}}) {
      double c = ((color >> shift) & 0xff) / 255.0;
      sum += weight * (c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
    }
    return sum;
  };
  double x = luminance(a), y = luminance(b);
  return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
}

inline uint32_t Mix(uint32_t color, uint32_t to, double t) {
  uint32_t mixed = 0;
  for (int shift : {16, 8, 0}) {
    double c = (color >> shift) & 0xff, d = (to >> shift) & 0xff;
    mixed |= static_cast<uint32_t>(std::lround(c + (d - c) * t)) << shift;
  }
  return mixed;
}

// The theme of a choice; the system's or the user's own color, darkened until the light window's
// text contrast (4.5:1) is met, which white on it then exceeds, and lightened for the dark window.
inline Theme ThemeOf(int choice, uint32_t system = kNoColor, uint32_t custom = kNoColor) {
  static constexpr Theme kPresets[] = {
      {kAccent, kAccentSoft, Light::kAccentSoft},
      {0x1f6fd1, 0x5ea8f7, 0x1f6fd1},
      {0x7a4fc9, 0xad90f2, 0x7a4fc9},
      {0xb8336f, 0xf27fae, 0xb8336f},  // no red: kDanger marks the word Delete is about to exclude
      {0xb35509, 0xf39c4c, 0xb35509},
      {0x2e7d32, 0x6cc070, 0x2e7d32},
      {0x5b6670, 0xa7b1b9, 0x5b6670},
  };
  uint32_t own = choice == kSystemTheme ? system : choice == kCustomTheme ? custom : kNoColor;
  if (own == kNoColor) return kPresets[choice >= 0 && choice < kSystemTheme ? choice : kTeal];
  own &= 0xffffff;
  uint32_t accent = own;
  for (double t = 0.02; ContrastRatio(accent, Light::kBackground) < 4.5 && t <= 1; t += 0.02) accent = Mix(own, 0, t);
  double t = 0.3;
  while (t < 1 && ContrastRatio(Mix(accent, 0xffffff, t), kBackground) < 4.5) t += 0.02;
  return {accent, Mix(accent, 0xffffff, t), accent};
}
}  // namespace Colors

}  // namespace ProjectKey::Metrics
