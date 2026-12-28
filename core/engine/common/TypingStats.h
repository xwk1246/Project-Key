#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <utility>
#include <vector>

#include "common/LearningFile.h"

namespace ProjectKey {

// Physical positions use Linux input codes (the main block matches PC set 1).
// Never accept text, a document identifier or a sequence of keys here.
class TypingStats {
 public:
  static constexpr const char* kFile = "typing-stats.txt";

  static int localDay() {
    auto now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    return (local.tm_year + 1900) * 10000 + (local.tm_mon + 1) * 100 + local.tm_mday;
  }

  // Bounded daily history. Read only the PK1 counters, ignoring legacy text reports.
  struct Day {
    int date = 0;
    uint64_t presses = 0, characters = 0, backspaces = 0;
  };

  explicit TypingStats(std::string path) : path_(std::move(path)) {
    std::string text;
    do {
      stamp_ = FileStamp(path_);
      if (!LearningFile::Read(path_, text, true, LearningFile::Format::Statistics)) {
        stamp_.reset();
        return;
      }
    } while (FileStamp(path_) != stamp_);  // saved elsewhere meanwhile, or an older file this reading encrypted
    std::istringstream in(std::move(text));
    std::string version;
    if (!(in >> version) || version != "PK1") return;
    std::array<uint64_t, 128> keys{};
    std::array<Day, 7> days{};
    uint64_t characters;
    if (!(in >> characters)) return;
    for (auto& n : keys) if (!(in >> n)) return;
    for (auto& d : days) if (!(in >> d.date >> d.presses >> d.characters >> d.backspaces)) return;
    keys_ = keys;
    days_ = days;
    characters_ = characters;
    saved_ = true;
  }

  // Before counting new input, notice a snapshot cleared or saved elsewhere.
  void resume() {
    if (!dirty_) reread();
  }

  // No snapshot on disk: never saved, or deleted since. False when that cannot be told.
  bool missing() const {
    std::error_code error;
    return !std::filesystem::exists(Path(path_), error) && !error;
  }

  // Scan positions, independent of the active input source. Never store the
  // characters reported by an application, even to infer a layout.
  static std::string legend(int code, int shape, int legends) {
    if (legends == 0) legends = shape == 2 ? 4 : 1;
    if (code == 86) return legends == 5 ? "" : legends == 1 ? "\\" : "<";
    if (code == 89 || code == 124) return legends == 5 ? "" : code == 89 ? "ろ" : "¥";
    if (code == 41 && shape == 2) return "半全";
    // Rows of printable keys in physical order, including the key next to Enter.
    static constexpr const char* names[][4] = {
      {"^ 1 2 3 4 5 6 7 8 9 0 ß ´", "Q W E R T Z U I O P Ü +", "A S D F G H J K L Ö Ä #", "Y X C V B N M , . -"},
      {"² & é \" ' ( - è _ ç à ) =", "A Z E R T Y U I O P ^ $", "Q S D F G H J K L M ù *", "W X C V B N , ; : !"},
      {"半全 1 2 3 4 5 6 7 8 9 0 - ^", "Q W E R T Y U I O P @ [", "A S D F G H J K L ; : ]", "Z X C V B N M , . /"}
    };
    int row = -1, index = 0;
    if (code == 41 || (code >= 2 && code <= 13)) { row = 0; index = code == 41 ? 0 : code - 1; }
    if (code >= 16 && code <= 27) { row = 1; index = code - 16; }
    if ((code >= 30 && code <= 40) || code == 43) { row = 2; index = code == 43 ? 11 : code - 30; }
    if (code >= 44 && code <= 53) { row = 3; index = code - 44; }
    if (row >= 0) {
      if (legends == 5) return "";
      if (legends >= 2 && legends <= 4) {
        std::istringstream fields(names[legends - 2][row]);
        std::string name;
        for (int i = 0; i <= index; ++i) fields >> name;
        return name;
      }
      if (shape == 1 && code == 43) return "#";
    }
    return labels()[code];
  }

