// GTK and Qt share page placement and the rules for disabling incompatible controls.
#undef NDEBUG
#include <cassert>
#include <cstring>
#include <map>
#include <string>
#include "Rows.h"
#include "common/SettingsSearch.h"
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
        {"ProofPreview", "關閉"}, {"Appearance", "模糊"}, {"SpeechEnglish", "Qwen3-ASR"},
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
    assert(report.find("SpeechEnglish: Qwen3-ASR") != std::string::npos);
#else
    assert(report.find("SpeechEnglish:") == std::string::npos);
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
  assert(!BothSpeechModels());  // the per-mode choice only once there are two to choose between
  auto both = StartModels("2026-12-11", qwen.downloaded());
  for (auto name : qwen.files) std::ofstream(both.path / name) << "test";
  assert(both.finish());
  both = {};
  assert(BothSpeechModels());
  assert(RemoveAddOn(qwen) && !BothSpeechModels());
  assert(InstalledAddOnText(speech) == "已下載 2026-12-11");
  assert(RemoveAddOn(speech));
  assert(!CanRemoveAddOn(speech) && !std::filesystem::exists(folder));
  assert(DownloadAction(&speech) == "下載");
  ProjectKey::TypingStats sample((UserData() / "typing-stats.txt").string());
  sample.press(30, 0, 20261214);
  sample.flush(true);
  assert(TypingReport().view.totals[0] == "1");
  assert(TypingReport(true).message.starts_with("尚無統計") && !std::filesystem::exists(UserData() / "typing-stats.txt"));
  // 一併刪除資料 leaves nothing learned, and keeps the downloads.
  std::filesystem::create_directories(UserData() / "models");
  for (auto name : ProjectKey::LearningFile::kLearningFiles) std::ofstream(UserData() / name) << "test";
  assert(RemoveUserData());
  for (const auto& entry : std::filesystem::directory_iterator(UserData())) assert(entry.path().extension() != ".txt");
  assert(std::filesystem::exists(UserData() / "models"));
  {
    const auto tokenPath = UserData() / kClearAllTokenFile;
    std::string token = WriteClearAllToken();
    assert(IsLowerHexToken(token) && std::filesystem::exists(tokenPath));
    assert(!ConsumeClearAllToken("") && !ConsumeClearAllToken(std::string(kClearAllTokenHexLen, '0')));
    assert(std::filesystem::exists(tokenPath));
    assert(ConsumeClearAllToken(token));
    assert(!std::filesystem::exists(tokenPath));
    assert(!ConsumeClearAllToken(token));
    token = WriteClearAllToken();
    DiscardClearAllToken();
    assert(!std::filesystem::exists(tokenPath) && !ConsumeClearAllToken(token));
    const auto target = UserData() / "target";
    {
      std::ofstream(target) << std::string(kClearAllTokenHexLen, 'a');
    }
    ::chmod(target.c_str(), 0600);
    std::filesystem::create_symlink(target, tokenPath);
    assert(!ConsumeClearAllToken(std::string(kClearAllTokenHexLen, 'a')));
    std::filesystem::remove(tokenPath);
    std::filesystem::remove(target);
  }
  {
    // Format v2 (PKSM0003) uses modelsv2- (not starting with models-) so older installs never pull unreadable weights.
    const std::vector<ModelsFile> req = {
        {"data.txt", "sha256:aaa", "https://example.com/data.txt", 1},
        {"bigram.bin", "sha256:bbb", "https://example.com/bigram.bin", 1},
        {"chars.bin", "sha256:ccc", "https://example.com/chars.bin", 1},
    };
    const std::vector<ModelsRelease> legacyOnly = {
        {"models-2099-12-29", false, req},
        {"models-v2-2099-12-29", false, req},
    };
    assert(FindNewerModels(legacyOnly).date.empty());
    const std::vector<ModelsRelease> mixed = {
        {"models-2099-12-29", false, req},
        {"models-v2-2099-12-29", false, req},
        {"modelsv2-2099-12-28", false, req},
    };
    assert(FindNewerModels(mixed).date == "2099-12-28");
    // NewestDownload must ignore non-YYYY-MM-DD folders (recovers installs with stale non-date names).
    const auto badDir = UserData() / "models" / "v2-2026-12-28";
    std::filesystem::create_directories(badDir);
    std::ofstream(badDir / "models-version.txt") << "v2-2026-12-28\n";
    assert(ProjectKey::NewestDownload(UserData() / "models").empty());
    std::filesystem::remove_all(badDir);
  }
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
    return ShowRow(*rows.at(key), readLanguage);
  };
  auto detail = [&](const char* key) {
    return std::string(RowDetail(*rows.at(key), readLanguage));
  };
  assert(!visible("JapaneseTraditional") && !visible("JapanesePrivate"));
  config["Japanese"] = "羅馬字";
  assert(visible("JapaneseTraditional") && visible("JapanesePrivate"));
  config["Japanese"] = "關閉";
  assert(!visible("CapsLockToggle") && !visible("EnglishPhraseFirst"));
