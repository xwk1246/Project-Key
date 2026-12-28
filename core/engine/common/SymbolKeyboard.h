// Shared data model, default pages, text parser, key-to-slot mapping, and layout geometry for the
// keyboard-style symbol table (#257). Lives in common/ so the engine, every platform's renderer,
// and every settings window share one source of truth.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "common/PanelMetrics.h"

namespace ProjectKey {

enum class Key;
struct KeyEvent;

constexpr int kSymbolSlotCount = 47;
constexpr size_t kMaxSymbolPages = 16;
constexpr size_t kMaxSymbolPageNameBytes = 32;
constexpr size_t kMaxSymbolValueBytes = 32;
constexpr size_t kMaxSymbolFileBytes = 256 * 1024;
constexpr char kSymbolKeyboardFile[] = "symbol-keyboard.txt";

enum class SymbolFileStatus : int {
  kOk = 0,
  kReadError = 1,
  kInvalidUtf8 = 2,
  kTooLarge = 3,
  kConflict = 4,
  kWriteError = 5,
};

struct SymbolPage {
  std::string name;
  std::array<std::string, kSymbolSlotCount> symbols;
  bool operator==(const SymbolPage&) const = default;
};

struct SymbolTable {
  std::vector<SymbolPage> pages;
  // First invalid line in the user's file, for the user; empty when valid.
  std::string problem;
  bool operator==(const SymbolTable&) const = default;
};

// Snapshot sent from Controller to platforms inside PanelContent.
struct SymbolKeyboardView {
  std::vector<std::string> tabs;
  int activeTab = 0;
  std::array<std::string, kSymbolSlotCount> symbols;
  int selectedSlot = 1;  // 0..46, starts at '1' matching reference UX
  bool pinned = false;
  bool operator==(const SymbolKeyboardView&) const = default;
};

struct SymbolSlotInfo {
  char keyName;          // canonical lowercase key name ('`', '1'..'=', 'q'..'\\', 'a'..'\'', 'z'..'/')
  const char* legend;    // top-left cap legend ("`", "1", ..., "Q", ..., "/")
  uint8_t physicalKey;   // Linux input code (matching TypingStats.h)
  uint8_t row;           // 0..3
  uint8_t col;           // index within row's printable slots
  uint8_t widthUnits;    // quarter-key width units (4 for standard keys, 6 for backslash)
};

const std::array<SymbolSlotInfo, kSymbolSlotCount>& SymbolSlots();

// Maps a Linux input scan code to a slot 0..46, or -1 if outside the 47 printable ANSI keys.
int SymbolSlotFromPhysicalKey(uint8_t physicalKey);

// Maps an ASCII character (case-insensitive, including shifted US symbols) to a slot 0..46, or -1.
int SymbolSlotFromChar(char c);

// Maps a KeyEvent to a slot 0..46 (physicalKey first when nonzero, falling back to digitKey/characters).
int SymbolSlotFromEvent(const KeyEvent& event);

// Moves selection across the 4 staggered keyboard rows (kLeft, kRight, kUp, kDown).
int MoveSymbolSlot(int slot, Key direction);

// Built-in 3 pages: 一般, 數學, 特殊.
const SymbolTable& DefaultSymbolTable();

// Editable UTF-8 template with comments and all 3 default pages.
std::string DefaultSymbolTableTemplate();

// Parses a user symbol-keyboard.txt file. Never throws; records the first bad line in `problem`
// and falls back to DefaultSymbolTable() pages if the file yields no valid pages.
SymbolTable ParseSymbolTable(std::string_view text);

// Strict UTF-8 validation (RFC 3629, rejecting embedded NUL bytes).
bool IsValidUtf8(std::string_view text);

// Reads symbol-keyboard.txt safely (regular file, <= kMaxSymbolFileBytes, valid UTF-8).
// Missing file returns kOk with existed=false and empty content.
SymbolFileStatus ReadSymbolKeyboardFile(const std::string& utf8Path, std::string& content, bool& existed);

// Saves symbol-keyboard.txt atomically under a cross-process lock, verifying size, UTF-8 validity,
// and that the file has not changed or been created/deleted since it was read.
SymbolFileStatus SaveSymbolKeyboardFile(const std::string& utf8Path,
                                        std::string_view expectedOriginal,
                                        bool expectedExisted,
                                        std::string_view content);

// Removes symbol-keyboard.txt under the same cross-process lock used by SaveSymbolKeyboardFile.
// Returns true if removed or already absent.
bool ResetSymbolKeyboardFile(const std::string& utf8Path);

// Translation key for a SymbolFileStatus error (empty string for kOk).
const char* SymbolFileErrorMessage(SymbolFileStatus status);

// Shared layout metrics and hit-testing (logical pixels), identical across Windows, macOS and Linux.
namespace SymbolMetrics {
constexpr float kWidth = 674.0f;
constexpr float kPadX = 10.0f;
constexpr float kDragBarHeight = 14.0f;
constexpr float kDragPillWidth = 36.0f;
constexpr float kDragPillHeight = 4.0f;
constexpr float kPadTop = 2.0f;
constexpr float kPadBottom = 8.0f;
constexpr float kTopBarHeight = 30.0f;
constexpr float kTopBarGap = 6.0f;
constexpr float kTabHeight = 28.0f;
constexpr float kTabPadX = 13.0f;
constexpr float kTabMinWidth = 48.0f;
constexpr float kTabGap = 6.0f;
constexpr float kTabRadius = 6.0f;
constexpr float kActionButtonSize = 28.0f;
constexpr float kActionButtonGap = 4.0f;
constexpr float kPinButtonWidth = 44.0f;
constexpr float kKeyHeight = 34.0f;
constexpr float kKeyGap = 4.0f;
constexpr float kRowGap = 4.0f;
constexpr float kKeyRadius = 5.0f;
constexpr float kRowsHeight = 4 * kKeyHeight + 3 * kRowGap;
constexpr float kHeight = kDragBarHeight + kPadTop + kTopBarHeight + kTopBarGap + kRowsHeight + kPadBottom;
}  // namespace SymbolMetrics

struct SymbolRect {
  float x = 0, y = 0, w = 0, h = 0;
  bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct SymbolTabItem {
  int index = 0;
  SymbolRect rect;
  std::string label;
};

struct SymbolKeyItem {
  enum class Kind { kSlot, kBackspace, kTab, kCaps, kEnter, kShiftLeft, kShiftRight };
  Kind kind = Kind::kSlot;
  int slot = -1;  // 0..46 for kSlot
  SymbolRect rect;
  std::string legend;
};

struct SymbolKeyboardLayout {
  float width = SymbolMetrics::kWidth;
  float height = SymbolMetrics::kHeight;
  SymbolRect dragRect;
  std::vector<SymbolTabItem> tabs;
  SymbolRect pinRect;
  SymbolRect closeRect;
  std::vector<SymbolKeyItem> keys;
};

// Computes all tab, button and keycap rectangles in logical pixels.
// `measureTab` returns the natural width of a tab's text in the platform's tab font.
SymbolKeyboardLayout BuildSymbolKeyboardLayout(const SymbolKeyboardView& view,
                                               const std::function<float(const std::string&)>& measureTab);

Metrics::PanelHit HitSymbolKeyboard(const SymbolKeyboardLayout& layout, float x, float y);

// True when (x, y) is on the top drag handle bar or blank space of the top bar (not on a tab or button).
bool IsSymbolDragArea(const SymbolKeyboardLayout& layout, float x, float y);

}  // namespace ProjectKey