  std::string press(unsigned code, uint64_t threshold, int date, int shape = 0, int legends = 0) {
    if (code >= keys_.size() || !labels()[code]) return {};
    Day& d = day(date);
    ++d.presses;
    if (code == 14) ++d.backspaces;
    dirty_ = true;
    ++keys_[code];
    if (!threshold || keys_[code] != threshold) return {};
    auto name = legend(code, shape, legends);
    if (name.empty()) name = "位置 " + std::to_string(code);
    return name + " 鍵已累計敲擊 " + std::to_string(threshold) + " 次";
  }

  void commit(size_t count, int date) {
    if (!count) return;
    day(date).characters += count;
    characters_ += count;
    dirty_ = true;
  }

  void flush(bool force = false) {
    if (!dirty_ || path_.empty()) return;
    auto now = std::chrono::steady_clock::now();
    if (!force && now - last_ < std::chrono::seconds(5)) return;
    last_ = now;
    LearningFile::Lock lock(path_);
    if (!lock) return;
    // Never write over another server's counts, or recreate a history the settings window deleted.
    if (reread()) return;
    if (SaveLearningFile(path_, [&](std::ostream& out) {
          out << "PK1 " << characters_;
          for (auto n : keys_) out << ' ' << n;
          for (auto d : days_) out << ' ' << d.date << ' ' << d.presses << ' ' << d.characters << ' ' << d.backspaces;
          out << '\n';
        })) {
      dirty_ = false;
      saved_ = true;
      stamp_ = FileStamp(path_);
    }
  }

  // All clients draw the same physical layout. Widths are in quarter-key units.
  // Strings here are built exclusively from fixed labels and aggregate numbers.
  struct Keycap {
    std::string label, detail;
    int width, heat;
    bool selected;
    int join = 0;  // 1 extends down, -1 extends up (ISO/JIS Return)
  };
  struct Activity {
    std::string date, count, detail;
    int height;
  };
  struct Dashboard {
    std::array<std::string, 3> totals;
    std::vector<std::vector<Keycap>> rows;
    std::vector<std::array<std::string, 3>> hands;
    std::vector<Activity> days;
    int left = 0;
    std::string other;
  };

