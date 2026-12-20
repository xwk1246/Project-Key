// Drives the Controller with key events against a fake client, covering what a
// user does: type a sentence, fix a doubtful word, commit.
// Usage: ControllerTest <path to data.txt>, with associated-phrases-v2.txt beside it
#undef NDEBUG
#include "SentenceModelFile.h"
#include "TestDirectory.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <exception>
#include <random>
#include <set>
#include <sstream>
#include <thread>
#include <tuple>
#include <vector>

#ifdef _WIN32
#include <crtdbg.h>
#include <stdlib.h>
#endif

#ifdef __linux__
#include <csignal>
#include <sys/resource.h>
#include "model/UserChoices.h"
#endif

#include "controller/Controller.h"
#include "engines/japanese/JapaneseComposer.h"
#include "Mandarin/Mandarin.h"
#include "controller/LearningStore.h"
#include "controller/Typing.h"
#include "model/LearningRecords.h"
#include "common/PhraseFile.h"
#include "common/Utf8.h"
#include "common/CaretTracker.h"
#include "common/InputMenu.h"
#include "model/EnglishWords.h"
#include "model/InputMacro.h"
#include "model/Models.h"
#include "common/PanelMetrics.h"
#include "common/TypingStats.h"
#include "common/PhraseFile.h"
#include "common/Update.h"
#include "DesktopKeyboard.h"

using namespace ProjectKey;

namespace {

class MemorySettings : public Settings {
 public:
  // Shift's punctuation, which the tests type, whatever the platform's default
  MemorySettings() { values_[Setting::kControlPunctuation] = 0; }
  std::optional<int> stored(Setting setting) const override {
    auto it = values_.find(setting);
    return it == values_.end() ? std::nullopt : std::optional<int>(it->second);
  }
  void set(Setting setting, int value) override { values_[setting] = value; }
  void remove(Setting setting) { values_.erase(setting); }
  std::string customSelectionKeys() const override { return customKeys; }
  std::string customKeys;

 private:
  std::map<Setting, int> values_;
};

std::string ReadFileText(const std::string& path) {
  return ReadWholeFile(path);
}

class FakeClient : public Client {
 public:
  std::string committed, marked;
  std::string typed, sentence;  // Composition's, for an app that draws the input itself
  uint32_t typedCaret = 0, panelCaret = 0;
  bool panelVisible = false;
  PanelContent panel;
  std::string indicator;
  uint32_t caret = 0, activeLength = 0;  // in the composition

