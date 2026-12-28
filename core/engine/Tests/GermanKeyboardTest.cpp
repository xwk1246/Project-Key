// End-to-end verification for a physical German QWERTZ (ISO DE / T1) keyboard:
// - 300 distinct Chinese sentences from tests/corpus/benchmark.tsv typed keystroke-by-keystroke
//   across 5 Zhuyin layouts (Standard, ETen, Hsu, ETen26, IBM) and 3 romanization/Shuangpin
//   layouts (Hanyu Pinyin with physical ü->v, Microsoft Shuangpin, Lessing), asserting 100%
//   DE-vs-US parity AND minimum real decoding accuracy on every suite.
// - Complete punctuation coverage against BOTH the raw dictionary (argv[1]) and the merged
//   standard-punctuation.txt dictionary: all 27 generic marks, layout-specific marks (Standard,
//   ETen, Hsu, ETen26, IBM, HanyuPinyin, Microsoft Shuangpin, Lessing), Down candidate picks,
//   all Ctrl punctuation keys (including initial + key-repeat Ctrl+Shift+, -> ； without
//   PhraseLookup hijack, and plain <>"?:!' pass-through in Zhuyin Ctrl mode), all 3 width modes
//   across all 18 kWidthMarks, dead keys (`, ^, ~, ´) across Chinese, Japanese (Romaji/Zhuyin/
//   JIS Kana), and English modes, Symbol Table + ALL sub-lists with per-list member assertions,
//   Emoji Table, AltGr layer, German non-ASCII chars during composition, Caps Lock Ä/Ö/Ü,
//   FieldKind::kPassword / kLatin, embedded-punctuation sentences, and ISO TypingStats legends.
//
// Usage: GermanKeyboardTest <path to data.txt>
#undef NDEBUG
#include "TestDirectory.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <crtdbg.h>
#include <stdlib.h>
#endif

#include "Mandarin/Mandarin.h"
#include "common/TypingStats.h"
#include "common/Utf8.h"
#include "controller/Controller.h"
#include "controller/Typing.h"
#include "model/Reading.h"

using namespace ProjectKey;

namespace {

class MemorySettings : public Settings {
 public:
  MemorySettings() {
    values_[Setting::kControlPunctuation] = 0;
    values_[Setting::kFullWidthToggle] = 1;
    values_[Setting::kShowWidthFill] = 1;
  }
  std::optional<int> stored(Setting setting) const override {
    auto it = values_.find(setting);
    return it == values_.end() ? std::nullopt : std::optional<int>(it->second);
  }
  void set(Setting setting, int value) override { values_[setting] = value; }
  void remove(Setting setting) { values_.erase(setting); }

 private:
  std::map<Setting, int> values_;
};

class FakeClient : public Client {
 public:
  std::string committed, marked;
  bool panelVisible = false;
  PanelContent panel;
  std::string indicator;

  void insertText(const std::string& text) override {
    committed += text;
    marked.clear();
  }
  void setComposition(const Composition& composition) override {
    if (composition.replaceBefore) {
      auto before = ToUtf16(committed);
      if (composition.replaceBefore <= before.size()) before.resize(before.size() - composition.replaceBefore);
      committed = ToUtf8(before);
    }
    marked = composition.text;
  }
  void showPanel(const PanelContent& content) override {
    panel = content;
    panelVisible = true;
  }
  void hidePanel() override { panelVisible = false; }
  void showIndicator(const std::string& label) override { indicator = label; }
  void beep() override {}
  std::string textBeforeCaret() override { return committed; }
};

KeyEvent Special(Key key) {
  KeyEvent ev;
  ev.key = key;
  if (key == Key::kSpace) ev.characters = " ";
  return ev;
}

void EscapeAll(Controller& controller, FakeClient& client) {
  for (int guard = 0; guard < 16 && (!client.marked.empty() || controller.isComposing()); ++guard) {
    controller.handleKey(Special(Key::kEscape));
  }
  client.marked.clear();
}

// Simulates a physical German QWERTZ (ISO DE / T1) key press using Windows/Linux DE scan codes
// after platform AltGr normalization (Windows TextService + NormalizeWindowsAltGr, Linux Fcitx5
// ISO_Level3_Shift). Setting `macDeadTilde` models macOS German ⌥N (dead ~ after Option stripping).
KeyEvent GermanKey(std::string_view ch, bool ctrl = false, bool macDeadTilde = false) {
  KeyEvent ev;
  ev.key = Key::kCharacter;
  ev.characters = std::string(ch);
  ev.control = ctrl;

  if (ch == " ") {
    ev.key = Key::kSpace;
    ev.physicalKey = 57;
    return ev;
  }
  if (ch.size() == 1) {
    const char c = ch[0];
    // Row 1: ^ ° (41), 1..0 (2..11), ß ? \ (12), ´ ` (13)
    if (c == '^') { ev.physicalKey = 41; ev.dead = true; return ev; }
    if (c >= '1' && c <= '9') { ev.physicalKey = static_cast<uint8_t>(2 + (c - '1')); ev.digitKey = c; return ev; }
    if (c == '0') { ev.physicalKey = 11; return ev; }
    if (c == '!') { ev.physicalKey = 2; ev.digitKey = '1'; ev.shift = true; return ev; }
    if (c == '"') { ev.physicalKey = 3; ev.digitKey = '2'; ev.shift = true; return ev; }
    if (c == '$') { ev.physicalKey = 5; ev.digitKey = '4'; ev.shift = true; return ev; }
    if (c == '%') { ev.physicalKey = 6; ev.digitKey = '5'; ev.shift = true; return ev; }
    if (c == '&') { ev.physicalKey = 7; ev.digitKey = '6'; ev.shift = true; return ev; }
    if (c == '/') { ev.physicalKey = 8; ev.digitKey = '7'; ev.shift = true; return ev; }
    if (c == '(') { ev.physicalKey = 9; ev.digitKey = '8'; ev.shift = true; return ev; }
    if (c == ')') { ev.physicalKey = 10; ev.digitKey = '9'; ev.shift = true; return ev; }
    if (c == '=') { ev.physicalKey = 11; ev.shift = true; return ev; }
    if (c == '?') { ev.physicalKey = 12; ev.shift = true; return ev; }
    if (c == '`') { ev.physicalKey = 13; ev.shift = true; ev.dead = true; return ev; }
    // AltGr on number row: { [ ] } \ (platform strips Ctrl+Alt for printable AltGr text)
    if (c == '{') { ev.physicalKey = 8; ev.digitKey = '7'; return ev; }
    if (c == '[') { ev.physicalKey = 9; ev.digitKey = '8'; return ev; }
    if (c == ']') { ev.physicalKey = 10; ev.digitKey = '9'; return ev; }
    if (c == '}') { ev.physicalKey = 11; return ev; }
    if (c == '\\') { ev.physicalKey = 12; return ev; }

    // Row 2: Q W E R T Z U I O P Ü + * ~
    if (c == '@') { ev.physicalKey = 16; return ev; }
    if (c == '+') { ev.physicalKey = 27; return ev; }
    if (c == '*') { ev.physicalKey = 27; ev.shift = true; return ev; }
    if (c == '~') { ev.physicalKey = macDeadTilde ? 49 : 27; ev.dead = macDeadTilde; return ev; }

    // Row 3: A S D F G H J K L Ö Ä # '
    if (c == '#') { ev.physicalKey = 43; return ev; }
    if (c == '\'') { ev.physicalKey = 43; ev.shift = true; return ev; }

    // Row 4: < > | (ISO 102nd key 86), Y X C V B N M , ; . : - _
    if (c == '<') { ev.physicalKey = 86; return ev; }
    if (c == '>') { ev.physicalKey = 86; ev.shift = true; return ev; }
    if (c == '|') { ev.physicalKey = 86; return ev; }
    if (c == ',') { ev.physicalKey = 51; return ev; }
    if (c == ';') { ev.physicalKey = 51; ev.shift = true; return ev; }
    if (c == '.') { ev.physicalKey = 52; return ev; }
    if (c == ':') { ev.physicalKey = 52; ev.shift = true; return ev; }
    if (c == '-') { ev.physicalKey = 53; return ev; }
    if (c == '_') { ev.physicalKey = 53; ev.shift = true; return ev; }

    // Letters (with German QWERTZ Y=44, Z=21)
    const char lower = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower >= 'a' && lower <= 'z') {
      ev.shift = (c >= 'A' && c <= 'Z');
      ev.isP = (lower == 'p');
      static constexpr std::pair<char, uint8_t> kLetters[] = {
          {'q', 16}, {'w', 17}, {'e', 18}, {'r', 19}, {'t', 20}, {'z', 21}, {'u', 22}, {'i', 23}, {'o', 24},
          {'p', 25}, {'a', 30}, {'s', 31}, {'d', 32}, {'f', 33}, {'g', 34}, {'h', 35}, {'j', 36}, {'k', 37},
          {'l', 38}, {'y', 44}, {'x', 45}, {'c', 46}, {'v', 47}, {'b', 48}, {'n', 49}, {'m', 50}};
      for (auto [ltr, code] : kLetters) {
        if (ltr == lower) { ev.physicalKey = code; break; }
      }
      return ev;
    }
  }