  Dashboard dashboard(int shape = 0, int legends = 0) const {
    Dashboard result;
    uint64_t total = 0, peak = 0;
    for (auto n : keys_) total += n;
    auto number = [](uint64_t n) {
      auto s = std::to_string(n);
      for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(i, ",");
      return s;
    };
    auto ratio = [](uint64_t n, uint64_t sum) { return sum ? int(std::round(1000.0 * n / sum)) : 0; };
    auto percent = [&](uint64_t n, uint64_t sum) {
      int v = ratio(n, sum);
      return std::to_string(v / 10) + "." + std::to_string(v % 10) + "%";
    };
    result.totals = {number(total), number(characters_), percent(keys_[14], total)};
    std::array<uint64_t, 8> fingers{};
    std::array<bool, 128> shown{};
    // Negative codes reserve space for modifiers that are never recorded.
    struct Position { int code, width = 4; };
    std::vector<std::vector<Position>> layout = {
      {{41},{2},{3},{4},{5},{6},{7},{8},{9},{10},{11},{12},{13},{14,8}},
      {{15,6},{16},{17},{18},{19},{20},{21},{22},{23},{24},{25},{26},{27},{43,6}},
      {{-1,7},{30},{31},{32},{33},{34},{35},{36},{37},{38},{39},{40},{28,9}},
      {{-2,9},{44},{45},{46},{47},{48},{49},{50},{51},{52},{53},{-2,11}},
      {{-3,8},{-4,8},{57,28},{-4,8},{-3,8}}
    };
    const char* assignments[] = {"00123344567777", "00123344567777", "-012334456777", "-0123344567-", "-----"};
    if (shape == 1 || shape == 2) {
      // The two parts of a tall Enter share code 28 and are counted only once.
      layout[1].back() = {28,6};
      layout[2].back() = {43};
      layout[2].push_back({28,5});
      assignments[2] = "-0123344567777";
    }
    if (shape == 1) {
      layout[3].front() = {-2,5};
      layout[3].insert(layout[3].begin()+1, {86,4});
      assignments[3] = "-00123344567-";
    } else if (shape == 2) {
      layout[0].back() = {124};
      layout[0].push_back({14});
      assignments[0] = "001233445677777";
      layout[3].back() = {89};
      layout[3].push_back({-2,7});
      assignments[3] = "-01233445677-";
      layout[4] = {{-3,8},{-4,8},{94,6},{57,16},{92,6},{-4,8},{-3,8}};
      assignments[4] = "-------";
    }
    constexpr const char* modifiers[] = {"Caps", "Shift", "Ctrl", "Alt"};
    for (const auto& row : layout) for (auto pos : row)
      if (pos.code > 0) peak = std::max(peak, keys_[pos.code]);
    bool selected = false;
    for (size_t r = 0; r < layout.size(); ++r) {
      auto& caps = result.rows.emplace_back();
      for (auto [code, width] : layout[r]) {
        if (code < 0) {
          caps.push_back({modifiers[-code-1], "", width, -1, false});
          continue;
        }
        auto n = keys_[code];
        bool duplicate = shown[code];
        shown[code] = true;
        char finger = assignments[r][caps.size()];
        if (!duplicate && finger != '-') fingers[finger - '0'] += n;
        bool hottest = !selected && n && n == peak;
        selected |= hottest;
        std::string detail = hottest ? "最常用 · " : "";
        auto name = legend(code, shape, legends);
        auto title = name.empty() ? "第 " + std::to_string(r+1) + " 排第 " + std::to_string(caps.size()+1) + " 鍵" : name;
        detail += title + "  " + number(n) + " 次    占總擊鍵 " + percent(n, total);
        int heat = n ? std::clamp(int(std::ceil(5 * std::sqrt(double(n) / peak))), 1, 5) : 0;
        if (code == 14) name = "⌫";
        if (code == 28 && shape) name = duplicate ? "" : "↵";
        if (duplicate) detail = result.rows[1].back().detail;
        caps.push_back({name, detail, width, heat, hottest, code == 28 && shape ? (duplicate ? -1 : 1) : 0});
      }
    }
    for (size_t i = 0; i < keys_.size(); ++i) if (!shown[i] && labels()[i] && keys_[i]) {
      if (!result.other.empty()) result.other += "　";
      result.other += std::string(labels()[i]) + " " + number(keys_[i]);
    }
    uint64_t left = 0, right = 0;
    for (int i = 0; i < 4; ++i) {
      left += fingers[i];
      right += fingers[7-i];
    }
    result.left = left + right ? ratio(left, left + right) : -1;
    result.hands.push_back({"", percent(left, left + right), percent(right, left + right)});
    int i = 0;
    for (auto name : {"小指", "無名指", "中指", "食指"}) {
      result.hands.push_back({name, percent(fingers[i], left + right), percent(fingers[7-i], left + right)});
      ++i;
    }
    uint64_t maxDay = 0;
    for (auto d : days_) maxDay = std::max(maxDay, d.presses);
    for (auto it = days_.rbegin(); it != days_.rend(); ++it) if (it->date) {
      auto d = *it;
      std::string date = std::to_string(d.date / 100 % 100) + "/" + std::to_string(d.date % 100);
      result.days.push_back({date, number(d.presses), std::to_string(d.date / 10000) + "/" + date + "  擊鍵 " +
          number(d.presses) + "  送出字數 " + number(d.characters) + "  退格率 " + percent(d.backspaces, d.presses),
          ratio(d.presses, maxDay) * 72 / 1000});
    }
    return result;
  }