  void insertText(const std::string& text) override {
    committed += text;
    marked.clear();
  }
  void setComposition(const Composition& composition) override {
    if (composition.replaceBefore) {
      auto before = ProjectKey::ToUtf16(committed);
      before.resize(before.size() - composition.replaceBefore);
      committed = ProjectKey::ToUtf8(before);
    }
    draws++;
    marked = composition.text;
    caret = composition.caret;
    panelCaret = composition.panelCaret();
    activeLength = composition.activeLength;
    typed = composition.typed;
    typedCaret = composition.typedCaret;
    sentence = composition.sentence;
  }
  int draws = 0;  // of the composition and the panel
  void showPanel(const PanelContent& content) override {
    draws++;
    panel = content;
    panelVisible = true;
  }
  void hidePanel() override { panelVisible = false; }
  std::optional<PanelContent> hint;  // the Tab hint's own window
  void showHint(const PanelContent& content) override { hint = content; }
  void hideHint() override { hint.reset(); }
  void showIndicator(const std::string& label) override { indicator = label; }
  void beep() override {}
  int textBeforeCaretCalls = 0;
  std::string textBeforeCaret() override {
    textBeforeCaretCalls++;
    return committed;
  }
  DictationView dictation;
  std::vector<DictationStep> steps;
  bool microphone = true;  // whether kRecord opens it
  void showDictation(const DictationView& view) override { dictation = view; }
  bool dictate(DictationStep step) override {
    steps.push_back(step);
    return step != DictationStep::kRecord || microphone;
  }
};

bool HasSuffix(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool Contains(const std::string& s, const std::string& part) {
  return s.find(part) != std::string::npos;
}

std::string Joined(const std::vector<std::string>& parts) {
  std::string out;
  for (const std::string& part : parts) out += part;
  return out;
}

KeyEvent Press(std::string characters, ProjectKey::Key key = ProjectKey::Key::kCharacter) {
  KeyEvent event;
  event.key = key;
  event.characters = std::move(characters);
  return event;
}

KeyEvent Special(ProjectKey::Key key) {
  return Press(key == ProjectKey::Key::kSpace ? " " : "", key);
}

KeyEvent Shifted(std::string characters) {
  KeyEvent event = Press(std::move(characters));
  event.shift = true;
  return event;
}

KeyEvent Caps(std::string characters, bool shift = false) {
  KeyEvent event = Press(std::move(characters));
  event.capsLock = true;
  event.shift = shift;
  return event;
}

void Type(Controller& controller, const std::string& keys) {
  for (char c : keys) {
    bool handled = controller.handleKey(c == ' ' ? Special(ProjectKey::Key::kSpace) : Press(std::string(1, c)));
    assert(handled);
  }
}

void TapShift(Controller& controller) {
  controller.handleShift(true);
  controller.handleShift(false);
}

void EscapeAll(Controller& controller, FakeClient& client) {
  while (!client.marked.empty()) controller.handleKey(Special(ProjectKey::Key::kEscape));
}

// About as wide as the candidate font: CJK takes a full em, ASCII half.
int Span(const std::string& candidate) {
  double width = 0;
  for (size_t i = 0; i < candidate.size(); i++) {
    unsigned char c = static_cast<unsigned char>(candidate[i]);
    if (c < 0x80) width += 0.5;
    else if ((c & 0xc0) != 0x80) width += 1;
  }
  return std::max(1, std::min(kMaxGridColumns, static_cast<int>((width + 1.5) / 2.4) + 1));
}

}  // namespace

int main(int argc, char** argv) {
  {
    CaretTracker tracker;
    tracker.edit("電", 1);
    tracker.resolve({100, 500, 20});
    tracker.edit("電腦", 2);
    assert(tracker.resolve({114, 500, 20}).x == 114);
    tracker.edit("電腦ㄧ", 3);
    assert(tracker.resolve({114, 500, 20}).x == 128);  // stale
    assert(tracker.resolve({86, 500, 20}).x == 128);   // jumped to start
    assert(tracker.resolve({130, 500, 20}).x == 130);  // layout caught up
    tracker.edit("電腦ㄧㄢ", 4);
    assert(tracker.resolve({}).x == 144);
    assert(tracker.resolve({22, 480, 20}).x == 22);  // wrap
    tracker.edit("電腦ㄧㄢ", 2);
    assert(tracker.resolve({114, 500, 20}).x == 114);  // navigation
    tracker.edit("電腦", 2);
    assert(tracker.resolve({90, 500, 20}).x == 90);  // deletion
    tracker.edit("電腦A", 3);
    assert(tracker.resolve({90, 500, 20}).x == 90);  // mixed width
    tracker = {};
    assert(tracker.resolve({-500, 400, 20}).x == -500);  // another screen
    // The host still reports the caret after ㄒㄧㄢ once they become 現.
    tracker = {};
    tracker.edit("我", 1);
    tracker.resolve({100, 500, 20});
    tracker.edit("我發", 2);
    assert(tracker.resolve({114, 500, 20}).x == 114);
    tracker.edit("我發現", 3);
    assert(tracker.resolve({156, 500, 20}).x == 128);
    assert(tracker.resolve({142, 500, 20}).x == 128);
    assert(tracker.resolve({129, 500, 20}).x == 129);
  }
  {
    using namespace std::chrono;
    auto choices = std::make_shared<UserChoices>();
    std::string path = (TestRoot() / "throttle.txt").string();
    steady_clock::time_point saved;
    std::optional<FileVersion> known;
    bool dirty = true;
    auto start = steady_clock::time_point{} + seconds(1);
    SaveLearning(choices, path, dirty, saved, false, known, start);
    assert(!dirty);
    dirty = true;
    SaveLearning(choices, path, dirty, saved, false, known, start + seconds(4));
    assert(dirty);
    SaveLearning(choices, path, dirty, saved, false, known, start + seconds(5));
    assert(!dirty);
    dirty = true;
    SaveLearning(choices, path, dirty, saved, true, known, start + seconds(6));
    assert(!dirty);
    dirty = true;
    known.reset();  // another file's
    SaveLearning(choices, TestRoot().string(), dirty, saved, true, known, start + seconds(7));
    assert(dirty);
    // A save that keeps both the time and the length still reads as a change.
    auto before = FileStamp(path);
    auto written = std::filesystem::last_write_time(path);
    std::string same = (std::ostringstream() << std::ifstream(path, std::ios::binary).rdbuf()).str();
    assert(SavePrivateFile(path, [&](std::ostream& out) { out << same; }));
    std::filesystem::last_write_time(path, written);
    assert(before && FileStamp(path) != before);
    assert(AppendLine(path, "longword\n"));
    assert(!RemoveLastLine(path, "word\n"));
    assert(RemoveLastLine(path, "longword\n"));
  }
  {
    // What the settings window deletes (LearningRecords) the input method reads again, over what it learned since.
    std::filesystem::path folder = TestRoot() / "learning";
    std::filesystem::create_directories(folder);
    Environment env;
    env.userModel = NewUserModel();
    env.userChoices = std::make_shared<UserChoices>();
    env.userChoicesPath = (folder / "choices.txt").string();
    env.personal = std::make_shared<PersonalModel>();
    env.personalPath = (folder / "personal.txt").string();
    env.userChoices->observe("", "", "ㄨㄟˊ-ㄐㄧ", "維基");
    env.userChoices->observe("", "", "ㄇㄤˊ-ㄘㄜˋ", "盲測");
    env.personal->learn("王小明說");
    env.userChoicesDirty = env.personalDirty = true;
    SaveUserChoices(env, true);
    SavePersonal(env, true);
    auto choices = LearningRecords::Choices(folder);
    assert(choices.size() == 2);
    auto typed = LearningRecords::TypedText(folder);
    assert(typed.size() == 5);  // ^^王 ^王小 王小明 小明說 明說^
    assert(std::any_of(typed.begin(), typed.end(), [](const auto& t) { return t.triple == "^^王" && t.text == "王" && t.start && !t.end; }));
    assert(std::any_of(typed.begin(), typed.end(), [](const auto& t) { return t.triple == "明說^" && t.text == "明說" && t.end; }));
    auto wiki = std::find_if(choices.begin(), choices.end(), [](const auto& c) { return c.word == "維基"; });
    assert(wiki != choices.end() && wiki->reading == "ㄨㄟˊ-ㄐㄧ" && !wiki->pinyin);
    assert(LearningRecords::ForgetChoices(folder, {*wiki}));
    assert(LearningRecords::ForgetTyped(folder, {"王小明"}));
    assert(LearningRecords::Report(folder).find("\"小明說\"") != std::string::npos);
    auto has = [&](const std::string& triple) {
      auto counts = env.personal->counts();
      return std::any_of(counts.begin(), counts.end(), [&](const auto& c) { return c.first == triple; });
    };
    env.personal->learn("你好");
    env.personalDirty = true;
    ReloadLearning(env);
    assert(env.userChoices->boost("", "", "ㄨㄟˊ-ㄐㄧ", "維基") == 0);
    assert(env.userChoices->boost("", "", "ㄇㄤˊ-ㄘㄜˋ", "盲測") > 0);
    assert(!has("王小明") && has("小明說") && !has("^你好") && !env.personalDirty);
    // A save after another edit reads the file instead of writing over it; a save of its own is not read back.
    assert(LearningRecords::ForgetTyped(folder, {"小明說"}));
    env.personal->learn("再見");
    env.personalDirty = true;
    SavePersonal(env, true);
    assert(!has("小明說") && !has("^再見"));
    env.personal->learn("再見");
    env.personalDirty = true;
    SavePersonal(env, true);
    uint64_t version = env.personal->version();
    ReloadLearning(env);
    assert(env.personal->version() == version && has("^再見"));
    assert(LearningRecords::Clear(folder));
    ReloadLearning(env);
    assert(env.userChoices->empty() && env.personal->empty() && LearningRecords::Choices(folder).empty());
  }
#ifdef __linux__
  // Force the buffered write to fail on close without filling a real disk.
  {
    auto directory = (TestRoot() / "choices").string();
    std::filesystem::create_directory(directory);
    std::string path = std::string(directory) + "/choices.txt";
    std::ofstream(path) << "original";
    UserChoices choices;
    choices.observe("", "", "test", "測試");
    assert(!choices.empty());
    struct rlimit limit;
    assert(getrlimit(RLIMIT_FSIZE, &limit) == 0);
    auto handler = std::signal(SIGXFSZ, SIG_IGN);
    struct rlimit tiny{1, limit.rlim_max};
    assert(setrlimit(RLIMIT_FSIZE, &tiny) == 0);
    assert(!choices.save(path));
    assert(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    std::signal(SIGXFSZ, handler);
    assert(ReadFileText(path) == "original");
    assert(choices.save(path));
    std::filesystem::remove_all(directory);
  }
#endif
#ifdef _WIN32
  // Without this a failed assert aborts silently, leaving CI nothing to show.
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
  // UTF-16 positions to UTF-8 bytes: ASCII 1 byte, 國 3 bytes, an emoji 4 bytes and 2 units.
  const std::string mixed = "a國😀b";
  assert(Utf8Bytes(mixed, 0) == 0 && Utf8Bytes(mixed, 1) == 1 && Utf8Bytes(mixed, 2) == 4);
  assert(Utf8Bytes(mixed, 4) == 8 && Utf8Bytes(mixed, 5) == 9 && Utf8Bytes(mixed, 99) == mixed.size());
  assert(Utf8Bytes(mixed, Utf16Length(mixed)) == mixed.size());

  // The input method menu: 簡體中文 only while it is offered, 更新到 only with a release, ticks as they are.
  auto titles = [](const std::vector<MenuItem>& items) {
    std::string joined;
    for (const MenuItem& item : items) joined += (item.checked ? "✓" : "") + item.title + "|";
    return joined;
  };
  assert(InputMenu(false, false, false, "", false).front().command == MenuCommand::kSettings);
  assert(titles(InputMenu(false, false, false, "", true)) == "全形||設定…|編輯自訂詞…|編輯排除詞…|");
  assert(titles(InputMenu(true, true, true, "1.2.3", true)) == "✓簡體中文|✓全形||更新到 1.2.3|設定…|編輯自訂詞…|編輯排除詞…|");
  const std::string keyboard = kOnScreenKeyboardInMenu ? "螢幕鍵盤|" : "";
  assert(titles(InputMenu(false, false, false, "", false, true, false)) ==
         keyboard + (kOnScreenKeyboardInMenu ? "|" : "") + "設定…|編輯自訂詞…|編輯排除詞…|");
  assert(titles(InputMenu(true, true, true, "1.2.3", true, true, true)) ==
         "✓簡體中文|✓全形|" + (kOnScreenKeyboardInMenu ? "✓" + keyboard : "") + "|更新到 1.2.3|設定…|編輯自訂詞…|編輯排除詞…|");

  // 語音模型 台灣黑熊 without it downloaded becomes the Qwen3-ASR downloaded, as an install from before 台灣黑熊 has.
  {
    MemorySettings speech;
    KeepQwen3ASR(speech, [](int) { return false; });
    KeepQwen3ASR(speech, [](int) { return true; });
    KeepQwen3ASR(speech, [](int model) { return model == 0; });
    assert(!speech.stored(Setting::kSpeechModel));
    KeepQwen3ASR(speech, [](int model) { return model == 1; });
    assert(speech.get(Setting::kSpeechModel) == 1);
  }

  MemorySettings settings;
  settings.set(Setting::kAbbreviated, 1);  // most of these tests type toneless syllables in a row
  Environment env;
  env.lm = std::make_shared<Lexicon>();
  env.lm->loadLanguageModel(argv[1]);
  assert(env.lm->isDataModelLoaded());
  env.lm->loadAssociatedPhrasesV2((std::filesystem::path(argv[1]).parent_path() / "associated-phrases-v2.txt").string().c_str());
  assert(env.lm->isAssociatedPhrasesV2Loaded());
  // Without the dates and times (InputMacro.h), which would lay out 今天's candidates by the day.
  env.lm->setMacroConverter(nullptr);
  env.userModel = ProjectKey::NewUserModel();
  env.settings = &settings;
  env.isEnglish = [](const std::string& text) { return text == "hello" || text == "hello world" || text == "ja"; };
  env.columnsSpannedBy = Span;
  FakeClient client;
  Controller controller(env, client);

  {
    namespace fs = std::filesystem;
    auto dir = TestRoot() / "typing-stats";
    auto file = dir / TypingStats::kFile;
    fs::remove(file);
    MemorySettings prefs;
    assert(!prefs.flag(Setting::kTypingStats) && prefs.get(Setting::kSwitchLife) == 50000000);
    Environment local = env;
    local.settings = &prefs;
    local.userPhrasesPath = (dir / "phrases.txt").string();
    FakeClient app;
    Controller input(local, app);
    auto back = Special(ProjectKey::Key::kBackspace);
    back.physicalKey = 14;
    input.handleKey(back);
    input.reset();
    assert(!local.typingStats && !fs::exists(file));
    prefs.set(Setting::kTypingStats, 1);
    prefs.set(Setting::kSwitchLife, 2);
    input.setPersonalEnabled(false);
    input.handleKey(back);
    input.reset();
    assert(!local.typingStats && !fs::exists(file));
    input.setPersonalEnabled(true);
    input.handleKey(back);
    input.handleKey(Special(ProjectKey::Key::kBackspace));  // no physical press
    assert(app.indicator.empty());
    input.handleKey(back);
    assert(Contains(app.indicator, "Backspace"));
    app.indicator.clear();
    input.handleKey(back);
    assert(app.indicator.empty());
    Type(input, "ji3");
    input.handleKey(Special(ProjectKey::Key::kReturn));
    input.deactivate();
    std::string snapshot = ReadFileText(file.string());
    assert(!app.committed.empty() && !Contains(snapshot, app.committed) && !Contains(snapshot, "ji3"));
    assert(Contains(TypingStats(file.string()).report(), R"("totals":["3","1","100.0%"])"));
    TypingStats loaded(file.string());
    assert(Contains(loaded.report(), "Backspace  3"));
    fs::remove(file);
    input.handleKey(back);
    input.reset();
    assert(Contains(TypingStats(file.string()).report(), "Backspace  1"));
    TypingStats counts((dir / "daily").string());
    for (int i = 1; i <= 8; ++i) {
      assert(counts.press(30, 0, 20260100 + i).empty());
      counts.press(36, 0, 20260100 + i);
      counts.press(57, 0, 20260100 + i);
      counts.commit(2, 20260100 + i);
    }
    auto view = counts.dashboard();
    assert(view.days.size() == 7 && view.days.front().date == "1/2" && view.days.back().date == "1/8");
    assert(view.left == 500 && view.hands[0][1] == "50.0%" && view.hands[0][2] == "50.0%");
    assert(view.totals[0] == "24" && view.totals[1] == "16");
    assert(view.rows[4][2].label == "Space" && view.rows[4][2].heat == 5);
    int selected = 0;
    for (auto& row : view.rows) {
      int width = 0;
      for (auto& key : row) {
        width += key.width;
        selected += key.selected;
      }
      assert(width == 60);
    }
    assert(selected == 1 && view.rows[2][1].selected);
    assert(view.rows[1].back().label == "\\" && view.rows[2].back().label == "Enter");
    auto de = counts.dashboard(1, 2);
    auto fr = counts.dashboard(1, 3);
    assert(de.rows[1][6].label == "Z" && de.rows[3][2].label == "Y");
    assert(fr.rows[1][1].label == "A" && fr.rows[2][1].label == "Q");
    assert(fr.rows[2][1].heat == view.rows[2][1].heat && fr.totals == view.totals);
    assert(counts.dashboard(0, 5).rows[2][1].label.empty());
    counts.press(86, 0, 20260108);
    counts.press(124, 0, 20260108);
    counts.press(89, 0, 20260108);
    counts.press(28, 0, 20260108);
    auto jp = counts.dashboard(2);
    assert(jp.rows[0][13].label == "¥" && jp.rows[3][11].label == "ろ");
    assert(jp.left == 421);  // 8 left, 8 + Enter + Yen + Ro right
    for (int shape : {1, 2}) for (auto& row : counts.dashboard(shape).rows) {
      int width = 0;
      for (auto& key : row) width += key.width;
      assert(width == 60);
    }
    counts.press(103, 0, 20260108);
    assert(Contains(counts.dashboard().other, "↑ 1"));
  }

  assert(settings.get(Setting::kProofPreview) == 2 && settings.get(Setting::kChoosingProof) == 2);
  // 我們把舊的程式重構成模組: the engine guesses 城市 and nothing is committed yet.
  Type(controller, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(client.committed.empty());
  assert(Contains(client.marked, "城市"));
  assert(!client.panelVisible || !client.panel.showsProof);

  // Space opens candidates on the doubtful 城市; 2 picks the second one, 程式.
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panelVisible && !client.panel.showsProof);
  assert(controller.handleKey(Press("2")));
  assert(Contains(client.marked, "的程式"));

  // Enter commits the sentence as shown.
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(Contains(client.committed, "的程式重") && client.marked.empty());

  // 選字鍵 asdfghjkl (#56): the letters label the row while choosing and s picks the second word.
  settings.set(Setting::kSelectionKeys, 1);
  Type(controller, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panel.labels == "asdfghjkl");
  std::string pickedWithS = controller.candidates()[1];
  assert(controller.handleKey(Press("s")) && Contains(client.marked, pickedWithS));
  EscapeAll(controller, client);
  // 自訂: the keys typed, in lowercase; keys that cannot pick (a repeated) leave the digits.
  settings.set(Setting::kSelectionKeys, 3);
  settings.customKeys = "QWERTasdf";
  Type(controller, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.panel.labels == "qwertasdf");
  pickedWithS = controller.candidates()[1];
  assert(controller.handleKey(Press("w")) && Contains(client.marked, pickedWithS));
  EscapeAll(controller, client);
  settings.customKeys = "qwertasda";
  Type(controller, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.panel.labels == "123456789");
  EscapeAll(controller, client);
  settings.remove(Setting::kSelectionKeys);

  // Enter commits what is shown, except the syllable still open without a tone, which
  // goes as its Zhuyin: a lone symbol (ㄏ after 我) as itself.
  size_t sent = client.committed.size();
  Type(controller, "ji3c");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.committed.substr(sent) == "我ㄏ");
  assert(client.marked.empty());
  // The lone symbol itself is offered by the first row (沒救ㄌ); picking it commits it.
  Type(controller, "x");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& lone = controller.candidates();
  auto symbol = std::find(lone.begin(), lone.end(), "ㄌ");
  assert(symbol != lone.end() && symbol - lone.begin() <= static_cast<long>(client.panel.rows[0].size()));
  controller.choose(static_cast<int>(symbol - lone.begin()));
  assert(HasSuffix(client.committed, "ㄌ") && client.marked.empty());
  // Whole syllables without tones: the ones a later key closed as their words, the open one as Zhuyin.
  Type(controller, "sucl");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(HasSuffix(client.committed, "你ㄏㄠ") && client.marked.empty());

  // The open syllable shows as its Zhuyin, the closed one before it as its word. The guess
  // (你好) is marked in the row without digits that holds the words there, alone: the proof
  // row joins it only as its setting says. Down opens all of them.
  Type(controller, "sucl");
  assert(client.marked == "你ㄏㄠ");
  const PanelContent& typing = client.panel;
  assert(client.panelVisible && !typing.showsProof && typing.segments[typing.activeSegment] == "你好");
  assert(typing.selectedRow == -1 && typing.rows.size() == 1 && !typing.rows[0].empty());
  assert(typing.selection >= 0 && typing.rows[0][typing.selection] == "你好");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.selectedRow == 0 && client.marked == "你好");
  EscapeAll(controller, client);
  // Hiding automatic candidates keeps inline composition, explicit selection and proof independent.
  settings.set(Setting::kTypingCandidates, 0);
  Type(controller, "sucl");
  assert(client.marked == "你ㄏㄠ" && !client.panelVisible);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panelVisible && client.panel.selectedRow == 0 && !client.panel.rows.empty());
  EscapeAll(controller, client);
  settings.set(Setting::kProofPreview, 0);
  Type(controller, "rup wu0 ");
  assert(client.panelVisible && client.panel.showsProof && client.panel.rows.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panel.selectedRow == 0 && !client.panel.rows.empty());
  EscapeAll(controller, client);
  settings.remove(Setting::kProofPreview);
  settings.remove(Setting::kTypingCandidates);

  // ㄅ半 waits for a tone, then numbered choices commit immediately, even with automatic previews off.
  {
    MemorySettings settings;
    Environment isolated;
    isolated.lm = env.lm;
    isolated.settings = &settings;
    isolated.userModel = ProjectKey::NewUserModel();
    isolated.columnsSpannedBy = Span;
    FakeClient client;
    Controller controller(isolated, client);
    settings.set(Setting::kOmitTones, 1);
    settings.set(Setting::kAbbreviated, 1);
    settings.set(Setting::kReturnAction, 1);
    settings.set(Setting::kBoBan, 1);
    settings.set(Setting::kTypingCandidates, 0);
    Type(controller, "su");
    assert(client.marked == "ㄋㄧ" && !client.panelVisible);
    Type(controller, "3");
    assert(client.panelVisible && client.panel.selectedRow == 0 && client.panel.rows[0].size() > 1);
    std::string beforeBoBan = client.committed;
    std::string pickedBoBan = client.panel.rows[0][1];
    Type(controller, "2");
    assert(client.committed == beforeBoBan + pickedBoBan && client.marked.empty() && !client.panelVisible);
    Type(controller, "wu0 ");
    assert(client.panelVisible && client.panel.selectedRow == 0);
    auto firstPage = client.panel.rows[0];
    Type(controller, " ");
    assert(client.panel.rows[0] != firstPage);
    pickedBoBan += client.panel.rows[0][0];
    Type(controller, "1");
    assert(client.committed == beforeBoBan + pickedBoBan && client.marked.empty());
    Type(controller, "su3");
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(client.marked.empty() && !client.panelVisible && client.committed == beforeBoBan + pickedBoBan);
    settings.set(Setting::kTypingCandidates, 1);
    Type(controller, "su3");
    assert(client.panelVisible && client.panel.selectedRow == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.marked.empty() && !client.panelVisible);

    // In ㄅ半, keypad selection still wins, but the host types other keypad characters.
    isolated.appTypesUnhandledKeys = true;
    for (auto key : {"0", "+", "1"}) {
      Type(controller, "su3");
      assert(client.panelVisible);
      assert(controller.handleKey(Special(Key::kRight)) && client.panel.selection == 1);
      auto event = Press(key);
      event.numpad = true;
      bool selects = key[0] == '1';
      auto expected = client.committed + client.panel.rows[0][selects ? 0 : 1];
      assert(controller.handleKey(event) == selects);
      assert(client.committed == expected && client.marked.empty() && !client.panelVisible);
    }
    isolated.appTypesUnhandledKeys = false;

    // The next syllable accepts the highlighted word and keeps its own first key.
    for (int vertical : {0, 1}) {
      settings.set(Setting::kVertical, vertical);
      Type(controller, "su3");
      auto before = client.committed;
      auto forward = Special(vertical ? Key::kDown : Key::kRight);
      auto backward = Special(vertical ? Key::kUp : Key::kLeft);
      assert(controller.handleKey(forward) && client.panel.selection == 1);
      assert(controller.handleKey(backward) && client.panel.selection == 0);
      assert(controller.handleKey(forward) && client.panel.selection == 1);
      auto selected = client.panel.rows[0][1];
      Type(controller, "c");
      assert(client.committed == before + selected && client.marked == "ㄏ" && !client.panelVisible);
      Type(controller, "l3");
      assert(client.panelVisible && client.panel.selection == 0);
      auto next = client.panel.rows[0][0];
      assert(controller.handleKey(Special(Key::kReturn)));
      assert(client.committed == before + selected + next && client.marked.empty());
    }
    auto before = client.committed;
    Type(controller, "su3");
    auto first = client.panel.rows[0][0];
    Type(controller, "cl3");
    assert(client.committed == before + first && client.panelVisible);
    assert(controller.handleKey(Special(Key::kEscape)) && client.committed == before + first);
  }
  // Per-app language, script and width are independent, even without a focus badge.
  {
    MemorySettings prefs;
    prefs.set(Setting::kModePerApp, 1);
    prefs.set(Setting::kJapanese, 1);
    prefs.set(Setting::kSimplified, 1);
    prefs.set(Setting::kTraditional, 1);
    prefs.set(Setting::kSimplifiedKeyboardLayout, 5);
    prefs.set(Setting::kShowModeOnFocus, 0);
    Environment modes;
    modes.settings = &prefs;
    modes.lm = env.lm;
    modes.japanese = env.lm;  // exercise switching without requiring a bundled Japanese dictionary
    FakeClient a, b;
    Controller notes(modes, a), chat(modes, b);
    notes.setApp("notes");
    chat.setApp("chat");
    notes.showMode();
    notes.toggleSimplified();
    notes.toggleFullWidth();
    assert(ModeLabel(modes) == "拼全簡" && prefs.flag(Setting::kTraditional));
    chat.showMode();
    assert(ModeLabel(modes) == "ㄅ半繁");
    assert(chat.setJapaneseMode(true));
    notes.showMode();
    assert(ModeLabel(modes) == "拼全簡");
    chat.showMode();
    assert(ModeLabel(modes) == "あ半" && b.indicator.empty());
    notes.showMode();
    prefs.set(Setting::kJapanese, 0);
    chat.showMode();
    assert(ModeLabel(modes) == "ㄅ半繁");
    prefs.set(Setting::kSimplified, 0);
    notes.showMode();
    assert(ModeLabel(modes) == "ㄅ全");
    prefs.set(Setting::kModePerApp, 0);
    chat.showMode();
    assert(modes.appModes.empty() && !modes.appTraditional && ModeLabel(modes) == "ㄅ全");
    prefs.set(Setting::kModePerApp, 1);
    notes.showMode();
    chat.showMode();
    prefs.set(Setting::kFullWidthToggle, 0);
    notes.showMode();
    assert(!modes.fullWidth && ModeLabel(modes) == "ㄅ");
  }
  // First symbols: ㄨㄇ shows 我ㄇ. Tab would make the keys English (ja), which the proof
  // row shows instead; the row still marks the guess 我們.
  Type(controller, "ja");
  assert(client.marked == "我ㄇ" && typing.replacedText == "我ㄇ" && typing.segments[0] == "ja");
  assert(typing.selectedRow == -1 && typing.rows[0][typing.selection] == "我們");
  // Looking at the candidates and coming back changes nothing, so the hint is still there.
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.selectedRow == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(typing.replacedText == "我ㄇ" && typing.segments[0] == "ja");
  // Backspace among the candidates only closes them, as Escape does.
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.selectedRow == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(typing.replacedText == "我ㄇ" && typing.segments[0] == "ja");
  EscapeAll(controller, client);
  // Where the hint has a window of its own, the panel keeps the guess in its proof row.
  env.hintWindow = true;
  Type(controller, "ja");
  assert(client.hint && client.hint->replacedText == "我ㄇ" && client.hint->segments[0] == "ja");
  assert(typing.segments[typing.activeSegment] == "我們" && typing.rows[0][typing.selection] == "我們");
  EscapeAll(controller, client);
  assert(!client.hint);
  env.hintWindow = false;
  // Down offers candidates while a syllable without a tone is still open; its Zhuyin has no
  // tone mark. Back from the candidates, the syllable is still open: ㄠ makes it ㄋㄧㄠ.
  Type(controller, "su");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& open = controller.candidates();
  assert(std::find(open.begin(), open.end(), "ㄋㄧ") != open.end() && std::find(open.begin(), open.end(), "你") != open.end());
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  Type(controller, "l");
  assert(client.marked == "ㄋㄧㄠ" && client.panel.pendingReading.empty());
  EscapeAll(controller, client);
  // Where the candidates are always open, the syllable still open keeps its Zhuyin among them.
  env.candidatesAlwaysOpen = true;
  Type(controller, "su");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.marked == "ㄋㄧ");
  Type(controller, "c");  // ㄋㄧ ends as its word; ㄏ is open
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && HasSuffix(client.marked, "ㄏ"));
  EscapeAll(controller, client);
  // There the first candidate, the likeliest, is the one selected, not the word in the sentence:
  // with 好 chosen alone, the candidates up to the cursor still start with 你好.
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "su3cl");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& ending = controller.candidates();
  controller.choose(static_cast<int>(std::find(ending.begin(), ending.end(), "好") - ending.begin()));
  if (controller.panel() && controller.panel()->selectedRow >= 0) controller.handleKey(Special(ProjectKey::Key::kEscape));
  assert(client.marked == "你好" && controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.candidates()[0] == "你好" && client.panel.rows[client.panel.selectedRow][client.panel.selection] == "你好");
  EscapeAll(controller, client);
  // The text shows 要現, two words, so 現 comes first, ahead of the phrase 藥線 with the same Zhuyin:
  // taking the first keeps the text as shown.
  Type(controller, "ul4vu04");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.marked == "要現");
  assert(controller.candidates()[0] == "現" && client.panel.rows[client.panel.selectedRow][client.panel.selection] == "現");
  EscapeAll(controller, client);
  settings.remove(Setting::kCandidatePosition);
  env.candidatesAlwaysOpen = false;
  size_t before = client.committed.size();

  // Typed twice, the sentence has two doubtful 城市 (choices not remembered, so
  // fixing the first leaves the second): picking moves on to the second, or with
  // NextDoubtful off, ends choosing.
  settings.set(Setting::kRememberChoices, 0);
  for (int nextDoubtful : {1, 0}) {
    settings.set(Setting::kNextDoubtful, nextDoubtful);
    Type(controller, "ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3ji3ap7183ru.42k7t/6g4tj/6e.4t/6ai6yj3");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(controller.handleKey(Press("2")));
    assert((client.panelVisible && !client.panel.rows.empty()) == (nextDoubtful != 0));
    EscapeAll(controller, client);
  }
  settings.remove(Setting::kNextDoubtful);
  settings.remove(Setting::kRememberChoices);

  // Punctuation without Shift: ' and \ both give 、, [ and ] the corner brackets.
  Type(controller, "'\\[]");
  assert(client.marked == "、、「」");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.marked.empty());

  // Tone 1 via space, shifted punctuation, Backspace, Esc.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Shifted("<")));
  assert(client.marked == "今天，");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(client.marked == "今天");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.marked.empty() && client.committed.size() == before);

  // With the cursor inside the phrase 今天, Space offers the syllables from
  // the cursor on, so its second character can be replaced alone.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  std::string second = client.panel.rows[0][1];
  assert(Utf16Length(second) == 1);
  assert(controller.handleKey(Press("2")));
  assert(HasSuffix(client.marked, second) && Utf16Length(client.marked) == 2);
  EscapeAll(controller, client);

  // Moved to the end, where nothing follows the cursor, Space offers the last character.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
  assert(controller.handleKey(Special(ProjectKey::Key::kEnd)));
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(Utf16Length(client.panel.rows[0][0]) == 1);
  EscapeAll(controller, client);

  // Right, with nothing after the cursor, opens the candidates on the second one (the first, the
  // guess, is highlighted while typing), where Down opens them on the first; before the end it moves the cursor.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(client.panel.selectedRow == 0 && client.panel.selection == 1);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.selectedRow == 0 && client.panel.selection == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(client.panel.caret == 2 && (!client.panelVisible || client.panel.selectedRow == -1));
  EscapeAll(controller, client);

  // Set to the word before the cursor (macOS), the same cursor (今|天) offers the part of 今天
  // before it, 今, and at the end the whole 今天.
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(Utf16Length(client.panel.rows[0][0]) == 1);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && controller.handleKey(Special(ProjectKey::Key::kEnd)));
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(Utf16Length(client.panel.rows[0][0]) == 2);
  EscapeAll(controller, client);
  settings.remove(Setting::kCandidatePosition);

  // Arrows move the cursor between syllables; typing and Forward Delete act there.
  Type(controller, "rup wu0 ");
  settings.set(Setting::kProofPreview, 0);  // always show the proof row
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(client.panel.caret == 1);
  Type(controller, "c");
  assert(client.panel.caret == 2 && client.panel.pendingReading.empty());
  assert(client.panel.showsProof && client.panel.selectedRow == -1);  // the proof row as set, while typing too
  Type(controller, "l3");
  assert(client.panel.caret == 2);
  assert(client.marked == "今好天");
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(client.marked == "今好");
  assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(client.marked == "好");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  settings.remove(Setting::kProofPreview);

  // ⌃⇧P turns the proof row off and back on.
  Type(controller, "rup wu0 ");
  settings.set(Setting::kProofPreview, 0);
  KeyEvent toggle = Press("\x10");
  toggle.control = toggle.shift = toggle.isP = true;
  assert(controller.handleKey(toggle) && settings.get(Setting::kProofPreview) == 2 && !client.panelVisible);
  assert(controller.handleKey(toggle) && settings.get(Setting::kProofPreview) == 0 && client.panelVisible);
  settings.remove(Setting::kProofPreview);
  settings.remove(Setting::kProofPreviewLastOn);
  EscapeAll(controller, client);

  // A touch grid picks any candidate, past the row the panel shows.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(controller.candidates().size() > client.panel.rows[0].size());
  std::string rare = controller.candidates().back();
  controller.choose(static_cast<int>(controller.candidates().size()) - 1);
  assert(Contains(client.marked, rare));
  EscapeAll(controller, client);

  // The Zhuyin itself is a candidate after the first row; picking it commits it in place of the word.
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "rup wu0 ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  const std::vector<std::string>& offered = controller.candidates();
  auto zhuyin = std::find(offered.begin(), offered.end(), "ㄨㄛˇ");
  assert(zhuyin != offered.end() && zhuyin - offered.begin() >= static_cast<long>(client.panel.rows[0].size()));
  controller.choose(static_cast<int>(zhuyin - offered.begin()));
  assert(client.marked.empty() && HasSuffix(client.committed, "今天ㄨㄛˇ"));
  settings.remove(Setting::kCandidatePosition);
  before = client.committed.size();

  // A Zhuyin wider than the first row's last column starts the next row instead of leaving that
  // column empty (ㄐㄧˋㄓㄨˋ after one-column words). Columns as on macOS, where one holds two characters.
  auto columnsOf = [](const std::string& candidate) {
    int characters = 0;
    for (unsigned char c : candidate) characters += (c & 0xc0) != 0x80;
    return std::max(1, (characters + 1) / 2);
  };
  env.columnsSpannedBy = columnsOf;
  Type(controller, "ru45j4");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  int columns = 0;
  for (const std::string& candidate : client.panel.rows[0]) columns += columnsOf(candidate);
  assert(columns == kGridColumns && client.panel.rows[1][0] == "ㄐㄧˋㄓㄨˋ");
  EscapeAll(controller, client);
  env.columnsSpannedBy = Span;

  // Down expands the rows into a grid; Up walks back up, folds the grid on
  // its first row, and closes the candidates after that.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panel.rows.size() == 1 && !client.panel.pageLabel.empty() && !client.panel.expanded);
  assert(!client.panel.gridAligned);  // 候選列寬度 自動: the folded row packs its candidates
  for (const auto& row : client.panel.rows) {
    int columns = 0;
    for (const std::string& candidate : row) columns += Span(candidate);
    assert(columns <= kGridColumns);
  }
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.rows.size() > 1 && client.panel.selectedRow == 1 && client.panel.pageLabel.rfind("2/", 0) == 0);
  assert(client.panel.expanded && client.panel.gridAligned);
  assert(controller.handleKey(Special(ProjectKey::Key::kUp)));
  assert(client.panel.rows.size() > 1 && client.panel.selectedRow == 0);
  settings.set(Setting::kRowWidth, 1);  // 固定: the grid's width, folded as well
  assert(controller.handleKey(Special(ProjectKey::Key::kUp)));
  assert(client.panel.rows.size() == 1 && !client.panel.expanded && client.panel.gridAligned);
  settings.remove(Setting::kRowWidth);
  assert(controller.handleKey(Special(ProjectKey::Key::kUp)));
  assert((!client.panelVisible || client.panel.rows.empty()) && client.marked == "今天");

  // 直式: a page of kGridColumns candidates whatever their width; Down and Up go along it, Right
  // and Left turn its pages, and it never unfolds.
  settings.set(Setting::kVertical, 1);
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panel.vertical && client.panel.rows.size() == 1 && client.panel.rows[0].size() == kGridColumns);
  assert(client.panel.selection == 0 && client.panel.pageLabel.rfind("1/", 0) == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.rows.size() == 1 && client.panel.selection == 1 && !client.panel.expanded);
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(client.panel.pageLabel.rfind("2/", 0) == 0 && client.panel.selection == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(client.panel.pageLabel.rfind("1/", 0) == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kUp)));  // from the first, back to the sentence
  assert((!client.panelVisible || client.panel.rows.empty()) && client.marked == "今天");
  settings.remove(Setting::kVertical);

  // In the grid, number keys pick from the selection's row.
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  std::string secondRowLast = client.panel.rows[1].back();  // the first is the Zhuyin, which commits
  assert(controller.handleKey(Press(std::to_string(client.panel.rows[1].size()))));
  assert(client.marked.rfind(secondRowLast, 0) == 0);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.marked.empty() && client.committed.size() == before);

  // Nine columns: the rows are as wide, the panel says so, and the digits reach the ninth.
  settings.set(Setting::kGridColumns, 3);
  env.columnsSpannedBy = columnsOf;  // a column per two characters
  Type(controller, "su3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.panel.columns == kMaxGridColumns);
  assert(client.panel.rows[0].size() > static_cast<size_t>(kGridColumns));
  for (const auto& row : client.panel.rows) {
    int columns = 0;
    for (const std::string& candidate : row) columns += columnsOf(candidate);
    assert(columns <= kMaxGridColumns);
  }
  std::string ninth = client.panel.rows[0][8];
  assert(controller.handleKey(Press("9")));
  assert(client.marked.rfind(ninth, 0) == 0);
  EscapeAll(controller, client);
  env.columnsSpannedBy = Span;
  settings.remove(Setting::kGridColumns);

  // With nothing composed, editing keys belong to the app.
  assert(!controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(!controller.handleKey(Special(ProjectKey::Key::kReturn)));

  // A shortcut commits the composition first and passes through.
  // (Not checking for 今: the grid test above taught the user model another ㄐㄧㄣ.)
  size_t committed = Utf16Length(client.committed);
  Type(controller, "rup ");
  KeyEvent copy = Press("c");
  copy.control = true;
  assert(!controller.handleKey(copy));
  assert(Utf16Length(client.committed) == committed + 1 && client.marked.empty());

  // A character that is neither a reading key nor punctuation commits the
  // composition and follows it.
  Type(controller, "rup ");
  assert(controller.handleKey(Shifted("A")));
  assert(HasSuffix(client.committed, "A") && Utf16Length(client.committed) == committed + 3 && client.marked.empty());

  // Ctrl 輸入標點: off, Ctrl+, / . / / / Shift+/ are shortcuts too; on, Ctrl+, . ' ; / and Ctrl+Shift+1 / ;
  // type full-width punctuation across Zhuyin and romanization layouts, matching Shift's punctuation path,
  // while other shortcuts, Alt/Win chords, and 英/日 modes still pass through.
  auto control = [](std::string characters, bool shift = false) {
    KeyEvent event = Press(std::move(characters));
    event.control = true;
    event.shift = shift;
    return event;
  };
  for (const KeyEvent& key : {control(","), control("."), control("/"), control("?", true)}) {
    assert(!controller.handleKey(key) && client.marked.empty());
    Type(controller, "rup ");
    std::string word = client.marked;
    committed = Utf16Length(client.committed);
    assert(!controller.handleKey(key));
    assert(HasSuffix(client.committed, word) && Utf16Length(client.committed) == committed + Utf16Length(word) && client.marked.empty());
  }

  settings.set(Setting::kControlPunctuation, 1);
  // 大千: , . ; / are Zhuyin keys (ㄝ ㄡ ㄤ ㄥ), so Ctrl proves they do not type Zhuyin.
  {
    Type(controller, "rup ");
    std::string word = client.marked;
    assert(controller.handleKey(control(",")) && controller.handleKey(control(".")) && controller.handleKey(control("'")) &&
           controller.handleKey(control(";")) && controller.handleKey(control("/")) && controller.handleKey(control("!", true)) &&
           controller.handleKey(control("?", true)) && controller.handleKey(control(":", true)));
    assert(HasSuffix(client.marked, "，。、；？！？：") && Utf16Length(client.marked) == Utf16Length(word) + 8);
    assert(!controller.handleKey(copy));
    assert(HasSuffix(client.committed, "，。、；？！？：") && client.marked.empty());
  }
  // With Ctrl's punctuation, Shift's marks type themselves, on their own or after a composition.
  for (const char* mark : {"<", ">", "\"", "?", ":", "!"}) {
    assert(!controller.handleKey(Shifted(mark)) && client.marked.empty());
    Type(controller, "rup ");
    std::string word = client.marked;
    bool handled = controller.handleKey(Shifted(mark));
    assert(client.marked.empty() && HasSuffix(client.committed, handled ? word + mark : word));
  }
  // #73 半形標點: a mark with a half-width form goes into the composition as it, for Ctrl's punctuation and
  // Shift's; one without stays as it is, and the composition goes on after them.
  settings.set(Setting::kHalfWidthPunctuation, 1);
  {
    Type(controller, "rup ");
    std::string word = client.marked;
    assert(controller.handleKey(control(",")) && controller.handleKey(control(".")) && controller.handleKey(control("'")));
    assert(HasSuffix(client.marked, ",.、"));
    settings.set(Setting::kControlPunctuation, 0);
    assert(controller.handleKey(Shifted("<")) && controller.handleKey(Shifted(">")) && controller.handleKey(Press("=")) &&
           controller.handleKey(Shifted("(")) && controller.handleKey(Shifted(")")) && controller.handleKey(Press("[")));
    assert(HasSuffix(client.marked, ",.、,.=()「"));
    Type(controller, "su3");
    assert(client.marked.size() > word.size() + 12 && !HasSuffix(client.marked, "「"));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.committed.find(word + ",.、,.=()「") != std::string::npos && client.marked.empty());
    settings.set(Setting::kControlPunctuation, 1);
  }
  settings.remove(Setting::kHalfWidthPunctuation);

  auto sameAsShift = [&](auto setup, bool keepComposing = false) {
    settings.set(Setting::kControlPunctuation, 0);
    setup();
    size_t beforeShift = client.committed.size();
    assert(controller.handleKey(Shifted("<")));
    assert(client.committed.size() == beforeShift);
    std::string expectedMarked = client.marked;
    bool expectedTyping = controller.isTypingSyllable();
    assert(!client.panelVisible || client.panel.rows.empty() || client.panel.selectedRow == -1);
    if (keepComposing) Type(controller, "su3");
    std::string expectedContinued = client.marked;
    EscapeAll(controller, client);

    settings.set(Setting::kControlPunctuation, 1);
    setup();
    size_t beforeCtrl = client.committed.size();
    assert(controller.handleKey(control(",")));
    assert(client.committed.size() == beforeCtrl);
    assert(client.marked == expectedMarked && controller.isTypingSyllable() == expectedTyping);
    // _ctrl_punctuation_, has a single candidate (not doubtful like _punctuation_Standard_<), so no proof row opens.
    assert(!client.panelVisible || client.panel.rows.empty() || client.panel.selectedRow == -1);
    if (keepComposing) {
      Type(controller, "su3");
      assert(client.marked == expectedContinued);
    }
    EscapeAll(controller, client);
  };
  // Empty composition, unfinished syllable (both abbreviated on/off), and open candidate list match Shift+<.
  sameAsShift([] {});
  for (int abbreviated : {1, 0}) {
    settings.set(Setting::kAbbreviated, abbreviated);
    sameAsShift([&] {
      Type(controller, "ru");
      assert(controller.isTypingSyllable());
    });
  }
  settings.set(Setting::kAbbreviated, 1);
  for (ProjectKey::Key opener : {ProjectKey::Key::kDown, ProjectKey::Key::kSpace}) {
    sameAsShift(
        [&] {
          Type(controller, "rup ");
          assert(controller.handleKey(Special(opener)) && client.panelVisible && client.panel.selectedRow == 0);
        },
        /*keepComposing=*/true);
  }

  // Shift+< as Shift's punctuation types it, to compare Ctrl's with.
  auto shiftComma = [&] {
    settings.set(Setting::kControlPunctuation, 0);
    bool handled = controller.handleKey(Shifted("<"));
    settings.set(Setting::kControlPunctuation, 1);
    return handled;
  };
  // ㄅ半: commits the sentence with the mark (empty or unfinished syllable), and while choosing does not
  // treat Ctrl+, as the next Zhuyin key ㄝ.
  settings.set(Setting::kBoBan, 1);
  {
    size_t before = client.committed.size();
    assert(shiftComma() && client.marked.empty());
    std::string expected = client.committed.substr(before);
    assert(expected == "，");
    before = client.committed.size();
    assert(controller.handleKey(control(",")) && client.marked.empty() && client.committed.substr(before) == expected);
    before = client.committed.size();
    assert(controller.handleKey(control(";")) && client.marked.empty() && client.committed.substr(before) == "；");

    Type(controller, "su");
    assert(controller.isTypingSyllable());
    before = client.committed.size();
    assert(shiftComma() && client.marked.empty() && !controller.isTypingSyllable());
    expected = client.committed.substr(before);
    Type(controller, "su");
    assert(controller.isTypingSyllable());
    before = client.committed.size();
    assert(controller.handleKey(control(",")) && client.marked.empty() && !controller.isTypingSyllable());
    assert(client.committed.substr(before) == expected);

    Type(controller, "su3");
    assert(client.panelVisible && client.panel.selectedRow == 0);
    std::string markedBefore = client.marked;
    size_t committedBefore = client.committed.size();
    assert(shiftComma() && client.panelVisible && client.panel.selectedRow == 0 &&
           client.marked == markedBefore && client.committed.size() == committedBefore);
    assert(controller.handleKey(control(",")) && client.panelVisible && client.panel.selectedRow == 0 &&
           client.marked == markedBefore && client.committed.size() == committedBefore);
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty() && !client.panelVisible);
  }
  settings.remove(Setting::kBoBan);

  // 漢語拼音 (5) and 微軟雙拼 (16): Ctrl+, and Ctrl+; commit the sentence with ， and ；,
  // even in 雙拼 when ; after an initial is a reading key (ing).
  settings.set(Setting::kKeyboardLayout, 5);
  {
    Type(controller, "ni3hao3");
    std::string sentence = Joined(client.panel.segments);
    size_t before = client.committed.size();
    assert(controller.handleKey(Press(",")) && client.marked.empty() && client.committed.substr(before) == sentence + "，");

    Type(controller, "ni3hao3");
    sentence = Joined(client.panel.segments);
    before = client.committed.size();
    assert(controller.handleKey(control(",")) && client.marked.empty() && client.committed.substr(before) == sentence + "，");

    Type(controller, "ni3hao3");
    sentence = Joined(client.panel.segments);
    before = client.committed.size();
    assert(controller.handleKey(control(";")) && client.marked.empty() && client.committed.substr(before) == sentence + "；");
  }
  settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kMicrosoft));
  {
    Type(controller, "bzj;");
    std::string sentence = Joined(client.panel.segments);
    size_t before = client.committed.size();
    assert(controller.handleKey(control(",")) && client.marked.empty() && client.committed.substr(before) == sentence + "，");

    Type(controller, "bzj;");
    sentence = Joined(client.panel.segments);
    before = client.committed.size();
    assert(controller.handleKey(control(";")) && client.marked.empty() && client.committed.substr(before) == sentence + "；");

    Type(controller, "bzj");
    before = client.committed.size();
    assert(controller.handleKey(Press(";")) && client.marked == "bzj;" &&
           Joined(client.panel.segments) == "北京" && client.committed.size() == before);
    EscapeAll(controller, client);

    Type(controller, "bzj");
    sentence = Joined(client.panel.segments);
    before = client.committed.size();
    assert(controller.handleKey(control(";")) && client.marked.empty() && client.committed.substr(before) == sentence + "；");
  }
  settings.remove(Setting::kKeyboardLayout);

  // 倚天 (1): , . ' ; / are all Zhuyin keys (and plain ' is ’), and all Ctrl mappings work.
  settings.set(Setting::kKeyboardLayout, 1);
  {
    Type(controller, "ge9 ");
    std::string word = client.marked;
    assert(controller.handleKey(control(",")) && controller.handleKey(control(".")) && controller.handleKey(control("'")) &&
           controller.handleKey(control(";")) && controller.handleKey(control("/")) && controller.handleKey(control("!", true)) &&
           controller.handleKey(control("?", true)) && controller.handleKey(control(":", true)));
    assert(HasSuffix(client.marked, "，。、；？！？：") && Utf16Length(client.marked) == Utf16Length(word) + 8);
    EscapeAll(controller, client);
  }
  settings.remove(Setting::kKeyboardLayout);

  // Every syllable in the dictionary, typed with each Zhuyin layout's own keys (Space for the first tone), becomes
  // one of its characters. In 許氏 and 倚天 26 鍵 a key alone reads as its other symbol (m is ㄢ, not ㄇ; e is ㄧ,
  // not ㄝ), so those syllables cannot be typed there.
  {
    using Formosa::Mandarin::BopomofoKeyboardLayout;
    using Formosa::Mandarin::BopomofoSyllable;
    std::set<std::string> syllables;
    std::ifstream data(argv[1]);
    for (std::string line; std::getline(data, line);) {
      std::string reading = line.substr(0, line.find(' '));
      BopomofoSyllable syllable = BopomofoSyllable::FromComposedString(reading);
      // Not a tone mark alone (ˇ is in the dictionary as itself).
      if (reading.find('-') == std::string::npos && syllable.composedString() == reading &&
          (syllable.hasConsonant() || syllable.hasMiddleVowel() || syllable.hasVowel())) {
        syllables.insert(reading);
      }
    }
    assert(syllables.size() > 1000);
    const std::set<std::string> loneKeys26[] = {
        {"ㄇ", "ㄋ", "ㄌ", "ㄍ", "ㄎ", "ㄏ", "ㄐ", "ㄑ", "ㄒ", "ㄝ", "ㄝˋ", "ㄟ", "ㄟˋ", "ㄥ"},  // 許氏
        {"ㄆ", "ㄇ", "ㄊ", "ㄋ", "ㄌ", "ㄏ", "ㄐ", "ㄑ", "ㄒ", "ㄝ", "ㄝˋ", "ㄟ", "ㄟˋ"},        // 倚天 26 鍵
    };
    const std::pair<int, const BopomofoKeyboardLayout*> layouts[] = {
        {0, BopomofoKeyboardLayout::StandardLayout()}, {1, BopomofoKeyboardLayout::ETenLayout()},
        {2, BopomofoKeyboardLayout::HsuLayout()},      {3, BopomofoKeyboardLayout::ETen26Layout()},
        {4, BopomofoKeyboardLayout::IBMLayout()}};
    MemorySettings settings;
    Environment isolated;
    isolated.lm = env.lm;
    isolated.settings = &settings;
    isolated.userModel = ProjectKey::NewUserModel();
    isolated.columnsSpannedBy = Span;
    FakeClient client;
    Controller controller(isolated, client);
    for (const auto& [value, layout] : layouts) {
      settings.set(Setting::kKeyboardLayout, value);
      for (const std::string& reading : syllables) {
        if ((value == 2 || value == 3) && loneKeys26[value - 2].count(reading)) continue;
        BopomofoSyllable syllable = BopomofoSyllable::FromComposedString(reading);
        Type(controller, layout->keySequenceFromSyllable(syllable) + (syllable.hasToneMarker() ? "" : " "));
        auto unigrams = env.lm->getUnigrams(reading);
        bool typed = std::any_of(unigrams.begin(), unigrams.end(), [&](const auto& u) { return u.value() == client.marked; });
        if (!typed) std::fprintf(stderr, "layout %d: %s typed %s\n", value, reading.c_str(), client.marked.c_str());
        assert(typed);
        EscapeAll(controller, client);
      }
    }
  }

  // Other shortcuts, unmapped Ctrl+Shift+<, and Ctrl+Alt / Ctrl+Win chords commit and pass through.
  KeyEvent ctrlAltComma = control(",");
  ctrlAltComma.alt = true;
  KeyEvent ctrlWinComma = control(",");
  ctrlWinComma.win = true;
  for (const KeyEvent& passthrough : {copy, control("<", true), ctrlAltComma, ctrlWinComma}) {
    assert(!controller.handleKey(passthrough) && client.marked.empty());
    Type(controller, "rup ");
    std::string word = client.marked;
    size_t before = client.committed.size();
    assert(!controller.handleKey(passthrough));
    assert(client.committed.substr(before) == word && client.marked.empty());
  }

  // 英 mode passes Ctrl+, through.
  TapShift(controller);
  assert(controller.englishMode());
  assert(!controller.handleKey(control(",")) && !controller.handleKey(control("?", true)) && client.marked.empty());
  TapShift(controller);
  assert(!controller.englishMode());

  // 日 mode passes Ctrl+, through (exercised even when japanese.txt is absent).
  {
    MemorySettings jpSettings;
    jpSettings.set(Setting::kControlPunctuation, 1);
    jpSettings.set(Setting::kJapanese, 1);
    Environment jpEnv = env;
    jpEnv.settings = &jpSettings;
    jpEnv.japanese = env.lm;
    FakeClient jpClient;
    Controller jp(jpEnv, jpClient);
    assert(jp.setJapaneseMode(true));
    assert(!jp.handleKey(control(",")) && jpClient.marked.empty());
    Type(jp, "ka");
    std::string kana = jpClient.marked;
    assert(!kana.empty() && !jp.handleKey(control(",")) && jpClient.committed == kana && jpClient.marked.empty());
  }
  settings.set(Setting::kControlPunctuation, 0);

  // Without the badge, switching still switches but shows nothing.
  settings.set(Setting::kShowModeBadge, 0);
  client.indicator.clear();
  TapShift(controller);
  assert(controller.englishMode() && client.indicator.empty());
  TapShift(controller);
  assert(!controller.englishMode() && client.indicator.empty());
  controller.showMode();
  assert(client.indicator.empty());
  settings.remove(Setting::kShowModeBadge);

  // Tapping Shift switches to English: keys pass through; tapping again switches back.
  client.indicator.clear();
  controller.showMode();  // focus only reports the mode
  assert(client.indicator == "ㄅ半" && !controller.englishMode());
  TapShift(controller);
  assert(controller.englishMode() && client.indicator == "ａ半");
  controller.showMode();
  assert(client.indicator == "ａ半" && controller.englishMode());
  assert(!controller.handleKey(Press("r")));
  TapShift(controller);
  assert(!controller.englishMode() && client.indicator == "ㄅ半");
  assert(controller.handleKey(Press("r")));
  EscapeAll(controller, client);

  // Shift with another key in between is a capital, not a switch.
  controller.handleShift(true);
  controller.handleKey(Shifted("<"));
  controller.handleShift(false);
  assert(!controller.englishMode());
  EscapeAll(controller, client);

  // Shift held through a click (the app resets the input method) is not a lone Shift.
  controller.handleShift(true);
  controller.reset();
  controller.handleShift(false);
  assert(!controller.englishMode());

  // #73: with the right Shift chosen, the left is only a Shift, as in a game that uses it; a Shift a
  // platform cannot tell the side of still switches.
  settings.set(Setting::kShiftSide, static_cast<int>(ShiftKey::kRight));
  controller.handleShift(true, ShiftKey::kLeft);
  controller.handleShift(false, ShiftKey::kLeft);
  assert(!controller.englishMode());
  controller.handleShift(true, ShiftKey::kRight);
  controller.handleShift(false, ShiftKey::kRight);
  assert(controller.englishMode());
  // The left pressed while the right is held ends the tap.
  controller.handleShift(true, ShiftKey::kRight);
  controller.handleShift(true, ShiftKey::kLeft);
  controller.handleShift(false, ShiftKey::kLeft);
  controller.handleShift(false, ShiftKey::kRight);
  assert(controller.englishMode());
  TapShift(controller);
  assert(!controller.englishMode());
  settings.set(Setting::kShiftSide, static_cast<int>(ShiftKey::kLeft));
  controller.handleShift(true, ShiftKey::kRight);
  controller.handleShift(false, ShiftKey::kRight);
  assert(!controller.englishMode());
  controller.handleShift(true, ShiftKey::kLeft);
  controller.handleShift(false, ShiftKey::kLeft);
  assert(controller.englishMode());
  TapShift(controller);
  settings.remove(Setting::kShiftSide);
  assert(!controller.englishMode());

  // With each app's own mode, a focus brings back what its app left: 英 in one, 中 and full-width in
  // another, which starts in 中 and half-width.
  {
    settings.set(Setting::kModePerApp, 1);
    FakeClient chatClient;
    Controller chat(env, chatClient);
    controller.setApp("com.example.notes");
    chat.setApp("com.example.chat");
    controller.showMode();  // just turned on: the mode as it is is this app's
    TapShift(controller);
    assert(controller.englishMode());
    chat.showMode();
    assert(!chat.englishMode() && chatClient.indicator == "ㄅ半");
    chat.toggleFullWidth();
    controller.showMode();
    assert(controller.englishMode() && client.indicator == "ａ半");
    chat.showMode();
    assert(!chat.englishMode() && chatClient.indicator == "ㄅ全");
    // #31: suppress only the focus badge, not app mode restoration or explicit switches.
    settings.set(Setting::kShowModeOnFocus, 0);
    client.indicator.clear();
    controller.showMode();
    controller.showMode();  // another field in the same app
    assert(controller.englishMode() && client.indicator.empty());
    TapShift(controller);
    assert(!controller.englishMode() && client.indicator == "ㄅ半");
    chatClient.indicator.clear();
    chat.showMode();
    assert(chatClient.indicator.empty() && ProjectKey::ModeLabel(env) == "ㄅ全");
    settings.remove(Setting::kShowModeOnFocus);
    // Turned off, the mode the last app left is every app's.
    settings.remove(Setting::kModePerApp);
    controller.showMode();
    assert(!controller.englishMode() && client.indicator == "ㄅ全");
    chat.toggleFullWidth();
    controller.setApp({});
  }

  // Dictation (Controller::dictationKey), whose key the platform takes while it is on: a hold records
  // until released, then transcribes.
  using std::chrono::milliseconds;
  using std::chrono::seconds;
  using Step = DictationStep;
  using Steps = std::vector<DictationStep>;
  auto pressed = std::chrono::steady_clock::now();
  controller.dictationKey(true, pressed);
  assert(client.steps == Steps{Step::kRecord} && client.dictation.state == DictationView::kRecording);
  assert(client.dictation.bars.size() == Metrics::kVoiceBars && client.dictation.label.empty());
  controller.dictationKey(true, pressed + milliseconds(100));  // the key repeating
  controller.dictationKey(false, pressed + milliseconds(900));
  assert((client.steps == Steps{Step::kRecord, Step::kTranscribe}));
  assert(client.dictation.state == DictationView::kTranscribing && client.dictation.label == "辨識中");
  controller.dictationKey(true, pressed + seconds(1));  // one at a time
  controller.dictationKey(false, pressed + seconds(2));
  assert(client.steps.size() == 2);
  // Escape cancels the transcription; then it is the app's again.
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.steps.back() == Step::kCancel && client.dictation.state == DictationView::kHidden);
  assert(!controller.handleKey(Special(ProjectKey::Key::kEscape)));
  // A tap records nothing; a press soon after it records hands-free, its release and keys going on,
  // until the key is pressed again.
  client.steps.clear();
  auto tap = pressed + seconds(10);
  controller.dictationKey(true, tap);
  controller.dictationKey(false, tap + milliseconds(100));
  assert((client.steps == Steps{Step::kRecord, Step::kCancel}) && client.dictation.state == DictationView::kHidden);
  controller.dictationKey(true, tap + milliseconds(300));
  controller.dictationKey(false, tap + milliseconds(400));
  controller.handleOtherModifier();
  controller.reset();
  assert(controller.handleKey(Press("a")) && client.marked == "ㄇ");  // typing goes on
  EscapeAll(controller, client);
  assert(client.steps.size() == 3 && client.steps.back() == Step::kRecord && client.dictation.state == DictationView::kRecording);
  controller.dictationKey(true, tap + seconds(3));
  assert(client.steps.back() == Step::kTranscribe);
  controller.insertDictation("");  // nothing recognized
  assert(client.indicator == "未辨識到語音" && client.dictation.state == DictationView::kHidden);
  // Pressed again within kDictationUndo of going hands-free, the key cancels instead.
  client.steps.clear();
  tap += seconds(10);
  controller.dictationKey(true, tap);
  controller.dictationKey(false, tap + milliseconds(100));
  controller.dictationKey(true, tap + milliseconds(300));
  controller.dictationKey(false, tap + milliseconds(350));
  controller.dictationKey(true, tap + milliseconds(500));
  assert((client.steps == Steps{Step::kRecord, Step::kCancel, Step::kRecord, Step::kCancel}));
  controller.dictationKey(false, tap + milliseconds(550));
  // Another key or modifier while the key is held drops the recording: Alt+Control, Alt+F.
  client.steps.clear();
  tap += seconds(10);
  controller.dictationKey(true, tap);
  controller.handleOtherModifier();
  controller.dictationKey(false, tap + seconds(1));
  assert((client.steps == Steps{Step::kRecord, Step::kCancel}));
  controller.dictationKey(true, tap + seconds(2));
  KeyEvent altF = Press("f");
  altF.alt = true;
  controller.handleKey(altF);
  controller.dictationKey(false, tap + seconds(3));
  assert(client.steps.back() == Step::kCancel && client.dictation.state == DictationView::kHidden);
  // While recording: the bars rise with the voice; a microphone that hears nothing says so, and the
  // last seconds count down to the limit, which transcribes.
  client.steps.clear();
  tap += seconds(10);
  controller.dictationKey(true, tap);
  controller.dictationTick(0, tap + milliseconds(500));
  assert(client.dictation.label.empty() && client.dictation.bars[2] == 0);
  controller.dictationTick(0, tap + milliseconds(1600));
  assert(client.dictation.label == "未偵測到聲音");
  controller.dictationTick(0.1f, tap + milliseconds(1700));
  assert(client.dictation.label.empty() && client.dictation.bars[2] > 0.5f && client.dictation.bars[0] < client.dictation.bars[2]);
  float loud = client.dictation.bars[2];
  controller.dictationTick(0, tap + milliseconds(1730));
  assert(client.dictation.bars[2] > 0 && client.dictation.bars[2] < loud);  // falls slowly
  controller.dictationTick(0.1f, tap + seconds(51));
  assert(client.dictation.label == "0:09");
  controller.dictationTick(0.1f, tap + seconds(60));
  assert(client.steps.back() == Step::kTranscribe && client.dictation.state == DictationView::kTranscribing);
  controller.dictationKey(false, tap + seconds(61));  // released after the limit: nothing more
  assert(client.steps.size() == 2);
  // What was said waits while a composition is being typed, and follows it once committed, without its fillers.
  client.committed.clear();
  Type(controller, "rup ");
  std::string composed = client.marked;
  controller.insertDictation("嗯，今天天氣很好。");
  assert(client.committed.empty() && client.marked == composed && client.dictation.state == DictationView::kHidden);
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.committed == composed + "今天天氣很好。" && client.marked.empty());
  // Escape in a long hands-free recording asks for a second one.
  client.steps.clear();
  auto longAgo = std::chrono::steady_clock::now() - seconds(40);
  controller.dictationKey(true, longAgo - milliseconds(400));
  controller.dictationKey(false, longAgo - milliseconds(300));
  controller.dictationKey(true, longAgo);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.dictation.label == "再按一次 Esc 取消");
  assert(client.steps.back() == Step::kRecord);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.steps.back() == Step::kCancel);
  // No microphone, no model.
  client.microphone = false;
  controller.dictationKey(true, tap + seconds(100));
  assert(client.indicator == "無法使用麥克風" && client.dictation.state == DictationView::kHidden);
  controller.dictationKey(false, tap + seconds(101));
  client.microphone = true;
  controller.dictationUnavailable(true);
  assert(client.indicator == "語音模型載入中");
  controller.dictationUnavailable(false);
  assert(client.indicator == "未下載語音模型");
  {
    std::vector<float> silent(16000, 0.001f), voice(3200, 0.2f), recording;
    recording.insert(recording.end(), silent.begin(), silent.end());
    recording.insert(recording.end(), voice.begin(), voice.end());
    recording.insert(recording.end(), silent.begin(), silent.end());
    std::vector<float> trimmed = TrimSilence(recording, 16000);
    assert(trimmed.size() == 3200 + 3200 + 4800);  // 200 ms before, 300 ms after
    assert(TrimSilence(silent, 16000).empty() && TrimSilence({}, 16000).empty());
    assert(TrimSilence(voice, 16000).size() == voice.size());
  }
  EscapeAll(controller, client);
  settings.set(Setting::kDictation, 0);
  assert(CleanDictation("呃我想說，嗯嗯，明天見。") == "我想說，明天見。");
  assert(CleanDictation("我嗯想") == "我嗯想");  // only where a clause starts
  assert(CleanDictation("欸你好 ") == "你好");
  assert(CleanDictation("嗯。") == "嗯。");  // an answer
  assert(CleanDictation("").empty());
  {
    std::filesystem::path phrases = TestRoot() / "projectkey-dictation-phrases.txt";
    std::ofstream(phrases) << "# 註解\n小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n\n大鍵\tㄉㄚˋ-ㄐㄧㄢˋ\n";
    Environment words;
    words.userPhrasesPath = phrases.string();
    assert((DictationWords(words) == std::vector<std::string>{"大鍵", "小鍵"}));
    std::filesystem::remove(phrases);
    assert(DictationWords(Environment{}).empty());
  }

  // Escape while transcribing cancels it: the text that arrives afterwards is not typed.
  env.dictation.phase = DictationState::kTranscribing;
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && env.dictation.phase == DictationState::kIdle);
  client.committed.clear();
  controller.insertDictation("遲到");
  assert(client.committed.empty() && client.marked.empty());

  // 簡體中文: the table OpenCC writes, and what goes to the app converted while the setting is on.
  {
    auto table = LoadSimplified((std::filesystem::path(__FILE__).parent_path() / "../../data/TSCharacters.txt").string());
    assert(table && table->size() > 3000 && table->at(U'們') == U'们' && !table->count(U'我'));
    assert(ToSimplified(*table, "我們的頭髮。") == "我们的头发。" && ToSimplified(*table, "").empty());
    assert(!LoadSimplified("/nonexistent/TSCharacters.txt"));
    env.simplified = table;
  }
  // The English words letters typed are taken for on every platform (core/data/english-words.txt).
  {
    EnglishWords english;
    assert(!english.load("/nonexistent/english-words.txt"));
    assert(english.load((std::filesystem::path(__FILE__).parent_path() / "../../data/english-words.txt").string()));
    assert(english.contains("hello world") && english.contains("OK") && english.contains("Workshops"));
    assert(!english.contains("helo") && !english.contains("hello wrld") && !english.contains(" ") && !english.contains(""));
  }
  client.committed.clear();
  env.dictation.phase = DictationState::kTranscribing;  // as after Controller::transcribeDictation
  controller.insertDictation("我們");
  assert(client.committed == "我們");  // off by default
  // While off, the switch does nothing and the badge names no script.
  client.indicator.clear();
  controller.toggleSimplified();
  assert(!settings.stored(Setting::kTraditional) && client.indicator.empty());
  controller.showMode();
  assert(client.indicator == "ㄅ半");
  settings.set(Setting::kSimplified, 1);
  controller.showMode();
  assert(client.indicator == "ㄅ半簡");
  client.committed.clear();
  env.dictation.phase = DictationState::kTranscribing;  // as after Controller::transcribeDictation
  controller.insertDictation("我們");
  assert(client.committed == "我们");
  Type(controller, "rup ");
  for (const std::string& cell : client.panel.rows[0]) assert(cell == ToSimplified(*env.simplified, cell));
  EscapeAll(controller, client);
  // A script shortcut handled by the front end must not also count as a Shift tap.
  controller.handleShift(true);
  controller.toggleSimplified();
  controller.handleShift(false);
  assert(!controller.englishMode());
  assert(settings.flag(Setting::kTraditional) && client.indicator == "ㄅ半繁");
  client.committed.clear();
  env.dictation.phase = DictationState::kTranscribing;  // as after Controller::transcribeDictation
  controller.insertDictation("我們");
  assert(client.committed == "我們");
  controller.toggleSimplified();
  assert(!settings.flag(Setting::kTraditional) && client.indicator == "ㄅ半簡");
  // 簡體中文 alone: Simplified, though switched to Traditional before, and no switch.
  controller.toggleSimplified();
  settings.set(Setting::kTraditionalChinese, 0);
  controller.showMode();
  assert(ProjectKey::WritesSimplified(settings) && client.indicator == "ㄅ半簡");
  client.indicator.clear();
  controller.toggleSimplified();
  assert(settings.flag(Setting::kTraditional) && client.indicator.empty());
  // With 簡體中文 and 日文 off too, 繁體中文 is the one left on.
  settings.set(Setting::kSimplified, 0);
  assert(ProjectKey::TraditionalOn(settings) && !ProjectKey::WritesSimplified(settings));
  settings.remove(Setting::kTraditionalChinese);
  settings.set(Setting::kTraditional, 0);
  settings.set(Setting::kSimplified, 0);
  client.committed.clear();
  controller.toggleFullWidth();
  assert(env.fullWidth && client.indicator == "ㄅ全");
  controller.toggleFullWidth();
  assert(!env.fullWidth);

  // Zhuyin typed in English mode: Tab turns the whole syllables at
  // the end (ji3cl3, 我好) into a composition and leaves the English alone.
  TapShift(controller);
  for (std::string key : {"h", "e", "l", "l", "o", " ", "j", "i", "3", "c", "l", "3"}) {
    assert(!controller.handleKey(key == " " ? Special(ProjectKey::Key::kSpace) : Press(key)));
    client.committed += key;  // what the app does with a key passed through
    // No preview for plain English; with a tone key in it, the preview shows the result and Tab.
    if (key == "o") assert(!client.panelVisible);
  }
  assert(client.panelVisible && client.panel.keyHint == "Tab");
  assert(Joined(client.panel.segments) == "我好" && client.panel.replacedText == "ji3cl3");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(HasSuffix(client.committed, "hello ") && client.marked == "我好");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Press("r")));  // back in 中
  // Keys go by their key caps: AZERTY's " key types " (no tone), and with Shift 3, the tone.
  EscapeAll(controller, client);
  TapShift(controller);
  for (std::string key : {"j", "i", "\""}) {
    assert(!controller.handleKey(Press(key)));
    client.committed += key;
  }
  assert(!client.panelVisible || client.panel.replacedText.empty());
  for (std::string key : {"j", "i", "3"}) {
    KeyEvent event = Press(key);
    event.shift = key == "3";
    assert(!controller.handleKey(event));
    client.committed += key;
  }
  assert(client.panelVisible && client.panel.replacedText == "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked == "我" && !Contains(client.committed, "ji3"));

  // #40: English typed in 中 decodes inline without needing Tab (Return commits in 中),
  // while Tab still commits the English and switches to 英.
  EscapeAll(controller, client);
  Type(controller, "hello");
  assert(client.marked == "hello");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(HasSuffix(client.committed, "hello") && client.marked.empty() && !controller.englishMode());
  Type(controller, "hello");
  assert(client.marked == "hello");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(HasSuffix(client.committed, "hello") && client.marked.empty());
  assert(!controller.handleKey(Press("r")));  // now in 英
  TapShift(controller);
  // Without the switch, Tab sends the English and stays in 中.
  settings.set(Setting::kTabSwitchesMode, 0);
  Type(controller, "hello");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(HasSuffix(client.committed, "hello") && client.marked.empty() && !controller.englishMode());
  settings.remove(Setting::kTabSwitchesMode);
  TapShift(controller);
  // A lone Shift only switches: the English stays.
  for (std::string key : {"j", "i", "3"}) controller.handleKey(Press(key)), client.committed += key;
  TapShift(controller);
  assert(HasSuffix(client.committed, "ji3") && client.marked.empty() && !controller.englishMode());
  EscapeAll(controller, client);
  // Turned off in settings: no inline English and no Tab preview, Tab sends the sentence as usual.
  settings.set(Setting::kZhuyinToEnglish, 0);
  Type(controller, "hello");
  assert(client.marked != "hello");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked.empty());
  assert(!HasSuffix(client.committed, "hello"));
  EscapeAll(controller, client);
  settings.remove(Setting::kZhuyinToEnglish);
  // A capital typed with Shift begins the word: H then "ello" shows "ello" inline, and Tab switches to 英.
  assert(!controller.handleKey(Shifted("H")));
  client.committed += "H";  // what the app does with a key passed through
  Type(controller, "ello");
  assert(client.marked == "ello");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(HasSuffix(client.committed, "Hello") && !HasSuffix(client.committed, "HHello") && client.marked.empty());
  TapShift(controller);  // back to 中
  // English after words with a tone decodes inline as well, and Tab still switches to 英.
  Type(controller, "su3hello");
  std::string withWords = client.marked;
  assert(HasSuffix(withWords, "hello") && withWords != "hello");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(HasSuffix(client.committed, withWords) && client.marked.empty() && controller.englishMode());
  TapShift(controller);
  // Real Zhuyin is left alone, even when it spells something: "su " is ㄋㄧ as well as "su".
  Type(controller, "su ");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  EscapeAll(controller, client);

  // The English must still be right before the caret: if the app moved it, Tab is a Tab.
  TapShift(controller);
  for (std::string key : {"c", "l", "3"}) controller.handleKey(Press(key));  // passed through, but the app typed elsewhere
  assert(!controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked.empty() && controller.englishMode());
  // After plain words that only spell syllables without a tone key ("su "), Tab is a Tab too.
  for (std::string key : {"s", "u", " "}) controller.handleKey(key == " " ? Special(ProjectKey::Key::kSpace) : Press(key)), client.committed += key;
  assert(!controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked.empty() && controller.englishMode());
  TapShift(controller);

  // Keys a Shift ended by committing are not behind the next composition: "hello" in 中,
  // Shift, ji3 and Tab in 英 make 我, with no offer to turn it into "hello", and the next
  // Tab sends 我 instead of typing it.
  Type(controller, "hello");
  TapShift(controller);
  assert(controller.englishMode() && client.marked.empty());
  for (std::string key : {"j", "i", "3"}) controller.handleKey(Press(key)), client.committed += key;
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked == "我" && (!client.panelVisible || client.panel.replacedText.empty()));
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked.empty() && HasSuffix(client.committed, "我") && !controller.englishMode());
  EscapeAll(controller, client);
  // Without the switch, 英 comes back once 我 is sent or dropped.
  settings.set(Setting::kTabSwitchesMode, 0);
  TapShift(controller);
  assert(controller.englishMode());
  for (std::string key : {"j", "i", "3"}) controller.handleKey(Press(key)), client.committed += key;
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked == "我");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked.empty() && HasSuffix(client.committed, "我") && controller.englishMode());
  for (std::string key : {"j", "i", "3"}) controller.handleKey(Press(key)), client.committed += key;
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked == "我");
  EscapeAll(controller, client);
  assert(client.marked.empty() && controller.englishMode());
  settings.remove(Setting::kTabSwitchesMode);
  TapShift(controller);
  assert(!controller.englishMode());

  // A word forgotten while the English goes on is gone from what Tab makes of the keys before it.
  {
    MemorySettings settings;
    Environment learning;
    learning.lm = env.lm;
    learning.settings = &settings;
    learning.userModel = ProjectKey::NewUserModel();
    learning.userChoices = std::make_shared<UserChoices>();
    learning.personal = std::make_shared<PersonalModel>();
    learning.isEnglish = env.isEnglish;
    learning.columnsSpannedBy = Span;
    FakeClient client;
    Controller controller(learning, client);
    assert(learning.userChoices->learnNewWord("ㄨㄟˊ-ㄐㄧ", "圍機"));
    Type(controller, "jo6ru hello");
    assert(learning.userChoices->forget("ㄨㄟˊ-ㄐㄧ", "圍機"));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(HasSuffix(client.committed, "hello") && !Contains(client.committed, "圍機"));
  }

  // Off by default, Caps Lock leaves 中/英 alone.
  controller.handleCapsLock();
  assert(!controller.englishMode());
  // A lock left on does not turn 中 into English: the layout's capital is still the Zhuyin key.
  assert(controller.handleKey(Caps("R")) && controller.isTypingSyllable());
  EscapeAll(controller, client);
  // With its setting on, Caps Lock switches 中/英 on each press; the lock it leaves on does
  // not capitalize.
  settings.set(Setting::kCapsLockToggle, 1);
  controller.handleCapsLock();
  size_t beforeCaps = client.committed.size();
  assert(controller.handleKey(Caps("R")));
  assert(HasSuffix(client.committed, "r") && client.committed.size() == beforeCaps + 1);
  assert(!controller.handleKey(Caps("R", true)));
  controller.handleCapsLock();
  assert(controller.handleKey(Press("r")) && !client.marked.empty());  // back in 中
  EscapeAll(controller, client);
  // Back in 中 with the lock on (after Shift switched), letters are still Zhuyin keys.
  controller.handleCapsLock();
  TapShift(controller);
  assert(controller.handleKey(Caps("R")) && controller.isTypingSyllable());
  EscapeAll(controller, client);
  controller.handleCapsLock();
  TapShift(controller);  // leave it in 中
  assert(!controller.englishMode());
  // With 英文模式 off, neither switch nor the menu's toggle leaves 中.
  settings.set(Setting::kEnglishMode, 0);
  TapShift(controller);
  controller.handleCapsLock();
  controller.toggleMode();
  assert(!controller.englishMode());
  assert(controller.handleKey(Caps("R")) && controller.isTypingSyllable());  // 中 still: the lock types Zhuyin
  assert(controller.handleKey(Press("r")) && controller.isTypingSyllable());
  EscapeAll(controller, client);
  settings.remove(Setting::kEnglishMode);

  // 日, where japanese.txt is beside the dictionary (tools/bigram-trainer/japanese.py): the switch goes
  // 中, 英, 日, and romaji types kana that the lexicon's words take the place of.
  env.japanesePath = (std::filesystem::path(argv[1]).parent_path() / "japanese.txt").string();
  if (std::filesystem::exists(env.japanesePath)) {
    settings.set(Setting::kJapanese, 1);
    TapShift(controller);
    TapShift(controller);
    assert(!controller.englishMode() && client.indicator == "あ半" && ProjectKey::ModeGlyphOf("あ半")->glyph == "あ");
    Type(controller, "k");
    assert(client.marked == "k");  // open letters show as they are
    Type(controller, "anji");
    assert(client.marked == "感じ" || client.marked == "漢字");  // a word of the lexicon, whichever the counts favour
    EscapeAll(controller, client);
    // Down opens a conversion's candidates as a grid, and Up from its first row folds it back, as in 中,
    Type(controller, "kyou ");
    assert(client.panelVisible && client.panel.rows.size() == 1);
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.rows.size() > 1);
    assert(controller.handleKey(Special(ProjectKey::Key::kUp)) && client.panelVisible && client.panel.rows.size() == 1);
    // and Up from the first row leaves the list for the sentence, never wrapping to the last candidate
    assert(controller.handleKey(Special(ProjectKey::Key::kUp)) && (!client.panelVisible || client.panel.rows.empty()));
    assert(!client.marked.empty());
    EscapeAll(controller, client);
    // The cursor goes back into a word, which shows as its kana to give it a place, and the list starts at it, as
    // in 中. From the first word of an open list, Left leaves the list with the cursor a reading back.
    Type(controller, "minamikurihashi");
    for (int i = 0; i < 4; i++) assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(client.marked == "みなみくりはし" && client.caret == 3);
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    {
      const auto& choices = controller.candidates();
      assert(std::find(choices.begin(), choices.end(), "栗橋") != choices.end());
      assert(std::find(choices.begin(), choices.end(), "南栗橋") == choices.end());
    }
    EscapeAll(controller, client);
    Type(controller, "minamikurihashi ");
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert((!client.panelVisible || client.panel.rows.empty()) && client.marked == "みなみくりはし" && client.caret == 6);
    EscapeAll(controller, client);
    // Shorter words from the same start follow the span's own, as in 中, and picking one goes on to the rest:
    // 南 of みなみくりはし, then くりはし's words.
    client.committed.clear();
    Type(controller, "minamikurihashi ");
    {
      const auto& choices = controller.candidates();
      auto south = std::find(choices.begin(), choices.end(), "南");
      assert(south != choices.end() && south != choices.begin());
      controller.choose(static_cast<int>(south - choices.begin()));
      const auto& rest = controller.candidates();
      assert(client.panelVisible && std::find(rest.begin(), rest.end(), "栗橋") != rest.end());
      assert(std::find(rest.begin(), rest.end(), "南") == rest.end());
      EscapeAll(controller, client);
    }
    // Dates and times after the words, as Mozc has them: picking one writes it as it is.
    client.committed.clear();
    Type(controller, "kyou ");
    {
      std::string today = ProjectKey::ConvertMacro("MACRO@DATE_TODAY_SHORT");
      const auto& choices = controller.candidates();
      auto it = std::find(choices.begin(), choices.end(), today);
      assert(it != choices.end() && it != choices.begin());
      controller.choose(static_cast<int>(it - choices.begin()));
      assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && std::exchange(client.committed, "") == today);
    }
    {
      std::string before = ProjectKey::ConvertMacro("MACRO@TIME_NOW_JAPANESE");
      Type(controller, "ima ");
      std::string after = ProjectKey::ConvertMacro("MACRO@TIME_NOW_JAPANESE");  // the minute may turn between
      const auto& choices = controller.candidates();
      assert(std::count(choices.begin(), choices.end(), before) + std::count(choices.begin(), choices.end(), after) > 0);
      assert(choices.front() != before && choices.front() != after);
      EscapeAll(controller, client);
    }
    auto typed = [&](const std::string& keys) {
      Type(controller, keys);
      controller.handleKey(Special(ProjectKey::Key::kReturn));
      return std::exchange(client.committed, "");
    };
    client.committed.clear();
    // っ from a doubled consonant, ん before a consonant, at the end and as nn, ー, and a spelling that waits (chu, chuu).
    assert(typed("kitte") == "切手" && typed("konnnichiha") == "こんにちは" && typed("nihon") == "日本");
    assert(typed("ra-menn") == "ラーメン" && typed("chuugoku") == "中国" && typed("watashihagakuseidesu.") == "私は学生です。");
    // Words that must never go wrong, as Mozc ships only when all of its set pass: a changed lexicon or
    // bigram that breaks one of these is a regression whatever its average does.
    for (const auto& [keys, text] : std::initializer_list<std::pair<const char*, const char*>>{
             {"kinou", "昨日"}, {"gogo", "午後"}, {"kyouhaiitenkidesune.", "今日はいい天気ですね。"},
             {"watashinonamaehatanakadesu.", "私の名前は田中です。"}, {"toukyoueki", "東京駅"}, {"denwabangou", "電話番号"},
             {"yoroshikuonegaishimasu", "よろしくお願いします"}, {"kokodehakimonowokiru", "ここでは着物を着る"},
             {"nihongonobunpou", "日本語の文法"}, {"konpyu-ta-", "コンピューター"}, {"benkyoushiteimasu", "勉強しています"},
             {"daijoubudesuka", "大丈夫ですか"}, {"tomodachi", "友達"}, {"raishuu", "来週"}, {"tokidoki", "時々"}}) {
      assert(typed(keys) == text);
    }
    settings.set(Setting::kJapanese, 2);  // the same in Zhuyin, on 大千's keys: ㄨㄚ ㄊㄚ ㄒㄧ, ㄎㄧ ㄊ ㄊㄝ, ㄌㄚ ㄦ ㄇㄝ ㄣ, ㄋㄧ ㄏㄛ ㄣ
    assert(typed("j8w8vu") == "私" && typed("duww,") == "切手" && typed("x8-a,p") == "ラーメン" && typed("sucip") == "日本");
    // JIS かな on a US keyboard's keys, as Mozc has them: き g, っ Shift+z, て w; ら o, ー Shift+-, め /, ん y;
    // に i, ほ -; the voiced mark [ after its kana (で: w [), わ 0; Shift+. is 。.
    settings.set(Setting::kJapanese, 3);
    assert(typed("gZw") == "切手" && typed("o_/y") == "ラーメン" && typed("i-y>") == "日本。" && typed("w[y0") == "電話");
    settings.set(Setting::kJapanese, 1);
    Type(controller, "kaky");  // two letters open, each as itself
    assert(client.marked == "かky");
    controller.handleKey(Special(ProjectKey::Key::kBackspace));
    assert(client.marked == "かk");
    controller.handleKey(Special(ProjectKey::Key::kBackspace));  // the open letter, then the kana
    assert(client.marked == "か");
    controller.handleKey(Special(ProjectKey::Key::kBackspace));
    assert(client.marked.empty());
    auto pickJapanese = [&](const std::string& value) {
      const auto& choices = controller.candidates();
      auto it = std::find(choices.begin(), choices.end(), value);
      assert(it != choices.end());
      controller.choose(static_cast<int>(it - choices.begin()));
    };
    Type(controller, "kuri ");
    KeyEvent shorten = Special(ProjectKey::Key::kLeft);
    shorten.shift = true;
    assert(controller.handleKey(shorten));
    pickJapanese("苦");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(std::count(controller.candidates().begin(), controller.candidates().end(), "栗") == 0);
    pickJapanese("離");
    assert(client.marked == "苦離");
    assert(typed("") == "苦離");
    settings.set(Setting::kJapaneseTraditional, 1);
    Type(controller, "nihonn");
    assert(client.marked == "にほん");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    pickJapanese("日本");
    assert(typed("") == "日本");
    settings.remove(Setting::kJapaneseTraditional);
    Type(controller, "toukyou");
    auto complete = Special(ProjectKey::Key::kTab);
    complete.shift = true;
    assert(controller.handleKey(complete));
    assert(client.marked == "東京ドーム");
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(client.marked == "東京");
    EscapeAll(controller, client);
    Type(controller, "hashi ");
    pickJapanese("端");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.committed == "端");
    auto reconvert = Special(ProjectKey::Key::kBackspace);
    reconvert.shift = true;
    assert(controller.handleKey(reconvert) && client.committed.empty());
    pickJapanese("橋");
    assert(typed("") == "橋");
    Type(controller, "kyou");
    assert(controller.handleKey(complete) && client.marked.find("年") != std::string::npos);
    EscapeAll(controller, client);
    if (std::filesystem::exists(std::filesystem::path(env.japanesePath).parent_path() / "jmnedict.tsv")) {
      Type(controller, "minamikurihashieki ");
      pickJapanese("南栗橋駅");
      assert(typed("") == "南栗橋駅");
      assert(typed("minamikurihashiekini") == "南栗橋駅に");
    }
    settings.set(Setting::kJapanesePrivate, 1);
    Type(controller, "nihonn");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(!controller.handleKey(reconvert) && client.committed == "日本");
    client.committed.clear();
    settings.remove(Setting::kJapanesePrivate);
    Type(controller, "odosann");
    assert(controller.handleKey(complete) && client.marked == "お土産");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(std::exchange(client.committed, "") == "お土産");
    if (std::filesystem::exists(std::filesystem::path(env.japanesePath).parent_path() / "japanese-context.bin")) {
      auto& context = env.japanese->japaneseContext();
      if (context.hasLexicalCosts()) {
        int alternatives = 0;
        context.visit("き-る", "切る", [&](const auto&) { ++alternatives; });
        assert(alternatives >= 2);
        assert(typed("nidankaininshou") == "二段階認証");
        assert(typed("kouseiroudoushou") == "厚生労働省");
        assert(typed("keishishiteiru") == "軽視している");
        // The sentence model picks among the cheapest paths: かんじをかく is 感じを書く by the costs alone,
        // and 漢字を書く, a little dearer, with a model that favours 漢.
        std::string sentencePath = (TestRoot() / "ControllerTest-japanese-sentence.bin").string();
        WriteSentenceModel(sentencePath, {"感", "漢", "じ", "字", "を", "書", "く"}, "漢");
        auto sentences = std::make_shared<ProjectKey::SentenceModel>();
        assert(sentences->load(sentencePath));
        ProjectKey::JapaneseComposer kanji(env.japanese, nullptr, env.japaneseBigram);
        ProjectKey::JapaneseComposer::InsertKana(kanji, "かんじをかく");
        assert(kanji.text() == "感じを書く");
        kanji.setSentenceModel(sentences);
        assert(kanji.text() == "漢字を書く");
      }
      assert(context.lookup("と-う-き-ょ-う", "東京").names & 2);
      assert(context.lookup("た-な-か", "田中").names & 1);
      assert(!context.lookup("り", "苦離").known);
      Type(controller, "100-0001");
      assert(controller.handleKey(complete) && client.marked == "東京都千代田区千代田");
      EscapeAll(controller, client);
    }
    ClearChoices(env);
    Type(controller, "kanji ");  // Space opens the candidates
    assert(client.panelVisible && Contains(Joined(client.panel.rows[0]), "漢字"));
    assert(std::count(controller.candidates().begin(), controller.candidates().end(), "カンジ") == 1);  // the reading itself, too
    EscapeAll(controller, client);
    // A word picked over the first is remembered: the same reading types it next time.
    Type(controller, "kanji ");
    std::string second = controller.candidates()[1];
    assert(controller.handleKey(Press("2")) && client.marked == second);
    controller.handleKey(Special(ProjectKey::Key::kReturn));
    client.committed.clear();
    assert(typed("kanji") == second);
    ClearChoices(env);
    // F6 to F10 turn the whole composition into hiragana, katakana, half-width katakana, or the letters
    // typed, full- and half-width; Return sends that, Escape goes back to the words.
    auto converted = [&](const std::string& keys, ProjectKey::Key key) {
      Type(controller, keys);
      assert(controller.handleKey(Special(key)));
      std::string shown = client.marked;
      controller.handleKey(Special(ProjectKey::Key::kReturn));
      assert(std::exchange(client.committed, "") == shown);
      return shown;
    };
    assert(converted("purojekuto", ProjectKey::Key::kF7) == "プロジェクト");
    assert(converted("purojekuto", ProjectKey::Key::kF6) == "ぷろじぇくと");
    assert(converted("ga-denn", ProjectKey::Key::kF8) == "ｶﾞｰﾃﾞﾝ");
    assert(converted("kitte", ProjectKey::Key::kF10) == "kitte");
    Type(controller, "a/");  // / is ・, whatever Reading::kOr makes of a / in a syllable's spelling
    assert(client.marked == "あ・");
    EscapeAll(controller, client);
    assert(converted("konnnichiha", ProjectKey::Key::kF9) == "ｋｏｎｎｎｉｃｈｉｈａ");
    // A letter that spells no kana stays as it is, as English typed in 日 does until F10.
    Type(controller, "windows");
    assert(client.marked.ends_with("ws"));  // ウィンド, a word, then the letters
    assert(controller.handleKey(Special(ProjectKey::Key::kF10)) && client.marked == "windows");
    EscapeAll(controller, client);
    Type(controller, "kanji");
    std::string words = client.marked;
    assert(controller.handleKey(Special(ProjectKey::Key::kF7)) && client.marked == "カンジ");
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked == words);
    EscapeAll(controller, client);
    assert(!controller.handleKey(Special(ProjectKey::Key::kF7)));  // nothing to convert: the app's
    // Ctrl 輸入標點 stays off in 日 mode: Ctrl+, commits and passes through.
    settings.set(Setting::kControlPunctuation, 1);
    assert(!controller.handleKey(control(",")) && client.marked.empty());
    Type(controller, "ka");
    std::string kana = client.marked;
    size_t beforeCtrl = client.committed.size();
    assert(!controller.handleKey(control(",")) && client.committed.substr(beforeCtrl) == kana && client.marked.empty());
    settings.set(Setting::kControlPunctuation, 0);
    client.committed.clear();
    // 日's own words, in a file of their own beside the user's Mandarin ones: Shift+Left over a word
    // and Return adds it as shown, and it comes first from then on.
    {
      std::filesystem::path dir = TestRoot() / "ControllerTest-japanese";
      std::error_code mapped;  // Windows keeps the loaded user words open; the next run removes them
      std::filesystem::remove_all(dir, mapped);
      std::filesystem::create_directories(dir);
      std::string savedPath = std::exchange(env.userPhrasesPath, (dir / "phrases.txt").string());
      Type(controller, "kanji ");
      std::string word = controller.candidates()[1];
      assert(controller.handleKey(Press("2")) && client.marked == word);
      KeyEvent shiftLeft = Special(ProjectKey::Key::kLeft);
      shiftLeft.shift = true;
      for (int i = 0; i < 3; i++) controller.handleKey(shiftLeft);
      assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked == word && client.committed.empty());
      EscapeAll(controller, client);
      ClearChoices(env);  // the word, not the choice remembered, now comes first
      assert(typed("kanji") == word);
      assert(!std::filesystem::exists(env.userPhrasesPath));  // the Mandarin file is not written
      std::istringstream added(ReadWholeFile(Utf8(dir / "japanese-phrases.txt")));
      std::string line;
      assert(std::getline(added, line) && line == word + " か-ん-じ");
      // Edited elsewhere (the settings' 編輯…), the file is read again at the next composition.
      std::ofstream(dir / "japanese-phrases.txt") << "カン字 か-ん-じ\n";
      assert(typed("kanji") == "カン字");
      env.userPhrasesPath = savedPath;
      std::filesystem::remove_all(dir, mapped);
    }
    TapShift(controller);  // back to 中, where the keys are Zhuyin's again
    assert(client.indicator == "ㄅ半" && controller.handleKey(Press("r")) && controller.isTypingSyllable());
    EscapeAll(controller, client);
    // After typing, Shift goes back to the mode typed in before, not on to the next.
    TapShift(controller);
    assert(client.indicator == "あ半");
    Type(controller, "ka");
    EscapeAll(controller, client);
    TapShift(controller);
    assert(client.indicator == "ㄅ半");
    // Taps with no key between go on: to the mode left, then round to where they started.
    TapShift(controller);
    assert(client.indicator == "ａ半");
    TapShift(controller);
    assert(client.indicator == "あ半");
    TapShift(controller);
    assert(client.indicator == "ㄅ半");
    // 中 to 英, typing English, and Shift is back in 中.
    Type(controller, "r");
    EscapeAll(controller, client);
    TapShift(controller);
    TapShift(controller);
    assert(client.indicator == "ａ半");
    for (std::string key : {"h", "i"}) controller.handleKey(Press(key));  // the app types them
    TapShift(controller);
    assert(client.indicator == "ㄅ半");
    // Caps Lock switches between 英 and the other mode, 中 or 日; Shift then goes back to where they typed.
    controller.handleCapsLock();
    assert(client.indicator == "ａ半");
    controller.handleCapsLock();
    assert(client.indicator == "ㄅ半");
    TapShift(controller);
    assert(client.indicator == "ａ半");
    TapShift(controller);
    assert(client.indicator == "あ半");
    Type(controller, "ka");
    EscapeAll(controller, client);
    controller.handleCapsLock();
    assert(client.indicator == "ａ半");
    controller.handleCapsLock();
    assert(client.indicator == "あ半");
    controller.handleCapsLock();
    TapShift(controller);  // the Caps Lock switch was not typed in: back to 日
    assert(client.indicator == "あ半");
    TapShift(controller);
    // 英 reached through 日 without typing there: Caps Lock goes back to 中, where they typed.
    Type(controller, "r");
    EscapeAll(controller, client);
    TapShift(controller);
    TapShift(controller);
    assert(client.indicator == "ａ半");
    controller.handleCapsLock();
    assert(client.indicator == "ㄅ半");
    // Without the Shift switch, Caps Lock is the only way to 日: 中, 英, 日 in turn.
    settings.set(Setting::kShiftToggle, 0);
    controller.handleCapsLock();
    assert(client.indicator == "ａ半");
    controller.handleCapsLock();
    assert(client.indicator == "あ半");
    controller.handleCapsLock();
    assert(client.indicator == "ㄅ半");
    settings.remove(Setting::kShiftToggle);

    // Tab among 中, 英 and 日: what was typed in one mode, taken as the keys of another.
    auto toMode = [&](const std::string& label) {
      for (int i = 0; i < 3 && client.indicator != label; i++) TapShift(controller);
      assert(client.indicator == label);
    };
    auto passThrough = [&](const std::string& keys) {  // 英: the app types them
      for (char c : keys) {
        controller.handleKey(c == ' ' ? Special(ProjectKey::Key::kSpace) : Press(std::string(1, c)));
        client.committed += c;
      }
    };
    client.committed.clear();
    // 英 to 日: romaji of 日's words, no English one, takes 日's place before the caret.
    toMode("ａ半");
    passThrough("hello ");
    assert(!client.panelVisible || client.panel.keyHint.empty());  // English stays
    passThrough("kitte");
    assert(client.panel.keyHint == "Tab" && client.panel.replacedText == "kitte" && Joined(client.panel.segments) == "切手");
    assert(controller.willHandleTab(false) && !controller.willHandleTab(true));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed == "hello " && client.marked == "切手" && client.indicator == "あ半");
    EscapeAll(controller, client);
    // Without the switch, 英 comes back once 切手 is sent.
    settings.set(Setting::kTabSwitchesMode, 0);
    toMode("ａ半");
    client.committed.clear();
    passThrough("kitte");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked == "切手");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed == "切手" && client.marked.empty() && client.indicator == "ａ半");
    settings.remove(Setting::kTabSwitchesMode);
    toMode("あ半");
    // 日 to 英: letters of an English word that are no 日 words.
    client.committed.clear();
    Type(controller, "hello");
    assert(client.panel.keyHint == "Tab" && client.panel.segments[0] == "hello");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed == "hello" && client.marked.empty() && client.indicator == "ａ半");
    // Without the switch, 日 stays.
    toMode("あ半");
    client.committed.clear();
    settings.set(Setting::kTabSwitchesMode, 0);
    Type(controller, "hello");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed == "hello" && client.marked.empty() && client.indicator == "あ半");
    settings.remove(Setting::kTabSwitchesMode);
    // 中 to 日: romaji of 日's words that are no Zhuyin syllables.
    client.committed.clear();
    toMode("ㄅ半");
    Type(controller, "kitte");
    assert(client.panel.keyHint == "Tab" && client.panel.segments[0] == "切手");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed.empty() && client.marked == "切手" && client.indicator == "あ半");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.committed == "切手");  // then Tab sends it
    // 日 to 中: 日 keeps the tone keys that end Zhuyin syllables, and Tab makes them 中.
    client.committed.clear();
    Type(controller, "su3cl3");
    std::string preview = client.panel.segments[0];  // 你好, or 祢 as chosen above
    assert(client.panel.keyHint == "Tab" && HasSuffix(preview, "好"));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed.empty() && client.marked == preview && client.indicator == "ㄅ半");
    EscapeAll(controller, client);
    // No offer: Zhuyin typed in 中, 日 that is a word, romaji in 英 that is English or no word.
    Type(controller, "su3");
    assert(client.panel.keyHint != "Tab" || client.panel.replacedText.empty());
    EscapeAll(controller, client);
    toMode("あ半");
    Type(controller, "kanji");
    assert(client.panel.replacedText.empty());
    EscapeAll(controller, client);
    toMode("ａ半");
    passThrough(" hello zzkk");
    assert(!controller.willHandleTab(false));
    client.committed += " X";  // a letter the run doesn't hold, as Shift cuts the O of Osaka
    passThrough("kitte");
    assert(!controller.willHandleTab(false) && (!client.panelVisible || client.panel.keyHint.empty()));
    client.committed.clear();
    toMode("ㄅ半");
    // Shift still switches 中 and 日 without English. Caps Lock stays available for capitals.
    settings.set(Setting::kEnglishMode, 0);
    TapShift(controller);
    assert(client.indicator == "あ半" && !controller.englishMode());
    controller.handleCapsLock();
    assert(client.indicator == "あ半");
    TapShift(controller);
    assert(client.indicator == "ㄅ半");
    settings.remove(Setting::kEnglishMode);
    // 日文 alone: 日 from the start, and the switch goes 日, 英, 日.
    settings.set(Setting::kTraditionalChinese, 0);
    controller.showMode();
    assert(client.indicator == "あ半" && typed("kitte") == "切手");
    TapShift(controller);
    assert(client.indicator == "ａ半");
    TapShift(controller);
    assert(client.indicator == "あ半");
    controller.handleCapsLock();  // with no 中, Caps Lock too goes between 日 and 英
    assert(client.indicator == "ａ半");
    controller.handleCapsLock();
    assert(client.indicator == "あ半");
    settings.remove(Setting::kTraditionalChinese);
    toMode("ㄅ半");  // 繁體中文 on again: 中 is back in the switch
    Type(controller, "r");
    EscapeAll(controller, client);
    // A front end with an English page of its own (iOS's ABC) switches 中 and 日 itself.
    assert(controller.setJapaneseMode(true) && typed("kitte") == "切手");
    assert(controller.setJapaneseMode(true) && controller.handleKey(Press("r")) && !controller.isTypingSyllable());
    EscapeAll(controller, client);
    assert(controller.setJapaneseMode(false) && controller.handleKey(Press("r")) && controller.isTypingSyllable());
    EscapeAll(controller, client);
    settings.remove(Setting::kJapanese);
    client.committed.clear();
  }

  // Turning 英文模式 off while already in 英 immediately resets the mode and badge to ㄅ,
  // including when showing mode, toggling full-width/simplified, or switching apps under kModePerApp.
  TapShift(controller);
  assert(controller.englishMode() && client.indicator == "ａ半");
  settings.set(Setting::kEnglishMode, 0);
  assert(!controller.englishMode() && ProjectKey::ModeLabel(env) == "ㄅ半");
  assert(ProjectKey::ModeGlyphOf("ㄅ半")->glyph == "繁" && ProjectKey::ModeGlyphOf("ㄅ半")->fill == 0.5f);
  assert(ProjectKey::ModeGlyphOf("Ａ全簡")->glyph == "A" && ProjectKey::ModeGlyphOf("Ａ全簡")->fill == 1.0f);
  assert(ProjectKey::ModeGlyphOf("ａ全簡")->glyph == "a" && ProjectKey::ModeGlyphOf("ａ全簡")->fill == 1.0f);
  assert(ProjectKey::ModeGlyphOf("拼半簡")->glyph == "簡");
  assert(!ProjectKey::ModeGlyphOf("無法使用麥克風") && !ProjectKey::ModeGlyphOf("錄音中"));
  // Caps Lock distinguishes uppercase (Ａ -> A) from lowercase (ａ -> a) in English mode when not switching 中/英.
  settings.set(Setting::kCapsLockToggle, 0);
  settings.set(Setting::kEnglishMode, 1);
  env.englishMode = true;
  controller.handleCapsLock(true);
  assert(client.indicator == "Ａ半" && ProjectKey::ModeGlyphOf(client.indicator)->glyph == "A");
  controller.handleCapsLock(false);
  assert(client.indicator == "ａ半" && ProjectKey::ModeGlyphOf(client.indicator)->glyph == "a");
  // #88: half-width English passes the entire word through to the application.
  for (char c : std::string("hello-world")) assert(!controller.handleKey(Press(std::string(1, c))));
  assert(!controller.isComposing());
  // When Caps Lock is repurposed as the 中/英 switch, letters stay lowercase so English mode shows ａ even with capsLock on.
  settings.set(Setting::kCapsLockToggle, 1);
  controller.setCapsLock(true);
  assert(ProjectKey::ModeLabel(env) == "ａ半");
  controller.setCapsLock(false);
  settings.set(Setting::kEnglishMode, 0);
  controller.showMode();
  assert(!controller.englishMode() && client.indicator == "ㄅ半");
  controller.toggleFullWidth();
  assert(!controller.englishMode() && client.indicator == "ㄅ全");
  controller.toggleFullWidth();
  assert(!controller.englishMode() && client.indicator == "ㄅ半");
  settings.set(Setting::kSimplified, 1);
  controller.toggleSimplified();
  assert(!controller.englishMode() && client.indicator == "ㄅ半繁");
  settings.remove(Setting::kSimplified);
  settings.remove(Setting::kTraditional);
  settings.remove(Setting::kEnglishMode);
  {
    settings.set(Setting::kModePerApp, 1);
    FakeClient otherClient;
    Controller other(env, otherClient);
    controller.setApp("com.example.english");
    other.setApp("com.example.chinese");
    controller.showMode();
    TapShift(controller);
    assert(controller.englishMode() && client.indicator == "ａ半");
    other.showMode();
    assert(!other.englishMode() && otherClient.indicator == "ㄅ半");
    settings.set(Setting::kEnglishMode, 0);
    controller.showMode();
    assert(!controller.englishMode() && client.indicator == "ㄅ半");
    settings.remove(Setting::kEnglishMode);
    settings.remove(Setting::kModePerApp);
    controller.showMode();
    controller.setApp({});
  }
  // With 英文模式 off, 注音轉英文 (Tab) converts the word without switching to 英 or showing Ａ.
  settings.set(Setting::kEnglishMode, 0);
  client.indicator.clear();
  assert(!controller.willHandleTab(false) && !controller.willHandleTab(true));
  Type(controller, "hello");
  assert(controller.willHandleTab(false) && controller.willHandleTab(true));
  assert(controller.handleKey(Special(Key::kTab)));
  assert(!controller.willHandleTab(false) && !controller.willHandleTab(true));
  assert(HasSuffix(client.committed, "hello") && !controller.englishMode() && client.indicator.empty());
  assert(controller.handleKey(Press("r")) && controller.isTypingSyllable());
  assert(controller.willHandleTab(false) && controller.willHandleTab(true));
  EscapeAll(controller, client);
  settings.remove(Setting::kEnglishMode);
  // willHandleTab in 英 mode: true only for plain Tab when Zhuyin with a tone is pending and enabled.
  TapShift(controller);
  assert(controller.englishMode() && client.indicator == "ａ半");
  assert(!controller.willHandleTab(false) && !controller.willHandleTab(true));
  for (char c : std::string("hello")) {
    assert(!controller.handleKey(Press(std::string(1, c))));
    client.committed.push_back(c);
  }
  assert(!controller.willHandleTab(false) && !controller.willHandleTab(true));
  for (char c : std::string(" ji3")) {
    assert(!controller.handleKey(Press(std::string(1, c))));
    client.committed.push_back(c);
  }
  assert(controller.willHandleTab(false) && !controller.willHandleTab(true));
  settings.set(Setting::kEnglishToZhuyin, 0);
  assert(!controller.willHandleTab(false));
  settings.remove(Setting::kEnglishToZhuyin);
  // If textBeforeCaret() does not match the typed Zhuyin (e.g. terminal/non-replaceable client),
  // willHandleTab stays false in 英 mode.
  std::string savedCommitted = client.committed;
  assert(!controller.handleKey(Special(Key::kReturn)));
  client.committed = "other";
  for (char c : std::string("ji3")) assert(!controller.handleKey(Press(std::string(1, c))));
  assert(!controller.willHandleTab(false));
  // With matching text before the caret, willHandleTab is true; Tab converts to composing and Escape clears it.
  assert(!controller.handleKey(Special(Key::kReturn)));
  client.committed = savedCommitted + " ";
  for (char c : std::string("ji3")) {
    assert(!controller.handleKey(Press(std::string(1, c))));
    client.committed.push_back(c);
  }
  assert(controller.willHandleTab(false));
  assert(controller.handleKey(Special(Key::kTab)));
  assert(!controller.englishMode() && client.marked == "我");
  assert(controller.willHandleTab(false));
  EscapeAll(controller, client);
  assert(!controller.willHandleTab(false));
  client.committed = savedCommitted;
  TapShift(controller);
  assert(controller.englishMode());
  TapShift(controller);
  assert(!controller.englishMode() && client.indicator == "ㄅ半");
  settings.remove(Setting::kCapsLockToggle);

  // Losing focus commits; the app ending the composition drops it.
  Type(controller, "rup ");
  controller.deactivate();
  assert(client.marked.empty() && !controller.isComposing());
  Type(controller, "rup ");
  controller.reset();
  assert(!controller.isComposing());

  // What the user typed: a commit teaches env.personal while choices are remembered, and
  // clearing the choices forgets it too.
  env.personal = std::make_shared<PersonalModel>();
  client.marked.clear();  // reset() above left the app's marked text to the app
  Type(controller, "ji3ap7");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && !env.personal->empty());
  ClearChoices(env);
  assert(env.personal->empty());
  // A controller without personal neither learns nor ranks by it.
  {
    FakeClient sandboxed;
    Controller other(env, sandboxed, false);
    Type(other, "ji3ap7");
    assert(other.handleKey(Special(ProjectKey::Key::kReturn)) && env.personal->empty());
  }
  settings.set(Setting::kRememberChoices, 0);
  Type(controller, "ji3ap7");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && env.personal->empty());
  settings.remove(Setting::kRememberChoices);

  // 簡拼 off, the default: Zhuyin keys edit the open syllable until it is a whole one, and then
  // chain without tones; a lone symbol stands for no syllable.
  settings.remove(Setting::kAbbreviated);
  Type(controller, "ja");  // ㄨ is a whole syllable (無, 五...), so ㄇ starts the next; never 我ㄇ
  assert(HasSuffix(client.marked, "ㄇ") && !Contains(client.marked, "我"));
  EscapeAll(controller, client);
  Type(controller, "1q");  // ㄅ then ㄆ is ㄆ
  assert(client.marked == "ㄆ");
  EscapeAll(controller, client);
  Type(controller, "su");  // no guess row for the open syllable, which would come and go with each key
  assert(client.marked == "ㄋㄧ" && !client.panelVisible);
  Type(controller, "c");  // ㄋㄧ is whole, so ㄏ starts the next syllable
  assert(HasSuffix(client.marked, "ㄏ") && Utf16Length(client.marked) == 2);
  EscapeAll(controller, client);
  // ㄖㄣㄨㄟ without tones: Tab sends a word for each, ㄨㄟ last too.
  Type(controller, "bpjo");
  assert(HasSuffix(client.marked, "ㄨㄟ") && controller.handleKey(Special(ProjectKey::Key::kTab)));
  assert(client.marked.empty() && !Contains(client.committed.substr(client.committed.size() - 6), "ㄨ"));
  // Enter 鍵: Enter sends ㄨㄟ as its Zhuyin (0), or a word for it as Tab does (1), which then shows
  // as it is typed: what Enter sends.
  client.committed.clear();
  Type(controller, "bpjo");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && HasSuffix(client.committed, "ㄨㄟ"));
  settings.set(Setting::kReturnAction, 1);
  client.committed.clear();
  Type(controller, "bpjo");
  assert(!Contains(client.marked, "ㄨ"));
  std::string shownBeforeReturn = client.marked;
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked.empty());
  assert(!client.committed.empty() && client.committed == shownBeforeReturn);
  client.committed.clear();
  Type(controller, "su3cl");  // ㄋㄧˇ ㄏㄠ
  assert(client.marked == "你好");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed == "你好");
  Type(controller, "su3c");  // without 簡拼, ㄏ alone is no syllable yet
  assert(client.marked == "你ㄏ");
  EscapeAll(controller, client);
  settings.remove(Setting::kReturnAction);
  // Once a syllable ends, the panel shows its word and stays while the next one is typed.
  Type(controller, "su3c");
  assert(client.marked == "你ㄏ" && client.panelVisible && client.panel.rows[0][0] == "你");
  assert(client.caret == 2 && client.panelCaret == 1);
  Type(controller, "l");
  assert(client.marked == "你ㄏㄠ" && client.caret == 3 && client.panelCaret == 1);
  Type(controller, "3");
  assert(client.caret == 2 && client.panelCaret == 2);
  EscapeAll(controller, client);
  // A key in the place a whole syllable ends in replaces what is there, as in an ordinary Zhuyin
  // input method; with 省略聲調, it starts the next syllable.
  Type(controller, "suj");  // ㄋㄧ then ㄨ
  assert(client.marked == "ㄋㄨ");
  EscapeAll(controller, client);
  Type(controller, "g2");  // ㄕ then ㄉ
  assert(client.marked == "ㄉ" && client.panelCaret == 0);
  EscapeAll(controller, client);
  settings.set(Setting::kOmitTones, 1);
  Type(controller, "suj");
  assert(HasSuffix(client.marked, "ㄨ") && Utf16Length(client.marked) == 2 && client.marked != "ㄋㄨ");
  EscapeAll(controller, client);
  Type(controller, "g2");
  assert(HasSuffix(client.marked, "ㄉ") && Utf16Length(client.marked) == 2);
  EscapeAll(controller, client);
  settings.remove(Setting::kOmitTones);
  settings.set(Setting::kAbbreviated, 1);
  Type(controller, "ja");
  assert(client.marked == "我ㄇ" && client.panelCaret == 1);
  EscapeAll(controller, client);
  // A tone ends the syllable but not the panel: it shows the word just typed, without
  // digits, rather than fading out until the next key. Arrows put it away.
  Type(controller, "ji3");
  assert(client.marked == "我" && client.panelVisible && client.panel.rows[0][0] == "我" && client.panel.selectedRow == -1);
  // Folded as when choosing: more rows of words behind it show as the page label (a chevron).
  std::string typingPage = client.panel.pageLabel;
  assert(!typingPage.empty() && !client.panel.expanded);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.pageLabel == typingPage);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  Type(controller, "ap7");
  assert(client.marked == "我們" && client.panelVisible && client.panel.rows[0][0] == "我們");
  controller.handleKey(Special(ProjectKey::Key::kLeft));
  assert(!client.panelVisible || client.panel.rows.empty());
  EscapeAll(controller, client);
  // A learned word can outrank the user dictionary's first choice in the composition.
  {
    MemorySettings prefs;
    Environment local;
    local.settings = &prefs;
    local.lm = std::make_shared<Lexicon>();
    local.lm->loadLanguageModel(argv[1]);
    local.userModel = ProjectKey::NewUserModel();
    local.userPhrasesPath = (TestRoot() / "ControllerTest-ranking.txt").string();
    std::ofstream(local.userPhrasesPath) << "倒 ㄉㄠˇ\n";
    FakeClient field;
    Controller input(local, field);
    Type(input, "2l3");
    assert(field.marked == "倒");
    auto original = field.panel.rows[0];
    assert(input.handleKey(Special(ProjectKey::Key::kDown)));
    auto it = std::find(input.candidates().begin(), input.candidates().end(), "島");
    assert(it != input.candidates().end());
    input.choose(static_cast<int>(it - input.candidates().begin()));
    assert(field.marked == "島" && field.panel.rows[0] == original);
    EscapeAll(input, field);
    Type(input, "2l3");
    auto predicted = std::find(original.begin(), original.end(), "島");
    assert(predicted != original.end());
    std::rotate(original.begin(), predicted, predicted + 1);
    assert(field.marked == "島" && field.panel.rows[0] == original && field.panel.selection == 0);
    assert(input.handleKey(Special(ProjectKey::Key::kDown)));
    assert(field.panel.rows[0] == original && field.panel.selection == 0);
    assert(input.handleKey(Special(ProjectKey::Key::kRight)));
    assert(field.panel.rows[0] == original && field.panel.selection == 1);
    assert(input.handleKey(Press("2")) && field.marked == "倒");
    EscapeAll(input, field);
    // The same prediction leads both the typing row and the numbered grid in a sentence.
    std::ofstream(local.userPhrasesPath) << "島式 ㄉㄠˇ-ㄕˋ\n";
    prefs.set(Setting::kCandidatePosition, 1);
    Type(input, "vu84au04s84ek7el3t/62l3g4");
    assert(HasSuffix(field.marked, "島式") && field.panel.rows[0][0] == "島式" && field.panel.selection == 0);
    assert(input.handleKey(Special(ProjectKey::Key::kDown)));
    assert(input.candidates().size() >= 2 && input.candidates()[0] == "島式" && input.candidates()[1] == "倒是");
    assert(input.handleKey(Press("1")) && HasSuffix(field.marked, "島式"));
    std::filesystem::remove(local.userPhrasesPath);
  }
  // When set, the keypad's 1-6 pick from the row shown while typing, and typing goes on;
  // on the main row they are Zhuyin keys (2 is ㄉ), and when not picking, the keypad types
  // digits and operators directly instead of Zhuyin or punctuation.
  auto Numpad = [](std::string characters) {
    KeyEvent event = Press(std::move(characters));
    event.numpad = true;
    return event;
  };
  KeyEvent keypad = Numpad("2");
  settings.set(Setting::kKeypadPicks, 1);
  Type(controller, "su3");
  std::vector<std::string> firstRow = client.panel.rows[0];
  std::string picked = firstRow[1];
  assert(picked != "你" && client.panel.selection == 0 && controller.handleKey(keypad));
  // Picking candidate 2 keeps the typing row's order instead of swapping 1 and 2,
  // and slides the highlight box to index 1.
  assert(client.marked == picked && client.panelVisible && client.panel.selectedRow == -1);
  assert(client.panel.rows[0] == firstRow && client.panel.selection == 1);
  // Pressing numpad 1 picks the original candidate 1 back and slides the box back to 0;
  // pressing numpad 2 again re-selects candidate 2, and opening choosing keeps the same order.
  assert(controller.handleKey(Numpad("1")));
  assert(client.marked == firstRow[0] && client.panel.rows[0] == firstRow && client.panel.selection == 0);
  assert(controller.handleKey(keypad));
  assert(client.marked == picked && client.panel.rows[0] == firstRow && client.panel.selection == 1);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.selectedRow == 0 && client.panel.selection == 1 && client.panel.rows[0] == firstRow);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.marked == picked && (!client.panelVisible || client.panel.selectedRow == -1));
  Type(controller, "2");
  assert(client.marked == picked + "ㄉ");
  EscapeAll(controller, client);
  // With KeypadPicks off, numpad 2 commits and types "2" instead of ㄉ.
  settings.set(Setting::kKeypadPicks, 0);
  Type(controller, "su3");
  before = client.committed.size();
  assert(controller.handleKey(keypad) && client.marked.empty());
  assert(client.committed.substr(before) == picked + "2");  // the choice above is remembered
  // Idle in Chinese mode: numpad digits and operators pass through in half-width, or type full-width.
  for (std::string key : {"0", "1", "2", "3", "5", "8", "9", "+", "-", "*", "/", "."}) {
    assert(!controller.handleKey(Numpad(key)) && client.marked.empty());
  }
  controller.toggleFullWidth();
  before = client.committed.size();
  assert(controller.handleKey(Numpad("1")) && controller.handleKey(Numpad("-")) && controller.handleKey(Numpad(".")));
  assert(client.committed.substr(before) == "１－．" && client.marked.empty());
  controller.toggleFullWidth();
  // With KeypadPicks on: keys outside the typing row (0, operators), or without a typing row, commit and type themselves.
  settings.set(Setting::kKeypadPicks, 1);
  Type(controller, "su3");
  before = client.committed.size();
  assert(controller.handleKey(Numpad("0")) && client.marked.empty());
  assert(client.committed.substr(before) == picked + "0");
  Type(controller, "su3");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
  before = client.committed.size();
  assert(controller.handleKey(Numpad("2")) && client.marked.empty());
  assert(client.committed.substr(before) == picked + "2");
  // While choosing, numpad 0 leaves choosing, commits, and types "0" instead of ㄢ.
  Type(controller, "su3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  before = client.committed.size();
  assert(controller.handleKey(Numpad("0")) && client.marked.empty());
  assert(client.committed.substr(before) == picked + "0");
  // When the app types unhandled keys (macOS / Linux), numpad commits and returns false so the app types it.
  env.appTypesUnhandledKeys = true;
  Type(controller, "su3");
  before = client.committed.size();
  assert(!controller.handleKey(Numpad("-")) && client.marked.empty());
  assert(client.committed.substr(before) == picked);
  env.appTypesUnhandledKeys = false;
  // In Pinyin mode, numpad digits type numbers instead of tone keys.
  settings.set(Setting::kKeyboardLayout, 5);
  assert(!controller.handleKey(Numpad("3")) && client.marked.empty());
  settings.set(Setting::kKeypadPicks, 0);
  Type(controller, "ni");
  assert(controller.isTypingSyllable());
  before = client.committed.size();
  assert(controller.handleKey(Numpad("3")) && client.marked.empty() && !controller.isTypingSyllable());
  assert(HasSuffix(client.committed.substr(before), "3"));
  // The open composition is committed as the Space key would commit it (the sentence, not the letters shown), then the digit.
  before = client.committed.size();
  Type(controller, "ni3 ");
  std::string sentence = client.committed.substr(before);
  Type(controller, "ni3");
  before = client.committed.size();
  assert(controller.handleKey(Numpad("1")) && client.marked.empty());
  assert(client.committed.substr(before) == sentence + "1");
  settings.set(Setting::kKeyboardLayout, 0);

  // Choosing the word before the cursor, as macOS does, the shorter candidates end at the cursor:
  // 打字 offers 自 for its ㄗˋ, which replaces that syllable alone.
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "283y4");
  assert(client.marked == "打字" && controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& endings = controller.candidates();
  auto self = std::find(endings.begin(), endings.end(), "自");
  assert(self != endings.end() && std::find(endings.begin(), endings.end(), "打") == endings.end());
  controller.choose(static_cast<int>(self - endings.begin()));
  assert(HasSuffix(client.marked, "自") && Utf16Length(client.marked) == 2);
  EscapeAll(controller, client);
  // With the cursor inside the word, the word before it is the part before the cursor: 今 of 今|天.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& firsts = controller.candidates();
  auto gold = std::find(firsts.begin(), firsts.end(), "金");
  assert(gold != firsts.end() && std::find(firsts.begin(), firsts.end(), "今天") == firsts.end());
  controller.choose(static_cast<int>(gold - firsts.begin()));
  assert(client.marked == "金天");
  EscapeAll(controller, client);
  // Explicit fourth tones constrain both the whole word and its suffix.
  Type(controller, "vu4104");
  assert(client.marked == "系辦");
  assert(client.panelVisible && !client.panel.rows.empty() && client.panel.selection == 0 &&
         client.panel.rows[0][0] == "系辦");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const std::vector<std::string>& tones = controller.candidates();
  assert(client.panel.selection == 0 && !tones.empty() && tones.front() == "系辦");
  for (const char* word : {"戲班", "西半", "攜伴", "班"}) {
    assert(std::find(tones.begin(), tones.end(), word) == tones.end());
  }
  auto half = std::find(tones.begin(), tones.end(), "半");
  assert(half != tones.end());
  controller.choose(static_cast<int>(half - tones.begin()));
  assert(client.marked == "系半");
  EscapeAll(controller, client);
  settings.remove(Setting::kCandidatePosition);

  // Tab sends the sentence as the proof row has it, which ends in the Tab keycap: 你好 for 你ㄏㄠ.
  settings.set(Setting::kAbbreviated, 1);
  settings.set(Setting::kProofPreview, 0);  // always show the proof row
  Type(controller, "sucl");
  assert(client.marked == "你ㄏㄠ" && client.panel.showsProof && client.panel.keyHint == "Tab");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && HasSuffix(client.committed, "你好") && client.marked.empty());
  // While Tab offers English, in a window of its own, Shift+Tab sends the sentence.
  env.hintWindow = true;
  Type(controller, "ja");
  assert(client.hint && client.panel.keyHint == "Shift+Tab");
  KeyEvent shiftTab = Special(ProjectKey::Key::kTab);
  shiftTab.shift = true;
  assert(controller.handleKey(shiftTab) && HasSuffix(client.committed, "我們") && client.marked.empty());
  env.hintWindow = false;
  settings.remove(Setting::kProofPreview);

  // A downloaded release newer than the bundled models replaces them on the next composition;
  // older releases go, a download in progress stays, and a release without data.txt is refused.
  {
    namespace fs = std::filesystem;
    fs::path root = TestRoot() / "ControllerTest-models";
    fs::remove_all(root);
    auto release = [&](const fs::path& dir, const char* version, bool data) {
      fs::create_directories(dir);
      if (data) fs::copy_file(argv[1], dir / "data.txt");
      std::ofstream(dir / "models-version.txt") << version << "\n";
    };
    fs::path bundled = root / "bundled", downloaded = root / "downloaded";
    release(bundled, "2026-01-01", true);
    // Not in releases: the bundled one always serves.
    fs::copy_file(fs::path(argv[1]).parent_path() / "associated-phrases-v2.txt", bundled / "associated-phrases-v2.txt");
    fs::copy_file(fs::path(__FILE__).parent_path() / "../../data/english-words.txt", bundled / "english-words.txt");
    release(downloaded / "2025-12-01", "2025-12-01", true);
    release(downloaded / "2026-03-01.partial", "2026-03-01", true);
    release(downloaded / "2026-04-01", "2026-04-01", false);
    unsigned loads = env.models;
    std::shared_ptr<Lexicon> before = env.lm;
    assert(!UseNewestModels(env, bundled.string(), downloaded.string()));
    assert(env.lm == before && env.models == loads);
    Environment starting;  // at start, with nothing to keep, the bundled models serve instead
    assert(UseNewestModels(starting, bundled.string(), downloaded.string()) && starting.lm && starting.lm->isDataModelLoaded());
    assert(starting.isEnglish && starting.isEnglish("hello world") && !starting.isEnglish("helo"));
    fs::remove_all(downloaded / "2026-04-01");
    release(downloaded / "2026-02-01", "2026-02-01", true);
    assert(ModelsDirectory(bundled, downloaded) == downloaded / "2026-02-01");
    assert(NewestDownload(downloaded) == downloaded / "2026-02-01");
    assert(NewestDownload(root / "none").empty());
    // The retired advanced model folder beside downloaded models is removed automatically.
    fs::create_directories(root / "advanced" / "2026-01-01");
    std::ofstream(root / "advanced" / "2026-01-01" / "advanced.gguf") << "retired";
    assert(UseNewestModels(env, bundled.string(), downloaded.string()));
    assert(!fs::exists(root / "advanced"));
    assert(env.lm != before && env.models == loads + 1 && env.lm->isAssociatedPhrasesV2Loaded());
    // The new lexicon has the dates and times, which the tests below do without, as above.
    assert(env.lm->convertMacro("MACRO@THIS_YEAR_PLAIN").ends_with("年"));
    env.lm->setMacroConverter(nullptr);
    assert(!fs::exists(downloaded / "2025-12-01") && fs::exists(downloaded / "2026-03-01.partial"));
    Type(controller, "ji3");
    assert(client.marked == "我");
    EscapeAll(controller, client);
    std::error_code mapped;  // Windows keeps the loaded release open; the next run removes it
    fs::remove_all(root, mapped);
  }

  // The user's own words win, with tones or without, from the next composition after the file
  // is written; removing the file takes them out again.
  env.userPhrasesPath = TestRoot().string() + "/ControllerTest-phrases.txt";
  std::filesystem::remove(env.userPhrasesPath);
  Type(controller, "vul3ru04");
  assert(client.marked != "鍵小");
  EscapeAll(controller, client);
  std::ofstream(env.userPhrasesPath) << "# 詞 注音\n鍵小 ㄒㄧㄠˇ-ㄐㄧㄢˋ\n鍵小鍵 ㄒㄧㄠˇ-ㄐㄧㄢˋ-ㄒㄧㄠˇ\n";
  Type(controller, "vul3ru04");
  assert(client.marked == "鍵小");
  EscapeAll(controller, client);
  Type(controller, "vulru0vul3");  // a reading only the user's words have, the first two without tones
  assert(client.marked == "鍵小鍵");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);
  Type(controller, "vul3ru04");
  assert(client.marked != "鍵小");
  EscapeAll(controller, client);
  // A reading spelled in the romanization typed with, without tones standing for any: read again when the layout
  // changes, and of no effect in a Zhuyin one.
  std::ofstream(env.userPhrasesPath) << "鍵小 xiao-jian\n";
  settings.set(Setting::kKeyboardLayout, 5);
  for (const char* keys : {"xiaojian ", "xiao2jian3 "}) {
    size_t typedBefore = client.committed.size();
    Type(controller, keys);
    assert(client.committed.substr(typedBefore) == "鍵小");
  }
  settings.set(Setting::kKeyboardLayout, 0);
  Type(controller, "vul3ru04");
  assert(client.marked != "鍵小");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  // Word-only user phrases (#51): inferred automatically in Zhuyin and Pinyin layouts,
  // included in DictationWords, reporting unreadable characters in the proof row, and
  // supported in exclude-phrases.txt as well.
  {
    std::ofstream(env.userPhrasesPath) << "林曉楓\n小音樂廳\n";
    Type(controller, "xup6vul3z/ ");
    assert(client.marked == "林曉楓");
    EscapeAll(controller, client);

    auto words = DictationWords(env);
    assert(std::find(words.begin(), words.end(), "林曉楓") != words.end());
    assert(std::find(words.begin(), words.end(), "小音樂廳") != words.end());

    settings.set(Setting::kKeyboardLayout, 5);
    for (auto [keys, expected] :
         {std::pair{"linxiaofeng ", "林曉楓"}, std::pair{"xiaoyinyueting ", "小音樂廳"}}) {
      size_t typedBefore = client.committed.size();
      Type(controller, keys);
      assert(client.committed.substr(typedBefore) == expected);
    }
    settings.set(Setting::kKeyboardLayout, 0);

    std::ofstream(env.userPhrasesPath) << "林X楓\n";
    assert(controller.handleKey(Press("j")));
    assert(controller.panel() && !controller.panel()->segments.empty() &&
           controller.panel()->segments[0] == "自訂詞第 1 行的「X」查不到讀音，請手動附上注音，否則不會出現" &&
           controller.panel()->keyHint.empty());
    EscapeAll(controller, client);
    std::filesystem::remove(env.userPhrasesPath);

    std::string wordOnlyExcluded =
        (std::filesystem::path(env.userPhrasesPath).parent_path() / "exclude-phrases.txt").string();
    std::ofstream(wordOnlyExcluded) << "我\n";
    Type(controller, "ji3");
    assert(client.marked != "我");
    EscapeAll(controller, client);
    std::filesystem::remove(wordOnlyExcluded);
    Type(controller, "ji3");
    assert(client.marked == "我");
    EscapeAll(controller, client);
  }

  // Shift+Space switches full-width: letters, symbols and spaces outside a composition, in 中 and
  // in 英, are typed full-width until it is pressed again.
  KeyEvent shiftSpace = Special(ProjectKey::Key::kSpace);
  shiftSpace.shift = true;
  assert(controller.handleKey(shiftSpace) && client.indicator == "ㄅ全");
  client.committed.clear();
  assert(controller.handleKey(Shifted("A")) && client.committed == "Ａ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed == "Ａ　");
  Type(controller, "ji3");  // zhuyin keys still compose
  assert(client.marked == "我");
  EscapeAll(controller, client);
  TapShift(controller);
  assert(controller.handleKey(Press("a")) && Contains(client.committed, "ａ"));
  TapShift(controller);
  assert(controller.handleKey(shiftSpace) && client.indicator == "ㄅ半");
  assert(!controller.handleKey(Special(ProjectKey::Key::kSpace)));
  // #37: suppress the split without disabling width switching or changing typed output.
  settings.set(Setting::kShowWidthFill, 0);
  assert(controller.handleKey(shiftSpace) && env.fullWidth && client.indicator == "ㄅ");
  assert(ModeGlyphOf(client.indicator)->fill == 0);
  client.committed.clear();
  assert(controller.handleKey(Shifted("A")) && client.committed == "Ａ");
  TapShift(controller);
  assert(client.indicator == "ａ" && ModeGlyphOf(client.indicator)->fill == 0);
  assert(controller.handleKey(shiftSpace) && !env.fullWidth && client.indicator == "ａ");
  TapShift(controller);
  assert(client.indicator == "ㄅ" && ModeGlyphOf(client.indicator)->fill == 0);
  settings.remove(Setting::kShowWidthFill);
  assert(controller.handleKey(shiftSpace) && client.indicator == "ㄅ全");
  assert(controller.handleKey(shiftSpace) && client.indicator == "ㄅ半");
  settings.set(Setting::kFullWidthToggle, 0);  // turned off, it is the plain space again
  assert(!controller.handleKey(shiftSpace) && client.indicator == "ㄅ半");
  TapShift(controller);
  assert(client.indicator == "ａ" && ModeGlyphOf(client.indicator)->fill == 0);
  TapShift(controller);
  assert(client.indicator == "ㄅ" && ModeGlyphOf(client.indicator)->fill == 0);
  assert(ModeGlyphOf("拼簡")->glyph == "簡" && ModeGlyphOf("拼簡")->fill == 0);
  assert(ModeGlyphOf("ㄅ繁")->glyph == "繁" && ModeGlyphOf("あ")->fill == 0);
  assert(!ModeGlyphOf("あ簡") && !ModeGlyphOf("ㄅ全半"));
  controller.toggleFullWidth();
  assert(!env.fullWidth);
  settings.remove(Setting::kFullWidthToggle);

  // 空白鍵 (#20): with a composition, Space opens the candidates (0), commits and types a space (1),
  // commits as Tab does (2), or does nothing (3); a syllable still pending takes it as the first tone.
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.panelVisible && client.panel.selectedRow >= 0);
  EscapeAll(controller, client);
  settings.set(Setting::kSpaceAction, 1);
  client.committed.clear();
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed == "我 " && client.marked.empty());
  settings.set(Setting::kSpaceAction, 2);
  client.committed.clear();
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed == "我" && client.marked.empty());
  settings.set(Setting::kSpaceAction, 3);
  client.committed.clear();
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed.empty() && client.marked == "我");
  assert(!client.panelVisible || client.panel.selectedRow == -1);
  Type(controller, "w8");  // ㄊㄚ, pending: Space is its first tone, whatever the setting
  assert(controller.isTypingSyllable());
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && !controller.isTypingSyllable() && client.committed.empty());
  EscapeAll(controller, client);
  settings.remove(Setting::kSpaceAction);

  // A word in exclude-phrases.txt, beside the user's words, is no longer offered; removing the
  // file brings it back, though phrases.txt itself does not exist.
  std::string excludedPath = (std::filesystem::path(env.userPhrasesPath).parent_path() / "exclude-phrases.txt").string();
  Type(controller, "ji3");
  assert(client.marked == "我");
  EscapeAll(controller, client);
  std::ofstream(excludedPath) << "# 詞 注音\n我 ㄨㄛˇ\n";
  Type(controller, "ji3");
  assert(client.marked != "我");
  EscapeAll(controller, client);
  std::filesystem::remove(excludedPath);
  Type(controller, "ji3");
  assert(client.marked == "我");
  EscapeAll(controller, client);

  // Delete on the selected candidate excludes it: the composition changes at once, the word goes
  // in exclude-phrases.txt with its reading, and it stays out of the next composition.
  Type(controller, "ji3");
  assert(client.marked == "我");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  int selectedBefore = controller.panel()->selection;
  // The first Delete only asks, in the proof row, with the selection drawn as a warning; another key takes it back.
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(controller.panel() && controller.panel()->excluding && controller.panel()->keyHint.empty() &&
         controller.panel()->segments[0] == "按 " + env.deleteKeycap + " 排除「我」，之後不再出現" && !std::filesystem::exists(excludedPath));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(!controller.panel()->excluding && !std::filesystem::exists(excludedPath));
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(controller.panel()->excluding);
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(client.marked != "我" && controller.panel()->segments[0] == "已排除「我」，按 " + env.backspaceKeycap + " 還原");
  assert(controller.panel()->selection == selectedBefore);  // the selection stays on the next candidate
  assert(controller.panel()->rows[controller.panel()->selectedRow][controller.panel()->selection] != "我");
  assert(ReadFileText(excludedPath) == "我 ㄨㄛˇ\n");
  EscapeAll(controller, client);
  Type(controller, "ji3");
  assert(client.marked != "我");
  EscapeAll(controller, client);
  std::filesystem::remove(excludedPath);
  // Backspace right after takes the exclusion back: the word is offered again and the line is gone.
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(client.marked != "我" && controller.panel()->keyHint.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(client.marked == "我" && controller.panel()->segments[0] == "已還原「我」");
  assert(ReadFileText(excludedPath).empty());
  EscapeAll(controller, client);
  std::filesystem::remove(excludedPath);

  // Shift+Backspace excludes as Delete does, for a keyboard without one; a lone Backspace still closes the list.
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  KeyEvent shiftBackspace = Special(ProjectKey::Key::kBackspace);
  shiftBackspace.shift = true;
  assert(controller.handleKey(shiftBackspace) && controller.panel()->excluding && !std::filesystem::exists(excludedPath));
  assert(controller.handleKey(shiftBackspace) && client.marked != "我");
  assert(ReadFileText(excludedPath) == "我 ㄨㄛˇ\n");
  EscapeAll(controller, client);
  std::filesystem::remove(excludedPath);

  // Punctuation is no word: Delete and + leave the files alone.
  std::filesystem::remove(env.userPhrasesPath);
  assert(controller.handleKey(Shifted("<")) && controller.handleKey(Special(ProjectKey::Key::kDown)));
  controller.handleKey(Special(ProjectKey::Key::kForwardDelete));
  controller.handleKey(Special(ProjectKey::Key::kForwardDelete));
  controller.handleKey(Press("+"));
  assert(!std::filesystem::exists(excludedPath) && !std::filesystem::exists(env.userPhrasesPath));
  EscapeAll(controller, client);

  // + makes the selected candidate one of the user's own words, which come first; Backspace takes it back.
  std::filesystem::remove(env.userPhrasesPath);
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  std::string promoted = controller.candidates()[1];
  assert(controller.handleKey(Press("+")));
  assert(ReadFileText(env.userPhrasesPath) == promoted + " ㄨㄛˇ\n");
  assert(controller.candidates()[0] == promoted && controller.panel()->segments[0] == "已加入自訂詞「" + promoted + "」，按 " + env.backspaceKeycap + " 還原");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(ReadFileText(env.userPhrasesPath).empty());
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  // A file saved by an editor that starts it with a byte order mark: its first word still counts.
  std::ofstream(env.userPhrasesPath) << "\xEF\xBB\xBF鍵測 ㄘㄜˋ-ㄕˋ\n";
  Type(controller, "hk4g4");
  assert(client.marked == "鍵測");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  // A word file written again within one tick of a coarse clock (Windows') keeps its time; it is read again all the same.
  std::ofstream(env.userPhrasesPath) << "測試 ㄘㄜˋ-ㄕˋ\n";
  Type(controller, "hk4g4");
  EscapeAll(controller, client);
  auto written = std::filesystem::last_write_time(env.userPhrasesPath);
  std::ofstream(env.userPhrasesPath) << "# 測試\n鍵測 ㄘㄜˋ-ㄕˋ\n";
  std::filesystem::last_write_time(env.userPhrasesPath, written);
  Type(controller, "hk4g4");
  assert(client.marked == "鍵測");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  // A file saved by hand ends without a newline: the word goes on a line of its own, and a line
  // that is there already, last and without its newline, is not added again.
  std::ofstream(env.userPhrasesPath) << "測試 ㄘㄜˋ-ㄕˋ";
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.handleKey(Special(ProjectKey::Key::kRight)));
  std::string handWord = controller.candidates()[1];
  assert(controller.handleKey(Press("+")));
  assert(ReadFileText(env.userPhrasesPath) == "測試 ㄘㄜˋ-ㄕˋ\n" + handWord + " ㄨㄛˇ\n");
  EscapeAll(controller, client);
  std::ofstream(env.userPhrasesPath) << handWord + " ㄨㄛˇ";
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.candidates()[0] == client.marked);
  // A previously learned prediction can lead even when the file lists another word.
  auto hand = std::find(controller.candidates().begin(), controller.candidates().end(), handWord);
  assert(hand != controller.candidates().end());
  auto steps = hand - controller.candidates().begin();
  while (steps-- > 0) assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(controller.handleKey(Press("+")));  // beeps: the line is there
  assert(ReadFileText(env.userPhrasesPath) == handWord + " ㄨㄛˇ");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  // Shift+Left and Shift+Right select syllables, marked as a chosen word is, and Enter adds them as a word
  // of the user's own instead of committing; a single syllable is refused. Adding a word never overwrites
  // the proof row or shows a Tab keycap: when the panel stays visible with hintWindow it shows a transient
  // hint beside the panel, and when hidden or without hintWindow it shows the badge indicator instead.
  std::filesystem::remove(env.userPhrasesPath);
  KeyEvent shiftLeft = Special(ProjectKey::Key::kLeft);
  shiftLeft.shift = true;
  {
    settings.set(Setting::kProofPreview, 0);
    env.hintWindow = true;
    client.hint.reset();
    client.indicator.clear();
    Type(controller, "vul3ru04");  // 小鍵
    assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
    assert(client.activeLength == 2);
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed.find("小鍵") == std::string::npos);
    std::string typedWord = ReadFileText(env.userPhrasesPath);
    assert(typedWord == client.marked + " ㄒㄧㄠˇ-ㄐㄧㄢˋ\n");
    assert(controller.panel() && Joined(controller.panel()->segments) == client.marked);
    assert(client.hint && client.hint->segments == std::vector<std::string>{"已加入自訂詞「" + client.marked + "」"} &&
           client.hint->transient && client.hint->keyHint.empty());
    controller.refine();
    assert(client.hint.has_value());
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && !client.hint.has_value());
    EscapeAll(controller, client);
    std::filesystem::remove(env.userPhrasesPath);

    // When the proof preview is doubtful-only and adding the word resolves it, the panel hides and the badge reports it.
    settings.set(Setting::kProofPreview, 1);
    client.hint.reset();
    client.indicator.clear();
    Type(controller, "vul3ru04");
    assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(!controller.panel() && !client.panelVisible);
    assert(!client.hint.has_value() && client.indicator == "已加入自訂詞「" + client.marked + "」");
    EscapeAll(controller, client);
    std::filesystem::remove(env.userPhrasesPath);

    // Without hintWindow while the panel stays visible, the proof row keeps the composition and the badge reports it.
    settings.set(Setting::kProofPreview, 0);
    env.hintWindow = false;
    client.hint.reset();
    client.indicator.clear();
    Type(controller, "vul3ru04");
    assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(controller.panel() && Joined(controller.panel()->segments) == client.marked);
    assert(!client.hint.has_value() && client.indicator == "已加入自訂詞「" + client.marked + "」");
    EscapeAll(controller, client);
    std::filesystem::remove(env.userPhrasesPath);

    // Setting::kAddWordCursor: 0 moves to selection end (default), 1 moves to composition end, 2 stays put.
    for (auto [mode, expectedCaret] : {std::pair{0, 3u}, std::pair{1, 4u}, std::pair{2, 1u}}) {
      settings.set(Setting::kAddWordCursor, mode);
      Type(controller, "ji3vul3ru04cl3");  // 我小鍵好 (4 syllables)
      assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
      assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));  // selects [1, 3), cursor at 1
      assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(client.caret == expectedCaret);
      EscapeAll(controller, client);
      std::filesystem::remove(env.userPhrasesPath);
    }
    // Default (mode 0) after selecting back from the end lets typing continue at the end.
    settings.remove(Setting::kAddWordCursor);
    Type(controller, "vul3ru04");
    assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.caret == 2);
    std::string addedWord = client.marked;
    Type(controller, "cl3");  // 好
    assert(client.marked == addedWord + "好");
    EscapeAll(controller, client);
    std::filesystem::remove(env.userPhrasesPath);

    // #49: Shift+Left and Shift+Right highlight the selected span in the proof row even when
    // proof preview is off, so apps that ignore inline preedit styling (e.g. Ghostty) still show it.
    KeyEvent shiftRight = Special(ProjectKey::Key::kRight);
    shiftRight.shift = true;
    settings.set(Setting::kProofPreview, 2);  // 關閉
    Type(controller, "ji3vul3ru04cl3");       // 我小鍵好 (4 syllables)
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));  // cursor at 3
    // Shift+Left x1: 1 syllable selected -> highlighted, no Enter keycap yet.
    assert(controller.handleKey(shiftLeft));
    assert(client.panelVisible && client.panel.showsProof && client.panel.rows.empty());
    assert(client.panel.activeSegment == 1 && client.panel.segments.size() == 3);
    assert(client.panel.segments[0] == "我小" && client.panel.segments[2] == "好");
    assert(client.panel.keyHint.empty());
    // Shift+Left x2: 2 syllables selected -> Enter keycap offered.
    assert(controller.handleKey(shiftLeft));
    assert(client.panel.activeSegment == 1 && client.panel.segments.size() == 3);
    assert(client.panel.segments[0] == "我" && client.panel.segments[2] == "好");
    assert(client.panel.keyHint == "Enter");
    // Shrink back to anchor -> selection clears and proof row hides.
    assert(controller.handleKey(shiftRight) && controller.handleKey(shiftRight));
    assert(client.activeLength == 0 && !client.panelVisible);
    // Shift+Right from start selects rightward with the same highlight and Enter keycap.
    assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
    assert(controller.handleKey(shiftRight) && controller.handleKey(shiftRight));
    assert(client.activeLength == 2 && client.panelVisible && client.panel.showsProof);
    assert(client.panel.activeSegment == 0 && client.panel.segments[0] == "我小" && client.panel.keyHint == "Enter");
    EscapeAll(controller, client);

    settings.remove(Setting::kProofPreview);
    env.hintWindow = false;
  }
  Type(controller, "vul3ru04");
  assert(controller.handleKey(shiftLeft) && controller.handleKey(Special(ProjectKey::Key::kReturn)));  // one syllable
  assert(!std::filesystem::exists(env.userPhrasesPath));
  EscapeAll(controller, client);
  // Nor is a selection over punctuation a word.
  Type(controller, "ji3");
  assert(controller.handleKey(Shifted("<")));
  Type(controller, "ji3");
  assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && !std::filesystem::exists(env.userPhrasesPath));
  EscapeAll(controller, client);

  // A word of a near sound has no reading of the typed Zhuyin's to add: + says so in the proof row.
  settings.set(Setting::kFuzzySounds, 1);
  Type(controller, "y/3");  // ㄗㄥˇ, which 怎 (ㄗㄣˇ) is offered for
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)) && controller.candidates()[1] == "怎");
  assert(controller.handleKey(Press("+")));
  assert(controller.panel()->segments[0] == "「怎」是近似音，不能加入自訂詞" && !std::filesystem::exists(env.userPhrasesPath));
  EscapeAll(controller, client);
  // Nor through a selection of syllables, once picked.
  Type(controller, "y/3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(controller.candidates()[1] == "怎" && controller.handleKey(Special(ProjectKey::Key::kReturn)));
  Type(controller, "ji3");
  assert(client.marked.rfind("怎", 0) == 0);
  assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft));
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && !std::filesystem::exists(env.userPhrasesPath));
  EscapeAll(controller, client);
  settings.remove(Setting::kFuzzySounds);

  // The other layouts: 倚天, 許氏, 倚天 26 鍵 and IBM. A key that is a consonant and a tone (許氏's f, 倚天
  // 26 鍵's j) ends a whole syllable as its tone, and a key that is no Zhuyin there types the layout's
  // punctuation (許氏's , for ，).
  int abbreviated = settings.get(Setting::kAbbreviated);
  settings.set(Setting::kAbbreviated, 0);
  for (auto [layout, keys, daqian, punctuation] : std::vector<std::tuple<int, std::string, std::string, std::string>>{
           {1, "ge9 te8 xo3", "rup wu0 ji3", ""}, {2, "jen tem xhf,", "rup wu0 ji3", "，"}, {3, "xoj", "ji3", ""}, {4, "sg,", "ji3", ""}}) {
    Type(controller, daqian);  // the same Zhuyin in 大千
    std::string text = client.marked + punctuation;
    EscapeAll(controller, client);
    settings.set(Setting::kKeyboardLayout, layout);
    Type(controller, keys);
    assert(client.marked == text);
    EscapeAll(controller, client);
    settings.remove(Setting::kKeyboardLayout);
  }
  // 許氏 keys that read otherwise alone (n ㄣ, e ㄧ, g ㄜ, m ㄢ) join the syllable they spell in order
  // with the keys before them, with 簡拼 or without (#70).
  for (int on : {0, 1}) {
    settings.set(Setting::kAbbreviated, on);
    Type(controller, "e03rm,6su3");  // 感覺你 in 大千
    std::string text = client.marked;
    EscapeAll(controller, client);
    settings.set(Setting::kKeyboardLayout, 2);
    Type(controller, "gmfjuednef");
    assert(client.marked == text);
    EscapeAll(controller, client);
    settings.remove(Setting::kKeyboardLayout);
  }
  settings.set(Setting::kAbbreviated, abbreviated);

  // 漢語拼音: letters then a tone digit, and the layout's punctuation (, for ，). In English mode
  // the tone digits keep the run, so Tab turns ni3hao3 into a composition as it does Zhuyin.
  ClearChoices(env);
  Type(controller, "su3cl3");  // the same Zhuyin in 大千
  std::string nihao = client.marked;
  EscapeAll(controller, client);
  // 獨立輸入視窗: the app holds a full-width space, and the sentence shows in the proof row, choosing too;
  // Enter sends the sentence in the space's place.
  settings.set(Setting::kInputWindow, 1);
  Type(controller, "su3cl3");
  assert(client.marked == "\u3000" && client.caret == 0 && client.panelVisible && client.panel.showsProof);
  assert(Joined(client.panel.segments) == nihao && client.panel.spelling.empty());  // Zhuyin shows in the sentence
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.marked == "\u3000" && client.panel.showsProof);
  EscapeAll(controller, client);
  Type(controller, "su3cl3");
  std::string committedBefore = client.committed;
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed == committedBefore + nihao && client.marked.empty());
  client.committed = committedBefore;
  // The reading still being typed is part of the sentence, as the proof row draws it.
  settings.set(Setting::kAbbreviated, 0);
  Type(controller, "su3c");
  assert(client.sentence == Joined(client.panel.segments) + "ㄏ" && client.panel.pendingReading == "ㄏ");
  assert(client.panelCaret == 0 && client.typedCaret == 2 && client.panel.caret == 1);
  EscapeAll(controller, client);
  settings.set(Setting::kAbbreviated, abbreviated);
  settings.remove(Setting::kInputWindow);
  settings.set(Setting::kKeyboardLayout, 5);
  controller.toggleFullWidth();
  controller.toggleFullWidth();
  assert(client.indicator == "拼半");  // the badge tells pinyin from Zhuyin
  // The Latin candidate consumes the entire run, even if the phonetic parser stopped at "gi".
  {
    MemorySettings prefs;
    prefs.set(Setting::kKeyboardLayout, 5);
    prefs.set(Setting::kTypingCandidates, 1);
    prefs.set(Setting::kRememberChoices, 1);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.userChoices = std::make_shared<UserChoices>();
    FakeClient app;
    Controller input(local, app);
    auto press = [&](ProjectKey::Key key) { assert(input.handleKey(Special(key))); };
    for (auto [keys, word] : std::vector<std::pair<std::string, std::string>>{
             {"hello", "hello"}, {"github", "GitHub"}, {"linux", "Linux"}, {"chatgpt", "ChatGPT"},
             {"cpu", "CPU"}, {"cpzhi", "CP值"}, {"aimoxing", "AI模型"}, {"wohello", "我hello"}}) {
      Type(input, keys);
      assert(app.committed.empty() && app.marked == keys && !app.hint);
      assert(!app.panel.rows.empty() && app.panel.rows.front().front() == word);
      assert(std::count(app.panel.doubtful.begin(), app.panel.doubtful.end(), true) == 0);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == keys);
      app.committed.clear();
      Type(input, keys);
      press(ProjectKey::Key::kSpace);
      assert(app.committed == word && app.marked.empty() && !local.englishMode);
      app.committed.clear();
    }
    Type(input, "github");
    press(ProjectKey::Key::kTab);
    assert(app.committed == "GitHub");
    local.englishMode = false;
    app.committed.clear();
    assert(input.handleKey(Shifted("H")));
    Type(input, "ellox");
    press(ProjectKey::Key::kBackspace);
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "Hello");
    app.committed.clear();
    Type(input, "gi");
    press(ProjectKey::Key::kBackspace);
    Type(input, "uo");
    press(ProjectKey::Key::kSpace);
    assert(!app.committed.empty() && app.committed != "guo");
    app.committed.clear();
    Type(input, "nihao");
    press(ProjectKey::Key::kDown);
    assert(input.candidates().front() == "你好");
    assert(std::find(input.candidates().begin(), input.candidates().end(), "nihao") != input.candidates().end());
    EscapeAll(input, app);
    Type(input, "can");
    assert(app.panel.rows.front().front() != "can" && app.panel.rows.front().at(1) == "can");
    press(ProjectKey::Key::kDown);
    press(ProjectKey::Key::kRight);
    press(ProjectKey::Key::kTab);
    press(ProjectKey::Key::kSpace);
    assert(app.committed == "can" && !local.englishMode);
    app.committed.clear();
    Type(input, "can");
    assert(app.panel.rows.front().front() == "can");
    press(ProjectKey::Key::kEscape);
    assert(app.marked.empty() && app.committed.empty());
    prefs.set(Setting::kRememberChoices, 0);
    Type(input, "can");
    assert(app.panel.rows.front().front() != "can");
    press(ProjectKey::Key::kEscape);
    prefs.set(Setting::kRememberChoices, 1);
    Controller privateInput(local, app, false);
    auto version = local.userChoices->version();
    Type(privateInput, "can");
    assert(app.panel.rows.front().front() != "can");
    privateInput.clickCandidate(0, 1);
    assert(app.committed == "can" && local.userChoices->version() == version);
    app.committed.clear();
    Type(input, "can");
    input.clickCandidate(0, 1);  // prefer Chinese again
    EscapeAll(input, app);
    Type(input, "can");
    assert(app.panel.rows.front().front() != "can");
    press(ProjectKey::Key::kEscape);
    prefs.set(Setting::kReturnAction, 1);
    Type(input, "github");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "GitHub");
    prefs.remove(Setting::kReturnAction);
    app.committed.clear();
    Type(input, "linux,");
    assert(app.committed == "Linux，");
    app.committed.clear();
    for (int layout = 1; layout <= kRomanizations; ++layout) {
      prefs.set(Setting::kKeyboardLayout, 4 + layout);
      Type(input, "can");
      assert(std::count(app.panel.doubtful.begin(), app.panel.doubtful.end(), true) == 0);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == "can");
      app.committed.clear();
    }
  }
  // #40: Zhuyin decodes English and mixed words inline in the preedit (zero selection, zero Tab),
  // offers them as candidate #0 with lowercase/Zhuyin alternatives, and keeps composing in Zhuyin.
  {
    std::filesystem::path here = std::filesystem::path(__FILE__).parent_path();
    MemorySettings prefs;
    prefs.set(Setting::kTypingCandidates, 1);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.mixedWords = std::make_shared<MixedWords>();
    assert(local.mixedWords->load((here / "../../data/mixed-words").string()));
    local.userChoices = std::make_shared<UserChoices>();
    local.isEnglish = [](const std::string& text) {
      static const std::set<std::string> known = {
          "hello", "world", "email", "t", "cereal", "up", "next", "whole", "wheat", "bread",
          "file", "files", "code", "codes", "note", "notes", "ok", "ja"};
      std::stringstream words(text);
      bool any = false;
      for (std::string word; words >> word; any = true) {
        if (!known.count(word)) return false;
      }
      return any;
    };
    FakeClient app;
    Controller input(local, app);
    auto press = [&](ProjectKey::Key key) { assert(input.handleKey(Special(key))); };
    auto typeMixed = [&](const std::string& typed) {
      for (char c : typed) {
        KeyEvent event = c == ' ' ? Special(ProjectKey::Key::kSpace)
                         : std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c))
                                                                        : Press(std::string(1, c));
        if (!input.handleKey(event)) app.committed += c;
      }
    };

    // Inline preedit + Enter commit with zero selection and zero Tab.
    for (auto [keys, word, sent] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"github", "GitHub", "GitHub"},
             {"ji3m/4github", "GitHub", "我用GitHub"},
             {"linux", "Linux", "Linux"},
             {"cp56", "CP值", "CP值"},
             {"su3cp56", "CP值", "你CP值"},
             {"aiai6vu/6", "AI模型", "AI模型"},
             {"kgj ", "K書", "K書"},
             {"ji3hello", "hello", "我hello"},
             {"email", "email", "email"},
             {"ji3m/4githubej03xu35j0 04", "專案", "我用GitHub管理專案"}}) {
      typeMixed(keys);
      assert(app.committed.empty() && app.marked == sent);
      assert(!app.panel.rows.empty() && app.panel.rows[0][0] == word);
      press(ProjectKey::Key::kDown);
      assert(input.candidates()[0] == word);
      press(ProjectKey::Key::kEscape);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == sent && app.marked.empty() && !local.englishMode);
      Type(input, "ji3");
      assert(app.marked == "我");
      EscapeAll(input, app);
      app.committed.clear();
    }

    // Picking an alternative (lowercase or Zhuyin fallback) updates inline without force-committing.
    Type(input, "github");
    press(ProjectKey::Key::kDown);
    assert(input.candidates().size() >= 2 && input.candidates()[0] == "GitHub" && input.candidates()[1] == "github");
    press(ProjectKey::Key::kRight);
    press(ProjectKey::Key::kReturn);
    assert(app.committed.empty() && app.marked == "github");
    Type(input, "ji3");
    assert(app.marked == "github我");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "github我" && app.marked.empty());
    app.committed.clear();

    // Forget learned lowercase preference (Alt+Backspace) restores GitHub at index 0.
    Type(input, "github");
    assert(app.marked == "github");
    press(ProjectKey::Key::kDown);
    assert(input.candidates()[0] == "github");
    {
      KeyEvent altBack = Special(ProjectKey::Key::kBackspace);
      altBack.alt = true;
      assert(input.handleKey(altBack));
    }
    assert(input.candidates()[0] == "GitHub");
    press(ProjectKey::Key::kEscape);
    assert(app.marked == "GitHub");
    EscapeAll(input, app);

    // Zhuyin fallback on mixed words (cp56 -> CP值 -> 很直) keeps composition open.
    Type(input, "cp56");
    assert(app.marked == "CP值");
    assert(app.panel.rows.at(0).size() > 1 && app.panel.rows[0][0] == "CP值" && app.panel.rows[0][1] == "很直");
    input.clickCandidate(0, 1);
    assert(app.committed.empty() && app.marked == "很直");
    EscapeAll(input, app);

    // Leading capitals typed with Shift (both multi-letter and single-letter mixed prefixes like K書/T恤/CP值).
    for (auto [keys, cand0, full] : std::vector<std::tuple<std::string, std::string, std::string>>{
             {"Hello", "Hello", "Hello"},
             {"Github", "GitHub", "GitHub"},
             {"Kgj ", "K書", "K書"},
             {"Tvm4", "T恤", "T恤"},
             {"Cp56", "CP值", "CP值"}}) {
      typeMixed(keys);
      assert(app.panel.rows.at(0)[0] == cand0);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == full && app.marked.empty() && !local.englishMode);
      app.committed.clear();
    }

    // Space-ambiguity: Chinese first when EnglishPhraseFirst is off, and whole phrase first when on.
    typeMixed("t cereal");
    assert(app.marked == "吃cereal");
    assert(app.panel.rows.at(0).size() >= 2 && app.panel.rows[0][0] == "cereal" && app.panel.rows[0][1] == "t cereal");
    input.clickCandidate(0, 1);
    assert(app.committed.empty() && app.marked == "t cereal");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "t cereal" && app.marked.empty());
    app.committed.clear();

    typeMixed("ji3up next");
    assert(app.marked == "我因next");
    assert(app.panel.rows.at(0).size() >= 2 && app.panel.rows[0][0] == "next" && app.panel.rows[0][1] == "up next");
    input.clickCandidate(0, 1);
    assert(app.committed.empty() && app.marked == "我up next");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "我up next" && app.marked.empty());
    app.committed.clear();

    prefs.set(Setting::kEnglishPhraseFirst, 1);
    typeMixed("ji3up next");
    assert(app.marked == "我up next");
    assert(app.panel.rows.at(0).size() >= 2 && app.panel.rows[0][0] == "up next" && app.panel.rows[0][1] == "因next");
    input.clickCandidate(0, 1);
    assert(app.committed.empty() && app.marked == "我因next");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "我因next" && app.marked.empty());
    app.committed.clear();
    prefs.remove(Setting::kEnglishPhraseFirst);

    // Multi-word English with soft space, double-Space opening candidates, and wide offers.
    typeMixed("hello world");
    assert(app.marked == "hello world");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "hello world");
    app.committed.clear();

    typeMixed("hello ");
    assert(app.marked == "hello" && input.isComposing());
    press(ProjectKey::Key::kSpace);  // 2nd Space opens candidates
    assert(!input.candidates().empty() && input.candidates()[0] == "hello");
    press(ProjectKey::Key::kEscape);
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "hello");
    app.committed.clear();

    typeMixed("hello ");
    press(ProjectKey::Key::kDown);
    assert(!input.candidates().empty() && input.candidates()[0] == "hello");
    EscapeAll(input, app);

    local.columnsSpannedBy = [](const std::string& candidate) { return candidate.size() > 8 ? kMaxGridColumns : 1; };
    prefs.set(Setting::kAbbreviated, 1);
    typeMixed("ji3whole wheat bread");
    assert(app.marked == "我whole wheat bread");
    press(ProjectKey::Key::kDown);
    assert(input.candidates().at(0) == "whole wheat bread");
    EscapeAll(input, app);
    prefs.remove(Setting::kAbbreviated);
    local.columnsSpannedBy = nullptr;

    // Digit-bearing tokens and mixed-words from mixed-words.txt.
    // Pure Zhuyin combinations like x86 (ㄌㄚˊ) must stay Zhuyin.
    typeMixed("x86");
    assert(app.marked == "剌");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "剌" && app.marked.empty());
    app.committed.clear();

    for (auto [keys, expected] : std::vector<std::pair<std::string, std::string>>{
             {"arm64", "ARM64"}, {"fcitx5", "Fcitx5"}, {"g0v", "g0v"}, {"woff2", "WOFF2"},
             {"3ct03qup3", "3C產品"}, {"4gj;3xj4", "4G網路"}, {"5gj;3xj4", "5G網路"}}) {
      typeMixed(keys);
      assert(app.marked == expected);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == expected && app.marked.empty());
      app.committed.clear();
    }

    // Runner-up English offer when Zhuyin wins in abbreviated mode (ja -> 我們, ja at index 1).
    prefs.set(Setting::kAbbreviated, 1);
    Type(input, "su3ja");
    assert(app.marked == "你我ㄇ");
    press(ProjectKey::Key::kDown);
    assert(input.candidates().size() >= 2 && input.candidates()[1] == "ja");
    press(ProjectKey::Key::kRight);
    press(ProjectKey::Key::kReturn);
    assert(app.committed.empty() && app.marked == "你ja");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "你ja");
    app.committed.clear();
    prefs.remove(Setting::kAbbreviated);

    // Backspace recovery on mixed/English words.
    Type(input, "githubx");
    press(ProjectKey::Key::kBackspace);
    assert(app.marked == "GitHub" && !app.panel.rows.empty() && app.panel.rows[0][0] == "GitHub");
    press(ProjectKey::Key::kBackspace);
    assert(app.marked != "GitHub");
    Type(input, "b");
    assert(app.marked == "GitHub");
    EscapeAll(input, app);

    typeMixed("hello w");
    press(ProjectKey::Key::kBackspace);
    assert(app.marked == "hello");
    press(ProjectKey::Key::kBackspace);
    assert(app.marked != "hello");
    Type(input, "o");
    assert(app.marked == "hello");
    EscapeAll(input, app);

    // ABSORB-RIGHT boundary tests: English must not swallow initial letters of clean toned Zhuyin.
    for (auto [keys, expected] : std::vector<std::pair<std::string, std::string>>{
             {"filed04", "file看"},
             {"codesu3", "code你"},
             {"noted04", "note看"},
             {"283d9 lined04vmp4vu6", "打開LINE看訊息"}}) {
      typeMixed(keys);
      assert(app.marked == expected);
      press(ProjectKey::Key::kReturn);
      assert(app.committed == expected);
      app.committed.clear();
    }

    // Punctuation barrier + continuing typing; cursor move + insert before inline English.
    Type(input, "ji3m/4github");
    assert(input.handleKey(Shifted("<")));
    Type(input, "ej/ n m/4gitlab");
    assert(app.marked == "我用GitHub，公司用GitLab");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "我用GitHub，公司用GitLab");
    app.committed.clear();

    Type(input, "github");
    press(ProjectKey::Key::kLeft);
    Type(input, "ji3");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "我GitHub");
    app.committed.clear();

    // ㄅ半 isolation: mixed-English inline mode stays off in single-syllable mode.
    prefs.set(Setting::kBoBan, 1);
    Type(input, "cp56");
    press(ProjectKey::Key::kReturn);
    assert(app.committed != "CP值");
    app.committed.clear();
    prefs.remove(Setting::kBoBan);

    // Inline decoding still works even with typing candidate row disabled.
    prefs.set(Setting::kTypingCandidates, 0);
    Type(input, "ji3m/4github");
    assert(app.marked == "我用GitHub");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "我用GitHub");
    app.committed.clear();
    prefs.set(Setting::kTypingCandidates, 1);

    // Real Zhuyin offers nothing false.
    Type(input, "su3");
    assert(std::find(app.panel.rows[0].begin(), app.panel.rows[0].end(), "CP值") == app.panel.rows[0].end());
    EscapeAll(input, app);
    assert(app.committed.empty());
  }
  // #40: a Zhuyin key typed in another's place corrects the syllable with inline English as without, though
  // the keys before it are a word: ㄏㄠ, ㄡ and the tone are 後, not cl and 噢; zs took ㄈㄋ before ㄟˇ.
  for (int english : {1, 0}) {
    MemorySettings prefs;
    prefs.set(Setting::kTypingCandidates, 1);
    prefs.set(Setting::kZhuyinToEnglish, english);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.mixedWords = std::make_shared<MixedWords>();
    local.isEnglish = [](const std::string& text) { return text == "cl" || text == "rum" || text == "zs"; };
    FakeClient app;
    Controller input(local, app);
    for (auto [keys, sent] : std::vector<std::pair<std::string, std::string>>{
             {"cl.4", "後"}, {"rum4", "具"}, {"zso3", "餒"}, {"hmji ", "磋"}, {"ji3cl.4", "我後"}}) {
      app.committed.clear();
      Type(input, keys);
      assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(app.committed == sent && app.marked.empty());
    }
  }
  // 中英間加空格 (#74): a space between Han and ASCII letters or digits, once; URLs and e-mail addresses untouched.
  assert(CjkSpaced("這台iPhone很好用") == "這台 iPhone 很好用");
  assert(CjkSpaced("支援ARM64架構") == "支援 ARM64 架構");
  assert(CjkSpaced("第3版，使用v1.2.3") == "第 3 版，使用 v1.2.3");
  assert(CjkSpaced("請看example.com.tw說明") == "請看 example.com.tw 說明");
  assert(CjkSpaced("我用 GitHub。") == "我用 GitHub。" && CjkSpaced(CjkSpaced("CP值")) == "CP 值");
  assert(CjkSpaced("https://example.com/中文2") == "https://example.com/中文2" && CjkSpaced("寄到a@b.tw給我") == "寄到a@b.tw給我");
  assert(CjkSpaced("ＧＰＵ很快") == "ＧＰＵ很快");  // full-width letters are not ASCII
  assert(CjkSpaced("CP值", "這台iPhone的") == " CP 值" && CjkSpaced("。", "的") == "。" && CjkSpaced("很好", "ok，") == "很好");

  // #40 over hundreds of sentences (MixedInput.tsv): test both continuous typing (zero |, zero selection,
  // zero Tab) and segment-by-segment candidate placement across abbreviated=0 and abbreviated=1.
  {
    std::filesystem::path here = std::filesystem::path(__FILE__).parent_path();
    std::ifstream file(here / "MixedInput.tsv");
    std::vector<std::tuple<std::string, std::string, std::string>> cases;
    // The cases' English, names capitalized only (Taiwan), and single letters: not english-words.txt, whose
    // abbreviations (af, kc) also spell keys typed for Zhuyin, which these cases are not about.
    std::set<std::string> dictionary;
    for (char c = 'a'; c <= 'z'; c++) dictionary.insert(std::string(1, c));
    for (std::string line; std::getline(file, line);) {
      if (line.empty() || line[0] == '#') continue;
      std::stringstream fields(line);
      std::string keys, word, sent;
      std::getline(fields, keys, '\t');
      std::getline(fields, word, '\t');
      std::getline(fields, sent, '\t');
      cases.emplace_back(keys, word, sent);
      std::string spaced = word;
      std::replace(spaced.begin(), spaced.end(), '|', ' ');
      std::stringstream words(spaced);
      for (std::string token; words >> token;) {
        if (std::all_of(token.begin(), token.end(), [](unsigned char c) { return std::isalpha(c); })) dictionary.insert(token);
      }
    }
    assert(cases.size() >= 300);
    auto mixedWords = std::make_shared<MixedWords>();
    assert(mixedWords->load((here / "../../data/mixed-words").string()));
    auto latin = [](const std::string& text) {
      return std::any_of(text.begin(), text.end(), [](unsigned char c) { return std::isalnum(c); });
    };
    for (int abbreviated : {0, 1}) {
      MemorySettings prefs;
      prefs.set(Setting::kTypingCandidates, 1);
      prefs.set(Setting::kAbbreviated, abbreviated);
      Environment local;
      local.settings = &prefs;
      local.lm = env.lm;
      local.mixedWords = mixedWords;
      // Each word as written, or in capitals (OK).
      local.isEnglish = [&](const std::string& text) {
        std::stringstream words(text);
        bool any = false;
        for (std::string word; words >> word; any = true) {
          std::string upper = word;
          for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
          if (!dictionary.count(word) && !dictionary.count(upper)) return false;
        }
        return any;
      };
      FakeClient app;
      Controller input(local, app);
      auto type = [&](const std::string& typed) {
        for (char c : typed) {
          KeyEvent event = c == ' ' ? Special(ProjectKey::Key::kSpace)
                           : std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c))
                                                                          : Press(std::string(1, c));
          if (!input.handleKey(event)) app.committed += c;  // what the app does with a key passed through
        }
      };
      auto split = [](const std::string& text) {
        std::vector<std::string> parts;
        std::stringstream fields(text);
        for (std::string part; std::getline(fields, part, '|');) parts.push_back(part);
        return parts;
      };

      // Mode A: Continuous typing (strip |, zero selection, zero Tab) in abbreviated=0; every other case with
      // 中英間加空格 (#73, #74), which spaces what is sent.
      if (abbreviated == 0) {
        bool spacing = false;
        for (const auto& [keys, word, sent] : cases) {
          spacing = !spacing;
          prefs.set(Setting::kCjkSpacing, spacing);
          if (spacing) input.reset();  // the app's text starts anew, which it says by moving the caret
          app.committed.clear();
          std::string wholeKeys;
          wholeKeys.reserve(keys.size());
          for (char c : keys) {
            if (c != '|') wholeKeys += c;
          }
          type(wholeKeys);
          assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
          std::string expected = sent;
          if (keys == "ok|ao6jp4wu6") expected = "OK沒問題";   // mixed-words.txt exact compound
          if (keys == "q9 5l4fu;3cjo4") expected = "拍照搶會";  // cjo4=ㄏㄨㄟˋ (C位 is runner-up #1)
          if (spacing) expected = CjkSpaced(expected);
          if (app.committed != expected) {
            std::fprintf(stderr, "MixedInput continuous mismatch (abbr=0): keys='%s' got='%s' expected='%s'\n",
                         wholeKeys.c_str(), app.committed.c_str(), expected.c_str());
          }
          assert(app.committed == expected && app.marked.empty() && !local.englishMode);
        }
        // Sending the whole sentence (as Tab does) spaces it too.
        prefs.set(Setting::kCjkSpacing, 1);
        prefs.set(Setting::kReturnAction, 1);
        input.reset();
        app.committed.clear();
        type("ji3m/4github");
        assert(input.handleKey(Special(ProjectKey::Key::kReturn)) && app.committed == "我用 GitHub");
        // What is sent next is spaced from it, and so is a capital the app types after it.
        type("ji3");
        assert(input.handleKey(Special(ProjectKey::Key::kReturn)) && app.committed == "我用 GitHub 我");
        type("K");
        assert(app.committed == "我用 GitHub 我 K");
        // So is English typed in English mode, which the app types itself.
        input.toggleMode();
        type("it");
        input.toggleMode();
        type("ji3");
        assert(input.handleKey(Special(ProjectKey::Key::kReturn)) && app.committed == "我用 GitHub 我 Kit 我");
        prefs.remove(Setting::kReturnAction);
        prefs.remove(Setting::kCjkSpacing);
      }

      // Mode B: Segment-by-segment candidate placement & pure-Zhuyin safety in both abbreviated=0 and abbreviated=1.
      for (const auto& [keys, word, sent] : cases) {
        bool zhuyin = !latin(word);
        app.committed.clear();
        std::vector<std::string> runs = split(keys), offered = split(word);
        assert(runs.size() == offered.size() || runs.size() == offered.size() + 1);
        for (size_t pick = 0; pick < offered.size(); pick++) {
          const std::string& target = offered[pick];
          type(runs[pick]);
          const auto& rows = app.panel.rows;
          if (zhuyin) {
            assert(rows.empty() || std::none_of(rows[0].begin(), rows[0].end(), [](const std::string& c) {
              return !c.empty() && std::all_of(c.begin(), c.end(), [](unsigned char ch) { return std::isalpha(ch); });
            }));
            if (runs.size() == 1) {
              assert(input.handleKey(Special(ProjectKey::Key::kDown)));
              const std::vector<std::string>& candidates = input.candidates();
              assert(std::none_of(candidates.begin(), candidates.end(), [](const std::string& c) {
                return !c.empty() && std::all_of(c.begin(), c.end(), [](unsigned char ch) { return std::isalpha(ch); });
              }));
              input.handleKey(Special(ProjectKey::Key::kEscape));
            }
            assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
            assert(app.marked.empty());
          } else {
            bool inlineWin = !rows.empty() && !rows[0].empty() && rows[0][0] == target;
            bool runnerUp = !rows.empty() && rows[0].size() > 1 && rows[0][0] != target && rows[0][1] == target;
            if (!inlineWin && !runnerUp) {
              std::fprintf(stderr, "MixedInput candidate mismatch (abbr=%d): keys='%s' target='%s' r0='%s' r1='%s'\n",
                           abbreviated, runs[pick].c_str(), target.c_str(),
                           rows.empty() || rows[0].empty() ? "" : rows[0][0].c_str(),
                           rows.empty() || rows[0].size() < 2 ? "" : rows[0][1].c_str());
            }
            assert(inlineWin || runnerUp);
            if (runnerUp) {
              input.clickCandidate(0, 1);
            } else if (inlineWin && (pick + 1 < offered.size() || runs.size() > offered.size())) {
              input.clickCandidate(0, 0);
            }
            if (pick + 1 < offered.size() && std::isupper(static_cast<unsigned char>(runs[pick + 1][0]))) {
              assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
              assert(app.marked.empty());
            } else if (pick + 1 == offered.size() && runs.size() == offered.size()) {
              assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
              assert(app.marked.empty());
            }
          }
        }
        if (runs.size() > offered.size()) {
          type(runs.back());
          assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
        }
        if (!app.marked.empty()) assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
        if (app.committed != sent) {
          std::fprintf(stderr, "MixedInput segment mismatch (abbr=%d): keys='%s' got='%s' expected='%s'\n",
                       abbreviated, keys.c_str(), app.committed.c_str(), sent.c_str());
        }
        assert(app.committed == sent && app.marked.empty() && !local.englishMode);
      }
    }
  }
  // Zhuyin typed out of order among English (ZhuyinOrder.tsv): symbols typed as written, out of order in
  // many syllables, make the sentence they make in the standard order, as they do without English. A
  // sentence whose English the standard order loses (IPA, which with ㄎ after it spells iPad) has nothing
  // to compare with.
  {
    std::filesystem::path here = std::filesystem::path(__FILE__).parent_path();
    std::ifstream file(here / "ZhuyinOrder.tsv");
    std::vector<std::vector<std::string>> sentences;
    // The sentences' English: not english-words.txt, where keys out of order spell abbreviations (kc for 喝).
    std::set<std::string> dictionary;
    auto english = [](const std::string& token) {
      return std::all_of(token.begin(), token.end(), [](unsigned char c) { return std::isalpha(c); });
    };
    auto lower = [](std::string text) {
      for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      return text;
    };
    for (std::string line; std::getline(file, line);) {
      if (line.empty() || line[0] == '#') continue;
      std::stringstream words(line.substr(line.find('\t') + 1));
      std::vector<std::string> tokens;
      for (std::string token; words >> token;) {
        if (english(token)) dictionary.insert(lower(token));
        tokens.push_back(token);
      }
      sentences.push_back(std::move(tokens));
    }
    assert(sentences.size() >= 900);
    auto mixedWords = std::make_shared<MixedWords>();
    assert(mixedWords->load((here / "../../data/mixed-words").string()));
    MemorySettings prefs;
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.mixedWords = mixedWords;
    local.isEnglish = [&](const std::string& text) {
      std::stringstream words(text);
      bool any = false;
      for (std::string word; words >> word; any = true) {
        if (!dictionary.count(lower(word))) return false;
      }
      return any;
    };
    const auto* layout = Formosa::Mandarin::BopomofoKeyboardLayout::StandardLayout();
    auto keyOf = [&](const std::string& symbols) {
      return layout->keySequenceFromSyllable(Formosa::Mandarin::BopomofoSyllable::FromComposedString(symbols));
    };
    // The 大千 keys: each syllable's symbols as written or in the standard order, then its tone (Space for
    // the first), and the English in lowercase, a letter alone in capitals (Shift), a Space between words.
    auto keysOf = [&](const std::vector<std::string>& tokens, bool asWritten) {
      std::string keys;
      bool afterEnglish = false;
      for (const std::string& token : tokens) {
        if (english(token)) {
          keys += (afterEnglish ? " " : "") + (token.size() == 1 ? token : lower(token));
          afterEnglish = true;
          continue;
        }
        afterEnglish = false;
        std::string symbols, tone = " ";
        for (size_t at = 0; at < token.size();) {
          size_t length = (static_cast<unsigned char>(token[at]) & 0xF0) == 0xE0 ? 3 : 2;  // ㄅ to ㄩ, or a tone
          std::string key = keyOf(token.substr(at, length));
          if (length == 2) {
            tone = key;
          } else {
            symbols += key;
          }
          at += length;
        }
        if (!asWritten) {
          std::string standard = keyOf(token);
          symbols = tone == " " ? standard : standard.substr(0, standard.size() - 1);
        }
        keys += symbols + tone;
      }
      return keys;
    };
    FakeClient app;
    Controller input(local, app);
    auto typed = [&](const std::string& keys) {
      for (char c : keys) {
        KeyEvent event = c == ' ' ? Special(ProjectKey::Key::kSpace)
                         : std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c))
                                                                        : Press(std::string(1, c));
        if (!input.handleKey(event)) app.committed += c;
      }
      // Return ends the sentence: it commits what is marked, or the app takes it, so a capital typed last
      // (事M還是L) begins no word in the next.
      bool composing = !app.marked.empty();
      if (!input.handleKey(Special(ProjectKey::Key::kReturn))) assert(!composing);
      std::string text = app.committed;
      app.committed.clear();
      return text;
    };
    int mismatches = 0, compared = 0;
    for (const auto& tokens : sentences) {
      std::string inOrder = keysOf(tokens, false), written = keysOf(tokens, true);
      std::string expected = typed(inOrder);
      auto keeps = [&](const std::string& token) {  // as a word of its own, not iPad for IPA; WiFi as Wi-Fi
        std::string text = lower(expected), word = lower(token);
        text.erase(std::remove(text.begin(), text.end(), '-'), text.end());
        for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1)) {
          size_t end = at + word.size();
          if ((at == 0 || !std::isalpha(static_cast<unsigned char>(text[at - 1]))) &&
              (end == text.size() || !std::isalpha(static_cast<unsigned char>(text[end])))) {
            return true;
          }
        }
        return false;
      };
      if (!std::all_of(tokens.begin(), tokens.end(), [&](const std::string& token) { return !english(token) || keeps(token); })) {
        continue;
      }
      compared++;
      std::string got = typed(written);
      if (got != expected) {
        mismatches++;
        std::fprintf(stderr, "ZhuyinOrder mismatch: '%s' gave '%s', in order '%s' gave '%s'\n", written.c_str(),
                     got.c_str(), inOrder.c_str(), expected.c_str());
      }
    }
    std::fprintf(stderr, "ZhuyinOrder: %d of %zu sentences compared, %d differ\n", compared, sentences.size(), mismatches);
    assert(mismatches == 0 && compared * 100 >= static_cast<int>(sentences.size()) * 99);
  }
  // #30: the tail can grow without moving the candidate row past unconfirmed Pinyin.
  {
    auto before = client.committed;
    settings.set(Setting::kTypingCandidates, 1);
    settings.set(Setting::kCandidatePosition, 1);
    Type(controller, "zheshiceshi");
    assert(client.panel.activeSegment == 0 && client.panel.rows.front().front() == "這是");
    controller.clickCandidate(0, 0);
    assert(client.marked == "這是ce shi" && client.panel.activeSegment == 1 && client.committed == before);
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(client.committed == before + "這是測試" && client.marked.empty());
    client.committed = before;
    settings.remove(Setting::kCandidatePosition);
    Type(controller, "zheshic");
    assert(client.panel.activeSegment == 0 && !client.panel.rows.empty());
    Type(controller, "eshi");
    assert(client.panel.activeSegment == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    const auto& words = controller.candidates();
    auto zhe = std::find(words.begin(), words.end(), "這");
    assert(zhe != words.end());
    for (auto it = words.begin(); it != zhe; ++it) assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.marked == "這shi ce shi" && client.committed == before);
    assert(client.panel.activeSegment == 1);
    assert(std::find(controller.candidates().begin(), controller.candidates().end(), "是") != controller.candidates().end());
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.marked == "這是ce shi" && client.committed == before);
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.marked == "這是測試" && client.committed == before);
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed == before + "這是測試" && client.marked.empty());
    client.committed = before;
    settings.remove(Setting::kTypingCandidates);
  }
  // The composition shows the syllables as their letters, spaced apart, and the proof row the sentence.
  Type(controller, "ni3hao3");
  assert(client.marked == "ni3 hao3" && client.panelVisible && Joined(client.panel.segments) == nihao);
  // Punctuation sends the sentence with it; alone, it goes without opening the window.
  committedBefore = client.committed;
  Type(controller, ",");
  assert(client.committed == committedBefore + nihao + "，" && client.marked.empty() && !client.panelVisible);
  Type(controller, ".");
  assert(client.committed == committedBefore + nihao + "，。" && client.marked.empty() && !client.panelVisible);
  client.committed = committedBefore;
  // Without tones, the caret after the syllable it is moved to, and letters that spell no syllable yet
  // as they are, spaced from the rest.
  Type(controller, "nihao");
  assert(client.marked == "ni hao" && client.caret == 6);
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && client.caret == 2);
  EscapeAll(controller, client);
  Type(controller, "nihaozh");
  assert(client.marked == "ni hao zh" && client.caret == 9);
  EscapeAll(controller, client);
  // With a limit, the words before the last syllables are sent as typing goes on; nothing is lost or
  // sent twice, and Return sends only the letters of what is left.
  Type(controller, "nihaonihaonihao");
  std::string unlimited = client.marked;
  EscapeAll(controller, client);
  settings.set(Setting::kCompositionLimit, 2);
  committedBefore = client.committed;
  Type(controller, "nihaonihaonihao");
  std::string sentEarly = client.committed.substr(committedBefore.size());
  assert(!sentEarly.empty() && client.marked.size() < unlimited.size());
  std::string left = client.marked;
  std::erase(left, ' ');
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.committed == committedBefore + sentEarly + left && client.marked.empty());
  client.committed = committedBefore;
  // 雙拼 keeps the keys of what is left, which Return sends.
  settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kMicrosoft));
  std::string paired = "bzj;bzj;bzj;";
  Type(controller, paired);
  sentEarly = client.committed.substr(committedBefore.size());
  assert(!sentEarly.empty() && controller.handleKey(Special(ProjectKey::Key::kReturn)));
  left = client.committed.substr(committedBefore.size() + sentEarly.size());
  assert(!left.empty() && left.size() < paired.size() && HasSuffix(paired, left));
  client.committed = committedBefore;
  settings.set(Setting::kKeyboardLayout, 5);
  settings.remove(Setting::kCompositionLimit);
  // #54: overflowed text is only learned into PersonalModel on explicit commit, not when cancelled.
  {
    MemorySettings localSettings;
    localSettings.set(Setting::kKeyboardLayout, 5);
    localSettings.set(Setting::kRememberChoices, 1);
    localSettings.set(Setting::kCompositionLimit, 2);
    Environment local;
    local.settings = &localSettings;
    local.lm = env.lm;
    local.personal = std::make_shared<PersonalModel>();
    local.userModel = ProjectKey::NewUserModel();
    local.userChoices = std::make_shared<UserChoices>();
    FakeClient localClient;
    Controller localCtrl(local, localClient);
    Type(localCtrl, "nihaonihaonihao");
    assert(!localClient.committed.empty());      // overflow pushed early text to app
    assert(local.personal->empty());             // not yet learned before explicit commit
    EscapeAll(localCtrl, localClient);
    assert(local.personal->empty());             // cancelled composition did not pollute personal.txt
    Type(localCtrl, "nihaonihaonihao");
    assert(localCtrl.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(!local.personal->empty());            // learned once explicitly committed

    // Pinyin and Zhuyin selection memories stay isolated; clearing Pinyin leaves Zhuyin intact.
    localSettings.set(Setting::kKeyboardLayout, 0);
    Type(localCtrl, "su3");
    assert(localCtrl.handleKey(Special(ProjectKey::Key::kDown)));
    assert(localCtrl.candidates().size() > 1);
    std::string zhPick = localCtrl.candidates()[1];
    assert(localCtrl.handleKey(Special(ProjectKey::Key::kRight)) && localCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    EscapeAll(localCtrl, localClient);
    ClearPinyinChoices(local);
    Type(localCtrl, "su3");
    assert(localClient.marked == zhPick);        // Zhuyin memory untouched by ClearPinyinChoices
    EscapeAll(localCtrl, localClient);
  }
  // Space sends the sentence the deferred reranking showed, though closing its open syllable walks it again.
  {
    std::string sentencePath = (TestRoot() / "ControllerTest-sentence-favor.bin").string();
    WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, "自");
    auto favoring = std::make_shared<ProjectKey::SentenceModel>();
    assert(favoring->load(sentencePath));
    MemorySettings localSettings;
    localSettings.set(Setting::kKeyboardLayout, 5);
    Environment local;
    local.settings = &localSettings;
    local.lm = env.lm;
    local.sentences = favoring;
    FakeClient localClient;
    Controller localCtrl(local, localClient);
    localCtrl.setDeferredRerank(true);
    Type(localCtrl, "houxuanzi");
    localCtrl.refine();
    assert(Joined(localClient.panel.segments) == "候選自");
    assert(localCtrl.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(localClient.committed == "候選自");
  }
  // Background reranking (RefineCoordinator), its post a count of the calls to deliver() due. Keys typed while
  // reranks run drop them, a rerank shows only over the composition it was made from, Enter sends what reranking
  // after every key sends, and a rerank due while the candidate list is open changes neither the list nor the text.
  {
    std::string sentencePath = (TestRoot() / "ControllerTest-sentence-background.bin").string();
    WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, "自");
    auto favoring = std::make_shared<ProjectKey::SentenceModel>();
    assert(favoring->load(sentencePath));
    MemorySettings localSettings;
    std::atomic<int> posts{0};
    Environment synchronous, background;
    for (Environment* local : {&synchronous, &background}) {
      local->settings = &localSettings;
      local->lm = env.lm;
      local->sentences = favoring;
    }
    FakeClient synchronousClient, backgroundClient;
    Controller synchronousCtrl(synchronous, synchronousClient), backgroundCtrl(background, backgroundClient);
    synchronousCtrl.setDeferredRerank(true);
    backgroundCtrl.setDeferredRerank(true);
    background.refines->setPost([&] { posts++; });
    auto deliver = [&] {
      if (posts.exchange(0)) background.refines->deliver();
    };
    auto settle = [&] {  // the worker goes idle before it posts, so deliver() is not left to the post
      background.refines->waitIdle();
      posts = 0;
      background.refines->deliver();
    };
    std::mt19937 random(7);
    const std::vector<std::string> sentences = {"c.4vm03y4", "c.4vm03y4c.4vm03y4", "vul3ru04c.4vm03", "y4c.4vm03y4vul3"};
    for (int round = 0; round < 300; round++) {
      for (char key : sentences[round % sentences.size()]) {
        KeyEvent event = Press(std::string(1, key));
        assert(synchronousCtrl.handleKey(event) && backgroundCtrl.handleKey(event));
        if (synchronousCtrl.refinePending()) synchronousCtrl.refine();
        if (backgroundCtrl.refinePending()) backgroundCtrl.refine();  // queues it
        // The front end's main loop gets to the post at once, a little later, after the next key, or once the
        // rerank is done, when the composition is the one reranking after every key shows.
        switch (random() % 4) {
          case 0:
            deliver();
            break;
          case 1:
            std::this_thread::sleep_for(std::chrono::microseconds(random() % 400));
            deliver();
            break;
          case 2:
            break;
          default:
            settle();
            assert(backgroundClient.marked == synchronousClient.marked);
        }
      }
      settle();
      assert(synchronousCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(backgroundCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(backgroundClient.committed == synchronousClient.committed);
      deliver();
      assert(backgroundClient.marked.empty());
    }
    for (int round = 0; round < 50; round++) {
      Type(backgroundCtrl, "c.4vm03y4");
      backgroundCtrl.refine();
      if (round % 2) background.refines->waitIdle();  // done, but not yet delivered, as the list opens: it shows first
      assert(backgroundCtrl.handleKey(Special(ProjectKey::Key::kDown)));
      std::vector<std::string> listed = backgroundCtrl.candidates();
      std::string shown = backgroundClient.marked;
      assert(round % 2 == 0 || shown == "候選自");
      settle();
      assert(backgroundCtrl.candidates() == listed && backgroundClient.marked == shown);
      EscapeAll(backgroundCtrl, backgroundClient);
    }
    // The controllers of several apps share the Environment's coordinator. The newest rerank of all wins, a key
    // drops only its own controller's, and a controller gone gets nothing, even of a rerank done before it went.
    FakeClient firstClient, secondClient, thirdClient;
    Controller first(background, firstClient), second(background, secondClient);
    first.setDeferredRerank(true);
    second.setDeferredRerank(true);
    for (int round = 0; round < 50; round++) {
      Type(first, "c.4vm03y4");
      first.refine();
      Type(second, "c.4vm03y4");
      second.refine();  // in place of first's
      settle();
      assert(secondClient.marked == "候選自" && first.refinePending());
      first.refine();
      settle();
      assert(firstClient.marked == "候選自" && !first.refinePending());
      EscapeAll(first, firstClient);
      EscapeAll(second, secondClient);

      Type(first, "c.4vm03y4");
      first.refine();
      Type(second, "c.");  // starts a composition, then a reading key
      settle();
      assert(firstClient.marked == "候選自");
      EscapeAll(first, firstClient);
      EscapeAll(second, secondClient);

      auto third = std::make_unique<Controller>(background, thirdClient);
      third->setDeferredRerank(true);
      Type(*third, "c.4vm03y4");
      third->refine();
      std::string shown = thirdClient.marked;
      if (round % 2) background.refines->waitIdle();
      third.reset();
      settle();
      assert(thirdClient.marked == shown);
    }
    // A rerank draws only what it changes: nothing where it leaves the segments as they were.
    FakeClient rowClient;
    Controller rowCtrl(background, rowClient);
    rowCtrl.setDeferredRerank(true);
    Type(rowCtrl, "c.4vm03");
    rowCtrl.refine();
    int draws = rowClient.draws;
    settle();
    assert(!rowCtrl.refinePending() && rowClient.draws == draws && rowClient.marked == "候選");
    Type(rowCtrl, "y4");
    rowCtrl.refine();
    draws = rowClient.draws;
    settle();
    assert(rowClient.draws > draws && rowClient.marked == "候選自");
    EscapeAll(rowCtrl, rowClient);
    // As does a rerank on the caller's thread, which is how Windows runs it.
    FakeClient syncRowClient;
    Controller syncRowCtrl(synchronous, syncRowClient);
    syncRowCtrl.setDeferredRerank(true);
    Type(syncRowCtrl, "c.4vm03");
    draws = syncRowClient.draws;
    assert(syncRowCtrl.refinePending());
    syncRowCtrl.refine();
    assert(!syncRowCtrl.refinePending() && syncRowClient.draws == draws && syncRowClient.marked == "候選");
    Type(syncRowCtrl, "y4");
    draws = syncRowClient.draws;
    syncRowCtrl.refine();
    assert(syncRowClient.draws > draws && syncRowClient.marked == "候選自");
    EscapeAll(syncRowCtrl, syncRowClient);
    // A rerank done while its field is out of focus is dropped, neither shown when it comes back nor sent by
    // its Enter: the field reranks anew. Another field's rerank stays.
    for (bool reranked : {false, true}) {  // the first Enter learns 候選自
      Type(rowCtrl, "c.4vm03y4");
      const std::string shown = rowClient.marked;
      assert(reranked || shown == "候選字");
      rowCtrl.refine();
      background.refines->waitIdle();  // done, not yet delivered
      rowCtrl.dropRefine();
      settle();
      assert(rowClient.marked == shown && rowCtrl.refinePending());
      if (reranked) {
        rowCtrl.refine();
        settle();
        assert(rowClient.marked == "候選自");
      }
      rowClient.committed.clear();
      assert(rowCtrl.handleKey(Special(ProjectKey::Key::kReturn)) && rowClient.committed == "候選自");
    }
    Type(first, "c.4vm03y4");
    first.refine();
    rowCtrl.dropRefine();
    settle();
    assert(firstClient.marked == "候選自");
    EscapeAll(first, firstClient);

    // Keep the worker busy past Enter's deadline. Learning must not wait for it either.
    localSettings.set(Setting::kRememberChoices, 1);
    background.personal = std::make_shared<PersonalModel>();
    FakeClient timeoutClient;
    Controller timeoutCtrl(background, timeoutClient);
    timeoutCtrl.setDeferredRerank(true);
    Type(timeoutCtrl, "c.4vm03y4");
    const std::string fallback = timeoutClient.marked;
    assert(fallback == "候選字" && timeoutCtrl.refinePending());
    std::promise<void> started, release;
    background.refines->submit([&](const CancelToken&) {
      started.set_value();
      assert(release.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
      return RefineCoordinator::Apply{};
    }, {});
    started.get_future().wait();
    assert(timeoutCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    release.set_value();
    settle();
    assert(timeoutClient.committed == fallback && timeoutClient.marked.empty());
    assert(!background.personal->empty());
  }
  // With digit picking, the row shown while typing is numbered and a digit takes its word; a digit
  // with nothing composed is the app's.
  settings.set(Setting::kDigitPicks, 1);
  Type(controller, "shi");
  assert(client.panel.selectedRow == 0 && client.panel.rows.size() == 1 && client.panel.rows[0].size() > 1);
  std::string pickedWord = client.panel.rows[0][1];
  // It is the only word, so choosing it sends it.
  committedBefore = client.committed;
  assert(controller.handleKey(Press("2")) && client.marked.empty() && client.committed == committedBefore + pickedWord);
  client.committed = committedBefore;
  assert(!controller.handleKey(Press("2")));
  // Backspace right after a choice puts the letters back; after more typing it deletes a letter.
  Type(controller, "zheshiceshi");
  std::string letters = client.marked;
  assert(controller.handleKey(Press("2")) && client.marked != letters);
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == letters);
  assert(controller.handleKey(Press("2")));
  std::string chosen = client.marked;
  Type(controller, "a");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == chosen);
  EscapeAll(controller, client);
  // Space takes the highlighted word while others follow it, and sends the sentence at the last.
  committedBefore = client.committed;
  Type(controller, "zheshiceshi");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.committed == committedBefore && !client.marked.empty() && client.marked != letters);
  for (int presses = 0; presses < 3 && !client.marked.empty(); presses++) {
    assert(client.committed == committedBefore);  // nothing is sent before the last word
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  }
  assert(client.marked.empty() && client.committed.size() > committedBefore.size());
  client.committed = committedBefore;
  // In a column, the first Down goes to the second word, the first being highlighted already.
  settings.set(Setting::kVertical, 1);
  Type(controller, "zheshiceshi");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.selection == 1);
  EscapeAll(controller, client);
  settings.remove(Setting::kVertical);
  settings.remove(Setting::kDigitPicks);
  // 獨立輸入視窗: the letters go over the proof row instead, ‸ at a cursor inside them.
  settings.set(Setting::kInputWindow, 1);
  Type(controller, "nihao");
  assert(client.marked == "　" && client.panel.spelling == "ni hao" && Joined(client.panel.segments).size() == nihao.size());
  assert(client.typed == "ni hao" && client.typedCaret == 6 && client.sentence == Joined(client.panel.segments));
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && client.panel.spelling == "ni‸ hao");
  EscapeAll(controller, client);
  settings.remove(Setting::kInputWindow);
  // #27: promote 辦公室 so the test does not depend on its score relative to 幫手.
  std::ofstream(env.userPhrasesPath) << "辦公室 ㄅㄢˋ-ㄍㄨㄥ-ㄕˋ\n";
  settings.set(Setting::kInputWindow, 1);
  Type(controller, "bangs");
  assert(Joined(client.panel.segments) == "辦公室" && client.panel.spelling == "ban g s");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.candidates().front() == "辦公室" && client.panel.spelling == "ban g s");
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  assert(controller.candidates().size() > 1 && controller.candidates()[1] == "幫手" && client.panel.spelling == "bang s");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && client.panel.spelling == "ban g s");
  EscapeAll(controller, client);
  settings.remove(Setting::kInputWindow);
  Type(controller, "bangs");
  assert(client.marked == "ban g s" && client.caret == 7);
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "bang");
  Type(controller, "shou");
  assert(client.marked == "bang shou" && Joined(client.panel.segments) == "幫手");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);
  // Without 簡拼 too, a whole syllable goes into the sentence as it is spelled, so the cursor moves
  // and Down opens the candidates without a tone; letters that are no syllable yet stand for those
  // they begin, so the sentence keeps a word for them.
  int abbreviatedBefore = settings.get(Setting::kAbbreviated);
  settings.set(Setting::kAbbreviated, 0);
  Type(controller, "nihao");
  assert(client.marked == "ni hao" && client.panel.pendingReading.empty() && Joined(client.panel.segments).size() == nihao.size());
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && client.caret == 2);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && !controller.candidates().empty());
  EscapeAll(controller, client);
  Type(controller, "nizh");
  assert(client.marked == "ni zh" && client.panel.pendingReading.empty());
  EscapeAll(controller, client);
  settings.set(Setting::kAbbreviated, abbreviatedBefore);
  // Typed without tones, as pinyin mostly is, +, Shift+arrows and Delete write the word's whole reading,
  // as its lines need: the likeliest the dictionary has for it.
  std::filesystem::remove(env.userPhrasesPath);
  std::filesystem::remove(excludedPath);
  Type(controller, "nihao");
  std::string toneless = Joined(client.panel.segments);
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.candidates()[0] == toneless);
  assert(controller.handleKey(Press("+")) && ReadFileText(env.userPhrasesPath) == toneless + " ㄋㄧˇ-ㄏㄠˇ\n");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);
  Type(controller, "nihao");
  assert(controller.handleKey(shiftLeft) && controller.handleKey(shiftLeft) && controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(ReadFileText(env.userPhrasesPath) == toneless + " ㄋㄧˇ-ㄏㄠˇ\n");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);
  Type(controller, "nihao");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.candidates()[0] == toneless);
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)) && controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(ReadFileText(excludedPath) == toneless + " ㄋㄧˇ-ㄏㄠˇ\n");
  EscapeAll(controller, client);
  Type(controller, "nihao");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)) && controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(std::find(controller.candidates().begin(), controller.candidates().end(), toneless) == controller.candidates().end());  // excluded
  EscapeAll(controller, client);
  std::filesystem::remove(excludedPath);
  // Backspace takes a letter off, a tone first, as the letters are what shows; a picked word goes whole.
  Type(controller, "ni3hao3");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni3 hao");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni3 ha");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni3 h");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni3");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni");
  Type(controller, "hao");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.marked == "你好");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni");  // the word is gone with 好
  EscapeAll(controller, client);
  // 國語羅馬字 spells the tone: nii for ㄋㄧˇ.
  settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kGwoyeu));
  Type(controller, "niihao");
  assert(client.marked == "nii hao");
  EscapeAll(controller, client);
  settings.set(Setting::kKeyboardLayout, 5);
  TapShift(controller);
  for (std::string key : {"n", "i", "3", "h", "a", "o", "3"}) {
    assert(!controller.handleKey(Press(key)));
    client.committed += key;
  }
  assert(client.panelVisible && Joined(client.panel.segments) == nihao && client.panel.replacedText == "ni3hao3");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && Joined(client.panel.segments) == nihao);
  EscapeAll(controller, client);
  // Space commits the sentence; Return sends the letters as typed, one taken back with Backspace
  // included; Down opens the candidates, where Space picks as Return does.
  client.committed.clear();
  Type(controller, "ni3hao3");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed == nihao && client.marked.empty());
  client.committed.clear();
  Type(controller, "nihaoo");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed == "nihao" && client.marked.empty());
  // A layout's Shift for a digit or a mark is part of the character: AZERTY's digits take Shift, which a
  // tone keeps; German's ' is Shift too.
  auto typedAs = [](std::string typed, bool shift = false) {
    KeyEvent event = Press(std::move(typed));
    event.shift = shift;
    return event;
  };
  for (const KeyEvent& event : {typedAs("n"), typedAs("i"), typedAs("3", true), typedAs("h"),
                                typedAs("a"), typedAs("o"), typedAs("3", true)}) {
    assert(controller.handleKey(event));
  }
  assert(client.marked == "ni3 hao3");
  EscapeAll(controller, client);
  client.committed.clear();
  for (const KeyEvent& event : {typedAs("n"), typedAs("i"), typedAs("h"), typedAs("a"), typedAs("o")}) {
    assert(controller.handleKey(event));
  }
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed == "nihao");
  for (const KeyEvent& event : {typedAs("x"), typedAs("i"), typedAs("'", true), typedAs("a"), typedAs("n")}) {
    assert(controller.handleKey(event));
  }
  assert(client.marked == "xi an" && Joined(client.panel.segments).starts_with("西"));  // ' ended xi
  EscapeAll(controller, client);
  // A character outside ASCII, as German's ü, goes into the composition as itself, where Backspace takes it
  // back; with nothing open the app types it. A Mac function key's private-use character does neither.
  KeyEvent umlaut = typedAs("ü");
  assert(!controller.handleKey(umlaut));
  client.committed.clear();
  Type(controller, "ni3");
  std::string ni = Joined(client.panel.segments);
  assert(controller.handleKey(Press("\uF704")) && client.marked == "ni3");
  assert(controller.handleKey(umlaut) && client.marked == "ni3ü");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "ni3");
  assert(controller.handleKey(umlaut) && controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(client.committed == ni + "ü" && client.marked.empty());
  client.committed.clear();
  Type(controller, "ni3hao3");
  // Explicitly moving to the end still allows choosing the last syllable first.
  assert(controller.handleKey(Special(ProjectKey::Key::kEnd)));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && !controller.candidates().empty());
  assert(client.marked == "ni3 hao3" && client.activeLength > 0);  // chosen from, the letters stay
  // The word picked goes in as itself, the syllables before it still as letters.
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.committed.empty());
  assert(client.marked.starts_with("ni3") && !client.marked.ends_with("hao3"));
  std::string shown = client.marked;
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed == shown && client.marked.empty());
  client.committed.clear();
  EscapeAll(controller, client);
  // An ü key types 全拼's v within a syllable: lü4 as lv4.
  Type(controller, "lv4");
  std::string lv = client.marked;
  EscapeAll(controller, client);
  for (const KeyEvent& event : {typedAs("l"), typedAs("ü"), typedAs("4")}) assert(controller.handleKey(event));
  assert(client.marked == lv);
  EscapeAll(controller, client);
  // A dead key (German ^, where US ` is) goes to the app, which joins it to the next key, instead of opening
  // the punctuation list; typed within a composition, the composition goes first.
  KeyEvent dead = typedAs("");
  dead.dead = true;
  client.committed.clear();
  assert(!controller.handleKey(dead) && !client.panelVisible && client.marked.empty());
  Type(controller, "ni3");
  assert(!controller.handleKey(dead) && client.committed == ni && client.marked.empty());
  // 微軟雙拼's ; spells ing after an initial (j; for jing) and is punctuation with nothing open.
  settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kMicrosoft));
  // By default (kShuangpinKeys = 1), its composition shows the keys typed, run together (#45).
  assert(settings.flag(Setting::kShuangpinKeys));
  Type(controller, "bzj;bz");
  assert(std::count(client.panel.doubtful.begin(), client.panel.doubtful.end(), true) == 0);
  assert(client.marked == "bzj;bz" && Joined(client.panel.segments).starts_with("北京"));
  EscapeAll(controller, client);
  Type(controller, "lqxmu");
  assert(client.marked == "lqxmu");
  Type(controller, "g4");
  assert(client.marked == "lqxmug4");
  for (const char* left : {"lqxmug", "lqxmu", "lqxm", "lqx", "lq", "l"}) {
    assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == left);
  }
  EscapeAll(controller, client);
  // With kShuangpinKeys turned off, its composition spells 漢語拼音 (a lone initial as its initial: u for sh).
  settings.set(Setting::kShuangpinKeys, 0);
  Type(controller, "bzj;bz");
  assert(client.marked.starts_with("bei jing ") && Joined(client.panel.segments).starts_with("北京"));
  EscapeAll(controller, client);
  Type(controller, "lqxmu");
  assert(client.marked == "liu xian sh");
  Type(controller, "g");
  assert(client.marked == "liu xian sheng");
  // Backspace takes back a key, not a letter of the 漢語拼音 shown, a typed tone first.
  Type(controller, "4");
  for (const char* left : {"liu xian sheng", "liu xian sh", "liu xian", "liu x", "liu", "l"}) {
    assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == left);
  }
  EscapeAll(controller, client);
  settings.remove(Setting::kShuangpinKeys);
  client.committed.clear();
  Type(controller, "bzj;;");
  assert(client.committed == "北京；" && client.marked.empty());
  client.committed.clear();
  // German's ; is Shift with a key, which ; keeps.
  Type(controller, "bzj;");
  std::string jing = client.marked;
  EscapeAll(controller, client);
  for (const KeyEvent& event : {typedAs("b"), typedAs("z"), typedAs("j"), typedAs(";", true)}) {
    assert(controller.handleKey(event));
  }
  assert(client.marked == jing);
  EscapeAll(controller, client);
  settings.remove(Setting::kKeyboardLayout);
  // In Zhuyin too, where it is on a Zhuyin key (大千's - is ㄦ).
  KeyEvent deadZhuyin = Press("-");
  deadZhuyin.dead = true;
  assert(!controller.handleKey(deadZhuyin) && client.marked.empty() && !client.panelVisible);
  // 簡體中文's own layout, by default (-1) 繁體中文's, is the one typed with while Simplified is written.
  // Switching 繁/簡 switches the layout too, and what was typed in one goes to the app first; with the
  // same layout the composition stays and only its script changes.
  assert(settings.get(Setting::kSimplifiedKeyboardLayout) == -1);
  settings.set(Setting::kSimplified, 1);
  settings.set(Setting::kSimplifiedKeyboardLayout, 5);
  controller.showMode();
  assert(client.indicator == "拼半簡");
  client.committed.clear();
  Type(controller, "ni3hao3");
  std::string simplifiedNihao = ToSimplified(*env.simplified, nihao);
  assert(client.marked == "ni3 hao3" && Joined(client.panel.segments) == simplifiedNihao);
  controller.toggleSimplified();
  assert(client.committed == simplifiedNihao && client.marked.empty() && client.indicator == "ㄅ半繁");
  Type(controller, "su3cl3");
  assert(client.marked == nihao);
  controller.toggleSimplified();
  assert(client.committed == simplifiedNihao + nihao && client.marked.empty() && client.indicator == "拼半簡");
  settings.set(Setting::kSimplifiedKeyboardLayout, 0);
  Type(controller, "su3cl3");
  controller.toggleSimplified();
  assert(client.marked == nihao && client.indicator == "ㄅ半繁");
  EscapeAll(controller, client);
  settings.remove(Setting::kSimplifiedKeyboardLayout);
  settings.remove(Setting::kTraditional);
  settings.set(Setting::kSimplified, 0);

  // ` opens the list of symbols: a digit picks one, Escape takes the list out again, and a capital
  // letter swaps it for that letter's list.
  Type(controller, "`");
  assert(controller.candidates().size() > 100 && controller.panel() && controller.panel()->expanded);  // the whole list
  assert(controller.panel()->segments[0] == "符號");
  assert(controller.handleKey(Press("2")) && client.marked == "，");
  EscapeAll(controller, client);
  Type(controller, "`");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty());
  Type(controller, "`");
  assert(controller.handleKey(Shifted("A")));
  assert(std::find(controller.candidates().begin(), controller.candidates().end(), "Ａ") != controller.candidates().end());
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty());

  // Emoji: a word's reading offers its emoji after the words, and ~ opens the groups after ～, a group its emoji,
  // once 表情符號表 is on (off by default).
  settings.set(Setting::kEmojiList, 1);
  std::string emojiPath = (std::filesystem::path(env.userPhrasesPath).parent_path() / "ControllerTest-emoji.txt").string();
  std::ofstream(emojiPath) << "G\t表情\t😀 😃\nG\t動物\t🐶 🐱\nK\tㄨㄛˇ\t😀\nK\tㄐㄧㄣ-ㄊㄧㄢ\t☀️\n";
  env.lm->loadEmoji(emojiPath);
  // Passive typing row omits emojis so typing never decodes emoji bitmaps, while choosing keeps them and page counts match.
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "rup wu0 ");
  assert(client.panelVisible && !client.panel.rows.empty());
  assert(std::find(client.panel.rows[0].begin(), client.panel.rows[0].end(), "☀️") == client.panel.rows[0].end());
  {
    std::string emojiTypingPage = client.panel.pageLabel;
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    assert(client.panel.pageLabel == emojiTypingPage);
    assert(std::find(controller.candidates().begin(), controller.candidates().end(), "☀️") != controller.candidates().end());
  }
  EscapeAll(controller, client);
  settings.remove(Setting::kCandidatePosition);
  // Fast-path span estimator covers CJK, Kana, Bopomofo, and single emoji (ZWJ, flags, keycaps, variation selectors).
  assert(Metrics::IsSingleEmoji("😀") && Metrics::IsSingleEmoji("☀️") && Metrics::IsSingleEmoji("🇹🇼") &&
         Metrics::IsSingleEmoji("1️⃣") && Metrics::IsSingleEmoji("👨‍👩‍👧‍👦") && Metrics::IsSingleEmoji("Ⓜ️"));
  assert(!Metrics::IsSingleEmoji("我") && !Metrics::IsSingleEmoji("我😀") && !Metrics::IsSingleEmoji("😀😀") &&
         !Metrics::IsSingleEmoji("abc"));
  assert(Metrics::EstimatedFullWidthUnits("我") == 1 && Metrics::EstimatedFullWidthUnits("我們") == 2 &&
         Metrics::EstimatedFullWidthUnits("程式設計") == 4 && Metrics::EstimatedFullWidthUnits("😀") == 1 &&
         Metrics::EstimatedFullWidthUnits("ChatGPT") == 0);
  Type(controller, "ji3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(std::find(controller.candidates().begin(), controller.candidates().end(), "😀") != controller.candidates().end());
  EscapeAll(controller, client);
  Type(controller, "~");
  assert((controller.candidates() == std::vector<std::string>{"～", "表情", "動物"}));
  assert(controller.panel()->segments[0] == "Emoji");
  assert(controller.handleKey(Press("3")));  // the group
  assert(controller.panel()->segments[0] == "動物");
  assert((controller.candidates() == std::vector<std::string>{"🐶", "🐱"}));
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));  // back to the groups, on the second
  assert((controller.candidates() == std::vector<std::string>{"～", "表情", "動物"}) && controller.panel()->selection == 2);
  assert(controller.handleKey(Press("3")));
  assert(controller.handleKey(Press("2")) && client.marked == "🐱");
  EscapeAll(controller, client);
  Type(controller, "~");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty());
  Type(controller, "~");  // ～, the list's first, as the key typed it before the list
  assert(controller.handleKey(Press("1")) && client.marked == "～");
  EscapeAll(controller, client);
  settings.set(Setting::kEmojiList, 0);  // off, ~ types ～ and goes on typing
  Type(controller, "~~");
  assert(client.marked == "～～" && (!controller.panel() || controller.panel()->segments.empty() || controller.panel()->segments[0] != "Emoji"));
  KeyEvent emojiKey = Press(";");
  emojiKey.control = emojiKey.emojiList = true;  // a key of the platform's own for them, Ctrl+;: the groups alone, typing nothing
  assert(controller.handleKey(emojiKey) && controller.panel()->segments[0] == "Emoji" && client.marked == "～～");
  assert((controller.candidates() == std::vector<std::string>{"表情", "動物"}));
  assert(controller.handleKey(Press("2")) && controller.handleKey(Special(ProjectKey::Key::kEscape)));  // back to them
  assert((controller.candidates() == std::vector<std::string>{"表情", "動物"}) && controller.panel()->selection == 1);
  assert(controller.handleKey(Press("2")) && controller.handleKey(Press("1")) && client.marked == "～～🐶");
  EscapeAll(controller, client);
  settings.set(Setting::kEmojiList, 1);
  env.lm->loadEmoji("");
  std::filesystem::remove(emojiPath);

  // A list never picked from is taken out, not sent: when the app is left, and by Up past its first
  // row; Tab and Delete do nothing inside it.
  std::ofstream(emojiPath) << "G\t表情\t😀 😃\nG\t動物\t🐶 🐱\n";
  env.lm->loadEmoji(emojiPath);
  size_t sentBefore = client.committed.size();
  Type(controller, "~");
  controller.deactivate();
  assert(client.committed.size() == sentBefore && client.marked.empty());
  Type(controller, "ji3~");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && controller.panel()->segments[0] == "Emoji");
  assert(controller.handleKey(Special(ProjectKey::Key::kForwardDelete)) && !controller.panel()->excluding);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));  // the list first, then
  Type(controller, "~");
  controller.handleKey(Special(ProjectKey::Key::kUp));
  controller.handleKey(Special(ProjectKey::Key::kUp));
  assert(client.marked == "我");
  EscapeAll(controller, client);
  env.lm->loadEmoji("");
  std::filesystem::remove(emojiPath);
  settings.remove(Setting::kEmojiList);

  // 聯想詞, off by default: Enter commits 輸入 and nothing follows.
  Type(controller, "gj bj4");
  assert(client.marked == "輸入");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && !client.panelVisible);
  // On, a row without digit labels offers what follows the word committed; Shift with a digit commits
  // one, as do a click and, when they pick, the keypad's digits.
  settings.set(Setting::kAssociatedPhrases, 1);
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.committed.substr(before) == "輸入" && client.panelVisible && client.panel.selectedRow == -1);
  const std::vector<std::string> following = client.panel.rows[0];
  assert(following.size() > 2 && following[0] == "法");
  // Shift with the digit key 1 picks the first, whatever the layout types with it (German's Shift+2 is ").
  KeyEvent shiftedOne = Shifted("!");
  shiftedOne.digitKey = '1';
  assert(controller.handleKey(shiftedOne) && !client.panelVisible && client.marked.empty());
  assert(client.committed.substr(before) == "輸入法");
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  controller.clickCandidate(0, 1);
  assert(client.committed.substr(before) == "輸入" + following[1] && !client.panelVisible);
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.panelVisible);  // Tab sends it too
  KeyEvent keypadThree = Press("3");
  keypadThree.numpad = true;
  settings.set(Setting::kKeypadPicks, 1);
  assert(controller.handleKey(keypadThree));
  settings.set(Setting::kKeypadPicks, 0);
  assert(client.committed.substr(before) == "輸入" + following[2] && !client.panelVisible);
  // Escape closes the row; any other key closes it and goes on: Enter to the app, Zhuyin into a new composition.
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && !client.panelVisible);
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  assert(!controller.handleKey(Special(ProjectKey::Key::kReturn)) && !client.panelVisible);
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  Type(controller, "j");
  assert(client.marked == "ㄨ" && client.committed.substr(before) == "輸入輸入輸入");
  EscapeAll(controller, client);
  // A word typed without tones (ㄨㄛㄇㄣ) has the phrases of its first character that start with it.
  Type(controller, "jiap");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && HasSuffix(client.committed, "我們"));
  assert(client.panelVisible && client.panel.rows[0][0] == "的");
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && !client.panelVisible);
  // A touch screen's pick, as on iOS (candidates for the word before the cursor), sends the
  // sentence with the word picked, and the row follows it.
  settings.set(Setting::kCandidatePosition, 1);
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const auto pickedAt = std::find(controller.candidates().begin(), controller.candidates().end(), "輸入");
  assert(pickedAt != controller.candidates().end());
  controller.chooseAndCommit(static_cast<int>(pickedAt - controller.candidates().begin()));
  assert(client.committed.substr(before) == "輸入" && client.marked.empty());
  assert(client.panelVisible && client.panel.rows[0] == following);
  controller.clickCandidate(0, 0);
  assert(client.committed.substr(before) == "輸入法" && !client.panelVisible);
  // Duplicate suffixes from multiple readings of the same phrase (e.g. 電腦輔助教學) appear only once.
  Type(controller, "2u04sl3");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  {
    std::vector<std::string> unique = client.panel.rows[0];
    std::sort(unique.begin(), unique.end());
    assert(std::adjacent_find(unique.begin(), unique.end()) == unique.end());
  }
  // Those past a row follow as the candidates' grid has them: paged, ↓ unfolds onto the next row,
  // whose phrases Shift with a digit then picks, and ↑ from the first row folds it back.
  assert(client.panel.pageLabel.rfind("1/", 0) == 0 && client.panel.selectedRow == -1);
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.expanded && client.panel.rows.size() > 1 && client.panel.selectedRow == 1 && client.panel.selection == -1);
  {
    const std::string secondRow = client.panel.rows[1][0];
    assert(controller.handleKey(Special(ProjectKey::Key::kUp)) && client.panel.expanded && client.panel.selectedRow == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kUp)) && !client.panel.expanded && client.panel.selectedRow == -1);
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    before = client.committed.size();
    assert(controller.handleKey(shiftedOne) && client.committed.substr(before) == secondRow && !client.panelVisible);
  }
  Type(controller, "2u04sl3");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.panelVisible);
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && !client.panelVisible);
  settings.remove(Setting::kCandidatePosition);
  settings.remove(Setting::kAssociatedPhrases);

  // A click from anywhere, the server's pipe on Windows included, picks nothing it should not.
  Type(controller, "rup ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  std::string unclicked = client.marked;
  controller.clickCandidate(0, INT_MAX);
  controller.clickCandidate(INT_MAX, 0);
  controller.toggleGrid();
  controller.clickCandidate(INT_MAX, INT_MAX);
  assert(client.marked == unclicked);
  EscapeAll(controller, client);

  // The controller keeps its composer, yet each composition looks a date up anew: after
  // midnight, ㄐㄧㄣ ㄊㄧㄢ offers the new day's.
  {
    std::string date = "day one";
    env.lm->setMacroConverter([&date](const std::string& value) { return value == "MACRO@DATE_TODAY_MEDIUM" ? date : value; });
    auto offers = [&](const std::string& value) {
      Type(controller, "rupwu0");
      assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
      const std::vector<std::string>& values = controller.candidates();
      bool found = std::find(values.begin(), values.end(), value) != values.end();
      EscapeAll(controller, client);
      return found;
    };
    assert(offers("day one"));
    date = "day two";
    assert(offers("day two"));
    env.lm->setMacroConverter(nullptr);
  }

  // A click picks what it lands on, in the row, in the unfolded grid and in the row shown while
  // typing. Last, as what it picks is remembered.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  std::string clicked = client.panel.rows[0][1];
  controller.clickCandidate(0, 1);
  assert(Contains(client.marked, clicked));
  EscapeAll(controller, client);
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
  controller.toggleGrid();
  assert(client.panel.expanded && client.panel.rows.size() > 1);
  controller.toggleGrid();
  assert(!client.panel.expanded);
  // The wheel turns the rows and stops at either end.
  {
    std::vector<std::string> first = client.panel.rows[0];
    settings.set(Setting::kWheelScroll, 0);
    assert(!controller.scrollCandidates(1) && client.panel.rows[0] == first);
    settings.set(Setting::kWheelScroll, 1);  // off by default on Windows
    assert(controller.scrollCandidates(1));
    assert(client.panel.rows[0] != first);
    assert(controller.scrollCandidates(-1));
    assert(client.panel.rows[0] == first);
    assert(!controller.scrollCandidates(-1));
    assert(client.panel.rows[0] == first);
    controller.scrollCandidates(INT_MAX / 2);
    std::vector<std::string> last = client.panel.rows[0];
    controller.scrollCandidates(1);
    assert(client.panel.rows[0] == last && last != first);
    controller.scrollCandidates(-INT_MAX / 2);
    assert(client.panel.rows[0] == first);
    settings.remove(Setting::kWheelScroll);
  }
  controller.toggleGrid();
  clicked = client.panel.rows.back().back();
  controller.clickCandidate(static_cast<int>(client.panel.rows.size()) - 1, static_cast<int>(client.panel.rows.back().size()) - 1);
  assert(Contains(client.marked, clicked));
  EscapeAll(controller, client);
  Type(controller, "rup ");
  assert(client.panel.selectedRow == -1 && client.panel.rows[0].size() > 1);
  clicked = client.panel.rows[0][1];
  controller.clickCandidate(0, 1);
  assert(Contains(client.marked, clicked));
  controller.clickCandidate(5, 0);  // nothing there
  EscapeAll(controller, client);
  // Likewise before anything was ever chosen, and out of the row picks nothing.
  {
    FakeClient fresh;
    Controller first(env, fresh);
    Type(first, "rup ");
    assert(fresh.panel.selectedRow == -1 && fresh.panel.rows[0].size() > 1);
    std::string typed = fresh.marked;
    first.clickCandidate(0, INT_MAX);
    assert(fresh.marked == typed);
    clicked = fresh.panel.rows[0][1];
    first.clickCandidate(0, 1);
    assert(Contains(fresh.marked, clicked));
  }

  // An app that reports text before the caret other than what was typed (Electron's editors on
  // Wayland send "\n\n"): Tab cannot replace the English, so no Tab hint promises it.
  {
    struct StaleClient : FakeClient {
      std::string textBeforeCaret() override { return "\n\n"; }
    };
    Environment staleEnv = env;
    StaleClient stale;
    Controller english(staleEnv, stale);
    if (!english.englishMode()) TapShift(english);
    assert(english.englishMode());
    for (std::string key : {"j", "i", "3", "c", "l", "3"}) assert(!english.handleKey(Press(key)));
    assert(!stale.panelVisible || stale.panel.keyHint.empty());
    assert(!english.handleKey(Special(ProjectKey::Key::kTab)));
  }

  // When an app cannot report textBeforeCaret() (e.g. a terminal or Wayland app without
  // surrounding text), the controller supplies recently committed Han text until reset or navigation.
  {
    std::string path = (TestRoot() / "ControllerTest-recent-bigram.bin").string();
    {
      struct BlindClient : FakeClient {
        std::string textBeforeCaret() override { return ""; }
        bool knowsTextBeforeCaret() const override { return false; }
      };
      assert(ProjectKey::Bigram::save(path, {"第一", "列"}, {{0ull << 32 | 1, -0.5f}}));
      auto recentBigram = std::make_shared<ProjectKey::Bigram>();
      assert(recentBigram->load(path));
      Environment recentEnv = env;
      recentEnv.bigram = recentBigram;
      recentEnv.models++;
      BlindClient blind;
      Controller recent(recentEnv, blind);
      Type(recent, "2u4u ");
      assert(recent.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(HasSuffix(blind.committed, "第一"));
      Type(recent, "xu,4g6");
      assert(blind.marked.rfind("列", 0) == 0);
      EscapeAll(recent, blind);
      recent.reset();
      Type(recent, "xu,4g6");
      assert(blind.marked == "獵食");
      EscapeAll(recent, blind);
    }
    std::remove(path.c_str());
  }

  // The update check: a newer tag only, number by number, and never a tag that is no version.
  assert(ProjectKey::NewerRelease(R"({"url": "x", "tag_name": "v0.10.1", "name": "Project Key 0.10.1"})", "0.10.0") == "0.10.1");
  assert(ProjectKey::NewerRelease(R"({"tag_name":"v0.10.0"})", "0.9.3") == "0.10.0");
  assert(!ProjectKey::NewerRelease(R"({"tag_name": "v0.9.3"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name": "v0.10.0"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name": "v0.11.0-beta"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"message": "API rate limit exceeded"})", "0.10.0"));
  // Malformed JSON without colon after tag_name, stray property after malformed tag_name, empty tag, and trailing-zero equivalence.
  assert(!ProjectKey::NewerRelease(R"({"url": "v9.9.9", "tag_name" "v9.9.9"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name" "bad", "other": "v9.9.9"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name": null, "other": "v9.9.9"})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name": ""})", "0.10.0"));
  assert(!ProjectKey::NewerRelease(R"({"tag_name": "v1.0.0"})", "1.0"));
  assert(ProjectKey::NewerRelease(R"({"tag_name": "v1.0.1"})", "1.0") == "1.0.1");

  // UserChoices secondary index for newWordsFor stays in sync across learn/forget/clear/save/load.
  {
    UserChoices uc;
    assert(uc.learnNewWord("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵", false, 100));
    assert(uc.newWordsFor("ㄒㄧㄠˇ-ㄐㄧㄢˋ", 100) == std::vector<std::string>{"小鍵"});
    assert(uc.newWordsFor("ㄅㄨˋ-ㄘㄨㄣˊ-ㄗㄞˋ", 100).empty());
    assert(uc.forget("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    assert(uc.newWordsFor("ㄒㄧㄠˇ-ㄐㄧㄢˋ", 100).empty());
    assert(uc.learnNewWord("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵", false, 100));
    uc.clear();
    assert(uc.newWordsFor("ㄒㄧㄠˇ-ㄐㄧㄢˋ", 100).empty());
  }

  // 主題色: the presets as they are; a system's or the user's own color made readable on both windows.
  {
    using namespace Metrics::Colors;
    assert(ThemeOf(kTeal) == (Theme{kAccent, kAccentSoft, Light::kAccentSoft}));
    assert(ThemeOf(kBlue).accent == 0x1f6fd1 && ThemeOf(99) == ThemeOf(kTeal));
    assert(ThemeOf(kSystemTheme) == ThemeOf(kTeal) && ThemeOf(kCustomTheme, 0x123456) == ThemeOf(kTeal));
    assert(ThemeOf(kSystemTheme, 0x0a6fe0).accent == 0x0a6fe0);  // dark enough already
    for (uint32_t own : {0xffffffu, 0xd4a017u, 0x007affu, 0x000000u, 0xff2d55u}) {
      Theme theme = ThemeOf(kCustomTheme, kNoColor, own);
      assert(ContrastRatio(theme.accent, 0xffffff) >= 4.5 && ContrastRatio(theme.accent, Light::kBackground) >= 4.5);
      assert(ContrastRatio(theme.accentSoft, kBackground) >= 4.5 && theme.lightAccentSoft == theme.accent);
    }
    assert(ThemeOf(kCustomTheme, kNoColor, 0xff123456) == ThemeOf(kCustomTheme, kNoColor, 0x123456));
  }

  // A compositor shifts the wider popup at the right edge. Give both the same extent.
  for (auto pair : {Metrics::AlignedPopups(67, 744, 698, 180, 0), Metrics::AlignedPopups(67, 744, 180, 698, 0),
                    Metrics::AlignedPopups(67, 744, 180, 0, 698)}) {
    assert(pair.left == 46 && pair.right() == 744);
  }
  assert(Metrics::AlignedPopups(-16, 800, 300, 120, 0).left == 0);
  assert(Metrics::AlignedPopups(80, 800, 300, 120, 0).right() == 380);
  assert(Metrics::AlignedPopups(80, 200, 300, 120, 0).left == 0);

  const float proofHeight = Metrics::ProofRowHeight(false);
  assert(proofHeight == Metrics::RowsHeight({{Metrics::CellBox{}}}));
  assert(Metrics::ProofRowHeight(true) == proofHeight + Metrics::kProofLine);
  assert(2 * Metrics::kProofPad + Metrics::kProofLine == proofHeight);

  // The window glides to the caret, from wherever an interrupted animation left it.
  for (bool pinMaxY : {false, true}) {
    Metrics::PanelResize<int> resize{{-320, 480, 475, 87}, {-200, 400, 120, 48}, pinMaxY};
    assert(resize.changes());
    auto start = resize.at(0), half = resize.at(0.5), end = resize.at(1);
    assert(start.x == -200 && start.width == 120 && start.height == 48);
    assert(pinMaxY ? start.y + start.height == 448 : start.y == 400);
    assert(half.x == -260 && (pinMaxY ? half.y + half.height == 508 : half.y == 440));
    assert(end.x == -320 && end.y == 480 && end.width == 475 && end.height == 87);
    Metrics::PanelResize<double> move{{520.5, -18.5, 120, 48}, {500.5, -18.5, 120, 48}, pinMaxY};
    assert(move.changes() && move.at(0.5).x == 510.5 && move.at(0.5).y == -18.5);
    Metrics::PanelResize<double> still{{520.5, -18.5, 120, 48}, {520.5, -18.5, 120, 48}, pinMaxY};
    assert(!still.changes());
  }

  // The first candidate stays put on a short last page above the input line.
  for (double scale : {0.8, 1.0, 1.25, 1.5}) {
    int page = Metrics::FullPageHeight(true, 6, scale);
    int shortPage = Metrics::FullPageHeight(false, 6, scale);
    assert(page == std::ceil(256 * scale));
    for (int height : {shortPage, page}) {
      assert(Metrics::CandidateTopOffset(true, true, page, height) == -page);
      assert(Metrics::CandidateTopOffset(false, true, page, height) == 0);
      assert(Metrics::CandidateTopOffset(true, false, page, height) == -height);
    }
  }

  // The Wayland popup stays above the caret with 150 px below it, even
  // when the expanded grid collapses to one row or just the proof.
  for (int actual : {48, 102, 254}) {
    int needed = Metrics::PlacementHeight(false, 6, 1, proofHeight, actual, Controller::kExpandedRows);
    assert(needed == 254 && Metrics::PlaceAbove(500, 150, needed));
  }
  assert(Metrics::PlacementHeight(true, 6, 1, proofHeight, 48, Controller::kExpandedRows) == 310);

  // Short pages and optional proof use the same side.
  for (bool vertical : {false, true}) {
    int full = Metrics::PlacementHeight(vertical, 6, 1, proofHeight, 0);
    assert(full == (vertical ? 310 : 102));
    assert(Metrics::PlacementHeight(vertical, 6, 1, proofHeight, 48) == full);
    assert(Metrics::PlacementHeight(vertical, 6, 1, proofHeight, 400) == 400);
    assert(Metrics::PlaceAbove(500, 75, full));
    assert(!Metrics::PlaceAbove(500, full, full));
    assert(!Metrics::PlaceAbove(20, 75, full));
    for (int height : {48, full}) {
      assert(Metrics::PanelY(true, 500, 520, 8, height) + height == 492);
      assert(Metrics::PanelY(false, 500, 520, 8, height) == 528);
    }
  }

  // Panel tail metrics: reserve width for the current total page count's digits, and end the grid
  // flush with the last column (no trailing cell gap) so the page label sits tightly beside it.
  {
    assert(Metrics::kPageLeft == 6.0f);
    assert(Metrics::ReservedPageLabel("1/6") == "9/9");
    assert(Metrics::ReservedPageLabel("1/26") == "99/99");
    assert(Metrics::ReservedPageLabel("26/26") == "99/99");
    assert(Metrics::ReservedPageLabel("1/120") == "999/999");
    assert(Metrics::ReservedPageLabel("") == "9/9");
    assert(Metrics::ReservedPageLabel("1/") == "9/9");

    constexpr float kColumnWidth = 75.0f;
    constexpr int kColumns = 6;
    float rightEdge = Metrics::GridRight(kColumnWidth, kColumns);
    assert(rightEdge == Metrics::kRowLeft + kColumns * kColumnWidth + (kColumns - 1) * Metrics::kCellGap);
    assert(Metrics::GridRight(kColumnWidth, 0) == Metrics::kRowLeft);

    std::vector<std::vector<Metrics::CellBox>> grid = {Metrics::RowCells({2, 1, 1, 1, 1}, {}, kColumnWidth, true)};
    assert(Metrics::CellsRight(grid, true, true, kColumnWidth, kColumns) == rightEdge);
    float rowMidY = Metrics::kRowTop + 10.0f;
    Metrics::PanelHit lastCell = Metrics::HitCandidates(grid, true, rightEdge, rightEdge - 0.5f, rowMidY);
    assert(lastCell.kind == Metrics::PanelHit::kCandidate && lastCell.row == 0 && lastCell.index == 4);
    Metrics::PanelHit chevron = Metrics::HitCandidates(grid, true, rightEdge, rightEdge, rowMidY);
    assert(chevron.kind == Metrics::PanelHit::kChevron);

    // Folded, cells pack at their own widths, so the row ends where its last cell does.
    std::vector<std::vector<Metrics::CellBox>> packed = {Metrics::RowCells({2, 1}, {100.0f, 60.0f}, kColumnWidth, false)};
    assert(packed[0][0].left == Metrics::kRowLeft && packed[0][0].width == 100.0f);
    assert(packed[0][1].left == Metrics::kRowLeft + 100.0f + Metrics::kCellGap);
    float packedRight = Metrics::CellsRight(packed, true, false, kColumnWidth, kColumns);
    assert(packedRight == packed[0][1].left + 60.0f && packedRight < rightEdge);
  }

  // Plain English typing and Backspace in English mode must not query textBeforeCaret() unless
  // the run ends with a Zhuyin tone key; deactivate() and reset() must clear stale transient state.
  {
    TapShift(controller);
    assert(controller.englishMode());
    client.textBeforeCaretCalls = 0;
    for (std::string key : {"m", "a", "s", "d", "f"}) {
      assert(!controller.handleKey(Press(key)));
      client.committed += key;
    }
    assert(!controller.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(client.textBeforeCaretCalls == 0);
    // Shift down followed by deactivate() must not leave shiftAlone_ armed for a later Shift up.
    controller.handleShift(true);
    controller.deactivate();
    controller.handleShift(false);
    assert(controller.englishMode());
    // reset() clears englishRun_ so an old run cannot trigger Tab conversion later.
    for (std::string key : {"j", "i", "3"}) {
      assert(!controller.handleKey(Press(key)));
      client.committed += key;
    }
    assert(client.textBeforeCaretCalls > 0);
    controller.reset();
    assert(!controller.willHandleTab(false));
    TapShift(controller);
    assert(!controller.englishMode());
  }

  // #58: bundled english-words.txt (with tools/english-words/extra/*.txt) + mixed-words/*.txt
  // C rows work both standalone and inside multi-word English phrases, without clobbering ordinary
  // English phrases or colliding with Zhuyin syllables.
  {
    std::filesystem::path dataDir = std::filesystem::path(__FILE__).parent_path() / "../../data";
    auto ew = std::make_shared<ProjectKey::EnglishWords>();
    assert(ew->load((dataDir / "english-words.txt").string()));
    auto mw = std::make_shared<ProjectKey::MixedWords>();
    assert(mw->load((dataDir / "mixed-words").string()));
    // Single-file loading remains supported alongside directory loading.
    ProjectKey::MixedWords singleFile;
    assert(singleFile.load((dataDir / "mixed-words/acronyms.txt").string()));
    assert(singleFile.officialCase("json") == "JSON");
    auto isEng = [ew](const std::string& text) { return ew->contains(text); };

    // Standalone new lowercase words & canonical-cased acronyms/brands.
    assert(ProjectKey::MixedWords::ResolveEnglish("navbar", 0, mw.get(), isEng) == "navbar");
    assert(ProjectKey::MixedWords::ResolveEnglish("hotfix", 0, mw.get(), isEng) == "hotfix");
    assert(ProjectKey::MixedWords::ResolveEnglish("rebase", 0, mw.get(), isEng) == "rebase");
    assert(ProjectKey::MixedWords::ResolveEnglish("roadmap", 0, mw.get(), isEng) == "roadmap");
    assert(ProjectKey::MixedWords::ResolveEnglish("ctrl", 0, mw.get(), isEng) == "Ctrl");
    assert(ProjectKey::MixedWords::ResolveEnglish("ui", 0, mw.get(), isEng) == "UI");
    assert(ProjectKey::MixedWords::ResolveEnglish("ux", 0, mw.get(), isEng) == "UX");
    assert(ProjectKey::MixedWords::ResolveEnglish("vm", 0, mw.get(), isEng) == "VM");
    assert(ProjectKey::MixedWords::ResolveEnglish("vpn", 0, mw.get(), isEng) == "VPN");
    assert(ProjectKey::MixedWords::ResolveEnglish("canva", 0, mw.get(), isEng) == "Canva");
    assert(ProjectKey::MixedWords::ResolveEnglish("icloud", 0, mw.get(), isEng) == "iCloud");
    // Common CLI tools from tools/english-words/extra/cli.txt and core/data/mixed-words/tech.txt.
    assert(ProjectKey::MixedWords::ResolveEnglish("gh", 0, mw.get(), isEng) == "gh");
    assert(ProjectKey::MixedWords::ResolveEnglish("bun", 0, mw.get(), isEng) == "Bun");
    assert(ProjectKey::MixedWords::ResolveEnglish("agy", 0, mw.get(), isEng) == "agy");
    assert(ProjectKey::MixedWords::ResolveEnglish("kubectl", 0, mw.get(), isEng) == "kubectl");
    assert(ProjectKey::MixedWords::ResolveEnglish("k9s", 0, mw.get(), isEng) == "k9s");
    assert(ProjectKey::MixedWords::ResolveEnglish("ytdlp", 0, mw.get(), isEng) == "yt-dlp");
    assert(ProjectKey::MixedWords::ResolveEnglish("run gh", 0, mw.get(), isEng) == "run gh");
    assert(ProjectKey::MixedWords::ResolveEnglish("use agy", 0, mw.get(), isEng) == "use agy");
    assert(ProjectKey::MixedWords::ResolveEnglish("use jq", 0, mw.get(), isEng) == "use jq");
    // C-row words inside multi-word phrases.
    assert(ProjectKey::MixedWords::ResolveEnglish("open json", 0, mw.get(), isEng) == "open JSON");
    assert(ProjectKey::MixedWords::ResolveEnglish("fix ui bug", 0, mw.get(), isEng) == "fix UI bug");
    assert(ProjectKey::MixedWords::ResolveEnglish("run vm", 0, mw.get(), isEng) == "run VM");
    assert(ProjectKey::MixedWords::ResolveEnglish("press ctrl", 0, mw.get(), isEng) == "press Ctrl");
    assert(ProjectKey::MixedWords::ResolveEnglish("use cli tool", 0, mw.get(), isEng) == "use CLI tool");
    assert(ProjectKey::MixedWords::ResolveEnglish("open canva", 0, mw.get(), isEng) == "open Canva");
    // Ordinary English phrases whose tokens exist in SCOWL stay lowercase (not clobbered by C rows).
    assert(ProjectKey::MixedWords::ResolveEnglish("next line", 0, mw.get(), isEng) == "next line");
    assert(ProjectKey::MixedWords::ResolveEnglish("the rest", 0, mw.get(), isEng) == "the rest");
    // End-to-end Controller test with bundled english-words.txt + mixed-words.txt.
    Environment engEnv = env;
    engEnv.mixedWords = mw;
    engEnv.isEnglish = isEng;
    FakeClient engClient;
    Controller engCtrl(engEnv, engClient);
    auto typeAndReturn = [&](const char* keys) {
      engClient.committed.clear();
      engClient.marked.clear();
      engCtrl.reset();
      Type(engCtrl, keys);
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      return engClient.committed;
    };
    int previousAbbreviated = settings.get(Setting::kAbbreviated);
    settings.set(Setting::kAbbreviated, 0);
    // A numeric prefix must survive the next syllable even when its initial is a digit.
    assert(typeAndReturn("5k4ke7532l4122u03104") == "這個只到12點半");
    assert(typeAndReturn("5k4ke7532l4122u03014") == "這個只到12點半");
    Type(engCtrl, "122u03");
    assert(engClient.marked == "12點");
    for (const char* remaining : {"12", "1", ""}) {
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(engClient.marked == remaining);
    }
    assert(typeAndReturn("187") == "吧");
    assert(typeAndReturn("817") == "吧");
    assert(typeAndReturn("hk4g4") == "測試");
    assert(typeAndReturn("u3xu,42u03t/6vu04") == "以列點呈現");
    assert(typeAndReturn("bearer ") == "bearer");
    assert(typeAndReturn("stop ") == "stop");
    assert(typeAndReturn("ke7") == "個");
    assert(typeAndReturn("k27") == "的");
    settings.set(Setting::kAbbreviated, previousAbbreviated);
    assert(typeAndReturn("open json") == "open JSON");
    assert(typeAndReturn("fix ui bug") == "fix UI bug");
    assert(typeAndReturn("run vm") == "run VM");
    assert(typeAndReturn("gh") == "gh");
    assert(typeAndReturn("bun") == "Bun");
    assert(typeAndReturn("agy") == "agy");
    assert(typeAndReturn("k9s") == "k9s");
    assert(typeAndReturn("ytdlp") == "yt-dlp");
    assert(typeAndReturn("04ctrl") == "案Ctrl" || HasSuffix(typeAndReturn("04ctrl"), "Ctrl"));
    // Zhuyin syllables overlapping 2-letter acronyms stay Zhuyin.
    assert(typeAndReturn("vm ul4") == "需要");
    assert(typeAndReturn("vm,6g/ ") == "學生");
    assert(typeAndReturn("cp3cl3") == "很好");

    // Setting::kMixedInput (中英混打): ON by default; turning it OFF disables inline English & mixed words
    // in both Zhuyin and Pinyin while keeping explicit Tab conversion intact.
    assert(settings.flag(Setting::kMixedInput));
    assert(typeAndReturn("cp56") == "CP值");
    settings.set(Setting::kMixedInput, 0);
    assert(typeAndReturn("open json") != "open JSON");
    assert(typeAndReturn("cp56") != "CP值");
    // Explicit Tab still converts English when ZhuyinToEnglish is ON.
    engClient.committed.clear();
    engClient.marked.clear();
    engCtrl.reset();
    Type(engCtrl, "hello");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(engClient.committed == "hello");
    engEnv.englishMode = false;
    // Pinyin mode also stops offering mixed/English candidates when MixedInput is OFF.
    settings.set(Setting::kKeyboardLayout, 5);
    engClient.committed.clear();
    engCtrl.reset();
    Type(engCtrl, "cpzhi");
    assert(engClient.panel.rows.empty() || engClient.panel.rows.front().front() != "CP值");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(engClient.committed != "CP值");
    settings.set(Setting::kMixedInput, 1);
    engClient.committed.clear();
    engCtrl.reset();
    Type(engCtrl, "cpzhi");
    assert(!engClient.panel.rows.empty() && engClient.panel.rows.front().front() == "CP值");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(engClient.committed == "CP值");
    settings.remove(Setting::kKeyboardLayout);
    settings.remove(Setting::kMixedInput);
    // Turning MixedInput back ON immediately restores Zhuyin mixed input.
    assert(typeAndReturn("open json") == "open JSON");
    assert(typeAndReturn("cp56") == "CP值");

    // #68: a domain is one word, though its period is ㄡ, as typed and with Zhuyin before and after it.
    // 簡拼, tones, then 省略聲調.
    // Opens the list and picks `value` from it; false when it is not there.
    auto pickOffer = [&](const char* keys, const std::string& value) {
      engClient.committed.clear();
      engCtrl.reset();
      Type(engCtrl, keys);
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kDown)));
      const auto& rows = engClient.panel.rows;
      for (size_t r = 0; r < rows.size(); r++) {
        auto at = std::find(rows[r].begin(), rows[r].end(), value);
        if (at == rows[r].end()) continue;
        engCtrl.clickCandidate(static_cast<int>(r), static_cast<int>(at - rows[r].begin()));
        return true;
      }
      return false;
    };
    for (int mode : {0, 1, 2}) {
      settings.set(Setting::kAbbreviated, mode == 0);
      settings.set(Setting::kOmitTones, mode == 2);
      // #88: keep the literal hyphen during typing and editing, including between Chinese words.
      for (const char* word : {"hello-world", "well-known", "my-site", "state-of-the-art", "yt-dlp", "e-mail", "x-ray", "t-shirt"}) {
        assert(typeAndReturn(word) == word);
      }
      assert(typeAndReturn("ji3hello-worldt86") == "我hello-world查");
      engCtrl.reset();
      Type(engCtrl, "hello-w");
      assert(engClient.marked == "hello-w");
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)) && engClient.marked == "hello-");
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)) && engClient.marked == "hello");
      std::string prefix = "hello";
      for (char c : std::string("-world")) {
        Type(engCtrl, std::string(1, c));
        prefix += c;
        assert(engClient.marked == prefix);
      }
      assert(typeAndReturn("hello-world ") == "hello-world");
      assert(typeAndReturn("hello-world next") == "hello-world next");
      assert(typeAndReturn("type-cji3") == "type-c我");
      assert(typeAndReturn("wi-fiji3") == "wi-fi我");
      assert(typeAndReturn("hello-6") == "hello而");
      assert(typeAndReturn("-6") == "而");
      engCtrl.reset();
      for (const char* domain : {"example.com", "example.com.tw", "www.example.com", "github.com", "my-site.com"}) {
        engClient.marked.clear();
        engCtrl.reset();
        Type(engCtrl, domain);
        assert(engClient.marked == domain);
        assert(typeAndReturn(domain) == domain);
      }
      assert(typeAndReturn("ji3m/4example.com.twt86") == "我用example.com.tw查");
      // Past an English word's 32 keys, and scored again after Backspace.
      for (const char* domain : {"abcdefghijklmnopqrstuvwxyz.com.tw", "support.customer-service.example.com.tw"}) {
        assert(typeAndReturn(domain) == domain);
      }
      assert(typeAndReturn("ji3m/4support.customer-service.example.com.twt86") ==
             "我用support.customer-service.example.com.tw查");
      engCtrl.reset();
      Type(engCtrl, "example.com.tws");
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)) && engClient.marked == "example.com.tw");
      // Other top-level domains, and one on its own (.com, as after a domain already sent), are offered, the
      // Zhuyin staying first; picked, typing goes on in Zhuyin.
      for (const char* keys : {"example.shop", ".com", ".tw"}) {
        assert(!Contains(typeAndReturn(keys), "."));
        // With tones, the row 偶 pinned at the period stays while ㄊ is left open.
        if (mode == 1 && std::string(keys) == ".tw") continue;
        assert(pickOffer(keys, keys));
        Type(engCtrl, "ji3");
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(engClient.committed == std::string(keys) + "我");
      }
      for (const char* keys : {"3.14", "v1.2.3", "a..com", "-abc.com", ".com"}) {
        assert(!Contains(typeAndReturn(keys), "."));
      }
      // Without tones, keys that are Zhuyin syllables all through stay Zhuyin (g.hk is 手冊), one-key
      // syllables and one running past the domain included, and the domain is a candidate.
      if (mode != 1) {
        assert(typeAndReturn("g.hkji3") == "手冊我");
        assert(typeAndReturn("ru.jpji3") == "就問我");
        assert(typeAndReturn("jig.hkt86") == "我手冊查");
        assert(typeAndReturn("qu0mg.hkji3") == "片語手冊我");
        for (const char* keys : {"ut.ai50", "vu.tvup", "u.me/"}) assert(!Contains(typeAndReturn(keys), "."));
      }
      if (mode == 0) {
        engCtrl.reset();
        Type(engCtrl, "t.co");
        const auto& row = engClient.panel.rows.at(0);
        assert(std::find(row.begin(), row.end(), "t.co") != row.end());
      }
    }
    settings.remove(Setting::kOmitTones);
    settings.set(Setting::kAbbreviated, 1);
    settings.set(Setting::kMixedInput, 0);
    assert(typeAndReturn("example.com") != "example.com");
    assert(!pickOffer(".com", ".com") && !pickOffer("example.shop", "example.shop"));
    engCtrl.reset();
    settings.remove(Setting::kMixedInput);
  }

  // On-screen keyboard (#38): layout dimensions, key-to-event mapping, and composing a full Chinese
  // sentence ("今天天氣") using only on-screen keyboard taps.
  {
    int savedLayout = settings.get(Setting::kKeyboardLayout);
    settings.set(Setting::kKeyboardLayout, 0);  // 大千注音
    ClearChoices(env);

    DesktopKeyboard keyboard;
    auto measure = [](const std::string& text, float size, bool) { return size * 0.6f * static_cast<float>(text.size()); };
    keyboard.open(false);
    keyboard.layout(measure);
    auto items = [&](DesktopKeyboard::Hit kind) {
      std::vector<DesktopKeyboard::Item> found;
      for (const auto& item : keyboard.items) if (item.kind == kind) found.push_back(item);
      return found;
    };
    auto clickOn = [&](const DesktopKeyboard::Item& item) {
      auto click = keyboard.click(item.x + item.w / 2, item.y + item.h / 2);
      keyboard.layout(measure);
      return click;
    };
    assert(items(DesktopKeyboard::Hit::kKey).size() == 47);
    auto press = [&](int index) { return clickOn(items(DesktopKeyboard::Hit::kKey).at(index)).tap; };
    assert(!keyboard.click(-1, -1).tap);
    assert(items(DesktopKeyboard::Hit::kPin).empty() && items(DesktopKeyboard::Hit::kClose).size() == 1);
    assert(clickOn(items(DesktopKeyboard::Hit::kPunctuation).at(0)).tap->directText == OskIdlePunctuations()[0]);
    // Composing, as on macOS: the proof row comes, the first candidates take the punctuation's place,
    // and ⌄ unfolds the rest above the keys.
    float idle = keyboard.height();
    PanelContent shown;
    shown.segments = {"今天"};
    shown.rows = {{"今天", "金天", "今", "金"}, {"斤", "巾"}};
    shown.pageLabel = "1/2";
    keyboard.content = shown;
    keyboard.layout(measure);
    assert(keyboard.height() == idle + OskMetrics::kProofHeight && items(DesktopKeyboard::Hit::kPunctuation).empty());
    auto candidates = items(DesktopKeyboard::Hit::kCandidate);
    assert(candidates.size() == 4 && candidates[1].text == "金天");
    auto picked = clickOn(candidates[1]);
    assert(picked.kind == DesktopKeyboard::Hit::kCandidate && picked.row == 0 && picked.index == 1);
    assert(clickOn(items(DesktopKeyboard::Hit::kExpand).at(0)).kind == DesktopKeyboard::Hit::kExpand);
    keyboard.content->expanded = true;
    keyboard.layout(measure);
    assert(keyboard.height() > idle + OskMetrics::kProofHeight && items(DesktopKeyboard::Hit::kCandidate).size() == 4 + 6);
    assert(items(DesktopKeyboard::Hit::kKey).front().y >= keyboard.keysTop());
    keyboard.content.reset();
    keyboard.layout(measure);
    assert(clickOn(items(DesktopKeyboard::Hit::kLayoutSwitch).at(0)).kind == DesktopKeyboard::Hit::kLayoutSwitch &&
           keyboard.page == OskPage::kPinyin);
    clickOn(items(DesktopKeyboard::Hit::kLayoutSwitch).at(0));
    assert(press(0)->keyEvent.characters == "1");
    assert(press(44)->keyEvent.characters == "-");
    assert(press(45)->keyEvent.key == Key::kBackspace);
    assert(press(46)->keyEvent.key == Key::kReturn);
    assert(!press(41) && keyboard.page == OskPage::kEnglish);
    assert(!press(30) && press(10)->directText == "Q");
    assert(!press(40) && press(10)->directText == "＠");
    assert(!press(40) && keyboard.page == OskPage::kZhuyin);
    keyboard.open(true);
    assert(press(10)->keyEvent.characters == "q");
    assert(!press(41) && !press(41) && keyboard.page == OskPage::kPinyin);

    auto zhuyinRows = OskMainRows(OskPage::kZhuyin, false);
    assert(zhuyinRows.size() == OskMetrics::kMainRowCount);
    for (const auto& row : zhuyinRows) assert(row.size() == OskMetrics::kMainColumnCount);
    assert(OskMainRows(OskPage::kPinyin, false).size() == OskMetrics::kMainRowCount);
    assert(OskMainRows(OskPage::kEnglish, true)[1][0].label == "Q");
    assert(OskMainRows(OskPage::kSymbols, false).size() == OskMetrics::kMainRowCount);
    assert(OskBottomRow(OskPage::kZhuyin, false).size() == 7);
    assert(OskBottomRow(OskPage::kZhuyin, true).back().label == "送出 ⏎");
    assert(!OskIdlePunctuations().empty());

    auto findKey = [&](const std::string& label) -> OskKey {
      for (const auto& row : zhuyinRows) {
        for (const auto& key : row) {
          if (key.label == label) return key;
        }
      }
      for (const auto& key : OskBottomRow(OskPage::kZhuyin, controller.isComposing())) {
        if (key.label == label) return key;
      }
      assert(false && "expected on-screen key not found");
      return {};
    };
    auto tapOsk = [&](const OskKey& key) {
      OskTapResult tap = OskTapForKey(key, OskPage::kZhuyin, false);
      assert(tap.hasKeyEvent);
      controller.handleKey(tap.keyEvent);
    };

    client.committed.clear();
    // Type "今天天氣": ㄐㄧㄣ(space) ㄊㄧㄢ(space) ㄊㄧㄢ(space) ㄑㄧˋ
    for (const std::string& sym : {"ㄐ", "ㄧ", "ㄣ"}) tapOsk(findKey(sym));
    tapOsk(OskBottomRow(OskPage::kZhuyin, true)[3]);  // Space (tone 1)
    for (const std::string& sym : {"ㄊ", "ㄧ", "ㄢ"}) tapOsk(findKey(sym));
    tapOsk(OskBottomRow(OskPage::kZhuyin, true)[3]);  // Space (tone 1)
    for (const std::string& sym : {"ㄊ", "ㄧ", "ㄢ"}) tapOsk(findKey(sym));
    tapOsk(OskBottomRow(OskPage::kZhuyin, true)[3]);  // Space (tone 1)
    for (const std::string& sym : {"ㄑ", "ㄧ", "ˋ"}) tapOsk(findKey(sym));
    assert(controller.isComposing());
    tapOsk(OskBottomRow(OskPage::kZhuyin, true).back());  // Return (commit)
    assert(!controller.isComposing());
    assert(client.committed == "今天天氣");

    // Also verify selecting a candidate with Space + clickCandidate using only on-screen taps.
    client.committed.clear();
    for (const std::string& sym : {"ㄊ", "ㄧ", "ㄢ"}) tapOsk(findKey(sym));
    tapOsk(OskBottomRow(OskPage::kZhuyin, true)[3]);  // Space (tone 1)
    for (const std::string& sym : {"ㄑ", "ㄧ", "ˋ"}) tapOsk(findKey(sym));
    tapOsk(OskBottomRow(OskPage::kZhuyin, true)[3]);  // Space opens candidates
    assert(client.panelVisible && !client.panel.rows.empty() && client.panel.rows[0].size() > 1);
    std::string chosen = client.panel.rows[0][1];
    controller.clickCandidate(0, 1);
    tapOsk(OskBottomRow(OskPage::kZhuyin, true).back());  // Return (commit)
    assert(!controller.isComposing());
    assert(client.committed == chosen);

    settings.set(Setting::kKeyboardLayout, savedLayout);
  }

  std::printf("ControllerTest passed\n");
  return 0;
}
