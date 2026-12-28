// Drives the Controller with key events against a fake client, covering what a
// user does: type a sentence, fix a doubtful word, commit.
// Usage: ControllerTest <path to data.txt>
#undef NDEBUG
#include "common/SharedPhrases.h"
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
#include <utility>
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
#include "controller/InPlaceReview.h"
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
#include "speech/DictationPreview.h"
#include "common/PhraseFile.h"
#include "common/Update.h"
#include "DesktopKeyboard.h"
#ifndef _WIN32
#include "speech/SpeechProtocol.h"
#endif

using namespace ProjectKey;

namespace {

class MemorySettings : public Settings {
 public:
  // Shift's punctuation, which the tests type, whatever the platform's default; and full-width, which is off by default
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
  std::string customSelectionKeys() const override { return customKeys; }
  std::string customKeys;
  std::string gameApps() const override { return games; }
  void setGameApps(const std::string& text) override { games = text; }
  std::string games;

 private:
  std::map<Setting, int> values_;
};

std::string ReadFileText(const std::string& path) {
  return ReadWholeFile(path);
}

class FakeClient : public Client {
 public:
  bool pointer = true;  // in sight
  bool pointerHidden() const override { return !pointer; }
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
  bool selection = false;
  bool hasSelection() const override { return selection; }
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
    // One that began while there was no file does not write over what another server saved since.
    Environment late;
    late.personal = std::make_shared<PersonalModel>();
    late.personalPath = env.personalPath;
    late.personal->learn("晚安");
    late.personalDirty = true;
    SavePersonal(late, true);
    assert(late.personal->counts() == env.personal->counts() && !late.personalDirty);
    // Clearing empties the files even if they were never read here.
    late.personalStamp.reset();
    ClearChoices(late, /*clearStats=*/false);
    ReloadLearning(env);
    assert(late.personal->empty() && env.personal->empty());
    assert(LearningRecords::Clear(folder));
    ReloadLearning(env);
    assert(env.userChoices->empty() && env.personal->empty() && LearningRecords::Choices(folder).empty());
  }
  {
    // What was learned while the files could not be read is added to them, once.
    std::filesystem::path folder = TestRoot() / "attached";
    std::filesystem::create_directories(folder);
    auto session = [](const std::string& reading, const std::string& word) {
      auto env = std::make_unique<Environment>();
      env->userChoices = std::make_shared<UserChoices>();
      env->pinyinUserChoices = std::make_shared<UserChoices>();
      env->personal = std::make_shared<PersonalModel>();
      for (auto* choices : {env->userChoices.get(), env->pinyinUserChoices.get()}) choices->observe("", "", reading, word);
      env->personal->learn("你好");
      env->personal->learn(word);
      env->userChoicesDirty = env->pinyinUserChoicesDirty = env->personalDirty = true;
      return env;
    };
    auto count = [](const Environment& env, const std::string& triple) {
      for (const auto& [text, times] : env.personal->counts()) if (text == triple) return times;
      return 0u;
    };
    AttachLearning(*session("ㄨㄟˊ-ㄐㄧ", "維基"), folder.string());  // no files yet: what is in memory makes them
    auto later = session("ㄇㄤˊ-ㄘㄜˋ", "盲測");
    AttachLearning(*later, folder.string());
    AttachLearning(*later, folder.string());
    Environment read;
    read.userChoices = std::make_shared<UserChoices>();
    read.pinyinUserChoices = std::make_shared<UserChoices>();
    read.personal = std::make_shared<PersonalModel>();
    AttachLearning(read, folder.string());
    for (const Environment* env : {later.get(), &read}) {
      for (const auto* choices : {env->userChoices.get(), env->pinyinUserChoices.get()}) {
        assert(choices->size() == 2);
        assert(choices->boost("", "", "ㄨㄟˊ-ㄐㄧ", "維基") > 0 && choices->boost("", "", "ㄇㄤˊ-ㄘㄜˋ", "盲測") > 0);
      }
      assert(count(*env, "^你好") == 2 && count(*env, "^維基") == 1 && count(*env, "^盲測") == 1);
      assert(!env->personalDirty && !env->userChoicesDirty && !env->pinyinUserChoicesDirty);
    }
    // 日 keeps one word for a place: the one picked later, the one in memory on the same day.
    const int64_t today = UserChoices::Today();
    for (auto [inFile, inMemory, kept] : {std::tuple{today, today - 1, "端"}, {today - 1, today, "箸"}, {today, today, "箸"}}) {
      UserChoices file, memory;
      for (int i = 0; i < 5; i++) file.observeKana("", "は-し", "端", inFile);
      memory.observeKana("", "は-し", "箸", inMemory);
      memory.observeKana("その", "は-し", "箸", inMemory);
      file.merge(memory.entries());
      assert(file.size() == 2 && file.kanaChoice("", "は-し") == kept && file.kanaChoice("その", "は-し") == "箸");
    }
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
  assert(titles(InputMenu(false, false, false, "", true, false, false, GameState::kOff)) == "全形|遊戲模式（Alpha）||設定…|編輯自訂詞…|編輯排除詞…|");
  assert(titles(InputMenu(false, false, false, "", true, false, false, GameState::kSuspended)) == "全形|✓遊戲模式（Alpha）||設定…|編輯自訂詞…|編輯排除詞…|");
  const std::string keyboard = kOnScreenKeyboardInMenu ? "螢幕鍵盤|" : "";
  assert(titles(InputMenu(false, false, false, "", false, true, false)) ==
         keyboard + (kOnScreenKeyboardInMenu ? "|" : "") + "設定…|編輯自訂詞…|編輯排除詞…|");
  assert(titles(InputMenu(true, true, true, "1.2.3", true, true, true)) ==
         "✓簡體中文|✓全形|" + (kOnScreenKeyboardInMenu ? "✓" + keyboard : "") + "|更新到 1.2.3|設定…|編輯自訂詞…|編輯排除詞…|");

  for (int mask = 0; mask < 8; ++mask) {
    MemorySettings speech;
    assert(SpeechPolicy(speech, InputMode::kEnglish) == kAutomaticSpeech);  // by default
    speech.set(Setting::kSpeechChinese, mask & 1);
    speech.set(Setting::kSpeechEnglish, (mask >> 1) & 1);
    speech.set(Setting::kSpeechJapanese, (mask >> 2) & 1);
    for (bool automatic : {false, true, false}) {  // the choices by hand outlast automatic selection
      speech.set(Setting::kAutomaticSpeech, automatic);
      assert(SpeechPolicy(speech, InputMode::kChinese) == (automatic ? kAutomaticSpeech : (mask & 1)));
      assert(SpeechPolicy(speech, InputMode::kEnglish) == (automatic ? kAutomaticSpeech : ((mask >> 1) & 1)));
      assert(SpeechPolicy(speech, InputMode::kJapanese) == (automatic ? kAutomaticSpeech : ((mask >> 2) & 1)));
    }
  }
  {
    MemorySettings speech;
    Environment speaking;
    speaking.settings = &speech;
    assert(ChooseSpeechModel(speaking, true, true).model == 0 && ChooseSpeechModel(speaking, true, true).fallback == 1);
    assert(ChooseSpeechModel(speaking, false, true).model == 1 && ChooseSpeechModel(speaking, false, true).fallback == -1);
    speaking.englishMode = true;
    assert(ChooseSpeechModel(speaking, true, true).model == 1 && ChooseSpeechModel(speaking, true, true).fallback == 0);
    speech.set(Setting::kAutomaticSpeech, 0);  // 英 by hand: 1 Qwen3-ASR, and nothing to fall back to
    assert(ChooseSpeechModel(speaking, true, true).model == 1 && ChooseSpeechModel(speaking, true, true).fallback == -1);
    assert(ChooseSpeechModel(speaking, true, false).model == 0);  // the only one downloaded, as the settings then offer no choice
    assert(ChooseSpeechModel(speaking, false, false).model == -1);
  }
  for (auto mode : {InputMode::kChinese, InputMode::kEnglish, InputMode::kJapanese}) {
    assert(ResolveSpeechModel(kAutomaticSpeech, mode, true, true) == (mode == InputMode::kChinese ? 0 : 1));
    assert(ResolveSpeechModel(kAutomaticSpeech, mode, false, true) == 1);
    assert(ResolveSpeechModel(kAutomaticSpeech, mode, true, false) == 0);
    assert(ResolveSpeechModel(kAutomaticSpeech, mode, false, false) == -1);
    assert(ResolveSpeechModel(0, mode, false, true) == 1);
    assert(ResolveSpeechModel(1, mode, true, false) == 0);
    for (int fixed : {0, 1}) {
      assert(ResolveSpeechModel(fixed, mode, true, true) == fixed);
      assert(ResolveSpeechModel(fixed, mode, fixed == 0, fixed == 1) == fixed);
      assert(ResolveSpeechModel(fixed, mode, false, false) == -1);
    }
    for (int invalid : {-1, 3}) assert(ResolveSpeechModel(invalid, mode, true, true) == -1);
  }

  // A 語音模型 chosen before automatic selection becomes every mode's, chosen by hand; 台灣黑熊 without it
  // downloaded becomes the Qwen3-ASR downloaded, as an install from before 台灣黑熊 has.
  {
    auto kept = [](std::optional<int> chosen, std::function<bool(int)> downloaded) {
      MemorySettings speech;
      if (chosen) speech.set(Setting::kSpeechModel, *chosen);
      KeepSpeechModel(speech, downloaded);
      KeepSpeechModel(speech, [](int) { return true; });  // once
      if (!speech.stored(Setting::kAutomaticSpeech)) return -1;
      int model = speech.get(Setting::kSpeechChinese);
      assert(!speech.flag(Setting::kAutomaticSpeech) && speech.get(Setting::kSpeechEnglish) == model &&
             speech.get(Setting::kSpeechJapanese) == model);
      return model;
    };
    assert(kept(std::nullopt, [](int model) { return model == 1; }) == -1);  // automatic, which finds Qwen3-ASR
    assert(kept(0, [](int) { return true; }) == 0);
    assert(kept(0, [](int model) { return model == 1; }) == 1);
    assert(kept(0, [](int) { return false; }) == 0);
    assert(kept(1, [](int model) { return model == 0; }) == 1);
    assert(kept(2, [](int) { return true; }) == -1);
    MemorySettings chosen;
    chosen.set(Setting::kSpeechModel, 1);
    chosen.set(Setting::kSpeechEnglish, 0);  // chosen since
    KeepSpeechModel(chosen, [](int) { return true; });
    assert(!chosen.stored(Setting::kAutomaticSpeech) && !chosen.stored(Setting::kSpeechChinese));
  }

  MemorySettings settings;
  settings.set(Setting::kAbbreviated, 1);  // most of these tests type toneless syllables in a row
  Environment env;
  env.lm = std::make_shared<Lexicon>();
  env.lm->loadLanguageModel(argv[1]);
  assert(env.lm->isDataModelLoaded());
  // Without the dates and times (InputMacro.h), which would lay out 今天's candidates by the day.
  env.lm->setMacroConverter(nullptr);
  env.userModel = ProjectKey::NewUserModel();
  env.settings = &settings;
  env.isEnglish = [](const std::string& text) { return text == "hello" || text == "hello world" || text == "ja"; };
  env.columnsSpannedBy = Span;
  FakeClient client;
  Controller controller(env, client);

  // A host may synchronously end the session while receiving a reviewable commit.
  enum class Reentry { Reset, Deactivate, TypeAgain, Lookup };
  const std::string reentryPhrases = TestRoot().string() + "/ControllerTest-reentry-phrases.txt";
  auto checkReentrantCommit = [&](ProjectKey::Key key, Reentry action) {
    struct ReentrantClient : FakeClient {
      Controller* input = nullptr;
      Reentry action = Reentry::Reset;
      int inserts = 0;
      void insertText(const std::string& text) override {
        FakeClient::insertText(text);
        if (++inserts != 1) return;
        if (action == Reentry::TypeAgain) Type(*input, "t/6g4");
        else if (action == Reentry::Lookup) {
          KeyEvent lookup = Shifted(":");
          lookup.control = true;
          assert(input->handleKey(lookup));
        }
        else if (action == Reentry::Deactivate) input->deactivate();
        else input->reset();
      }
    } host;
    MemorySettings prefs;
    prefs.set(Setting::kRememberChoices, 1);
    Environment local = env;
    local.settings = &prefs;
    local.personal = std::make_shared<PersonalModel>();
    local.userPhrasesPath = reentryPhrases;
    Controller input(local, host);
    host.input = &input;
    host.action = action;
    Type(input, "t/6g4");
    assert(input.handleReviewableCommit(Special(key)));
    assert(host.inserts == 1 && !host.committed.empty() && input.reviewText().empty());
    assert(input.isComposing() == (action == Reentry::TypeAgain || action == Reentry::Lookup));
    PersonalModel expected;
    expected.learn(host.committed);
    assert(!expected.empty() && local.personal->counts() == expected.counts());
  };
  std::ofstream(reentryPhrases) << "東京 dong1-jing1 @key=tokyo\n";  // the phrase lookup opens only with phrases
  for (auto key : {ProjectKey::Key::kReturn, ProjectKey::Key::kTab}) {
    for (auto action : {Reentry::Reset, Reentry::Deactivate, Reentry::TypeAgain, Reentry::Lookup}) checkReentrantCommit(key, action);
  }
  std::filesystem::remove(reentryPhrases);

  // Only an acknowledged proposal changes learning and the spaced history.
  {
    using ProjectKey::CommitReview;
    using Action = CommitReview::Action;
    struct Word { std::string value() const { return "乙丙"; } };
    auto now = CommitReview::Clock::time_point{};
    auto shortcut = Special(ProjectKey::Key::kBackspace);
    shortcut.shift = true;
    auto lookup = [](const std::string& reading) {
      assert(reading == "a");
      return std::vector<Word>(1);
    };
    for (bool applied : {false, true}) {
      CommitReview review("X甲", "X 甲", "前", {{"X", ""}, {"甲", "a"}}, now);
      assert(!review.expired(now) && review.expired(now + std::chrono::seconds(10)));
      auto empty = [](const auto&) { return std::vector<Word>{}; };
      assert(review.handle(shortcut, empty) == Action::PassThrough && !review.showing());
      assert(review.handle(shortcut, lookup) == Action::Update);
      assert(review.handle(Special(ProjectKey::Key::kReturn), lookup) == Action::Confirm);
      assert(review.replacement() == "X 乙丙" && review.sent() == "X 甲");
      auto result = std::move(review).finish(applied);
      assert(result.learningText == (applied ? "X乙丙" : "X甲"));
      assert(result.corrected.has_value() == applied);
      auto duplicate = std::move(review).finish(true);
      assert(!duplicate.corrected && duplicate.learningText.empty());
      if (applied) assert(result.previous == "前" && *result.corrected == "X 乙丙");
    }
    CommitReview cancelled("甲", "甲", "", {{"甲", "a"}});
    assert(cancelled.handle(shortcut, lookup) == Action::Update);
    assert(cancelled.handle(Special(ProjectKey::Key::kReturn), lookup) == Action::Confirm);
    assert(cancelled.handle(Special(ProjectKey::Key::kEscape), lookup) == Action::Cancel);
    assert(!std::move(cancelled).finish(true).corrected);
  }

  // Navigate by occurrence, skipping literal spans and words without alternatives.
  {
    using ProjectKey::CommitReview;
    using Action = CommitReview::Action;
    struct Word { std::string text; std::string value() const { return text; } };
    std::vector<std::string> queries;
    auto lookup = [&](const std::string& reading) {
      queries.push_back(reading);
      if (reading == "b") return std::vector<Word>{{"時"}};
      return std::vector<Word>{{"程式"}, {"成事"}};
    };
    CommitReview review("城市GitHub城市時城市🙂https://a.co", "城市 GitHub 城市時城市🙂https://a.co", "",
                        {{"城市", "a"}, {"GitHub", ""}, {"城市", "a"}, {"時", "b"},
                         {"城市", "a"}, {"🙂https://a.co", ""}});
    auto open = Special(ProjectKey::Key::kBackspace);
    open.shift = true;
    auto left = Special(ProjectKey::Key::kLeft);
    auto right = Special(ProjectKey::Key::kRight);
    left.control = right.control = true;
    assert(review.handle(left, lookup) == Action::PassThrough);
    assert(review.handle(open, lookup) == Action::Update);
    auto modified = left;
    modified.shift = true;
    assert(review.handle(modified, lookup) == Action::PassThrough);
    modified = Special(ProjectKey::Key::kReturn);
    modified.control = true;
    assert(review.handle(modified, lookup) == Action::PassThrough);
    assert(queries.size() == 1 && review.panel().segments.at(0) == "城市 GitHub 城市時");
    assert(review.handle(right, lookup) == Action::Ignore);
    assert(review.handle(Special(ProjectKey::Key::kDown), lookup) == Action::Update);
    assert(review.handle(left, lookup) == Action::Update);
    assert((queries == std::vector<std::string>{"a", "b", "a"}));
    assert(review.panel().selection == 0 && review.panel().segments.at(0) == "城市 GitHub ");
    assert(review.handle(left, lookup) == Action::Update && review.panel().segments.at(0).empty());
    assert(review.handle(left, lookup) == Action::Ignore);
    assert(review.handle(right, lookup) == Action::Update);
    KeyEvent digit;
    digit.characters = "1";
    assert(review.handle(digit, lookup) == Action::Confirm);
    assert(review.replacement() == "城市 GitHub 程式時城市🙂https://a.co");
    assert(std::move(review).finish(true).learningText == "城市GitHub程式時城市🙂https://a.co");
  }

  // Review offsets count UTF-8 bytes in the original and spaced texts separately.
  {
    using ProjectKey::FindReviewTargets;
    const std::vector<ProjectKey::Segment> parts = {{"甲", "a"}, {"X", ""}, {"乙", "b"}, {"。", "_punct"}};
    auto target = FindReviewTargets("甲X乙。", " 甲 X 乙。", parts);
    assert(target.size() == 2 && target.front().rawStart == 0 && target.front().sentStart == 1);
    assert(target.back().reading == "b" && target.back().rawStart == 4 &&
           target.back().sentStart == 7 && target.back().length == 3);
    assert(FindReviewTargets("甲X乙。", "甲 X 乙！", parts).empty());
    assert(FindReviewTargets("甲X乙。", "甲 X 乙", parts).empty());
    assert(FindReviewTargets("甲X乙。", "甲 X 乙。 ", parts).empty());
    assert(FindReviewTargets("甲X乙", "甲 X 乙。", parts).empty());
    assert(FindReviewTargets("甲X", "甲 X", {{"甲X", "a"}}).empty());
    assert(FindReviewTargets("甲", "  甲", {{"甲", "a"}}).empty());
    auto fallback = FindReviewTargets("甲乙丙", "甲乙丙", {{"甲", "a"}, {"乙", "b*"}, {"丙", "c/d"}});
    assert(fallback.size() == 1 && fallback.front().reading == "a");
  }

  // The last review page can be partial. Unused digits must not confirm a choice.
  {
    ProjectKey::ReviewCandidates choices;
    using Action = ProjectKey::ReviewCandidates::Action;
    for (int i = 0; i <= 8; ++i) choices.add(std::to_string(i), "0");
    choices.add("8", "0");
    assert(choices.handle(Special(ProjectKey::Key::kLeft)) == Action::Update);
    auto page = choices.panel("a原b", 1, 3);
    assert(page.pageLabel == "2/2" && page.selection == 1 && page.rows.at(0).size() == 2);
    assert(page.segments.at(1) == "8");
    KeyEvent digit;
    digit.characters = "3";
    assert(choices.handle(digit) == Action::Ignore && choices.selected() == "8");
    digit.characters = "1";
    assert(choices.handle(digit) == Action::Confirm && choices.selected() == "7");
    for (int i = 9; i <= 61; ++i) choices.add(std::to_string(i), "0");
    assert(choices.full());
    assert(choices.panel("a原b", 1, 3).pageLabel == "2/10");
    assert(choices.handle(Special(ProjectKey::Key::kPageUp)) == Action::Update && choices.selected() == "1");
    choices.handle(Special(ProjectKey::Key::kPageUp));
    assert(choices.panel("a原b", 1, 3).pageLabel == "10/10");
    choices.handle(Special(ProjectKey::Key::kPageDown));
    assert(choices.selected() == "1");
  }

  for (auto key : {ProjectKey::Key::kReturn, ProjectKey::Key::kTab}) {
    MemorySettings prefs;
    prefs.set(Setting::kRememberChoices, 1);
    PersonalModel expected;
    Environment local = env;
    local.personal = std::make_shared<PersonalModel>();
    local.settings = &prefs;
    FakeClient host;
    Controller input(local, host);
    Type(input, "t/6g4");
    assert(input.handleReviewableCommit(Special(key)));
    assert(!host.committed.empty() && input.reviewText() == host.committed);
    auto shortcut = Special(ProjectKey::Key::kBackspace);
    shortcut.shift = true;
    std::string replacement;
    assert(input.reviewKey(shortcut, replacement));
    assert(host.panelVisible && host.marked.empty() && replacement.empty());
    const auto firstChoice = host.panel.segments.at(1);
    assert(input.reviewKey(Special(ProjectKey::Key::kLeft), replacement));
    assert(input.reviewKey(Special(ProjectKey::Key::kRight), replacement));
    assert(host.panel.selection == 0 && host.panel.segments.at(1) == firstChoice);
    assert(input.reviewKey(Special(ProjectKey::Key::kReturn), replacement));
    assert(!replacement.empty() && replacement != host.committed);
    assert(local.personal->empty());
    expected.learn(replacement);
    input.finishReview(true);
    input.finishReview(true);  // duplicate acknowledgement
    assert(!expected.empty() && local.personal->counts() == expected.counts());
    assert(!host.panelVisible && input.reviewText().empty());
    Type(input, "t/6g4");
    assert(input.handleReviewableCommit(Special(key)));
    auto saved = host.committed;
    expected.learn(input.reviewText());
    assert(input.reviewKey(shortcut, replacement));
    assert(input.reviewKey(Special(ProjectKey::Key::kEscape), replacement));
    assert(host.committed == saved && replacement.empty() && !host.panelVisible);
    assert(!input.reviewKey(shortcut, replacement));
    assert(local.personal->counts() == expected.counts());
    Type(input, "t/6g4");
    assert(input.handleReviewableCommit(Special(key)) && !input.reviewText().empty());
    input.setPersonalEnabled(false);
    assert(input.reviewText().empty() && local.personal->counts() == expected.counts());
  }

  // The front ends that replace the text before the caret themselves.
  {
    struct EditorClient : FakeClient {
      bool knows = true, selection = false;
      uint32_t replaced = 0;
      Controller* ends = nullptr;  // as an app that ends the session while it receives text
      bool knowsTextBeforeCaret() const override { return knows; }
      bool hasSelection() const override { return selection; }
      void setComposition(const Composition& composition) override {
        FakeClient::setComposition(composition);
        if (composition.replaceBefore) replaced = composition.replaceBefore;
      }
      void insertText(const std::string& text) override {
        FakeClient::insertText(text);
        if (ends) ends->deactivate();
      }
    } host;
    MemorySettings prefs;
    Environment local = env;
    local.personal = std::make_shared<PersonalModel>();
    local.settings = &prefs;
    Controller input(local, host);
    ProjectKey::InPlaceReview review(input, host, prefs);
    auto shortcut = Special(ProjectKey::Key::kBackspace);
    shortcut.shift = true;
    const auto enter = Special(ProjectKey::Key::kReturn);
    auto send = [&](const std::string& keys) {
      host.committed = "😀";  // the user's own text before it stays
      for (char key : keys) assert(review.handleKey(Press(std::string(1, key))));
      assert(review.handleKey(enter) && !input.isComposing());
      return host.committed;
    };

    auto sent = send("t/6g4");
    assert(!input.reviewReady() && !review.handleKey(shortcut) && host.committed == sent);  // off by default
    prefs.set(Setting::kZhuyinReconversion, 1);

    sent = send("t/6g4");
    assert(input.reviewReady() && review.handleKey(shortcut) && input.reviewing() && host.panelVisible);
    assert(review.handleKey(shortcut) && input.reviewing() && host.committed == sent);  // held down
    auto chosen = host.panel.segments.at(1);
    assert(review.handleKey(enter));
    assert(host.committed != sent && host.committed == "😀" + chosen && !host.panelVisible && host.marked.empty());
    assert(!review.handleKey(enter));  // the next one is the app's

    // A word in the middle, by Option as by Control, and the text after it stays.
    sent = send("t/6g4u4t/6g4");
    assert(review.handleKey(shortcut));
    const auto last = host.panel.segments.at(0);
    for (bool option : {true, false}) {
      auto left = Special(ProjectKey::Key::kLeft), right = Special(ProjectKey::Key::kRight);
      (option ? left.alt : left.control) = (option ? right.alt : right.control) = true;
#ifndef __APPLE__
      if (option) {  // the app's own there
        assert(!review.handleKey(left) && !input.reviewing() && host.committed == sent);
        sent = send("t/6g4u4t/6g4");
        assert(review.handleKey(shortcut));
        continue;
      }
#endif
      assert(review.handleKey(left) && host.panel.segments.at(0).size() < last.size());
      while (host.panel.segments.at(0) != last) assert(review.handleKey(right));
      if (!option) while (!host.panel.segments.at(0).empty()) assert(review.handleKey(left));
    }
    const auto tail = host.panel.segments.at(2);
    chosen = host.panel.rows.at(0).at(1);
    review.clickCandidate(0, 1);
    assert(!tail.empty() && host.committed == "😀" + chosen + tail && !input.reviewing());

    // Escape keeps the text. A key the review has no use for ends it and acts as ever.
    sent = send("t/6g4");
    assert(review.handleKey(shortcut) && review.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(host.committed == sent && !host.panelVisible && !review.handleKey(shortcut));
    sent = send("t/6g4");
    assert(review.handleKey(shortcut) && !review.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(!host.panelVisible && host.committed == sent);

    // The shortcut again, its Shift let go between, does not switch modes; a tap of Shift does, and ends the review.
    sent = send("t/6g4");
    for (int i = 0; i < 2; i++) {
      input.handleShift(true);
      assert(review.handleKey(shortcut));
      input.handleShift(false);
      assert(input.reviewing() && host.panelVisible && !local.englishMode);
    }
    input.handleShift(true);
    input.handleShift(false);
    assert(local.englishMode && !input.reviewing() && !host.panelVisible && host.committed == sent);
    input.toggleMode();
    assert(!local.englishMode);
    sent = send("t/6g4");  // as the iOS keyboard switches 中 and 日
    assert(review.handleKey(shortcut) && input.setJapaneseMode(false));
    assert(!input.reviewing() && !host.panelVisible && host.committed == sent);

    // The word is replaced whole, also by one that starts the same.
    sent = send("ru.4g4");
    assert(review.handleKey(shortcut));
    const auto before = sent.substr(std::string("😀").size());
    for (int i = 0; i < 60 && !host.panel.segments.at(1).starts_with(before.substr(0, 3)); i++) {
      assert(review.handleKey(Special(ProjectKey::Key::kRight)));
    }
    assert(host.panel.segments.at(1) != before && host.panel.segments.at(1).starts_with(before.substr(0, 3)));
    chosen = host.panel.segments.at(1);
    assert(review.handleKey(enter) && host.committed == "😀" + chosen && host.replaced == ProjectKey::Utf16Length(before));

    // Selected text is the app's to delete or replace.
    sent = send("t/6g4");
    host.selection = true;
    assert(!review.handleKey(shortcut) && host.committed == sent);
    host.selection = false;
    sent = send("t/6g4");
    assert(review.handleKey(shortcut));
    host.selection = true;
    review.clickCandidate(0, 0);
    assert(host.committed == sent && !input.reviewing() && !host.panelVisible);
    host.selection = false;

    // Text that is no longer what was sent, or cannot be read, is left alone.
    send("t/6g4");
    host.committed += "x";
    assert(!review.handleKey(shortcut) && host.committed.ends_with("x"));
    sent = send("t/6g4");
    assert(review.handleKey(shortcut));
    host.committed += "x";
    review.clickCandidate(0, 0);
    assert(host.committed == sent + "x" && !host.panelVisible && !input.isComposing());
    host.knows = false;
    sent = send("t/6g4");
    assert(!review.handleKey(shortcut) && host.committed == sent);
    host.knows = true;

    // The correction is learned though the app ends the session as it receives it.
    send("t/6g4");
    assert(review.handleKey(shortcut));
    PersonalModel expected;
    input.finishReview(false);
    local.personal->clear();
    send("t/6g4");
    review.open();
    chosen = host.panel.segments.at(1);
    expected.learn(chosen);
    host.ends = &input;
    assert(review.handleKey(enter) && host.committed == "😀" + chosen);
    assert(!expected.empty() && local.personal->counts() == expected.counts());
    host.ends = nullptr;

    // A touch screen's pick is kept for review as well; a click where there are no candidates ends it.
    host.committed.clear();
    for (char key : std::string("ji3")) assert(review.handleKey(Press(std::string(1, key))));
    assert(review.handleKey(Special(ProjectKey::Key::kDown)) && !input.candidates().empty());
    review.chooseAndCommit(0);
    assert(!host.committed.empty() && input.reviewReady());
    review.clickCandidate(0, 0);
    assert(!input.reviewReady() && input.reviewText().empty());
  }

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
    {
      fs::remove(file);
      prefs.set(Setting::kSwitchLife, 0);
      Environment cleared;  // its own: ClearChoices empties the learning the copies of env share
      cleared.lm = env.lm;
      cleared.settings = &prefs;
      cleared.userPhrasesPath = local.userPhrasesPath;
      Controller typing(cleared, app);
      typing.handleKey(back);
      typing.handleKey(back);
      // Clearing only the choices keeps unsaved counts even before the first save.
      assert(cleared.typingStats && !fs::exists(file));
      ClearChoices(cleared, /*clearStats=*/false);
      typing.handleKey(back);
      typing.deactivate();
      assert(Contains(TypingStats(file.string()).report(), "Backspace  3"));
      // 一併刪除資料 before the first save (#200): there is no file to miss, yet the counts go too.
      fs::remove(file);
      cleared.typingStats.reset();
      typing.handleKey(back);
      typing.handleKey(back);
      assert(cleared.typingStats && !fs::exists(file));
      ClearChoices(cleared, /*clearStats=*/true);
      typing.handleKey(back);
      typing.deactivate();
      assert(Contains(TypingStats(file.string()).report(), "Backspace  1"));
      // If the file still exists, the counts not yet in it stay.
      typing.handleKey(back);
      ClearChoices(cleared, /*clearStats=*/true);
      typing.deactivate();
      assert(Contains(TypingStats(file.string()).report(), "Backspace  2"));
    }
    {
      // Two servers of one user, on two desktops, count in turn: neither writes over the other's.
      fs::remove(file);
      TypingStats here(file.string()), there(file.string());
      auto press = [](TypingStats& counts) {
        counts.resume();
        counts.press(14, 0, 20260101);
        counts.flush(true);
      };
      for (int i = 0; i < 2; ++i) {
        press(here);
        press(there);
      }
      assert(Contains(TypingStats(file.string()).report(), "Backspace  4"));
      // Counts still unsaved when the other saves are dropped, not its file.
      here.resume();
      here.press(14, 0, 20260101);
      press(there);
      here.flush(true);
      assert(Contains(TypingStats(file.string()).report(), "Backspace  5"));
    }
    {
      // Writers of one folder take turns, so none replaces a file another changed after it was read.
      std::string shared = (dir / "shared").string();
      auto add = [&] {
        for (int i = 0; i < 50; ++i) {
          LearningFile::Lock lock(shared);
          assert(lock);
          int value = std::atoi(ReadFileText(shared).c_str());
          assert(SavePrivateFile(shared, [&](std::ostream& out) { out << value + 1; }));
        }
      };
      std::thread other(add);
      add();
      other.join();
      assert(ReadFileText(shared) == "100");
    }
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
  // 遊戲模式: a game gets every key until its chat, which right Shift opens and the game's own key does from then on.
  {
    using Clock = GameMode::Clock;
    using std::chrono::milliseconds;
    MemorySettings prefs;
    Environment modes;
    modes.settings = &prefs;
    modes.lm = env.lm;
    FakeClient a, b;
    Controller game(modes, a), notes(modes, b);
    // As pressed on a keyboard; a repeat of a held key comes without its physical key.
    auto pressed = [](KeyEvent event) {
      event.physicalKey = 1;
      return event;
    };
    const KeyEvent enter = pressed(Special(Key::kReturn)), escape = pressed(Special(Key::kEscape)), w = pressed(Press("w"));
    auto tap = [&](Controller& in, ShiftKey side, milliseconds held = milliseconds(50), milliseconds later = {}) {
      const auto now = Clock::now() + later;
      in.handleShift(true, side, now);
      in.handleShift(false, side, now + held);
    };
    game.setApp("game.exe", true);
    notes.setApp("notes.exe");
    // Off until the user turns it on.
    assert(game.gameState() == GameState::kNotOffered);
    prefs.set(Setting::kGameMode, 1);
    game.setApp("game.exe", true);
    // Before a field takes focus too: the input method was chosen in the middle of the game.
    assert(game.gameState() == GameState::kSuspended && !game.handleKey(w) && prefs.games.empty());
    game.showMode();
    assert(game.gameState() == GameState::kSuspended && Contains(a.indicator, "右 Shift") && prefs.games == "game.exe\tauto\t\n");
    // Said once, and no badge at all from then on.
    a.indicator.clear();
    game.showMode();
    KeyEvent wide = pressed(Special(Key::kSpace));
    wide.shift = true;
    assert(!game.handleKey(w) && !game.handleKey(Press("w")) && !game.handleKey(wide) && !game.handleKey(pressed(Press("su3"))));
    game.setOpen(false);
    game.handleCapsLock(true);
    tap(game, ShiftKey::kLeft);
    tap(game, ShiftKey::kEither);
    tap(game, ShiftKey::kRight, milliseconds(900));  // held to play, not tapped
    game.handleShift(true, ShiftKey::kRight);
    game.handleKey(w);
    game.handleShift(false, ShiftKey::kRight);
    assert(game.gameState() == GameState::kSuspended && a.indicator.empty() && a.marked.empty() && !modes.englishMode && !modes.fullWidth);
    game.handleCapsLock(false);

    // Enter, then right Shift: the chat opens in 中, and Enter is remembered. Enter first sends the composition.
    assert(!game.handleKey(enter));
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && !a.indicator.empty() && prefs.games == "game.exe\tauto\tEnter\n");
    Type(game, "su3");
    assert(!a.marked.empty() && game.handleKey(enter) && !a.committed.empty() && game.gameState() == GameState::kChatting);
    assert(!game.handleKey(Special(Key::kReturn)) && game.gameState() == GameState::kChatting);  // the Enter still held
    assert(!game.handleKey(enter) && game.gameState() == GameState::kSuspended);
    // From then on Enter opens it by itself; held, only once (both legacy zero-physicalKey and repeat=true). Escape first cancels what is composed.
    assert(!game.handleKey(enter) && game.gameState() == GameState::kChatting);
    assert(!game.handleKey(Special(Key::kReturn)) && game.gameState() == GameState::kChatting);
    KeyEvent heldEnter = enter;
    heldEnter.repeat = true;
    assert(!game.handleKey(heldEnter) && game.gameState() == GameState::kChatting);
    Type(game, "su3");
    while (!a.marked.empty()) game.handleKey(escape);
    assert(game.gameState() == GameState::kChatting && !game.handleKey(escape) && game.gameState() == GameState::kSuspended);
    assert(!game.handleKey(heldEnter) && game.gameState() == GameState::kSuspended);

    // 英 typed in the chat does not outlast it, and 英 before it comes back.
    game.handleKey(enter);
    tap(game, ShiftKey::kLeft);
    assert(modes.englishMode && !game.handleKey(pressed(Press("g"))));
    game.handleKey(enter);
    assert(!modes.englishMode);
    notes.showMode();
    TapShift(notes);
    assert(modes.englishMode);
    game.showMode();
    game.handleKey(enter);
    assert(game.gameState() == GameState::kChatting && !modes.englishMode);
    // Whichever comes first, the other app's focus or the game's loss of it, only the first restores the mode.
    notes.showMode();
    assert(modes.englishMode);
    TapShift(notes);
    game.deactivate();
    assert(!modes.englishMode && game.gameState() == GameState::kSuspended);

    // Closed by hand, the key that opened it was not the chat's; right after that key, right Shift only opens it too.
    game.showMode();
    game.handleKey(enter);
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "game.exe\tauto\tEnter\n");
    tap(game, ShiftKey::kRight, milliseconds(50), milliseconds(5000));
    assert(game.gameState() == GameState::kSuspended && prefs.games == "game.exe\tauto\t\tEnter\n");
    assert(!game.handleKey(enter) && game.gameState() == GameState::kSuspended);
    game.handleKey(w);  // a key since: Enter opened nothing
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "game.exe\tauto\t\tEnter\n");
    tap(game, ShiftKey::kRight);

    // The menu turns it off and on in any app; a game that takes the input method away itself is left alone.
    game.toggleGameMode();
    assert(game.gameState() == GameState::kOff && prefs.games == "game.exe\toff\t\tEnter\n");
    Type(game, "su3");
    game.reset();
    game.toggleGameMode();
    game.showMode(true);
    assert(game.gameState() == GameState::kSuspended);  // the user said so
    prefs.games.clear();
    game.showMode(true);
    assert(game.gameState() == GameState::kOff && prefs.games.empty());
    notes.showMode();
    assert(notes.gameState() == GameState::kOff);
    notes.toggleGameMode();
    assert(notes.gameState() == GameState::kSuspended && prefs.games == "notes.exe\ton\t\n");
    notes.toggleMode();  // the taskbar's button types too
    assert(notes.gameState() == GameState::kChatting);
    notes.deactivate();
    prefs.set(Setting::kGameMode, 0);
    notes.showMode();
    assert(notes.gameState() == GameState::kNotOffered);

    // With 各應用程式分開記憶語言, a chat left for another app changes neither app's mode.
    prefs.set(Setting::kGameMode, 1);
    prefs.set(Setting::kModePerApp, 1);
    prefs.games.clear();
    game.showMode();
    modes.englishMode = true;
    notes.showMode();
    assert(!modes.englishMode);
    game.showMode();
    assert(modes.englishMode);
    game.toggleMode();
    assert(!modes.englishMode && game.gameState() == GameState::kChatting);
    notes.showMode();
    game.deactivate();
    assert(!modes.englishMode && modes.appModes["game.exe"].language == InputMode::kEnglish);

    // A game that shows the pointer with its chat: the letter after T is the first typed in it, and T is remembered.
    prefs.games.clear();
    prefs.set(Setting::kModePerApp, 0);
    modes.englishMode = false;
    const KeyEvent t = pressed(Press("t")), e = pressed(Press("e")), s = pressed(Press("s")), slash = pressed(Press("/"));
    game.setApp("mouse.exe", true);
    a.marked.clear();
    a.pointer = false;
    assert(!game.handleKey(e));
    a.pointer = true;  // another screen, by a key that opens no chat
    assert(!game.handleKey(s) && game.gameState() == GameState::kSuspended);
    a.pointer = false;
    assert(!game.handleKey(slash));
    a.pointer = true;  // a command
    assert(!game.handleKey(s) && game.gameState() == GameState::kSuspended);
    a.pointer = false;
    assert(!game.handleKey(t) && !game.handleKey(w) && game.gameState() == GameState::kSuspended);  // T brought nothing out
    assert(!game.handleKey(t));
    a.pointer = true;
    assert(!game.handleKey(Press("t")) && !game.handleKey(escape) && game.gameState() == GameState::kSuspended);  // T held; closed at once
    a.pointer = false;
    assert(!game.handleKey(t));
    a.pointer = true;
    assert(game.handleKey(s) && game.gameState() == GameState::kChatting && !a.marked.empty());
    assert(prefs.games == "mouse.exe\tauto\tT\n");
    // Played again without Enter or Escape: the key is the game's, and T still the chat's, which opens it by itself now,
    // before the pointer is out.
    a.pointer = false;
    assert(!game.handleKey(w) && game.gameState() == GameState::kSuspended && a.marked.empty());
    assert(!game.handleKey(t) && game.gameState() == GameState::kChatting && game.handleKey(s) && game.gameState() == GameState::kChatting);
    a.pointer = true;
    assert(game.handleKey(pressed(Press("u"))));
    a.pointer = false;
    tap(game, ShiftKey::kRight, milliseconds(50), milliseconds(5000));
    assert(game.gameState() == GameState::kSuspended && prefs.games == "mouse.exe\tauto\tT\n");
    // Another chat has another key: right Shift adds it, and each opens its own. / is then left for commands.
    const KeyEvent y = pressed(Press("y"));
    game.handleKey(y);
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "mouse.exe\tauto\tT,Y\n");
    for (const KeyEvent& key : {t, y}) {
      game.handleKey(escape);
      assert(game.gameState() == GameState::kSuspended && !game.handleKey(key) && game.gameState() == GameState::kChatting);
    }
    game.handleKey(escape);
    game.handleKey(slash);
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "mouse.exe\tauto\tT,Y\n");
    game.handleKey(escape);
    // Closed by hand with the pointer out, only the key that opened it was no chat's.
    game.handleKey(y);
    a.pointer = true;
    tap(game, ShiftKey::kRight, milliseconds(50), milliseconds(5000));
    assert(prefs.games == "mouse.exe\tauto\tT\tY\n");
    a.pointer = false;
    // With no key left, one so closed is not guessed again, only shown again by right Shift.
    game.handleKey(t);
    a.pointer = true;
    tap(game, ShiftKey::kRight, milliseconds(50), milliseconds(5000));
    assert(prefs.games == "mouse.exe\tauto\t\tY,T\n");
    a.pointer = false;
    game.handleKey(t);
    a.pointer = true;
    assert(!game.handleKey(s) && game.gameState() == GameState::kSuspended);
    a.pointer = false;
    game.handleKey(t);
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "mouse.exe\tauto\tT\tY\n");
    game.deactivate();
    // One that always shows it, or hides it only while typing, keeps its chat.
    prefs.games.clear();
    a.pointer = true;
    game.showMode();
    game.handleKey(enter);
    assert(!game.handleKey(s) && game.gameState() == GameState::kSuspended);
    game.handleKey(enter);
    tap(game, ShiftKey::kRight);
    game.handleKey(s);
    a.pointer = false;
    assert(game.handleKey(pressed(Press("u"))) && game.gameState() == GameState::kChatting);
    a.pointer = true;
    game.deactivate();

    // Any other key opens the chat only once the settings say so; right Shift does not take one for the chat's.
    const KeyEvent u = pressed(Press("u"));
    game.showMode();
    assert(!game.handleKey(u));
    tap(game, ShiftKey::kRight);
    assert(game.gameState() == GameState::kChatting && prefs.games == "mouse.exe\tauto\tEnter\n");
    game.deactivate();
    prefs.games = "mouse.exe\tauto\tEnter,U\n";
    game.showMode();
    assert(!game.handleKey(u) && game.gameState() == GameState::kChatting);
    game.deactivate();

    // A game that opens the input method for its text fields and closes it after them: the key before is not taken for
    // the chat's, and one that is outlasts the game closing it before the field is there.
    prefs.games.clear();
    game.showMode();
    game.handleKey(enter);
    game.setOpen(true);
    assert(game.gameState() == GameState::kChatting && prefs.games == "mouse.exe\tauto\t\n");
    Type(game, "su3");
    assert(!a.marked.empty());
    game.setOpen(false);
    assert(game.gameState() == GameState::kSuspended && a.marked.empty() && !modes.englishMode);
    prefs.games = "mouse.exe\tauto\tT\n";
    game.showMode();
    game.handleKey(t);
    game.setOpen(false);
    assert(game.gameState() == GameState::kChatting && !modes.englishMode);
    game.deactivate();

    // Lines of an unknown form are as the default, and none is lost.
    auto apps = ReadGameApps("a\ton\tT,Y\n\nb\nc\tlater\t/\tT,\textra\n");
    assert(apps.size() == 3 && apps[0].on == true && apps[0].chatKeys.size() == 2 && !apps[1].on && !apps[2].on && apps[2].chatKeys.front() == "/");
    assert(WriteGameApps(apps) == "a\ton\tT,Y\nb\tauto\t\nc\tauto\t/\tT\n");
    // Right Shift long after a key does not take it for the chat's.
    GameMode late;
    MemorySettings own;
    own.set(Setting::kGameMode, 1);
    late.setApp("late.exe", true);
    late.refresh(own, false);
    const auto start = Clock::now();
    assert(!late.opensChat(enter, false, start));
    late.startChat(own, false, start + std::chrono::seconds(5));
    assert(late.chatting() && own.games.empty());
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
  // Where the candidates are always open (touch progressive Zhuyin), all uncommitted syllables stay
  // as spaced Zhuyin in marked text, and candidates grow from syllable 0 (full sentence -> prefixes).
  env.candidatesAlwaysOpen = true;
  Type(controller, "su");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.marked == "ㄋㄧ");
  Type(controller, "c");  // ㄋㄧ ends as its word; ㄏ is open
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.marked == "ㄋㄧ ㄏ");
  EscapeAll(controller, client);
  settings.set(Setting::kCandidatePosition, 1);
  Type(controller, "su3cl");
  assert(client.marked == "ㄋㄧˇ ㄏㄠ");
  assert(!controller.candidates().empty() && controller.candidates()[0] == "你好");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.candidates()[0] == "你好" && client.panel.rows[client.panel.selectedRow][client.panel.selection] == "你好");
  EscapeAll(controller, client);
  // Progressive sentence candidate: 要現 stays as ㄧㄠˋ ㄒㄧㄢˋ in marked text, with 要現 first,
  // followed by prefix 要; picking 要 commits 要 and leaves ㄒㄧㄢˋ in marked text.
  client.committed.clear();
  Type(controller, "ul4vu04");
  assert(client.marked == "ㄧㄠˋ ㄒㄧㄢˋ");
  assert(!controller.candidates().empty() && controller.candidates()[0] == "要現");
  {
    const auto& cands = controller.candidates();
    auto yaoIt = std::find(cands.begin(), cands.end(), "要");
    assert(yaoIt != cands.end());
    controller.chooseAndCommit(static_cast<int>(yaoIt - cands.begin()));
    assert(client.committed == "要" && client.marked == "ㄒㄧㄢˋ");
    assert(!controller.candidates().empty() && controller.candidates()[0] == "現");
    controller.chooseAndCommit(0);
    assert(client.committed == "要現" && client.marked.empty());
  }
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
  Type(controller, "rup wu0 '\\[]");
  assert(client.marked == "今天、、「」");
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
  // Just typed, Down lists the last word as the word before the cursor (#93): 今天, then 天's
  // characters, so the last one can be replaced alone.
  Type(controller, "rup wu0 ");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(client.panel.rows[0][0] == "今天");
  std::string last = client.panel.rows[0][1];
  assert(Utf16Length(last) == 1 && last != "今");
  assert(controller.handleKey(Press("2")));
  assert(client.marked == "今" + last);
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
  assert(HasSuffix(client.marked, secondRowLast));  // a character of the last word's end (#93)
  assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
  assert(client.marked.empty() && client.committed.size() == before);

  {
    Type(controller, "cl4");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    auto rows = client.panel.rows;
    auto marked = client.marked;
    auto repair = Special(ProjectKey::Key::kReturn);
    repair.shift = true;
    assert(controller.handleKey(repair));
    assert(client.panel.showsProof && client.panel.activeSegment == 0);
    assert(client.panel.segments == std::vector<std::string>{"好"} && client.marked == marked);
    assert(client.panel.keyHint.find("原音 ㄏㄠˋ") != std::string::npos);
    assert(client.panel.rows.front().front() == "好 ㄏㄠˇ");
    assert(client.panel.rows != rows && client.panel.selection == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
    assert(client.panel.selection == 1 && client.marked == marked);
    assert(client.panel.rows.front()[1].starts_with(client.panel.segments.front() + " "));
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(client.panel.rows == rows && client.marked == marked);
    assert(controller.handleKey(repair));
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(client.marked == "好");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(controller.handleKey(repair));
    assert(client.panel.segments.front() == "此音節沒有可用的讀音修正");
    EscapeAll(controller, client);
    Type(controller, "su3cl3");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(controller.handleKey(repair));
    auto shown = client.panel.activeSegment;
    marked = client.marked;
    assert(client.panel.segments.size() == 2 && (shown == 0 || shown == 1));
    assert(client.panel.segments[1 - shown] == (shown ? "你" : "好"));
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    assert(client.panel.activeSegment == 1 - shown && client.marked == marked);
    assert(client.panel.segments[shown] == (shown ? "好" : "你"));
    EscapeAll(controller, client);
  }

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

  // #165, #166: ↓ after 大千's ： ， 。 ？ offers standard-punctuation.txt's marks in its order, then McBopomofo's
  // own, from the two merged as train.sh merges them; other layouts and half-width marks stay as they were.
  {
    std::map<std::string, std::vector<std::string>> rows, expected;
    const std::string listed =
        (std::filesystem::path(__FILE__).parent_path() / "../../../tools/bigram-trainer/standard-punctuation.txt").string();
    for (const std::string& path : {listed, std::string(argv[1])}) {
      std::ifstream file(path);
      assert(file);
      for (std::string line; std::getline(file, line);) {
        if (line.empty() || line[0] == '#') continue;
        const size_t space = line.find(' ');
        const std::string reading = line.substr(0, space), mark = line.substr(space + 1, line.rfind(' ') - space - 1);
        rows[reading].push_back(line);
        auto& marks = expected[reading];
        if (reading[0] == '_' && std::find(marks.begin(), marks.end(), mark) == marks.end()) marks.push_back(mark);
      }
    }
    const std::string merged = (TestRoot() / "ControllerTest-punctuation.txt").string();
    {
      std::ofstream file(merged, std::ios::binary);
      file << "# format org.openvanilla.mcbopomofo.sorted\n";
      for (const auto& [reading, lines] : rows) {
        for (const std::string& line : lines) file << line << '\n';
      }
    }
    MemorySettings prefs;
    Environment local;
    local.settings = &prefs;
    local.lm = std::make_shared<Lexicon>();
    local.lm->loadLanguageModel(merged.c_str());
    assert(local.lm->isDataModelLoaded());
    FakeClient field, plainField;
    Controller input(local, field);
    auto pick = [&](const std::string& mark) {
      auto it = std::find(input.candidates().begin(), input.candidates().end(), mark);
      assert(it != input.candidates().end());
      input.choose(static_cast<int>(it - input.candidates().begin()));
    };
    for (const char* key : {":", "<", ">", "?"}) {
      const std::vector<std::string>& marks = expected[std::string("_punctuation_Standard_") + key];
      assert(marks.size() > 1);
      for (const std::string& mark : marks) {
        Type(input, "ji3");
        const std::string before = field.marked;
        assert(input.handleKey(Shifted(key)) && field.marked == before + marks[0]);
        assert(input.handleKey(Special(ProjectKey::Key::kDown)) && input.candidates() == marks);
        pick(mark);
        assert(field.marked == before + mark);
        EscapeAll(input, field);
      }
      // On its own, a mark waits in the composition for ↓, and Enter keeps it.
      field.committed.clear();
      assert(input.handleKey(Shifted(key)) && field.marked == marks[0]);
      assert(input.handleKey(Special(ProjectKey::Key::kReturn)) && field.committed == marks[0]);
    }
    field.committed.clear();
    Type(input, "g;4j3d9 cjo4");
    assert(input.handleKey(Shifted(":")) && input.handleKey(Special(ProjectKey::Key::kDown)));
    pick("；");
    Type(input, "vu84j3vu,31l4el4");
    assert(input.handleKey(Special(ProjectKey::Key::kReturn)) && field.committed == "上午開會；下午寫報告");

    Environment base = local;  // a Controller keeps its Environment by reference
    base.lm = env.lm;
    Controller plain(base, plainField);
    for (int half = 0; half < 2; half++) {
      prefs.set(Setting::kHalfWidthPunctuation, half);
      for (int layout = half ? 0 : 1; layout < 6; layout++) {
        prefs.set(Setting::kKeyboardLayout, layout);
        for (const char* key : {":", "<", ">", "?"}) {
          for (auto* side : {&input, &plain}) {
            side->handleKey(Shifted(key));
            side->handleKey(Special(ProjectKey::Key::kDown));
          }
          assert(input.candidates() == plain.candidates() && field.marked == plainField.marked);
          for (auto* side : {&input, &plain}) side->deactivate();
          assert(HasSuffix(field.committed, plainField.committed));
        }
      }
    }
  }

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
  // With Ctrl's punctuation, Shift's marks are the keycaps' in every Zhuyin layout, on their own or after a
  // composition, as wide as 標點寬度 has them: 全形 in the composition, 半形 typing themselves, 自訂 each its own way.
  {
    const std::pair<const char*, const char*> marks[] = {{"<", "＜"}, {">", "＞"}, {"\"", "＂"}, {"?", "？"}, {":", "："}, {"!", "！"}};
    auto check = [&](const char* mark, const std::string& full, bool half) {
      for (bool after : {false, true}) {
        if (after) Type(controller, "rup ");
        const std::string word = client.marked;
        assert(word.empty() != after);
        size_t before = client.committed.size();
        bool handled = controller.handleKey(Shifted(mark));
        if (half) {
          assert(client.marked.empty() && client.committed.substr(before) == (handled ? word + mark : word));
          continue;
        }
        assert(handled && HasSuffix(client.committed.substr(before) + client.marked, full));
        if (!client.marked.empty()) assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked.empty());
        assert(HasSuffix(client.committed, full));
        if (!after) assert(client.committed.substr(before) == full);
      }
    };
    for (int layout = 0; layout < 5; layout++) {
      settings.set(Setting::kKeyboardLayout, layout);
      for (int width : {0, 1}) {
        settings.set(Setting::kHalfWidthPunctuation, width);
        for (const auto& [mark, full] : marks) check(mark, full, width == 1);
      }
      settings.set(Setting::kHalfWidthPunctuation, 2);  // 標點 full-width and 符號 half-width until chosen otherwise
      for (const auto& [mark, full] : marks) check(mark, full, std::string_view("<>\"").find(mark) != std::string_view::npos);
      settings.set(Setting::kHalfWidthMarks, 1 << 4);  // only ？
      for (const auto& [mark, full] : marks) check(mark, full, std::string_view(mark) == "?");
      settings.remove(Setting::kHalfWidthMarks);
    }
    settings.remove(Setting::kKeyboardLayout);
    settings.remove(Setting::kHalfWidthPunctuation);
  }
  // #115: standalone marks commit immediately unless there is another choice.
  settings.set(Setting::kControlPunctuation, 0);
  assert(controller.handleKey(Shifted("(")) && controller.handleKey(Shifted(")")));
  assert(client.marked.empty() && HasSuffix(client.committed, "（）"));
  assert(controller.handleKey(Shifted("+")) && client.marked == "＋");  // also ＝
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
  settings.set(Setting::kHalfWidthPunctuation, 1);
  assert(controller.handleKey(Shifted("+")) && client.marked.empty() && HasSuffix(client.committed, "+"));
  settings.set(Setting::kControlPunctuation, 1);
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
  // 自訂: 標點 full-width and 符號 half-width until chosen otherwise, both parentheses together, for Ctrl's
  // punctuation and Shift's; 、 and 「 have no half-width form.
  settings.set(Setting::kHalfWidthPunctuation, 2);
  {
    auto marks = [&] {
      Type(controller, "rup ");
      assert(controller.handleKey(control(",")) && controller.handleKey(control(".")) && controller.handleKey(control("'")));
      settings.set(Setting::kControlPunctuation, 0);
      assert(controller.handleKey(Shifted("<")) && controller.handleKey(Shifted("(")) && controller.handleKey(Shifted(")")) &&
             controller.handleKey(Shifted("#")) && controller.handleKey(Press("=")) && controller.handleKey(Press("[")));
      settings.set(Setting::kControlPunctuation, 1);
      std::string typed = client.marked;
      assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked.empty());
      return typed;
    };
    assert(HasSuffix(marks(), "，。、，（）#=「"));
    settings.set(Setting::kHalfWidthMarks, 1 << 0 | 1 << 6);  // ， and （）
    assert(HasSuffix(marks(), ",。、,()＃＝「"));
    settings.set(Setting::kHalfWidthMarks, 0);
    assert(HasSuffix(marks(), "，。、，（）＃＝「"));
    // Keyboards differ in which marks need Shift (JIS has : and @ without, ISO # and German +): the width goes by
    // the mark.
    settings.set(Setting::kControlPunctuation, 0);
    for (int half : {0, 0x3ffff}) {
      settings.set(Setting::kHalfWidthMarks, half);
      for (const char* key : {"<", ":", "?", "!", "(", ")", "@", "#", "$", "%", "&", "*", "+", "=", "|"}) {
        auto typed = [&](const ProjectKey::KeyEvent& event) {
          size_t before = client.committed.size();
          assert(controller.handleKey(event));
          if (!client.marked.empty()) controller.handleKey(Special(ProjectKey::Key::kReturn));
          return client.committed.substr(before);
        };
        std::string plain = typed(Press(key));
        assert(plain == typed(Shifted(key)) && (plain.size() == 1) == (half != 0));
      }
    }
    settings.set(Setting::kControlPunctuation, 1);
    settings.set(Setting::kHalfWidthMarks, 0);
    settings.set(Setting::kKeyboardLayout, 5);  // 漢語拼音, whose Shift+- is ＿
    assert(controller.handleKey(Shifted("_")) && HasSuffix(client.committed + client.marked, "＿"));
    controller.handleKey(Special(ProjectKey::Key::kReturn));
    settings.remove(Setting::kHalfWidthMarks);
    assert(controller.handleKey(Shifted("_")) && HasSuffix(client.committed + client.marked, "_"));
    controller.handleKey(Special(ProjectKey::Key::kReturn));
    settings.remove(Setting::kKeyboardLayout);
  }
  settings.remove(Setting::kHalfWidthPunctuation);
  // Every mark listed has the half-width form listed, its bit fits, and 符號 are the default's.
  {
    int bit = 1, symbols = 0, index = 0;
    for (const auto& mark : ProjectKey::kWidthMarks) {
      std::string full = mark[0], half;
      for (size_t i = 0; i < full.size(); i += 3) half += ProjectKey::HalfWidthPunctuation(full.substr(i, 3));
      assert(half == mark[1]);
      if (index++ >= ProjectKey::kPunctuationMarks) symbols |= bit;
      bit <<= 1;
    }
    assert(ProjectKey::Settings::DefaultValue(Setting::kHalfWidthMarks) == symbols);
  }

  // #134 \ 鍵輸入反斜線: off, \ types 、 whatever the layout; on, it types itself, on its own or after a composition,
  // whichever key types punctuation and however wide the marks are.
  for (int layout = 0; layout < 6; layout++) {
    settings.set(Setting::kKeyboardLayout, layout);
    for (int control = 0; control < 2; control++) {
      for (int half = 0; half < 2; half++) {
        settings.set(Setting::kControlPunctuation, control);
        settings.set(Setting::kHalfWidthPunctuation, half);
        size_t before = client.committed.size();
        assert(controller.handleKey(Press("\\")) && client.marked.empty());
        assert(client.committed.substr(before) == "、");
        settings.set(Setting::kBackslashKey, 1);
        before = client.committed.size();
        assert(!controller.handleKey(Press("\\")) && client.marked.empty() && client.committed.size() == before);
        settings.remove(Setting::kBackslashKey);
      }
    }
  }
  settings.remove(Setting::kKeyboardLayout);
  settings.remove(Setting::kHalfWidthPunctuation);
  settings.set(Setting::kBackslashKey, 1);
  {
    Type(controller, "rup ");
    std::string word = client.marked;
    size_t before = client.committed.size();
    bool handled = controller.handleKey(Press("\\"));
    assert(client.marked.empty() && client.committed.substr(before) == (handled ? word + "\\" : word));
    controller.toggleFullWidth();
    before = client.committed.size();
    assert(controller.handleKey(Press("\\")) && client.committed.substr(before) == "＼");
    controller.toggleFullWidth();
  }
  // An unfinished syllable goes with the composition before a key that types itself, as before punctuation.
  settings.set(Setting::kAbbreviated, 0);
  settings.set(Setting::kMixedInput, 0);
  settings.set(Setting::kControlPunctuation, 1);
  settings.set(Setting::kHalfWidthPunctuation, 1);
  for (const KeyEvent& key : {Press("\\"), Shifted("<")}) {
    Type(controller, "su");
    size_t before = client.committed.size();
    bool handled = controller.handleKey(key);
    assert(client.marked.empty() && client.committed.substr(before) == (handled ? "你" + key.characters : "你"));
  }
  settings.remove(Setting::kHalfWidthPunctuation);
  settings.remove(Setting::kMixedInput);
  settings.set(Setting::kAbbreviated, 1);
  // 日 keeps its own mark whatever the setting; a romanization's open syllable takes 、 with the setting off.
  {
    MemorySettings jpSettings;
    jpSettings.set(Setting::kJapanese, 1);
    Environment jpEnv = env;
    jpEnv.settings = &jpSettings;
    jpEnv.japanese = env.lm;
    FakeClient jpClient;
    Controller jp(jpEnv, jpClient);
    assert(jp.setJapaneseMode(true));
    auto typed = [&](int value) {
      jpSettings.set(Setting::kBackslashKey, value);
      jpClient.committed.clear();
      bool handled = jp.handleKey(Press("\\"));
      std::string text = jpClient.committed + jpClient.marked;
      EscapeAll(jp, jpClient);
      return std::pair(handled, text);
    };
    auto off = typed(0);
    assert(off.first && typed(1) == off);
  }
  settings.remove(Setting::kBackslashKey);
  settings.set(Setting::kKeyboardLayout, 5);
  Type(controller, "ni");
  assert(controller.handleKey(Press("\\")) && client.marked.empty() && HasSuffix(client.committed, "你、"));
  settings.remove(Setting::kKeyboardLayout);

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
  // Unfinished syllable (both abbreviated on/off), and open candidate list match Shift+<.
  // The standalone Ctrl comma has no alternative, unlike Shift+<.
  assert(controller.handleKey(control(",")) && client.marked.empty() && HasSuffix(client.committed, "，"));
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

  // #240: Non-US keyboard Chinese punctuation in Pinyin/Shuangpin (tested under both Shift and Ctrl
  // punctuation settings so Windows/Linux defaults behave identically to macOS).
  for (int ctrlPunct : {0, 1}) {
    settings.set(Setting::kControlPunctuation, ctrlPunct);
    settings.set(Setting::kKeyboardLayout, 5);  // 漢語拼音

    // / (e.g. German Shift+7) commits the preceding clause and leaves 、 pending so Down can pick /, ／, ÷,
    // while continuing to type commits 、 automatically with zero extra keys.
    Type(controller, "ni3hao3");
    std::string sentence = Joined(client.panel.segments);
    size_t before = client.committed.size();
    assert(controller.handleKey(Shifted("/")) && client.committed.substr(before) == sentence && client.marked == "、");
    Type(controller, "ma");
    assert(client.committed.substr(before) == sentence + "、" && !client.marked.empty());
    EscapeAll(controller, client);

    // Picking / or ／ from Down commits immediately and clears preedit.
    Type(controller, "ni3hao3");
    sentence = Joined(client.panel.segments);
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.committed.substr(before) == sentence && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    assert((controller.candidates() == std::vector<std::string>{"、", "/", "／", "÷"}));
    assert(controller.handleKey(Press("2")) && client.marked.empty() && client.committed.substr(before) == sentence + "/");

    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    assert(controller.handleKey(Press("3")) && client.marked.empty() && client.committed.substr(before) == "／");

    // Space/Return commits pending 、; Backspace/Esc clears it; non-ASCII (German ü) commits 、 and passes through.
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.marked.empty() && client.committed.substr(before) == "、");
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked.empty());
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(!controller.handleKey(Press("ü")) && client.marked.empty() && client.committed.substr(before) == "、");
    // Digit after pending 、 commits 、 and types the digit cleanly.
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    bool digitHandled = controller.handleKey(Press("1"));
    assert(client.marked.empty() && client.committed.substr(before) == (digitHandled ? "、1" : "、"));

    // Numpad / stays / (never becomes 、), and BackslashKey=1 does not disable /.
    before = client.committed.size();
    Type(controller, "ni3hao3");
    sentence = Joined(client.panel.segments);
    KeyEvent numpadSlash = Press("/");
    numpadSlash.numpad = true;
    assert(controller.handleKey(numpadSlash) && client.marked.empty() && client.committed.substr(before) == sentence + "/");
    settings.set(Setting::kBackslashKey, 1);
    before = client.committed.size();
    assert(!controller.handleKey(Press("\\")) && client.marked.empty() && client.committed.size() == before);
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed.substr(before) == "、");
    settings.remove(Setting::kBackslashKey);

    // Sentence-ending marks (, . ; : ? !) commit immediately in Pinyin even with ControlPunctuation=Ctrl.
    for (const auto& [ch, expected] : std::vector<std::pair<std::string, std::string>>{
             {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"?", "？"}, {"!", "！"}}) {
      before = client.committed.size();
      assert(controller.handleKey(Shifted(ch)) && client.marked.empty() && client.committed.substr(before) == expected);
    }

    // German/French ISO < > (no AltGr) and " offer 《》 / 「」 / 『』 / “” directly.
    before = client.committed.size();
    assert(controller.handleKey(Press("<")) && client.marked == "《");
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    auto leftCands = controller.candidates();
    auto leftCorner = std::find(leftCands.begin(), leftCands.end(), "「");
    assert(leftCorner != leftCands.end());
    controller.choose(static_cast<int>(leftCorner - leftCands.begin()));
    assert(client.marked.empty() && client.committed.substr(before) == "「");

    before = client.committed.size();
    assert(controller.handleKey(Shifted(">")) && client.marked == "》");
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    auto rightCands = controller.candidates();
    auto rightCorner = std::find(rightCands.begin(), rightCands.end(), "」");
    assert(rightCorner != rightCands.end());
    controller.choose(static_cast<int>(rightCorner - rightCands.begin()));
    assert(client.marked.empty() && client.committed.substr(before) == "」");

    before = client.committed.size();
    assert(controller.handleKey(Shifted("\"")) && client.marked == "「");
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
    assert(controller.handleKey(Press("2")) && client.marked.empty() && client.committed.substr(before) == "」");

    // Stateless quote pairing on ": "ni3hao3" produces 「你好」, and "" produces 「」.
    before = client.committed.size();
    assert(controller.handleKey(Shifted("\"")) && client.marked == "「");
    Type(controller, "ni3hao3");
    sentence = Joined(client.panel.segments);
    assert(controller.handleKey(Shifted("\"")) && client.committed.substr(before) == "「" + sentence && client.marked == "」");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.marked.empty() &&
           client.committed.substr(before) == "「" + sentence + "」");
    before = client.committed.size();
    assert(controller.handleKey(Shifted("\"")) && client.marked == "「");
    assert(controller.handleKey(Shifted("\"")) && client.committed.substr(before) == "「" && client.marked == "」");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.marked.empty() &&
           client.committed.substr(before) == "「」");

    // Mid-sentence punctuation inserts at the cursor instead of jumping to the end;
    // moving the cursor left before pending punctuation lets letters insert before it.
    before = client.committed.size();
    Type(controller, "ni3hao3");
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(controller.handleKey(Press("/")) && client.marked.empty() && client.committed.substr(before) == "你、好");
    before = client.committed.size();
    Type(controller, "ni3hao3");
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(controller.handleKey(Press("<")) && client.marked.empty() && client.committed.substr(before) == "你《好");
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    Type(controller, "ni3");
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && client.marked.empty() &&
           client.committed.substr(before) == "你、");
    // ` opens the symbols at the cursor too, before a pending mark.
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(controller.handleKey(Press("`")) && client.committed.size() == before && client.marked.ends_with("、"));
    EscapeAll(controller, client);

    // Windows TSF / Fcitx5 per-key textBeforeCaret snapshot (empty while a composition is open):
    // quote pairing on " still works for "", "ni3hao3", and "hello", and resets if the app cleared text.
    {
      struct SnapshotClient : FakeClient {
        std::string snapshot;
        void capture() { snapshot = marked.empty() ? committed : std::string(); }
        std::string textBeforeCaret() override { return snapshot; }
      } snapClient;
      MemorySettings snapPrefs;
      snapPrefs.set(Setting::kKeyboardLayout, 5);
      snapPrefs.set(Setting::kControlPunctuation, ctrlPunct);
      Environment snapEnv = env;
      snapEnv.settings = &snapPrefs;
      snapEnv.isEnglish = [](const std::string& w) { return w == "hello"; };
      Controller snapCtrl(snapEnv, snapClient);
      auto send = [&](const KeyEvent& ev) {
        snapClient.capture();
        return snapCtrl.handleKey(ev);
      };
      // Only the first key sees the document prefix while punctuation is pending.
      snapClient.committed = "「abc";
      assert(send(Press("/")) && snapClient.marked == "、");
      assert(send(Shifted("\"")) && snapClient.committed == "「abc、" && snapClient.marked == "」");
      assert(send(Special(ProjectKey::Key::kEscape)) && snapClient.marked.empty());
      snapClient.committed.clear();
      assert(send(Press("/")) && snapClient.marked == "、");
      assert(send(Shifted("\"")) && snapClient.committed == "、" && snapClient.marked == "「");
      assert(send(Special(ProjectKey::Key::kEscape)) && snapClient.marked.empty());
      snapClient.committed.clear();
      // "" -> 「」
      assert(send(Shifted("\"")) && snapClient.marked == "「");
      assert(send(Shifted("\"")) && snapClient.committed == "「" && snapClient.marked == "」");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.marked.empty() && snapClient.committed == "「」");
      snapClient.committed.clear();
      // "ni3hao3" -> 「你好」
      assert(send(Shifted("\"")) && snapClient.marked == "「");
      for (char c : std::string_view("ni3hao3")) assert(send(Press(std::string(1, c))));
      std::string word = Joined(snapClient.panel.segments);
      assert(send(Shifted("\"")) && snapClient.committed == "「" + word && snapClient.marked == "」");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.committed == "「" + word + "」");
      snapClient.committed.clear();
      // "hello" (English via sendRoman) -> 「hello」
      assert(send(Shifted("\"")) && snapClient.marked == "「");
      for (char c : std::string_view("hello")) assert(send(Press(std::string(1, c))));
      assert(send(Shifted("\"")) && snapClient.committed == "「hello" && snapClient.marked == "」");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.committed == "「hello」");
      // Editor cleared an unclosed 「 while empty: next " opens 「 again instead of closing 」.
      snapClient.committed.clear();
      assert(send(Shifted("\"")) && snapClient.marked == "「");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.committed == "「");
      snapClient.committed.clear();  // user deleted 「 in the app
      assert(send(Shifted("\"")) && snapClient.marked == "「");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.committed == "「");
      // The same with Pinyin typed before the ", which finds the composition open.
      snapClient.committed.clear();
      for (char c : std::string_view("ni3hao3")) assert(send(Press(std::string(1, c))));
      assert(send(Shifted("\"")) && snapClient.committed == word && snapClient.marked == "「");
      assert(send(Special(ProjectKey::Key::kSpace)) && snapClient.committed == word + "「");
      // A symbol list left for Pinyin hides the app's text as a composition does: 「 is still open.
      assert(send(Press("`")) && !snapClient.marked.empty());
      for (char c : std::string_view("ni3hao3")) assert(send(Press(std::string(1, c))));
      assert(send(Shifted("\"")) && snapClient.marked == "」");
      assert(send(Special(ProjectKey::Key::kEscape)) && snapClient.marked.empty());
    }

    // AltGr-normalized characters (\ [ ] { }) work cleanly in Pinyin.
    before = client.committed.size();
    assert(controller.handleKey(Press("[")) && client.marked.empty() && client.committed.substr(before) == "「");
    before = client.committed.size();
    assert(controller.handleKey(Press("]")) && client.marked.empty() && client.committed.substr(before) == "」");
    before = client.committed.size();
    assert(controller.handleKey(Press("{")) && client.marked == "『");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed.substr(before) == "『");

    // Half-width punctuation in Pinyin still respects HalfWidthPunctuation for marks with half-width forms.
    settings.set(Setting::kHalfWidthPunctuation, 1);
    before = client.committed.size();
    assert(controller.handleKey(Shifted("?")) && client.marked.empty() && client.committed.substr(before) == "?");
    before = client.committed.size();
    assert(controller.handleKey(Shifted(":")) && client.marked.empty() && client.committed.substr(before) == ":");
    before = client.committed.size();
    assert(controller.handleKey(Press("/")) && client.marked == "、");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed.substr(before) == "、");
    settings.remove(Setting::kHalfWidthPunctuation);

    // Lessing (German Pinyin) and Shuangpin also get / -> 、.
    settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kLessing));
    assert(controller.handleKey(Shifted("/")) && client.marked == "、");
    EscapeAll(controller, client);
    settings.set(Setting::kKeyboardLayout, 4 + static_cast<int>(ProjectKey::Romanization::kXiaohe));
    assert(controller.handleKey(Shifted("/")) && client.marked == "、");
    EscapeAll(controller, client);
  }
  settings.set(Setting::kControlPunctuation, 1);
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
      Type(controller, layout->keySequenceFromSyllable(BopomofoSyllable::FromComposedString("ㄏㄠˋ")));
      assert(controller.handleKey(Special(ProjectKey::Key::kSpace)));
      auto repair = Special(ProjectKey::Key::kReturn);
      repair.shift = true;
      assert(controller.handleKey(repair));
      assert(client.panel.rows.front().front() == "好 ㄏㄠˇ");
      if (value == 0) controller.clickCandidate(0, 0);
      else if (value == 1) assert(controller.handleKey(Press("1")));
      else assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(client.marked == "好");
      EscapeAll(controller, client);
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
  controller.dictationFailed();  // nothing under way
  assert(client.indicator == "未辨識到語音");
  {
    auto failedAt = tap + seconds(5);
    controller.dictationKey(true, failedAt);
    controller.dictationKey(false, failedAt + milliseconds(100));
    controller.dictationKey(true, failedAt + milliseconds(300));
    controller.dictationKey(false, failedAt + milliseconds(400));
    controller.dictationKey(true, failedAt + seconds(3));
    assert(client.steps.back() == Step::kTranscribe);
    controller.dictationFailed();
    assert(client.indicator == "語音模型載入失敗" && client.dictation.state == DictationView::kHidden);
    controller.insertDictation("遲到的");  // answers nothing once failed
    assert(client.indicator == "語音模型載入失敗");
  }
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
  {
    // What was said shows as marked text while it records, and what is typed in the end takes its place.
    auto recorded = [&](milliseconds after) {
      tap += seconds(10);
      EscapeAll(controller, client);
      client.committed.clear();
      controller.dictationKey(true, tap);
      controller.dictationKey(false, tap + milliseconds(100));
      controller.dictationKey(true, tap + milliseconds(300));  // hands-free
      controller.dictationKey(false, tap + milliseconds(300) + after);
    };
    controller.previewDictation("還沒錄");
    assert(!controller.previewsDictation() && client.marked.empty());
    recorded(milliseconds(50));
    assert(controller.previewsDictation());
    controller.previewDictation("呃今天天氣");
    assert(client.marked == "今天天氣" && client.caret == 4 && client.committed.empty());
    controller.previewDictation("");  // nothing recognized this time: what was shown stays
    assert(client.marked == "今天天氣");
    // A key takes it away for what it types; nothing shows over that.
    assert(controller.handleKey(Press("a")) && client.marked == "ㄇ" && !controller.previewsDictation());
    controller.previewDictation("今天天氣很好");
    assert(client.marked == "ㄇ");
    EscapeAll(controller, client);
    controller.previewDictation("今天天氣很好");
    assert(client.marked == "今天天氣很好");
    // The key that ends the recording may be a modifier, and pressed twice: what was shown stays until it is typed.
    for (int press = 0; press < 2; press++) {
      controller.handleOtherModifier();
      controller.handleShift(true);
      controller.dictationKey(true, tap + seconds(3) + milliseconds(200) * press);
      controller.dictationKey(false, tap + seconds(3) + milliseconds(200) * press + milliseconds(100));
      controller.handleShift(false);
    }
    assert(client.steps.back() == Step::kTranscribe && client.marked == "今天天氣很好");
    controller.previewDictation("遲到的");
    assert(client.marked == "今天天氣很好");
    controller.insertDictation("今天天氣很好。");
    assert(client.marked.empty() && client.committed == "今天天氣很好。");
    // Escape, or nothing recognized after all, takes it back.
    recorded(milliseconds(50));
    controller.previewDictation("今天");
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty() && client.committed.empty());
    recorded(milliseconds(50));
    controller.previewDictation("今天");
    controller.dictationKey(true, tap + seconds(3));
    controller.insertDictation("");
    assert(client.marked.empty() && client.committed.empty());
    // The app ends the marked text: the recording goes on without it.
    recorded(milliseconds(50));
    controller.previewDictation("今天");
    size_t steps = client.steps.size();
    assert(controller.dictationPreviewEnded() && client.marked.empty() && client.steps.size() == steps);
    assert(controller.dictationPreviewEnded() && !controller.previewsDictation());  // and again
    assert(controller.handleKey(Press("a")) && !controller.dictationPreviewEnded());  // now what is typed
    EscapeAll(controller, client);
    controller.dictationKey(true, tap + seconds(3));
    controller.insertDictation("今天");
    assert(client.committed == "今天");
    // Not over selected text, which cancelling would not bring back.
    recorded(milliseconds(50));
    client.selection = true;
    controller.previewDictation("今天");
    assert(client.marked.empty());
    client.selection = false;
    controller.previewDictation("今天");
    assert(client.marked == "今天");
    controller.handleKey(Special(ProjectKey::Key::kEscape));
    // Not where the composition is only a placeholder.
    settings.set(Setting::kInputWindow, 1);
    recorded(milliseconds(50));
    assert(!controller.previewsDictation());
    settings.set(Setting::kInputWindow, 0);
    assert(controller.previewsDictation());
    controller.handleKey(Special(ProjectKey::Key::kEscape));
  }
  {
    // DictationPreview reads the last seconds again, and what was before a pause once more, for the last time.
    struct Recorder {
      std::vector<float> samples;
      std::vector<float> since(size_t from, size_t least) const {
        if (samples.size() < least || samples.size() <= from) return {};
        return {samples.begin() + static_cast<std::ptrdiff_t>(from), samples.end()};
      }
      void add(float level, double length) { samples.insert(samples.end(), static_cast<size_t>(length * 16000), level); }
    } microphone;
    ProjectKey::DictationPreview preview;
    microphone.add(0.2f, 0.25);
    assert(preview.next(microphone).empty());  // too little yet
    microphone.add(0.2f, 4.75);
    assert(preview.next(microphone).size() == 5 * 16000);
    microphone.add(0, 1);
    assert(preview.next(microphone).empty());  // one at a time
    assert(preview.said("前面") == "前面");
    assert(preview.next(microphone).size() == 16000 * 53 / 10);  // the silence trimmed
    assert(preview.said("前面的") == "前面的");
    microphone.add(0, 1);
    assert(preview.next(microphone).empty());  // only silence since
    microphone.add(0.2f, 2);
    std::vector<float> settled = preview.next(microphone);  // 9 s: up to the pause, which lies from 5 s to 7 s
    assert(settled.size() == 16000 * 103 / 20);  // the first moment as quiet as any
    assert(preview.said("前面的，") == "前面的");  // what was shown stays until the rest is read again
    std::vector<float> rest = preview.next(microphone);
    assert(rest.size() >= 16000 * 2 && rest.size() < 16000 * 5 / 2 && preview.said("後面") == "前面的，後面");
    // English words keep their space across a cut.
    ProjectKey::DictationPreview english;
    assert(english.next(microphone).size() && english.said("say hello") == "" && english.next(microphone).size());
    assert(english.said("world") == "say hello world");
  }