  // In-memory bridge for SwiftUI and WinUI. No display strings are persisted.
  std::string report(int shape = 0, int legends = 0) const {
    auto view = dashboard(shape, legends);
    std::ostringstream out;
    out.imbue(std::locale::classic());
    auto list = [&](const auto& items, auto write) {
      out << '[';
      bool comma = false;
      for (const auto& item : items) {
        if (comma) out << ',';
        write(item);
        comma = true;
      }
      out << ']';
    };
    auto strings = [&](const auto& items) { list(items, [&](const auto& s) { out << std::quoted(s); }); };
    out << "{\"totals\":";
    strings(view.totals);
    out << ",\"rows\":";
    list(view.rows, [&](const auto& row) {
      list(row, [&](const Keycap& k) {
        out << "{\"label\":" << std::quoted(k.label) << ",\"detail\":" << std::quoted(k.detail)
            << ",\"join\":" << k.join << ",\"width\":" << k.width << ",\"heat\":" << k.heat << ",\"selected\":" << (k.selected ? "true" : "false") << '}';
      });
    });
    out << ",\"left\":" << view.left << ",\"hands\":";
    list(view.hands, strings);
    out << ",\"days\":";
    list(view.days, [&](const Activity& d) {
      out << "{\"date\":" << std::quoted(d.date) << ",\"count\":" << std::quoted(d.count)
          << ",\"detail\":" << std::quoted(d.detail) << ",\"height\":" << d.height << '}';
    });
    out << ",\"other\":" << std::quoted(view.other) << '}';
    return out.str();
  }

  bool saved() const { return saved_; }

 private:
  static const std::array<const char*, 128>& labels() {
    static constexpr std::array<const char*, 128> names = {
      nullptr, "Esc", "1","2","3","4","5","6","7","8","9","0","-","=", "Backspace","Tab",
      "Q","W","E","R","T","Y","U","I","O","P","[","]","Enter",nullptr,
      "A","S","D","F","G","H","J","K","L",";","'","`",nullptr,"\\",
      "Z","X","C","V","B","N","M",",",".","/",nullptr,"Num*",nullptr,"Space",nullptr,
      "F1","F2","F3","F4","F5","F6","F7","F8","F9","F10",nullptr,"Scroll",
      "Num7","Num8","Num9","Num-","Num4","Num5","Num6","Num+","Num1","Num2","Num3","Num0","Num.",
      nullptr,nullptr,"ISO","F11","F12","ろ",nullptr,nullptr,"変換",nullptr,"無変換",nullptr,
      "NumEnter",nullptr,"Num/","Print",nullptr,nullptr,"Home","↑","PgUp","←","→","End","↓","PgDn","Ins","Del",
      nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,"¥"
    };
    return names;
  }

  Day& day(int date) {
    if (days_[0].date != date) {
      auto it = std::find_if(days_.begin(), days_.end(), [date](Day d) { return d.date == date; });
      if (it == days_.end()) {
        it = days_.end() - 1;
        *it = Day{date};
      }
      std::rotate(days_.begin(), it, it + 1);
    }
    return days_[0];
  }

  // Whether the snapshot changed since it was read or saved here. It is read again, dropping the
  // counts not saved yet, as ReloadLearningFile does; one that cannot be read leaves them for later.
  bool reread() {
    if (FileStamp(path_) == stamp_) return false;
    TypingStats now(path_);
    if (now.saved_ || missing()) *this = std::move(now);
    return true;
  }

  std::string path_;
  std::optional<FileVersion> stamp_;
  std::array<uint64_t, 128> keys_{};
  std::array<Day, 7> days_{};
  uint64_t characters_ = 0;
  bool dirty_ = false, saved_ = false;
  std::chrono::steady_clock::time_point last_ = std::chrono::steady_clock::now();
};

}  // namespace ProjectKey
