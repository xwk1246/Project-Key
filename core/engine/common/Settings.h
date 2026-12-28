// The input method's settings, which every platform stores and every settings window edits.
#pragma once

#include <cctype>
#include <optional>
#include <string>
#include <string_view>

namespace ProjectKey {

// Settings, stored by the platform (the registry on Windows). Same names as
// the macOS NSUserDefaults keys.
enum class Setting {
  kProofPreview,        // proof row while typing: 0 always, 1 when doubtful, 2 off
  kChoosingProof,       // proof row while choosing, same values
  kProofPreviewLastOn,  // the mode ⌃⇧P turns back on; absent until first toggled
  kChoosingProofLastOn,
  kAbbreviated,         // 簡拼: a lone symbol stands for a syllable, and a key that cannot extend the open one starts the next
  kOmitTones,           // without 簡拼, a Zhuyin key in the place a whole syllable ends in starts the next, instead of replacing it
  kFuzzySounds,         // 近似音: a word of ㄓ/ㄗ, ㄔ/ㄘ, ㄕ/ㄙ, ㄣ/ㄥ or ㄢ/ㄤ swapped is offered as well
  kRememberChoices,     // the user override model
  kShiftToggle,         // a lone Shift switches 中/英
  kFullWidthToggle,     // Shift+Space switches full-width
  kCapsLockToggle,      // Caps Lock switches 中/英 and letters stay lowercase
  kEnglishToZhuyin,     // that Tab turns Zhuyin typed in 英 into a composition
  kZhuyinToEnglish,     // and English typed in 中 back into English
  kAppearance,          // candidate window: 0 dark; Windows 1 Acrylic, 2 Mica, 3 Mica Alt, 4 light, 5 自動 (as the system is);
                        // macOS and Linux 1 Liquid Glass or blur, 2 light, 3 自動
  kCandidatePosition,   // candidates for the word: 0 after the cursor (Windows), 1 before it (macOS)
  kNextDoubtful,        // picking a candidate moves on to the next doubtful word
  kKeypadPicks,         // the keypad's digits pick from the row shown while typing
  kGridColumns,         // candidates per row: 0 to 3 for 6 to 9 columns
  kRowWidth,            // 候選列寬度: 0 自動, the row shown folded packs its candidates at their own width; 1 固定, always on the grid's
  kKeyboardLayout,      // 0 大千, 1 倚天, 2 許氏, 3 倚天 26 鍵, 4 IBM; from 5 the romanizations in Romanization's
                        // order: 5 漢語拼音 to 15 德式拼音, then 16 微軟雙拼 to 23 國標雙拼
  kDictation,           // 語音輸入: holding the right Alt (Option) key records, and what was said is typed (SpeechModel.h)
  kSimplified,          // 簡體中文: the switch between 繁 and 簡 is offered, and what goes to the app is Simplified (SimplifiedClient) unless kTraditional
  kSimplifiedToggle,    // the platform's shortcut switches kTraditional
  kCheckForUpdates,     // the input method asks GitHub for a newer release at start and daily, and its menu offers it
  kTraditional,         // with 簡體中文 on, switched to Traditional by the shortcut or the input menu
  kSimplifiedKeyboardLayout,  // 簡體中文's keyboard layout, in kKeyboardLayout's values; -1, the default, for kKeyboardLayout's
  kThemeColor,          // 主題色, Metrics::Colors::ThemeColor: 0 青綠 to 6 石墨, 7 the system's accent, 8 kCustomThemeColor
  kCustomThemeColor,    // the user's own 主題色, 0xRRGGBB
  kEnglishMode,         // 英文: include English in language switching
  kModePerApp,          // each app keeps its language, script and width (Controller::showMode); off, one mode for all
  kShowModeOnFocus,     // display the current input mode when a field takes focus
  kInputWindow,         // 獨立輸入視窗: the sentence shows only in the panel's proof row, and the app a placeholder (Controller::refresh)
  kInputWindowScale,    // 獨立輸入視窗縮放比例: scale percent (80 to 200) for the separate input window alone
  kBadgeColor,          // 切換提示色, Metrics::Colors::BadgeColor; 9, the default, follows kThemeColor
  kCustomBadgeColor,    // the user's own 切換提示色, 0xRRGGBB
  kVertical,            // 候選字排列 直式: a page of kGridColumns' count, one per line; ↑↓ move, ←→ turn pages, never unfolds
  kJapanese,            // 日文: 0 off; 1 romaji, 2 Zhuyin, 3 JIS かな: Shift switches among 中, 英 and 日, Caps Lock between 英 and
                        // the other; in 日 they type kana (shi or ㄒㄧ: し) that japanese.txt's words take the place of
  kSpaceAction,         // 空白鍵, with a composition and no syllable pending (one pending takes it as the first tone):
                        // 0 選字 opens the candidates, 1 輸入空白 commits and types a space, 2 送出整句 commits as Tab does,
                        // 3 無動作 does nothing
  kReturnAction,        // Enter 鍵, with a composition: 0 原樣送出 sends it as shown (pinyin's letters, an untoned syllable's
                        // Zhuyin), 1 送出整句 commits as Tab does
  kSpeechModel,         // 語音模型 every mode dictated with before kAutomaticSpeech, each downloaded into a folder of its
                        // own (SpeechFolder): 0 台灣黑熊 BlackBear-ASR, 1 Qwen3-ASR; KeepSpeechModel moves it into kSpeechChinese's
  kEmojiList,           // 表情符號表: ~ opens the emoji groups; off, it types ～ as any punctuation. A platform with a
                        // key of its own for them turns this off and sets KeyEvent::emojiList
  kWheelScroll,         // 滾輪捲動候選列: the wheel over the candidate window moves a row at a time (scrollCandidates);
                        // off on Windows, which does not offer it yet
  kTypingCandidates,    // show a row of candidates before the user explicitly starts choosing
  kBoBan,               // ㄅ半: choose and commit one Zhuyin syllable at a time
  kShowWidthFill,       // fill the floating mode badge according to character width
  kTraditionalChinese,  // 繁體中文: typed in 中; with 簡體中文 and 日文, at least one is on (TraditionalOn)
  // 拼音: the syllables the composition keeps open to correction, the words before them sent as typing
  // goes on; 0 keeps them all.
  kCompositionLimit,
  kDigitPicks,  // 拼音: the digit row picks from the row shown while typing, instead of typing tones
  kJuche,       // 主體紀元: dates and years also offer North Korea's era (Lexicon::setJuche)
  kEnglishPhraseFirst,  // 整段英文優先: English whose first word also spells a first-tone syllable (up next) is offered
                        // whole before the reading of that word as Chinese (因next); off, after it
  kTypingStats,         // local aggregates only, off by default
  kStatsShape,          // ANSI, ISO or JIS
  kStatsLegends,        // default, US, German, French, Japanese or blank
  kSwitchLife,          // presses per key before a reminder, 0 disables it
  kControlPunctuation,  // 標點組合鍵: 0 Shift, as macOS' Zhuyin; 1 Ctrl, as Microsoft 注音: in 中, Ctrl with , . ' ; /
                        // and Ctrl+Shift with 1 / ; type full-width punctuation (Composer::insertPunctuation),
                        // and in Zhuyin Shift's < > " ? : ! are those marks, as wide as kHalfWidthPunctuation has them
  kAddWordCursor,       // 加詞後游標: after Shift+arrow + Enter adds a word: 0 移到選取尾端, 1 移到句尾, 2 停在原地
  kShuangpinKeys,       // 雙拼顯示按鍵: the composition shows 雙拼's keys as typed, run together, not their 漢語拼音
  kSelectionKeys,       // 選字鍵, the keys picking from the selection's row while choosing: 0 123456789, 1 asdfghjkl,
                        // 2 asdfgzxcvb, 3 自訂, Settings::customSelectionKeys (SelectionKeys)
  kShowModeBadge,       // 顯示切換提示: the floating badge of the input mode (ModeLabel) as it switches or a field takes focus
  kTabSwitchesMode,     // 轉換後切換語言: Tab turning 中 or 日 into English (kZhuyinToEnglish) switches to 英, and
                        // English into 中 or 日 (kEnglishToZhuyin) to that; off, 中 or 日 stays after the English, and
                        // 英 returns once the composition Tab made of English is sent or dropped
  kMixedInput,          // 中英混打: inline English and mixed Chinese+English words (USB線, CP值, GitHub) while typing Chinese
  kJapanesePrivate,      // Disable learning, typing statistics and reconversion in Japanese.
  kJapaneseTraditional,  // Show kana until explicit conversion.
  kShiftSide,            // 切換語言的 Shift, with kShiftToggle on: the ShiftKey whose tap switches; the other side's taps do not
  kHalfWidthPunctuation,  // 標點寬度: in 中, a mark with a half-width form (HalfWidthPunctuation) goes into the composition
                          // 0 as it is, 1 in that form, 2 自訂: in that form if kHalfWidthMarks has it (TypesHalfWidth)
  kHalfWidthMarks,        // 自訂標點寬度: a bit per kWidthMarks, 1 for half-width
  kBackslashKey,         // \ 鍵輸入反斜線: in 中, the \ key types itself; off, it types 、, as Apple's Zhuyin keyboard prints
  kSymbolKeyboard,       // 鍵盤式符號表: ` opens the 4-row keyboard symbol table (SymbolKeyboard); off, McBopomofo's symbol list
  kCjkSpacing,           // 中英間加空格: what a composition sends in 中 has a space between Han and ASCII letters or digits (CjkSpaced)
  kZhuyinReconversion,   // 送出後重選注音詞: Shift+Backspace right after a Zhuyin sentence is sent reselects a word of it (InPlaceReview)
  kAutomaticSpeech,     // 依輸入模式自動選擇: dictation listens with 台灣黑熊 in 中, Qwen3-ASR in 英 and 日; off, with the
                        // model kSpeechChinese, kSpeechEnglish or kSpeechJapanese names for the mode, in kSpeechModel's
                        // numbers. Either way, with one downloaded, with that one (ResolveSpeechModel)
  kSpeechChinese,
  kSpeechEnglish,
  kSpeechJapanese,
  kGameMode,            // 遊戲模式: in a game the input method takes no key until its chat is open (GameMode)
  kOcr,                 // 螢幕取字（OCR）: Shottr-style region capture for on-device text & QR recognition
  kOcrAction,           // 辨識後動作 (OcrAction): 0 複製到剪貼簿, 1 複製並輸入至游標處, 2 僅輸入至游標處
  kOcrKeepLineBreaks,   // 保留換行: preserve line breaks by default (toggleable per capture in the Toast)
  kOcrQrCode,           // 同時辨識 QR Code: decode QR codes in the selected area
  kOcrEngine,           // 辨識引擎 (OcrEngineMode): 0 系統內建, 1 本機離線模型
  kCount,               // not a setting: how many there are, for a platform that registers every default
};

// Setting::kShiftSide's values, and which Shift a platform reports (Controller::handleShift); kEither when it
// cannot tell, which any kShiftSide takes.
enum class ShiftKey { kEither, kLeft, kRight };

// The folder, under the platform's user data, of the speech model Setting::kSpeechModel names; the
// settings windows download it from <folder>-YYYY-MM-DD releases.
inline const char* SpeechFolder(int model) { return model == 1 ? "speech" : "blackbear"; }

class Settings {
 public:
  virtual ~Settings() = default;
  virtual std::optional<int> stored(Setting setting) const = 0;
  virtual void set(Setting setting, int value) = 0;
  int get(Setting setting) const { return stored(setting).value_or(DefaultValue(setting)); }
  bool flag(Setting setting) const { return get(setting) != 0; }
  static int DefaultValue(Setting setting);
  static const char* Name(Setting setting);
  // 自訂選字鍵, as typed, stored as text under kCustomSelectionKeys; empty where the platform has none.
  virtual std::string customSelectionKeys() const { return {}; }
  // The apps 遊戲模式 knows (GameApps.h), stored as text under kGameApps; nothing where the platform has none.
  virtual std::string gameApps() const { return {}; }
  virtual void setGameApps(const std::string&) {}
};

// 自訂標點寬度's marks: full-width, half-width, name. A mark's bit in kHalfWidthMarks is its place here, so new
// ones go last. The first kPunctuationMarks are 標點, the rest 符號.
inline constexpr const char* kWidthMarks[][3] = {
    {"，", ",", "逗號"}, {"。", ".", "句號"}, {"；", ";", "分號"}, {"：", ":", "冒號"}, {"？", "?", "問號"},
    {"！", "!", "驚嘆號"}, {"（）", "()", "括號"},
    {"＠", "@", "At 符號"}, {"＃", "#", "井號"}, {"＄", "$", "錢號"}, {"％", "%", "百分號"}, {"＆", "&", "And 符號"},
    {"＊", "*", "星號"}, {"＋", "+", "加號"}, {"＝", "=", "等號"}, {"｜", "|", "直線"}, {"～", "~", "波浪號"},
    {"＿", "_", "底線"}, {"＜＞", "<>", "角括號"}, {"＂", "\"", "雙引號"},
};
// The nth character of a mark, half-width or full: （ and ） have a button each, which switch together, as ＜ and ＞.
inline std::string WidthMarkCharacter(const char* const (&mark)[3], bool half, size_t n) {
  return half ? std::string(1, mark[1][n]) : std::string(mark[0] + 3 * n, 3);  // full-width ones are 3 bytes of UTF-8
}
inline constexpr int kPunctuationMarks = 7;
inline constexpr int kDefaultHalfWidthMarks = 0xfff80;  // 符號

// Whether 標點寬度 types a mark as half, its half-width form. 自訂 leaves one not in kWidthMarks full-width.
inline bool TypesHalfWidth(const Settings& settings, std::string_view half) {
  int width = settings.get(Setting::kHalfWidthPunctuation);
  if (width != 2) return width != 0;
  int bit = 1;
  for (const auto& mark : kWidthMarks) {
    if (std::string_view(mark[1]).find(half) != std::string_view::npos) return (settings.get(Setting::kHalfWidthMarks) & bit) != 0;
    bit <<= 1;
  }
  return false;
}

inline constexpr char kCustomSelectionKeys[] = "CustomSelectionKeys";

// What is wrong with 自訂選字鍵, for the settings windows to say; empty when the keys can pick: nine
// different letters or digits, either case.
inline std::string SelectionKeysError(const std::string& keys) {
  for (size_t i = 0; i < keys.size(); i++) {
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(keys[i])));
    if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) return "只能用英文字母和數字";
    for (size_t j = 0; j < i; j++) {
      if (std::tolower(static_cast<unsigned char>(keys[j])) == c) return std::string(1, c) + " 重複";
    }
  }
  if (keys.size() != 9) return "需要 9 個鍵，目前 " + std::to_string(keys.size()) + " 個";
  return {};
}

// The keys picking from the selection's row while choosing (#56), in column order; as many as the row's
// columns pick. The row shown while typing keeps the digits, the letters then typing Zhuyin or pinyin.
// 自訂 keys that cannot pick fall back to the digits.
inline std::string SelectionKeys(const Settings& settings) {
  switch (settings.get(Setting::kSelectionKeys)) {
    case 1: return "asdfghjkl";
    case 2: return "asdfgzxcvb";
    case 3:
      if (std::string keys = settings.customSelectionKeys(); SelectionKeysError(keys).empty()) {
        for (char& c : keys) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return keys;
      }
      break;
  }
  return "123456789";
}

}  // namespace ProjectKey