#ifndef _WIN32
  {
    // SpeechIPC::Ask gives way to a newer request, and never takes the answer owed for its own.
    int toHelper[2], fromHelper[2];
    assert(pipe(toHelper) == 0 && pipe(fromHelper) == 0);
    std::thread helper([&] {
      std::vector<float> samples;
      std::vector<std::string> words;
      while (ProjectKey::SpeechIPC::ReadRequest(toHelper[0], samples, words)) {
        pollfd input{toHelper[0], POLLIN, 0};
        bool preview = words.empty();
        if (preview) poll(&input, 1, -1);  // still transcribing when the next request comes
        ProjectKey::SpeechIPC::WriteResponse(fromHelper[1], preview ? "" : words[0]);
      }
    });
    bool owed = false;
    std::string text = "舊的";
    const std::vector<float> samples(200000, 0.1f);  // more than a pipe holds
    assert(ProjectKey::SpeechIPC::Ask(toHelper[1], fromHelper[0], samples, {}, text, owed, [] { return true; }));
    assert(owed && text.empty());
    for (const char* said : {"整段", "下一段"}) {
      assert(ProjectKey::SpeechIPC::Ask(toHelper[1], fromHelper[0], samples, {said}, text, owed, [] { return false; }));
      assert(!owed && text == said);
    }
    close(toHelper[1]);
    helper.join();
    for (int fd : {toHelper[0], fromHelper[0], fromHelper[1]}) close(fd);
  }