#ifdef PROJECTKEY_ADVANCED_MODEL
  assert(!visible("AutomaticSpeech") && !visible("SpeechChinese") && !visible("SpeechEnglish") && !visible("SpeechJapanese"));
#endif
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
  assert(enabled("ZhuyinToEnglish") && detail("ZhuyinToEnglish") == rows.at("ZhuyinToEnglish")->detail);
  config["MixedInput"] = "True";
  assert(!enabled("ZhuyinToEnglish"));
  assert(detail("ZhuyinToEnglish") == kMixedInputDisablesTabDetail);
  assert(visible("EnglishPhraseFirst") && enabled("EnglishPhraseFirst"));
  assert(sections.at("ZhuyinReconversion") == "注音" && enabled("ZhuyinReconversion"));
  config["BoBan"] = "True";
  assert(!enabled("MixedInput") && !enabled("ZhuyinReconversion"));
  assert(enabled("ZhuyinToEnglish") && detail("ZhuyinToEnglish") == rows.at("ZhuyinToEnglish")->detail);
  config.erase("BoBan");
  config.erase("MixedInput");
  // 自訂選字鍵 (#56): its field only with 自訂 chosen, and nine different letters or digits.
  assert(!enabled(kCustomSelectionKeys));
  config["SelectionKeys"] = "自訂";
  assert(enabled(kCustomSelectionKeys));
  assert(SelectionKeysError("qwertasdf").empty() && SelectionKeysError("QWERTasdf").empty());
  assert(SelectionKeysError("asdfqwea") == "a 重複" && SelectionKeysError("Asdfqwera") == "a 重複");
  assert(SelectionKeysError("asdf;ghjk") == "只能用英文字母和數字" && SelectionKeysError("asdf") == "需要 9 個鍵，目前 4 個");
  // 自訂標點寬度: only with 自訂 chosen.
  assert(!visible("HalfWidthMarks") && enabled("HalfWidthPunctuation"));
  config["HalfWidthPunctuation"] = "半形";
  assert(!visible("HalfWidthMarks"));
  config["HalfWidthPunctuation"] = "自訂";
  assert(visible("HalfWidthMarks") && enabled("HalfWidthMarks"));
  assert((kMarkGroups[0].bits() | kMarkGroups[1].bits()) == (1 << std::size(kWidthMarks)) - 1 &&
         kMarkGroups[1].bits() == kDefaultHalfWidthMarks);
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
                   "KeypadPicks", "NextDoubtful"}) {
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
  assert(!enabled("InputWindowScale"));
  config["InputWindow"] = "True";
  assert(!enabled("ProofPreview") && !enabled("ChoosingProof") && enabled("InputWindowScale"));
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

  // Welcome direction presets, config round-trip, dynamic try-typing hints, and post-update digest.
  {
    WelcomeDirection d;
    assert(MatchWelcomePreset(d) == 0);
    assert(WelcomeDirectionSummary(d) == "繁體中文 · 大千 · 整句選字 · 橫式");
    assert(WelcomeDirectionSummary(d, [](const char* s) { return std::string("[") + s + "]"; }) == "[繁體中文] · [大千] · [整句選字] · [橫式]");
    auto hints = WelcomeTryHints(d);
    assert(hints.size() == 3 && hints[0].key == "Space" && hints[0].label == "選字");

    ApplyWelcomePreset(d, 1);  // ㄅ半
    assert(MatchWelcomePreset(d) == 1 && d.boBan && !d.mixedInput);
    assert(WelcomeTryHints(d)[0].key == "↑↓" && WelcomeTryHints(d)[1].label == "翻頁");

    ApplyWelcomePreset(d, 2);  // 拼音／雙拼
    assert(MatchWelcomePreset(d) == 2 && d.simplified && !d.traditional && d.digitPicks);
    assert(WelcomeTryHints(d)[0].key == "1–9" && WelcomeTryHints(d)[1].label == "確認詞彙");
    auto pairs = WelcomeConfigUpdates(d);
    std::map<std::string, std::string> written(pairs.begin(), pairs.end());
    assert(written.at("Simplified") == "True" && written.at("TraditionalChinese") == "False");
    assert(written.at("KeyboardLayout") == "漢語拼音" && written.at("SimplifiedKeyboardLayout") == "與繁體相同");
    WelcomeDirection loaded = DirectionFromConfig([&](const char* k) { return written.count(k) ? written[k] : std::string(); });
    assert(MatchWelcomePreset(loaded) == 2);

    ApplyWelcomePreset(d, 3);  // 中・英・日多語
    d.switchKey = 1;           // Caps Lock
    d.vertical = true;
    assert(MatchWelcomePreset(d) == 3);
    assert(WelcomeTryHints(d).back().key == "Caps Lock" && WelcomeTryHints(d).back().label == "切換 中／英／日");
    assert(WelcomeDirectionSummary(d).find("直式") != std::string::npos);

    // WelcomeState persistence and ShouldShowWhatsNew rules.
    char stateTmp[] = "/tmp/projectkey-welcome-XXXXXX";
    assert(mkdtemp(stateTmp) && setenv("XDG_DATA_HOME", stateTmp, 1) == 0);
    WelcomeState ws = ReadWelcomeState();
    assert(ws.lastSeenVersion.empty() && ws.showWhatsNewOnUpdate);
    assert(!ShouldShowWhatsNew(ws, "0.21.2", false));  // fresh install -> Welcome Window
    assert(ShouldShowWhatsNew(ws, "0.21.2", true));    // existing user upgrading -> What's New
    ws.lastSeenVersion = "0.21.1";
    assert(WriteWelcomeState(ws));
    WelcomeState ws2 = ReadWelcomeState();
    assert(ws2.lastSeenVersion == "0.21.1" && ws2.showWhatsNewOnUpdate);
    assert(ShouldShowWhatsNew(ws2, "0.21.2", true));
    assert(!ShouldShowWhatsNew(ws2, "0.21.1", true));
    ws2.showWhatsNewOnUpdate = false;
    assert(WriteWelcomeState(ws2));
    assert(!ShouldShowWhatsNew(ReadWelcomeState(), "0.22.0", true));
    std::filesystem::remove_all(stateTmp);

    // WhatsNewDigest: multi-version aggregation + platform filtering + issue-line skipping.
    std::vector<ChangelogRelease> sample = {
        {.version = "0.21.2", .date = "2026-12-22", .summary = "改善選字與修正問題", .url = "https://example.com/212",
         .sections = {
             {.title = "功能改善", .items = {"句尾選字 — 可直接替換最後一個字", "#93 · #95"}},
             {.title = "問題修正", .items = {"Linux｜候選窗留白 — 修正上方空白", "macOS｜系統設定 — 修正快取"}},
         }},
        {.version = "0.21.1", .date = "2026-12-21", .summary = "共用詞庫", .url = "https://example.com/211",
         .sections = {
             {.title = "新增功能", .items = {"共用個人詞庫 — 注音與拼音共用"}},
         }},
    };
    WhatsNewDigest single = BuildWhatsNewDigest(sample, "0.21.1", "0.21.2", "Linux");
    assert(single.releaseCount == 1 && single.versionBadge == "v0.21.2" && single.fromVersion == "v0.21.1");
    assert(single.totalItemCount == 3 && single.localItemCount == 2);
    assert(single.highlights.size() == 2 && single.highlights[0].title == "句尾選字");

    WhatsNewDigest multi = BuildWhatsNewDigest(sample, "0.20.0", "0.21.2", "Linux");
    assert(multi.releaseCount == 2 && multi.versionBadge == "v0.20.0 → v0.21.2");
    assert(multi.highlights.size() == 3);

    WhatsNewDigest firstSeen = BuildWhatsNewDigest(sample, "", "0.21.2", "Linux");
    assert(firstSeen.releaseCount == 1 && firstSeen.versionBadge == "v0.21.2");
  }
  {
    // The settings search, over this window's own rows.
    std::string list;
    std::vector<std::string> titles;
    for (const Group& group : Groups()) {
      for (const Row& row : group.rows) {
        if (row.kind == Row::kHeading) continue;
        titles.push_back(row.title);
        // Broken within, as 切換提示色's in the GTK window: still one setting.
        list += ProjectKey::SettingLine({row.title, group.title, std::string(row.detail ? row.detail : "") + "\n" + OptionNames(row),
                                         row.methods ? LayoutNames(row) : ""});
      }
    }
    auto find = [&](const char* query) {
      std::vector<std::string> found;
      for (size_t line : ProjectKey::FindSettings(query, list)) found.push_back(titles.at(line));
      return found;
    };
    auto first = [&](const char* query, const char* title) {
      auto found = find(query);
      if (!found.empty() && found[0] == title) return;
      fprintf(stderr, "%s: %s, not %s\n", query, found.empty() ? "nothing" : found[0].c_str(), title);
      assert(false);
    };
    // As typed: the title itself before one that has it, before a detail.
    first("選字鍵", "選字鍵");
    first("  ｆｕｌｌ　WIDTH ", "Shift+Space 切換全形");  // width, case, spacing
    first("shift space", "Shift+Space 切換全形");
    first("深色", "外觀");  // an option
    first("石墨", "主題色");
    first("許氏", "輸入方式");
    first("鍵盤排列", "輸入方式");
    // Any interface language, whichever shows, and so also what the others call it.
    first("选字键", "選字鍵");
    first("dark", "外觀");
    first("模糊音", "近似音");
    first("全型", "Shift+Space 切換全形");
    first("カンジ", "日文自訂詞");  // か-ん-じ in its detail
    // Loosely: left out, wrong, swapped.
    first("選鍵", "選字鍵");
    first("選自鍵", "選字鍵");
    first("近音", "近似音");
    first("單按 shfit", "單按 Shift 切換語言");
    first("candidte layout", "候選字排列");
    // What each region calls it (SettingsSearchTerms.h), and the way it is asked.
    first("字典", "自訂詞");
    first("皮膚", "外觀");
    first("皮肤设置", "外觀");
    first("候选词个数", "每列欄數");
    first("词典", "自訂詞");
    first("how to change the theme", "主題色");
    first("dark mode", "外觀");
    first("turn off emojis", "表情符號表");
    first("user dictionary", "自訂詞");
    first("ダークモード", "外觀");
    first("単語登録", "自訂詞");
    first("候補の色", "主題色");
    // A setting renamed leaves its terms behind.
    for (const auto& term : ProjectKey::SettingsSearch::kTerms) {
      auto name = ProjectKey::SettingsSearch::Fold(term.title).text;
      bool named = std::any_of(std::begin(Interface::messages), std::end(Interface::messages), [&](const auto& message) {
        return ProjectKey::SettingsSearch::Fold(message[0]).text.find(name) != name.npos;
      });
      if (!named) fprintf(stderr, "no setting is called %s\n", term.title);
      assert(named);
    }
    // Every word has to match, and a loose match shows only where nothing has the words as typed.
    assert(find("深色 注音二式").empty());
    for (const std::string& title : find("選字鍵")) assert(title.find("選字鍵") != std::string::npos);
    // Nothing to look for, or nothing like it.
    for (const char* query : {"", " ／ ", "藍牙", "zzzz"}) assert(find(query).empty());
  }
  // RecordedKey: reject bare Shift+letter including German non-ASCII keysyms, allow Shift+ASCII symbol (~).
  assert(RecordedKey(true, "Odiaeresis", false, false, true, false, false, false, true).empty());
  assert(RecordedKey(true, "Adiaeresis", false, false, true, false, false, false, true).empty());
  assert(RecordedKey(true, "Udiaeresis", false, false, true, false, false, false, true).empty());
  assert(RecordedKey(true, "ssharp", false, false, true, false, false, false, true).empty());
  assert(RecordedKey(true, "A", false, false, true, false, false, false, true).empty());
  assert(RecordedKey(true, "asciitilde", false, false, true, false, false, false, true) == "asciitilde");
  assert(RecordedKey(true, "Odiaeresis", false, false, true, true, false, false, true) == "Control+Odiaeresis");
}