  // Non-ASCII German keycaps
  if (ch == "°") { ev.physicalKey = 41; ev.shift = true; }
  else if (ch == "§") { ev.physicalKey = 4; ev.digitKey = '3'; ev.shift = true; }
  else if (ch == "²") { ev.physicalKey = 3; ev.digitKey = '2'; }
  else if (ch == "³") { ev.physicalKey = 4; ev.digitKey = '3'; }
  else if (ch == "ß") { ev.physicalKey = 12; }
  else if (ch == "´") { ev.physicalKey = 13; ev.dead = true; }
  else if (ch == "€") { ev.physicalKey = 18; }
  else if (ch == "ü") { ev.physicalKey = 26; }
  else if (ch == "Ü") { ev.physicalKey = 26; ev.shift = true; }
  else if (ch == "ö") { ev.physicalKey = 39; }
  else if (ch == "Ö") { ev.physicalKey = 39; ev.shift = true; }
  else if (ch == "ä") { ev.physicalKey = 40; }
  else if (ch == "Ä") { ev.physicalKey = 40; ev.shift = true; }
  else if (ch == "µ") { ev.physicalKey = 50; }
  return ev;
}

KeyEvent UsKey(char c) {
  if (c == ' ') return Special(Key::kSpace);
  KeyEvent ev;
  ev.key = Key::kCharacter;
  ev.characters.assign(1, c);
  if (c >= '1' && c <= '9') ev.digitKey = c;
  if (c >= 'A' && c <= 'Z') ev.shift = true;
  if (std::string_view("~!@#$%^&*()_+{}|:\"<>?").find(c) != std::string_view::npos) ev.shift = true;
  ev.isP = (c == 'p' || c == 'P');
  return ev;
}

struct CorpusRow {
  std::string domain;
  std::string textBefore;
  std::string sentence;
  std::vector<std::string> zhuyin;
};

std::vector<CorpusRow> LoadBenchmark300(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  assert(in && "benchmark.tsv must exist");
  std::vector<CorpusRow> rows;
  std::set<std::string> unique;
  std::string line;
  std::getline(in, line);  // header
  while (std::getline(in, line) && rows.size() < 300) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    std::vector<std::string> cols;
    size_t pos = 0;
    while (true) {
      size_t tab = line.find('\t', pos);
      cols.push_back(tab == std::string::npos ? line.substr(pos) : line.substr(pos, tab - pos));
      if (tab == std::string::npos) break;
      pos = tab + 1;
    }
    if (cols.size() < 4 || cols[2].empty() || cols[3].empty()) continue;
    if (!unique.insert(cols[2]).second) continue;
    CorpusRow row;
    row.domain = cols[0];
    row.textBefore = cols[1];
    row.sentence = cols[2];
    std::istringstream ss(cols[3]);
    for (std::string syl; ss >> syl;) row.zhuyin.push_back(syl);
    if (!row.zhuyin.empty()) rows.push_back(std::move(row));
  }
  assert(rows.size() == 300 && unique.size() == 300);
  return rows;
}

std::string MergeStandardPunctuation(const std::string& dataPath, const std::filesystem::path& stdPunctPath) {
  std::map<std::string, std::vector<std::string>> rows;
  for (const std::string& path : {stdPunctPath.string(), dataPath}) {
    std::ifstream file(path, std::ios::binary);
    assert(file);
    for (std::string line; std::getline(file, line);) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line.empty() || line[0] == '#') continue;
      const size_t space = line.find(' ');
      if (space == std::string::npos) continue;
      rows[line.substr(0, space)].push_back(line);
    }
  }
  const std::string merged = (TestRoot() / "GermanKeyboardTest-merged.txt").string();
  std::ofstream out(merged, std::ios::binary);
  assert(out);
  out << "# format org.openvanilla.mcbopomofo.sorted\n";
  for (const auto& [reading, lines] : rows) {
    for (const std::string& line : lines) out << line << '\n';
  }
  return merged;
}

// Minimal Japanese lexicon matching tools/bigram-trainer/japanese.py's punctuation table + sample words.
std::string WriteMiniJapaneseLexicon() {
  const std::string path = (TestRoot() / "GermanKeyboardTest-japanese.txt").string();
  std::vector<std::string> lines = {
      "_punctuation_! ！ 0.0", "_punctuation_( （ 0.0", "_punctuation_) ） 0.0", "_punctuation_, 、 0.0",
      "_punctuation_. 。 0.0", "_punctuation_/ ・ 0.0", "_punctuation_: ： 0.0", "_punctuation_; ； 0.0",
      "_punctuation_< 、 0.0", "_punctuation_> 。 0.0", "_punctuation_? ？ 0.0", "_punctuation_[ 「 0.0",
      "_punctuation_] 」 0.0", "_punctuation_{ 『 0.0", "_punctuation_} 』 0.0", "_punctuation_~ 〜 0.0",
      "か か -1.0", "お お -1.0", "ぉ ぉ -1.0", "ろ ろ -1.0", "ろ 路 -0.5",
      "に-ほ-ん 日本 -0.5", "に に -1.0", "ほ ほ -1.0", "ん ん -1.0",
  };
  std::sort(lines.begin(), lines.end(), [](const std::string& a, const std::string& b) {
    return a.substr(0, a.find(' ')) < b.substr(0, b.find(' '));
  });
  std::ofstream out(path, std::ios::binary);
  assert(out);
  out << "# format org.openvanilla.mcbopomofo.sorted\n";
  for (const std::string& line : lines) out << line << '\n';
  return path;
}