#endif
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
    std::ofstream(phrases) << "東京 ㄉㄨㄥ-ㄐㄧㄥ @ja=と-う-きょ-う @nospeech\n";
    assert(DictationWords(words).empty());
    assert(JapaneseAliases("東京 ㄉㄨㄥ-ㄐㄧㄥ @ja=と-う-きょ-う @nospeech") == "東京 と-う-き-ょ-う\n");
    assert(ShapePhrases("東京", {{U'東', "dw"}, {U'京', "yrf"}}, true).at("dw-yf").front() == "東京");
    words.userChoices = std::make_shared<UserChoices>();
    EnsurePinyinLearning(words);
    auto& py = *words.pinyinUserChoices;
    assert(py.learnNewWord("ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    assert(words.userChoices->newWordsFor("ㄒㄧㄠˇ-ㄐㄧㄢˋ").front() == "小鍵");
    assert(py.newWordsFor("ㄒㄧㄠ*-ㄐㄧㄢ*") == std::vector<std::string>{"小鍵"});
    assert(py.newWordsFor("ㄒㄧㄠ-ㄐㄧㄢ").empty());
    double shared = words.userChoices->boost("", "", "ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵");
    assert(shared > 0 && shared < py.boost("", "", "ㄒㄧㄠˇ-ㄐㄧㄢˋ", "小鍵"));
    assert(DictationWords(words) == std::vector<std::string>{"小鍵"});
    std::ofstream(phrases) << "小鍵 xiao3-jian4 @nospeech\n";
    assert(DictationWords(words).empty());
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
  assert(client.panelVisible && client.panel.keyHint == "Tab 轉換");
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
  // While MixedInput is on, inline English stays active even if ZhuyinToEnglish was turned off earlier.
  settings.set(Setting::kZhuyinToEnglish, 0);
  Type(controller, "hello");
  assert(client.marked == "hello");
  EscapeAll(controller, client);
  // Both MixedInput and ZhuyinToEnglish off: no inline English and no Tab preview, Tab sends the sentence as usual.
  settings.set(Setting::kMixedInput, 0);
  Type(controller, "hello");
  assert(client.marked != "hello");
  assert(!client.panelVisible || client.panel.replacedText.empty());
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked.empty());
  assert(!HasSuffix(client.committed, "hello"));
  EscapeAll(controller, client);
  settings.remove(Setting::kMixedInput);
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
  // Closed is 英 and open 中 (#133), however often the system says so; what was being composed is sent.
  controller.setOpen(true);
  assert(!controller.englishMode());
  Type(controller, "su3");
  client.committed.clear();
  controller.setOpen(false);
  assert(controller.englishMode() && !client.committed.empty() && client.marked.empty());
  controller.setOpen(false);
  assert(controller.englishMode());
  controller.setOpen(true);
  assert(!controller.englishMode());
  // With the Shift and Caps Lock switches off, 英 stays only where the system's switch leads back.
  settings.set(Setting::kShiftToggle, 0);
  settings.set(Setting::kCapsLockToggle, 0);
  for (bool systemSwitch : {true, false}) {
    env.systemSwitch = systemSwitch;
    controller.setOpen(false);
    controller.handleKey(Press("r"));
    assert(controller.englishMode() == systemSwitch && controller.isTypingSyllable() != systemSwitch);
    EscapeAll(controller, client);
    controller.setOpen(true);
  }
  settings.remove(Setting::kShiftToggle);
  settings.set(Setting::kCapsLockToggle, 1);
  // With 英文模式 off, neither switch nor the menu's toggle leaves 中.
  settings.set(Setting::kEnglishMode, 0);
  controller.setOpen(false);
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
    // in 中. Once inside the candidate box, Left and Right move within the candidate box instead of leaving it.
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
    assert(client.panelVisible && client.panel.selection == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(client.panelVisible && !client.panel.rows.empty() && client.panel.selection == 0);
    EscapeAll(controller, client);
    // In both folded and expanded grids, Left and Right move within the candidate box without exiting.
    Type(controller, "kyou ");
    assert(client.panelVisible && client.panel.selection == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(client.panelVisible && client.panel.selection == 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
    assert(client.panelVisible && client.panel.selection == 1);
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.rows.size() > 1);
    assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && client.panel.selectedRow == 1);
    int col = client.panel.selection;
    assert(col > 0);
    assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(client.panelVisible && client.panel.selectedRow == 1 && client.panel.selection == col - 1);
    assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
    assert(client.panelVisible && client.panel.selectedRow == 1 && client.panel.selection == col);
    EscapeAll(controller, client);
    // Tab / Shift+Tab switch segments without leaving the candidate box.
    Type(controller, "kyouhaiitenkidesune ");
    assert(client.panelVisible);
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.panelVisible);
    auto firstSegmentCandidates = controller.candidates();
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.panelVisible);
    assert(controller.candidates() != firstSegmentCandidates);
    KeyEvent shiftTab = Special(ProjectKey::Key::kTab);
    shiftTab.shift = true;
    assert(controller.handleKey(shiftTab) && client.panelVisible);
    assert(controller.candidates() == firstSegmentCandidates);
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
        // Explicitly choosing one segment keeps it pinned without disabling reranking for the rest.
        auto tail = kanji.segments().back();
        assert(kanji.choose(tail, tail.text));
        assert(kanji.text() == "漢字を書く" && kanji.segments().back().chosen);
      }
      assert(context.lookup("と-う-き-ょ-う", "東京").names & 2);
      assert(context.lookup("た-な-か", "田中").names & 1);
      assert(!context.lookup("り", "苦離").known);
      Type(controller, "123-");  // its hyphen is one syllable to pick
      assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(client.marked == "123-");
      EscapeAll(controller, client);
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
    {
      // 日 alone and private, turned on in a field already there: neither the first key nor the first composition is
      // kept, though the lexicon is read only once the composition begins.
      Environment fresh = env;
      fresh.japanese.reset();
      fresh.japaneseBigram.reset();
      fresh.japaneseSentences.reset();
      fresh.typingStats.reset();
      fresh.japaneseMode = fresh.englishMode = false;
      fresh.userPhrasesPath = (TestRoot() / "private-japanese" / "phrases.txt").string();
      MemorySettings prefs;
      fresh.settings = &prefs;
      FakeClient app;
      Controller input(fresh, app);
      for (Setting on : {Setting::kJapanese, Setting::kJapanesePrivate, Setting::kTypingStats}) prefs.set(on, 1);
      prefs.set(Setting::kTraditionalChinese, 0);
      auto key = Press("k");
      key.physicalKey = 37;
      assert(input.handleKey(key) && !fresh.typingStats);
      Type(input, "anji ");
      std::string first = input.candidates()[0], picked = input.candidates()[1];
      assert(input.handleKey(Press("2")) && input.handleKey(Special(ProjectKey::Key::kReturn)) && app.committed == picked);
      prefs.set(Setting::kJapanesePrivate, 0);
      Type(input, "kanji");
      assert(app.marked == first);
      EscapeAll(input, app);
      // Turned on with the candidates already open, it still keeps nothing of that composition.
      Type(input, "kanji ");
      prefs.set(Setting::kJapanesePrivate, 1);
      assert(input.handleKey(Press("2")) && app.marked == picked && input.handleKey(Special(ProjectKey::Key::kReturn)));
      prefs.set(Setting::kJapanesePrivate, 0);
      Type(input, "kanji");
      assert(app.marked == first);
      EscapeAll(input, app);
    }
    {
      // So is it after a restart (#201), read back from choices.txt.
      std::filesystem::path folder = TestRoot() / "ControllerTest-japanese-choices";
      std::filesystem::create_directories(folder);
      auto start = [&] {
        auto started = std::make_unique<Environment>(env);
        started->userModel = ProjectKey::NewUserModel();
        started->japaneseUserModel.reset();
        started->pinyinUserModel.reset();
        started->pinyinUserChoices.reset();
        started->userChoices = std::make_shared<ProjectKey::UserChoices>();
        started->userChoicesPath = (folder / "choices.txt").string();
        started->userChoicesStamp.reset();
        started->userChoicesSaved = {};
        assert(started->userChoices->load(started->userChoicesPath));
        return started;
      };
      auto pickIn = [&](Controller& session, const std::string& keys, const std::string& word) {
        Type(session, keys + " ");
        auto at = std::find(session.candidates().begin(), session.candidates().end(), word);
        assert(at != session.candidates().end());
        session.choose(static_cast<int>(at - session.candidates().begin()));
        session.handleKey(Special(ProjectKey::Key::kReturn));
        session.deactivate();
        assert(std::exchange(client.committed, "") == word);
      };
      auto typedIn = [&](Controller& session, const std::string& keys) {
        Type(session, keys);
        session.handleKey(Special(ProjectKey::Key::kReturn));
        return std::exchange(client.committed, "");
      };
      // Private, it is not learned.
      settings.set(Setting::kJapanesePrivate, 1);
      {
        auto session = start();
        Controller first(*session, client);
        pickIn(first, "hashi", "端");
        assert(session->userChoices->empty());
      }
      settings.remove(Setting::kJapanesePrivate);
      {
        auto session = start();
        Controller first(*session, client);
        assert(typedIn(first, "hashi") == "橋");
        pickIn(first, "hashi", "端");
      }
      auto records = LearningRecords::Choices(folder);
      assert(records.size() == 1 && records[0].word == "端" && records[0].reading == "は-し" && !records[0].pinyin && !records[0].newWord);
      {
        auto session = start();
        Controller again(*session, client);
        assert(typedIn(again, "hashi") == "端" && typedIn(again, "hashiwowataru") == "端を渡る");
        assert(typedIn(again, "sonohashi") == "その橋");  // after another word, not picked there
        Type(again, "hashi ");  // Space opens its list on the word shown, which Return keeps
        assert(again.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked == "端");
        assert(typedIn(again, "") == "端");
        // Neither used nor taught where the app, 日文隱私模式 or 記住選過的字 says so.
        again.setPersonalEnabled(false);
        assert(typedIn(again, "hashi") == "橋");
        again.setPersonalEnabled(true);
        for (auto [setting, value] : {std::pair{Setting::kJapanesePrivate, 1}, std::pair{Setting::kRememberChoices, 0}}) {
          settings.set(setting, value);
          assert(typedIn(again, "hashi") == "橋");
          settings.remove(setting);
          assert(typedIn(again, "hashi") == "端");
        }
        pickIn(again, "hashi", "橋");  // the dictionary's first again
      }
      {
        auto session = start();
        Controller again(*session, client);
        assert(session->userChoices->size() == 1 && typedIn(again, "hashi") == "橋");
        // Alt+Backspace forgets a pick, here and in the file.
        pickIn(again, "hashi", "箸");
        Type(again, "hashi ");
        assert(client.marked == "箸");
        KeyEvent forget = Special(ProjectKey::Key::kBackspace);
        forget.alt = true;
        assert(again.handleKey(forget) && client.marked == "橋" && LearningRecords::Choices(folder).empty());
        EscapeAll(again, client);
        // The settings window's deletion is read by the next composition.
        pickIn(again, "hashi", "箸");
        assert(LearningRecords::ForgetChoices(folder, LearningRecords::Choices(folder)));
        assert(typedIn(again, "hashi") == "橋");
        // So is one made in the middle of a composition, whose own pick finds the file changed.
        pickIn(again, "hashi", "箸");
        Type(again, "kami");
        assert(LearningRecords::ForgetChoices(folder, LearningRecords::Choices(folder)));
        pickIn(again, "", "紙");
        assert(typedIn(again, "hashi") == "橋");
        // Forgetting in 日 leaves Zhuyin's own short-term picks.
        const std::string you = LatticeDecoder::UserKey("", "", "ㄋㄧˇ");
        session->userModel->observe(you, "妳", LatticeDecoder::Now());
        pickIn(again, "hashi", "箸");
        Type(again, "hashi ");
        assert(again.handleKey(forget) && client.marked == "橋");
        EscapeAll(again, client);
        assert(session->userModel->suggest(you, LatticeDecoder::Now()).candidate == "妳");
      }
      // After another word it comes back whatever becomes of that word: the pick can change it, and 傳統變換
      // still shows it in kana.
      for (int traditional : {0, 1}) {
        settings.set(Setting::kJapaneseTraditional, traditional);
        for (auto [keys, word] : {std::pair{"kirukami", "紙"}, {"atsuihashi", "箸"}, {"takaihashi", "箸"}}) {
          std::filesystem::remove(folder / "choices.txt");
          {
            auto session = start();
            Controller first(*session, client);
            Type(first, keys);
            assert(first.handleKey(Special(ProjectKey::Key::kDown)));
            auto listed = [&] { return std::find(first.candidates().begin(), first.candidates().end(), word); };
            for (int i = 0; i < 3 && listed() == first.candidates().end(); i++) first.handleKey(Special(ProjectKey::Key::kTab));
            auto at = listed();
            assert(at != first.candidates().end());
            first.choose(static_cast<int>(at - first.candidates().begin()));
            first.handleKey(Special(ProjectKey::Key::kReturn));
            first.deactivate();
            assert(HasSuffix(std::exchange(client.committed, ""), word));
          }
          auto session = start();
          Controller again(*session, client);
          Type(again, std::string(keys) + (traditional ? " " : ""));
          assert(HasSuffix(client.marked, word));
          EscapeAll(again, client);
        }
      }
      settings.remove(Setting::kJapaneseTraditional);
    }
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
      std::ofstream(env.userPhrasesPath) << "鍵小鍵 jian4-xiao3-jian4 @ja=こかぎ\n";
      assert(typed("kokagi") == "鍵小鍵");
      std::filesystem::remove(env.userPhrasesPath);
      assert(typed("kokagi") != "鍵小鍵");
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
    assert(client.panel.keyHint == "Tab 轉換" && client.panel.replacedText == "kitte" && Joined(client.panel.segments) == "切手");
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
    assert(client.panel.keyHint == "Tab 轉換" && client.panel.segments[0] == "hello");
    // With the hint in its own window, Shift+Tab completes the word, or sends it.
    settings.set(Setting::kProofPreview, 0);
    env.hintWindow = true;
    EscapeAll(controller, client);
    Type(controller, "hello");
    assert(client.hint && client.hint->keyHint == "Tab 轉換" && client.panel.keyHint == "Shift+Tab 補全／送出");
    env.hintWindow = false;
    settings.remove(Setting::kProofPreview);
    EscapeAll(controller, client);
    Type(controller, "hello");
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
    assert(client.panel.keyHint == "Tab 轉換" && client.panel.segments[0] == "切手");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed.empty() && client.marked == "切手" && client.indicator == "あ半");
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.committed == "切手");  // then Tab sends it
    // 日 to 中: 日 keeps the tone keys that end Zhuyin syllables, and Tab makes them 中.
    client.committed.clear();
    Type(controller, "su3cl3");
    std::string preview = client.panel.segments[0];  // 你好, or 祢 as chosen above
    assert(client.panel.keyHint == "Tab 轉換" && HasSuffix(preview, "好"));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(client.committed.empty() && client.marked == preview && client.indicator == "ㄅ半");
    EscapeAll(controller, client);
    // No offer: Zhuyin typed in 中, 日 that is a word, romaji in 英 that is English or no word.
    Type(controller, "su3");
    assert(client.panel.keyHint != "Tab 轉換" || client.panel.replacedText.empty());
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
    controller.setOpen(false);
    assert(client.indicator == "ａ半");
    // With Chinese disabled, Zhuyin keys in 英 are not offered for conversion, while Japanese romaji still is.
    client.committed.clear();
    passThrough("ji3");
    assert(!controller.willHandleTab(false) && (!client.panelVisible || client.panel.keyHint.empty()));
    assert(!controller.handleKey(Special(ProjectKey::Key::kTab)));
    client.committed.clear();
    passThrough("kittex");
    assert(!controller.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(controller.willHandleTab(false) && client.panelVisible && client.panel.keyHint == "Tab 轉換" &&
           Joined(client.panel.segments) == "切手");
    client.committed.pop_back();
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && client.marked == "切手");
    EscapeAll(controller, client);
    controller.setOpen(false);
    assert(client.indicator == "ａ半");
    controller.setOpen(true);  // back to 日, typed in last
    assert(client.indicator == "あ半");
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
  // Half-width English leaves repeated spaces to the application.
  assert(!controller.handleKey(Special(ProjectKey::Key::kSpace)));
  assert(!controller.handleKey(Special(ProjectKey::Key::kSpace)));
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
  for (char c : std::string("ji3x")) {
    assert(!controller.handleKey(Press(std::string(1, c))));
    client.committed.push_back(c);
  }
  assert(!controller.willHandleTab(false));
  // Backspace restores the hint and willHandleTab even before the host deletes the trailing character.
  assert(!controller.handleKey(Special(Key::kBackspace)));
  assert(controller.willHandleTab(false) && client.panelVisible && client.panel.keyHint == "Tab 轉換" &&
         client.panel.replacedText == "ji3");
  client.committed.pop_back();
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
  assert(!MemorySettings().flag(Setting::kKeypadPicks));  // #125: off by default, for typing numbers
  assert(!Settings::DefaultValue(Setting::kFullWidthToggle) && !Settings::DefaultValue(Setting::kShowWidthFill));  // full-width is opt-in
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
  // With KeypadPicks off, numpad 2 types "2" in the composition instead of ㄉ (#130).
  settings.set(Setting::kKeypadPicks, 0);
  Type(controller, "su3");
  before = client.committed.size();
  assert(controller.handleKey(keypad) && client.marked == picked + "2");  // the choice above is remembered
  assert(client.committed.size() == before);
  // What is around the number can be corrected, and the number itself.
  for (std::string key : {".", "5", "+", "-", "*", "/", "0"}) assert(controller.handleKey(Numpad(key)));
  Type(controller, "su3");
  assert(client.marked.starts_with(picked + "2.5+-*/0") && client.marked.size() == picked.size() * 2 + 8);
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == picked + "2.5+-*/");
  assert(controller.handleKey(Special(ProjectKey::Key::kHome)) && controller.handleKey(Special(ProjectKey::Key::kForwardDelete)));
  assert(client.marked == "2.5+-*/");
  Type(controller, "su3");
  assert(HasSuffix(client.marked, "2.5+-*/") && controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.marked.empty() && HasSuffix(client.committed, "2.5+-*/"));
  // A minus is picked as the one syllable it is, though '-' joins those of a word's reading.
  Type(controller, "su3");
  assert(controller.handleKey(Numpad("-")) && controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.marked == picked + "-");
  assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == picked);
  EscapeAll(controller, client);
  // An unfinished syllable becomes a word, as before punctuation.
  Type(controller, "su3ru");
  assert(controller.handleKey(keypad) && client.marked.starts_with(picked) && HasSuffix(client.marked, "2"));
  assert(client.marked.size() == picked.size() * 2 + 1);
  EscapeAll(controller, client);
  // Idle in Chinese mode: numpad digits and operators pass through in half-width, or type full-width.
  for (std::string key : {"0", "1", "2", "3", "5", "8", "9", "+", "-", "*", "/", "."}) {
    assert(!controller.handleKey(Numpad(key)) && client.marked.empty());
  }
  controller.toggleFullWidth();
  before = client.committed.size();
  assert(controller.handleKey(Numpad("1")) && controller.handleKey(Numpad("-")) && controller.handleKey(Numpad(".")));
  assert(client.committed.substr(before) == "１－．" && client.marked.empty());
  Type(controller, "su3");
  assert(controller.handleKey(Numpad("1")) && controller.handleKey(Numpad(".")) && HasSuffix(client.marked, "１．"));
  EscapeAll(controller, client);
  controller.toggleFullWidth();
  // With KeypadPicks on: keys outside the typing row (0, operators), or without a typing row, type themselves.
  settings.set(Setting::kKeypadPicks, 1);
  Type(controller, "su3");
  before = client.committed.size();
  assert(controller.handleKey(Numpad("0")) && client.marked == picked + "0");
  EscapeAll(controller, client);
  Type(controller, "su3");
  assert(controller.handleKey(Special(ProjectKey::Key::kLeft)));
  assert(controller.handleKey(Numpad("2")) && client.marked.starts_with("2") && client.marked.size() == picked.size() + 1);
  EscapeAll(controller, client);
  // While choosing, numpad 0 leaves choosing and types "0" instead of ㄢ.
  Type(controller, "su3");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  assert(controller.handleKey(Numpad("0")) && client.marked == picked + "0");
  EscapeAll(controller, client);
  assert(client.committed.size() == before);
  // When the app types unhandled keys (macOS / Linux), a keypad key that stays out of the composition commits it
  // and returns false so the app types it.
  env.appTypesUnhandledKeys = true;
  Type(controller, "su3");
  before = client.committed.size();
  assert(!controller.handleKey(Numpad("=")) && client.marked.empty());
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
  assert(client.marked == "你ㄏㄠ" && client.panel.showsProof && client.panel.keyHint == "Tab 送出");
  assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && HasSuffix(client.committed, "你好") && client.marked.empty());
  // While Tab offers English, in a window of its own, Shift+Tab sends the sentence.
  env.hintWindow = true;
  Type(controller, "ja");
  assert(client.hint && client.panel.keyHint == "Shift+Tab 送出");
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
    // Non-YYYY-MM-DD folders (e.g., from an old install matching a bad tag) must be ignored even if they sort higher.
    release(downloaded / "v2-2026-12-28", "v2-2026-12-28", true);
    assert(ModelsDirectory(bundled, downloaded) == downloaded / "2026-02-01");
    assert(NewestDownload(downloaded) == downloaded / "2026-02-01");
    assert(NewestDownload(root / "none").empty());
    // The retired advanced model folder beside downloaded models is removed automatically.
    fs::create_directories(root / "advanced" / "2026-01-01");
    std::ofstream(root / "advanced" / "2026-01-01" / "advanced.gguf") << "retired";
    assert(UseNewestModels(env, bundled.string(), downloaded.string()));
    assert(!fs::exists(root / "advanced"));
    assert(env.lm != before && env.models == loads + 1);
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
  // changes, including when switching back to Zhuyin.
  std::ofstream(env.userPhrasesPath) << "鍵小 xiao-jian\n";
  settings.set(Setting::kKeyboardLayout, 5);
  for (const char* keys : {"xiaojian ", "xiao2jian3 "}) {
    size_t typedBefore = client.committed.size();
    Type(controller, keys);
    assert(client.committed.substr(typedBefore) == "鍵小");
  }
  settings.set(Setting::kKeyboardLayout, 0);
  Type(controller, "vul3ru04");
  assert(client.marked == "鍵小");
  EscapeAll(controller, client);
  std::filesystem::remove(env.userPhrasesPath);

  {
    std::ofstream(env.userPhrasesPath) << "東京 dong1-jing1 @key=tokyo\n";
    auto lookup = Shifted(":");
    lookup.control = true;
    for (auto keys : {"dwyrf", "dwyf", "tokyo"}) {
      assert(controller.handleKey(lookup) && controller.isComposing());
      Type(controller, keys);
      assert(Contains(client.marked, "東京"));
      auto before = client.committed.size();
      assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(client.committed.substr(before) == "東京" && !controller.isComposing());
    }
    assert(controller.handleKey(lookup));
    Type(controller, "dw");
    assert(controller.handleKey(Special(ProjectKey::Key::kEscape)) && client.marked.empty());
    // #182: pressed again with nothing looked up, the shortcut types ： with Ctrl's punctuation, and is the app's without.
    int punctuation = settings.get(Setting::kControlPunctuation);
    for (const char* mark : {":", ";"}) {  // the character with Shift applied, or not (US ; key is physical 39)
      lookup.characters = mark;
      lookup.physicalKey = mark[0] == ';' ? 39 : 0;
      settings.set(Setting::kControlPunctuation, 0);
      auto before = client.committed.size();
      assert(controller.handleKey(lookup) && controller.isComposing());
      assert(!controller.handleKey(lookup) && !controller.isComposing() && client.marked.empty());
      assert(client.committed.size() == before);
    }
    lookup.characters = ":";
    lookup.physicalKey = 0;
    settings.set(Setting::kControlPunctuation, 1);
    for (int i = 0; i < 2; i++) {  // and the lookup opens again after it
      auto before = client.committed.size();
      assert(controller.handleKey(lookup) && Contains(client.marked, "詞庫"));
      assert(controller.handleKey(lookup) && !Contains(client.marked, "詞庫"));
      if (controller.isComposing()) assert(controller.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(client.committed.substr(before) == "：" && client.marked.empty());
    }
    assert(controller.handleKey(lookup));
    Type(controller, "dw");
    auto typed = client.committed.size();
    assert(!controller.handleKey(lookup) && !controller.isComposing() && client.committed.size() == typed);
    std::filesystem::remove(env.userPhrasesPath);  // with no phrases, the first press types it
    typed = client.committed.size();
    assert(controller.handleKey(lookup) && !controller.isComposing() && client.committed.substr(typed) == "：");
    settings.set(Setting::kControlPunctuation, 0);
    typed = client.committed.size();
    assert(!controller.handleKey(lookup) && !controller.isComposing() && client.committed.size() == typed);
    settings.set(Setting::kControlPunctuation, punctuation);
    std::ofstream(env.userPhrasesPath) << "東京 dong1-jing1 @key=city\n京都 jing1-du1 @key=city\n";
    assert(controller.handleKey(lookup));
    Type(controller, "city");
    assert(controller.willHandleTab(false));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && Contains(client.marked, "京都"));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)) && Contains(client.marked, "東京  1/2"));
    assert(controller.handleKey(Special(ProjectKey::Key::kTab)));
    assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(controller.handleKey(Special(ProjectKey::Key::kSpace)) && controller.isComposing());
    assert(controller.handleKey(Shifted("Y")) && Contains(client.marked, "東京  1/2"));
    controller.setPersonalEnabled(false);
    assert(!controller.isComposing() && client.marked.empty());
    controller.setPersonalEnabled(true);
    std::filesystem::remove(env.userPhrasesPath);
  }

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
  settings.set(Setting::kShowWidthFill, 1);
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
  settings.set(Setting::kFullWidthToggle, 1);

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
    assert(client.panel.keyHint == "Enter 加入自訂詞");
    // Shrink back to anchor -> selection clears and proof row hides.
    assert(controller.handleKey(shiftRight) && controller.handleKey(shiftRight));
    assert(client.activeLength == 0 && !client.panelVisible);
    // Shift+Right from start selects rightward with the same highlight and Enter keycap.
    assert(controller.handleKey(Special(ProjectKey::Key::kHome)));
    assert(controller.handleKey(shiftRight) && controller.handleKey(shiftRight));
    assert(client.activeLength == 2 && client.panelVisible && client.panel.showsProof);
    assert(client.panel.activeSegment == 0 && client.panel.segments[0] == "我小" && client.panel.keyHint == "Enter 加入自訂詞");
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
  // 許氏's dash is picked as the one syllable it is, though '-' joins those of a word's reading.
  settings.set(Setting::kKeyboardLayout, 2);
  Type(controller, "nef-");
  const std::string dashed = client.marked;
  assert(HasSuffix(dashed, "─"));
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)) && controller.handleKey(Special(ProjectKey::Key::kReturn)));
  assert(client.marked == dashed);
  EscapeAll(controller, client);
  settings.remove(Setting::kKeyboardLayout);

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
  // #110: an English dictionary match can also be a whole abbreviated Pinyin word.
  {
    MemorySettings prefs;
    prefs.set(Setting::kKeyboardLayout, 5);
    prefs.set(Setting::kAbbreviated, 1);
    prefs.set(Setting::kMixedInput, 1);
    prefs.set(Setting::kTypingCandidates, 1);
    prefs.set(Setting::kRememberChoices, 1);
    prefs.set(Setting::kProofPreview, 0);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.userChoices = std::make_shared<UserChoices>();
    local.isEnglish = [](const std::string& word) {
      return word == "the" || word == "not" || word == "shed" || word == "want" ||
             word == "send" || word == "help" || word == "left" || word == "desk";
    };
    FakeClient app;
    Controller input(local, app);
    auto press = [&](ProjectKey::Key key) { assert(input.handleKey(Special(key))); };
    for (auto keys : {"the", "not", "send", "help", "left", "desk"}) {
      Type(input, keys);
      assert(app.panel.rows.front().front() == keys);
      EscapeAll(input, app);
    }
    Type(input, "want");
    assert(app.panel.rows.front().at(1) == "want");
    EscapeAll(input, app);

    const auto shedHint = local.shiftTabKeycap + " 送出　" + local.tabKeycap + " shed";
    prefs.set(Setting::kTypingCandidates, 0);
    Type(input, "shed");
    assert(app.panel.rows.empty() && app.panel.keyHint == shedHint);
    EscapeAll(input, app);
    prefs.set(Setting::kTypingCandidates, 1);
    Type(input, "shed");
    assert(app.panel.rows.front().front() == "設定");
    assert(app.panel.rows.front().at(1) == "shed");
    assert(app.panel.keyHint == shedHint);
    press(ProjectKey::Key::kSpace);
    assert(app.committed == "設定");
    app.committed.clear();

    Type(input, "shed");
    assert(input.handleKey(shiftTab) && app.committed == "設定");
    app.committed.clear();

    const auto version = local.userChoices->version();
    prefs.set(Setting::kEnglishMode, 1);
    for (int switches : {0, 1}) {
      prefs.set(Setting::kTabSwitchesMode, switches);
      Type(input, "shed");
      press(ProjectKey::Key::kTab);
      assert(app.committed == "shed" && local.englishMode == (switches != 0));
      assert(local.userChoices->version() == version);
      local.englishMode = false;
      app.committed.clear();
    }
    Type(input, "shed");
    assert(app.panel.rows.front().front() == "設定");
    press(ProjectKey::Key::kDown);
    press(ProjectKey::Key::kRight);
    press(ProjectKey::Key::kSpace);
    assert(app.committed == "shed");
    app.committed.clear();
    Type(input, "shed");
    assert(app.panel.rows.front().front() == "shed");
    press(ProjectKey::Key::kDown);
    press(ProjectKey::Key::kRight);
    press(ProjectKey::Key::kSpace);
    press(ProjectKey::Key::kSpace);  // Commit the chosen Chinese word.
    assert(app.committed == "設定");
    Type(input, "shed");
    assert(app.panel.rows.front().front() == "設定");
  }
  // A deferred model can split 設定 into 社 + 的, restoring the English default.
  {
    const auto path = (TestRoot() / "ControllerTest-shed.bin").string();
    WriteSentenceModel(path, {"設", "定", "的", "大", "到", "得", "地", "多", "都", "是", "社", "射", "捨"}, "社");
    auto model = std::make_shared<ProjectKey::SentenceModel>();
    assert(model->load(path));
    MemorySettings prefs;
    prefs.set(Setting::kKeyboardLayout, 5);
    prefs.set(Setting::kAbbreviated, 1);
    prefs.set(Setting::kMixedInput, 1);
    prefs.set(Setting::kTypingCandidates, 1);
    prefs.set(Setting::kProofPreview, 0);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.sentences = model;
    local.isEnglish = [](const std::string& word) { return word == "shed"; };
    FakeClient app;
    Controller input(local, app);
    input.setDeferredRerank(true);
    Type(input, "shed");
    assert(app.panel.rows.front().front() == "設定");
    input.refine();
    assert(app.panel.rows.front().front() == "shed" && app.panel.keyHint == local.tabKeycap + " 送出");
    assert(input.handleKey(Special(ProjectKey::Key::kSpace)) && app.committed == "shed");
  }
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

    // Multi-word English with soft space, a single editable separator, and wide offers.
    typeMixed("hello world");
    assert(app.marked == "hello world");
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "hello world");
    app.committed.clear();

    typeMixed("hello ");
    assert(app.marked == "hello " && input.isComposing());
    press(ProjectKey::Key::kSpace);
    assert(app.marked == "hello " && !app.panel.expanded);
    press(ProjectKey::Key::kBackspace);
    assert(app.marked == "hello");
    press(ProjectKey::Key::kSpace);
    press(ProjectKey::Key::kReturn);
    assert(app.committed == "hello ");
    app.committed.clear();

    typeMixed("hello");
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
    assert(app.marked == "hello ");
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
    press(ProjectKey::Key::kHome);
    press(ProjectKey::Key::kSpace);
    auto repairMixed = Special(ProjectKey::Key::kReturn);
    repairMixed.shift = true;
    assert(input.handleKey(repairMixed));
    assert(app.panel.activeSegment == 0 && app.panel.segments.back() == "GitHub");
    assert(app.marked == "我GitHub");
    press(ProjectKey::Key::kEscape);
    press(ProjectKey::Key::kEscape);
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
  // #103: unknown runs of initials keep their original spelling.
  {
    MemorySettings prefs;
    prefs.set(Setting::kTabSwitchesMode, 0);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.isEnglish = [](const std::string&) { return false; };
    FakeClient app;
    Controller input(local, app);
    for (const auto& keys : std::vector<std::string>{"ythn", "ythnb", "asdfgh", std::string(33, 'y')}) {
      Type(input, keys);
      assert(app.marked == keys);
      assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(app.committed == keys);
      app.committed.clear();
    }
    Type(input, "ythn su3");
    assert(app.marked == "ythn 你");
    EscapeAll(input, app);
    Type(input, "qwer7");
    assert(app.marked.starts_with("qwer"));
    EscapeAll(input, app);
    for (auto [keys, marked] : std::vector<std::pair<std::string, std::string>>{
             {"yt", "ㄔ"}, {"yth", "ㄘ"}, {"ythnb", "ythnb"}}) {
      app.committed.clear();
      Type(input, keys);
      assert(app.marked == marked);
      assert(input.handleKey(Special(ProjectKey::Key::kTab)));
      assert(app.committed == keys && app.marked.empty());
    }

    for (auto setting : {Setting::kMixedInput, Setting::kAbbreviated, Setting::kOmitTones}) {
      prefs.set(setting, setting == Setting::kAbbreviated || setting == Setting::kOmitTones);
      FakeClient other;
      Controller guarded(local, other);
      Type(guarded, "ythnb");
      // Compare with the same mode without inline English.
      MemorySettings baseline = prefs;
      baseline.set(Setting::kMixedInput, 0);
      Environment reference;
      reference.settings = &baseline;
      reference.lm = env.lm;
      FakeClient expected;
      Controller plain(reference, expected);
      Type(plain, "ythnb");
      assert(!other.marked.empty() && other.marked == expected.marked && other.marked != "ythnb");
      prefs.remove(setting);
    }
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
        type("ji3m/4githubd9 z8 5k4ek7t/6g4");
        assert(input.handleReviewableCommit(Special(ProjectKey::Key::kReturn)));
        assert(app.committed.starts_with("我用 GitHub 開發這個"));
        auto review = Special(ProjectKey::Key::kBackspace);
        review.shift = true;
        std::string corrected;
        assert(input.reviewKey(review, corrected));
        assert(input.reviewKey(Special(ProjectKey::Key::kReturn), corrected));
        assert(corrected.starts_with("我用 GitHub 開發這個") && corrected != app.committed);
        input.finishReview(false);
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
        // #115: switch with a live composition or after Enter. Only space the first letter.
        for (bool enter : {false, true}) {
          input.reset();
          app.committed.clear();
          type("ji3");
          if (enter) assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
          input.toggleMode();
          type(enter ? "coWoS" : "CoWoS");
          input.toggleMode();
          type("ji3");
          assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
          assert(app.committed == (enter ? "我 coWoS 我" : "我 CoWoS 我"));
        }
        {
          struct BlindClient : FakeClient {
            std::string textBeforeCaret() override { return {}; }
            bool knowsTextBeforeCaret() const override { return false; }
          } blind;
          Controller terminal(local, blind);
          Type(terminal, "ji3");
          terminal.toggleMode();
          for (char c : std::string("ssh")) {
            assert(!terminal.handleKey(Press(std::string(1, c))));
            blind.committed += c;
          }
          terminal.toggleMode();
          Type(terminal, "ji3");
          assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)));
          assert(blind.committed == "我 ssh 我");
          // #125: digits that type themselves in Chinese are spaced on both sides too, whether the app types the
          // first one or the engine does; Backspace takes the boundary back.
          auto typeAs = [&](const std::string& keys, bool numpad) {
            for (char c : keys) {
              KeyEvent event = Press(std::string(1, c));
              event.numpad = numpad;
              if (!terminal.handleKey(event)) blind.committed += c;
            }
          };
          prefs.set(Setting::kReturnAction, 1);  // Enter sends Pinyin converted, not its letters
          for (bool appTypes : {false, true}) {
            local.appTypesUnhandledKeys = appTypes;
            for (int layout : {0, 5}) {  // 大千, 漢語拼音, whose digit row types itself as well
              prefs.set(Setting::kKeyboardLayout, layout);
              const std::string han = layout ? "wo3" : "ji3";
              for (bool numpad : {true, false}) {
                if (!numpad && !layout) continue;  // Zhuyin keys
                terminal.reset();
                blind.committed.clear();
                typeAs(han, false);
                typeAs("101", numpad);
                typeAs(han, false);
                assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)));
                assert(blind.committed == "我 101 我");
              }
            }
            prefs.remove(Setting::kKeyboardLayout);
            terminal.reset();
            blind.committed.clear();
            typeAs("1", true);
            assert(!terminal.handleKey(Special(ProjectKey::Key::kBackspace)));
            blind.committed.clear();
            typeAs("ji3", false);
            assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)) && blind.committed == "我");
            // An unfinished syllable that sends nothing leaves the boundary for the text after it.
            terminal.reset();
            blind.committed.clear();
            prefs.set(Setting::kMixedInput, 0);  // where it would send the letter
            typeAs("1", true);
            typeAs("e", false);
            terminal.toggleMode();
            terminal.toggleMode();
            prefs.remove(Setting::kMixedInput);
            typeAs("ji3", false);
            assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)) && blind.committed == "1 我");
            // A dead key takes it back too, as the app puts its mark between.
            terminal.reset();
            typeAs("1", true);
            KeyEvent dead = Press("'");
            dead.dead = true;
            assert(!terminal.handleKey(dead));
            blind.committed.clear();
            typeAs("ji3", false);
            assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)) && blind.committed == "我");
            // #189: nor does it follow the user into another field, which Windows tells with showMode() alone.
            terminal.reset();
            typeAs("1", true);
            terminal.showMode();
            blind.committed.clear();
            typeAs("ji3", false);
            assert(terminal.handleKey(Special(ProjectKey::Key::kReturn)) && blind.committed == "我");
          }
          local.appTypesUnhandledKeys = false;
          prefs.remove(Setting::kReturnAction);
        }
        for (std::string address : {"https://example.com", "hi+test@example.com"}) {
          input.reset();
          app.committed.clear();
          type("ji3");
          input.toggleMode();
          type(address);
          input.toggleMode();
          assert(app.committed == "我" + address);
        }
        input.reset();
        app.committed.clear();
        type("u06ru.4ai");
        assert(input.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(app.committed == "研究 AI");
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
  // 簡拼: with a syllable still open, only a rerank in the background reads the sentence, and Enter sends it as shown.
  {
    std::string sentencePath = (TestRoot() / "ControllerTest-sentence-open.bin").string();
    WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, "自");
    auto favoring = std::make_shared<ProjectKey::SentenceModel>();
    assert(favoring->load(sentencePath));
    MemorySettings localSettings;
    localSettings.set(Setting::kAbbreviated, 1);
    for (bool inBackground : {false, true}) {
      for (bool delivered : {false, true}) {
        Environment local;
        local.settings = &localSettings;
        local.lm = env.lm;
        local.sentences = favoring;
        if (inBackground) local.refines->setPost([] {});
        FakeClient localClient;
        Controller localCtrl(local, localClient);
        localCtrl.setDeferredRerank(true);
        Type(localCtrl, "c.4vm03y4c");
        assert(localClient.marked == "候選字ㄏ");
        assert(localCtrl.refinePending() == inBackground);
        if (delivered) {
          localCtrl.refine();
          local.refines->waitIdle();
          local.refines->deliver();
          assert(localClient.marked == (inBackground ? "候選自ㄏ" : "候選字ㄏ"));
        }
        assert(localCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(localClient.committed == (inBackground ? "候選自ㄏ" : "候選字ㄏ"));
      }
    }
  }
  // Down and Right at the end list the word the rerank leaves there, though pressed before it is done.
  {
    std::string sentencePath = (TestRoot() / "ControllerTest-sentence-list.bin").string();
    WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, "自");
    auto favoring = std::make_shared<ProjectKey::SentenceModel>();
    assert(favoring->load(sentencePath));
    MemorySettings localSettings;
    for (ProjectKey::Key key : {ProjectKey::Key::kDown, ProjectKey::Key::kRight}) {
      Environment local;
      local.settings = &localSettings;
      local.lm = env.lm;
      local.sentences = favoring;
      local.refines->setPost([] {});
      FakeClient localClient;
      Controller localCtrl(local, localClient);
      localCtrl.setDeferredRerank(true);
      Type(localCtrl, "c.4vm03y4");
      assert(localCtrl.handleKey(Special(key)));
      assert(localClient.marked == "候選自" && localClient.panel.rows[0][0] == "自");
    }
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
      background.refines->waitIdle();
      assert(!first.pollRefine() && secondClient.marked == "候選字");
      assert(!second.pollRefine() && secondClient.marked == "候選自");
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

    const auto emptyJob = background.refines->submit([](const CancelToken&) { return RefineCoordinator::Apply{}; }, {});
    background.refines->waitIdle();
    assert(!background.refines->current(emptyJob));

    // A cached prefix is not a completed rerank. The next key may still cancel
    // the rest, and an old notification cannot deliver a different generation.
    std::promise<void> cached, resume;
    bool delivered = false;
    auto ticket = background.refines->submit([&](const CancelToken& token) {
      assert(token.checkpoint);
      token.checkpoint(token.owner, token.generation);
      cached.set_value();
      assert(resume.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
      return RefineCoordinator::Apply([] { return true; });
    }, [&](RefineCoordinator::Apply) { delivered = true; }, true);
    cached.get_future().wait();
    background.refines->waitForPrefix(ticket);
    background.refines->deliver();
    assert(!delivered && background.refines->current(ticket));
    background.refines->drop(ticket);
    resume.set_value();
    settle();
    assert(!delivered);

    // Windows experiment: a worker still busy past the deadline cannot change the committed word.
    localSettings.set(Setting::kRememberChoices, 0);
    FakeClient strictClient;
    Controller strict(background, strictClient, false);
    strict.setDeferredRerank(true);
    strict.requireSettledRefine();
    Type(strict, "c.4vm03y4");
    assert(strictClient.marked == "候選字");
    std::promise<void> busy;
    background.refines->submit([&](const CancelToken&) {
      busy.set_value();
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      return RefineCoordinator::Apply{};
    }, {});
    busy.get_future().wait();
    assert(strict.handleKey(Special(ProjectKey::Key::kReturn)));
    settle();
    assert(strictClient.committed == "候選自" && strictClient.marked.empty());
    Type(strict, "c.4vm03y4");
    strict.refine();
    strict.refine(/*synchronous=*/true);
    assert(!strict.pollRefine() && strictClient.marked == "候選自");

    // Neither a non-ASCII literal (e.g. ü) nor another connection's synchronous fallback may block on an unrelated job.
    FakeClient nonBlockClient;
    Controller nonBlock(background, nonBlockClient, false);
    nonBlock.setDeferredRerank(true);
    nonBlock.requireSettledRefine(/*incremental=*/true);
    Type(nonBlock, "c.4vm03y4");
    assert(nonBlockClient.marked == "候選字");
    std::promise<void> otherStarted, otherRelease;
    int otherOwner = 0;
    auto otherTicket = background.refines->submit(
        [&](const CancelToken&) {
          otherStarted.set_value();
          assert(otherRelease.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
          return RefineCoordinator::Apply{};
        },
        {}, false, &otherOwner);
    otherStarted.get_future().wait();
    // Synchronous fallback on `nonBlock` does not wait for `otherOwner`'s running job or cancel it.
    nonBlock.refine(/*synchronous=*/true);
    assert(nonBlockClient.marked == "候選自" && background.refines->current(otherTicket));
    // Non-ASCII character inserts directly into the composition without settling on the blocked worker.
    KeyEvent umlaut;
    umlaut.key = ProjectKey::Key::kCharacter;
    umlaut.characters = "ü";
    assert(nonBlock.handleKey(umlaut));
    assert(nonBlockClient.marked == "候選自ü" && nonBlock.refinePending() && background.refines->current(otherTicket));
    otherRelease.set_value();
    settle();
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
  // A key with one mark types it with nothing to choose (#249): alone it is sent, as the mark's own key sends it, ...
  for (const auto& [key, mark] : std::map<std::string, std::string>{
           {",", "，"}, {".", "。"}, {";", "；"}, {":", "："}, {"?", "？"}, {"/", "／"}, {"'", "、"}, {"=", "＝"}, {"\\", "＼"}}) {
    const size_t start = client.committed.size();
    Type(controller, "`" + key);
    assert(client.committed.substr(start) == mark && client.marked.empty() && !client.panelVisible);
    // ... and in a sentence it stays for the typing after it, for one Return to send.
    Type(controller, "ji3`" + key);
    assert(client.marked == "我" + mark);
    Type(controller, "ji3");
    assert(client.marked == "我" + mark + "我");
    assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && client.committed.substr(start) == mark + "我" + mark + "我");
    Type(controller, "ji3`" + key);
    assert(controller.handleKey(Special(ProjectKey::Key::kBackspace)) && client.marked == "我");
    EscapeAll(controller, client);
  }
  // Typing on from a key's list keeps the highlighted mark; Escape still takes the list out.
  Type(controller, "ji3`!");
  assert(controller.candidates().size() > 1);
  Type(controller, "ji3");
  assert(client.marked == "我！我");
  EscapeAll(controller, client);
  Type(controller, "ji3`!");
  assert(controller.handleKey(Special(ProjectKey::Key::kRight)));
  Type(controller, "`,");
  assert(client.marked == "我１，");
  EscapeAll(controller, client);
  // Escape and keys that type nothing (F6, a control character, macOS' F1) take the list out, on screen too.
  for (const KeyEvent& key : {Special(ProjectKey::Key::kEscape), Special(ProjectKey::Key::kF6), Press("\x05"), Press("\xef\x9c\x84")}) {
    for (const std::string list : {"`", "`!"}) {
      Type(controller, "ji3" + list);
      assert(controller.handleKey(key) && client.marked == "我");
      EscapeAll(controller, client);
      Type(controller, list);
      controller.handleKey(key);
      assert(client.marked.empty() && !client.panelVisible && !controller.isComposing());
    }
  }
  // So does a character with no marks that the app types itself.
  Type(controller, "`");
  assert(!controller.handleKey(Press("é")) && client.marked.empty() && !client.panelVisible);
  // 單字 and 拼音 send the mark as they send their own, so the word typed on starts anew.
  for (auto [setting, value] : {std::pair{Setting::kBoBan, 1}, std::pair{Setting::kKeyboardLayout, 5}}) {
    settings.set(setting, value);
    const size_t start = client.committed.size();
    Type(controller, "`,`!");
    assert(client.committed.substr(start) == "，" && client.marked == "！");
    Type(controller, "s");
    assert(client.committed.substr(start) == "，！" && !client.marked.empty() && !Contains(client.marked, "！"));
    EscapeAll(controller, client);
    settings.remove(setting);
  }
  // What the app types while the mark is sent is not sent with it, and the key goes on from there: 單字 sends 我 for
  // it, and a phrase lookup opened then (typed: "") takes it.
  const std::string phrases249 = TestRoot().string() + "/ControllerTest-249-phrases.txt";
  std::ofstream(phrases249) << "東京 dong1-jing1 @key=tokyo\n";
  struct Reentry249 {
    Setting setting;
    int value;
    std::string typed, key, committed, marked;
  };
  for (const auto& test : {Reentry249{Setting::kBoBan, 1, "ji3", "j", "！我", "ㄨ"},
                           Reentry249{Setting::kKeyboardLayout, 5, "wo3", "s", "！", "wo3 s"},
                           Reentry249{Setting::kKeyboardLayout, 5, "", "t", "！", "詞庫 t"}}) {
    struct ReentrantClient : FakeClient {
      Controller* controller = nullptr;
      std::string typed;
      void insertText(const std::string& text) override {
        FakeClient::insertText(text);
        Controller* once = std::exchange(controller, nullptr);
        if (!once) return;
        Type(*once, typed);
        if (!typed.empty()) return;
        KeyEvent lookup = Shifted(":");
        lookup.control = true;
        assert(once->handleKey(lookup));
      }
    } host;
    host.typed = test.typed;
    MemorySettings prefs;
    prefs.set(test.setting, test.value);
    Environment local = env;
    local.settings = &prefs;
    local.userPhrasesPath = phrases249;
    Controller input(local, host);
    Type(input, "`!");
    host.controller = &input;
    assert(input.handleKey(Press(test.key)));
    assert(host.committed == test.committed && host.marked == test.marked);
  }
  std::filesystem::remove(phrases249);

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
  Type(controller, "ji3~~");
  assert(client.marked == "我～～" && (!controller.panel() || controller.panel()->segments.empty() || controller.panel()->segments[0] != "Emoji"));
  KeyEvent emojiKey = Press(";");
  emojiKey.control = emojiKey.emojiList = true;  // a key of the platform's own for them, Ctrl+;: the groups alone, typing nothing
  assert(controller.handleKey(emojiKey) && controller.panel()->segments[0] == "Emoji" && client.marked == "我～～");
  assert((controller.candidates() == std::vector<std::string>{"表情", "動物"}));
  assert(controller.handleKey(Press("2")) && controller.handleKey(Special(ProjectKey::Key::kEscape)));  // back to them
  assert((controller.candidates() == std::vector<std::string>{"表情", "動物"}) && controller.panel()->selection == 1);
  assert(controller.handleKey(Press("2")) && controller.handleKey(Press("1")) && client.marked == "我～～🐶");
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

  // Enter commits 輸入 and nothing follows.
  Type(controller, "gj bj4");
  assert(client.marked == "輸入");
  assert(controller.handleKey(Special(ProjectKey::Key::kReturn)) && !client.panelVisible);
  // A touch screen's pick, as on iOS (candidates for the word before the cursor), sends the
  // sentence with the word picked.
  settings.set(Setting::kCandidatePosition, 1);
  before = client.committed.size();
  Type(controller, "gj bj4");
  assert(controller.handleKey(Special(ProjectKey::Key::kDown)));
  const auto pickedAt = std::find(controller.candidates().begin(), controller.candidates().end(), "輸入");
  assert(pickedAt != controller.candidates().end());
  controller.chooseAndCommit(static_cast<int>(pickedAt - controller.candidates().begin()));
  assert(client.committed.substr(before) == "輸入" && client.marked.empty());
  assert(!client.panelVisible);
  settings.remove(Setting::kCandidatePosition);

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
    // Expanded Apple/brand, tech/AI, acronym, and modern everyday vocabulary.
    assert(ProjectKey::MixedWords::ResolveEnglish("mac", 0, mw.get(), isEng) == "Mac");
    assert(ProjectKey::MixedWords::ResolveEnglish("airdrop", 0, mw.get(), isEng) == "AirDrop");
    assert(ProjectKey::MixedWords::ResolveEnglish("aws", 0, mw.get(), isEng) == "AWS");
    assert(ProjectKey::MixedWords::ResolveEnglish("k8s", 0, mw.get(), isEng) == "K8s");
    assert(ProjectKey::MixedWords::ResolveEnglish("notebooklm", 0, mw.get(), isEng) == "NotebookLM");
    assert(ProjectKey::MixedWords::ResolveEnglish("ps5", 0, mw.get(), isEng) == "PS5");
    assert(ProjectKey::MixedWords::ResolveEnglish("monorepo", 0, mw.get(), isEng) == "monorepo");
    assert(ProjectKey::MixedWords::ResolveEnglish("worktree", 0, mw.get(), isEng) == "worktree");
    assert(ProjectKey::MixedWords::ResolveEnglish("matcha", 0, mw.get(), isEng) == "matcha");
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
    assert(typeAndReturn("mac") == "Mac");
    assert(typeAndReturn("ji3m/4mac") == "我用Mac");
    assert(typeAndReturn("airdrop") == "AirDrop");
    assert(typeAndReturn("aws") == "AWS");
    assert(typeAndReturn("monorepo") == "monorepo");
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
    assert(typeAndReturn("bearer ") == "bearer ");
    assert(typeAndReturn("stop ") == "stop ");
    assert(typeAndReturn("ke7") == "個");
    assert(typeAndReturn("k27") == "的");
    // Numbers keep every digit and point, alone and before Zhuyin.
    for (const char* number : {"2026", "3.14", "192.168.1.104", "2026.12.22", "0912345678", "1234567890", "10", "20", "50", "11",
                               "100", "106", "0.5", "2048", "1984", "2004", "20400", "3365"}) {
      assert(typeAndReturn(number) == number);
    }
    assert(typeAndReturn("2026su06") == "2026年");
    assert(typeAndReturn("2048su06") == "2048年");
    assert(typeAndReturn("fm42026su06") == "去2026年");
    assert(typeAndReturn("y940800") == "在0800");
    assert(typeAndReturn("20ek7") == "20個");
    assert(typeAndReturn("20452k7") == "2045的");
    assert(typeAndReturn("28630j04") == "達30萬");
    assert(typeAndReturn("25j04") == "25萬");
    assert(typeAndReturn("125j04") == "125萬");  // not 12賺
    assert(typeAndReturn("122u032k7") == "12點的");  // not 122演的
    assert(typeAndReturn("1252u032k7") == "125點的");
    assert(typeAndReturn("122u032l4") == "12點到");
    assert(typeAndReturn("windows 11") == "Windows 11");
    assert(typeAndReturn("2026 su06") == "2026 年");
    Type(engCtrl, "20%");
    assert(engClient.marked == "20％");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    // Words digits spell with their tones stay Zhuyin.
    assert(typeAndReturn("284") == "大");
    assert(typeAndReturn("204") == "但");
    assert(typeAndReturn("2842026su06") == "大2026年");
    assert(typeAndReturn("824") == "大");
    assert(typeAndReturn("924014") == "代辦");
    assert(typeAndReturn("82 ") == "搭");
    assert(typeAndReturn("22k7") == "的");  // ㄉ twice, not 22哦
    assert(typeAndReturn("g;45.2k7") == "上週的");  // 5. is no number
    // Digits a mistyped syllable left are Zhuyin still.
    Type(engCtrl, "106");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    Type(engCtrl, "4");
    assert(engClient.marked == "辦");
    engCtrl.reset();
    // Digits are edited one at a time, and stay digits.
    Type(engCtrl, "2026");
    for (const char* remaining : {"202", "20"}) {
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(engClient.marked == remaining);
    }
    Type(engCtrl, "35");
    assert(engClient.marked == "2035");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
    Type(engCtrl, "4");
    assert(engClient.marked == "20435");
    Type(engCtrl, "s");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(engClient.marked == "20435");  // not 但35
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    engCtrl.reset();
    Type(engCtrl, "2046");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kForwardDelete)));
    Type(engCtrl, "su3");
    assert(engClient.marked == "204你");  // not 但你
    engCtrl.reset();
    Type(engCtrl, "2084");
    for (int i = 0; i < 2; i++) assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kEnd)));
    Type(engCtrl, "su3");
    assert(engClient.marked == "284你");  // the digits after the cursor are kept too, not 大你
    engCtrl.reset();
    Type(engCtrl, "2846");
    for (int i = 0; i < 3; i++) assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
    Type(engCtrl, "su3");
    assert(engClient.marked == "2你846");  // a lone digit before the cursor is not taken back
    engCtrl.reset();
    for (auto key : {ProjectKey::Key::kLeft, ProjectKey::Key::kHome}) {
      Type(engCtrl, "20");
      assert(engCtrl.handleKey(Special(key)));
      Type(engCtrl, "su3");
      assert(engClient.marked == (key == ProjectKey::Key::kLeft ? "2你0" : "你20"));  // an arrow ends the number
      engCtrl.reset();
    }
    Type(engCtrl, "2026");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kHome)));
    Type(engCtrl, "1");
    engClient.committed.clear();
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(engClient.committed == "12026");  // a digit before a number is part of it
    Type(engCtrl, "8100");
    for (int i = 0; i < 2; i++) assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    engCtrl.handleKey(Special(ProjectKey::Key::kSpace));
    assert(engClient.marked.starts_with("81"));  // not 八, as the user edited it
    engCtrl.reset();
    Type(engCtrl, "106");
    engCtrl.handleKey(Special(ProjectKey::Key::kForwardDelete));  // nothing to delete, nothing kept
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    Type(engCtrl, "4");
    assert(engClient.marked.size() == 3 && Contains("辦半伴扮瓣絆", engClient.marked));
    engCtrl.reset();
    for (const char* number : {"5678", "54900", "8431", "87654321"}) assert(typeAndReturn(number) == number);  // not 值78
    assert(Contains(typeAndReturn("vup gjo356000m06"), "56000"));
    assert(typeAndReturn("fu/3283020") == "請打020");
    assert(typeAndReturn("10..5").starts_with("10"));
    // Tab, a keypad mark and a Return that converts end a number as Return does.
    Type(engCtrl, "10");
    engClient.committed.clear();
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(engClient.committed == "10");
    Type(engCtrl, "20");
    KeyEvent slash = Press("/");
    slash.numpad = true;
    assert(engCtrl.handleKey(slash) && engClient.marked == "20/");  // which stays in the composition (#130)
    // #145: a symbol makes a lone digit the number it follows, whether the symbol sends the composition or stays in it.
    auto typed = [&](const std::string& keys) {
      engClient.committed.clear();
      engClient.marked.clear();
      engCtrl.reset();
      Type(engCtrl, keys);
      return engClient.committed + engClient.marked;
    };
    for (std::string digit : {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"}) {
      assert(typed("y94" + digit + ":") == "在" + digit + "：");
      typed(digit);
      engCtrl.handleKey(slash);
      assert((engClient.committed + engClient.marked).starts_with(digit));
    }
    typed("8");
    assert(engCtrl.handleKey(Numpad(".")) && engCtrl.handleKey(Numpad("5")) && engClient.marked == "8.5");
    int previousPunctuation = settings.get(Setting::kControlPunctuation);
    settings.set(Setting::kControlPunctuation, 1);
    assert(typed("8:30") == "8：30" && typed("y948?") == "在啊？");
    settings.set(Setting::kHalfWidthPunctuation, 1);  // ':' types itself
    for (std::string digit : {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9"}) {
      assert(typed(digit + ":30") == digit + ":30");
      assert(typed("y94" + digit + ":30") == "在" + digit + ":30");
    }
    assert(typed("y948?") == "在啊?");
    settings.remove(Setting::kHalfWidthPunctuation);
    settings.set(Setting::kControlPunctuation, previousPunctuation);
    // A mark that ends a clause leaves the word the key reads, if it reads one.
    assert(typed("su38?") == "你啊？");
    assert(typed("su31?") == "你1？");
    assert(typeAndReturn("8") == "ㄚ");
    assert(typed("ru%").size() == std::string("及％").size());  // other keys become a word still
    // It stays a digit to go on from.
    typed("8%");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    Type(engCtrl, "4");
    assert(engClient.marked == "84");
    engCtrl.reset();
    int previousReturn = settings.get(Setting::kReturnAction);
    settings.set(Setting::kReturnAction, 1);
    assert(typeAndReturn("10") == "10");
    assert(typeAndReturn("su3cl3") == "你好");
    Type(engCtrl, "10");
    engClient.committed.clear();
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kHome)));
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(engClient.committed == "10");
    Type(engCtrl, "20");
    assert(engCtrl.handleKey(Special(ProjectKey::Key::kRight)));
    assert(engClient.marked == "20" && engCtrl.candidates().empty());
    engCtrl.reset();
    settings.set(Setting::kReturnAction, previousReturn);
    // 簡拼 and 省略聲調 take syllables without tones first; 中英混打 off is Zhuyin alone.
    for (Setting toneless : {Setting::kAbbreviated, Setting::kOmitTones}) {
      settings.set(toneless, 1);
      for (const char* number : {"2026", "3.14", "1234"}) assert(typeAndReturn(number) == number);
      assert(typeAndReturn("fm42026su06") == "去2026年");
      // #145: before a symbol the word a lone digit reads stays, and one that reads none is not dropped.
      assert(typed("8:").size() == std::string("啊：").size());
      assert(typed("3:") == "3：");
      if (toneless == Setting::kOmitTones) assert(typed("1:") == "1：");
      if (toneless == Setting::kAbbreviated) {
        assert(!Contains(typeAndReturn("1280"), "1"));
        assert(!Contains(typeAndReturn("52ccl3"), "c"));  // two initials start no English after them
      } else {
        assert(typeAndReturn("102l3wu3") == "半導體");  // 102 is no number while the 2 may start 導
      }
      settings.set(toneless, 0);
    }
    int previousLayout = settings.get(Setting::kKeyboardLayout);
    for (int layout : {1, 4}) {  // 倚天, whose 5 and 6 are no Zhuyin, and IBM, whose point is a tone
      settings.set(Setting::kKeyboardLayout, layout);
      for (const char* number : {"2026", "3.14", "1.5", "0.5", "12.5", "200.5", "1004"}) assert(typeAndReturn(number) == number);
    }
    // A digit that is no Zhuyin key leaves an open syllable as it was: ㄉㄚ, not dada.
    for (int layout : {1, 2, 3}) {
      settings.set(Setting::kKeyboardLayout, layout);
      engClient.committed.clear();
      Type(engCtrl, "da5");
      assert(!Contains(engClient.committed + engClient.marked, "da"));
      engCtrl.reset();
    }
    // What the document has after the keys, as an app that types the keys not handled; # is a keypad key, ! Return, ^ Backspace.
    auto documentOf = [&](std::string_view keys) {
      engCtrl.reset();
      engClient.committed.clear();
      engClient.marked.clear();
      bool numpad = false;
      for (char c : keys) {
        if (c == '#') {
          numpad = true;
          continue;
        }
        KeyEvent event = c == '!'   ? Special(ProjectKey::Key::kReturn)
                         : c == '^' ? Special(ProjectKey::Key::kBackspace)
                         : c == ' ' ? Special(ProjectKey::Key::kSpace)
                                    : Press(std::string(1, c));
        event.numpad = std::exchange(numpad, false);
        if (engCtrl.handleKey(event)) continue;
        if (c == '^') engClient.committed.pop_back();
        else engClient.committed += c == '!' ? '\n' : c;
      }
      return engClient.committed + "|" + engClient.marked;
    };
    // 倚天's 5 and 6 begin a number as its other digits do, their point no ㄔ, alone and after a word.
    settings.set(Setting::kKeyboardLayout, 1);
    for (const char* number : {"5", "6", "5.14", "6.12", "5.2", "6.5", "5.031", "56.5", "5.12.6.7"}) {
      assert(typeAndReturn(number) == number);
    }
    assert(documentOf("xo35.14!") == "我5.14|");
    assert(typeAndReturn("5. ") == "5吃");
    assert(typeAndReturn("5.03") == "5場");
    assert(typeAndReturn("5.03be3si4") == "5場比賽");
    assert(typeAndReturn("56.03be3si4") == "56場比賽");
    assert(typeAndReturn("12.03") == "12.03");
    assert(typeAndReturn("5.x03") == "5闖");
    assert(typeAndReturn("15.e3").starts_with("15"));  // whatever its ㄔ becomes
    assert(typeAndReturn("5j92") == "5人");
    assert(documentOf("5.^^") == "|");
    assert(documentOf("#5") == "5|");
    engEnv.fullWidth = true;
    assert(documentOf("5") == "５|");
    engEnv.fullWidth = false;
    // 許氏's and 倚天 26 鍵's 「。」 between two digits is the point.
    for (int layout : {2, 3}) {
      settings.set(Setting::kKeyboardLayout, layout);
      assert(documentOf("3.14") == "3.14|");
      assert(documentOf("192.168.1.1") == "192.168.1.1|");
      assert(documentOf("3.#5") == "3|.5");  // a keypad digit stays in the composition (#130)
      assert(documentOf("3.") == "3|。");
      assert(documentOf("3.!") == "3。|");
      assert(documentOf("3.!1") == "3。1|");
      assert(documentOf("3.^") == "3|");
      assert(documentOf("3.^.5") == "3.5|");
      assert(documentOf("3..5") == "3。。5|");
      assert(documentOf(".5") == "。5|");
      documentOf("3.");
      engCtrl.deactivate();
      assert(engClient.committed == "3。" && engClient.marked.empty());
      assert(!engCtrl.handleKey(Press("1")));
      assert(engClient.committed == "3。");
      documentOf("3");
      engCtrl.reset();  // the caret went elsewhere
      engClient.committed = "共";
      Type(engCtrl, ".");
      engCtrl.handleKey(Press("1"));
      assert(engClient.committed == "共。1");
      // An app that does not say what is before the caret.
      struct : FakeClient {
        std::string textBeforeCaret() override { return {}; }
        bool knowsTextBeforeCaret() const override { return false; }
      } silent;
      Controller silentCtrl(engEnv, silent);
      assert(!silentCtrl.handleKey(Press("3")));
      Type(silentCtrl, ".");
      silentCtrl.handleKey(Press("1"));
      assert(silent.committed == ".1");
      // Nor is what it gives there trusted: a terminal gives its screen.
      struct : FakeClient {
        std::string textBeforeCaret() override { return "5"; }
        bool knowsTextBeforeCaret() const override { return false; }
      } screen;
      Controller screenCtrl(engEnv, screen);
      Type(screenCtrl, ".");
      screenCtrl.handleKey(Press("1"));
      assert(screen.committed == "。1");
      settings.set(Setting::kHalfWidthPunctuation, 1);
      assert(documentOf("3.14") == "3.14|");
      settings.set(Setting::kHalfWidthPunctuation, 0);
      engEnv.fullWidth = true;
      assert(documentOf("3.14") == "３．１４|");
      engEnv.fullWidth = false;
    }
    settings.set(Setting::kKeyboardLayout, previousLayout);
    int previousMixed = settings.get(Setting::kMixedInput);
    settings.set(Setting::kMixedInput, 0);
    assert(typeAndReturn("204") == "但");
    assert(!Contains(typeAndReturn("2026"), "2"));
    assert(!Contains(typed("8:"), "8"));
    settings.set(Setting::kKeyboardLayout, 1);
    assert(documentOf("5") == "5|");
    settings.set(Setting::kKeyboardLayout, 2);
    assert(documentOf("3.14") == "3。14|");
    settings.set(Setting::kKeyboardLayout, previousLayout);
    settings.set(Setting::kMixedInput, previousMixed);
    settings.set(Setting::kAbbreviated, previousAbbreviated);
    assert(typeAndReturn("open json") == "open JSON");
    assert(typeAndReturn("fix ui bug") == "fix UI bug");
    assert(typeAndReturn("run vm") == "run VM");
    assert(typeAndReturn("gh") == "gh");
    assert(typeAndReturn("bun") == "Bun");
    assert(typeAndReturn("agy") == "agy");
    assert(typeAndReturn("k9s") == "k9s");
    assert(typeAndReturn("ytdlp") == "yt-dlp");
    // #144: with 簡拼, keys that are no word yet leave the candidates nothing to open on.
    settings.set(Setting::kAbbreviated, 1);
    for (const char* keys : {"3,", "6,", "3c"}) {
      for (ProjectKey::Key key : {ProjectKey::Key::kRight, ProjectKey::Key::kSpace}) {
        engCtrl.reset();
        Type(engCtrl, keys);
        engCtrl.handleKey(Special(key));
        assert(!engClient.panelVisible);
      }
    }
    engCtrl.reset();
    settings.set(Setting::kAbbreviated, previousAbbreviated);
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
      assert(typeAndReturn("hello-world ") == "hello-world ");
      assert(typeAndReturn("hello  world  ") == "hello world ");
      assert(typeAndReturn("hello   world") == "hello world");
      assert(typeAndReturn("hello  ji3") == "hello 我");
      assert(typeAndReturn("covid-19   ") == "covid-19 ");
      assert(typeAndReturn("hello ji3") == "hello 我");
      assert(typeAndReturn("hello-world  next") == "hello-world next");
      assert(typeAndReturn("hello-world next") == "hello-world next");
      assert(typeAndReturn("type-cji3") == "type-c我");
      assert(typeAndReturn("wi-fiji3") == "wi-fi我");
      // A numeric segment can precede or follow a word. A lone tone after a regular word still closes ㄦ.
      for (const char* word : {"covid-19", "iso-9001", "gpt-4", "utf-8", "64-bit", "3-day", "covid-19.com"}) {
        assert(typeAndReturn(word) == word);
      }
      assert(typeAndReturn("ji3covid-19t86") == "我covid-19查");
      assert(typeAndReturn("covid-19 next") == "covid-19 next");
      engCtrl.reset();
      Type(engCtrl, "gpt-4");
      assert(engClient.marked == "gpt-4");
      assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)) && engClient.marked == "gpt-");
      assert(typeAndReturn("hello-4") == "hello二");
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
      for (const char* keys : {"example.shop", ".com", ".tw", ".io", ".au", ".com.au", "example.au", "example.com.au"}) {
        auto unselected = typeAndReturn(keys);
        if (std::string(keys) == "example.com.au" || std::string(keys) == ".com.au") assert(unselected != keys);
        else assert(!Contains(unselected, "."));
        assert(pickOffer(keys, keys));
        Type(engCtrl, "ji3");
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(engClient.committed == std::string(keys) + "我");
      }
      for (const char* name : {"u3.au", "g4.shop", "foo123.au", "my-site.au", ".com.tw", ".co.uk", ".co.jp",
                               "support.customer-service.example.au"}) {
        assert(pickOffer(name, name));
        assert(engClient.marked == name);
      }
      assert(pickOffer("ji3example.au", "example.au"));
      assert(engClient.marked == "我example.au");
      if (mode == 1) {
        const std::string label = "abcdefghijklmnopqrstuvwxyzyxwvutsabcdefghijklmnopqrstuvwxyzabcdef";
        for (size_t n : {31, 32, 33, 63, 64}) {
          std::string name = label.substr(0, n) + ".com";
          assert((typeAndReturn(name.c_str()) == name) == (n <= 63));
        }
        static constexpr const char* domains[] = {
#include "engines/zhuyin/TopLevelDomains.inc"
        };
        for (const char* suffix : domains) {
          for (const char* prefix : {".", "example."}) {
            std::string name = std::string(prefix) + suffix;
            assert(pickOffer(name.c_str(), name));
            Type(engCtrl, "ji3");
            assert(engCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
            assert(engClient.committed == name + "我");
          }
        }
      }
      for (const char* keys : {"v1.2.3", "a..com", "-abc.com", ".com"}) {
        assert(!Contains(typeAndReturn(keys), "."));
      }
      assert(typeAndReturn("3.14") == "3.14");  // a number, not a domain
      if (mode == 1) {
        // 大, whose keys are a number too, offers it after its homophones.
        for (std::string before : {"", "2026年"}) {
          pickOffer(before.empty() ? "284" : "2026su06284", "");
          assert(engCtrl.handleKey(Special(ProjectKey::Key::kDown)));
          const auto& rows = engClient.panel.rows;
          assert(rows[0][0] == "大" && std::any_of(rows.begin() + 1, rows.end(), [](const auto& row) { return Contains(Joined(row), "284"); }));
          // Picked, it is still a number to edit.
          for (size_t r = 1; r < rows.size(); r++) {
            auto at = std::find(rows[r].begin(), rows[r].end(), "284");
            if (at == rows[r].end()) continue;
            engCtrl.clickCandidate(static_cast<int>(r), static_cast<int>(at - rows[r].begin()));
            break;
          }
          assert(engClient.marked == before + "284");
          Type(engCtrl, "6");
          assert(engClient.marked == before + "2846");
          assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
          assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
          assert(engClient.marked == before + "28");
        }
        // So does a syllable out of order that begins with one, wherever it is: 變 (10u4) is also 10億.
        auto pickLast = [&](const std::string& value) {
          assert(engCtrl.handleKey(Special(ProjectKey::Key::kDown)));
          assert(engCtrl.candidates().size() > 1 && engCtrl.candidates().back() == value);
          engCtrl.choose(static_cast<int>(engCtrl.candidates().size()) - 1);
        };
        const char* const offers[][3] = {{"10u4", "10億", "10億"},           {"20u4", "20億", "20億"},   {"20j4", "20物", "20物"},
                                         {"2026su0610u4", "10億", "2026年10億"}, {"20u4m06", "20億", "20億元"}};
        for (const auto& [keys, value, shown] : offers) {
          engCtrl.reset();
          Type(engCtrl, keys);
          assert(!Contains(engClient.marked, value));
          pickLast(value);
          assert(engClient.marked == shown);
        }
        Type(engCtrl, "bp6");
        assert(engClient.marked == "20億元人");  // the number stays one as typing goes on
        // A word the user excluded is not offered here either.
        std::string excluded = (TestRoot() / "exclude.txt").string();
        std::ofstream(excluded) << "億 ㄧˋ\n";
        engEnv.lm->loadUserPhrases("", excluded);
        engCtrl.reset();
        Type(engCtrl, "10u4");
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kDown)));
        assert(!Contains(Joined(engCtrl.candidates()), "億"));
        engEnv.lm->loadUserPhrases("", "");
        std::filesystem::remove(excluded);
        // Before more text, from the list where the cursor is.
        engCtrl.reset();
        Type(engCtrl, "ej/410u4m06");
        assert(engClient.marked.starts_with("共變"));
        for (int i = 0; i < 2; i++) assert(engCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
        pickLast("10億");
        assert(engClient.marked == "共10億元");
        // Its digits are edited one at a time, and no key after them takes them back.
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kHome)));
        for (int i = 0; i < 3; i++) assert(engCtrl.handleKey(Special(ProjectKey::Key::kRight)));
        Type(engCtrl, "5");
        assert(engClient.marked == "共105億元");
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kBackspace)));
        assert(engClient.marked == "共10億元");
        Type(engCtrl, "u4");
        assert(Contains(engClient.marked, "共10") && !Contains(engClient.marked, "變"));
        engCtrl.reset();
        settings.set(Setting::kMixedInput, 0);
        Type(engCtrl, "10u4");
        assert(engCtrl.handleKey(Special(ProjectKey::Key::kDown)));
        assert(engClient.marked == "變" && !Contains(Joined(engCtrl.candidates()), "10"));
        settings.set(Setting::kMixedInput, previousMixed);
        engCtrl.reset();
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

  // Issue #122: direct commits on Return (原樣送出) and plain Tab must not emit a redundant
  // setComposition/showPanel redraw immediately before insertText, including when a deferred
  // rerank settles on commit. Selection + Return (addSelectedWord) still refreshes normally.
  {
    std::string sentencePath = (TestRoot() / "ControllerTest-issue122-sentence.bin").string();
    std::string phrasesPath = (TestRoot() / "ControllerTest-issue122-phrases.txt").string();
    std::filesystem::remove(phrasesPath);
    WriteSentenceModel(sentencePath, {"候", "選", "字", "自"}, "自");
    auto favoring = std::make_shared<ProjectKey::SentenceModel>();
    assert(favoring->load(sentencePath));

    MemorySettings localSettings;
    localSettings.set(Setting::kReturnAction, 0);
    localSettings.set(Setting::kProofPreview, 2);
    localSettings.set(Setting::kTypingCandidates, 0);
    localSettings.set(Setting::kAbbreviated, 0);
    localSettings.set(Setting::kOmitTones, 0);
    localSettings.set(Setting::kMixedInput, 0);
    localSettings.set(Setting::kCjkSpacing, 0);
    localSettings.set(Setting::kInputWindow, 0);

    Environment local;
    local.settings = &localSettings;
    local.lm = env.lm;
    local.sentences = favoring;
    local.userModel = ProjectKey::NewUserModel();
    local.columnsSpannedBy = Span;
    local.userPhrasesPath = phrasesPath;

    // 1. Direct Return commits (complete sentence, pending reading with Abbreviated off/on, mid-composition caret).
    {
      FakeClient localClient;
      Controller localCtrl(local, localClient);
      localCtrl.setDeferredRerank(true);

      Type(localCtrl, "ji3rup wu0 ");
      int beforeDraws = localClient.draws;
      assert(localCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(localClient.committed == "我今天" && localClient.marked.empty());
      assert(localClient.draws == beforeDraws);

      for (int abbrev : {0, 1}) {
        localSettings.set(Setting::kAbbreviated, abbrev);
        localClient.committed.clear();
        Type(localCtrl, "ji3rup");
        beforeDraws = localClient.draws;
        assert(localCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(localClient.committed == "我ㄐㄧㄣ" && localClient.marked.empty());
        assert(localClient.draws == beforeDraws);
      }
      localSettings.set(Setting::kAbbreviated, 0);

      localClient.committed.clear();
      Type(localCtrl, "ji3");
      assert(localCtrl.handleKey(Special(ProjectKey::Key::kLeft)));
      Type(localCtrl, "1");
      beforeDraws = localClient.draws;
      assert(localCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(localClient.committed == "ㄅ我" && localClient.marked.empty());
      assert(localClient.draws == beforeDraws);
    }

    // 2. Deferred sentence rerank settling on Return and plain Tab (synchronous and background).
    for (auto key : {ProjectKey::Key::kReturn, ProjectKey::Key::kTab}) {
      FakeClient syncClient;
      Controller syncCtrl(local, syncClient);
      syncCtrl.setDeferredRerank(true);
      Type(syncCtrl, "c.4vm03y4");
      assert(syncCtrl.refinePending());
      int beforeDraws = syncClient.draws;
      assert(syncCtrl.handleKey(Special(key)));
      assert(syncClient.committed == "候選自" && syncClient.marked.empty());
      assert(syncClient.draws == beforeDraws);
    }
    {
      std::atomic<int> posts{0};
      Environment background;
      background.settings = &localSettings;
      background.lm = env.lm;
      background.sentences = favoring;
      background.userModel = ProjectKey::NewUserModel();
      background.columnsSpannedBy = Span;
      background.refines->setPost([&] { posts++; });
      for (auto key : {ProjectKey::Key::kReturn, ProjectKey::Key::kTab}) {
        FakeClient bgClient;
        Controller bgCtrl(background, bgClient);
        bgCtrl.setDeferredRerank(true);
        Type(bgCtrl, "c.4vm03y4");
        assert(bgCtrl.refinePending());
        bgCtrl.refine();  // queued in background, not delivered yet
        int beforeDraws = bgClient.draws;
        assert(bgCtrl.handleKey(Special(key)));
        assert(bgClient.committed == "候選自" && bgClient.marked.empty());
        assert(bgClient.draws == beforeDraws);
        background.refines->waitIdle();
        posts = 0;
        background.refines->deliver();
        assert(bgClient.marked.empty());
      }
    }

    // 3. Shift+Left selection + Return still adds a user word and refreshes normally.
    {
      localSettings.set(Setting::kProofPreview, 0);
      FakeClient selectClient;
      Controller selectCtrl(local, selectClient);
      KeyEvent leftSel = Special(ProjectKey::Key::kLeft);
      leftSel.shift = true;
      Type(selectCtrl, "vul3ru04");
      assert(selectCtrl.handleKey(leftSel) && selectCtrl.handleKey(leftSel));
      int beforeDraws = selectClient.draws;
      assert(selectCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(selectClient.committed.empty());
      assert(selectClient.draws > beforeDraws);
      assert(ReadFileText(phrasesPath).find("ㄒㄧㄠˇ-ㄐㄧㄢˋ\n") != std::string::npos);
      EscapeAll(selectCtrl, selectClient);
    }

    // 4. Abbreviated + ReturnAction=0 + open syllable: Return commits the text as shown, with zero redraws,
    //    though the words before that syllable would be others without it.
    {
      MemorySettings abbrevSettings;
      abbrevSettings.set(Setting::kReturnAction, 0);
      abbrevSettings.set(Setting::kProofPreview, 2);
      abbrevSettings.set(Setting::kTypingCandidates, 0);
      abbrevSettings.set(Setting::kAbbreviated, 1);
      abbrevSettings.set(Setting::kOmitTones, 0);
      abbrevSettings.set(Setting::kMixedInput, 0);
      abbrevSettings.set(Setting::kCjkSpacing, 0);
      abbrevSettings.set(Setting::kInputWindow, 0);

      Environment syncEnv;
      syncEnv.settings = &abbrevSettings;
      syncEnv.lm = env.lm;
      syncEnv.sentences = favoring;
      syncEnv.userModel = ProjectKey::NewUserModel();
      syncEnv.columnsSpannedBy = Span;
      FakeClient syncClient;
      Controller syncCtrl(syncEnv, syncClient);
      syncCtrl.setDeferredRerank(true);
      Type(syncCtrl, "c.4vm03y4ji");
      syncCtrl.refine();
      assert(syncClient.marked == "候選自ㄨㄛ");
      int beforeDraws = syncClient.draws;
      assert(syncCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(syncClient.committed == "候選自ㄨㄛ" && syncClient.marked.empty());
      assert(syncClient.draws == beforeDraws);

      std::atomic<int> posts{0};
      Environment bgEnv;
      bgEnv.settings = &abbrevSettings;
      bgEnv.lm = env.lm;
      bgEnv.sentences = favoring;
      bgEnv.userModel = ProjectKey::NewUserModel();
      bgEnv.columnsSpannedBy = Span;
      bgEnv.refines->setPost([&] { posts++; });
      FakeClient bgClient;
      Controller bgCtrl(bgEnv, bgClient);
      bgCtrl.setDeferredRerank(true);
      Type(bgCtrl, "c.4vm03y4ji");
      bgCtrl.refine();
      bgEnv.refines->waitIdle();
      posts = 0;
      bgEnv.refines->deliver();
      assert(bgClient.marked == "候選自ㄨㄛ");
      beforeDraws = bgClient.draws;
      assert(bgCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(bgClient.committed == "候選自ㄨㄛ" && bgClient.marked.empty());
      assert(bgClient.draws == beforeDraws);

      Environment plainEnv;
      plainEnv.settings = &abbrevSettings;
      plainEnv.lm = env.lm;
      plainEnv.userModel = ProjectKey::NewUserModel();
      plainEnv.columnsSpannedBy = Span;
      FakeClient plainClient;
      Controller plainCtrl(plainEnv, plainClient);
      Type(plainCtrl, "gp6a");  // 什麼 begun; ㄕㄣˊ alone is 神
      assert(plainClient.marked == "什ㄇ");
      beforeDraws = plainClient.draws;
      assert(plainCtrl.handleKey(Special(ProjectKey::Key::kReturn)));
      assert(plainClient.committed == "什ㄇ" && plainClient.marked.empty());
      assert(plainClient.draws == beforeDraws);
    }

    // 5. Re-entrant non-reviewable commit via handleKey(Return/Tab) must not double-insert.
    {
      enum class Reentry { Reset, Deactivate, TypeAgain };
      for (auto key : {ProjectKey::Key::kReturn, ProjectKey::Key::kTab}) {
        for (auto action : {Reentry::Reset, Reentry::Deactivate, Reentry::TypeAgain}) {
          struct ReentrantClient : FakeClient {
            Controller* input = nullptr;
            Reentry action = Reentry::Reset;
            int inserts = 0;
            void insertText(const std::string& text) override {
              FakeClient::insertText(text);
              if (++inserts != 1) return;
              if (action == Reentry::TypeAgain) Type(*input, "ji3");
              else if (action == Reentry::Deactivate) input->deactivate();
              else input->reset();
            }
          } host;
          MemorySettings prefs;
          prefs.set(Setting::kRememberChoices, 1);
          prefs.set(Setting::kReturnAction, 0);
          prefs.set(Setting::kProofPreview, 2);
          prefs.set(Setting::kTypingCandidates, 0);
          Environment reEnv;
          reEnv.settings = &prefs;
          reEnv.lm = env.lm;
          reEnv.sentences = favoring;
          reEnv.userModel = ProjectKey::NewUserModel();
          reEnv.personal = std::make_shared<PersonalModel>();
          reEnv.columnsSpannedBy = Span;
          Controller input(reEnv, host);
          host.input = &input;
          host.action = action;
          Type(input, "t/6g4");
          assert(input.handleKey(Special(key)));
          assert(host.inserts == 1 && !host.committed.empty());
          assert(input.isComposing() == (action == Reentry::TypeAgain));
          PersonalModel expected;
          expected.learn(host.committed);
          assert(!expected.empty() && reEnv.personal->counts() == expected.counts());
        }
      }
    }

    // 6. IBM + Abbreviated + MixedInput off: '/', '6', Space must not crash after clearPendingReading().
    {
      MemorySettings ibmSettings;
      ibmSettings.set(Setting::kKeyboardLayout, 4);
      ibmSettings.set(Setting::kAbbreviated, 1);
      ibmSettings.set(Setting::kMixedInput, 0);
      ibmSettings.set(Setting::kSpaceAction, 0);
      Environment ibmEnv;
      ibmEnv.settings = &ibmSettings;
      ibmEnv.lm = env.lm;
      ibmEnv.userModel = ProjectKey::NewUserModel();
      ibmEnv.columnsSpannedBy = Span;
      FakeClient ibmClient;
      Controller ibmCtrl(ibmEnv, ibmClient);
      Type(ibmCtrl, "/6");
      ibmCtrl.handleKey(Special(ProjectKey::Key::kSpace));
      assert(!ibmCtrl.isComposing() && ibmClient.marked.empty());
    }

    local.sentences.reset();
    favoring.reset();
    std::filesystem::remove(sentencePath);
    std::filesystem::remove(phrasesPath);
  }

  // Issue #211: SpaceAction == 1 (輸入空白) and full-width typeItself commit in a single insertText
  // call so Wayland text-input-v3 clients cannot overwrite the text with a trailing space.
  {
    struct RecordingClient : FakeClient {
      std::vector<std::string> inserts;
      void insertText(const std::string& text) override {
        inserts.push_back(text);
        FakeClient::insertText(text);
      }
    };
    MemorySettings prefs;
    prefs.set(Setting::kSpaceAction, 1);
    prefs.set(Setting::kRememberChoices, 1);
    prefs.set(Setting::kEnglishMode, 1);
    prefs.set(Setting::kFullWidthToggle, 1);
    prefs.set(Setting::kCjkSpacing, 1);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.userModel = ProjectKey::NewUserModel();
    local.personal = std::make_shared<PersonalModel>();
    local.columnsSpannedBy = Span;
    RecordingClient host;
    Controller input(local, host);

    // Half-width space commits atomically; PersonalModel learns without the trailing space.
    Type(input, "ji3");
    assert(input.handleKey(Special(ProjectKey::Key::kSpace)));
    assert((host.inserts == std::vector<std::string>{"我 "}) && host.marked.empty());
    PersonalModel expected;
    expected.learn("我");
    assert(local.personal->counts() == expected.counts());

    // rememberCommitted kept the trailing space, so switching to English inserts no extra space.
    input.toggleMode();
    assert(!input.handleKey(Press("a")));
    assert((host.inserts == std::vector<std::string>{"我 "}));
    input.toggleMode();

    // Full-width space commits atomically.
    host.inserts.clear();
    host.committed.clear();
    local.fullWidth = true;
    Type(input, "ji3");
    assert(input.handleKey(Special(ProjectKey::Key::kSpace)));
    assert((host.inserts == std::vector<std::string>{"我\xe3\x80\x80"}) && host.marked.empty());

    // Full-width typeItself commits atomically.
    host.inserts.clear();
    host.committed.clear();
    Type(input, "ji3");
    assert(input.handleKey(Shifted("A")));
    assert((host.inserts == std::vector<std::string>{"我Ａ"}) && host.marked.empty());
    local.fullWidth = false;

    // Synchronous host re-entry during SpaceAction == 1 insertText inserts once and keeps new composition intact.
    enum class Reentry { Reset, Deactivate, TypeAgain };
    for (auto action : {Reentry::Reset, Reentry::Deactivate, Reentry::TypeAgain}) {
      struct ReentrantClient : RecordingClient {
        Controller* input = nullptr;
        Reentry action = Reentry::Reset;
        void insertText(const std::string& text) override {
          RecordingClient::insertText(text);
          if (inserts.size() != 1) return;
          if (action == Reentry::TypeAgain) Type(*input, "ji3");
          else if (action == Reentry::Deactivate) input->deactivate();
          else input->reset();
        }
      } reHost;
      Environment reEnv;
      reEnv.settings = &prefs;
      reEnv.lm = env.lm;
      reEnv.userModel = ProjectKey::NewUserModel();
      reEnv.personal = std::make_shared<PersonalModel>();
      reEnv.columnsSpannedBy = Span;
      Controller reInput(reEnv, reHost);
      reHost.input = &reInput;
      reHost.action = action;
      Type(reInput, "ji3");
      assert(reInput.handleKey(Special(ProjectKey::Key::kSpace)));
      assert(reHost.inserts.size() == 1 && reHost.inserts[0] == "我 ");
      assert(reInput.isComposing() == (action == Reentry::TypeAgain));
      if (action == Reentry::TypeAgain) assert(reHost.marked == "我");
      else assert(reHost.marked.empty());
    }
  }

  // Date/time macro picks are excluded from PersonalModel learning across direct commit,
  // CommitReview, readingIndex_ pick, Pinyin Space/Return, overflow, and undo/re-choose.
  {
    std::tm fixed{};
    fixed.tm_year = 2026 - 1900;
    fixed.tm_mon = 11;
    fixed.tm_mday = 24;
    fixed.tm_hour = 14;
    fixed.tm_min = 5;
    env.lm->setMacroConverter([&fixed](const std::string& value) { return ProjectKey::ConvertMacro(value, fixed); });

    auto pickCandidate = [](Controller& ctrl, const std::string& target) {
      assert(ctrl.handleKey(Special(ProjectKey::Key::kDown)));
      const auto& cands = ctrl.candidates();
      auto it = std::find(cands.begin(), cands.end(), target);
      assert(it != cands.end());
      ctrl.choose(static_cast<int>(it - cands.begin()));
    };
    auto moveCaretToWord = [&](Controller& ctrl, FakeClient& host, const std::string& needle) {
      const size_t pos = host.marked.find(needle);
      assert(pos != std::string::npos);
      ctrl.handleKey(Special(ProjectKey::Key::kHome));
      const size_t steps = CharModel::CodePoints(host.marked.substr(0, pos)).size();
      for (size_t i = 0; i < steps; ++i) ctrl.handleKey(Special(ProjectKey::Key::kRight));
    };

    // 1. Zhuyin direct Return commit: 我們 + macro 星期五 + 見 (no 星期五, no 們見 bridge).
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kNextDoubtful, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.userChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "ji3ap7au/6wu0 ru04");
      moveCaretToWord(ctrl, host, "明天");
      pickCandidate(ctrl, "星期五");
      ctrl.handleKey(Special(ProjectKey::Key::kEnd));
      pickCandidate(ctrl, "見");
      assert(host.marked == "我們星期五見");
      ctrl.handleKey(Special(ProjectKey::Key::kReturn));
      assert(host.committed == "我們星期五見");
      PersonalModel expected;
      expected.learn("我們 見");
      assert(!expected.empty() && local.personal->counts() == expected.counts());
    }

    // 2. Zhuyin lone macro commit leaves PersonalModel empty.
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.userChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "au/6wu0 ");
      pickCandidate(ctrl, "星期五");
      assert(host.marked == "星期五");
      ctrl.handleKey(Special(ProjectKey::Key::kReturn));
      assert(host.committed == "星期五" && local.personal->empty());
    }

    // 3. Zhuyin CommitReview paths.
    {
      auto openReview = Special(ProjectKey::Key::kBackspace);
      openReview.shift = true;
      auto makeLocal = [&]() {
        MemorySettings prefs;
        prefs.set(Setting::kRememberChoices, 1);
        prefs.set(Setting::kNextDoubtful, 0);
        return prefs;
      };
      // 3a. Cancelled review on 我們星期五見 -> learns "我們 見".
      {
        auto prefs = makeLocal();
        Environment local = env;
        local.settings = &prefs;
        local.personal = std::make_shared<PersonalModel>();
        local.userModel = ProjectKey::NewUserModel();
        local.userChoices = std::make_shared<UserChoices>();
        FakeClient host;
        Controller ctrl(local, host);
        Type(ctrl, "ji3ap7au/6wu0 ru04");
        moveCaretToWord(ctrl, host, "明天");
        pickCandidate(ctrl, "星期五");
        ctrl.handleKey(Special(ProjectKey::Key::kEnd));
        pickCandidate(ctrl, "見");
        assert(ctrl.handleReviewableCommit(Special(ProjectKey::Key::kReturn)));
        assert(host.committed == "我們星期五見");
        ctrl.finishReview(false);
        PersonalModel expected;
        expected.learn("我們 見");
        assert(local.personal->counts() == expected.counts());
      }
      // 3b. Review non-macro word 見 -> excludes macro 星期五.
      {
        auto prefs = makeLocal();
        Environment local = env;
        local.settings = &prefs;
        local.personal = std::make_shared<PersonalModel>();
        local.userModel = ProjectKey::NewUserModel();
        local.userChoices = std::make_shared<UserChoices>();
        FakeClient host;
        Controller ctrl(local, host);
        Type(ctrl, "ji3ap7au/6wu0 ru04");
        moveCaretToWord(ctrl, host, "明天");
        pickCandidate(ctrl, "星期五");
        ctrl.handleKey(Special(ProjectKey::Key::kEnd));
        pickCandidate(ctrl, "見");
        assert(ctrl.handleReviewableCommit(Special(ProjectKey::Key::kReturn)));
        std::string replacement;
        assert(ctrl.reviewKey(openReview, replacement));
        assert(ctrl.reviewKey(Special(ProjectKey::Key::kReturn), replacement));
        assert(replacement.find("星期五") != std::string::npos);
        ctrl.finishReview(true);
        const std::string chosenLast = replacement.substr(std::string("我們星期五").size());
        PersonalModel expected;
        expected.learn("我們 " + chosenLast);
        assert(local.personal->counts() == expected.counts());
      }
      // 3c. Review macro 星期五 -> 明天 learns "我們明天見".
      {
        auto prefs = makeLocal();
        Environment local = env;
        local.settings = &prefs;
        local.personal = std::make_shared<PersonalModel>();
        local.userModel = ProjectKey::NewUserModel();
        local.userChoices = std::make_shared<UserChoices>();
        FakeClient host;
        Controller ctrl(local, host);
        Type(ctrl, "ji3ap7au/6wu0 ru04");
        moveCaretToWord(ctrl, host, "明天");
        pickCandidate(ctrl, "星期五");
        ctrl.handleKey(Special(ProjectKey::Key::kEnd));
        pickCandidate(ctrl, "見");
        assert(ctrl.handleReviewableCommit(Special(ProjectKey::Key::kReturn)));
        std::string replacement;
        assert(ctrl.reviewKey(openReview, replacement));
        auto left = Special(ProjectKey::Key::kLeft);
        left.control = true;
        assert(ctrl.reviewKey(left, replacement));
        for (int tries = 0; tries < 60 && host.panel.segments.at(1) != "明天"; ++tries) {
          assert(ctrl.reviewKey(Special(ProjectKey::Key::kDown), replacement));
        }
        assert(host.panel.segments.at(1) == "明天");
        assert(ctrl.reviewKey(Special(ProjectKey::Key::kReturn), replacement));
        assert(replacement == "我們明天見");
        ctrl.finishReview(true);
        PersonalModel expected;
        expected.learn("我們明天見");
        assert(local.personal->counts() == expected.counts());
      }
      // 3d. Review non-macro 明天 -> macro 星期五 learns "我們 見".
      {
        auto prefs = makeLocal();
        Environment local = env;
        local.settings = &prefs;
        local.personal = std::make_shared<PersonalModel>();
        local.userModel = ProjectKey::NewUserModel();
        local.userChoices = std::make_shared<UserChoices>();
        FakeClient host;
        Controller ctrl(local, host);
        Type(ctrl, "ji3ap7au/6wu0 ru04");
        ctrl.handleKey(Special(ProjectKey::Key::kEnd));
        pickCandidate(ctrl, "見");
        assert(ctrl.handleReviewableCommit(Special(ProjectKey::Key::kReturn)));
        assert(host.committed == "我們明天見");
        std::string replacement;
        assert(ctrl.reviewKey(openReview, replacement));
        auto left = Special(ProjectKey::Key::kLeft);
        left.control = true;
        assert(ctrl.reviewKey(left, replacement));
        for (int tries = 0; tries < 60 && host.panel.segments.at(1) != "星期五"; ++tries) {
          assert(ctrl.reviewKey(Special(ProjectKey::Key::kDown), replacement));
        }
        assert(host.panel.segments.at(1) == "星期五");
        assert(ctrl.reviewKey(Special(ProjectKey::Key::kReturn), replacement));
        assert(replacement == "我們星期五見");
        ctrl.finishReview(true);
        PersonalModel expected;
        expected.learn("我們 見");
        assert(local.personal->counts() == expected.counts());
      }
    }

    // 4. Zhuyin readingIndex_ pick (CandidateGrid.cpp): 星期五 + ㄏㄠˇ leaves PersonalModel empty.
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kNextDoubtful, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.userChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "au/6wu0 cl3");
      moveCaretToWord(ctrl, host, "明天");
      pickCandidate(ctrl, "星期五");
      ctrl.handleKey(Special(ProjectKey::Key::kEnd));
      pickCandidate(ctrl, "ㄏㄠˇ");
      assert(host.committed == "星期五ㄏㄠˇ" && local.personal->empty());
    }

    // 5. Pinyin Space commit (commitSentence): wo + 星期五 + qu -> learns "我 去".
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kKeyboardLayout, 5);
      prefs.set(Setting::kDigitPicks, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.pinyinUserChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "womingtianqu");
      ctrl.handleKey(Special(ProjectKey::Key::kHome));
      ctrl.handleKey(Special(ProjectKey::Key::kRight));
      pickCandidate(ctrl, "星期五");
      assert(host.sentence == "我星期五去");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kSpace)));
      assert(host.committed == "我星期五去");
      PersonalModel expected;
      expected.learn("我 去");
      assert(local.personal->counts() == expected.counts());
    }

    // 6. Pinyin Return commit (kReturnAction = 0): unchosen wo + 星期五 -> "wo星期五", empty PersonalModel.
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kKeyboardLayout, 5);
      prefs.set(Setting::kReturnAction, 0);
      prefs.set(Setting::kDigitPicks, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.pinyinUserChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "womingtian");
      ctrl.handleKey(Special(ProjectKey::Key::kHome));
      ctrl.handleKey(Special(ProjectKey::Key::kRight));
      pickCandidate(ctrl, "星期五");
      ctrl.handleKey(Special(ProjectKey::Key::kReturn));
      assert(host.committed == "wo星期五" && local.personal->empty());
    }

    // 7. Pinyin commitOverflow (kCompositionLimit = 3): 星期五 pushed into pendingLearn_ is excluded.
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kKeyboardLayout, 5);
      prefs.set(Setting::kCompositionLimit, 3);
      prefs.set(Setting::kDigitPicks, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.pinyinUserChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "womingtian");
      ctrl.handleKey(Special(ProjectKey::Key::kHome));
      ctrl.handleKey(Special(ProjectKey::Key::kRight));
      pickCandidate(ctrl, "星期五");
      ctrl.handleKey(Special(ProjectKey::Key::kEnd));
      Type(ctrl, "quwan");
      assert(host.committed == "我星期五");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kSpace)));
      assert(host.committed == "我星期五去玩");
      for (const auto& entry : local.personal->counts()) {
        assert(entry.first.find("星") == std::string::npos);
        assert(entry.first.find("期") == std::string::npos);
        assert(entry.first.find("五") == std::string::npos);
      }
      PersonalModel expected;
      expected.learn("我 去玩");
      assert(local.personal->counts() == expected.counts());
    }

    // 8. Pinyin undo / re-choose: pick 星期五, re-choose 明天, commit -> learns "明天".
    {
      MemorySettings prefs;
      prefs.set(Setting::kRememberChoices, 1);
      prefs.set(Setting::kKeyboardLayout, 5);
      prefs.set(Setting::kDigitPicks, 0);
      Environment local = env;
      local.settings = &prefs;
      local.personal = std::make_shared<PersonalModel>();
      local.userModel = ProjectKey::NewUserModel();
      local.pinyinUserChoices = std::make_shared<UserChoices>();
      FakeClient host;
      Controller ctrl(local, host);
      Type(ctrl, "mingtian");
      pickCandidate(ctrl, "星期五");
      pickCandidate(ctrl, "明天");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kSpace)));
      assert(host.committed == "明天");
      PersonalModel expected;
      expected.learn("明天");
      assert(local.personal->counts() == expected.counts());
    }

    env.lm->setMacroConverter(nullptr);
  }

  // candidatesAlwaysOpen populates controller.candidates() and panel->rows[0] directly while typing,
  // supports chooseAndCommit() without Key::kDown (including Zhuyin literal), and leaves canRefine()
  // true when deferred background refinement is enabled.
  {
    MemorySettings prefs;
    prefs.set(Setting::kCandidatePosition, 1);
    prefs.set(Setting::kAbbreviated, 1);
    prefs.set(Setting::kZhuyinReconversion, 0);
    Environment local = env;
    local.settings = &prefs;
    local.candidatesAlwaysOpen = true;
    local.refines = std::make_shared<ProjectKey::RefineCoordinator>();
    local.refines->setPost([] {});
    FakeClient host;
    Controller ctrl(local, host);
    ProjectKey::InPlaceReview review(ctrl, host, prefs);
    ctrl.setDeferredRerank(true);

    // Typing populates candidates() and panel->rows[0] without Key::kDown.
    Type(ctrl, "su3cl");
    assert(ctrl.panel() && !ctrl.panel()->rows.empty() && ctrl.panel()->selectedRow == -1);
    assert(!ctrl.candidates().empty() && ctrl.candidates().front() == ctrl.panel()->rows[0][0]);
    if (local.sentences && local.sentences->isLoaded()) assert(ctrl.canRefine());
    // Normal chooseAndCommit without Key::kDown.
    const std::string picked = ctrl.candidates()[0];
    review.chooseAndCommit(0);
    assert(host.committed == picked);

    // Zhuyin literal candidate via chooseAndCommit without Key::kDown.
    host.committed.clear();
    Type(ctrl, "su3");
    const auto& cands = ctrl.candidates();
    auto zyIt = std::find(cands.begin(), cands.end(), "ㄋㄧˇ");
    assert(zyIt != cands.end());
    review.chooseAndCommit(static_cast<int>(zyIt - cands.begin()));
    assert(host.committed == "ㄋㄧˇ");

    // Key::kDown still works identically as before.
    host.committed.clear();
    Type(ctrl, "su");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kDown)) && ctrl.panel()->selectedRow == 0);
    assert(std::find(ctrl.candidates().begin(), ctrl.candidates().end(), "ㄋㄧ") != ctrl.candidates().end());

    // Soft touch altKey/altPenalty flows through KeyEvent into ZhuyinComposer.
    host.committed.clear();
    EscapeAll(ctrl, host);
    ProjectKey::KeyEvent q = Press("q");
    q.altKey = 'w';
    q.altPenalty = 0.3f;
    assert(ctrl.handleKey(q));
    Type(ctrl, "8 ap7");
    assert(host.marked == "ㄊㄚ ㄇㄣ˙");
    assert(!ctrl.candidates().empty() && ctrl.candidates()[0] == "他們");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(host.committed == "他們" && host.marked.empty());

    // Progressive abbreviated flow: ㄐ ㄊ ㄎ ㄅ stays as spaced Zhuyin in marked text while
    // candidate 0 grows from 1 -> 2 -> 3 -> 4 chars; tapping prefix 今天 commits 今天 and leaves ㄎ ㄅ.
    host.committed.clear();
    Type(ctrl, "rw");
    assert(host.marked == "ㄐ ㄊ" && !ctrl.candidates().empty() && ctrl.candidates()[0] == "今天");
    Type(ctrl, "d1");
    assert(host.marked == "ㄐ ㄊ ㄎ ㄅ");
    assert(ProjectKey::CharModel::CodePoints(ctrl.candidates()[0]).size() == 4);
    {
      const auto& pc = ctrl.candidates();
      auto jtIt = std::find(pc.begin(), pc.end(), "今天");
      assert(jtIt != pc.end() && jtIt - pc.begin() <= 2);
      review.chooseAndCommit(static_cast<int>(jtIt - pc.begin()));
      assert(host.committed == "今天" && host.marked == "ㄎ ㄅ");
      auto kbIt = std::find(ctrl.candidates().begin(), ctrl.candidates().end(), "課表");
      assert(kbIt != ctrl.candidates().end());
      review.chooseAndCommit(static_cast<int>(kbIt - ctrl.candidates().begin()));
      assert(host.committed == "今天課表" && host.marked.empty());
    }

    // Space after abbreviated untoned phrase with no 1st tone (rw -> 今天) commits candidate 0.
    host.committed.clear();
    Type(ctrl, "rw");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kSpace)));
    assert(host.committed == "今天" && host.marked.empty());

    // Punctuation commits the clause + punctuation immediately in touch progressive mode.
    host.committed.clear();
    Type(ctrl, "rw");
    ProjectKey::KeyEvent comma = Press("<");
    comma.shift = true;
    assert(ctrl.handleKey(comma));
    assert(host.committed == "今天，" && host.marked.empty());

    // Bigram nextWordPredictions returns top continuations following committed Hanzi.
    {
      std::string biPath = (TestRoot() / "ControllerTest-nextwords.bin").string();
      assert(ProjectKey::Bigram::save(biPath, {"今天", "天氣", "課表", "晚上"},
                                      {{0ull << 32 | 1, -0.3f}, {0ull << 32 | 2, -0.5f}, {0ull << 32 | 3, -0.8f}}));
      auto bi = std::make_shared<ProjectKey::Bigram>();
      assert(bi->load(biPath));
      Environment biEnv = local;
      biEnv.bigram = bi;
      FakeClient biHost;
      Controller biCtrl(biEnv, biHost);
      auto preds = biCtrl.nextWordPredictions("請問今天", 5);
      assert(preds.size() == 3 && preds[0] == "天氣" && preds[1] == "課表" && preds[2] == "晚上");
      std::remove(biPath.c_str());
    }

    // With abbreviated off, marked text keeps spaced Zhuyin (ㄋㄧˇ ㄏ) and prefix candidates stay available.
    EscapeAll(ctrl, host);
    prefs.set(Setting::kAbbreviated, 0);
    Type(ctrl, "su3");
    assert(host.marked == "ㄋㄧˇ" && !ctrl.candidates().empty());
    Type(ctrl, "c");
    assert(host.marked == "ㄋㄧˇ ㄏ" && ctrl.isTypingSyllable() && !ctrl.candidates().empty());
  }

  // #229: Mixed-input emails, identifiers, mid-word capitals, alphanumeric runs, unknown Latin fallback,
  // and FieldKind (kPassword / kLatin) direct pass-through.
  {
    std::filesystem::path dataDir = std::filesystem::path(__FILE__).parent_path() / "../../data";
    auto ew = std::make_shared<EnglishWords>();
    assert(ew->load((dataDir / "english-words.txt").string()));
    auto mw = std::make_shared<MixedWords>();
    assert(mw->load((dataDir / "mixed-words").string()));
    MemorySettings prefs;
    prefs.set(Setting::kControlPunctuation, 1);  // Windows default
    prefs.set(Setting::kHalfWidthPunctuation, 0);  // 全形 (reporter's setting)
    prefs.set(Setting::kMixedInput, 1);
    Environment local;
    local.settings = &prefs;
    local.lm = env.lm;
    local.mixedWords = mw;
    local.isEnglish = [ew](const std::string& text) { return ew->contains(text); };
    local.isEnglishPrefix = [ew](const std::string& prefix) { return ew->hasPrefix(prefix); };
    FakeClient host;
    Controller ctrl(local, host);

    auto typeRaw = [&](const std::string& keys) {
      for (char c : keys) {
        KeyEvent ev = c == ' ' ? Special(ProjectKey::Key::kSpace)
                      : std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c))
                                                                     : Press(std::string(1, c));
        if (!ctrl.handleKey(ev)) host.committed += c;
      }
    };
    auto typeAndCommit = [&](const std::string& keys) {
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw(keys);
      if (!host.marked.empty()) assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
      return host.committed;
    };

    // 1. Emails in mixed input (even with HalfWidthPunctuation = 全形).
    for (const char* email : {
             "snowlinouo@gmail.com",
             "user123@gmail.com",
             "test.123@gmail.com",
             "first.last@gmail.com",
             "a.b.c@company.com.tw",
             "john_doe@gmail.com",
             "hi+test@example.com",
             "user-name@my-site.org",
             "SnowLin123@Gmail.com",
             "A@gmail.com",
             "snowlinouo@example.au",
             "snowlinouo@example.shop",
             "snowlinouo@163.com",
             "snowlinouo@365.com"}) {
      std::string got = typeAndCommit(email);
      if (got != email) std::fprintf(stderr, "Email mismatch: keys='%s' got='%s'\n", email, got.c_str());
      assert(got == email);
    }
    const std::string longEmail64 = std::string(64, 'a') + "@example.com";
    assert(typeAndCommit(longEmail64) == longEmail64);

    // Dot + digits after an English word stays literal live before '@' (test.12 -> test.12, not testㄡ12).
    ctrl.reset();
    host.committed.clear();
    typeRaw("test.12");
    assert(host.marked == "test.12");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "test.12");

    // Live email preedit stays smooth while typing and supports Backspace editing.
    ctrl.reset();
    host.committed.clear();
    typeRaw("snowlinouo@");
    assert(host.marked == "snowlinouo@");
    typeRaw("gmail.");
    assert(host.marked == "snowlinouo@gmail.");
    typeRaw("comx");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "snowlinouo@gmail.com");
    for (int i = 0; i < 3; ++i) assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(host.marked == "snowlinouo@gmail.");
    typeRaw("tw");
    assert(host.marked == "snowlinouo@gmail.tw");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "snowlinouo@gmail.tw");

    // Emails mixed with Chinese before and after.
    assert(typeAndCommit("ji3m/4snowlinouo@gmail.com") == "我用snowlinouo@gmail.com");
    assert(typeAndCommit("ji3m/4snowlinouo@gmail.comt86") == "我用snowlinouo@gmail.com查");

    // Chinese @, _, + punctuation and GitHub@你 must NOT regress.
    assert(typeAndCommit("ji3@su3") == "我＠你");
    assert(typeAndCommit("ji3_su3") == "我—你");
    assert(typeAndCommit("ji3+su3") == "我＋你");
    assert(typeAndCommit("github@su3") == "GitHub＠你");
    assert(typeAndCommit("@") == "＠");
    prefs.set(Setting::kHalfWidthPunctuation, 1);
    assert(typeAndCommit("ji3@su3") == "我@你");
    prefs.set(Setting::kHalfWidthPunctuation, 0);

    // Emails also work in abbreviated and omit-tones modes, and stay off when MixedInput is disabled.
    for (auto setting : {Setting::kAbbreviated, Setting::kOmitTones}) {
      prefs.set(setting, 1);
      assert(typeAndCommit("snowlinouo@gmail.com") == "snowlinouo@gmail.com");
      assert(typeAndCommit("ji3@su3") == "我＠你");
      prefs.remove(setting);
    }
    prefs.set(Setting::kMixedInput, 0);
    assert(typeAndCommit("snowlinouo@gmail.com") != "snowlinouo@gmail.com");
    prefs.set(Setting::kMixedInput, 1);

    // 2. Mid-word capitals, underscore identifiers, alphanumeric tokens, and unknown Latin fallback.
    for (auto [keys, expected] : std::vector<std::pair<std::string, std::string>>{
             {"MyPassWord", "MyPassWord"},
             {"MyPass123", "MyPass123"},
             {"AbCd123", "AbCd123"},
             {"aBc", "aBc"},
             {"a1B2", "a1B2"},
             {"P@ssw0rd", "P@ssw0rd"},
             {"john_doe", "john_doe"},
             {"user_123", "user_123"},
             {"ji3m/4john_doe", "我用john_doe"},
             {"MyPasssu3", "MyPass你"},
             {"MyPassd04", "MyPass看"},
             {"user123", "user123"},
             {"iphone16", "iPhone16"},
             {"pass3", "pass3"},
             {"line284", "LINE大"},
             {"iphone1u3", "iPhone比"},
             {"snowlinouo", "snowlinouo"},
             {"koukeneko", "koukeneko"},
             {"rtx5090", "rtx5090"},
             {"rx7800xt", "rx7800xt"},
             {"asdf1234", "asdf1234"},
             {"ji3g4snowlinouo", "我是snowlinouo"},
             {"snowlinouoji3", "snowlinouo我"},
             {"sucl3", "你好"},
             {"rup wu0 ", "今天"},
             {"22k7", "的"},
             {"hmji ", "磋"},
             {"snowhmji ", "snow磋"},
             {"cl.4", "後"},
             {"zso3", "餒"}}) {
      std::string got = typeAndCommit(keys);
      if (got != expected) {
        std::fprintf(stderr, "Mixed/password mismatch: keys='%s' got='%s' expected='%s'\n",
                     keys.c_str(), got.c_str(), expected.c_str());
      }
      assert(got == expected);
    }

    // Tab switches to English for unknown Latin / email tokens, but stays in Chinese for pure numbers.
    prefs.set(Setting::kTabSwitchesMode, 1);
    for (const char* token : {"snowlinouo", "snowlinouo@gmail.com"}) {
      ctrl.reset();
      local.englishMode = false;
      host.committed.clear();
      typeRaw(token);
      assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
      assert(host.committed == token && host.marked.empty() && ctrl.englishMode());
    }
    ctrl.reset();
    local.englishMode = false;
    host.committed.clear();
    typeRaw("2026");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(host.committed == "2026" && host.marked.empty() && !ctrl.englishMode());

    // 3. Controller::FieldKind (kPassword & kLatin) direct pass-through without mutating global mode.
    ctrl.reset();
    local.englishMode = false;
    local.fullWidth = true;
    host.committed.clear();
    host.indicator.clear();
    ctrl.setFieldKind(Controller::FieldKind::kPassword);
    assert(ctrl.fieldKind() == Controller::FieldKind::kPassword && ctrl.englishMode() && !ctrl.willHandleTab(false));
    ctrl.showMode();
    assert(host.indicator.empty());  // no mode badge in password fields
    for (char c : std::string("P@ssw0rd!#123")) {
      KeyEvent ev = std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c)) : Press(std::string(1, c));
      assert(!ctrl.handleKey(ev));  // passes straight through even with fullWidth=true
    }
    assert(host.marked.empty());
    TapShift(ctrl);
    ctrl.handleCapsLock(true);
    ctrl.toggleMode();
    ctrl.setOpen(true);
    assert(ctrl.englishMode() && !local.englishMode);  // cannot switch into Chinese in kPassword
    ctrl.setFieldKind(Controller::FieldKind::kNormal);
    local.fullWidth = false;
    assert(!ctrl.englishMode());
    assert(typeAndCommit("ji3") == "我");

    // kLatin: starts in direct half-width ASCII without touching env_.englishMode; Shift can still switch to 中.
    ctrl.reset();
    local.englishMode = false;
    local.fullWidth = true;
    host.indicator.clear();
    ctrl.setFieldKind(Controller::FieldKind::kLatin);
    assert(ctrl.englishMode() && !ctrl.willHandleTab(false));
    ctrl.showMode();
    assert(host.indicator.starts_with("ａ") || host.indicator.starts_with("Ａ"));
    assert(!ctrl.handleKey(Press("a")) && !ctrl.handleKey(Press("@")) && host.marked.empty());
    // Explicit Shift tap in kLatin exits temporary Latin mode into Chinese (e.g. searching Chinese contact in To: field).
    TapShift(ctrl);
    assert(!ctrl.englishMode());
    // Redundant setFieldKind(kLatin) on the same field keeps the explicit switch; showMode() re-arms for a new field.
    ctrl.setFieldKind(Controller::FieldKind::kLatin);
    assert(!ctrl.englishMode());
    ctrl.showMode();
    assert(ctrl.englishMode());
    ctrl.setFieldKind(Controller::FieldKind::kNormal);
    local.fullWidth = false;
    assert(!ctrl.englishMode() && !local.englishMode);

    // 4. Live English prefix continuation avoids Zhuyin flicker (git -> gith -> githu -> GitHub).
    assert(ew->hasPrefix("appl") && ew->hasPrefix("APPL") && ew->hasPrefix("typesc"));
    assert(!ew->hasPrefix("") && !ew->hasPrefix("app le") && !ew->hasPrefix("zzzzqq"));
    assert(mw->hasOfficialCasePrefix("gith") && mw->hasOfficialCasePrefix("chatgp") &&
           mw->hasOfficialCasePrefix("typesc") && !mw->hasOfficialCasePrefix("zzzzqq"));

    auto checkTrace = [&](const std::string& keys, const std::vector<std::pair<size_t, std::string>>& checks) {
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      for (size_t idx = 0; idx < keys.size(); ++idx) {
        char c = keys[idx];
        KeyEvent ev = c == ' ' ? Special(ProjectKey::Key::kSpace)
                      : std::isupper(static_cast<unsigned char>(c)) ? Shifted(std::string(1, c))
                                                                     : Press(std::string(1, c));
        if (!ctrl.handleKey(ev)) host.committed += c;
        for (const auto& [stepLen, expected] : checks) {
          if (idx + 1 == stepLen) {
            std::string shown = host.committed + host.marked;
            if (shown != expected) {
              std::fprintf(stderr, "Prefix trace mismatch: keys='%s' at %zu got='%s' expected='%s'\n",
                           keys.c_str(), stepLen, shown.c_str(), expected.c_str());
            }
            assert(shown == expected);
          }
        }
      }
    };
    checkTrace("github", {{3, "git"}, {4, "gith"}, {5, "githu"}, {6, "GitHub"}});
    checkTrace("apple", {{3, "app"}, {4, "appl"}, {5, "apple"}});
    checkTrace("chatgpt", {{4, "chat"}, {5, "chatg"}, {6, "chatgp"}, {7, "ChatGPT"}});
    checkTrace("hello", {{2, "he"}, {3, "hel"}, {4, "hell"}, {5, "hello"}});
    checkTrace("typescript", {{4, "type"}, {5, "types"}, {6, "typesc"}, {10, "TypeScript"}});
    checkTrace("chrome", {{3, "chr"}, {6, "chrome"}});
    checkTrace("swift", {{3, "swi"}, {5, "Swift"}});
    checkTrace("react", {{3, "rea"}, {5, "React"}});
    checkTrace("GitHub", {{3, "Git"}, {4, "GitH"}, {5, "GitHu"}, {6, "GitHub"}});
    checkTrace("Claude", {{3, "Cla"}, {6, "Claude"}});
    checkTrace("ji3m/4github", {{9, "我用git"}, {10, "我用gith"}, {11, "我用githu"}, {12, "我用GitHub"}});

    // Clean untoned Zhuyin and single-corrected open Zhuyin must not be hijacked as English prefixes.
    checkTrace("rup", {{3, "ㄐㄧㄣ"}});
    checkTrace("sul", {{3, "ㄋㄧㄠ"}});
    checkTrace("wru", {{3, "ㄐㄧ"}});

    // Chinese continuing after a live English prefix still resolves on tone / next Zhuyin key.
    assert(typeAndCommit("appl4") == "app奧");
    assert(typeAndCommit("appl ") == "app凹");
    assert(typeAndCommit("gith4") == "git次");
    assert(typeAndCommit("githj/6") == "git從");
    assert(typeAndCommit("appt/6g4") == "App程式");

    // Backspace from a live prefix returns cleanly to the recognized word.
    ctrl.reset();
    host.committed.clear();
    typeRaw("gith");
    assert(host.marked == "gith");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "git");
    ctrl.reset();
    host.committed.clear();

    // Entering a password field cancels active hands-free / transcribing dictation and discards late results.
    {
      auto t0 = std::chrono::steady_clock::now();
      local.dictation = {};
      host.steps.clear();
      host.committed.clear();
      ctrl.dictationKey(true, t0);
      ctrl.dictationKey(false, t0 + std::chrono::milliseconds(50));
      ctrl.dictationKey(true, t0 + std::chrono::milliseconds(150));
      assert(local.dictation.phase == DictationState::kHandsFree);
      ctrl.setFieldKind(Controller::FieldKind::kPassword);
      assert(local.dictation.phase == DictationState::kIdle);
      assert(!host.steps.empty() && host.steps.back() == DictationStep::kCancel);
      ctrl.insertDictation("secret");
      assert(host.committed.empty());
      ctrl.setFieldKind(Controller::FieldKind::kNormal);
    }

    // Escape still cancels active hands-free dictation inside a kLatin field.
    {
      auto t0 = std::chrono::steady_clock::now();
      local.dictation = {};
      host.steps.clear();
      ctrl.setFieldKind(Controller::FieldKind::kLatin);
      ctrl.dictationKey(true, t0);
      ctrl.dictationKey(false, t0 + std::chrono::milliseconds(50));
      ctrl.dictationKey(true, t0 + std::chrono::milliseconds(150));
      assert(local.dictation.phase == DictationState::kHandsFree);
      assert(ctrl.handleKey(Special(ProjectKey::Key::kEscape)));
      assert(local.dictation.phase == DictationState::kIdle);
      assert(!host.steps.empty() && host.steps.back() == DictationStep::kCancel);
      ctrl.setFieldKind(Controller::FieldKind::kNormal);
    }

    // fieldDirect() tracks actual temporary Latin override (not regular English after manual toggles),
    // and manually toggling to Chinese inside kLatin when started in English restores English on leave.
    {
      local.englishMode = true;
      ctrl.setFieldKind(Controller::FieldKind::kLatin);
      assert(ctrl.fieldDirect() && ctrl.englishMode());
      TapShift(ctrl);  // exits temporary Latin into Chinese for this field
      assert(!ctrl.fieldDirect() && !ctrl.englishMode());
      ctrl.setFieldKind(Controller::FieldKind::kNormal);
      assert(!ctrl.fieldDirect() && ctrl.englishMode() && local.englishMode);  // original English restored

      local.englishMode = false;
      ctrl.setFieldKind(Controller::FieldKind::kLatin);
      assert(ctrl.fieldDirect());
      TapShift(ctrl);  // Chinese
      assert(!ctrl.fieldDirect() && !ctrl.englishMode());
      TapShift(ctrl);  // regular English (NOT fieldDirect)
      assert(!ctrl.fieldDirect() && ctrl.englishMode());
      ctrl.setFieldKind(Controller::FieldKind::kNormal);
      local.englishMode = false;
    }

    // Caps Lock with kCapsLockToggle in kLatin lowers plain uppercase typing, but preserves modified shortcuts (Ctrl+C, etc.).
    prefs.set(Setting::kCapsLockToggle, 1);
    ctrl.setFieldKind(Controller::FieldKind::kLatin);
    {
      host.committed.clear();
      KeyEvent plainUpper;
      plainUpper.characters = "A";
      plainUpper.capsLock = true;
      assert(ctrl.handleKey(plainUpper));
      assert(host.committed == "a");

      host.committed.clear();
      KeyEvent ctrlC;
      ctrlC.characters = "C";
      ctrlC.capsLock = true;
      ctrlC.control = true;
      assert(!ctrl.handleKey(ctrlC));
      assert(host.committed.empty());

      KeyEvent altA;
      altA.characters = "A";
      altA.capsLock = true;
      altA.alt = true;
      assert(!ctrl.handleKey(altA));
      assert(host.committed.empty());

      KeyEvent winV;
      winV.characters = "V";
      winV.capsLock = true;
      winV.win = true;
      assert(!ctrl.handleKey(winV));
      assert(host.committed.empty());
    }
    prefs.remove(Setting::kCapsLockToggle);
    ctrl.setFieldKind(Controller::FieldKind::kNormal);

    // kModePerApp + kLatin: focusing an email field in App B still saves App A's mode and leaves App B's own mode Chinese.
    prefs.set(Setting::kModePerApp, 1);
    local.englishMode = true;
    ctrl.setApp("app.a");
    ctrl.showMode();
    assert(ctrl.englishMode() && local.englishMode);
    ctrl.setApp("app.b");
    ctrl.setFieldKind(Controller::FieldKind::kLatin);
    ctrl.showMode();
    assert(ctrl.englishMode() && !local.englishMode);  // App B starts Chinese, temporarily Latin in email field
    ctrl.setFieldKind(Controller::FieldKind::kNormal);
    ctrl.showMode();
    assert(!ctrl.englishMode() && !local.englishMode);  // App B's normal field is Chinese
    ctrl.setApp("app.a");
    ctrl.showMode();
    assert(ctrl.englishMode() && local.englishMode);  // App A's saved English mode is intact
    prefs.remove(Setting::kModePerApp);
    local.englishMode = false;
    ctrl.setApp("");
    ctrl.showMode();

    // 4. Pinyin (romanized) mixed input also keeps emails (including hyphenated domains), identifiers, and alphanumeric runs intact.
    prefs.set(Setting::kKeyboardLayout, 5);  // 漢語拼音
    for (const char* token : {"snowlinouo@gmail.com", "user123@gmail.com", "john_doe@gmail.com",
                              "hi+test@example.com", "a@b-c.com", "MyPass123", "P@ssw0rd", "john_doe"}) {
      std::string got = typeAndCommit(token);
      if (got != token) std::fprintf(stderr, "Pinyin email/password mismatch: keys='%s' got='%s'\n", token, got.c_str());
      assert(got == token);
    }
    // Pinyin hyphenated email also survives Backspace editing.
    ctrl.reset();
    host.committed.clear();
    typeRaw("a@b-cx");
    assert(host.marked == "a@b-cx");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "a@b-c");
    typeRaw(".com");
    assert(host.marked == "a@b-c.com");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "a@b-c.com");
    assert(typeAndCommit("ni.") == "你。");
    prefs.remove(Setting::kKeyboardLayout);
    // #250: Consecutive half-width punctuation, digit+punctuation runs, and emoticons in Zhuyin mixed mode.
    {
      prefs.set(Setting::kKeyboardLayout, 0);
      prefs.set(Setting::kControlPunctuation, 1);
      prefs.set(Setting::kHalfWidthPunctuation, 0);
      prefs.set(Setting::kMixedInput, 1);
      prefs.set(Setting::kTabSwitchesMode, 1);

      // 1. Standalone consecutive punctuation, digit+dots, formatted numbers, and emoticons.
      for (const char* token : {
               "..", "...", "....", ".....", "..........",
               "0..0", "0...0", "0....0", "1..10", "10..5", "0..3", "0..9",
               "2026...", "3.14...", "...0", "...00", "...0..", "..0..", "..00",
               "--", "---", "----", ",,", ",,,", ";;", ";;;", "//", "///",
               "-.-", ".-.", ";-;",
               "0-0", "0--0", "2026-12-27", "0912-345-678",
               "1/2", "12/27", "2026/12/27", "50/50",
               "1,000", "10,000", "10,300", "1,000.50",
               "-_-", "._.", ";_;", "O.O", "O..O", "T.T", "Q.Q", "o.o", "o..o"}) {
        std::string got = typeAndCommit(token);
        if (got != token) {
          std::fprintf(stderr, "#250 standalone mismatch: keys='%s' got='%s'\n", token, got.c_str());
        }
        assert(got == token);
      }

      // 2. Mixed seamlessly with Chinese and English before, between, and after.
      for (auto [keys, expected] : std::vector<std::pair<std::string, std::string>>{
               {"ji3g4.....", "我是....."},
               {".....su3cl3", ".....你好"},
               {"ji3g4.....su3cl3", "我是.....你好"},
               {"ji30..0su3", "我0..0你"},
               {"su3cl30..0", "你好0..0"},
               {"0..0su3cl3", "0..0你好"},
               {"github...", "GitHub..."},
               {"...github", "...GitHub"},
               {"github...gitlab", "GitHub...GitLab"},
               {"github...2026", "GitHub...2026"},
               {"2026...github", "2026...GitHub"},
               {"ji3m/4github...su3cl3", "我用GitHub...你好"},
               {"ji3-_-su3", "我-_-你"},
               {"ji3._.su3", "我._.你"},
               {"ji3o.osu3", "我o.o你"},
               {"ji32026-12-27su3", "我2026-12-27你"},
               {"ji312/27su3", "我12/27你"},
               {"12/272u03", "12/27點"},
               {"ji31,000su3", "我1,000你"},
               {"....3", "...偶"},
               {"----6", "---而"},
               {",,,,u,3", ",,,,也"},
               {"...04", "...案"},
               {"..04", "..案"},
               {"...284", "...大"}}) {
        std::string got = typeAndCommit(keys);
        if (got != expected) {
          std::fprintf(stderr, "#250 mixed mismatch: keys='%s' got='%s' expected='%s'\n",
                       keys.c_str(), got.c_str(), expected.c_str());
        }
        assert(got == expected);
      }

      // 3. Zhuyin & self-correction safety: single marks, valid toned syllables, and typos must NOT regress.
      for (auto [keys, expected] : std::vector<std::pair<std::string, std::string>>{
               {". ", "歐"},
               {".3", "偶"},
               {"-6", "而"},
               {"-4", "二"},
               {"u,3", "也"},
               {"u.3", "有"},
               {"u..3", "有"},
               {"..3", "偶"},
               {"--4", "二"},
               {"u,,3", "也"},
               {"1/4", "蹦"},
               {"2/3", "等"},
               {"5/4", "政"},
               {"5/304", "整案"},
               {"10-4", "10二"},
               {"10-6", "10而"},
               {"10u,3", "10也"},
               {"284", "大"},
               {"2.4", "鬥"},
               {".-4", "二"},
               {"0-4", "二"},
               {"ji3_su3", "我—你"},
               {"-6_-4", "而—二"},
               {"2026. ", "2026歐"}}) {
        std::string got = typeAndCommit(keys);
        if (got != expected) {
          std::fprintf(stderr, "#250 Zhuyin-safety mismatch: keys='%s' got='%s' expected='%s'\n",
                       keys.c_str(), got.c_str(), expected.c_str());
        }
        assert(got == expected);
      }

      // 4. Space after ..... or 0..0 inserts a space (never turns ..... into 歐); Tab stays in Chinese mode.
      for (const char* token : {".....", "0..0", "---", "2026-12-27", "12/27"}) {
        ctrl.reset();
        local.englishMode = false;
        host.committed.clear();
        host.marked.clear();
        typeRaw(token);
        assert(host.marked == token);
        assert(ctrl.handleKey(Special(ProjectKey::Key::kSpace)));
        assert(host.marked == std::string(token) + " ");
        assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
        assert(host.committed == std::string(token) + " ");

        ctrl.reset();
        local.englishMode = false;
        host.committed.clear();
        host.marked.clear();
        typeRaw(token);
        assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
        assert(host.committed == token && host.marked.empty() && !ctrl.englishMode());
      }

      // 5. Backspace and mid-run editing on ..... and 0..0.
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw(".....");
      assert(host.marked == ".....");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "....");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "...");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == "..");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked == ".");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)) && host.marked.empty());

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("0..0");
      assert(host.marked == "0..0");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      typeRaw("ji3");
      assert(host.marked == "0.我.0");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "0.我.0");

      // 6. CJK spacing: no unwanted space before .....; space between Han and 0..0.
      prefs.set(Setting::kCjkSpacing, 1);
      assert(typeAndCommit("su3cl3.....") == "你好.....");
      assert(typeAndCommit("su3cl30..0") == "你好 0..0");
      prefs.remove(Setting::kCjkSpacing);

      // 7. Abbreviated and omit-tones modes: 3+ dots and 0..0 work; 2-key phrases stay Zhuyin.
      for (auto setting : {Setting::kAbbreviated, Setting::kOmitTones}) {
        prefs.set(setting, 1);
        assert(typeAndCommit(".....") == ".....");
        assert(typeAndCommit("...") == "...");
        assert(typeAndCommit("0..0") == "0..0");
        assert(typeAndCommit("0...0") == "0...0");
        assert(typeAndCommit("ji3g4.....") == "我是.....");
        assert(typeAndCommit(".-") != ".-");  // 偶爾 stays Chinese
        prefs.remove(setting);
      }

      // 8. ETen (1) and IBM (4) layouts also support ..... and 0..0; MixedInput=0 and BoBan=1 stay off.
      for (int layout : {1, 4}) {
        prefs.set(Setting::kKeyboardLayout, layout);
        assert(typeAndCommit(".....") == ".....");
        assert(typeAndCommit("0..0") == "0..0");
        assert(typeAndCommit("---") == "---");
      }
      prefs.set(Setting::kKeyboardLayout, 1);
      assert(typeAndCommit("===") == "===");
      assert(typeAndCommit("5..0") == "5..0");
      assert(typeAndCommit("1-5") == "1-5");
      assert(typeAndCommit("2-6") == "2-6");
      assert(typeAndCommit("0912-345-678") == "0912-345-678");
      assert(typeAndCommit("1,234,567") == "1,234,567");
      assert(typeAndCommit(",,93") == "診");  // doubled consonant initial self-correction
      assert(typeAndCommit(",,9 ") == "真");
      assert(typeAndCommit("be-- ") == "兵");
      for (const char* tail : {"83", "82", "84", "93", "92", "94", "03", "02", "04", "8 ", "9 ", "0 "}) {
        assert(typeAndCommit(std::string("..") + tail) == typeAndCommit(std::string(".") + tail));
      }
      assert(typeAndCommit("...83") == "..." + typeAndCommit("83"));
      assert(typeAndCommit("...80") == "...80");
      prefs.set(Setting::kKeyboardLayout, 4);
      assert(typeAndCommit("--f ") == "哈");
      prefs.set(Setting::kKeyboardLayout, 0);

      // 9. Regression guards: long alternating chains, doubled-key first-tone correction, number+政/整/等, mid-date editing.
      assert(typeAndCommit("github...hello...world...gitlab...github...") ==
             "GitHub...hello...world...GitLab...GitHub...");
      assert(typeAndCommit("ru// ") == "經");
      assert(typeAndCommit("wu// ") == "聽");
      assert(typeAndCommit("wu,, ") == "貼");
      assert(typeAndCommit("2.. ") == "都");
      assert(typeAndCommit("5.. ") == typeAndCommit("5. "));
      assert(typeAndCommit("su32.. ") == "你都");
      assert(typeAndCommit("202.. ") == "202.. ");
      assert(typeAndCommit("it.. ") == "it.. ");
      assert(typeAndCommit("test// ") == "test// ");
      assert(typeAndCommit("you.. ") == "you.. ");
      assert(typeAndCommit("what.. ") == "what.. ");
      assert(typeAndCommit("2030-12-27") == "2030-12-27");
      assert(typeAndCommit("2031/12/27") == "2031/12/27");
      assert(typeAndCommit("2040-01-05") == "2040-01-05");
      assert(typeAndCommit("1040-12-27") == "1040-12-27");
      assert(typeAndCommit("su32030-12-27") == "你2030-12-27");
      assert(typeAndCommit("hello...2030...") == "hello...2030...");
      assert(typeAndCommit("hello2030-12-27") == "hello2030-12-27");
      assert(typeAndCommit("fu/328302-2345-6789") == "請打02-2345-6789");
      assert(typeAndCommit("ji32830912-345-678") == "我打0912-345-678");
      assert(typeAndCommit("ji3942026-12-27") == "我愛2026-12-27");
      assert(typeAndCommit("u.32030-12-27") == "有2030-12-27");
      assert(typeAndCommit("c96u.32030...") == "還有2030...");
      assert(typeAndCommit("5 c.42030-12-27") == "之後2030-12-27");
      assert(typeAndCommit("u.32040-01-05") == "有2040-01-05");
      assert(typeAndCommit("2/32026-12-27") == "等2026-12-27");
      assert(typeAndCommit("03-422-7151") == "03-422-7151");
      assert(typeAndCommit("565/412su06") == "執政12年");
      assert(typeAndCommit("2845/412su06") == "大正12年");
      assert(typeAndCommit("xu3194-410cl4") == "禮拜二10號");
      assert(typeAndCommit("u 193-4100") == "一百二100");
      assert(typeAndCommit("2u4-42030-12-27") == "第二2030-12-27");
      assert(typeAndCommit("g6-42030-12-27") == "十二2030-12-27");
      assert(typeAndCommit("b06-62030...") == "然而2030...");
      assert(typeAndCommit("github03-422-7151") == "GitHub03-422-7151");
      assert(typeAndCommit("google04-422-3456") == "google04-422-3456");
      assert(typeAndCommit("hello2u4-42030-12-27") == "hello第二2030-12-27");
      assert(typeAndCommit("hellob06-62030...") == "hello然而2030...");
      assert(typeAndCommit("125/454g4xu4") == "12政治勢力");
      assert(typeAndCommit("102/32u4") == "10等地");
      assert(typeAndCommit("12-4193") == "12二百");

      // Mid-run edits on formatted dates & thousands preserve separators and accept replacement digits/words.
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("12/27");
      for (int i = 0; i < 2; ++i) assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      typeRaw("su3");
      assert(host.marked == "12/你27");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "12/你27");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("2026-12-27");
      for (int i = 0; i < 5; ++i) assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw("-");
      assert(host.marked == "2026-12-27");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "2026-12-27");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("2026-12-27");
      for (int i = 0; i < 3; ++i) assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw("3");
      assert(host.marked == "2026-3-27");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "2026-3-27");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("1,000");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kHome)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kForwardDelete)));
      typeRaw("3");
      assert(host.marked == "3,000");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "3,000");

      // Typing a Zhuyin syllable before an edited number at start keeps Zhuyin (N4).
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("20260");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(ctrl.handleKey(Special(ProjectKey::Key::kHome)));
      typeRaw("94");
      assert(host.marked == "愛2026");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "愛2026");

      // Backspace after 2026..... then typing .3 yields 2026....偶 (N5); typing 3 after kept .... protects kept dots.
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("2026.....");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw(".3");
      assert(host.marked == "2026....偶");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "2026....偶");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw(".....");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw("3");
      assert(host.marked == "....3");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "....3");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("12/27");
      for (int i = 0; i < 4; ++i) assert(ctrl.handleKey(Special(ProjectKey::Key::kLeft)));
      typeRaw("ji3");
      assert(host.marked == "1我2/27");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "1我2/27");

      // Backspace on recognized emoticons keeps the shortened literal prefix while direct typing stays unchanged.
      for (const auto& [full, shorter] : std::vector<std::pair<std::string, std::string>>{
               {"-_-", "-_"}, {"._.", "._"}, {";_;", ";_"}}) {
        ctrl.reset();
        host.committed.clear();
        host.marked.clear();
        typeRaw(full);
        assert(host.marked == full);
        assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
        assert(host.marked == shorter);
        assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == shorter);
      }
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("-_-");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(host.marked == "-_");
      typeRaw("-");
      assert(host.marked == "-_-");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "-_-");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("o.o");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      assert(host.marked == "o.");
      typeRaw("o");
      assert(host.marked == "o.o");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "o.o");

      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("o.o");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw("su3");
      assert(host.marked == "o.你");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "o.你");

      // Shortened emoticon prefixes stay literal across subsequent typing (-_- + BS + su3 -> -_你).
      for (const auto& [full, shorter] : std::vector<std::pair<std::string, std::string>>{
               {"-_-", "-_"}, {"._.", "._"}, {";_;", ";_"}}) {
        ctrl.reset();
        host.committed.clear();
        host.marked.clear();
        typeRaw(full);
        assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
        typeRaw("su3cl3");
        assert(host.marked == shorter + "你好");
        assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == shorter + "你好");
      }
      ctrl.reset();
      host.committed.clear();
      host.marked.clear();
      typeRaw("su3-_-");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
      typeRaw("cl3");
      assert(host.marked == "你-_好");
      assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "你-_好");

      // Bounded formatted-number parsing handles long repeated 1/4 and long thousands runs linearly.
      {
        std::string rep14, expectBeng;
        for (int i = 0; i < 40; ++i) {
          rep14 += "1/4";
          expectBeng += "蹦";
        }
        assert(typeAndCommit(rep14) == expectBeng);
        std::string longNum = "1,234,567,890,123,456,789,012,345,678,901,234,567,890,123,456,789,012,345";
        assert(typeAndCommit(longNum) == longNum);
        std::string chainIn, chainExpect;
        for (int i = 0; i < 12; ++i) {
          chainIn += "github...gitlab...";
          chainExpect += "GitHub...GitLab...";
        }
        assert(typeAndCommit(chainIn) == chainExpect);
        // 64/65-key chunk boundaries preserve consecutive dots, tones after dots, and pure digit runs.
        assert(typeAndCommit(std::string(64, '.')) == std::string(64, '.'));
        assert(typeAndCommit(std::string(65, '.')) == std::string(65, '.'));
        assert(typeAndCommit(std::string(65, '.') + "3") == std::string(64, '.') + "偶");
        std::string digits64 = "56" + std::string(62, '8');
        std::string digits65 = "56" + std::string(63, '8');
        assert(typeAndCommit(digits64) == digits64);
        assert(typeAndCommit(digits65) == digits65);
        // Completed toned syllable with a separator (1/4 -> 蹦) is not rewritten to a fraction on commit/end.
        std::string beng8 = typeAndCommit("1/48");
        assert(beng8.starts_with("蹦") && beng8 != "1/48");
      }

      prefs.set(Setting::kMixedInput, 0);
      assert(typeAndCommit(".....") != ".....");
      assert(typeAndCommit("0..0") != "0..0");
      prefs.set(Setting::kMixedInput, 1);

      prefs.set(Setting::kBoBan, 1);
      assert(typeAndCommit(".....") != ".....");
      prefs.remove(Setting::kBoBan);
      prefs.remove(Setting::kTabSwitchesMode);
    }
  }

  // Separate input window scale setting: default, clamping, and placement height reservation.
  {
    assert(std::string(Settings::Name(Setting::kInputWindowScale)) == "InputWindowScale");
    assert(Settings::DefaultValue(Setting::kInputWindowScale) == Metrics::kDefaultInputWindowScale);
    assert(Metrics::InputWindowScale(0) == 1.0f);
    assert(Metrics::InputWindowScale(-50) == 1.0f);
    assert(Metrics::InputWindowScale(50) == 0.8f);
    assert(Metrics::InputWindowScale(80) == 0.8f);
    assert(Metrics::InputWindowScale(100) == 1.0f);
    assert(Metrics::InputWindowScale(120) == 1.2f);
    assert(Metrics::InputWindowScale(150) == 1.5f);
    assert(Metrics::InputWindowScale(200) == 2.0f);
    assert(Metrics::InputWindowScale(300) == 2.0f);
    const int baseReserve = Metrics::PlacementHeight(false, 6, 1.0f, Metrics::ProofRowHeight(false), 0);
    const int scaledReserve = Metrics::PlacementHeight(false, 6, 1.0f, Metrics::ProofRowHeight(false) * 1.5f, 0);
    assert(scaledReserve > baseReserve);
  }

  // #257: Keyboard-style symbol table (toggleable via Setting::kSymbolKeyboard, Tab paging, pin, custom file).
  {
    std::filesystem::path dir = TestRoot() / "symbol-keyboard-257";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    Environment local = env;
    local.englishMode = false;
    local.japaneseMode = false;
    local.fullWidth = false;
    local.symbolTable.reset();
    local.symbolTableStamp.reset();
    local.userModel = NewUserModel();
    local.userPhrasesPath = Utf8(dir / "phrases.txt");
    MemorySettings prefs;
    local.settings = &prefs;
    FakeClient host;
    Controller ctrl(local, host);

    // Off by default: ` still opens McBopomofo's symbol list.
    assert(!prefs.flag(Setting::kSymbolKeyboard));
    assert(ctrl.handleKey(Press("`")));
    assert(host.panelVisible && !host.panel.symbolKeyboard && !host.panel.rows.empty());
    assert(ctrl.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(!host.panelVisible && host.marked.empty());

    // Enable keyboard-style symbol table.
    prefs.set(Setting::kSymbolKeyboard, 1);
    assert(ctrl.handleKey(Press("`")));
    assert(ctrl.isSymbolKeyboardOpen());
    assert(ctrl.willHandleTab(false) && ctrl.willHandleTab(true));
    assert(host.panelVisible && host.panel.symbolKeyboard);
    assert(host.panel.symbolKeyboard->tabs == (std::vector<std::string>{"一般", "數學", "特殊"}));
    assert(host.panel.symbolKeyboard->activeTab == 0);
    assert(host.panel.symbolKeyboard->selectedSlot == 1);
    assert(!host.panel.symbolKeyboard->pinned);

    // Direct key press in empty composition commits immediately and closes (also satisfies #249 workflow).
    assert(ctrl.handleKey(Press(",")));
    assert(!ctrl.isSymbolKeyboardOpen() && !host.panelVisible);
    assert(host.committed == "，" && host.marked.empty());

    // Double backtick types literal backtick.
    host.committed.clear();
    assert(ctrl.handleKey(Press("`")) && ctrl.handleKey(Press("`")));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "`");

    // Tab / Shift+Tab cycle pages; reopening always resets to page 0.
    host.committed.clear();
    assert(ctrl.handleKey(Press("`")));
    assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(host.panel.symbolKeyboard->activeTab == 1);  // 數學
    assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(host.panel.symbolKeyboard->activeTab == 2);  // 特殊
    assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));
    assert(host.panel.symbolKeyboard->activeTab == 0);  // wraps to 一般
    KeyEvent shiftTab = Special(ProjectKey::Key::kTab);
    shiftTab.shift = true;
    assert(ctrl.handleKey(shiftTab));
    assert(host.panel.symbolKeyboard->activeTab == 2);  // 特殊
    // Pressing 'k' on 特殊 outputs ★.
    assert(ctrl.handleKey(Press("k")));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "★");

    // Reopening starts back on page 0 (一般).
    assert(ctrl.handleKey(Press("`")));
    assert(host.panel.symbolKeyboard->activeTab == 0);
    // Arrow navigation + Enter.
    assert(ctrl.handleKey(Special(ProjectKey::Key::kDown)));  // from '1' down to 'q' (《)
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "★《");

    // Esc and Backspace close without committing.
    assert(ctrl.handleKey(Press("`")) && ctrl.handleKey(Special(ProjectKey::Key::kEscape)));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "★《");
    assert(ctrl.handleKey(Press("`")) && ctrl.handleKey(Special(ProjectKey::Key::kBackspace)));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "★《");

    // Pin mode keeps the keyboard open across multiple commits.
    host.committed.clear();
    assert(ctrl.handleKey(Press("`")));
    ctrl.toggleSymbolPin();
    assert(host.panel.symbolKeyboard->pinned);
    ctrl.clickSymbolTab(2);  // 特殊
    assert(host.panel.symbolKeyboard->activeTab == 2);
    assert(ctrl.handleKey(Press("1")));  // ┌
    assert(ctrl.isSymbolKeyboardOpen());
    assert(ctrl.handleKey(Press("2")));  // ┬
    assert(ctrl.handleKey(Press("3")));  // ┐
    assert(ctrl.isSymbolKeyboardOpen() && host.committed == "┌┬┐");
    ctrl.closeSymbolKeyboard();
    assert(!ctrl.isSymbolKeyboardOpen() && !host.panelVisible);

    // Mid-composition insertion: Tab switches pages instead of converting composition, symbol stays inline.
    host.committed.clear();
    Type(ctrl, "ji3");  // 我
    assert(host.marked == "我");
    assert(ctrl.handleKey(Press("`")));
    assert(ctrl.isSymbolKeyboardOpen());
    assert(ctrl.handleKey(Special(ProjectKey::Key::kTab)));  // 數學
    assert(host.panel.symbolKeyboard->activeTab == 1);
    assert(ctrl.handleKey(Press("8")));  // ℃
    assert(!ctrl.isSymbolKeyboardOpen());
    assert(host.marked == "我℃");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(host.committed == "我℃");

    // English mode leaves ` untouched.
    TapShift(ctrl);
    assert(ctrl.englishMode());
    assert(!ctrl.handleKey(Press("`")));
    assert(!ctrl.isSymbolKeyboardOpen());
    TapShift(ctrl);

    // Custom symbol-keyboard.txt: adding a page and editing keys hot-reloads on next open.
    {
      std::ofstream out(dir / kSymbolKeyboardFile, std::ios::binary);
      out << DefaultSymbolTableTemplate() << "\n[自訂]\nq (・ω・)\nw ☆\n";
    }
    host.committed.clear();
    assert(ctrl.handleKey(Press("`")));
    assert(host.panel.symbolKeyboard->tabs.size() == 4 && host.panel.symbolKeyboard->tabs[3] == "自訂");
    ctrl.clickSymbolTab(3);
    ctrl.clickSymbolSlot(SymbolSlotFromChar('q'));
    assert(!ctrl.isSymbolKeyboardOpen() && host.committed == "(・ω・)");

    // Layout and hit-testing sanity check.
    assert(ctrl.handleKey(Press("`")));
    auto layout = BuildSymbolKeyboardLayout(*host.panel.symbolKeyboard, [](const std::string& s) { return static_cast<float>(s.size()) * 6.0f; });
    assert(layout.dragRect.w == SymbolMetrics::kWidth && layout.dragRect.h > 0);
    assert(layout.tabs.size() == 4 && layout.keys.size() == 53);
    assert(layout.tabs[0].rect.y >= layout.dragRect.y + layout.dragRect.h);
    assert(IsSymbolDragArea(layout, SymbolMetrics::kWidth / 2.0f, 4.0f));
    assert(IsSymbolDragArea(layout, layout.pinRect.x - 10.0f, layout.pinRect.y + 4.0f));
    assert(!IsSymbolDragArea(layout, layout.tabs[0].rect.x + 2.0f, layout.tabs[0].rect.y + 2.0f));
    assert(!IsSymbolDragArea(layout, layout.pinRect.x + 2.0f, layout.pinRect.y + 2.0f));
    auto tabHit = HitSymbolKeyboard(layout, layout.tabs[1].rect.x + 2, layout.tabs[1].rect.y + 2);
    assert(tabHit.kind == Metrics::PanelHit::kSymbolTab && tabHit.index == 1);
    auto pinHit = HitSymbolKeyboard(layout, layout.pinRect.x + 2, layout.pinRect.y + 2);
    assert(pinHit.kind == Metrics::PanelHit::kSymbolPin);
    auto closeHit = HitSymbolKeyboard(layout, layout.closeRect.x + 2, layout.closeRect.y + 2);
    assert(closeHit.kind == Metrics::PanelHit::kSymbolClose);
    ctrl.closeSymbolKeyboard();

    // Independent input window (Setting::kInputWindow): opening the symbol keyboard mid-composition
    // preserves the proof row and keeps updating it when pinned symbols are inserted.
    prefs.set(Setting::kInputWindow, 1);
    host.committed.clear();
    Type(ctrl, "ji3");  // 我
    assert(host.panel.showsProof && !host.panel.segments.empty() && host.panel.segments.front() == "我");
    assert(ctrl.handleKey(Press("`")));
    assert(ctrl.isSymbolKeyboardOpen() && host.panel.symbolKeyboard);
    assert(host.panel.showsProof && !host.panel.segments.empty() && host.panel.segments.front() == "我");
    ctrl.toggleSymbolPin();
    assert(ctrl.handleKey(Press(",")));  // ，
    assert(ctrl.isSymbolKeyboardOpen() && host.panel.showsProof);
    std::string proofSentence;
    for (const auto& seg : host.panel.segments) proofSentence += seg;
    assert(proofSentence == "我，");
    ctrl.closeSymbolKeyboard();
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)) && host.committed == "我，");
    prefs.set(Setting::kInputWindow, 0);

    // Overflowing 16-tab custom file: activeTab is always visible and ‹ / › pills make every page reachable.
    {
      SymbolKeyboardView many;
      for (int p = 1; p <= 16; ++p) many.tabs.push_back("頁" + std::to_string(p));
      many.activeTab = 15;
      auto manyLayout = BuildSymbolKeyboardLayout(many, [](const std::string& s) { return static_cast<float>(s.size()) * 8.0f; });
      bool foundActive = false, hasPrev = false;
      for (const auto& tab : manyLayout.tabs) {
        if (tab.index == 15 && tab.label == "頁16") foundActive = true;
        if (tab.label == "‹") hasPrev = true;
      }
      assert(foundActive && hasPrev);
      many.activeTab = 0;
      auto firstLayout = BuildSymbolKeyboardLayout(many, [](const std::string& s) { return static_cast<float>(s.size()) * 8.0f; });
      bool foundFirst = false, hasNext = false;
      for (const auto& tab : firstLayout.tabs) {
        if (tab.index == 0 && tab.label == "頁1") foundFirst = true;
        if (tab.label == "›") hasNext = true;
      }
      assert(foundFirst && hasNext);
    }

    // Corrupt user file never overwrites disk and falls back safely to defaults.
    const std::string broken = "not a valid line\n";
    {
      std::ofstream out(dir / kSymbolKeyboardFile, std::ios::binary);
      out << broken;
    }
    local.symbolTableStamp.reset();
    assert(ctrl.handleKey(Press("`")));
    assert(host.panel.symbolKeyboard->tabs == (std::vector<std::string>{"一般", "數學", "特殊"}));
    assert(!host.indicator.empty());
    {
      std::ifstream check(dir / kSymbolKeyboardFile, std::ios::binary);
      std::string preserved((std::istreambuf_iterator<char>(check)), std::istreambuf_iterator<char>());
      assert(preserved == broken);
    }
    ctrl.closeSymbolKeyboard();

    // UTF-8 page name truncation never leaves an incomplete trailing lead byte.
    {
      std::string eleven;
      for (int i = 0; i < 11; ++i) eleven += "數";
      SymbolTable parsed = ParseSymbolTable("[" + eleven + "]\nq ★\n");
      assert(parsed.pages.size() == 1);
      assert(parsed.pages[0].name.size() == 30);  // 10 complete 3-byte chars
      assert(IsValidUtf8(parsed.pages[0].name));
      assert(!parsed.problem.empty());
    }

    // Mid-composition insertion of a custom hyphenated symbol (-_-) succeeds without dropping it.
    {
      std::ofstream out(dir / kSymbolKeyboardFile, std::ios::binary);
      out << "[顏文字]\nq -_-\n";
    }
    local.symbolTableStamp.reset();
    host.committed.clear();
    Type(ctrl, "ji3");  // 我
    assert(ctrl.handleKey(Press("`")));
    assert(ctrl.handleKey(Press("q")));
    assert(!ctrl.isSymbolKeyboardOpen());
    assert(host.marked == "我-_-");
    assert(ctrl.handleKey(Special(ProjectKey::Key::kReturn)));
    assert(host.committed == "我-_-");

    // Non-US layout (e.g. QWERTZ): held repeat key keeps physicalKey consistent and does not double-count stats.
    {
      std::filesystem::remove(dir / kSymbolKeyboardFile);
      host.committed.clear();
      assert(ctrl.handleKey(Press("`")));
      ctrl.toggleSymbolPin();
      KeyEvent qwertzZ = Press("z");
      qwertzZ.physicalKey = 21;  // physical Y key (” on 一般)
      assert(ctrl.handleKey(qwertzZ));
      qwertzZ.repeat = true;
      assert(ctrl.handleKey(qwertzZ));
      assert(host.committed == "””");
      ctrl.closeSymbolKeyboard();
    }

    // Legacy client without symbol keyboard support falls back to the standard list menu.
    {
      ctrl.setSymbolKeyboardSupported(false);
      assert(ctrl.handleKey(Press("`")));
      assert(!ctrl.isSymbolKeyboardOpen());
      assert(host.panelVisible && !host.panel.symbolKeyboard && !host.panel.rows.empty());
      assert(ctrl.handleKey(Special(ProjectKey::Key::kEscape)));
      ctrl.setSymbolKeyboardSupported(true);
    }

    // Safe file helper: rejects directory, invalid UTF-8, > 256 KB, and concurrent edit conflicts.
    {
      const std::string symPath = Utf8(dir / kSymbolKeyboardFile);
      const std::string dirPath = Utf8(dir / "not-a-file");
      std::filesystem::create_directories(dir / "not-a-file");
      std::string content;
      bool existed = false;
      assert(ReadSymbolKeyboardFile(dirPath, content, existed) == SymbolFileStatus::kReadError);

      {
        std::ofstream bad(dir / kSymbolKeyboardFile, std::ios::binary);
        bad << "[\xFF]\nq ★\n";
      }
      assert(ReadSymbolKeyboardFile(symPath, content, existed) == SymbolFileStatus::kInvalidUtf8);
      // ReloadSymbolTable does not mark loaded on failure, and recovers once broken file is removed.
      local.symbolTableLoaded = false;
      local.symbolTableStamp.reset();
      local.symbolTableFailedStamp.reset();
      ReloadSymbolTable(local);
      assert(!local.symbolTableLoaded && !local.symbolTableStamp.has_value());
      assert(local.symbolTable && !local.symbolTable->problem.empty());

      // Deleting the broken file immediately clears the error on next ReloadSymbolTable.
      std::filesystem::remove(dir / kSymbolKeyboardFile);
      ReloadSymbolTable(local);
      assert(local.symbolTableLoaded && local.symbolTable && local.symbolTable->problem.empty());
      assert(ReadSymbolKeyboardFile(symPath, content, existed) == SymbolFileStatus::kOk && !existed && content.empty());
      std::string huge(kMaxSymbolFileBytes + 1, 'a');
      assert(SaveSymbolKeyboardFile(symPath, content, existed, huge) == SymbolFileStatus::kTooLarge);

      // Concurrent editors: first save wins; second editor gets kConflict and never overwrites.
      const std::string v1 = "[A]\nq ★\n";
      const std::string v2 = "[B]\nq ☆\n";
      assert(SaveSymbolKeyboardFile(symPath, "", false, v1) == SymbolFileStatus::kOk);
      assert(SaveSymbolKeyboardFile(symPath, "", false, v2) == SymbolFileStatus::kConflict);
      assert(ReadSymbolKeyboardFile(symPath, content, existed) == SymbolFileStatus::kOk && existed && content == v1);
      // Deleting the file via ResetSymbolKeyboardFile while another editor holds v1 reports kConflict.
      assert(ResetSymbolKeyboardFile(symPath));
      assert(SaveSymbolKeyboardFile(symPath, v1, true, v2) == SymbolFileStatus::kConflict);
      assert(!std::filesystem::exists(dir / kSymbolKeyboardFile));
      assert(ResetSymbolKeyboardFile(symPath));  // idempotent when already absent

      // A directory at symbol-keyboard.txt causes FileStamp to return nullopt, yet ReloadSymbolTable
      // must detect it even from a previously loaded missing-file state and report a read problem.
      std::filesystem::create_directories(dir / kSymbolKeyboardFile);
      ReloadSymbolTable(local);
      assert(!local.symbolTableLoaded && local.symbolTable && !local.symbolTable->problem.empty());
      std::filesystem::remove_all(dir / kSymbolKeyboardFile);
      ReloadSymbolTable(local);
      assert(local.symbolTableLoaded && local.symbolTable && local.symbolTable->problem.empty());
    }
  }

  std::printf("ControllerTest passed\n");
  return 0;
}
