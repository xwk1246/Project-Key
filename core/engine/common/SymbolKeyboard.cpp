#include "common/SymbolKeyboard.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <utility>

#include "common/Client.h"
#include "common/LearningFile.h"
#include "common/PrivateFile.h"
#include "common/Utf8.h"

namespace ProjectKey {

namespace {

constexpr std::array<SymbolSlotInfo, kSymbolSlotCount> kSlots = {{
    // Row 0 (13 printable keys)
    {'`', "`", 41, 0, 0, 4},
    {'1', "1", 2, 0, 1, 4},
    {'2', "2", 3, 0, 2, 4},
    {'3', "3", 4, 0, 3, 4},
    {'4', "4", 5, 0, 4, 4},
    {'5', "5", 6, 0, 5, 4},
    {'6', "6", 7, 0, 6, 4},
    {'7', "7", 8, 0, 7, 4},
    {'8', "8", 9, 0, 8, 4},
    {'9', "9", 10, 0, 9, 4},
    {'0', "0", 11, 0, 10, 4},
    {'-', "-", 12, 0, 11, 4},
    {'=', "=", 13, 0, 12, 4},
    // Row 1 (13 printable keys)
    {'q', "Q", 16, 1, 0, 4},
    {'w', "W", 17, 1, 1, 4},
    {'e', "E", 18, 1, 2, 4},
    {'r', "R", 19, 1, 3, 4},
    {'t', "T", 20, 1, 4, 4},
    {'y', "Y", 21, 1, 5, 4},
    {'u', "U", 22, 1, 6, 4},
    {'i', "I", 23, 1, 7, 4},
    {'o', "O", 24, 1, 8, 4},
    {'p', "P", 25, 1, 9, 4},
    {'[', "[", 26, 1, 10, 4},
    {']', "]", 27, 1, 11, 4},
    {'\\', "\\", 43, 1, 12, 6},
    // Row 2 (11 printable keys)
    {'a', "A", 30, 2, 0, 4},
    {'s', "S", 31, 2, 1, 4},
    {'d', "D", 32, 2, 2, 4},
    {'f', "F", 33, 2, 3, 4},
    {'g', "G", 34, 2, 4, 4},
    {'h', "H", 35, 2, 5, 4},
    {'j', "J", 36, 2, 6, 4},
    {'k', "K", 37, 2, 7, 4},
    {'l', "L", 38, 2, 8, 4},
    {';', ";", 39, 2, 9, 4},
    {'\'', "'", 40, 2, 10, 4},
    // Row 3 (10 printable keys)
    {'z', "Z", 44, 3, 0, 4},
    {'x', "X", 45, 3, 1, 4},
    {'c', "C", 46, 3, 2, 4},
    {'v', "V", 47, 3, 3, 4},
    {'b', "B", 48, 3, 4, 4},
    {'n', "N", 49, 3, 5, 4},
    {'m', "M", 50, 3, 6, 4},
    {',', ",", 51, 3, 7, 4},
    {'.', ".", 52, 3, 8, 4},
    {'/', "/", 53, 3, 9, 4},
}};

struct RowSpec {
  int startSlot;
  int slotCount;
  // Center X in quarter-key units for each printable slot (total row width = 60 units).
  float firstCenter;
};

// Row 0: 13 slots of width 4 starting at x=0 -> centers 2, 6, 10, ...
// Row 1: Tab (6) + 12 slots (4) + '\' (6) -> centers 8, 12, ..., 52, 57
// Row 2: Caps (7) + 11 slots (4) + Enter (9) -> centers 9, 13, ..., 49
// Row 3: Shift (9) + 10 slots (4) + Shift (11) -> centers 11, 15, ..., 47
constexpr RowSpec kRows[4] = {
    {0, 13, 2.0f},
    {13, 13, 8.0f},
    {26, 11, 9.0f},
    {37, 10, 11.0f},
};

float SlotCenterX(int slot) {
  const auto& info = kSlots[slot];
  if (info.row == 1 && info.col == 12) return 57.0f;  // '\' is 6 units wide at [54..60]
  return kRows[info.row].firstCenter + static_cast<float>(info.col) * 4.0f;
}

std::string_view TrimRight(std::string_view s) {
  while (!s.empty() && (s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
  return s;
}

std::string_view TrimBoth(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
  return TrimRight(s);
}

// Length in bytes of a valid RFC 3629 UTF-8 sequence starting at s[pos], or 0 if invalid or NUL.
size_t ValidUtf8SequenceLength(std::string_view s, size_t pos) {
  if (pos >= s.size()) return 0;
  const unsigned char b0 = static_cast<unsigned char>(s[pos]);
  if (b0 == 0) return 0;
  if (b0 < 0x80) return 1;
  auto isCont = [&](size_t idx) {
    return idx < s.size() && (static_cast<unsigned char>(s[idx]) & 0xC0) == 0x80;
  };
  if (b0 >= 0xC2 && b0 <= 0xDF) {
    return isCont(pos + 1) ? 2 : 0;
  }
  if (b0 >= 0xE0 && b0 <= 0xEF) {
    if (!isCont(pos + 1) || !isCont(pos + 2)) return 0;
    const unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
    if (b0 == 0xE0 && b1 < 0xA0) return 0;  // overlong
    if (b0 == 0xED && b1 >= 0xA0) return 0;  // UTF-16 surrogate
    return 3;
  }
  if (b0 >= 0xF0 && b0 <= 0xF4) {
    if (!isCont(pos + 1) || !isCont(pos + 2) || !isCont(pos + 3)) return 0;
    const unsigned char b1 = static_cast<unsigned char>(s[pos + 1]);
    if (b0 == 0xF0 && b1 < 0x90) return 0;  // overlong
    if (b0 == 0xF4 && b1 >= 0x90) return 0;  // > U+10FFFF
    return 4;
  }
  return 0;
}

// Truncates `s` to at most `maxBytes` strictly at a complete UTF-8 codepoint boundary.
std::string_view TruncateUtf8Boundary(std::string_view s, size_t maxBytes) {
  size_t pos = 0;
  while (pos < s.size()) {
    size_t seqLen = ValidUtf8SequenceLength(s, pos);
    if (seqLen == 0) break;
    if (pos + seqLen > maxBytes) break;
    pos += seqLen;
  }
  return s.substr(0, pos);
}

SymbolTable MakeDefaultSymbolTable() {
  SymbolTable table;
  table.pages = {
      SymbolPage{
          "一般",
          {{
              // Row 0: ` 1 2 3 4 5 6 7 8 9 0 - =
              "`", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", "-", "=",
              // Row 1: Q W E R T Y U I O P [ ] (backslash)
              "《", "》", "〈", "〉", "“", "”", "【", "】", "（", "）", "〔", "〕", "\\",
              // Row 2: A S D F G H J K L ; '
              "※", "*", "○", "●", "「", "」", "『", "』", "：", "；", "、",
              // Row 3: Z X C V B N M , . /
              "！", "？", "…", "⋯", "—", "｛", "｝", "，", "。", "/",
          }},
      },
      SymbolPage{
          "數學",
          {{
              // Row 0
              "≦", "≧", "<", ">", "∈", "∉", "∃", "°", "℃", "℉", "±", "-", "=",
              // Row 1
              "√", "∞", "∩", "∪", "∂", "∀", "∇", "Δ", "×", "÷", "+", "≠", "≒",
              // Row 2
              "μ", "α", "β", "γ", "δ", "Ω", "∵", "∴", "Σ", "π", "Φ",
              // Row 3
              "∫", "∬", "∭", "§", "ρ", "∧", "∨", "λ", "′", "″",
          }},
      },
      SymbolPage{
          "特殊",
          {{
              // Row 0
              "﹏", "┌", "┬", "┐", "¿", "¡", "☑", "☒", "✓", "✗", "©", "®", "™",
              // Row 1
              "├", "┼", "┤", "↔", "↕", "↖", "↗", "↙", "↘", "←", "→", "↑", "↓",
              // Row 2
              "└", "┴", "┘", "♬", "◎", "♀", "♂", "★", "■", "●", "▲",
              // Row 3
              "₩", "¥", "£", "€", "☺", "☹", "♥", "♦", "♠", "♣",
          }},
      },
  };
  return table;
}

}  // namespace

const std::array<SymbolSlotInfo, kSymbolSlotCount>& SymbolSlots() {
  return kSlots;
}

int SymbolSlotFromPhysicalKey(uint8_t physicalKey) {
  if (!physicalKey) return -1;
  for (int i = 0; i < kSymbolSlotCount; ++i) {
    if (kSlots[i].physicalKey == physicalKey) return i;
  }
  return -1;
}

int SymbolSlotFromChar(char c) {
  unsigned char uc = static_cast<unsigned char>(c);
  if (uc >= 'A' && uc <= 'Z') c = static_cast<char>(uc - 'A' + 'a');
  switch (c) {
    case '~': c = '`'; break;
    case '!': c = '1'; break;
    case '@': c = '2'; break;
    case '#': c = '3'; break;
    case '$': c = '4'; break;
    case '%': c = '5'; break;
    case '^': c = '6'; break;
    case '&': c = '7'; break;
    case '*': c = '8'; break;
    case '(': c = '9'; break;
    case ')': c = '0'; break;
    case '_': c = '-'; break;
    case '+': c = '='; break;
    case '{': c = '['; break;
    case '}': c = ']'; break;
    case '|': c = '\\'; break;
    case ':': c = ';'; break;
    case '"': c = '\''; break;
    case '<': c = ','; break;
    case '>': c = '.'; break;
    case '?': c = '/'; break;
    default: break;
  }
  for (int i = 0; i < kSymbolSlotCount; ++i) {
    if (kSlots[i].keyName == c) return i;
  }
  return -1;
}

int SymbolSlotFromEvent(const KeyEvent& event) {
  if (event.numpad) return -1;
  if (int byScan = SymbolSlotFromPhysicalKey(event.physicalKey); byScan >= 0) return byScan;
  if (event.digitKey >= '1' && event.digitKey <= '9') {
    if (int byDigit = SymbolSlotFromChar(event.digitKey); byDigit >= 0) return byDigit;
  }
  if (event.characters.size() == 1) return SymbolSlotFromChar(event.characters[0]);
  return -1;
}

int MoveSymbolSlot(int slot, Key direction) {
  slot = std::clamp(slot, 0, kSymbolSlotCount - 1);
  const auto& info = kSlots[slot];
  const auto& row = kRows[info.row];
  switch (direction) {
    case Key::kLeft:
      return info.col > 0 ? slot - 1 : row.startSlot + row.slotCount - 1;
    case Key::kRight:
      return info.col + 1 < row.slotCount ? slot + 1 : row.startSlot;
    case Key::kUp:
    case Key::kDown: {
      int targetRow = (info.row + (direction == Key::kUp ? 3 : 1)) % 4;
      float targetX = SlotCenterX(slot);
      int bestSlot = kRows[targetRow].startSlot;
      float bestDist = 1e9f;
      for (int i = 0; i < kRows[targetRow].slotCount; ++i) {
        int candidate = kRows[targetRow].startSlot + i;
        float dist = std::fabs(SlotCenterX(candidate) - targetX);
        if (dist < bestDist) {
          bestDist = dist;
          bestSlot = candidate;
        }
      }
      return bestSlot;
    }
    default:
      return slot;
  }
}

const SymbolTable& DefaultSymbolTable() {
  static const SymbolTable kDefault = MakeDefaultSymbolTable();
  return kDefault;
}

std::string DefaultSymbolTableTemplate() {
  std::ostringstream out;
  out << "# Project Key 鍵盤式符號表\n"
      << "# 以 [分頁名稱] 開始新頁面，順序即為 Tab 切換順序（最多 16 頁）。\n"
      << "# 每行格式為「按鍵 符號」（以空白分隔，鍵名不分大小寫）。\n"
      << "# 支援主鍵區 47 鍵：主數字列 ` 1–0 - =、字母列 Q–P [ ] \\、A–L ; '、Z–M , . /。\n"
      << "# 以 # 開頭的行會略過；存檔後下次按 ` 開啟即生效。\n"
      << "# 刪除本檔或在設定中按「還原預設」可恢復內建符號表。\n";
  for (const SymbolPage& page : DefaultSymbolTable().pages) {
    out << "\n[" << page.name << "]\n";
    for (int i = 0; i < kSymbolSlotCount; ++i) {
      if (!page.symbols[i].empty()) {
        out << kSlots[i].keyName << ' ' << page.symbols[i] << '\n';
      }
    }
  }
  return out.str();
}

SymbolTable ParseSymbolTable(std::string_view text) {
  if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
  SymbolTable table;
  auto recordProblem = [&](int lineNo, std::string msg) {
    if (table.problem.empty()) {
      table.problem = "鍵盤符號表第 " + std::to_string(lineNo) + " 行" + std::move(msg);
    }
  };

  size_t pos = 0;
  int lineNo = 0;
  bool skippingOverflowPage = false;
  while (pos <= text.size()) {
    size_t nl = text.find('\n', pos);
    std::string_view raw = nl == std::string_view::npos ? text.substr(pos) : text.substr(pos, nl - pos);
    pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
    ++lineNo;

    std::string_view line = TrimBoth(raw);
    if (line.empty() || line.front() == '#') continue;

    if (line.front() == '[' && line.size() >= 2 && line.back() == ']' &&
        line.find_first_of(" \t") != 1) {
      // Distinguish a section header "[數學]" from a key mapping "[ ]" or "[ 〔".
      // A key mapping for '[' always has whitespace right after '[' (i.e. line[1] == ' ' or '\t').
      std::string_view name = TrimBoth(line.substr(1, line.size() - 2));
      if (name.empty()) {
        recordProblem(lineNo, "分頁名稱不可為空");
        skippingOverflowPage = true;
        continue;
      }
      if (name.size() > kMaxSymbolPageNameBytes) {
        recordProblem(lineNo, "分頁名稱過長");
        name = TruncateUtf8Boundary(name, kMaxSymbolPageNameBytes);
        if (name.empty()) {
          skippingOverflowPage = true;
          continue;
        }
      }
      if (table.pages.size() >= kMaxSymbolPages) {
        recordProblem(lineNo, "超過 " + std::to_string(kMaxSymbolPages) + " 頁上限，後續頁面已略過");
        skippingOverflowPage = true;
        continue;
      }
      skippingOverflowPage = false;
      table.pages.push_back(SymbolPage{std::string(name), {}});
      continue;
    }

    if (skippingOverflowPage) continue;
    if (table.pages.empty()) {
      recordProblem(lineNo, "請先使用 [分頁名稱] 建立分頁");
      continue;
    }

    size_t sep = line.find_first_of(" \t");
    if (sep == std::string_view::npos) {
      recordProblem(lineNo, "格式應為「按鍵 符號」");
      continue;
    }
    std::string_view keyPart = line.substr(0, sep);
    std::string_view valPart = line.substr(sep);
    while (!valPart.empty() && (valPart.front() == ' ' || valPart.front() == '\t')) valPart.remove_prefix(1);
    valPart = TrimRight(valPart);
    if (keyPart.size() != 1) {
      recordProblem(lineNo, "無法辨識按鍵「" + std::string(keyPart) + "」");
      continue;
    }
    int slot = SymbolSlotFromChar(keyPart[0]);
    if (slot < 0) {
      recordProblem(lineNo, "無法辨識按鍵「" + std::string(keyPart) + "」");
      continue;
    }
    if (valPart.empty()) {
      recordProblem(lineNo, "缺少符號內容");
      continue;
    }
    if (valPart.size() > kMaxSymbolValueBytes) {
      recordProblem(lineNo, "符號內容過長");
      continue;
    }
    table.pages.back().symbols[slot] = std::string(valPart);
  }

  if (table.pages.empty()) {
    table.pages = DefaultSymbolTable().pages;
  }
  return table;
}

bool IsValidUtf8(std::string_view text) {
  for (size_t pos = 0; pos < text.size();) {
    size_t seqLen = ValidUtf8SequenceLength(text, pos);
    if (seqLen == 0) return false;
    pos += seqLen;
  }
  return true;
}

SymbolFileStatus ReadSymbolKeyboardFile(const std::string& utf8Path, std::string& content, bool& existed) {
  content.clear();
  existed = false;
  if (utf8Path.empty()) return SymbolFileStatus::kReadError;
  try {
    const auto p = Path(utf8Path);
    std::error_code ec;
    const auto symStatus = std::filesystem::symlink_status(p, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return SymbolFileStatus::kReadError;
    const bool symExists = !ec && std::filesystem::exists(symStatus);
    ec.clear();
    const auto status = std::filesystem::status(p, ec);
    if (ec) {
      if (ec == std::errc::no_such_file_or_directory && !symExists) return SymbolFileStatus::kOk;
      return SymbolFileStatus::kReadError;
    }
    if (!std::filesystem::exists(status)) {
      return symExists ? SymbolFileStatus::kReadError : SymbolFileStatus::kOk;
    }
    if (!std::filesystem::is_regular_file(status)) return SymbolFileStatus::kReadError;
    existed = true;
    const auto fileSize = std::filesystem::file_size(p, ec);
    if (ec) return SymbolFileStatus::kReadError;
    if (fileSize > kMaxSymbolFileBytes) return SymbolFileStatus::kTooLarge;
    std::ifstream in(p, std::ios::binary);
    if (!in) return SymbolFileStatus::kReadError;
    std::string buf(kMaxSymbolFileBytes + 1, '\0');
    in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
    const size_t readBytes = static_cast<size_t>(in.gcount());
    if (in.bad()) return SymbolFileStatus::kReadError;
    if (readBytes > kMaxSymbolFileBytes) return SymbolFileStatus::kTooLarge;
    buf.resize(readBytes);
    if (!IsValidUtf8(buf)) return SymbolFileStatus::kInvalidUtf8;
    content = std::move(buf);
    return SymbolFileStatus::kOk;
  } catch (...) {
    content.clear();
    return SymbolFileStatus::kReadError;
  }
}

SymbolFileStatus SaveSymbolKeyboardFile(const std::string& utf8Path,
                                        std::string_view expectedOriginal,
                                        bool expectedExisted,
                                        std::string_view content) {
  if (utf8Path.empty()) return SymbolFileStatus::kWriteError;
  if (content.size() > kMaxSymbolFileBytes) return SymbolFileStatus::kTooLarge;
  if (!IsValidUtf8(content)) return SymbolFileStatus::kInvalidUtf8;
  LearningFile::Lock lock(utf8Path);
  if (!lock) return SymbolFileStatus::kWriteError;
  std::string current;
  bool currentExisted = false;
  if (ReadSymbolKeyboardFile(utf8Path, current, currentExisted) != SymbolFileStatus::kOk) {
    return SymbolFileStatus::kConflict;
  }
  if (currentExisted != expectedExisted || current != expectedOriginal) {
    return SymbolFileStatus::kConflict;
  }
  const bool ok = SavePrivateFile(utf8Path, [&](std::ostream& out) {
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
  });
  return ok ? SymbolFileStatus::kOk : SymbolFileStatus::kWriteError;
}

bool ResetSymbolKeyboardFile(const std::string& utf8Path) {
  if (utf8Path.empty()) return false;
  LearningFile::Lock lock(utf8Path);
  if (!lock) return false;
  std::error_code ec;
  std::filesystem::remove(Path(utf8Path), ec);
  return !ec;
}

const char* SymbolFileErrorMessage(SymbolFileStatus status) {
  switch (status) {
    case SymbolFileStatus::kOk: return "";
    case SymbolFileStatus::kReadError:
    case SymbolFileStatus::kInvalidUtf8: return "無法讀取檔案，已保留原始檔案以避免資料遺失。";
    case SymbolFileStatus::kTooLarge: return "鍵盤符號表檔案超過 256 KB 上限。";
    case SymbolFileStatus::kConflict: return "鍵盤符號表已在其他視窗變更。請先複製內容，再重新開啟。";
    case SymbolFileStatus::kWriteError: return "無法儲存";
  }
  return "無法儲存";
}

SymbolKeyboardLayout BuildSymbolKeyboardLayout(const SymbolKeyboardView& view,
                                               const std::function<float(const std::string&)>& measureTab) {
  using namespace SymbolMetrics;
  SymbolKeyboardLayout layout;

  // Top drag handle bar across the top edge, followed by tabs, pin, and close on the header row.
  layout.dragRect = {0.0f, 0.0f, kWidth, kDragBarHeight + kPadTop};
  const float topBarY = kDragBarHeight + kPadTop;
  const float topY = topBarY + (kTopBarHeight - kTabHeight) / 2.0f;
  const float closeX = kWidth - kPadX - kActionButtonSize;
  layout.closeRect = {closeX, topY, kActionButtonSize, kTabHeight};
  const float pinX = closeX - kActionButtonGap - kPinButtonWidth;
  layout.pinRect = {pinX, topY, kPinButtonWidth, kTabHeight};

  const float tabsLeft = kPadX;
  const float tabsRightLimit = pinX - 8.0f;
  const float maxTabsWidth = std::max(0.0f, tabsRightLimit - tabsLeft);
  const int tabCount = static_cast<int>(view.tabs.size());
  std::vector<float> tabWidths;
  tabWidths.reserve(tabCount);
  float allTabsWidth = 0.0f;
  for (int i = 0; i < tabCount; ++i) {
    float textW = measureTab ? measureTab(view.tabs[i]) : static_cast<float>(view.tabs[i].size()) * 7.0f;
    float w = std::max(kTabMinWidth, textW + 2.0f * kTabPadX);
    tabWidths.push_back(w);
    if (i > 0) allTabsWidth += kTabGap;
    allTabsWidth += w;
  }

  float tabX = tabsLeft;
  if (allTabsWidth <= maxTabsWidth) {
    for (int i = 0; i < tabCount; ++i) {
      layout.tabs.push_back(SymbolTabItem{i, {tabX, topY, tabWidths[i], kTabHeight}, view.tabs[i]});
      tabX += tabWidths[i] + kTabGap;
    }
  } else if (tabCount > 0) {
    // Keep activeTab visible and expose ‹ / › overflow pills so every page is reachable by mouse.
    const int active = std::clamp(view.activeTab, 0, tabCount - 1);
    const float arrowStep = kActionButtonSize + kTabGap;
    auto windowFits = [&](int start, int end, float innerWidth) {
      float total = innerWidth;
      if (start > 0) total += arrowStep;
      if (end < tabCount) total += arrowStep;
      return total <= maxTabsWidth;
    };
    int start = active;
    int end = active + 1;
    float innerWidth = tabWidths[active];
    // Expand right first, then left, alternating to fill the available strip around activeTab.
    for (;;) {
      bool grew = false;
      if (end < tabCount && windowFits(start, end + 1, innerWidth + kTabGap + tabWidths[end])) {
        innerWidth += kTabGap + tabWidths[end];
        ++end;
        grew = true;
      }
      if (start > 0 && windowFits(start - 1, end, innerWidth + kTabGap + tabWidths[start - 1])) {
        --start;
        innerWidth += kTabGap + tabWidths[start];
        grew = true;
      }
      if (!grew) break;
    }
    if (start > 0) {
      layout.tabs.push_back(SymbolTabItem{start - 1, {tabX, topY, kActionButtonSize, kTabHeight}, "‹"});
      tabX += arrowStep;
    }
    const float rightReserve = end < tabCount ? arrowStep : 0.0f;
    for (int i = start; i < end; ++i) {
      float avail = std::max(kActionButtonSize, tabsRightLimit - rightReserve - tabX);
      float w = std::min(tabWidths[i], avail);
      layout.tabs.push_back(SymbolTabItem{i, {tabX, topY, w, kTabHeight}, view.tabs[i]});
      tabX += w + kTabGap;
    }
    if (end < tabCount) {
      layout.tabs.push_back(SymbolTabItem{end, {tabX, topY, kActionButtonSize, kTabHeight}, "›"});
    }
  }

  // 4 staggered ANSI keyboard rows, each summing to 60 quarter-key units.
  // Printable keycaps are derived directly from kSlots (single source of truth).
  struct FnCap {
    SymbolKeyItem::Kind kind;
    int units;
    const char* label;
  };
  struct RowCaps {
    std::optional<FnCap> leading;
    std::optional<FnCap> trailing;
  };
  const std::array<RowCaps, 4> rowCaps = {{
      {std::nullopt, FnCap{SymbolKeyItem::Kind::kBackspace, 8, "←"}},                    // Row 0: 13*4 + 8 = 60
      {FnCap{SymbolKeyItem::Kind::kTab, 6, "Tab"}, std::nullopt},                        // Row 1: 6 + 12*4 + 6 = 60
      {FnCap{SymbolKeyItem::Kind::kCaps, 7, "Caps"}, FnCap{SymbolKeyItem::Kind::kEnter, 9, "Enter"}},      // Row 2: 7 + 11*4 + 9 = 60
      {FnCap{SymbolKeyItem::Kind::kShiftLeft, 9, "Shift"}, FnCap{SymbolKeyItem::Kind::kShiftRight, 11, "Shift"}},  // Row 3: 9 + 10*4 + 11 = 60
  }};

  struct CapDef {
    SymbolKeyItem::Kind kind;
    int slot;
    int units;
    const char* label;
  };
  const auto& slots = SymbolSlots();
  const float availW = kWidth - 2.0f * kPadX;
  float y = kDragBarHeight + kPadTop + kTopBarHeight + kTopBarGap;
  layout.keys.reserve(53);
  for (int r = 0; r < 4; ++r) {
    std::vector<CapDef> row;
    if (rowCaps[r].leading) {
      row.push_back({rowCaps[r].leading->kind, -1, rowCaps[r].leading->units, rowCaps[r].leading->label});
    }
    for (int i = 0; i < kSymbolSlotCount; ++i) {
      if (slots[i].row == r) {
        row.push_back({SymbolKeyItem::Kind::kSlot, i, slots[i].widthUnits, slots[i].legend});
      }
    }
    if (rowCaps[r].trailing) {
      row.push_back({rowCaps[r].trailing->kind, -1, rowCaps[r].trailing->units, rowCaps[r].trailing->label});
    }
    const float gaps = static_cast<float>(row.size() - 1) * kKeyGap;
    const float unitW = (availW - gaps) / 60.0f;
    float x = kPadX;
    for (size_t i = 0; i < row.size(); ++i) {
      const auto& def = row[i];
      float w = (i + 1 == row.size()) ? (kPadX + availW - x) : (unitW * static_cast<float>(def.units));
      layout.keys.push_back(SymbolKeyItem{def.kind, def.slot, {x, y, w, kKeyHeight}, def.label});
      x += w + kKeyGap;
    }
    y += kKeyHeight + kRowGap;
  }
  return layout;
}

Metrics::PanelHit HitSymbolKeyboard(const SymbolKeyboardLayout& layout, float x, float y) {
  using Hit = Metrics::PanelHit;
  if (layout.closeRect.contains(x, y)) return {Hit::kSymbolClose, 0, 0};
  if (layout.pinRect.contains(x, y)) return {Hit::kSymbolPin, 0, 0};
  for (const auto& tab : layout.tabs) {
    if (tab.rect.contains(x, y)) return {Hit::kSymbolTab, 0, tab.index};
  }
  for (const auto& key : layout.keys) {
    if (!key.rect.contains(x, y)) continue;
    switch (key.kind) {
      case SymbolKeyItem::Kind::kSlot: return {Hit::kSymbolKey, 0, key.slot};
      case SymbolKeyItem::Kind::kTab: return {Hit::kSymbolActionTab, 0, 0};
      case SymbolKeyItem::Kind::kEnter: return {Hit::kSymbolActionEnter, 0, 0};
      case SymbolKeyItem::Kind::kBackspace: return {Hit::kSymbolClose, 0, 0};
      case SymbolKeyItem::Kind::kCaps:
      case SymbolKeyItem::Kind::kShiftLeft:
      case SymbolKeyItem::Kind::kShiftRight:
        return {};
    }
  }
  return {};
}

bool IsSymbolDragArea(const SymbolKeyboardLayout& layout, float x, float y) {
  if (layout.dragRect.contains(x, y)) return true;
  const float topBarBottom = layout.dragRect.y + layout.dragRect.h + SymbolMetrics::kTopBarHeight;
  if (x >= 0.0f && x < layout.width && y >= 0.0f && y < topBarBottom) {
    return HitSymbolKeyboard(layout, x, y).kind == Metrics::PanelHit::kNone;
  }
  return false;
}

}  // namespace ProjectKey