std::string ZhuyinKeysForSentence(const Formosa::Mandarin::BopomofoKeyboardLayout* layout,
                                  const std::vector<std::string>& syllables) {
  using Formosa::Mandarin::BopomofoSyllable;
  std::string keys;
  for (const std::string& reading : syllables) {
    BopomofoSyllable syl = BopomofoSyllable::FromComposedString(reading);
    std::string seq = layout->keySequenceFromSyllable(syl);
    assert(!seq.empty());
    keys += seq;
    if (!syl.hasToneMarker()) keys.push_back(' ');
  }
  return keys;
}

std::string PinyinKeysForSentence(Romanization rom, const std::vector<std::string>& syllables) {
  std::string keys;
  for (const std::string& reading : syllables) {
    std::string spelled;
    if (Reading::IsShuangpin(rom)) {
      spelled = Reading::inputSpelling(rom, reading);
      if (spelled.empty()) return {};
      if (reading.ends_with("ˊ")) spelled += '2';
      else if (reading.ends_with("ˇ")) spelled += '3';
      else if (reading.ends_with("ˋ")) spelled += '4';
      else if (reading.ends_with("˙")) spelled += '5';
      else spelled += '1';
    } else {
      spelled = Reading::Spell(rom, reading);
      if (spelled.empty()) return {};
      if (rom != Romanization::kGwoyeu && (spelled.back() < '2' || spelled.back() > '5')) spelled += '1';
    }
    keys += spelled;
  }
  return keys;
}

std::string TypeSentenceGerman(Controller& ctrl, FakeClient& client, const std::string& keys,
                               bool romanized, bool useUmlautForV) {
  ctrl.reset();
  client.committed.clear();
  client.marked.clear();
  for (char c : keys) {
    KeyEvent ev = (useUmlautForV && c == 'v') ? GermanKey("ü") : GermanKey(std::string_view(&c, 1));
    bool handled = ctrl.handleKey(ev);
    assert(handled);
  }
  bool committed = ctrl.handleKey(Special(romanized ? Key::kSpace : Key::kReturn));
  assert(committed);
  assert(client.marked.empty());
  return client.committed;
}

std::string TypeSentenceUs(Controller& ctrl, FakeClient& client, const std::string& keys, bool romanized) {
  ctrl.reset();
  client.committed.clear();
  client.marked.clear();
  for (char c : keys) {
    bool handled = ctrl.handleKey(UsKey(c));
    assert(handled);
  }
  bool committed = ctrl.handleKey(Special(romanized ? Key::kSpace : Key::kReturn));
  assert(committed);
  assert(client.marked.empty());
  return client.committed;
}

std::string TypeSingleMarkGerman(Controller& ctrl, FakeClient& client, const KeyEvent& ev,
                                 bool expectHandled = true) {
  EscapeAll(ctrl, client);
  client.committed.clear();
  bool handled = ctrl.handleKey(ev);
  assert(handled == expectHandled);
  if (!handled) return {};
  if (!client.marked.empty()) {
    assert(ctrl.handleKey(Special(Key::kReturn)));
  }
  assert(client.marked.empty());
  return client.committed;
}

void AssertCandidatesContain(Controller& ctrl, FakeClient& client, const KeyEvent& ev,
                             const std::vector<std::string>& mustHave) {
  EscapeAll(ctrl, client);
  client.committed.clear();
  assert(ctrl.handleKey(ev));
  assert(ctrl.handleKey(Special(Key::kDown)));
  const auto& cands = ctrl.candidates();
  for (const std::string& want : mustHave) {
    if (std::find(cands.begin(), cands.end(), want) == cands.end()) {
      std::fprintf(stderr, "Missing candidate '%s' for key '%s'\n", want.c_str(), ev.characters.c_str());
      assert(false);
    }
  }
  EscapeAll(ctrl, client);
}

void PickCandidateGerman(Controller& ctrl, FakeClient& client, const KeyEvent& ev, const std::string& want) {
  EscapeAll(ctrl, client);
  client.committed.clear();
  assert(ctrl.handleKey(ev));
  assert(ctrl.handleKey(Special(Key::kDown)));
  const auto& cands = ctrl.candidates();
  auto it = std::find(cands.begin(), cands.end(), want);
  if (it == cands.end()) {
    std::fprintf(stderr, "Cannot pick candidate '%s' for key '%s'\n", want.c_str(), ev.characters.c_str());
    assert(false);
  }
  ctrl.choose(static_cast<int>(it - cands.begin()));
  if (!client.marked.empty()) assert(ctrl.handleKey(Special(Key::kReturn)));
  assert(client.committed == want && client.marked.empty());
}

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
  _set_error_mode(_OUT_TO_STDERR);
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
  std::set_terminate([] {
    try {
      if (auto thrown = std::current_exception()) std::rethrow_exception(thrown);
    } catch (const std::exception& error) {
      std::fprintf(stderr, "uncaught exception: %s\n", error.what());
    } catch (...) {
      std::fprintf(stderr, "uncaught non-standard exception\n");
    }
    std::abort();
  });
