// What every session of the input method shares (Environment): the models, the user's words and
// choices, settings and the modes, with the functions that load and save them, and the client that
// writes Simplified Chinese.
#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/Client.h"
#include "common/LearningFile.h"
#include "common/Settings.h"
#include "common/SymbolKeyboard.h"
#include "common/Utf8.h"
#include "controller/RefineCoordinator.h"
#include "model/Bigram.h"
#include "model/CharModel.h"
#include "model/Lexicon.h"
#include "model/MixedWords.h"
#include "model/PersonalModel.h"
#include "model/SentenceModel.h"
#include "model/UserChoices.h"
#include "speech/Dictation.h"
#include "UserOverrideModel.h"

namespace ProjectKey {

// At startup, once: the 語音模型 chosen before kAutomaticSpeech (stored only once chosen) becomes every mode's,
// chosen by hand and saved so the settings windows show it; 台灣黑熊 without it downloaded becomes the Qwen3-ASR
// downloaded, as an install from before 台灣黑熊 has. downloaded(model): whether SpeechFolder(model) has a download.
inline void KeepSpeechModel(Settings& settings, const std::function<bool(int)>& downloaded) {
  std::optional<int> chosen = settings.stored(Setting::kSpeechModel);
  const Setting modes[] = {Setting::kSpeechChinese, Setting::kSpeechEnglish, Setting::kSpeechJapanese};
  if (!chosen || (*chosen != 0 && *chosen != 1) || settings.stored(Setting::kAutomaticSpeech)) return;
  for (Setting mode : modes) {
    if (settings.stored(mode)) return;
  }
  int model = *chosen == 0 && !downloaded(0) && downloaded(1) ? 1 : *chosen;
  settings.set(Setting::kAutomaticSpeech, 0);
  for (Setting mode : modes) settings.set(mode, model);
}

// The remembered choices, empty, with McBopomofo's capacity and 1.5-hour half-life;
// every platform starts from it and clears to it.
inline std::shared_ptr<McBopomofo::UserOverrideModel> NewUserModel() {
  return std::make_shared<McBopomofo::UserOverrideModel>(500, 5400.0);
}

enum class InputMode { kChinese, kEnglish, kJapanese };

class TypingStats;

// What every session shares: the models, settings and the 中/英 switch.
struct Environment {
  std::shared_ptr<Lexicon> lm;
  std::shared_ptr<const Bigram> bigram;
  std::shared_ptr<const CharModel> chars;
  std::shared_ptr<const SentenceModel> sentences;      // reranks whole sentences (Composer::setSentenceModel)
  std::shared_ptr<const SentenceModel> bidirectional;  // optional PKBM0001/PKBM0002 masked LM rescorer (bidir.bin)
  unsigned models = 0;  // counts UseNewestModels loads; controllers make a new composer when it changes
  std::shared_ptr<McBopomofo::UserOverrideModel> userModel;  // replaced by value to clear it
  // 日's, made beside userModel: forgetting a pick clears it whole, which Zhuyin's must outlive.
  std::shared_ptr<McBopomofo::UserOverrideModel> japaneseUserModel;
  // What the user typed, learned while choices are remembered (Setting::kRememberChoices) and
  // saved to personalPath after a commit, at most every kPersonalSaveSeconds and when a controller
  // deactivates; with an empty path it lives in memory only.
  std::shared_ptr<PersonalModel> personal;
  std::string personalPath;
  bool personalDirty = false;  // learned since the last save
  std::chrono::steady_clock::time_point personalSaved;
  // Persistent user correction memory (choices.txt, mode 0600, 14-day half-life).
  std::shared_ptr<UserChoices> userChoices;
  std::string userChoicesPath;
  std::shared_ptr<TypingStats> typingStats;
  bool userChoicesDirty = false;
  std::chrono::steady_clock::time_point userChoicesSaved;
  // Separate selection memory for romanized/pinyin input (pinyin-choices.txt beside choices.txt),
  // linked for shared word boosts while keeping context records local.
  std::shared_ptr<McBopomofo::UserOverrideModel> pinyinUserModel;
  std::shared_ptr<UserChoices> pinyinUserChoices;
  std::string pinyinUserChoicesPath;
  bool pinyinUserChoicesDirty = false;
  std::chrono::steady_clock::time_point pinyinUserChoicesSaved;
  // When the learning files were last read or written here: one the settings window changed since
  // is read again (ReloadLearning), its edit winning over what was learned since.
  std::optional<FileVersion> personalStamp, userChoicesStamp, pinyinUserChoicesStamp;
  // Taiwan mixed English+Chinese words and official brand/technical casing.
  std::shared_ptr<MixedWords> mixedWords;
  // The user's own words (Lexicon::loadUserPhrases), edited by the user in any text editor and
  // read again by the next composition after the file changes; empty for none. The words the
  // user never wants offered are in exclude-phrases.txt beside it.
  std::string userPhrasesPath;
  // The versions of the loaded files, phrases.txt and exclude-phrases.txt.
  std::optional<FileVersion> userPhrasesStamp, excludedPhrasesStamp;
  std::optional<FileVersion> japanesePhrasesStamp, japaneseExcludedStamp;  // 日's
  uint64_t userPhrasesVersion = 0;  // changes with each load
  Romanization userPhrasesRomanization = Romanization::kNone;  // the layout's they were read in (Lexicon::loadUserPhrases)
  // User-customizable keyboard symbol table (symbol-keyboard.txt beside phrases.txt, or symbolTablePath when set).
  std::string symbolTablePath;
  std::shared_ptr<const SymbolTable> symbolTable;
  bool symbolTableLoaded = false;
  std::optional<FileVersion> symbolTableStamp;
  std::optional<FileVersion> symbolTableFailedStamp;
  uint64_t symbolTableVersion = 0;
  Settings* settings = nullptr;
  // Whether text (letters and spaces) is English words; UseNewestModels makes it the bundled english-words.txt's.
  std::function<bool(const std::string&)> isEnglish;
  // Whether any English word starts with prefix (used to keep an in-progress English word from flashing Zhuyin).
  std::function<bool(const std::string&)> isEnglishPrefix;
  // Grid columns a candidate takes, 1 to kMaxGridColumns.
  std::function<int(const std::string&)> columnsSpannedBy;
  DictationState dictation;
  bool englishMode = false;  // one switch for all sessions, like a keyboard's own layout toggle
  // 日 (Setting::kJapanese): the lexicon is japanesePath's (japanese.txt beside the bundled models) and the
  // word pairs japanese-bigram.bin's beside it, read the first time the mode is switched to, so they cost
  // nothing until then.
  bool japaneseMode = false;
  // A lone Shift goes back to the mode typed in before this one, and Caps Lock from 英 to the other one last typed
  // in; Shift taps with no key or focus between go on through the others (shiftWalk: where the taps started, then
  // their first stop), like a system's recent input sources.
  InputMode typedIn = InputMode::kChinese, typedBefore = InputMode::kChinese;
  std::optional<std::pair<InputMode, InputMode>> shiftWalk;
  std::shared_ptr<Lexicon> japanese;
  std::shared_ptr<const Bigram> japaneseBigram;  // null without the file: words are then ranked alone
  std::shared_ptr<const SentenceModel> japaneseSentences;  // japanese-sentence.bin beside it, optional like the pairs
  std::string japanesePath;
  bool fullWidth = false;    // Shift+Space: letters, digits, symbols and spaces typed outside a composition are full-width
  bool capsLock = false;     // system Caps Lock state: distinguishes Ａ (uppercase) from ａ (lowercase) in English mode
  struct AppMode {
    InputMode language;
    bool fullWidth;
    bool traditional;
  };
  std::string modeApp;
  // What a game's chat (GameMode) goes back to once it ends or another app's field takes the focus, whichever is first.
  struct ChatMode {
    InputMode language;
    bool fullWidth;
  };
  std::optional<ChatMode> beforeChat;
  std::optional<bool> appTraditional;  // override the global script without writing settings on focus
  std::unordered_map<std::string, AppMode> appModes;
  // Traditional characters to Simplified ones, for Setting::kSimplified; null when the table is missing.
  std::shared_ptr<const std::unordered_map<char32_t, char32_t>> simplified;
  std::string tabKeycap = "Tab";  // the key the conversion previews end with
  std::string backspaceKeycap = "Backspace";  // the key that takes back the exclusion, named in the notice
  std::string deleteKeycap = "Delete";  // the key that excludes the selected candidate, as the proof row shows it
  std::string shiftTabKeycap = "Shift+Tab";  // the proof row's, while Tab offers English
  // macOS lets the app type a key the input method returns; TSF does not
  // deliver a key once its test phase handed it on, so there the input method types it.
  bool appTypesUnhandledKeys = false;
  // The system has a switch of its own to and from 英 (Controller::setOpen), whatever the settings' switches are.
  bool systemSwitch = false;
  // While a syllable is open, the Tab hint goes to Client::showHint and the panel keeps
  // the guess in its proof row.
  bool hintWindow = false;
  // The candidates stay open while typing (iOS): the syllable still open shows as its Zhuyin even
  // while choosing, and choosing starts at the first candidate.
  bool candidatesAlwaysOpen = false;
  // Reranks in the background once the front end sets its post (Controller::refine), for every controller of
  // the environment and its copies. Its job reads the models, the learned words and the lexicon above: what
  // changes them stops it first (cancelAndWait).
  std::shared_ptr<RefineCoordinator> refines = std::make_shared<RefineCoordinator>();
};

// Whether 繁體中文 is on: itself, or as the one left when 簡體中文 and 日文 are off too.
inline bool TraditionalOn(const Settings& settings) {
  return settings.flag(Setting::kTraditionalChinese) || (!settings.flag(Setting::kSimplified) && !settings.flag(Setting::kJapanese));
}

// Whether there is a 中 to switch to: 繁體中文 or 簡體中文 on.
inline bool ChineseOn(const Settings& settings) {
  return TraditionalOn(settings) || settings.flag(Setting::kSimplified);
}

// Whether 繁/簡 can be switched (Controller::toggleSimplified): both on.
inline bool SwitchesScript(const Settings& settings) {
  return settings.flag(Setting::kSimplified) && TraditionalOn(settings);
}

// Whether what goes to the app is in Simplified Chinese: 簡體中文 on and not switched to Traditional, or alone.
inline bool WritesSimplified(const Settings& settings) {
  return settings.flag(Setting::kSimplified) && (!settings.flag(Setting::kTraditional) || !TraditionalOn(settings));
}

inline bool WritesSimplified(const Environment& env) {
  if (env.appTraditional && SwitchesScript(*env.settings)) return !*env.appTraditional;
  return WritesSimplified(*env.settings);
}

// Traditional and Simplified share one mode. Shift can switch 中 and 日 without 英.
inline bool CanSwitchModes(const Settings& settings) {
  return settings.flag(Setting::kEnglishMode) || (ChineseOn(settings) && settings.flag(Setting::kJapanese));
}

inline bool SwitchesMode(const Settings& settings, Setting toggle) {
  return settings.flag(toggle) && (toggle == Setting::kShiftToggle ? CanSwitchModes(settings) : settings.flag(Setting::kEnglishMode));
}

// Whether 英文模式 is currently active: enabled in settings and switched to 英.
inline bool EnglishModeActive(const Environment& env) {
  return env.englishMode && env.settings && env.settings->flag(Setting::kEnglishMode);
}

// Whether 日 is the mode: switched to, or with no 中 to be in, and not turned off since. With 日 alone, true before the
// first composition reads its lexicon.
inline bool JapaneseModeChosen(const Environment& env) {
  return !EnglishModeActive(env) && env.settings && env.settings->flag(Setting::kJapanese) &&
         (env.japaneseMode || !ChineseOn(*env.settings));
}

// Whether 日 is what is typed: its mode, with its lexicon read.
inline bool JapaneseModeActive(const Environment& env) { return env.japanese && JapaneseModeChosen(env); }

// Only automatic selection falls back to the other model when the chosen one fails to load (ChooseSpeechModel).
inline constexpr int kAutomaticSpeech = 2;

// The model dictation in mode asks for (Setting::kAutomaticSpeech): kSpeechModel's numbers, or kAutomaticSpeech.
inline int SpeechPolicy(const Settings& settings, InputMode mode) {
  if (settings.flag(Setting::kAutomaticSpeech)) return kAutomaticSpeech;
  Setting chosen = mode == InputMode::kChinese ? Setting::kSpeechChinese
                   : mode == InputMode::kEnglish ? Setting::kSpeechEnglish
                                                 : Setting::kSpeechJapanese;
  return std::clamp(settings.get(chosen), 0, 1);
}

// The model policy picks in mode, -1 for none. With one downloaded every mode uses it, chosen by hand or not:
// the settings offer the choice only with both.
inline int ResolveSpeechModel(int policy, InputMode mode, bool bear, bool qwen) {
  if (policy != 0 && policy != 1 && policy != kAutomaticSpeech) return -1;
  if (bear != qwen) return bear ? 0 : 1;
  if (!bear) return -1;
  return policy == kAutomaticSpeech ? (mode == InputMode::kChinese ? 0 : 1) : policy;
}

inline InputMode CurrentMode(const Environment& env) {
  return EnglishModeActive(env) ? InputMode::kEnglish : JapaneseModeActive(env) ? InputMode::kJapanese : InputMode::kChinese;
}

// What a recording started now listens with, decided as it starts so a switch while recording waits for the next:
// model, -1 for none downloaded; and, chosen automatically with both downloaded, the other, should model not load.
struct SpeechChoice {
  int model = -1;
  int fallback = -1;
};
inline SpeechChoice ChooseSpeechModel(const Environment& env, bool bear, bool qwen) {
  InputMode mode = CurrentMode(env);
  int policy = SpeechPolicy(*env.settings, mode);
  int model = ResolveSpeechModel(policy, mode, bear, qwen);
  return {model, policy == kAutomaticSpeech && bear && qwen ? 1 - model : -1};
}

// The keyboard layout typed with: 簡體中文's own while Simplified is written, kKeyboardLayout otherwise.
inline int KeyboardLayoutInUse(const Environment& env) {
  const Settings& settings = *env.settings;
  int simplified = settings.get(Setting::kSimplifiedKeyboardLayout);
  return WritesSimplified(env) && simplified >= 0 ? simplified : settings.get(Setting::kKeyboardLayout);
}

// The romanization Setting::kKeyboardLayout names from 5 on; none for the Zhuyin layouts.
inline Romanization RomanizationOf(int keyboardLayout) {
  return keyboardLayout >= 5 && keyboardLayout <= 4 + kRomanizations ? static_cast<Romanization>(keyboardLayout - 4) : Romanization::kNone;
}

// Whether Caps Lock currently capitalizes English letters (on, and not repurposed as the 中/英 switch).
inline bool CapsLockCapitalizes(const Environment& env) {
  return env.capsLock && (!env.settings || !SwitchesMode(*env.settings, Setting::kCapsLockToggle));
}

// The badge's text: the language, optional width and, with 簡體中文 on, the script: ㄅ半, ａ半, Ａ全簡, ㄅ半繁, or
// 拼半 with a romanization. Ａ/ａ are full-width so every character is 3 bytes in UTF-8 and equally wide.
inline std::string ModeLabel(const Environment& env, bool forceLatin = false) {
  const char* chinese = RomanizationOf(KeyboardLayoutInUse(env)) == Romanization::kNone ? "ㄅ" : "拼";
  bool japanese = !forceLatin && JapaneseModeActive(env);
  std::string label = (forceLatin || EnglishModeActive(env)) ? (CapsLockCapitalizes(env) ? "Ａ" : "ａ") : japanese ? "あ" : chinese;
  if (env.settings->flag(Setting::kFullWidthToggle) && env.settings->flag(Setting::kShowWidthFill)) {
    label += (!forceLatin && env.fullWidth) ? "全" : "半";
  }
  if (env.settings->flag(Setting::kSimplified) && !japanese) label += WritesSimplified(env) ? "簡" : "繁";
  return label;
}

// Forgets what the user chose and typed, in memory and in the saved file; with clearStats, also
// the typing counts in memory once their file is gone.
void ClearChoices(Environment& env, bool clearStats = false);
// Empties the short-term models beside choices.txt, which may hold a choice deleted from it.
void ClearRecentChoices(Environment& env);
// Forgets only romanized/pinyin selection memory without affecting Zhuyin's.
void ClearPinyinChoices(Environment& env);
// pinyin-choices.txt, beside Environment::userChoicesPath.
std::string PinyinUserChoicesPath(const Environment& env);
// exclude-phrases.txt, beside Environment::userPhrasesPath.
std::string ExcludedPhrasesPath(const Environment& env);
// 日's own words and those it excludes, beside them too, with kana readings ("漢字 か-ん-じ").
std::string JapanesePhrasesPath(const Environment& env);
std::string JapaneseExcludedPath(const Environment& env);
// Reads choices.txt, pinyin-choices.txt and personal.txt again when another program (the settings
// window, LearningRecords) changed them, dropping what was learned here since the last save.
void ReloadLearning(Environment& env);
// Starts keeping what is learned in the files of folder, adding what was learned in memory before
// they could be read. Does nothing once attached.
void AttachLearning(Environment& env, const std::string& folder);
// Loads Environment::userPhrasesPath into the lexicon when it was written since the last load,
// or was removed, and likewise 日's (JapanesePhrasesPath) into Environment::japanese once that is read.
void ReloadUserPhrases(Environment& env);
// symbol-keyboard.txt, beside Environment::userPhrasesPath.
std::string SymbolTablePath(const Environment& env);
// Loads symbol-keyboard.txt when it changed on disk; never overwrites a broken file.
void ReloadSymbolTable(Environment& env);

// The user's own words (phrases.txt), newest first, that the speech model is asked to spell as they do.
std::vector<std::string> DictationWords(const Environment& env);

// OpenCC's table of Traditional characters to Simplified ones (core/data/TSCharacters.txt), each to
// its first: one-to-one, and only where the UTF-16 length stays, so a composition's caret and
// ranges hold as they are. Null when the file cannot be read.
std::shared_ptr<const std::unordered_map<char32_t, char32_t>> LoadSimplified(const std::string& path);
std::string ToSimplified(const std::unordered_map<char32_t, char32_t>& table, const std::string& text);

// What the controller does to the app, its text in Simplified Chinese while Setting::kSimplified is
// on. The controller itself keeps to Traditional Chinese, which the dictionary and models are in.
class SimplifiedClient final : public Client {
 public:
  SimplifiedClient(const Environment& env, Client& app) : env_(env), app_(app) {}
  void insertText(const std::string& text) override { app_.insertText(convert(text)); }
  void setComposition(const Composition& composition) override;
  void showPanel(const PanelContent& content) override { app_.showPanel(convert(content)); }
  void hidePanel() override { app_.hidePanel(); }
  void showIndicator(const std::string& label) override { app_.showIndicator(label); }
  void beep() override { app_.beep(); }
  std::string textBeforeCaret() override { return app_.textBeforeCaret(); }
  bool knowsTextBeforeCaret() const override { return app_.knowsTextBeforeCaret(); }
  bool hasSelection() const override { return app_.hasSelection(); }
  bool pointerHidden() const override { return app_.pointerHidden(); }
  void showHint(const PanelContent& content) override { app_.showHint(convert(content)); }
  void hideHint() override { app_.hideHint(); }
  void showDictation(const DictationView& view) override { app_.showDictation(view); }
  bool dictate(DictationStep step) override { return app_.dictate(step); }

 private:
  bool on() const;
  std::string convert(const std::string& text) const;
  PanelContent convert(const PanelContent& content) const;
  const Environment& env_;
  Client& app_;
};

// Loads data.txt, bigram.bin and chars.bin from ModelsDirectory(bundled, downloaded) (Models.h)
// into env, at start and after the settings window downloads a release; controllers switch on
// their next composition. Then removes the downloaded releases it did not choose, except one still
// downloading. False, leaving env as it was, when that folder's data.txt cannot be loaded.
bool UseNewestModels(Environment& env, const std::string& bundled, const std::string& downloaded);

// Idle duration before desktop platforms return clean read-only model pages via ReleaseModelPages.
inline constexpr int kIdleReleaseSeconds = 60;

// Gives back the pages of env's model files that composers keep between compositions
// (FileReads::kComposersKeepPages), for the platform to call once typing pauses or memory runs short.
void ReleaseModelPages(const Environment& env);

// Makes 拼音's own choice memory, beside Zhuyin's, the first time a romanized layout is used.
void EnsurePinyinLearning(Environment& env);

}  // namespace ProjectKey
