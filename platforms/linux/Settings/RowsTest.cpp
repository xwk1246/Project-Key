// GTK and Qt share page placement and the rules for disabling incompatible controls.
#undef NDEBUG
#include <cassert>
#include <cstring>
#include <map>
#include <string>
#include "Rows.h"
#include "Diagnostics.h"

using namespace ProjectKey::SettingsRows;

int main() {
  // Use a private data directory. Checking or retrying must leave partial files intact.
  char temp[] = "/tmp/projectkey-rows-XXXXXX";
  assert(mkdtemp(temp) && setenv("XDG_DATA_HOME", temp, 1) == 0);
  {
    // 麥克風: 跟隨系統 saves nothing; a saved microphone stays chosen while it is unplugged.
    Row listed{Row::kMicrophone, "Microphone", "麥克風", nullptr, {}, {}, "Dictation"};
    const Row& plugged = MicrophoneChoice(listed, {"USB Mic", "Built-in"}, "Built-in");
    assert(plugged.kind == Row::kChoice && !strcmp(plugged.key, "Microphone") && !strcmp(plugged.enabledWith, "Dictation"));
    assert(plugged.values.size() == 3 && !*plugged.values[0] && !strcmp(plugged.values[2], "Built-in"));
    assert(!strcmp(plugged.shown[0], "跟隨系統") && !strcmp(plugged.shown[1], "USB Mic"));
    const Row& unplugged = MicrophoneChoice(listed, {"Built-in"}, "USB Mic");
    assert(unplugged.values.size() == 3 && !strcmp(unplugged.values[2], "USB Mic"));
    assert(MicrophoneChoice(listed, {}, "").values.size() == 1);
    assert(!strcmp(plugged.values[1], "USB Mic"));  // still valid after the later rows were made
  }
  {
    assert(setenv("XDG_CURRENT_DESKTOP", "/home/PRIVATE", 1) == 0);
    assert(setenv("XDG_SESSION_TYPE", "wayland", 1) == 0);
    std::map<std::string, std::string> config = {
        {"Abbreviated", "True"}, {"OmitTones", "False"}, {"KeyboardLayout", "大千"},
        {"SelectionKeys", "自訂"}, {"CustomSelectionKeys", "PRIVATE"}, {"TypingStats", "True"},
        {"ProofPreview", "關閉"}, {"Appearance", "模糊"}, {"SpeechModel", "Qwen3-ASR"},
        {"FuzzySounds", "True\nPRIVATE"}, {"Japanese", "PRIVATE"}, {"SimplifiedKeyboardLayout", "/home/PRIVATE"}};
    auto lookup = [&](const char* key) {
      assert(std::string(key) != "CustomSelectionKeys" && std::string(key) != "TypingStats");
      return config[key];
    };
    auto report = Diagnostics(true, true, lookup);
    for (auto expected : {"Framework: Fcitx5 / GTK", "Desktop: unknown", "Session: wayland", "Abbreviated: true",
                          "OmitTones: false", "KeyboardLayout: 大千", "SelectionKeys: 自訂", "ProofPreview: 關閉",
                          "Appearance: 模糊", "FuzzySounds: unknown", "Japanese: unknown",
                          "SimplifiedKeyboardLayout: unknown", "BlackBearInstalled: false", "QwenInstalled: false"})
      assert(report.find(expected) != std::string::npos);
    for (auto secret : {"PRIVATE", "CustomSelectionKeys", "TypingStats", "StatsShape", "SwitchLife", "/home/"})
      assert(report.find(secret) == std::string::npos);
#ifdef PROJECTKEY_ADVANCED_MODEL
    assert(report.find("SpeechModel: Qwen3-ASR") != std::string::npos);
#else
    assert(report.find("SpeechModel:") == std::string::npos);
#endif
    assert(report == Diagnostics(true, true, lookup));
    config["Abbreviated"] = "False";
    auto qt = Diagnostics(false, true, lookup);
    assert(qt.find("Abbreviated: false") != std::string::npos);
    assert(qt.find("Framework: Fcitx5 / Qt") != std::string::npos);
    auto offline = Diagnostics(false, false, [](const char*) -> std::string { assert(false); return {}; });
    assert(offline.find("config unavailable") != std::string::npos && offline.find("Abbreviated") == std::string::npos);
  }
  // Existing entries can predate the editor (added directly from the candidate panel).
  for (std::string name : {"phrases.txt", "exclude-phrases.txt"}) {
    const auto file = MadeUserFile(name);
    auto read = [&]() {
      std::ifstream in(file, std::ios::binary);
      return std::string(std::istreambuf_iterator<char>(in), {});
    };
    const std::string header = read();
    assert(header.find("自動推算讀音") != std::string::npos);
    const std::string entries = "小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\r\n# 保留我的備註\r\n人工智慧";
    std::ofstream(file) << entries;
    auto crlf = [](std::string_view text) {
      std::string result;
      for (char c : text) {
        if (c == '\n') result += '\r';
        result += c;
      }
      return result;
    };
    assert(MadeUserFile(name) == file && read() == crlf(header) + entries);
    const std::string old = name == "phrases.txt"
        ? "# 每行一個詞：詞、空白、注音\n# 注音的音節以 - 連接，中間不留空白\n# 一聲不標；其他聲調寫在音節後，輕聲寫 ˙（ㄉㄜ˙）\n# 例：小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n"
        : "# 每行一個不要出現的詞：詞、空白、注音，格式同自訂詞\n# 選字時按 Delete 也會加到這裡\n";
    const std::string bom = "\xef\xbb\xbf";
    std::ofstream(file) << bom << crlf(old + "# 存檔後，下一次打字就會用到；# 開頭的行不會讀入\n") << entries;
    for (int i = 0; i < 2; ++i)
      assert(MadeUserFile(name) == file && read() == bom + crlf(header) + entries);
    std::ofstream(file) << old << "# 我的說明\n" << entries;
    assert(MadeUserFile(name) == file && read() == old + "# 我的說明\n" + entries);
  }
  const auto& speech = SpeechAddOn("blackbear");
  const auto folder = speech.downloaded();
  assert(InstalledAddOnText(speech) == "未下載");
  assert(DownloadAction(&speech) == "下載");
  std::filesystem::create_directories(folder / "invalid.partial");
  assert(!HasPartialDownload(speech));
  assert(!CanRemoveAddOn(speech));
  auto partial = StartModels("2026-12-11", folder);
  assert(partial.lock);
  assert(std::filesystem::exists(folder / "invalid.partial"));
  for (auto name : speech.files) std::ofstream(partial.path / name) << "test";
  assert(InstalledAddOnText(speech) == "下載未完成");
  assert(DownloadAction(&speech) == "重新下載");
  assert(AddOnRetry(speech).find("重試") != std::string::npos);
  assert(std::filesystem::exists(partial.path / "speech.gguf"));
  assert(!StartModels("2026-12-12", folder).lock);
  assert(!RemoveAddOn(speech));
  assert(partial.finish());
  partial = {};
  auto replacement = StartModels("2026-12-11", folder);
  assert(replacement.lock);
  std::filesystem::create_directory(replacement.path / "models-version.txt");
  assert(!replacement.finish());
  assert(std::filesystem::exists(folder / "2026-12-11/speech.gguf"));
  replacement.abandon();
  replacement = {};
  auto repair = StartModels("2026-12-11", folder);
  for (auto name : speech.files) std::ofstream(repair.path / name) << "replacement";
  assert(repair.finish());
  assert(std::filesystem::file_size(folder / "2026-12-11/speech.gguf") == 11);
  repair = {};
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  std::filesystem::create_directories(folder / "2026-12-12.partial");
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  assert(InstalledAddOnText(SpeechAddOn("speech")) == "未下載");
  const auto& qwen = SpeechAddOn("speech");
  assert(CanRemoveAddOn(speech) && !CanRemoveAddOn(qwen));
  auto interrupted = StartModels("2026-12-11", qwen.downloaded());
  assert(interrupted.lock);
  std::ofstream(interrupted.path / "speech.gguf") << "partial";
  interrupted = {};  // window closed mid-download
  assert(CanRemoveAddOn(qwen));
  assert(RemoveAddOn(qwen));
  assert(!CanRemoveAddOn(qwen) && !std::filesystem::exists(qwen.downloaded()));
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  assert(RemoveAddOn(speech));
  assert(!CanRemoveAddOn(speech) && !std::filesystem::exists(folder));
  assert(DownloadAction(&speech) == "下載");
  ProjectKey::TypingStats sample((UserData() / "typing-stats.txt").string());
  sample.press(30, 0, 20261214);
  sample.flush(true);
  assert(TypingReport().view.totals[0] == "1");
  assert(TypingReport(true).message.starts_with("尚無統計") && !std::filesystem::exists(UserData() / "typing-stats.txt"));
  std::filesystem::remove_all(temp);

  std::map<std::string, std::string> config = {
      {"TraditionalChinese", "True"}, {"Japanese", "關閉"}, {"KeyboardLayout", "大千"}, {"SimplifiedKeyboardLayout", "與繁體相同"}};
  std::map<std::string, const Row*> rows;
  std::map<std::string, std::string> pages;
  std::map<std::string, std::string> sections;
  std::vector<std::string> languages;
  std::vector<Row::Section> chineseGroups;
  for (const Group& group : Groups()) {
    if (languages.size() < 3) languages.emplace_back(group.title);
    std::string heading;
    for (const Row& row : group.rows) {
      if (row.kind == Row::kHeading) {
        heading = row.title;
        if (std::string(group.title) == kInputSettings) chineseGroups.push_back(row.section);
      }
      if (!*row.key) continue;
      if (group.title == std::string(kInputSettings)) sections[row.key] = heading;
      assert(rows.emplace(row.key, &row).second);
      pages[row.key] = group.title;
    }
  }
  assert((languages == std::vector<std::string>{"中文", "英文", "日文"}));
  assert((chineseGroups == std::vector<Row::Section>{Row::Section::Keyboards, Row::Section::Zhuyin,
                                                     Row::Section::Pinyin, Row::Section::Shared}));
  auto readLanguage = [&](const std::string& key) { return config[key]; };
  assert(TurnsOffLastLanguage("TraditionalChinese", "False", readLanguage));
  config["Simplified"] = "True";
  assert(!TurnsOffLastLanguage("TraditionalChinese", "False", readLanguage));
  config.erase("Simplified");
  auto enabled = [&](const char* key) {
    return RowEnabled(*rows.at(key), [&](const std::string& name) { return config[name]; });
  };
  auto visible = [&](const char* key) {
    return ShowInputSwitch(*rows.at(key), [&](const std::string& name) { return config[name]; });
  };
  assert(!visible("JapaneseTraditional") && !visible("JapanesePrivate"));
  config["Japanese"] = "羅馬字";
  assert(visible("JapaneseTraditional") && visible("JapanesePrivate"));
  config["Japanese"] = "關閉";
  assert(!visible("CapsLockToggle") && !visible("EnglishPhraseFirst"));
  assert(pages.at("ModePerApp") == "一般設定" && pages.at("Juche") == "一般設定");
  assert(pages.at("CapsLockToggle") == "英文" && pages.at("EnglishPhraseFirst") == "英文");
  assert(pages.at("RememberChoices") == kLearning);
  assert(sections.at("BoBan") == "注音" && sections.at("OmitTones") == "注音");
  assert(sections.at("DigitPicks") == "拼音與雙拼" && sections.at("ShuangpinKeys") == "拼音與雙拼");
  assert(pages.at("Japanese") == "日文" && pages.at("JapaneseTraditional") == "日文");
  assert(sections.at("KeyboardLayout") == "中文鍵盤" && sections.at("SimplifiedKeyboardLayout") == "中文鍵盤");
  assert(pages.at("TabSwitchesMode") == "快捷鍵");
  assert(pages.at("TypingStats") == "打字統計" && !enabled("SwitchLife"));
  assert(sections.at("MixedInput") == "中文共用" && enabled("MixedInput"));
  config["BoBan"] = "True";
  assert(!enabled("MixedInput"));
  config.erase("BoBan");
  // 自訂選字鍵 (#56): its field only with 自訂 chosen, and nine different letters or digits.
  assert(!enabled(kCustomSelectionKeys));
  config["SelectionKeys"] = "自訂";
  assert(enabled(kCustomSelectionKeys));
  assert(SelectionKeysError("qwertasdf").empty() && SelectionKeysError("QWERTasdf").empty());
  assert(SelectionKeysError("asdfqwea") == "a 重複" && SelectionKeysError("Asdfqwera") == "a 重複");
  assert(SelectionKeysError("asdf;ghjk") == "只能用英文字母和數字" && SelectionKeysError("asdf") == "需要 9 個鍵，目前 4 個");
  config["TypingStats"] = "True";
  assert(enabled("SwitchLife") && std::string(rows.at("SwitchLife")->values[3]) == "50000000");
  assert(pages.at("ShiftToggle") == "快捷鍵" && pages.at("EnglishMode") == "英文");
  assert(pages.at("CandidatePosition") == "組字與選字" && pages.at("TypingCandidates") == "外觀與顯示");
  assert(!enabled("TraditionalChinese") && !enabled("ShiftToggle") && !enabled("CapsLockToggle"));
  assert(!enabled("ModePerApp"));
  assert(pages.at("ShowWidthFill") == "外觀與顯示" && !enabled("ShowWidthFill"));
  config["FullWidthToggle"] = "True";
  assert(!enabled("ShowWidthFill") && !enabled("BadgeColor") && !enabled("ShowModeOnFocus"));
  config["ShowModeBadge"] = "True";
  assert(enabled("ShowWidthFill") && enabled("BadgeColor") && enabled("ShowModeOnFocus"));
  config["FullWidthToggle"] = "False";
  config["Japanese"] = "羅馬字";
  assert(enabled("ModePerApp"));
  assert(enabled("TraditionalChinese") && enabled("ShiftToggle") && !enabled("CapsLockToggle"));
  config["TraditionalChinese"] = "False";
  assert(!enabled("ShiftToggle") && !enabled("BoBan"));
  config["EnglishMode"] = "True";
  assert(enabled("ShiftToggle") && enabled("CapsLockToggle"));
  assert(!enabled("TabSwitchesMode"));
  config["ZhuyinToEnglish"] = "True";
  assert(enabled("TabSwitchesMode"));
  config["EnglishMode"] = "False";
  assert(!enabled("TabSwitchesMode"));
  config["EnglishMode"] = "True";
  config.erase("ZhuyinToEnglish");
  config["EnglishToZhuyin"] = "True";
  assert(enabled("TabSwitchesMode"));
  config.erase("EnglishToZhuyin");
  config["TraditionalChinese"] = "True";
  config["Japanese"] = "關閉";
  config["SimplifiedToggle"] = "True";
  assert(!enabled("SimplifiedKey"));
  config["Simplified"] = "True";
  assert(enabled("SimplifiedKey"));
  config["EnglishMode"] = "False";
  assert(enabled("ModePerApp"));

  config["OmitTones"] = "True";
  config["Abbreviated"] = "True";
  assert(!enabled("OmitTones"));
  config["Abbreviated"] = "False";
  assert(enabled("OmitTones") && config["OmitTones"] == "True");
  config["BoBan"] = "True";
  for (auto key : {"CandidatePosition", "SpaceAction", "ReturnAction", "AddWordCursor", "OmitTones", "Abbreviated", "TypingCandidates",
                   "KeypadPicks", "NextDoubtful", "AssociatedPhrases"}) {
    assert(!enabled(key));
  }
  assert(!enabled("CompositionLimit") && !enabled("DigitPicks"));
  config["SimplifiedKeyboardLayout"] = "漢語拼音";
  assert(enabled("CompositionLimit") && !enabled("DigitPicks"));
  assert(enabled("BoBan") && enabled("Abbreviated") && enabled("TypingCandidates") && !enabled("OmitTones"));
  config["BoBan"] = "False";
  assert(enabled("NextDoubtful") && enabled("ProofPreview") && enabled("ChoosingProof"));
  config["KeyboardLayout"] = "微軟雙拼";
  assert(!enabled("NextDoubtful") && !enabled("ProofPreview") && !enabled("ChoosingProof"));
  assert(!enabled("BoBan") && enabled("ReturnAction") && enabled("AddWordCursor"));
  config["InputWindow"] = "True";
  assert(!enabled("ProofPreview") && !enabled("ChoosingProof"));
  config["Vertical"] = "直式";
  assert(!enabled("RowWidth"));
  assert(!enabled("KeypadPicks"));
  config["TypingCandidates"] = "True";
  assert(enabled("DigitPicks") && enabled("CompositionLimit"));
  assert(enabled("KeypadPicks"));

  // The update page offers the newest published vX.Y.Z release, whichever window shows it.
  ReleaseManifest releases;
  const std::string notes = "## 繁體中文\n\n- 修正\n";
  AddRelease(releases, {.tag = "v99.0.0", .body = notes, .draft = true});
  AddRelease(releases, {.tag = "v98.0.0", .body = notes, .prerelease = true});
  AddRelease(releases, {.tag = "v97.0.0-beta.1", .body = notes});
  AddRelease(releases, {.tag = "v1.x", .body = notes});
  AddRelease(releases, {.tag = "v96.1.0", .htmlUrl = "page", .publishedAt = "2026-12-15T00:00:00Z", .body = notes, .installShUrl = "sh"});
  AddRelease(releases, {.tag = "v0.1.0", .body = "no notes"});
  assert(releases.latest == "96.1.0" && releases.htmlUrl == "page" && releases.installShUrl == "sh");
  assert(releases.releases.size() == 1 && releases.releases[0].date == "2026-12-15");
  assert(IsNewerThanInstalled(releases.latest) && !IsNewerThanInstalled("0.1.0") && !IsNewerThanInstalled(PROJECTKEY_VERSION));
  assert(SafeUpdateUrl("https://github.com/KoukeNeko/Project-Key/releases/download/v1.0.0/install.sh"));
  assert(!SafeUpdateUrl("https://evil.example/install.sh"));
  assert(ScriptUpdateCommand("https://github.com/KoukeNeko/Project-Key/releases/download/v1.0.0/install.sh", "").empty());
  assert(ScriptUpdateCommand("https://evil.example/install.sh", std::string(64, 'a')).empty());
  assert(!ScriptUpdateCommand("https://github.com/KoukeNeko/Project-Key/releases/download/v1.0.0/install.sh", "sha256:" + std::string(64, 'a')).empty());
}