#endif
  if (argc != 2) {
    std::fprintf(stderr, "usage: %s <data.txt>\n", argv[0]);
    return 2;
  }

  const std::filesystem::path repoRoot = std::filesystem::path(__FILE__).parent_path() / "../../..";
  const std::string mergedData = MergeStandardPunctuation(argv[1], repoRoot / "tools/bigram-trainer/standard-punctuation.txt");
  const std::string miniJaPath = WriteMiniJapaneseLexicon();
  const auto sentences = LoadBenchmark300(repoRoot / "tests/corpus/benchmark.tsv");

  auto rawLm = std::make_shared<Lexicon>();
  rawLm->loadLanguageModel(argv[1]);
  assert(rawLm->isDataModelLoaded());
  rawLm->setMacroConverter(nullptr);
  rawLm->loadEmoji((repoRoot / "core/data/emoji.txt").string());

  auto mergedLm = std::make_shared<Lexicon>();
  mergedLm->loadLanguageModel(mergedData.c_str());
  assert(mergedLm->isDataModelLoaded());
  mergedLm->setMacroConverter(nullptr);
  mergedLm->loadEmoji((repoRoot / "core/data/emoji.txt").string());

  // =========================================================================
  // PART 1: 300 distinct Chinese sentences on German QWERTZ vs US QWERTY
  // =========================================================================
  {
    using Formosa::Mandarin::BopomofoKeyboardLayout;
    struct ZhuyinSuite {
      int settingValue;
      const char* name;
      const BopomofoKeyboardLayout* layout;
      bool expectsShiftedKeys;
    };
    const ZhuyinSuite zhuyinSuites[] = {
        {0, "Standard (大千)", BopomofoKeyboardLayout::StandardLayout(), true},
        {1, "ETen (倚天)", BopomofoKeyboardLayout::ETenLayout(), true},
        {2, "Hsu (許氏)", BopomofoKeyboardLayout::HsuLayout(), false},
        {3, "ETen26 (倚天26)", BopomofoKeyboardLayout::ETen26Layout(), false},
        {4, "IBM", BopomofoKeyboardLayout::IBMLayout(), true},
    };

    for (const auto& suite : zhuyinSuites) {
      MemorySettings deSettings, usSettings;
      deSettings.set(Setting::kKeyboardLayout, suite.settingValue);
      usSettings.set(Setting::kKeyboardLayout, suite.settingValue);
      deSettings.set(Setting::kRememberChoices, 0);
      usSettings.set(Setting::kRememberChoices, 0);
      deSettings.set(Setting::kMixedInput, 0);
      usSettings.set(Setting::kMixedInput, 0);

      Environment deEnv, usEnv;
      deEnv.lm = usEnv.lm = rawLm;
      deEnv.settings = &deSettings;
      usEnv.settings = &usSettings;

      FakeClient deClient, usClient;
      Controller deCtrl(deEnv, deClient), usCtrl(usEnv, usClient);
      deCtrl.setDeferredRerank(true);
      usCtrl.setDeferredRerank(true);

      int shiftedReadingKeys = 0;
      int exactMatches = 0;
      size_t totalChars = 0, matchedChars = 0;
      for (size_t i = 0; i < sentences.size(); ++i) {
        const std::string keys = ZhuyinKeysForSentence(suite.layout, sentences[i].zhuyin);
        for (char c : keys) {
          if (GermanKey(std::string_view(&c, 1)).shift) ++shiftedReadingKeys;
        }
        const std::string deOut = TypeSentenceGerman(deCtrl, deClient, keys, /*romanized=*/false, false);
        const std::string usOut = TypeSentenceUs(usCtrl, usClient, keys, /*romanized=*/false);
        if (deOut != usOut) {
          std::fprintf(stderr, "[%s] sentence %zu mismatch: DE='%s' US='%s' keys='%s'\n",
                       suite.name, i + 1, deOut.c_str(), usOut.c_str(), keys.c_str());
        }
        assert(!deOut.empty() && deOut == usOut);
        auto gotCps = CharModel::CodePoints(deOut);
        auto refCps = CharModel::CodePoints(sentences[i].sentence);
        assert(gotCps.size() == refCps.size());
        totalChars += refCps.size();
        for (size_t k = 0; k < refCps.size(); ++k) {
          if (gotCps[k] == refCps[k]) ++matchedChars;
        }
        if (deOut == sentences[i].sentence) ++exactMatches;
      }
      if (suite.expectsShiftedKeys) assert(shiftedReadingKeys > 0);
      assert(exactMatches >= 80 && matchedChars * 100 >= totalChars * 80);
      std::printf("German QWERTZ 300-sentence [%s]: 300/300 DE==US (shifted keys: %d, exact: %d/300, char acc: %.1f%%)\n",
                  suite.name, shiftedReadingKeys, exactMatches, 100.0 * matchedChars / totalChars);
    }

    struct RomanSuite {
      int settingValue;
      const char* name;
      Romanization rom;
      bool useUmlautForV;
      bool expectsShiftedKeys;
    };
    const RomanSuite romanSuites[] = {
        {5, "Hanyu Pinyin (漢語拼音 + ü->v)", Romanization::kHanyu, true, false},
        {4 + static_cast<int>(Romanization::kMicrosoft), "Microsoft Shuangpin (微軟雙拼)", Romanization::kMicrosoft, false, true},
        {4 + static_cast<int>(Romanization::kLessing), "Lessing (德式拼音)", Romanization::kLessing, false, false},
    };
    for (const auto& suite : romanSuites) {
      MemorySettings deSettings, usSettings;
      deSettings.set(Setting::kKeyboardLayout, suite.settingValue);
      usSettings.set(Setting::kKeyboardLayout, suite.settingValue);
      deSettings.set(Setting::kRememberChoices, 0);
      usSettings.set(Setting::kRememberChoices, 0);
      deSettings.set(Setting::kMixedInput, 0);
      usSettings.set(Setting::kMixedInput, 0);
      deSettings.set(Setting::kDigitPicks, 0);
      usSettings.set(Setting::kDigitPicks, 0);

      Environment deEnv, usEnv;
      deEnv.lm = usEnv.lm = rawLm;
      deEnv.settings = &deSettings;
      usEnv.settings = &usSettings;

      FakeClient deClient, usClient;
      Controller deCtrl(deEnv, deClient), usCtrl(usEnv, usClient);

      int umlautCount = 0;
      int shiftedKeyCount = 0;
      int exactMatches = 0;
      size_t totalChars = 0, matchedChars = 0;
      for (size_t i = 0; i < sentences.size(); ++i) {
        const std::string keys = PinyinKeysForSentence(suite.rom, sentences[i].zhuyin);
        assert(!keys.empty());
        for (char c : keys) {
          if (suite.useUmlautForV && c == 'v') ++umlautCount;
          if (GermanKey(std::string_view(&c, 1)).shift) ++shiftedKeyCount;
        }
        const std::string deOut = TypeSentenceGerman(deCtrl, deClient, keys, /*romanized=*/true, suite.useUmlautForV);
        const std::string usOut = TypeSentenceUs(usCtrl, usClient, keys, /*romanized=*/true);
        if (deOut != usOut) {
          std::fprintf(stderr, "[%s] sentence %zu mismatch: DE='%s' US='%s' keys='%s'\n",
                       suite.name, i + 1, deOut.c_str(), usOut.c_str(), keys.c_str());
        }
        assert(!deOut.empty() && deOut == usOut);
        auto gotCps = CharModel::CodePoints(deOut);
        auto refCps = CharModel::CodePoints(sentences[i].sentence);
        assert(gotCps.size() == refCps.size());
        totalChars += refCps.size();
        for (size_t k = 0; k < refCps.size(); ++k) {
          if (gotCps[k] == refCps[k]) ++matchedChars;
        }
        if (deOut == sentences[i].sentence) ++exactMatches;
      }
      if (suite.useUmlautForV) assert(umlautCount > 0);
      if (suite.expectsShiftedKeys) assert(shiftedKeyCount > 0);
      assert(exactMatches >= 80 && matchedChars * 100 >= totalChars * 80);
      std::printf("German QWERTZ 300-sentence [%s]: 300/300 DE==US (ü->v: %d, shifted: %d, exact: %d/300, char acc: %.1f%%)\n",
                  suite.name, umlautCount, shiftedKeyCount, exactMatches, 100.0 * matchedChars / totalChars);
    }
  }

  // =========================================================================
  // PART 2: ALL Punctuation Marks on German QWERTZ (raw shipping dictionary + merged standard-punctuation)
  // =========================================================================
  {
    const std::string phrasesPath = (TestRoot() / "GermanKeyboardTest-phrases.txt").string();
    std::ofstream(phrasesPath) << "東京 dong1-jing1 @key=tokyo\n";

    MemorySettings settings;
    Environment env;
    env.lm = rawLm;  // Start with raw shipping dictionary (argv[1]) so nothing is masked!
    env.settings = &settings;
    env.userPhrasesPath = phrasesPath;
    FakeClient client;
    Controller ctrl(env, client);

    // 2.1 Standard Zhuyin (大千) Shift mode against raw dictionary: 26 direct marks (` is the 27th, tested in 2.7).
    settings.set(Setting::kKeyboardLayout, 0);
    settings.set(Setting::kControlPunctuation, 0);
    settings.set(Setting::kEmojiList, 0);
    const std::vector<std::pair<std::string, std::string>> standardMarks = {
        {"<", "，"},  {">", "。"},  {"'", "、"},  {"\"", "；"}, {":", "："},  {"?", "？"},  {"!", "！"},
        {"[", "「"},  {"]", "」"},  {"{", "『"},  {"}", "』"},  {"(", "（"},  {")", "）"},  {"\\", "、"},
        {"~", "～"},  {"^", "︿"},  {"@", "＠"},  {"#", "＃"},  {"$", "＄"},  {"%", "％"},  {"&", "＆"},
        {"*", "＊"},  {"+", "＋"},  {"=", "＝"},  {"_", "—"},   {"|", "｜"},
    };
    for (const auto& [ch, expected] : standardMarks) {
      std::string got = TypeSingleMarkGerman(ctrl, client, GermanKey(ch));
      if (got != expected) {
        std::fprintf(stderr, "Raw Standard Shift '%s': got='%s' expected='%s'\n", ch.c_str(), got.c_str(), expected.c_str());
      }
      assert(got == expected);
    }
    // Raw dictionary multi-candidate checks (always present without standard-punctuation.txt):
    AssertCandidatesContain(ctrl, client, GermanKey("<"), {"，", "〈", "《", "︿", "︽"});
    AssertCandidatesContain(ctrl, client, GermanKey(">"), {"。", "．", "〉", "》", "﹀", "︾"});
    AssertCandidatesContain(ctrl, client, GermanKey("{"), {"『", "《", "〔", "｛", "〈", "【", "〖"});
    AssertCandidatesContain(ctrl, client, GermanKey("}"), {"』", "》", "〕", "｝", "〉", "】", "〗"});
    AssertCandidatesContain(ctrl, client, GermanKey("_"), {"—", "…", "－", "＿", "─", "│", "–"});
    AssertCandidatesContain(ctrl, client, GermanKey("|"), {"｜", "＼", "／", "|"});
    AssertCandidatesContain(ctrl, client, GermanKey("+"), {"＋", "＝"});

    // Merged standard-punctuation.txt candidate checks (as shipped with train.sh models):
    {
      Environment mergedEnv = env;
      mergedEnv.lm = mergedLm;
      FakeClient mergedClient;
      Controller mergedCtrl(mergedEnv, mergedClient);
      AssertCandidatesContain(mergedCtrl, mergedClient, GermanKey("<"), {"，", "、", "《", "〈", "＜"});
      AssertCandidatesContain(mergedCtrl, mergedClient, GermanKey(">"), {"。", "⋯⋯", "・", "·", "．", "》", "〉", "＞"});
      AssertCandidatesContain(mergedCtrl, mergedClient, GermanKey(":"), {"：", "；"});
      AssertCandidatesContain(mergedCtrl, mergedClient, GermanKey("?"), {"？", "/", "／", "÷"});
    }

    // 2.2 Standard Zhuyin Ctrl mode (Windows & Linux default):
    // - All Ctrl marks work including German Ctrl+Shift+, (;) on BOTH initial press AND key repeat (physicalKey=0)!
    // - Plain <>"?:! type themselves (matching US Ctrl punctuation behavior), while plain ' still types 、 in Standard.
    settings.set(Setting::kControlPunctuation, 1);
    const std::vector<std::pair<std::string, std::string>> ctrlMarks = {
        {",", "，"}, {".", "。"}, {"'", "、"}, {";", "；"}, {"/", "？"}, {"!", "！"}, {"?", "？"},
    };
    for (const auto& [ch, expected] : ctrlMarks) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch, /*ctrl=*/true)) == expected);
    }
    // Key-repeat test (physicalKey == 0) for German Ctrl+Shift+, (;) under BOTH ControlPunctuation=1 and 0:
    {
      KeyEvent repeatCtrlSemicolon = GermanKey(";", /*ctrl=*/true);
      repeatCtrlSemicolon.physicalKey = 0;  // key repeat omits physicalKey on Win/macOS/Linux
      assert(TypeSingleMarkGerman(ctrl, client, repeatCtrlSemicolon) == "；");

      settings.set(Setting::kControlPunctuation, 0);
      EscapeAll(ctrl, client);
      client.committed.clear();
      assert(!ctrl.handleKey(GermanKey(";", /*ctrl=*/true)));
      assert(!ctrl.handleKey(repeatCtrlSemicolon));  // repeat must NOT open PhraseLookup either!
      assert(client.marked.empty());
      settings.set(Setting::kControlPunctuation, 1);
    }
    // With ControlPunctuation=1 (#259), Shift's <>"?:! follow 標點寬度 (full-width in 全形, pass-through in 半形,
    // and split in 自訂 where ？：！ are full-width and <>" are half-width). Plain ' still types 、 in Standard.
    settings.set(Setting::kHalfWidthPunctuation, 0);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {"<", "＜"}, {">", "＞"}, {"\"", "＂"}, {"?", "？"}, {":", "："}, {"!", "！"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    settings.set(Setting::kHalfWidthPunctuation, 1);
    for (const char* pass : {"<", ">", "\"", "?", ":", "!"}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(pass), /*expectHandled=*/false).empty());
    }
    settings.set(Setting::kHalfWidthPunctuation, 2);
    settings.set(Setting::kHalfWidthMarks, kDefaultHalfWidthMarks);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {"?", "？"}, {":", "："}, {"!", "！"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    for (const char* pass : {"<", ">", "\""}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(pass), /*expectHandled=*/false).empty());
    }
    settings.remove(Setting::kHalfWidthPunctuation);
    settings.remove(Setting::kHalfWidthMarks);
    assert(TypeSingleMarkGerman(ctrl, client, GermanKey("'")) == "、");
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"}, {"\\", "、"},
             {"(", "（"}, {")", "）"}, {"^", "︿"}, {"~", "～"}, {"@", "＠"},
             {"#", "＃"}, {"$", "＄"}, {"%", "％"}, {"&", "＆"}, {"*", "＊"},
             {"+", "＋"}, {"=", "＝"}, {"_", "—"}, {"|", "｜"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    // German Ctrl+Shift+. (:) opens PhraseLookup when empty with phrases, second press types ：.
    EscapeAll(ctrl, client);
    client.committed.clear();
    assert(ctrl.handleKey(GermanKey(":", /*ctrl=*/true)));
    assert(client.marked.find("詞庫") != std::string::npos);
    assert(ctrl.handleKey(GermanKey(":", /*ctrl=*/true)) && client.marked.find("詞庫") == std::string::npos);
    if (ctrl.isComposing()) assert(ctrl.handleKey(Special(Key::kReturn)));
    assert(client.committed == "：" && client.marked.empty());

    // 2.3 All other Zhuyin layouts (ETen, Hsu, ETen26, IBM) in BOTH Shift mode and Ctrl mode!
    settings.set(Setting::kControlPunctuation, 0);
    // ETen (1) Shift mode: own < > : plus shared marks (' is a reading key in ETen, so AltGr+ß \ gives 、)
    settings.set(Setting::kKeyboardLayout, 1);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {"<", "，"}, {">", "。"}, {":", "："}, {"?", "？"}, {"!", "！"}, {"\"", "、"},
             {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"}, {"(", "（"}, {")", "）"},
             {"\\", "、"}, {"^", "︿"}, {"~", "～"}, {"@", "＠"}, {"#", "＃"}, {"$", "＄"},
             {"%", "％"}, {"&", "＆"}, {"*", "＊"}, {"+", "＋"}, {"_", "—"}, {"|", "｜"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    AssertCandidatesContain(ctrl, client, GermanKey(":"), {"：", "；"});
    // Hsu (2) Shift mode
    settings.set(Setting::kKeyboardLayout, 2);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"'", "、"}, {"\"", "”"},
             {"<", "〈"}, {">", "〉"}, {"-", "─"}, {"_", "＿"}, {"?", "？"}, {"!", "！"},
             {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"}, {"\\", "、"}, {"^", "︿"}, {"~", "～"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    // ETen26 (3) Shift mode
    settings.set(Setting::kKeyboardLayout, 3);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"'", "、"}, {"\"", "”"},
             {"<", "〈"}, {">", "〉"}, {"?", "？"}, {"!", "！"}, {"[", "「"}, {"]", "」"}, {"^", "︿"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    // IBM (4) Shift mode: all generic marks (note - ; / are reading keys in IBM)
    settings.set(Setting::kKeyboardLayout, 4);
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {"<", "，"}, {">", "。"}, {"'", "’"}, {"\"", "、"}, {":", "："}, {"?", "？"}, {"!", "！"},
             {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"}, {"(", "（"}, {")", "）"}, {"\\", "、"},
             {"^", "︿"}, {"~", "～"}, {"@", "＠"}, {"#", "＃"}, {"$", "＄"}, {"%", "％"}, {"&", "＆"},
             {"*", "＊"}, {"+", "＋"}, {"=", "＝"}, {"_", "—"}, {"|", "｜"}}) {
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    // All other Zhuyin layouts (ETen, Hsu, ETen26, IBM) in Ctrl mode:
    settings.set(Setting::kControlPunctuation, 1);
    for (int layout : {1, 2, 3, 4}) {
      settings.set(Setting::kKeyboardLayout, layout);
      for (const auto& [ch, expected] : ctrlMarks) {
        assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch, /*ctrl=*/true)) == expected);
      }
    }

    // 2.4 Pinyin & Shuangpin (Hanyu, Microsoft Shuangpin, Lessing) ALL punctuation + Down picks under Shift & Ctrl.
    for (int ctrlMode : {0, 1}) {
      settings.set(Setting::kControlPunctuation, ctrlMode);
      for (int layout : {5, 4 + static_cast<int>(Romanization::kMicrosoft), 4 + static_cast<int>(Romanization::kLessing)}) {
        settings.set(Setting::kKeyboardLayout, layout);
        for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
                 {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"?", "？"}, {"!", "！"},
                 {"'", "、"}, {"/", "、"}, {"\\", "、"}, {"<", "《"}, {">", "》"}, {"[", "「"}, {"]", "」"},
                 {"{", "『"}, {"}", "』"}, {"(", "（"}, {")", "）"}, {"-", "─"}, {"_", "＿"},
                 {"^", "︿"}, {"~", "～"}, {"@", "＠"}, {"#", "＃"}, {"$", "＄"}, {"%", "％"},
                 {"&", "＆"}, {"*", "＊"}, {"+", "＋"}, {"=", "＝"}, {"|", "｜"}}) {
          std::string got = TypeSingleMarkGerman(ctrl, client, GermanKey(ch));
          if (got != expected) {
            std::fprintf(stderr, "Roman layout %d (ctrl=%d) '%s': got='%s' expected='%s'\n",
                         layout, ctrlMode, ch.c_str(), got.c_str(), expected.c_str());
          }
          assert(got == expected);
        }
        // Dead ` opens symbol table in Pinyin/Shuangpin too.
        EscapeAll(ctrl, client);
        assert(ctrl.handleKey(GermanKey("`")) && client.panelVisible && !ctrl.candidates().empty());
        EscapeAll(ctrl, client);
        // Down candidate selection on multi-candidate romanization marks (/ < > " _ -):
        PickCandidateGerman(ctrl, client, GermanKey("/"), "／");
        PickCandidateGerman(ctrl, client, GermanKey("<"), "「");
        PickCandidateGerman(ctrl, client, GermanKey(">"), "」");
        PickCandidateGerman(ctrl, client, GermanKey("\""), "『");
        PickCandidateGerman(ctrl, client, GermanKey("_"), "……");
        PickCandidateGerman(ctrl, client, GermanKey("-"), "—");
        // Quote pairing on German Shift+2 (") -> 「」
        EscapeAll(ctrl, client);
        client.committed.clear();
        assert(ctrl.handleKey(GermanKey("\"")) && client.marked == "「");
        assert(ctrl.handleKey(GermanKey("\"")) && client.committed == "「" && client.marked == "」");
        assert(ctrl.handleKey(Special(Key::kSpace)) && client.committed == "「」");
        // Ctrl punctuation marks also work in Pinyin/Shuangpin when ControlPunctuation=1.
        if (ctrlMode == 1) {
          for (const auto& [ch, expected] : ctrlMarks) {
            assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch, /*ctrl=*/true)) == expected);
          }
        }
      }
    }

    // 2.5 Punctuation Width Modes (Full=0, Half=1, Custom=2) across ALL 18 kWidthMarks!
    settings.set(Setting::kKeyboardLayout, 5);
    settings.set(Setting::kControlPunctuation, 0);
    settings.set(Setting::kEmojiList, 0);
    const std::vector<std::pair<std::string, std::string>> widthPairs = {
        {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"?", "？"}, {"!", "！"},
        {"(", "（"}, {")", "）"}, {"@", "＠"}, {"#", "＃"}, {"$", "＄"}, {"%", "％"},
        {"&", "＆"}, {"*", "＊"}, {"+", "＋"}, {"=", "＝"}, {"|", "｜"}, {"~", "～"}, {"_", "＿"}};
    settings.set(Setting::kHalfWidthPunctuation, 0);
    for (const auto& [ch, full] : widthPairs) assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == full);
    settings.set(Setting::kHalfWidthPunctuation, 1);
    for (const auto& [ch, full] : widthPairs) assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == ch);
    settings.set(Setting::kHalfWidthPunctuation, 2);
    settings.set(Setting::kHalfWidthMarks, kDefaultHalfWidthMarks);
    for (size_t i = 0; i < widthPairs.size(); ++i) {
      const auto& [ch, full] = widthPairs[i];
      const std::string expected = i < 8 ? full : ch;
      assert(TypeSingleMarkGerman(ctrl, client, GermanKey(ch)) == expected);
    }
    settings.remove(Setting::kHalfWidthPunctuation);
    settings.remove(Setting::kHalfWidthMarks);

    // 2.6 BackslashKey = 0 vs 1 on German AltGr+ß (\)
    settings.set(Setting::kKeyboardLayout, 0);
    settings.set(Setting::kBackslashKey, 0);
    assert(TypeSingleMarkGerman(ctrl, client, GermanKey("\\")) == "、");
    settings.set(Setting::kBackslashKey, 1);
    assert(TypeSingleMarkGerman(ctrl, client, GermanKey("\\"), /*expectHandled=*/false).empty());
    settings.remove(Setting::kBackslashKey);

    // 2.7 Dead keys, Symbol Table + ALL sub-lists with per-list member verification, Emoji Table!
    settings.set(Setting::kKeyboardLayout, 0);
    settings.set(Setting::kControlPunctuation, 0);
    settings.set(Setting::kEmojiList, 1);

    EscapeAll(ctrl, client);
    client.committed.clear();
    assert(ctrl.handleKey(GermanKey("`")));
    assert(client.panelVisible && !ctrl.candidates().empty());
    {
      const auto& syms = ctrl.candidates();
      for (const char* mustHave : {"，", "、", "。", "；", "：", "？", "！", "（", "）", "《", "》",
                                   "〈", "〉", "【", "】", "｛", "｝", "〔", "〕", "「", "」", "『", "』",
                                   "※", "§", "°", "±", "×", "÷", "→", "←", "↑", "↓", "★", "☆", "Ⅰ", "Α", "α"}) {
        assert(std::find(syms.begin(), syms.end(), mustHave) != syms.end());
      }
      auto it = std::find(syms.begin(), syms.end(), "※");
      ctrl.choose(static_cast<int>(it - syms.begin()));
      assert(ctrl.handleKey(Special(Key::kReturn)) && client.committed == "※");
    }
    // Verify ALL 54 _punctuation_list_<key> sub-lists (28 symbols/digits + 26 A..Z) open via German Shift+´ + key
    // AND contain their own specific member!
    const std::vector<std::pair<std::string, std::string>> subListChecks = {
        {"!", "①"}, {"@", "②"}, {"#", "③"}, {"$", "④"}, {"%", "⑤"}, {"^", "⑥"}, {"&", "⑦"}, {"*", "⑧"},
        {"(", "⑨"}, {")", "０"}, {"?", "？"}, {",", "，"}, {".", "。"}, {":", "："}, {";", "；"}, {"'", "、"},
        {"\"", "”"}, {"<", "︽"}, {">", "︾"}, {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"},
        {"+", "＋"}, {"=", "＝"}, {"\\", "＼"}, {"/", "／"}, {"_", "—"},
        {"A", "Ａ"}, {"B", "Ｂ"}, {"C", "Ｃ"}, {"D", "Ｄ"}, {"E", "Ｅ"}, {"F", "Ｆ"}, {"G", "Ｇ"}, {"H", "Ｈ"},
        {"I", "Ｉ"}, {"J", "Ｊ"}, {"K", "Ｋ"}, {"L", "Ｌ"}, {"M", "Ｍ"}, {"N", "Ｎ"}, {"O", "Ｏ"}, {"P", "Ｐ"},
        {"Q", "Ｑ"}, {"R", "Ｒ"}, {"S", "Ｓ"}, {"T", "Ｔ"}, {"U", "Ｕ"}, {"V", "Ｖ"}, {"W", "Ｗ"}, {"X", "Ｘ"},
        {"Y", "Ｙ"}, {"Z", "Ｚ"},
    };
    assert(subListChecks.size() == 54);
    // Verify ALL 54 _punctuation_list_<key> entries (28 symbols/digits + 26 A..Z) via German Shift+´ + key:
    // Single-mark keys (, . ; : ? / ' = \) commit directly without a 1-item popup (#249);
    // multi-mark sub-lists open their distinct candidate list and commit their specific member.
    const std::string_view singleMarkSubKeys = ",.;:?/'=\\";
    for (const auto& [subKey, expectedMember] : subListChecks) {
      EscapeAll(ctrl, client);
      client.committed.clear();
      assert(ctrl.handleKey(GermanKey("`")));
      const auto mainList = ctrl.candidates();
      assert(ctrl.handleKey(GermanKey(subKey)));
      if (subKey.size() == 1 && singleMarkSubKeys.find(subKey[0]) != std::string_view::npos) {
        if (!client.marked.empty()) assert(ctrl.handleKey(Special(Key::kReturn)));
        assert(!client.panelVisible && client.committed == expectedMember && client.marked.empty());
        continue;
      }
      assert(client.panelVisible && !ctrl.candidates().empty() && ctrl.candidates() != mainList);
      const auto& subCands = ctrl.candidates();
      if (std::find(subCands.begin(), subCands.end(), expectedMember) == subCands.end()) {
        std::fprintf(stderr, "Sub-list '%s' missing expected member '%s'\n", subKey.c_str(), expectedMember.c_str());
        assert(false);
      }
      auto it = std::find(subCands.begin(), subCands.end(), expectedMember);
      ctrl.choose(static_cast<int>(it - subCands.begin()));
      assert(ctrl.handleKey(Special(Key::kReturn)) && client.committed == expectedMember);
    }

    // Emoji Table via BOTH German AltGr++ (~) AND macOS ⌥N (dead ~)!
    for (bool macDead : {false, true}) {
      EscapeAll(ctrl, client);
      assert(ctrl.handleKey(GermanKey("~", false, macDead)));
      assert(client.panelVisible && !ctrl.candidates().empty());
      EscapeAll(ctrl, client);
    }
    settings.set(Setting::kEmojiList, 0);
    assert(TypeSingleMarkGerman(ctrl, client, GermanKey("~", false, /*macDeadTilde=*/true)) == "～");

    // Dead ´ passes through in Chinese mode; ALL dead keys pass through in English mode.
    EscapeAll(ctrl, client);
    assert(!ctrl.handleKey(GermanKey("´")));
    ctrl.toggleMode();
    assert(ctrl.englishMode());
    for (const KeyEvent& deadEv : {GermanKey("`"), GermanKey("^"), GermanKey("~", false, true), GermanKey("´")}) {
      assert(!ctrl.handleKey(deadEv));
    }
    // ALL 32 ASCII punctuation marks pass through untouched in English mode.
    for (const char* ch : {"!", "\"", "#", "$", "%", "&", "'", "(", ")", "*", "+", ",", "-", ".", "/", ":",
                           ";", "<", "=", ">", "?", "@", "[", "\\", "]", "^", "_", "`", "{", "|", "}", "~"}) {
      assert(!ctrl.handleKey(GermanKey(ch)));
    }
    ctrl.toggleMode();
    assert(!ctrl.englishMode());

    // 2.8 Japanese modes (Romaji=1, Zhuyin=2, JIS Kana=3): German punctuation + dead-key safety!
    {
      auto jaLm = std::make_shared<Lexicon>();
      jaLm->loadLanguageModel(miniJaPath.c_str());
      jaLm->setJapanese("");
      assert(jaLm->isDataModelLoaded());

      for (int jaMode : {1, 2, 3}) {
        MemorySettings jaSettings;
        jaSettings.set(Setting::kJapanese, jaMode);
        jaSettings.set(Setting::kEmojiList, 0);
        Environment jaEnv;
        jaEnv.lm = rawLm;
        jaEnv.japanese = jaLm;
        jaEnv.settings = &jaSettings;
        FakeClient jaClient;
        Controller jaCtrl(jaEnv, jaClient);
        assert(jaCtrl.setJapaneseMode(true));

        // Dead ` and dead ^ MUST stay dead keys in ALL Japanese modes (never type ろ/ぉ in JIS Kana or k^ in Romaji!)
        assert(!jaCtrl.handleKey(GermanKey("`")) && jaClient.marked.empty() && jaClient.committed.empty());
        assert(!jaCtrl.handleKey(GermanKey("^")) && jaClient.marked.empty() && jaClient.committed.empty());
        assert(!jaCtrl.handleKey(GermanKey("´")) && jaClient.marked.empty() && jaClient.committed.empty());
        if (jaMode == 1) {
          assert(jaCtrl.handleKey(GermanKey("k")));
          assert(!jaCtrl.handleKey(GermanKey("^")));  // commits k, passes dead ^ to app (never inserts literal ^)
          assert(jaClient.committed == "k" && jaClient.marked.empty());
          jaClient.committed.clear();
        }
        // macOS dead ~ and Windows/Linux AltGr++ ~ produce 〜 in Romaji & Zhuyin; in JIS Kana (3) dead ~ stays dead!
        if (jaMode != 3) {
          assert(TypeSingleMarkGerman(jaCtrl, jaClient, GermanKey("~", false, true)) == "〜");
          assert(TypeSingleMarkGerman(jaCtrl, jaClient, GermanKey("~", false, false)) == "〜");
        } else {
          assert(!jaCtrl.handleKey(GermanKey("~", false, true)) && jaClient.marked.empty() && jaClient.committed.empty());
        }
        // Core German punctuation in Japanese Romaji mode:
        if (jaMode == 1) {
          for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
                   {",", "、"}, {".", "。"}, {"/", "・"}, {"[", "「"}, {"]", "」"}, {"{", "『"}, {"}", "』"},
                   {"(", "（"}, {")", "）"}, {"?", "？"}, {"!", "！"}, {":", "："}, {";", "；"}, {"<", "、"}, {">", "。"}}) {
            assert(TypeSingleMarkGerman(jaCtrl, jaClient, GermanKey(ch)) == expected);
          }
        }
      }
    }

    // 2.9 German non-ASCII keycaps (ä ö ü Ä Ö Ü ß ° § ² ³ € µ) both idle AND during active composition + Caps Lock!
    settings.set(Setting::kKeyboardLayout, 0);
    settings.set(Setting::kControlPunctuation, 0);
    for (const char* ch : {"ä", "ö", "ü", "Ä", "Ö", "Ü", "ß", "°", "§", "²", "³", "€", "µ"}) {
      EscapeAll(ctrl, client);
      assert(!ctrl.handleKey(GermanKey(ch)));
      // During active composition, non-ASCII German characters insert literally and Backspace removes them cleanly.
      for (char c : std::string("ji3")) assert(ctrl.handleKey(GermanKey(std::string_view(&c, 1))));
      assert(client.marked == "我");
      assert(ctrl.handleKey(GermanKey(ch)) && client.marked == std::string("我") + ch);
      assert(ctrl.handleKey(Special(Key::kBackspace)) && client.marked == "我");
      EscapeAll(ctrl, client);
    }

    // Caps Lock + German Ü in Pinyin: l + CapsLock(Ü) + 4 matches US lv4!
    settings.set(Setting::kKeyboardLayout, 5);
    EscapeAll(ctrl, client);
    client.committed.clear();
    assert(ctrl.handleKey(GermanKey("l")));
    KeyEvent capsUmlaut = GermanKey("Ü");
    capsUmlaut.shift = false;
    capsUmlaut.capsLock = true;
    assert(ctrl.handleKey(capsUmlaut));
    assert(ctrl.handleKey(GermanKey("4")));
    assert(ctrl.handleKey(Special(Key::kSpace)));
    const std::string deCapsUmlaut = client.committed;
    const std::string usLv4 = TypeSentenceUs(ctrl, client, "lv4", /*romanized=*/true);
    assert(!deCapsUmlaut.empty() && deCapsUmlaut == usLv4);

    // Caps Lock + Ä/Ö/Ü in English mode (kCapsLockToggle=1) AND FieldKind::kLatin AND kPassword!
    settings.set(Setting::kCapsLockToggle, 1);
    ctrl.toggleMode();
    assert(ctrl.englishMode());
    for (const auto& [upper, lower] : std::vector<std::pair<std::string, std::string>>{
             {"Ä", "ä"}, {"Ö", "ö"}, {"Ü", "ü"}}) {
      client.committed.clear();
      KeyEvent ev = GermanKey(upper);
      ev.shift = false;
      ev.capsLock = true;
      assert(ctrl.handleKey(ev) && client.committed == lower);
    }
    ctrl.toggleMode();
    ctrl.setFieldKind(FieldKind::kLatin);
    for (const auto& [upper, lower] : std::vector<std::pair<std::string, std::string>>{
             {"Ä", "ä"}, {"Ö", "ö"}, {"Ü", "ü"}}) {
      client.committed.clear();
      KeyEvent ev = GermanKey(upper);
      ev.shift = false;
      ev.capsLock = true;
      assert(ctrl.handleKey(ev) && client.committed == lower);
    }
    assert(!ctrl.handleKey(GermanKey("@")) && !ctrl.handleKey(GermanKey("ß")));
    ctrl.setFieldKind(FieldKind::kPassword);
    for (const char* ch : {"P", "@", "ß", "Ü", "`", "^", "[", "]", "<", ">"}) {
      assert(!ctrl.handleKey(GermanKey(ch)));
    }
    ctrl.setFieldKind(FieldKind::kNormal);
    settings.remove(Setting::kCapsLockToggle);

    // 2.10 End-to-end mixed Chinese sentence with embedded punctuation on German QWERTZ (exact full-string check!).
    settings.set(Setting::kKeyboardLayout, 0);
    settings.set(Setting::kControlPunctuation, 0);
    EscapeAll(ctrl, client);
    client.committed.clear();
    // 「今天天氣很好，我們去散步吧！」 (今 rup , 天 wu0 , 天 wu0 , 氣 fu4, 很 cp3, 好 cl3, ， <, 我 ji3, 們 ap7, 去 fm4, 散 n04, 步 1j4, 吧 187, ！ !, 」 ])
    assert(ctrl.handleKey(GermanKey("[")));
    for (char c : std::string("rup wu0 wu0 fu4cp3cl3")) assert(ctrl.handleKey(GermanKey(std::string_view(&c, 1))));
    assert(ctrl.handleKey(GermanKey("<")));
    for (char c : std::string("ji3ap7fm4n041j4187")) assert(ctrl.handleKey(GermanKey(std::string_view(&c, 1))));
    assert(ctrl.handleKey(GermanKey("!")));
    assert(ctrl.handleKey(GermanKey("]")));
    assert(ctrl.handleKey(Special(Key::kReturn)));
    if (client.committed != "「今天天氣很好，我們去散步吧！」") {
      std::fprintf(stderr, "Mixed punctuation sentence mismatch: got='%s'\n", client.committed.c_str());
    }
    assert(client.committed == "「今天天氣很好，我們去散步吧！」");

    // 2.11 TypingStats ISO German QWERTZ legend check (shape=1 ISO, legends=2 German QWERTZ).
    assert(TypingStats::legend(41, 1, 2) == "^");
    assert(TypingStats::legend(12, 1, 2) == "ß");
    assert(TypingStats::legend(13, 1, 2) == "´");
    assert(TypingStats::legend(21, 1, 2) == "Z");
    assert(TypingStats::legend(26, 1, 2) == "Ü");
    assert(TypingStats::legend(27, 1, 2) == "+");
    assert(TypingStats::legend(39, 1, 2) == "Ö");
    assert(TypingStats::legend(40, 1, 2) == "Ä");
    assert(TypingStats::legend(43, 1, 2) == "#");
    assert(TypingStats::legend(86, 1, 2) == "<");
    assert(TypingStats::legend(44, 1, 2) == "Y");
    assert(TypingStats::legend(53, 1, 2) == "-");

    std::filesystem::remove(phrasesPath);
    std::printf("German QWERTZ full punctuation & keycap suite passed\n");
  }

  std::filesystem::remove(mergedData);
  std::filesystem::remove(miniJaPath);
  std::printf("GermanKeyboardTest passed\n");
  return 0;
}
