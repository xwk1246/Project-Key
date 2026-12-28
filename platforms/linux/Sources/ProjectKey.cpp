#include "../Settings/Messages.h"
// The Fcitx5 addon: each input context gets a Controller (core/engine), whose
// composition becomes the preedit. Its candidates, proof row and 中／英 badge go
// into Project Key's own windows (Panel.cpp), which look like the macOS and
// Windows ones: on X11, and on Wayland for apps that reach Fcitx5 through the
// compositor's input method (Wayland's text input). Where they cannot go at the
// caret, they go into Fcitx5's input panel and follow its theme.
#include <dbus_public.h>
#include <fcitx-config/configuration.h>
#include <fcitx-config/enum.h>
#include <fcitx-config/iniparser.h>
#include <fcitx-utils/dbus/objectvtable.h>
#include <fcitx-utils/eventdispatcher.h>
#include <fcitx-utils/i18n.h>
#include <fcitx-utils/color.h>
#include <fcitx-utils/log.h>
#include <fcitx-utils/misc.h>
#include <fcitx-utils/utf8.h>
#include <fcitx/action.h>
#include <fcitx/addonfactory.h>
#include <fcitx/addonmanager.h>
#include <fcitx/candidatelist.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputcontextmanager.h>
#include <fcitx/inputcontextproperty.h>
#include <fcitx/inputmethodengine.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>
#include <fcitx/statusarea.h>
#include <fcitx/text.h>
#include <fcitx/userinterfacemanager.h>
#include <fcntl.h>
#include <notifications_public.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
#define explicit xkb_explicit  // xkb.h names a field explicit, a keyword in C++
#include <xcb/xkb.h>
#undef explicit

#include <algorithm>
#include <array>
#include <map>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <cctype>
#include <cerrno>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef PROJECTKEY_ADVANCED_MODEL
#include <signal.h>

#include "speech/DictationPreview.h"
#include "speech/Microphone.h"
#include "speech/SpeechProtocol.h"
#endif
#include "controller/Controller.h"
#include "controller/InPlaceReview.h"
#include "CommitBatch.h"
#include "DictationShortcut.h"
#include "common/CaretTracker.h"
#include "common/InputMenu.h"
#include "common/Update.h"
#include "Panel.h"
#include "../Settings/Rows.h"

namespace ProjectKey {

namespace {

bool PrefixRefineEnabled() {
  static const char* value = std::getenv("PK_REFINE_PREFIX");
  static const bool enabled = value && std::strcmp(value, "1") == 0;
  return enabled;
}

constexpr char kConfigPath[] = "conf/projectkey.conf";
constexpr uint64_t kFirstUpdateCheckUs = 60000000;  // a minute after Fcitx5 starts
// Dictation's key is taken only where the speech model can run: built with llama.cpp.
#ifdef PROJECTKEY_ADVANCED_MODEL
constexpr bool kDictates = true;
#else
constexpr bool kDictates = false;
#endif
constexpr uint64_t kFocusCaretUs = 300000;  // how long after taking the focus an app's caret is still waited for
constexpr uint64_t kDictationTickUs = 33000;  // the bars move about 30 times a second

enum class ProofMode { Always, WhenDoubtful, Off };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(ProofMode, N_("永遠"), N_("有可疑字時"), N_("關閉"));
enum class GridColumns { Six, Seven, Eight, Nine };  // Setting::kGridColumns: 6 to 9 columns
FCITX_CONFIG_ENUM_NAME_WITH_I18N(GridColumns, N_("6"), N_("7"), N_("8"), N_("9"));
#define PROJECTKEY_LAYOUTS Standard, ETen, Hsu, ETen26, IBM, Hanyu, Secondary, Yale, Hualuo, Universal, WadeGiles, Gwoyeu, \
    Latinxua, Postal, EFEO, Lessing, Microsoft, Sogou, Xiaohe, Ziranma, Ziguang, ZhinengABC, PinyinJiajia, Guobiao
#define PROJECTKEY_LAYOUT_NAMES N_("大千"), N_("倚天"), N_("許氏"), N_("倚天 26 鍵"), N_("IBM"), N_("漢語拼音"), N_("注音二式"), \
    N_("耶魯拼音"), N_("華羅拼音"), N_("通用拼音"), N_("威妥瑪拼音"), N_("國語羅馬字"), N_("拉丁化新文字"), N_("郵政式拼音"), \
    N_("法式拼音"), N_("德式拼音"), N_("微軟雙拼"), N_("搜狗雙拼"), N_("小鶴雙拼"), N_("自然碼雙拼"), N_("紫光雙拼"), \
    N_("智能 ABC 雙拼"), N_("拼音加加雙拼"), N_("國標雙拼")
enum class KeyboardLayout { PROJECTKEY_LAYOUTS };  // Setting::kKeyboardLayout
FCITX_CONFIG_ENUM_NAME_WITH_I18N(KeyboardLayout, PROJECTKEY_LAYOUT_NAMES);
// Setting::kSimplifiedKeyboardLayout, one more than its value: Same for -1.
enum class SimplifiedKeyboardLayout { Same, PROJECTKEY_LAYOUTS };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SimplifiedKeyboardLayout, N_("與繁體相同"), PROJECTKEY_LAYOUT_NAMES);
enum class PunctuationWidth { Full, Half, Custom };  // Setting::kHalfWidthPunctuation
FCITX_CONFIG_ENUM_NAME_WITH_I18N(PunctuationWidth, N_("全形"), N_("半形"), N_("自訂"));
enum class SpaceAction { Choose, Space, Commit, Nothing };  // Setting::kSpaceAction
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SpaceAction, N_("選字"), N_("輸入空白"), N_("送出整句"), N_("無動作"));
enum class ReturnAction { AsShown, Commit };  // Setting::kReturnAction
FCITX_CONFIG_ENUM_NAME_WITH_I18N(ReturnAction, N_("原樣送出"), N_("送出整句"));
enum class AddWordCursor { SelectionEnd, CompositionEnd, Stay };  // Setting::kAddWordCursor
FCITX_CONFIG_ENUM_NAME_WITH_I18N(AddWordCursor, N_("移到選取尾端"), N_("移到句尾"), N_("停在原地"));
enum class SelectionKeys { Digits, HomeRow, LeftHand, Custom };  // Setting::kSelectionKeys, as SelectionKeys names them
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SelectionKeys, N_("123456789"), N_("asdfghjkl"), N_("asdfgzxcvb"), N_("自訂"));
enum class ShiftSide { Either, Left, Right };  // Setting::kShiftSide, as ShiftKey
FCITX_CONFIG_ENUM_NAME_WITH_I18N(ShiftSide, N_("左右皆可"), N_("左 Shift"), N_("右 Shift"));
enum class PunctuationKey { Shift, Ctrl };  // Setting::kControlPunctuation
FCITX_CONFIG_ENUM_NAME_WITH_I18N(PunctuationKey, N_("Shift"), N_("Ctrl"));
enum class RowWidth { Auto, Fixed };  // Setting::kRowWidth
FCITX_CONFIG_ENUM_NAME_WITH_I18N(RowWidth, N_("自動"), N_("固定"));
enum class Arrangement { Horizontal, Vertical };  // Setting::kVertical
FCITX_CONFIG_ENUM_NAME_WITH_I18N(Arrangement, N_("橫式"), N_("直式"));
enum class CandidatePosition { AfterCursor, BeforeCursor };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(CandidatePosition, N_("游標後"), N_("游標前"));
// Setting::kAppearance, macOS's numbers: the dark window, a tint over the blurred windows behind it,
// the light window, and light or dark as the desktop is. The config keeps the names.
enum class Appearance { Dark, Blur, Light, Auto };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(Appearance, N_("深色"), N_("模糊"), N_("淺色"), N_("自動"));
// Setting::kJapanese's numbers: what 日 is typed in.
enum class Japanese { Off, Romaji, Zhuyin, Kana };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(Japanese, N_("關閉"), N_("羅馬字"), N_("注音"), N_("かな"));
// Setting::kSpeechChinese, kSpeechEnglish and kSpeechJapanese's numbers: what dictation listens with (SettingsRows::kSpeechModels).
enum class SpeechModelChoice { BlackBear, Qwen3ASR };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(SpeechModelChoice, N_("台灣黑熊"), N_("Qwen3-ASR"));
// Setting::kOcrAction (OcrAction) and Setting::kOcrEngine (OcrEngineMode).
enum class OcrActionChoice { Copy, CopyAndInsert, Insert };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(OcrActionChoice, N_("複製到剪貼簿"), N_("複製並輸入至游標處"), N_("僅輸入至游標處"));
enum class OcrEngineChoice { Native, Model };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(OcrEngineChoice, N_("系統內建"), N_("本機離線模型"));
// Setting::kThemeColor, in Metrics::Colors::ThemeColor's order.
enum class ThemeColor { Teal, Blue, Purple, Pink, Orange, Green, Graphite, System, Custom };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(ThemeColor, N_("青綠"), N_("藍"), N_("紫"), N_("粉"), N_("橘"), N_("綠"), N_("石墨"), N_("跟隨系統"), N_("自訂"));
// Setting::kBadgeColor, in Metrics::Colors::BadgeColor's order: ThemeColor's, then two of its own.
enum class BadgeColor { Teal, Blue, Purple, Pink, Orange, Green, Graphite, System, Custom, FollowTheme, Monochrome };
FCITX_CONFIG_ENUM_NAME_WITH_I18N(BadgeColor, N_("青綠"), N_("藍"), N_("紫"), N_("粉"), N_("橘"), N_("綠"), N_("石墨"), N_("跟隨系統"), N_("自訂"),
                                 N_("跟隨主題色"), N_("白"));

// Switches to the newest of the installed models and those the settings windows downloaded.
bool UseNewestModels(Environment& env) {
  return UseNewestModels(env, PROJECTKEY_DATA_DIR, SettingsRows::DownloadedModels().string());
}

void EditUserFile(const std::string& name) {
  fcitx::startProcess({PROJECTKEY_SETTINGS, "--edit", name});
}

fcitx::Color RgbColor(int rgb) {
  return fcitx::Color(static_cast<unsigned short>((rgb >> 16) & 0xff), static_cast<unsigned short>((rgb >> 8) & 0xff),
                      static_cast<unsigned short>(rgb & 0xff));
}

bool DefaultFlag(Setting setting) {
  return Settings::DefaultValue(setting) != 0;
}

// The same settings as macOS and Windows, under the same names, edited in
// Fcitx5's configuration tool. The defaults are the engine's.
FCITX_CONFIGURATION(
    Config,
    fcitx::OptionWithAnnotation<CandidatePosition, CandidatePositionI18NAnnotation> candidatePosition{
        this, "CandidatePosition", "選字位置",
        static_cast<CandidatePosition>(Settings::DefaultValue(Setting::kCandidatePosition))};
    fcitx::OptionWithAnnotation<Arrangement, ArrangementI18NAnnotation> vertical{
        this, "Vertical", "候選字排列", static_cast<Arrangement>(Settings::DefaultValue(Setting::kVertical))};
    fcitx::OptionWithAnnotation<GridColumns, GridColumnsI18NAnnotation> gridColumns{
        this, "GridColumns", "每列欄數", static_cast<GridColumns>(Settings::DefaultValue(Setting::kGridColumns))};
    fcitx::OptionWithAnnotation<RowWidth, RowWidthI18NAnnotation> rowWidth{
        this, "RowWidth", "候選列寬度", static_cast<RowWidth>(Settings::DefaultValue(Setting::kRowWidth))};
    fcitx::OptionWithAnnotation<Appearance, AppearanceI18NAnnotation> appearance{
        this, "Appearance", "候選視窗外觀", static_cast<Appearance>(Settings::DefaultValue(Setting::kAppearance))};
    fcitx::OptionWithAnnotation<ThemeColor, ThemeColorI18NAnnotation> themeColor{
        this, "ThemeColor", "主題色", static_cast<ThemeColor>(Settings::DefaultValue(Setting::kThemeColor))};
    fcitx::Option<fcitx::Color> customThemeColor{this, "CustomThemeColor", "自訂主題色", RgbColor(Settings::DefaultValue(Setting::kCustomThemeColor))};
    fcitx::OptionWithAnnotation<BadgeColor, BadgeColorI18NAnnotation> badgeColor{
        this, "BadgeColor", "切換提示色", static_cast<BadgeColor>(Settings::DefaultValue(Setting::kBadgeColor))};
    fcitx::Option<fcitx::Color> customBadgeColor{this, "CustomBadgeColor", "自訂切換提示色", RgbColor(Settings::DefaultValue(Setting::kCustomBadgeColor))};
    fcitx::Option<bool> nextDoubtful{this, "NextDoubtful", "選完跳到下一個可疑處", DefaultFlag(Setting::kNextDoubtful)};
    fcitx::Option<bool> wheelScroll{this, "WheelScroll", "滾輪捲動候選列", DefaultFlag(Setting::kWheelScroll)};
    fcitx::Option<int, fcitx::IntConstrain> statsShape{this, "StatsShape", "鍵盤外形", 0, fcitx::IntConstrain(0, 2)};
    fcitx::Option<int, fcitx::IntConstrain> statsLegends{this, "StatsLegends", "鍵帽配置", 0, fcitx::IntConstrain(0, 5)};
    fcitx::Option<bool> typingStats{this, "TypingStats", "本機打字統計", DefaultFlag(Setting::kTypingStats)};
    fcitx::Option<int, fcitx::IntConstrain> switchLife{
        this, "SwitchLife", "單鍵敲擊提醒", Settings::DefaultValue(Setting::kSwitchLife), fcitx::IntConstrain(0)};
    fcitx::Option<bool> digitPicks{this, "DigitPicks", "拼音數字鍵選字", DefaultFlag(Setting::kDigitPicks)};
    fcitx::Option<bool> juche{this, "Juche", "主體紀元", DefaultFlag(Setting::kJuche)};
    fcitx::Option<bool> englishPhraseFirst{this, "EnglishPhraseFirst", "整段英文優先", DefaultFlag(Setting::kEnglishPhraseFirst)};
    fcitx::Option<bool> tabSwitchesMode{this, "TabSwitchesMode", "轉換後切換語言", DefaultFlag(Setting::kTabSwitchesMode)};
    fcitx::Option<int, fcitx::IntConstrain> compositionLimit{
        this, "CompositionLimit", "拼音組字音節上限（0 為不限）", Settings::DefaultValue(Setting::kCompositionLimit), fcitx::IntConstrain(0)};
    fcitx::Option<bool> shuangpinKeys{this, "ShuangpinKeys", "雙拼顯示按鍵", DefaultFlag(Setting::kShuangpinKeys)};
    fcitx::Option<bool> boBan{this, "BoBan", "ㄅ半模式", DefaultFlag(Setting::kBoBan)};
    fcitx::Option<bool> omitTones{this, "OmitTones", "省略聲調", DefaultFlag(Setting::kOmitTones)};
    fcitx::Option<bool> abbreviated{this, "Abbreviated", "簡拼", DefaultFlag(Setting::kAbbreviated)};
    fcitx::Option<bool> fuzzySounds{this, "FuzzySounds", "近似音", DefaultFlag(Setting::kFuzzySounds)};
    fcitx::Option<bool> mixedInput{this, "MixedInput", "中英混打", DefaultFlag(Setting::kMixedInput)};
    fcitx::Option<bool> cjkSpacing{this, "CjkSpacing", "中英間加空格", DefaultFlag(Setting::kCjkSpacing)};
    fcitx::Option<bool> zhuyinReconversion{this, "ZhuyinReconversion", "送出後重選注音詞（Shift+Backspace）",
                                           DefaultFlag(Setting::kZhuyinReconversion)};
    fcitx::Option<bool> emojiList{this, "EmojiList", "表情符號表", DefaultFlag(Setting::kEmojiList)};
    // ~, the engine's own (Setting::kEmojiList), or any other the settings record (Settings/Rows.h's RecordedKey).
    fcitx::Option<fcitx::Key, fcitx::KeyConstrain> emojiKey{
        this, "EmojiKey", "表情符號表鍵", fcitx::Key(FcitxKey_asciitilde), fcitx::KeyConstrain(fcitx::KeyConstrainFlag::AllowModifierLess)};
    fcitx::OptionWithAnnotation<SelectionKeys, SelectionKeysI18NAnnotation> selectionKeys{
        this, "SelectionKeys", "選字鍵", static_cast<SelectionKeys>(Settings::DefaultValue(Setting::kSelectionKeys))};
    fcitx::Option<std::string> customSelectionKeys{this, kCustomSelectionKeys, "自訂選字鍵", ""};
    fcitx::Option<bool> keypadPicks{this, "KeypadPicks", "數字鍵盤選字", DefaultFlag(Setting::kKeypadPicks)};
    fcitx::OptionWithAnnotation<SpaceAction, SpaceActionI18NAnnotation> spaceAction{
        this, "SpaceAction", "空白鍵", static_cast<SpaceAction>(Settings::DefaultValue(Setting::kSpaceAction))};
    fcitx::OptionWithAnnotation<ReturnAction, ReturnActionI18NAnnotation> returnAction{
        this, "ReturnAction", "Enter 鍵", static_cast<ReturnAction>(Settings::DefaultValue(Setting::kReturnAction))};
    fcitx::OptionWithAnnotation<AddWordCursor, AddWordCursorI18NAnnotation> addWordCursor{
        this, "AddWordCursor", "加詞後游標", static_cast<AddWordCursor>(Settings::DefaultValue(Setting::kAddWordCursor))};
    fcitx::Option<bool> rememberChoices{this, "RememberChoices", "記住選過的字", DefaultFlag(Setting::kRememberChoices)};
    fcitx::OptionWithAnnotation<ProofMode, ProofModeI18NAnnotation> proofPreview{
        this, "ProofPreview", "輸入時的整句預覽", static_cast<ProofMode>(Settings::DefaultValue(Setting::kProofPreview))};
    fcitx::OptionWithAnnotation<ProofMode, ProofModeI18NAnnotation> choosingProof{
        this, "ChoosingProof", "選字時的整句預覽", static_cast<ProofMode>(Settings::DefaultValue(Setting::kChoosingProof))};
    fcitx::OptionWithAnnotation<KeyboardLayout, KeyboardLayoutI18NAnnotation> keyboardLayout{
        this, "KeyboardLayout", "鍵盤排列", static_cast<KeyboardLayout>(Settings::DefaultValue(Setting::kKeyboardLayout))};
    fcitx::Option<bool> englishMode{this, "EnglishMode", "英文", DefaultFlag(Setting::kEnglishMode)};
    fcitx::Option<bool> capsLockToggle{this, "CapsLockToggle", "Caps Lock 切換英文", DefaultFlag(Setting::kCapsLockToggle)};
    fcitx::Option<bool> shiftToggle{this, "ShiftToggle", "單按 Shift 切換語言", DefaultFlag(Setting::kShiftToggle)};
    fcitx::OptionWithAnnotation<ShiftSide, ShiftSideI18NAnnotation> shiftSide{
        this, "ShiftSide", "切換語言的 Shift", static_cast<ShiftSide>(Settings::DefaultValue(Setting::kShiftSide))};
    fcitx::Option<bool> fullWidthToggle{this, "FullWidthToggle", "Shift+Space 切換全形", DefaultFlag(Setting::kFullWidthToggle)};
    fcitx::OptionWithAnnotation<PunctuationKey, PunctuationKeyI18NAnnotation> controlPunctuation{
        this, "ControlPunctuation", "標點組合鍵", static_cast<PunctuationKey>(Settings::DefaultValue(Setting::kControlPunctuation))};
    fcitx::OptionWithAnnotation<PunctuationWidth, PunctuationWidthI18NAnnotation> halfWidthPunctuation{
        this, "HalfWidthPunctuation", "標點寬度", static_cast<PunctuationWidth>(Settings::DefaultValue(Setting::kHalfWidthPunctuation))};
    // A bit per mark (ProjectKey::kWidthMarks), which only Project Key's settings windows can show.
    fcitx::HiddenOption<int> halfWidthMarks{this, "HalfWidthMarks", "", Settings::DefaultValue(Setting::kHalfWidthMarks)};
    fcitx::Option<bool> backslashKey{this, "BackslashKey", "\\ 鍵輸入反斜線", DefaultFlag(Setting::kBackslashKey)};
    fcitx::Option<bool> symbolKeyboard{this, "SymbolKeyboard", "鍵盤式符號表", DefaultFlag(Setting::kSymbolKeyboard)};
    fcitx::Option<bool> modePerApp{this, "ModePerApp", "記住各 App 的輸入狀態", DefaultFlag(Setting::kModePerApp)};
    fcitx::Option<bool> showModeOnFocus{this, "ShowModeOnFocus", "聚焦時顯示輸入模式", DefaultFlag(Setting::kShowModeOnFocus)};
    fcitx::Option<bool> showWidthFill{this, "ShowWidthFill", "顯示全半形底色", DefaultFlag(Setting::kShowWidthFill)};
    fcitx::Option<bool> showModeBadge{this, "ShowModeBadge", "顯示切換提示", DefaultFlag(Setting::kShowModeBadge)};
    fcitx::OptionWithAnnotation<Japanese, JapaneseI18NAnnotation> japanese{
        this, "Japanese", "日文輸入（Beta）", static_cast<Japanese>(Settings::DefaultValue(Setting::kJapanese))};
    fcitx::Option<bool> japanesePrivate{this, "JapanesePrivate", "日文隱私模式", DefaultFlag(Setting::kJapanesePrivate)};
    fcitx::Option<bool> japaneseTraditional{this, "JapaneseTraditional", "日文傳統變換", DefaultFlag(Setting::kJapaneseTraditional)};
    fcitx::Option<bool> typingCandidates{this, "TypingCandidates", "輸入時顯示候選字", DefaultFlag(Setting::kTypingCandidates)};
    fcitx::Option<bool> inputWindow{this, "InputWindow", "獨立輸入視窗", DefaultFlag(Setting::kInputWindow)};
    fcitx::Option<int, fcitx::IntConstrain> inputWindowScale{
        this, "InputWindowScale", "獨立輸入視窗縮放比例", Settings::DefaultValue(Setting::kInputWindowScale),
        fcitx::IntConstrain(Metrics::kMinInputWindowScale, Metrics::kMaxInputWindowScale)};
    fcitx::Option<bool> englishToZhuyin{this, "EnglishToZhuyin", "Tab 英文轉中文或日文", DefaultFlag(Setting::kEnglishToZhuyin)};
    fcitx::Option<bool> zhuyinToEnglish{this, "ZhuyinToEnglish", "Tab 中文或日文轉英文", DefaultFlag(Setting::kZhuyinToEnglish)};
    fcitx::Option<bool> traditionalChinese{this, "TraditionalChinese", "繁體中文", DefaultFlag(Setting::kTraditionalChinese)};
    fcitx::Option<bool> simplified{this, "Simplified", "簡體中文", DefaultFlag(Setting::kSimplified)};
    fcitx::OptionWithAnnotation<SimplifiedKeyboardLayout, SimplifiedKeyboardLayoutI18NAnnotation> simplifiedKeyboardLayout{
        this, "SimplifiedKeyboardLayout", "簡體中文的鍵盤排列",
        static_cast<SimplifiedKeyboardLayout>(Settings::DefaultValue(Setting::kSimplifiedKeyboardLayout) + 1)};
    fcitx::Option<bool> simplifiedToggle{this, "SimplifiedToggle", "快捷鍵切換繁簡", DefaultFlag(Setting::kSimplifiedToggle)};
    // Ctrl+Shift+F, as Fcitx5's own switch (chttrans) has it.
    fcitx::Option<fcitx::Key, fcitx::KeyConstrain> simplifiedKey{
        this, "SimplifiedKey", "繁簡切換鍵", fcitx::Key("Control+Shift+F"), fcitx::KeyConstrain(fcitx::KeyConstrainFlag::AllowModifierLess)};
    fcitx::Option<bool> dictation{this, "Dictation", "語音輸入", DefaultFlag(Setting::kDictation)};
    fcitx::Option<bool> automaticSpeech{this, "AutomaticSpeech", "依輸入模式自動選擇", DefaultFlag(Setting::kAutomaticSpeech)};
    fcitx::OptionWithAnnotation<SpeechModelChoice, SpeechModelChoiceI18NAnnotation> speechChinese{
        this, "SpeechChinese", "中文", static_cast<SpeechModelChoice>(Settings::DefaultValue(Setting::kSpeechChinese))};
    fcitx::OptionWithAnnotation<SpeechModelChoice, SpeechModelChoiceI18NAnnotation> speechEnglish{
        this, "SpeechEnglish", "英文", static_cast<SpeechModelChoice>(Settings::DefaultValue(Setting::kSpeechEnglish))};
    fcitx::OptionWithAnnotation<SpeechModelChoice, SpeechModelChoiceI18NAnnotation> speechJapanese{
        this, "SpeechJapanese", "日文", static_cast<SpeechModelChoice>(Settings::DefaultValue(Setting::kSpeechJapanese))};
    fcitx::Option<bool> checkForUpdates{this, "CheckForUpdates", "自動檢查更新", DefaultFlag(Setting::kCheckForUpdates)};
    fcitx::Option<bool> ocr{this, "Ocr", "啟用螢幕取字（OCR）", DefaultFlag(Setting::kOcr)};
    fcitx::Option<fcitx::Key, fcitx::KeyConstrain> ocrKey{
        this, "OcrKey", "螢幕取字快捷鍵", fcitx::Key("Control+Shift+O"),
        fcitx::KeyConstrain(fcitx::KeyConstrainFlag::AllowModifierLess)};
    fcitx::OptionWithAnnotation<OcrActionChoice, OcrActionChoiceI18NAnnotation> ocrAction{
        this, "OcrAction", "辨識後動作", static_cast<OcrActionChoice>(Settings::DefaultValue(Setting::kOcrAction))};
    fcitx::Option<bool> ocrKeepLineBreaks{this, "OcrKeepLineBreaks", "保留換行", DefaultFlag(Setting::kOcrKeepLineBreaks)};
    fcitx::Option<bool> ocrQrCode{this, "OcrQrCode", "同時辨識 QR Code", DefaultFlag(Setting::kOcrQrCode)};
    fcitx::OptionWithAnnotation<OcrEngineChoice, OcrEngineChoiceI18NAnnotation> ocrEngine{
        this, "OcrEngine", "辨識引擎", static_cast<OcrEngineChoice>(Settings::DefaultValue(Setting::kOcrEngine))};
    // Held to dictate: a modifier alone, a key that types nothing, or a combination (Settings/Rows.h's RecordedKey).
    fcitx::Option<fcitx::Key, fcitx::KeyConstrain> dictationKey{
        this, "DictationKey", "語音輸入鍵", fcitx::Key(FcitxKey_Alt_R),
        fcitx::KeyConstrain({fcitx::KeyConstrainFlag::AllowModifierLess, fcitx::KeyConstrainFlag::AllowModifierOnly})};
    // The microphone dictation records from, by its name (Microphone::Names); empty for the system's default.
    fcitx::Option<std::string> microphone{this, "Microphone", "麥克風", ""};
    // The proof mode Ctrl+Shift+P turns back on; -1 until it is first toggled.
    fcitx::HiddenOption<int> proofPreviewLastOn{this, "ProofPreviewLastOn", "", -1};
    fcitx::HiddenOption<int> choosingProofLastOn{this, "ChoosingProofLastOn", "", -1};
    // With 簡體中文 on, switched to Traditional by the menu or the key (Setting::kTraditional).
    fcitx::HiddenOption<bool> traditional{this, "Traditional", "", DefaultFlag(Setting::kTraditional)};);

class ConfigSettings : public Settings {
 public:
  explicit ConfigSettings(Config& config) : config_(config) {}

  std::optional<int> stored(Setting setting) const override {
    switch (setting) {
      case Setting::kProofPreview: return static_cast<int>(*config_.proofPreview);
      case Setting::kChoosingProof: return static_cast<int>(*config_.choosingProof);
      case Setting::kProofPreviewLastOn: return LastOn(*config_.proofPreviewLastOn);
      case Setting::kChoosingProofLastOn: return LastOn(*config_.choosingProofLastOn);
      case Setting::kAbbreviated: return *config_.abbreviated;
      case Setting::kStatsShape: return *config_.statsShape;
      case Setting::kStatsLegends: return *config_.statsLegends;
      case Setting::kTypingStats: return *config_.typingStats;
      case Setting::kSwitchLife: return *config_.switchLife;
      case Setting::kDigitPicks: return *config_.digitPicks;
      case Setting::kJuche: return *config_.juche;
      case Setting::kEnglishPhraseFirst: return *config_.englishPhraseFirst;
      case Setting::kTabSwitchesMode: return *config_.tabSwitchesMode;
      case Setting::kCompositionLimit: return *config_.compositionLimit;
      case Setting::kShuangpinKeys: return *config_.shuangpinKeys;
      case Setting::kBoBan: return *config_.boBan;
      case Setting::kOmitTones: return *config_.omitTones;
      case Setting::kFuzzySounds: return *config_.fuzzySounds;
      case Setting::kMixedInput: return *config_.mixedInput;
      case Setting::kCjkSpacing: return *config_.cjkSpacing;
      case Setting::kZhuyinReconversion: return *config_.zhuyinReconversion;
      // The engine opens the list on ~ itself; another key is KeyEvent::emojiList.
      case Setting::kEmojiList: return *config_.emojiList && *config_.emojiKey == fcitx::Key(FcitxKey_asciitilde);
      case Setting::kSelectionKeys: return static_cast<int>(*config_.selectionKeys);
      case Setting::kKeypadPicks: return *config_.keypadPicks;
      case Setting::kSpaceAction: return static_cast<int>(*config_.spaceAction);
      case Setting::kReturnAction: return static_cast<int>(*config_.returnAction);
      case Setting::kAddWordCursor: return static_cast<int>(*config_.addWordCursor);
      case Setting::kRememberChoices: return *config_.rememberChoices;
      case Setting::kEnglishMode: return *config_.englishMode;
      case Setting::kShiftToggle: return *config_.shiftToggle;
      case Setting::kShiftSide: return static_cast<int>(*config_.shiftSide);
      case Setting::kFullWidthToggle: return *config_.fullWidthToggle;
      case Setting::kControlPunctuation: return static_cast<int>(*config_.controlPunctuation);
      case Setting::kHalfWidthPunctuation: return static_cast<int>(*config_.halfWidthPunctuation);
      case Setting::kHalfWidthMarks: return *config_.halfWidthMarks;
      case Setting::kBackslashKey: return *config_.backslashKey;
      case Setting::kSymbolKeyboard: return *config_.symbolKeyboard;
      case Setting::kModePerApp: return *config_.modePerApp;
      case Setting::kGameMode: break;  // not offered here yet
      case Setting::kOcr: return *config_.ocr;
      case Setting::kOcrAction: return static_cast<int>(*config_.ocrAction);
      case Setting::kOcrKeepLineBreaks: return *config_.ocrKeepLineBreaks;
      case Setting::kOcrQrCode: return *config_.ocrQrCode;
      case Setting::kOcrEngine: return static_cast<int>(*config_.ocrEngine);
      case Setting::kShowModeOnFocus: return *config_.showModeOnFocus;
      case Setting::kShowWidthFill: return *config_.showWidthFill;
      case Setting::kShowModeBadge: return *config_.showModeBadge;
      case Setting::kJapanese: return static_cast<int>(*config_.japanese);
      case Setting::kJapanesePrivate: return *config_.japanesePrivate;
      case Setting::kJapaneseTraditional: return *config_.japaneseTraditional;
      case Setting::kTypingCandidates: return *config_.typingCandidates;
      case Setting::kInputWindow: return *config_.inputWindow;
      case Setting::kInputWindowScale: return *config_.inputWindowScale;
      case Setting::kCapsLockToggle: return *config_.capsLockToggle;
      case Setting::kEnglishToZhuyin: return *config_.englishToZhuyin;
      case Setting::kZhuyinToEnglish: return *config_.zhuyinToEnglish;
      case Setting::kCandidatePosition: return static_cast<int>(*config_.candidatePosition);
      case Setting::kNextDoubtful: return *config_.nextDoubtful;
      case Setting::kWheelScroll: return *config_.wheelScroll;
      case Setting::kAppearance: return static_cast<int>(*config_.appearance);
      case Setting::kGridColumns: return static_cast<int>(*config_.gridColumns);
      case Setting::kRowWidth: return static_cast<int>(*config_.rowWidth);
      case Setting::kKeyboardLayout: return static_cast<int>(*config_.keyboardLayout);
      case Setting::kDictation: return *config_.dictation;
      case Setting::kAutomaticSpeech: return *config_.automaticSpeech;
      case Setting::kSpeechChinese: return static_cast<int>(*config_.speechChinese);
      case Setting::kSpeechEnglish: return static_cast<int>(*config_.speechEnglish);
      case Setting::kSpeechJapanese: return static_cast<int>(*config_.speechJapanese);
      case Setting::kSpeechModel: break;  // before kAutomaticSpeech, which the constructor keeps it as
      case Setting::kTraditionalChinese: return *config_.traditionalChinese;
      case Setting::kSimplified: return *config_.simplified;
      case Setting::kSimplifiedToggle: return *config_.simplifiedToggle;
      case Setting::kCheckForUpdates: return *config_.checkForUpdates;
      case Setting::kTraditional: return *config_.traditional;
      case Setting::kSimplifiedKeyboardLayout: return static_cast<int>(*config_.simplifiedKeyboardLayout) - 1;
      case Setting::kThemeColor: return static_cast<int>(*config_.themeColor);
      case Setting::kBadgeColor: return static_cast<int>(*config_.badgeColor);
      case Setting::kCustomThemeColor:
      case Setting::kCustomBadgeColor: {
        const fcitx::Color& color = setting == Setting::kCustomThemeColor ? *config_.customThemeColor : *config_.customBadgeColor;
        int rgb = 0;
        for (float c : {color.redF(), color.greenF(), color.blueF()}) rgb = rgb << 8 | static_cast<int>(std::lround(c * 255));
        return rgb;
      }
      case Setting::kVertical: return static_cast<int>(*config_.vertical);
      case Setting::kCount: break;
    }
    return std::nullopt;
  }

  // The engine sets only the proof modes, from Ctrl+Shift+P, and 繁/簡 from its switch.
  std::string customSelectionKeys() const override { return *config_.customSelectionKeys; }
  void set(Setting setting, int value) override {
    switch (setting) {
      case Setting::kTraditional: config_.traditional.setValue(value != 0); break;
      case Setting::kProofPreview: config_.proofPreview.setValue(static_cast<ProofMode>(value)); break;
      case Setting::kChoosingProof: config_.choosingProof.setValue(static_cast<ProofMode>(value)); break;
      case Setting::kProofPreviewLastOn: config_.proofPreviewLastOn.setValue(value); break;
      case Setting::kChoosingProofLastOn: config_.choosingProofLastOn.setValue(value); break;
      default: return;
    }
    fcitx::safeSaveAsIni(config_, kConfigPath);
  }

 private:
  // The proof mode the switch turns back on: 永遠 or 有可疑字時; anything else (a file edited by hand) is unset.
  static std::optional<int> LastOn(int value) {
    return value == 0 || value == 1 ? std::optional<int>(value) : std::nullopt;  // ProofMode::kProofAlways, kProofWhenDoubtful
  }
  Config& config_;
};

// Grid columns a candidate takes without Project Key's window to measure it
// in: two Han characters to a column, as the candidate window packs them.
int Span(const std::string& candidate) {
  double width = 0;
  for (unsigned char c : candidate) {
    if (c < 0x80) width += 0.5;
    else if ((c & 0xc0) != 0x80) width += 1;
  }
  return std::clamp(static_cast<int>((width + 1.9) / 2), 1, kMaxGridColumns);
}

// Takes Fcitx5's announcement of the input method switched to out of its panel (the overlay message
// since 5.1.22, the panel's top line before) and returns its text.
template <typename InputPanel>
std::string TakeAnnouncement(InputPanel& panel) {
  if constexpr (requires { panel.setOverlayMessage(fcitx::Text()); }) {
    std::string text = panel.overlayMessage().toString();
    panel.setOverlayMessage(fcitx::Text());
    return text;
  } else {
    std::string text = panel.auxUp().toString();
    panel.setAuxUp(fcitx::Text());
    return text;
  }
}

// With Caps Lock the 中/英 switch, its light shows 英, as on the other platforms, and goes out when
// Project Key is left, or the next input method would type capitals. A press sets the lock unlike the
// mode it leaves, which the engine then switches to, so only the other switches change it here.
// shortcut: X11 only; under Wayland the compositor owns the lock and offers an input method no way to set it.
void SyncCapsLock(const Environment& env, bool leaving) {
  if (!SwitchesMode(*env.settings, Setting::kCapsLockToggle) || std::getenv("WAYLAND_DISPLAY") || !std::getenv("DISPLAY")) return;
  static struct X11CapsLock {
    xcb_connection_t* conn = nullptr;
    bool unsupported = false;
    ~X11CapsLock() {
      if (conn) xcb_disconnect(conn);
    }
  } state;
  if (state.unsupported) return;
  if (!state.conn || xcb_connection_has_error(state.conn)) {
    if (state.conn) xcb_disconnect(state.conn);
    state.conn = xcb_connect(nullptr, nullptr);
    if (!state.conn || xcb_connection_has_error(state.conn)) {
      if (state.conn) xcb_disconnect(state.conn);
      state.conn = nullptr;
      return;
    }
    xcb_xkb_use_extension_reply_t* xkb =
        xcb_xkb_use_extension_reply(state.conn, xcb_xkb_use_extension(state.conn, XCB_XKB_MAJOR_VERSION, XCB_XKB_MINOR_VERSION), nullptr);
    bool supported = xkb && xkb->supported;
    free(xkb);
    if (!supported) {
      xcb_disconnect(state.conn);
      state.conn = nullptr;
      state.unsupported = true;
      return;
    }
  }
  uint8_t lock = !leaving && EnglishModeActive(env) ? XCB_MOD_MASK_LOCK : 0;
  xcb_xkb_latch_lock_state(state.conn, XCB_XKB_ID_USE_CORE_KBD, XCB_MOD_MASK_LOCK, lock, 0, 0, 0, 0, 0);
  xcb_flush(state.conn);
}

FieldKind FieldKindOf(fcitx::CapabilityFlags flags) {
  if (flags.test(fcitx::CapabilityFlag::Password)) return FieldKind::kPassword;
  if (flags.test(fcitx::CapabilityFlag::Email) || flags.test(fcitx::CapabilityFlag::Alpha) ||
      flags.test(fcitx::CapabilityFlag::Digit) || flags.test(fcitx::CapabilityFlag::Number) ||
      flags.test(fcitx::CapabilityFlag::Dialable)) {
    return FieldKind::kLatin;
  }
  return FieldKind::kNormal;
}

}  // namespace

class Session;
// The session the engine is working for, set around each call into its controller:
// candidates packed into rows for Project Key's window are measured as the window
// draws them, for Fcitx5's panel as the text it shows (Span), and commits in one
// dispatch are coalesced before they reach Wayland text-input-v3 (CommitBatch).
const Session* gActive = nullptr;
struct Active {
  explicit Active(Session* session);
  ~Active();
  Active(const Active&) = delete;
  Active& operator=(const Active&) = delete;
  Session* session;
  const Session* previous;
};

// One input context's composition: what the Controller does to the app goes
// into the context's preedit, commit and panel.
class Session : public fcitx::InputContextProperty, public Client {
 public:
  using Dictate = std::function<bool(DictationStep, fcitx::InputContext&)>;
  Session(Environment& environment, fcitx::Instance* instance, Panel& panel, fcitx::InputContext& ic, const Dictate& dictate)
      : instance_(instance), panel_(panel), ic_(ic), dictate_(dictate), environment_(environment), controller(environment, *this) {
    if (PrefixRefineEnabled()) controller.requireSettledRefine(/*incremental=*/true);
    controller.setDeferredRerank(true);  // keyEvent asks for the reranking once the key's preedit is out
  }
  ~Session() override { panel_.hide(ic_); }

  bool ownPanel() const { return panel_.shows(ic_); }
  // The app moved the caret, as it does after each preedit change.
  void caretMoved() {
    if (!ownPanel()) return;
    panel_.follow(ic_, panelAnchor());
    if (!waitingBadge_.empty() && knowsCaret()) {
      std::string label = std::exchange(waitingBadge_, {});
      if (fcitx::now(CLOCK_MONOTONIC) < waitingUntil_) panel_.showBadge(ic_, label, ic_.cursorRect());
    }
  }
  // The field took the focus: its badge waits for the caret where the app may tell an old one.
  void focused() {
    focusing_ = true;
    controller.showMode();
    focusing_ = false;
  }
  void focusLeft() {
    leftCaret_ = ic_.cursorRect();
    waitingBadge_.clear();
  }
  void beginBatch() { commits_.begin(); }
  void endBatch() {
    commits_.end([this] { clearPreedit(); }, [this](const std::string& text) { ic_.commitString(text); });
  }
  void flushCommit() {
    commits_.flush([this] { clearPreedit(); }, [this](const std::string& text) { ic_.commitString(text); });
  }
  void insertText(const std::string& text) override {
    if (commits_.enqueue(text)) return;
    clearPreedit();
    if (!text.empty()) ic_.commitString(text);
  }

  void setComposition(const Composition& composition) override {
    flushCommit();
    // Zhuyin typed in 英 becomes the composition in place of what the app shows.
    if (composition.replaceBefore && ic_.capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText)) {
      int characters = charactersBeforeCaret(composition.replaceBefore);
      ic_.deleteSurroundingText(-characters, characters);
    }
    if (composition.text.empty()) {
      clearPreedit();
      return;
    }
    bool inApp = ic_.capabilityFlags().test(fcitx::CapabilityFlag::Preedit);
    fcitx::TextFormatFlags normal = inApp ? fcitx::TextFormatFlag::Underline : fcitx::TextFormatFlag::NoFlag;
    const std::string& text = composition.text;
    size_t activeStart = Utf8Bytes(text, composition.activeStart);
    size_t activeEnd = Utf8Bytes(text, composition.activeStart + composition.activeLength);
    fcitx::Text preedit;
    preedit.append(text.substr(0, activeStart), normal);
    if (activeEnd > activeStart) preedit.append(text.substr(activeStart, activeEnd - activeStart), fcitx::TextFormatFlag::HighLight);
    preedit.append(text.substr(activeEnd), normal);
    // Keep the app's visible editing cursor at composition.caret (after any pending Zhuyin),
    // matching macOS and Windows. When an active highlight span is present (Shift+Left/Right
    // selection or choosing), place the preedit cursor at activeStart so Fcitx5's Wayland v2
    // frontend (which only emits cursor_begin..cursor_end when cursor == highlightStart) sends
    // the full highlight range to text-input-v3 clients. When ownPanel() is active, panelAnchor()
    // freezes the popup at panelCaret() separately so typing Zhuyin does not jitter the panel.
    size_t preeditCursor = activeEnd > activeStart ? activeStart : Utf8Bytes(text, composition.caret);
    preedit.setCursor(static_cast<int>(preeditCursor));
    if (inApp && ownPanel()) {
      if (!tracking_) {
        tracking_ = true;
        panelAnchor();  // the insertion point before the first preedit
      }
      if (composition.pendingZhuyin == 0) {
        frozenAnchor_.reset();
        tracker_.edit(composition);
      } else if (!frozenAnchor_ || composition.panelCaret() != frozenCaret_) {
        frozenAnchor_.reset();
        tracker_.edit(composition);
        fcitx::Rect anchor = panelAnchor();
        if (anchor.height() > 0 && (anchor.left() || anchor.top())) {
          frozenAnchor_ = anchor;
          frozenCaret_ = composition.panelCaret();
        }
      }
    } else {
      tracking_ = false;
      frozenAnchor_.reset();
      tracker_ = {};
    }
    if (inApp) {
      ic_.inputPanel().setClientPreedit(preedit);
    } else {
      ic_.inputPanel().setPreedit(preedit);
    }
    ic_.updatePreedit();
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  // Project Key's window, or else Fcitx5's panel: the proof row and page label on
  // its top line, then the selection's row as the candidate list, or the
  // expanded grid's rows as lines of text.
  void showPanel(const PanelContent& content) override {
    if (panel_.keyboardShown()) {
      if (content.symbolKeyboard) {
        panel_.setKeyboardContent(std::nullopt);
      } else {  // the candidates go in the keyboard, as on macOS
        panel_.hide(ic_);
        if (shown_) {
          shown_.reset();
          fcitx::InputPanel& panel = ic_.inputPanel();
          panel.setAuxUp(fcitx::Text());
          panel.setAuxDown(fcitx::Text());
          panel.setCandidateList(nullptr);
          ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
        }
        panel_.setKeyboardContent(content);
        return;
      }
    }
    if (ownPanel()) {
      panel_.show(ic_, content, panelAnchor(), /*preedit=*/true);
      return;
    }
    shown_ = content;
    showInFcitx(content);
  }

  // The Tab hint beside Project Key's window. Fcitx5's panel has one top line, so
  // there the hint takes it over the candidates shown, as without a hint window.
  void showHint(const PanelContent& hint) override {
    if (ownPanel()) {
      panel_.showHint(ic_, hint);
      return;
    }
    if (hint.transient && !hint.segments.empty()) {
      showIndicator(hint.segments[0]);
      return;
    }
    PanelContent merged = hint;
    if (shown_) {
      merged.rows = shown_->rows;
      merged.selectedRow = shown_->selectedRow;
      merged.selection = shown_->selection;
      merged.pageLabel = shown_->pageLabel;
    }
    showInFcitx(merged);
  }
  // In Fcitx5's panel the next showPanel or hidePanel, which always follows, replaces the hint.
  void hideHint() override { panel_.hideHint(); }

  void showInFcitx(const PanelContent& content) {
    fcitx::InputPanel& panel = ic_.inputPanel();
    fcitx::Text aux;
    if (!content.spelling.empty()) aux.append(content.spelling + "  ");  // one line here: the letters lead the sentence
    if (!content.replacedText.empty()) {
      aux.append(content.replacedText, fcitx::TextFormatFlag::Strike);
      aux.append(" → ");
    }
    if (content.showsProof) {
      uint32_t at = 0;
      bool readingShown = content.pendingReading.empty();
      auto reading = [&] {
        if (!readingShown) aux.append(content.pendingReading, fcitx::TextFormatFlag::Underline);
        readingShown = true;
      };
      for (size_t i = 0; i < content.segments.size(); i++) {
        const std::string& segment = content.segments[i];
        // The word being chosen in the theme's highlight (the accent color, as the selected
        // cell; Fcitx5 has one highlight style), a doubtful one underlined.
        fcitx::TextFormatFlags format = fcitx::TextFormatFlag::NoFlag;
        if (static_cast<int>(i) == content.activeSegment) {
          format = fcitx::TextFormatFlag::HighLight;
        } else if (i < content.doubtful.size() && content.doubtful[i]) {
          format = fcitx::TextFormatFlag::Underline;
        }
        uint32_t length = Utf16Length(segment);
        if (content.caret == at) reading();
        if (content.caret > at && content.caret < at + length) {
          size_t split = Utf8Bytes(segment, content.caret - at);
          aux.append(segment.substr(0, split), format);
          reading();
          aux.append(segment.substr(split), format);
        } else {
          aux.append(segment, format);
        }
        at += length;
      }
      reading();
    }
    if (!content.keyHint.empty()) aux.append("  [" + content.keyHint + "]");
    // The page label ends the top line: Fcitx5 puts its second line (aux down) between it and the candidates.
    if (!content.pageLabel.empty()) aux.append((aux.empty() ? "" : "   ") + content.pageLabel);
    panel.setAuxUp(aux);
    panel.setAuxDown(fcitx::Text());

    if (content.symbolKeyboard) {
      const SymbolKeyboardView& sk = *content.symbolKeyboard;
      if (!aux.empty()) aux.append("  ");
      for (size_t i = 0; i < sk.tabs.size(); ++i) {
        if (i > 0) aux.append(" ");
        bool active = static_cast<int>(i) == sk.activeTab;
        aux.append(active ? "[" + sk.tabs[i] + "]" : sk.tabs[i],
                   active ? fcitx::TextFormatFlag::HighLight : fcitx::TextFormatFlag::NoFlag);
      }
      if (sk.pinned) aux.append(std::string("  [") + Interface::Tr("釘選") + "]");
      aux.append("  [Tab]");
      panel.setAuxUp(aux);
      panel.setAuxDown(fcitx::Text());
      auto list = std::make_unique<fcitx::CommonCandidateList>();
      list->setLayoutHint(fcitx::CandidateLayoutHint::Horizontal);
      std::vector<std::string> labels;
      int cursor = -1;
      for (int slot = 0; slot < kSymbolSlotCount; ++slot) {
        if (sk.symbols[slot].empty()) continue;
        if (slot == sk.selectedSlot) cursor = static_cast<int>(labels.size());
        labels.push_back(std::string(SymbolSlots()[slot].legend) + " ");
        list->append<SymbolWord>(this, sk.symbols[slot], slot);
      }
      labels.push_back("");
      list->append<SymbolPinWord>(this, sk.pinned);
      list->setPageSize(std::max(1, static_cast<int>(labels.size())));
      list->setLabels(labels);
      if (cursor >= 0) list->setGlobalCursorIndex(cursor);
      panel.setCandidateList(std::move(list));
      ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
      return;
    }

    if (content.rows.empty()) {
      panel.setCandidateList(nullptr);
    } else if (content.rows.size() > 1 && content.selectedRow >= 0) {
      // The expanded grid. Fcitx5's candidate list is one row or one column, so each
      // grid row is one candidate of a column. Fcitx5's own panel shows the selected
      // cell in the selection's colors, as the candidate window does; a panel the app
      // draws (GNOME on Wayland) takes each candidate as plain text, so there the
      // selected row takes the selection's colors and brackets mark the cell.
      bool plain = ic_.capabilityFlags().test(fcitx::CapabilityFlag::ClientSideInputPanel);
      auto list = std::make_unique<fcitx::CommonCandidateList>();
      list->setLayoutHint(fcitx::CandidateLayoutHint::Vertical);
      list->setPageSize(static_cast<int>(content.rows.size()));
      for (size_t r = 0; r < content.rows.size(); r++) list->append<GridRow>(RowText(content, r, plain));
      list->setLabels(std::vector<std::string>(content.rows.size(), ""));
      if (plain) list->setGlobalCursorIndex(content.selectedRow);
      panel.setCandidateList(std::move(list));
    } else {
      // The row shown while typing (selectedRow -1) has no digits: those keys type Zhuyin.
      bool typing = content.selectedRow < 0;
      const std::vector<std::string>& row = content.rows[typing ? 0 : content.selectedRow];
      auto list = std::make_unique<fcitx::CommonCandidateList>();
      list->setLayoutHint(content.vertical ? fcitx::CandidateLayoutHint::Vertical : fcitx::CandidateLayoutHint::Horizontal);
      list->setPageSize(static_cast<int>(row.size()));
      std::vector<std::string> labels;
      for (size_t i = 0; i < row.size(); i++) {
        labels.push_back(typing ? "" : content.labels.substr(i, 1) + " ");
        list->append<Word>(this, row[i], typing ? 0 : content.selectedRow, static_cast<int>(i));
      }
      list->setLabels(labels);
      if (!typing) list->setGlobalCursorIndex(content.selection);
      panel.setCandidateList(std::move(list));
    }
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  void hidePanel() override {
    panel_.hide(ic_);
    panel_.setKeyboardContent(std::nullopt);
    shown_.reset();
    fcitx::InputPanel& panel = ic_.inputPanel();
    panel.setAuxUp(fcitx::Text());
    panel.setAuxDown(fcitx::Text());
    panel.setCandidateList(nullptr);
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

  // Without Project Key's window, Fcitx5's own input method popup stands in
  // for the badge; it shows the engine's subMode, which reads the same mode.
  void showIndicator(const std::string& label) override {
    SyncCapsLock(environment_, /*leaving=*/false);
    // The tray's icon shows the mode too (Fcitx5's, drawn from the subMode label).
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
    waitingBadge_.clear();
    if (ownPanel()) {
      if (focusing_ && panel_.repeatsOldCaret(ic_) && !knowsCaret()) {
        panel_.hideBadge();  // the one of the field left
        waitingBadge_ = label;
        waitingUntil_ = fcitx::now(CLOCK_MONOTONIC) + kFocusCaretUs;
        return;
      }
      panel_.showBadge(ic_, label, ic_.cursorRect());
      return;
    }
#ifdef PROJECTKEY_CUSTOM_INFO
    instance_->showCustomInputMethodInformation(&ic_, label);
#else
    instance_->showInputMethodInformation(&ic_);
#endif
  }

  void beep() override {}

  // Without Project Key's window, Fcitx5's panel shows dictation as a line of text.
  void showDictation(const DictationView& view) override {
    if (ownPanel()) {
      panel_.showDictation(ic_, view, ic_.cursorRect());
      return;
    }
    std::string text = view.state == DictationView::kRecording ? "錄音中" + (view.label.empty() ? "" : "　" + view.label) : view.label;
    if (text == dictationText_) return;
    dictationText_ = text;
    ic_.inputPanel().setAuxUp(fcitx::Text(text));
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }
  bool dictate(DictationStep step) override { return dictate_(step, ic_); }

  std::string textBeforeCaret() override {
    if (!knowsTextBeforeCaret()) return {};
    const std::string& text = ic_.surroundingText().text();
    size_t maxChars = fcitx::utf8::lengthValidated(text);
    if (maxChars == fcitx::utf8::INVALID_LENGTH) return {};
    size_t cursor = std::min<size_t>(ic_.surroundingText().cursor(), maxChars);  // in characters
    size_t end = fcitx::utf8::ncharByteLength(text.begin(), cursor);
    size_t start = cursor > 64 ? fcitx::utf8::ncharByteLength(text.begin(), cursor - 64) : 0;
    return text.substr(start, end - start);
  }

  bool hasSelection() const override { return ic_.surroundingText().anchor() != ic_.surroundingText().cursor(); }

  bool knowsTextBeforeCaret() const override {
    return ic_.capabilityFlags().test(fcitx::CapabilityFlag::SurroundingText) && ic_.surroundingText().isValid();
  }

  void clearPreedit() {
    tracking_ = false;
    frozenAnchor_.reset();
    tracker_ = {};
    ic_.inputPanel().setClientPreedit(fcitx::Text());
    ic_.inputPanel().setPreedit(fcitx::Text());
    ic_.updatePreedit();
    // updatePreedit() does nothing for an app without inline preedit, whose text Fcitx5's popup draws.
    ic_.updateUserInterface(fcitx::UserInterfaceComponent::InputPanel);
  }

 private:
  // Fcitx5 counts characters, of which those outside the BMP take two UTF-16 units.
  int charactersBeforeCaret(uint32_t units) {
    const std::string before = textBeforeCaret();
    int characters = 0;
    for (size_t at = before.size(); units && at > 0;) {
      const auto byte = static_cast<unsigned char>(before[--at]);
      if ((byte & 0xC0) == 0x80) continue;
      units -= std::min<uint32_t>(units, byte >= 0xF0 ? 2 : 1);
      characters++;
    }
    return characters + static_cast<int>(units);
  }

  // The app told a caret since the focus last left. The same one again may be old or right, which
  // cannot be told apart, so it does not count.
  bool knowsCaret() const { return ic_.cursorRect() != fcitx::Rect() && ic_.cursorRect() != leftCaret_; }

  fcitx::Rect panelAnchor() {
    auto rect = ic_.cursorRect();
    if (!tracking_) return rect;
    if (frozenAnchor_) {
      if (rect.height() <= 0 || std::abs(rect.top() - frozenAnchor_->top()) < frozenAnchor_->height() * 0.5) {
        return *frozenAnchor_;
      }
      frozenAnchor_.reset();  // wrapped to a new line: follow the app
    }
    auto point = tracker_.resolve({double(rect.left()), double(rect.top()), double(rect.height())});
    if (!point.valid()) return rect;
    int x = std::lround(point.x), y = std::lround(point.y);
    return fcitx::Rect(x, y, x + rect.width(), y + std::lround(point.height));
  }

  CaretTracker tracker_;
  bool tracking_ = false;
  std::optional<fcitx::Rect> frozenAnchor_;
  uint32_t frozenCaret_ = 0;
  bool focusing_ = false;
  fcitx::Rect leftCaret_;     // as the focus last left
  std::string waitingBadge_;  // shows once the app tells a new caret, until waitingUntil_
  uint64_t waitingUntil_ = 0;

  // A row of the expanded grid as text, its columns lined up as the candidate
  // window's: each cell is a label slot (a digit on the selected row, a figure
  // space elsewhere), an en space and two ideographic widths per column for the
  // word, between ideographic spaces. The selected cell is in the selection's
  // colors, or between brackets where the panel takes plain text.
  static fcitx::Text RowText(const PanelContent& content, size_t r, bool plain) {
    static const std::string kFigure = " ", kEn = " ", kIdeographic = "　";
    bool labeled = static_cast<int>(r) == content.selectedRow;
    fcitx::Text text;
    for (size_t i = 0; i < content.rows[r].size(); i++) {
      const std::string& word = content.rows[r][i];
      int columns = Span(word);
      // Widths in halves of an ideographic width: ASCII is one, anything else two (as Span counts).
      int halves = 0;
      for (unsigned char c : word) {
        if (c < 0x80) halves += 1;
        else if ((c & 0xc0) != 0x80) halves += 2;
      }
      bool on = labeled && static_cast<int>(i) == content.selection;
      std::string cell = (labeled ? content.labels.substr(i, 1) : kFigure) + kEn + word;
      for (int pad = std::max(0, 4 * columns - halves); pad > 0; pad -= pad >= 2 ? 2 : 1) cell += pad >= 2 ? kIdeographic : kEn;
      for (int extra = 1; extra < columns; extra++) cell += kIdeographic + kFigure + kEn + kIdeographic;  // the columns it spans past the first
      text.append(on && plain ? "［" : kIdeographic);
      text.append(cell, on && !plain ? fcitx::TextFormatFlag::HighLight : fcitx::TextFormatFlag::NoFlag);
      text.append(on && plain ? "］" : kIdeographic);
    }
    return text;
  }

  // A row of the expanded grid in Fcitx5's panel; the keys choose within it, as in the candidate window.
  class GridRow : public fcitx::CandidateWord {
   public:
    explicit GridRow(fcitx::Text text) : fcitx::CandidateWord(std::move(text)) {}
    void select(fcitx::InputContext*) const override {}
  };
  // A candidate clicked in the panel, picked as a click in Project Key's window picks it.
  class Word : public fcitx::CandidateWord {
   public:
    Word(Session* session, const std::string& text, int row, int index)
        : fcitx::CandidateWord(fcitx::Text(text)), session_(session), row_(row), index_(index) {}
    void select(fcitx::InputContext*) const override {
      Active active(session_);
      session_->review.clickCandidate(row_, index_);
    }

   private:
    Session* session_;
    int row_, index_;
  };
  class SymbolWord : public fcitx::CandidateWord {
   public:
    SymbolWord(Session* session, const std::string& text, int slot)
        : fcitx::CandidateWord(fcitx::Text(text)), session_(session), slot_(slot) {}
    void select(fcitx::InputContext*) const override {
      Active active(session_);
      session_->controller.clickSymbolSlot(slot_);
    }

   private:
    Session* session_;
    int slot_;
  };
  class SymbolPinWord : public fcitx::CandidateWord {
   public:
    SymbolPinWord(Session* session, bool pinned)
        : fcitx::CandidateWord(fcitx::Text(Interface::Tr(pinned ? "取消釘選" : "釘選"))), session_(session) {}
    void select(fcitx::InputContext*) const override {
      Active active(session_);
      session_->controller.toggleSymbolPin();
    }

   private:
    Session* session_;
  };

  fcitx::Instance* instance_;
  Panel& panel_;
  fcitx::InputContext& ic_;
  const Dictate& dictate_;
  const Environment& environment_;
  std::string dictationText_;  // in Fcitx5's panel
  std::optional<PanelContent> shown_;  // in Fcitx5's panel, for a hint to join
  CommitBatch commits_;

 public:
  Controller controller;  // after the members it calls back into
  InPlaceReview review{controller, *this, *environment_.settings};
};

Active::Active(Session* session) : session(session), previous(std::exchange(gActive, session)) {
  if (session) session->beginBatch();
}
Active::~Active() {
  if (session) session->endBatch();
  gActive = previous;
}

// Setting::kCheckForUpdates: GitHub's latest release, fetched by curl on a thread of its own so Fcitx5
// never waits on the network; a newer one is handed back on Fcitx5's thread.
// shortcut: needs the curl command, which the install instructions use too; link libcurl if a desktop lacks it.
class UpdateCheck {
 public:
  explicit UpdateCheck(fcitx::EventLoop& loop) { dispatcher_.attach(&loop); }
  ~UpdateCheck() {
    if (thread_.joinable()) thread_.join();
    dispatcher_.detach();
  }
  // found(version) once the release is newer; nothing when it is not, or the check failed. A check
  // still going is left to finish.
  void run(std::function<void(const std::string&)> found) {
    if (running_) return;
    if (thread_.joinable()) thread_.join();
    running_ = true;
    thread_ = std::thread([this, found = std::move(found)] {
      std::string release;
      std::string command = std::string("curl -fsSL --max-time 20 -H 'User-Agent: ProjectKey' ") + kLatestRelease + " 2>/dev/null";
      if (FILE* pipe = popen(command.c_str(), "r")) {
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof buffer, pipe)) > 0;) release.append(buffer, n);
        pclose(pipe);
      }
      std::optional<std::string> newer = NewerRelease(release, PROJECTKEY_VERSION);
      dispatcher_.schedule([this, newer, found] {
        running_ = false;
        if (newer) found(*newer);
      });
    });
  }

 private:
  fcitx::EventDispatcher dispatcher_;
  std::thread thread_;
  bool running_ = false;  // on Fcitx5's thread only
};

// Dictation (Setting::kDictation): the microphone records on Fcitx5's thread while the dictation key is
// held, and the speech model the settings windows download transcribes in a program of its own
// (projectkey-speech, core/engine/speech/SpeechHelper.cpp), which a thread here starts and talks to; what
// was said goes back on Fcitx5's thread. Built without llama.cpp, there is never a model, and the
// dictation key stays an ordinary key.
class Dictation {
 public:
  // What was said; nullopt when no model could load to transcribe it.
  using Answer = std::function<void(const std::optional<std::string>&)>;
  Dictation(fcitx::EventLoop& loop, const Environment& env) : env_(env) {
    dispatcher_.attach(&loop);
    thread_ = std::thread([this] { run(); });
  }
  ~Dictation() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
#ifdef PROJECTKEY_ADVANCED_MODEL
    stopHelper();
#endif
    dispatcher_.detach();
  }
  // What a recording started now listens with. Fcitx5's thread, as are the methods below.
  SpeechChoice choose() const { return ChooseSpeechModel(env_, downloaded_[0], downloaded_[1]); }
  // Finds the downloads again and drops the model, which the next recording loads anew: the newest download, or
  // none while dictation is off. The model of the mode typed in now starts loading at once.
  void reload() {
    for (int model : {0, 1}) downloaded_[model] = !NewestDownload(SettingsRows::DownloadedSpeech(model)).empty();
    int warm = choose().model;
    std::lock_guard<std::mutex> lock(mutex_);
    reload_ = true;
    warm_ = warm;
    wake_.notify_all();
  }
  // As dictation (Setting::kDictation) is turned on or off: a model takes about 1 GB, so its program runs only
  // while dictation is on, one model at a time.
  void turn(bool on) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      if (on == on_) return;
      on_ = on;
    }
    reload();
  }
  // From the microphone of that name, or the default; false when it cannot be opened, or no model is
  // downloaded for the mode. The model loads while it records.
  bool record(const std::string& microphone) {
#ifdef PROJECTKEY_ADVANCED_MODEL
    recording_ = choose();
    if (recording_.model < 0 || !microphone_.start(kSpeechSampleRate, microphone)) return false;
    preview_ = {};
    std::lock_guard<std::mutex> lock(mutex_);
    warm_ = recording_.model;
    wake_.notify_all();
    return true;
#else
    return false;
#endif
  }
  float level() const {
#ifdef PROJECTKEY_ADVANCED_MODEL
    return microphone_.level();
#else
    return 0;
#endif
  }
  // Stops recording and transcribes what was recorded.
  void transcribe(Answer answer) {
    drop();  // a preview under way
#ifdef PROJECTKEY_ADVANCED_MODEL
    ask(microphone_.stop(), std::move(answer));
#endif
  }
  // While recording: has what was said since the last answer transcribed, and answers with all that was said so far.
  // Nothing while an answer is awaited, or without anything new (DictationPreview).
  void preview(std::function<void(const std::string&)> answer) {
#ifdef PROJECTKEY_ADVANCED_MODEL
    std::vector<float> samples = preview_.next(microphone_);
    if (samples.empty()) return;
    ask(std::move(samples), [this, answer = std::move(answer)](const std::optional<std::string>& text) {
      answer(preview_.said(text.value_or("")));
    });
#endif
  }
  // Stops recording, or drops the answer of the transcription under way.
  void cancel() {
#ifdef PROJECTKEY_ADVANCED_MODEL
    microphone_.stop();
#endif
    drop();
  }

 private:
  void drop() {
    std::lock_guard<std::mutex> lock(mutex_);
    generation_++;
    jobs_.clear();
  }
#ifdef PROJECTKEY_ADVANCED_MODEL
  // Transcribes samples on the thread, biased toward the user's words.
  void ask(std::vector<float> samples, Answer answer) {
    std::vector<std::string> words = DictationWords(env_);
    std::lock_guard<std::mutex> lock(mutex_);
    jobs_.push_back({std::move(samples), std::move(words), recording_, std::move(answer), generation_});
    wake_.notify_all();
  }
#endif
  struct Job {
    std::vector<float> samples;
    std::vector<std::string> words;
    SpeechChoice choice;  // as recording started
    Answer answer;
    unsigned generation;  // generation_ when it was asked; a cancel, or the end of the recording, since drops its answer
  };
  void run() {
#ifdef PROJECTKEY_ADVANCED_MODEL
    // A write to a helper that has exited fails with EPIPE here, not with a signal that ends Fcitx5.
    sigset_t pipeSignal;
    sigemptyset(&pipeSignal);
    sigaddset(&pipeSignal, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &pipeSignal, nullptr);
#endif
    for (;;) {
      std::unique_lock<std::mutex> lock(mutex_);
      wake_.wait(lock, [&] { return stopping_ || reload_ || warm_ >= 0 || !jobs_.empty(); });
      if (stopping_) return;
      bool reset = std::exchange(reload_, false), on = on_;
      std::optional<Job> job;
      int model = -1;
      if (!jobs_.empty()) {  // what was recorded goes before loading the model of a recording since
        job = std::move(jobs_.front());
        jobs_.erase(jobs_.begin());
        model = job->choice.model;
      } else {
        model = std::exchange(warm_, -1);
      }
      bool cancelled = job && job->generation != generation_;
      lock.unlock();
      if (cancelled) continue;
      std::optional<std::string> text;
      if (job && !on) text.emplace();  // dictation turned off since it recorded: nothing heard, not a load failure
#ifdef PROJECTKEY_ADVANCED_MODEL
      if (reset) {
        stopHelper();
        failed_ = {};
      }
      bool ready = on && model >= 0 && (load(model) || (job && job->choice.fallback >= 0 && load(job->choice.fallback)));
      if (job && ready) {
        text.emplace();
        auto superseded = [this] {
          std::lock_guard<std::mutex> g(mutex_);
          return stopping_ || !jobs_.empty();
        };
        if (!job->samples.empty() && !SpeechIPC::Ask(toHelper_, fromHelper_, job->samples, job->words, *text, owed_, superseded)) {
          FCITX_ERROR() << "Project Key: the speech helper exited";
          stopHelper();  // killed for its memory, most likely: this recording is lost, and the next starts another
          text->clear();
        }
      }
#endif
      if (!job) continue;
      dispatcher_.schedule([this, answer = std::move(job->answer), text = std::move(text), generation = job->generation] {
        bool valid = false;
        {
          std::lock_guard<std::mutex> g(mutex_);
          valid = (generation == generation_);
        }
        if (valid) answer(text);
      });
    }
  }
#ifdef PROJECTKEY_ADVANCED_MODEL
  // Ends the helper, and with it the model's memory: closing its input is its cue to exit.
  void stopHelper() {
    if (toHelper_ >= 0) close(toHelper_);
    if (fromHelper_ >= 0) close(fromHelper_);
    toHelper_ = fromHelper_ = -1;
    helperModel_ = -1;
    owed_ = false;
    if (helper_ <= 0) return;
    pid_t pid = helper_;
    helper_ = -1;
    int status = 0;
    for (int signal : {0, SIGTERM}) {  // on its own, then asked to; one still transcribing does not see its input close
      if (signal) kill(pid, signal);
      for (int i = 0; i < 20; i++) {
        pid_t waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid || waited < 0) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
  }
  // Whether the helper runs the newest download of model, started in place of another's; a model that
  // failed to load is tried again only after reload.
  bool load(int model) {
    if (helperModel_ == model) return true;
    if (failed_[model]) return false;
    stopHelper();
    failed_[model] = true;
    std::filesystem::path folder = SettingsRows::DownloadedSpeech(model);
    std::filesystem::path dir = NewestDownload(folder);
    if (dir.empty()) return false;
    int toChild[2], fromChild[2];
    if (pipe2(toChild, O_CLOEXEC) != 0) return false;
    if (pipe2(fromChild, O_CLOEXEC) != 0) {
      close(toChild[0]);
      close(toChild[1]);
      return false;
    }
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, toChild[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, fromChild[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclosefrom_np(&actions, 3);  // the models' files, which McBopomofo opens to be inherited
    std::string dirArg = dir.string();
    std::string threads = std::to_string(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8));
    char program[] = PROJECTKEY_SPEECH_HELPER;
    char* arguments[] = {program, dirArg.data(), threads.data(), nullptr};
    pid_t pid = -1;
    int spawned = posix_spawn(&pid, program, &actions, nullptr, arguments, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(toChild[0]);
    close(fromChild[1]);
    if (spawned != 0) {
      close(toChild[1]);
      close(fromChild[0]);
      FCITX_ERROR() << "Project Key: cannot start " << program << ": " << std::strerror(spawned);
      return false;
    }
    helper_ = pid;
    toHelper_ = toChild[1];
    fromHelper_ = fromChild[0];
    int32_t rate = 0;  // what the helper says first, once the model is loaded
    if (!SpeechIPC::ReadI32(fromHelper_, rate) || rate != kSpeechSampleRate) {
      FCITX_ERROR() << "Project Key: cannot load the speech model in " << dir;
      stopHelper();
      return false;
    }
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
      if (entry.path().filename() < dir.filename() && entry.path().extension() != ".partial") std::filesystem::remove_all(entry.path(), error);
    }
    failed_[model] = false;
    helperModel_ = model;
    return true;
  }
#endif

  const Environment& env_;
  fcitx::EventDispatcher dispatcher_;
  bool downloaded_[2] = {};  // Fcitx5's thread
  std::mutex mutex_;  // over generation_ and the ones below it
  unsigned generation_ = 0;
  std::condition_variable wake_;
  bool stopping_ = false, reload_ = false, on_ = false;
  int warm_ = -1;  // the model to load ahead of what it will transcribe
  std::vector<Job> jobs_;
#ifdef PROJECTKEY_ADVANCED_MODEL
  Microphone microphone_;  // Fcitx5's thread, as are the two below
  SpeechChoice recording_;
  DictationPreview preview_;
  pid_t helper_ = -1;      // the thread's, as are the five below
  int toHelper_ = -1, fromHelper_ = -1;
  int helperModel_ = -1;  // what helper_ runs
  bool owed_ = false;     // it has yet to answer an ask that gave way to the next (SpeechIPC::Ask)
  std::array<bool, 2> failed_{};
#endif
  std::thread thread_;  // last: it runs on the members above
};

// What the settings windows (Settings/Qt.cpp, Settings/Gtk.cpp) ask of the engine over D-Bus,
// at /projectkey on Fcitx5's own bus name: forgetting the choices, which live
// only in this process, switching to models they downloaded, and every setting's default.
class SettingsObject : public fcitx::dbus::ObjectVTable<SettingsObject> {
 public:
  SettingsObject(Environment& environment, Config& config, std::function<void()> reloadAdvanced, std::function<void()> refreshLanguage)
      : environment_(environment), config_(config), reloadAdvanced_(std::move(reloadAdvanced)), refreshLanguage_(std::move(refreshLanguage)) {}
  void refreshLanguage() { refreshLanguage_(); }
  void clearChoices() { ClearChoices(environment_, /*clearStats=*/false); }
  void clearAll(const std::string& token) { ClearChoices(environment_, SettingsRows::ConsumeClearAllToken(token)); }
  void resetSettings() {
    fcitx::RawConfig defaults;
    Config().save(defaults);
    config_.load(defaults);
    fcitx::safeSaveAsIni(config_, kConfigPath);
  }
  // Also after the advanced model was downloaded or removed.
  void reloadModels() {
    if (!UseNewestModels(environment_)) FCITX_ERROR() << "Project Key: cannot load the downloaded models";
    reloadAdvanced_();
  }

 private:
  Environment& environment_;
  Config& config_;
  std::function<void()> reloadAdvanced_, refreshLanguage_;
  FCITX_OBJECT_VTABLE_METHOD(refreshLanguage, "RefreshLanguage", "", "");
  FCITX_OBJECT_VTABLE_METHOD(clearChoices, "ClearChoices", "", "");
  FCITX_OBJECT_VTABLE_METHOD(clearAll, "ClearAll", "s", "");
  FCITX_OBJECT_VTABLE_METHOD(resetSettings, "ResetSettings", "", "");
  FCITX_OBJECT_VTABLE_METHOD(reloadModels, "ReloadModels", "", "");
};

class Engine : public fcitx::InputMethodEngineV2 {
  // Defined before its use in the constructor, which needs its deduced type.
  FCITX_ADDON_DEPENDENCY_LOADER(dbus, instance_->addonManager());
  FCITX_ADDON_DEPENDENCY_LOADER(notifications, instance_->addonManager());

 public:
  explicit Engine(fcitx::Instance* instance)
      : instance_(instance), settings_(config_), panel_(instance, settings_), factory_([this](fcitx::InputContext& ic) {
          return new Session(environment_, instance_, panel_, ic, dictate_);
        }) {
    loadConfig();
    // Configure wide background batches before loading SentenceModel, whose computeRoot() initializes Pool::Shared().
    if (PrefixRefineEnabled()) SentenceModel::SetWorkerStart(nullptr, true);
    // The installed models, or newer ones the settings windows downloaded.
    if (!UseNewestModels(environment_)) FCITX_ERROR() << "Project Key: cannot load " << PROJECTKEY_DATA_DIR << "/data.txt";
    loadUserData();
    SettingsRows::DiscardClearAllToken();
    setUpEnvironment();
    instance_->inputContextManager().registerProperty("projectkey", &factory_);
    connectPanel();
    startUpdateChecks();
    checkAction_.setShortText("檢查 Project Key 安裝");
    checkAction_.connect<fcitx::SimpleAction::Activated>([this](fcitx::InputContext* ic) { checkInstall(ic); });
    instance_->userInterfaceManager().registerAction("projectkey-check", &checkAction_);
    if (fcitx::AddonInstance* dbus = this->dbus()) {
      dbus->call<fcitx::IDBusModule::bus>()->addObjectVTable("/projectkey", "org.projectkey.Engine", settingsObject_);
    }
    watchKeys();
    dictation_.turn(settings_.flag(Setting::kDictation));
    watchSwitches();
  }

  void keyEvent(const fcitx::InputMethodEntry&, fcitx::KeyEvent& event) override {
    Session* session = event.inputContext()->propertyFor(&factory_);
    Active active(session);
    Controller& controller = session->controller;
    auto capabilities = event.inputContext()->capabilityFlags();
    controller.setPersonalEnabled(!capabilities.test(fcitx::CapabilityFlag::Password) &&
                                  !capabilities.test(fcitx::CapabilityFlag::Sensitive));
    controller.setFieldKind(FieldKindOf(capabilities));
    fcitx::Key key = event.rawKey();
    fcitx::KeySym sym = key.sym();
    if (!event.isRelease() && SwitchesScript(settings_) && settings_.flag(Setting::kSimplifiedToggle) &&
        event.key().check(config_.simplifiedKey->normalize())) {
      controller.toggleSimplified();
      syncMenu(event.inputContext());
      event.filterAndAccept();
      return;
    }
    if (!event.isRelease() && settings_.flag(Setting::kOcr) &&
        !event.inputContext()->capabilityFlags().test(fcitx::CapabilityFlag::Password) &&
        !event.inputContext()->capabilityFlags().test(fcitx::CapabilityFlag::Sensitive) &&
        event.key().check(config_.ocrKey->normalize())) {
      if (!event.key().states().test(fcitx::KeyState::Repeat)) {
        launchOcr(event.inputContext());
      }
      event.filterAndAccept();
      return;
    }
    // While dictation is on, its key is Project Key's, pressed and released.
    if (handleDictationKey(controller, event)) return;
    switch (sym) {
      case FcitxKey_Shift_L:
      case FcitxKey_Shift_R:
        controller.setCapsLock(key.states().test(fcitx::KeyState::CapsLock));
        controller.handleShift(!event.isRelease(), sym == FcitxKey_Shift_R ? ShiftKey::kRight : ShiftKey::kLeft);
        return;
      case FcitxKey_Caps_Lock:
        if (!event.isRelease()) {
          // On X11/Wayland, KeyPress carries the CapsLock modifier state before the toggle takes effect.
          controller.handleCapsLock(!key.states().test(fcitx::KeyState::CapsLock));
        } else {
          controller.setCapsLock(key.states().test(fcitx::KeyState::CapsLock));
        }
        return;
      case FcitxKey_Control_L:
      case FcitxKey_Control_R:
      case FcitxKey_Alt_L:
      case FcitxKey_Alt_R:
      case FcitxKey_Super_L:
      case FcitxKey_Super_R:
      case FcitxKey_Meta_L:
      case FcitxKey_Meta_R:
      case FcitxKey_ISO_Level3_Shift:
        if (!event.isRelease()) controller.handleOtherModifier();
        return;
      default:
        break;
    }
    if (event.isRelease()) return;

    KeyEvent k;
    fcitx::KeyStates states = key.states();
    k.repeat = states.test(fcitx::KeyState::Repeat);
    if (key.code() >= 9 && key.code() < 136) k.physicalKey = key.code() - 8;
    k.shift = states.test(fcitx::KeyState::Shift);
    k.control = states.test(fcitx::KeyState::Ctrl);
    k.alt = states.test(fcitx::KeyState::Alt);
    k.win = states.test(fcitx::KeyState::Super);
    k.capsLock = states.test(fcitx::KeyState::CapsLock);
    k.isP = sym == FcitxKey_p || sym == FcitxKey_P;
    k.emojiList = *config_.emojiList && *config_.emojiKey != fcitx::Key(FcitxKey_asciitilde) && event.key().check(config_.emojiKey->normalize());
    k.numpad = (sym >= FcitxKey_KP_Multiply && sym <= FcitxKey_KP_9) || sym == FcitxKey_KP_Equal;
    switch (sym) {
      case FcitxKey_space: k.key = Key::kSpace; k.characters = " "; break;
      case FcitxKey_Return:
      case FcitxKey_KP_Enter: k.key = Key::kReturn; break;
      case FcitxKey_Tab:
      case FcitxKey_ISO_Left_Tab: k.key = Key::kTab; break;
      case FcitxKey_BackSpace: k.key = Key::kBackspace; break;
      case FcitxKey_Escape: k.key = Key::kEscape; break;
      case FcitxKey_Left:
      case FcitxKey_KP_Left: k.key = Key::kLeft; break;
      case FcitxKey_Right:
      case FcitxKey_KP_Right: k.key = Key::kRight; break;
      case FcitxKey_Up:
      case FcitxKey_KP_Up: k.key = Key::kUp; break;
      case FcitxKey_Down:
      case FcitxKey_KP_Down: k.key = Key::kDown; break;
      case FcitxKey_Home:
      case FcitxKey_KP_Home: k.key = Key::kHome; break;
      case FcitxKey_End:
      case FcitxKey_KP_End: k.key = Key::kEnd; break;
      case FcitxKey_Page_Up:
      case FcitxKey_KP_Page_Up: k.key = Key::kPageUp; break;
      case FcitxKey_Page_Down:
      case FcitxKey_KP_Page_Down: k.key = Key::kPageDown; break;
      case FcitxKey_Delete:
      case FcitxKey_KP_Delete: k.key = Key::kForwardDelete; break;
      case FcitxKey_F6: k.key = Key::kF6; break;
      case FcitxKey_F7: k.key = Key::kF7; break;
      case FcitxKey_F8: k.key = Key::kF8; break;
      case FcitxKey_F9: k.key = Key::kF9; break;
      case FcitxKey_F10: k.key = Key::kF10; break;
      default:
        k.characters = fcitx::Key::keySymToUTF8(sym);  // the layout has applied Shift and Caps Lock
        k.dead = sym >= FcitxKey_dead_grave && sym <= FcitxKey_dead_longsolidusoverlay;
        if (k.dead && k.characters.empty()) {
          switch (sym) {
            case FcitxKey_dead_grave: k.characters = "`"; break;
            case FcitxKey_dead_circumflex: k.characters = "^"; break;
            case FcitxKey_dead_tilde: k.characters = "~"; break;
            case FcitxKey_dead_acute: k.characters = "\xc2\xb4"; break;
            default: break;
          }
        }
        // evdev's KEY_1 to KEY_9 (2 to 10), 8 below X's codes.
        if (key.code() >= 10 && key.code() <= 18) k.digitKey = static_cast<char>('1' + key.code() - 10);
        break;
    }
    if (session->review.handleKey(k)) event.filterAndAccept();
    // The key's preedit has gone to the app: now the sentence model reads the composition (Controller::refine).
    if (controller.refinePending()) {
      refined_ = instance_->eventLoop().addDeferEvent([this, ic = event.inputContext()->watch()](fcitx::EventSource*) {
        if (fcitx::InputContext* context = ic.get()) {
          Session* refining = context->propertyFor(&factory_);
          Active active(refining);
          refining_ = context->watch();
          refining->controller.refineAfterKey();
        }
        refined_.reset();
        return true;
      });
    }
    if (environment_.fullWidth != shownFullWidth_) syncMenu(event.inputContext());  // Shift+Space
  }

  // Focus left the field, or the app reset it (a click in the text): the app
  // keeps the preedit as text itself (Qt does), so the engine only forgets it;
  // committing too would type it twice. Any other reset (switching input
  // methods) commits it.
  void reset(const fcitx::InputMethodEntry&, fcitx::InputContextEvent& event) override {
    if (event.type() != fcitx::EventType::InputContextReset) panel_.hideKeyboard();
    Session* session = event.inputContext()->propertyFor(&factory_);
    Active active(session);
    if (event.type() == fcitx::EventType::InputContextFocusOut || event.type() == fcitx::EventType::InputContextReset) {
      // The app ended only the preview: the recording goes on, until the key held for it is released.
      bool recording = session->controller.dictationPreviewEnded() && event.type() == fcitx::EventType::InputContextReset;
      if (!recording) {
        dictationShortcut_.reset();
        session->controller.reset();
      }
      session->clearPreedit();
      if (event.type() == fcitx::EventType::InputContextFocusOut) session->focusLeft();
    } else {
      dictationShortcut_.reset();
      session->controller.deactivate();
      SyncCapsLock(environment_, /*leaving=*/true);
    }
  }

  void activate(const fcitx::InputMethodEntry&, fcitx::InputContextEvent& event) override {
    dictation_.turn(settings_.flag(Setting::kDictation));  // also after 恢復設定, which sets no config through setConfig
    Session* session = event.inputContext()->propertyFor(&factory_);
    Active active(session);
    auto flags = event.inputContext()->capabilityFlags();
    session->controller.setPersonalEnabled(!flags.test(fcitx::CapabilityFlag::Password) &&
                                           !flags.test(fcitx::CapabilityFlag::Sensitive));
    FieldKind kind = FieldKindOf(flags);
    session->controller.setFieldKind(kind);
    if (kind == FieldKind::kPassword) SyncCapsLock(environment_, /*leaving=*/true);
    session->controller.setApp(event.inputContext()->program());  // empty when the frontend cannot tell, as for some Wayland apps
    if (event.type() == fcitx::EventType::InputContextFocusIn) session->focused();
    else session->controller.showMode();
    if (keyboardVisible_) panel_.showKeyboard(*event.inputContext());
    if (unfocusedDictation_) {
      session->controller.insertDictation(*unfocusedDictation_);
      unfocusedDictation_.reset();
    }
    syncMenu(event.inputContext());
  }

  // COSMIC's panel tints a tray icon with its text color, which turns the colored icon into
  // a blank square: there it gets the one-color icon with the ㄅ cut out.
  std::string subModeIconImpl(const fcitx::InputMethodEntry&, fcitx::InputContext&) override {
    const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
    return desktop && std::strstr(desktop, "COSMIC") ? "fcitx-projectkey-symbolic" : "";
  }

  std::string subMode(const fcitx::InputMethodEntry&, fcitx::InputContext& ic) override {
    Session* session = ic.propertyFor(&factory_);
    if (session && session->controller.englishMode()) return "英";
    return ProjectKey::EnglishModeActive(environment_) ? "英" : ProjectKey::JapaneseModeActive(environment_) ? "日" : "中";
  }
  std::string subModeLabelImpl(const fcitx::InputMethodEntry&, fcitx::InputContext& ic) override {
    Session* session = ic.propertyFor(&factory_);
    return ProjectKey::ModeLabel(environment_, session && session->controller.fieldDirect());
  }

  const fcitx::Configuration* getConfig() const override { return &config_; }
  void setConfig(const fcitx::RawConfig& raw) override {
    config_.load(raw, true);
    fcitx::safeSaveAsIni(config_, kConfigPath);
    if (!settings_.flag(Setting::kEnglishMode)) environment_.englishMode = false;
    dictation_.turn(settings_.flag(Setting::kDictation));  // the settings windows' toggle
    if (fcitx::InputContext* ic = instance_->mostRecentInputContext(); ic && instance_->inputMethodEngine(ic) == this) {
      ic->updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
    }
  }
  void reloadConfig() override { fcitx::readAsIni(config_, kConfigPath); }

 private:
  void loadConfig() {
    fcitx::RawConfig raw;
    fcitx::readAsIni(raw, kConfigPath);
    config_.load(raw);
    // Fcitx5 saves every option, so only Qwen3-ASR, not the default, tells a 語音模型 chosen before 依輸入模式自動選擇:
    // it stays every mode's, chosen by hand, as KeepSpeechModel keeps it elsewhere.
    if (const std::string* chosen = raw.valueByPath("SpeechModel"); chosen && *chosen == "Qwen3-ASR" && !raw.valueByPath("AutomaticSpeech")) {
      config_.automaticSpeech.setValue(false);
      for (auto* mode : {&config_.speechChinese, &config_.speechEnglish, &config_.speechJapanese}) mode->setValue(SpeechModelChoice::Qwen3ASR);
      fcitx::safeSaveAsIni(config_, kConfigPath);
    }
    // 標點寬度 was the switch 半形標點, whose off is the default now.
    if (const std::string* half = raw.valueByPath("HalfWidthPunctuation"); half && *half == "True") {
      config_.halfWidthPunctuation.setValue(PunctuationWidth::Half);
      fcitx::safeSaveAsIni(config_, kConfigPath);
    }
  }

  void loadUserData() {
    EnableStorage();
    LearningFile::notifyFailure = [](const std::string&, const char* reason) {
      static std::map<std::string, std::chrono::steady_clock::time_point> next;
      auto now = std::chrono::steady_clock::now();
      if (now < next[reason]) return;
      next[reason] = now + std::chrono::minutes(5);
      FCITX_ERROR() << "Project Key: " << reason;
      fcitx::startProcess({"notify-send", "Project Key", Interface::Tr(reason)});
    };
    LearningFile::Migrate(SettingsRows::UserData());
    environment_.userModel = NewUserModel();
    // What the user typed, learned on this computer only.
    if (std::filesystem::path data = SettingsRows::UserData(); !data.empty()) {
      environment_.userChoicesPath = (data / "choices.txt").string();
      environment_.personalPath = (data / "personal.txt").string();
      environment_.userPhrasesPath = (data / "phrases.txt").string();  // edited from the settings windows
    }
    environment_.userChoices = std::make_shared<UserChoices>();
    if (!environment_.userChoicesPath.empty()) environment_.userChoices->load(environment_.userChoicesPath);
    environment_.personal = std::make_shared<PersonalModel>();
    if (!environment_.personalPath.empty()) environment_.personal->load(environment_.personalPath);
  }

  void setUpEnvironment() {
    environment_.settings = &settings_;
    environment_.hintWindow = true;  // beside the candidate window, as on macOS and Windows (Session::showHint)
    environment_.columnsSpannedBy = [this](const std::string& candidate) {
      return gActive && gActive->ownPanel() ? panel_.span(candidate) : Span(candidate);
    };
    environment_.appTypesUnhandledKeys = true;  // a key the engine does not filter reaches the app
    // The sentence reranks run in the background (Controller::refine), each result shown on the main loop, for the
    // session that asked last: deliver() hands it to its controller only while that is the newest rerank of all.
    refineDispatcher_.attach(&instance_->eventLoop());
    environment_.refines->setPost([this] {
      refineDispatcher_.schedule([this] {
        fcitx::InputContext* ic = refining_.get();
        if (!ic) return;  // its controller went with it, and dropped the rerank
        Session* session = ic->propertyFor(&factory_);
        // Only into a focused field. Leaving one resets its controller, which drops the rerank; one out of focus
        // without that drops it here, so that it is neither left waiting to show nor sent unseen by an Enter later.
        if (!ic->hasFocus()) return session->controller.dropRefine();
        Active active(session);
        environment_.refines->deliver();
      });
    });
  }

  void connectPanel() {
    panel_.keyboardClicked = [this](const DesktopKeyboard::Click& click) { clickKeyboard(click); };
    panel_.clicked = [this](fcitx::InputContext& ic, const Metrics::PanelHit& hit) {
      Session* session = ic.propertyFor(&factory_);
      Active active(session);
      switch (hit.kind) {
        case Metrics::PanelHit::kChevron:
          session->controller.toggleGrid();
          break;
        case Metrics::PanelHit::kSymbolTab:
          session->controller.clickSymbolTab(hit.index);
          break;
        case Metrics::PanelHit::kSymbolKey:
          session->controller.clickSymbolSlot(hit.index);
          break;
        case Metrics::PanelHit::kSymbolPin:
          session->controller.toggleSymbolPin();
          break;
        case Metrics::PanelHit::kSymbolClose:
          session->controller.closeSymbolKeyboard();
          break;
        case Metrics::PanelHit::kSymbolActionTab:
          session->controller.nextSymbolTab(false);
          break;
        case Metrics::PanelHit::kSymbolActionEnter:
          session->controller.confirmSymbolSelection();
          break;
        default:
          session->review.clickCandidate(hit.row, hit.index);
          break;
      }
    };
    panel_.scrolled = [this](fcitx::InputContext& ic, int rows) {
      Session* session = ic.propertyFor(&factory_);
      Active active(session);
      session->controller.scrollCandidates(rows);
    };
  }

  void clickKeyboard(const DesktopKeyboard::Click& click) {
    auto* ic = instance_->mostRecentInputContext();
    if (!keyboardVisible_ || !ic || !ic->hasFocus() || instance_->inputMethodEngine(ic) != this) return;
    if (click.kind == DesktopKeyboard::Hit::kClose) {
      runMenuCommand(MenuCommand::kOnScreenKeyboard, ic);
      return;
    }
    Session* session = ic->propertyFor(&factory_);
    Active active(session);
    auto& controller = session->controller;
    if (click.kind == DesktopKeyboard::Hit::kExpand) {
      controller.toggleGrid();
      return;
    }
    if (click.kind == DesktopKeyboard::Hit::kCandidate) {
      session->review.clickCandidate(click.row, click.index);
      return;
    }
    const OskTapResult& tap = *click.tap;
    auto flags = ic->capabilityFlags();
    controller.setPersonalEnabled(!flags.test(fcitx::CapabilityFlag::Password) &&
                                  !flags.test(fcitx::CapabilityFlag::Sensitive));
    controller.setFieldKind(FieldKindOf(flags));
    if (tap.hasKeyEvent && session->review.handleKey(tap.keyEvent)) {
      if (controller.refinePending()) controller.refine();
    } else if (tap.hasKeyEvent && tap.keyEvent.key == Key::kBackspace) {
      session->flushCommit();
      fcitx::Key back(FcitxKey_BackSpace);
      ic->forwardKey(back);
      ic->forwardKey(back, true);
    } else if (!tap.directText.empty()) {
      if (controller.isComposing() || controller.reviewing()) controller.deactivate();
      session->insertText(tap.directText);
    }
  }

  void startUpdateChecks() {
    // Not at once: Fcitx5 starts with the session, often before the network is up.
    updateTimer_ = instance_->eventLoop().addTimeEvent(
        CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kFirstUpdateCheckUs, 0, [this](fcitx::EventSourceTime* timer, uint64_t) {
          checkForUpdate();
          timer->setNextInterval(std::chrono::duration_cast<std::chrono::microseconds>(kUpdateCheckInterval).count());
          timer->setOneShot();
          return true;
        });
  }

  void watchKeys() {
    // Fcitx5 takes Left Shift (AltTriggerKeys) to switch input methods before
    // an engine sees it, and back only when Shift made the last switch, so from
    // Project Key it went to English one way. While Project Key is on, Shift is
    // always its own, for language switching or dictation or nothing.
    // Give a configured Alt dictation key the same early access as Shift.
    modifierWatcher_ = instance_->watchEvent(
        fcitx::EventType::InputContextKeyEvent, fcitx::EventWatcherPhase::PreInputMethod, [this](fcitx::Event& e) {
          auto& event = static_cast<fcitx::KeyEvent&>(e);
          fcitx::KeySym sym = event.rawKey().sym();
          const bool shift = sym == FcitxKey_Shift_L || sym == FcitxKey_Shift_R;
          if ((!shift && sym != FcitxKey_Alt_L && sym != FcitxKey_Alt_R) ||
              instance_->inputMethodEngine(event.inputContext()) != this) {
            return;
          }

          Session* session = event.inputContext()->propertyFor(&factory_);
          Active active(session);
          auto flags = event.inputContext()->capabilityFlags();
          session->controller.setPersonalEnabled(!flags.test(fcitx::CapabilityFlag::Password) &&
                                                 !flags.test(fcitx::CapabilityFlag::Sensitive));
          session->controller.setFieldKind(FieldKindOf(flags));
          if (handleDictationKey(session->controller, event) || !shift)
            return;
          const auto mods = event.rawKey().states();
          if (mods.test(fcitx::KeyState::Ctrl) || mods.test(fcitx::KeyState::Alt) || mods.test(fcitx::KeyState::Super))
            session->controller.handleOtherModifier();
          else
            session->controller.handleShift(!event.isRelease(), sym == FcitxKey_Shift_R ? ShiftKey::kRight : ShiftKey::kLeft);
          event.filter();  // the app still gets the key
        });
    caretWatcher_ = instance_->watchEvent(
        fcitx::EventType::InputContextCursorRectChanged, fcitx::EventWatcherPhase::Default, [this](fcitx::Event& e) {
          fcitx::InputContext* ic = static_cast<fcitx::InputContextEvent&>(e).inputContext();
          if (instance_->inputMethodEngine(ic) == this) ic->propertyFor(&factory_)->caretMoved();
        });
  }

  void watchSwitches() {
    // Fcitx5 announces the input method switched to in its own panel, which its theme draws away from
    // the caret on GNOME. Switching to or from Project Key where its window reaches, the announcement
    // is taken out before that panel is drawn (Fcitx5 sets it after this phase, in the same dispatch,
    // and draws later): the 中／英 badge shows Project Key (activate), and shows the text of any other.
    switchWatcher_ = instance_->watchEvent(
        fcitx::EventType::InputContextSwitchInputMethod, fcitx::EventWatcherPhase::PostInputMethod, [this](fcitx::Event& e) {
          auto& event = static_cast<fcitx::InputContextSwitchInputMethodEvent&>(e);
          fcitx::InputContext* ic = event.inputContext();
          bool to = instance_->inputMethodEngine(ic) == this;
          if ((!to && event.oldInputMethod() != SettingsRows::kInputMethod) || !panel_.shows(*ic)) return;
          announcing_ = ic->watch();
          leaving_ = !to;
          announced_ = instance_->eventLoop().addDeferEvent([this](fcitx::EventSource*) {
            announcing_.unwatch();
            announced_.reset();
            return true;
          });
        });
    announcementWatcher_ = instance_->watchEvent(
        fcitx::EventType::InputContextUpdateUI, fcitx::EventWatcherPhase::PreInputMethod, [this](fcitx::Event& e) {
          auto& event = static_cast<fcitx::InputContextUpdateUIEvent&>(e);
          fcitx::InputContext* ic = event.inputContext();
          if (ic != announcing_.get() || event.component() != fcitx::UserInterfaceComponent::InputPanel) return;
          announcing_.unwatch();
          std::string text = TakeAnnouncement(ic->inputPanel());
          if (leaving_ && !text.empty()) ic->propertyFor(&factory_)->showIndicator(text);
        });
  }

  bool handleDictationKey(Controller& controller, fcitx::KeyEvent& event) {
    if (!kDictates || !settings_.flag(Setting::kDictation)) return false;
    using Action = DictationShortcut::Action;
    auto action = dictationShortcut_.update(*config_.dictationKey, event.rawKey(), event.key(), event.isRelease());
    if (action == Action::Pass) return false;
    if (action == Action::Press && environment_.dictation.phase == DictationState::kIdle && dictation_.choose().model < 0) {
      controller.dictationUnavailable(false);
    } else if (action == Action::Press || action == Action::Release) {
      controller.dictationKey(action == Action::Press);
    }
    event.filterAndAccept();
    return true;
  }

  // The input method menu (InputMenu.h), then 檢查 Project Key 安裝, Linux's own; each item's action is
  // made the first time it shows.
  void syncMenu(fcitx::InputContext* ic) {
    fcitx::StatusArea& menu = ic->statusArea();
    menu.clearGroup(fcitx::StatusGroup::InputMethod);
    Interface::selection = Interface::Read();
    checkAction_.setShortText(Interface::Tr("檢查 Project Key 安裝"));
    std::string release = settings_.flag(Setting::kCheckForUpdates) ? newerRelease_ : "";
    for (const MenuItem& item : InputMenu(SwitchesScript(settings_), WritesSimplified(environment_), environment_.fullWidth, release,
                                          settings_.flag(Setting::kFullWidthToggle), panel_.shows(*ic), keyboardVisible_,
                                          GameState::kNotOffered, settings_.flag(Setting::kOcr))) {
      auto [at, made] = menuActions_.try_emplace(item.command);
      fcitx::SimpleAction& action = at->second;
      if (made) {
        action.setSeparator(item.command == MenuCommand::kSeparator);
        action.connect<fcitx::SimpleAction::Activated>([this, command = item.command](fcitx::InputContext* ic) { runMenuCommand(command, ic); });
        instance_->userInterfaceManager().registerAction("projectkey-menu-" + std::to_string(static_cast<unsigned>(item.command)), &action);
      }
      action.setShortText(Interface::FormatLabel(item.title, Interface::Language()));
      action.setCheckable(item.checkable);
      action.setChecked(item.checked);
      action.update(ic);
      menu.addAction(fcitx::StatusGroup::InputMethod, &action);
    }
    menu.addAction(fcitx::StatusGroup::InputMethod, &checkAction_);
    checkAction_.update(ic);
    shownFullWidth_ = environment_.fullWidth;
    ic->updateUserInterface(fcitx::UserInterfaceComponent::StatusArea);
  }
  void runMenuCommand(MenuCommand command, fcitx::InputContext* ic) {
    switch (command) {
      case MenuCommand::kSimplified:
      case MenuCommand::kFullWidth: {
        if (!ic || instance_->inputMethodEngine(ic) != this) return;
        Session* session = ic->propertyFor(&factory_);
        Active active(session);
        if (command == MenuCommand::kSimplified) {
          session->controller.toggleSimplified();
        } else {
          session->controller.toggleFullWidth();
        }
        syncMenu(ic);
        return;
      }
      case MenuCommand::kUpdate:  // the settings window's 關於 updates to it
      case MenuCommand::kSettings:
        fcitx::startProcess({PROJECTKEY_SETTINGS});
        return;
      case MenuCommand::kEditPhrases:
        EditUserFile("phrases.txt");
        return;
      case MenuCommand::kEditExcluded:
        EditUserFile("exclude-phrases.txt");
        return;
      case MenuCommand::kOnScreenKeyboard:
        keyboardVisible_ = !keyboardVisible_;
        if (keyboardVisible_) {
          panel_.showKeyboard(*ic, settings_.get(Setting::kKeyboardLayout) >= 5);
        } else {
          panel_.hideKeyboard();
        }
        syncMenu(ic);
        return;
      case MenuCommand::kOcr:
        launchOcr(ic);
        return;
      case MenuCommand::kGameMode:  // not offered here yet
      case MenuCommand::kSeparator:
        return;
    }
  }
  void checkForUpdate() {
#ifdef PROJECTKEY_OFFLINE
    return;
#endif
    if (!settings_.flag(Setting::kCheckForUpdates)) return;
    updates_.run([this](const std::string& version) {
      newerRelease_ = version;
      // The menu of the app typed in now; others get the item as Project Key next turns on in them.
      fcitx::InputContext* ic = instance_->mostRecentInputContext();
      if (!ic || instance_->inputMethodEngine(ic) != this || !settings_.flag(Setting::kCheckForUpdates)) return;
      syncMenu(ic);
    });
  }
  void reloadAdvanced() {
    dictation_.reload();
  }
  void launchOcr(fcitx::InputContext* ic) {
#ifdef PROJECTKEY_OCR_HELPER
    if (!settings_.flag(Setting::kOcr)) return;
    if (ic && (ic->capabilityFlags().test(fcitx::CapabilityFlag::Password) ||
               ic->capabilityFlags().test(fcitx::CapabilityFlag::Sensitive))) {
      return;
    }
    if (access(PROJECTKEY_OCR_HELPER, X_OK) != 0) return;
    auto target = ic ? ic->watch() : fcitx::TrackableObjectReference<fcitx::InputContext>();
    uint64_t generation = ++ocrGeneration_;
    std::string action = std::to_string(settings_.get(Setting::kOcrAction));
    std::string keepBreaks = std::to_string(settings_.get(Setting::kOcrKeepLineBreaks));
    std::string qr = std::to_string(settings_.get(Setting::kOcrQrCode));
    std::string engine = std::to_string(settings_.get(Setting::kOcrEngine));
    uint32_t accent = Metrics::Colors::ThemeOf(settings_.get(Setting::kThemeColor), Metrics::Colors::kNoColor,
                                               static_cast<uint32_t>(settings_.get(Setting::kCustomThemeColor)))
                          .accent;
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%06x", accent & 0xFFFFFFu);
    std::string accentStr(hex);
    std::thread([this, target, generation, action, keepBreaks, qr, engine, accentStr]() mutable {
      int outPipe[2]{-1, -1};
      if (pipe2(outPipe, O_CLOEXEC) != 0) return;
      posix_spawn_file_actions_t actions;
      posix_spawn_file_actions_init(&actions);
      posix_spawn_file_actions_adddup2(&actions, outPipe[1], STDOUT_FILENO);
      char program[] = PROJECTKEY_OCR_HELPER;
      char flagAction[] = "--action";
      char flagKeepBreaks[] = "--keep-breaks";
      char flagQr[] = "--qr";
      char flagEngine[] = "--engine";
      char flagAccent[] = "--accent";
      char* argv[] = {program,       flagAction, action.data(), flagKeepBreaks, keepBreaks.data(), flagQr,
                      qr.data(),     flagEngine, engine.data(), flagAccent,     accentStr.data(),  nullptr};
      pid_t pid = -1;
      int spawned = posix_spawn(&pid, program, &actions, nullptr, argv, environ);
      posix_spawn_file_actions_destroy(&actions);
      close(outPipe[1]);
      if (spawned != 0) {
        close(outPipe[0]);
        return;
      }
      FILE* stream = fdopen(outPipe[0], "rb");
      if (!stream) {
        close(outPipe[0]);
        int status = 0;
        waitpid(pid, &status, 0);
        return;
      }
      uint8_t hdr[4]{};
      while (std::fread(hdr, 1, sizeof(hdr), stream) == sizeof(hdr)) {
        uint32_t len = static_cast<uint32_t>(hdr[0]) | (static_cast<uint32_t>(hdr[1]) << 8) |
                       (static_cast<uint32_t>(hdr[2]) << 16) | (static_cast<uint32_t>(hdr[3]) << 24);
        if (len == 0 || len > (1u << 20)) break;
        std::string text(len, '\0');
        if (std::fread(text.data(), 1, len, stream) != len) break;
        refineDispatcher_.schedule([this, target, generation, text = std::move(text)]() {
          if (generation != ocrGeneration_ || !settings_.flag(Setting::kOcr)) return;
          fcitx::InputContext* ctx = target.get();
          if (ctx && ctx->hasFocus() && !ctx->capabilityFlags().test(fcitx::CapabilityFlag::Password) &&
              !ctx->capabilityFlags().test(fcitx::CapabilityFlag::Sensitive)) {
            ctx->commitString(text);
          }
        });
      }
      std::fclose(stream);
      int status = 0;
      waitpid(pid, &status, 0);
    }).detach();
#else
    (void)ic;
#endif
  }
  // A step of dictation (Client::dictate), from the session of ic. While recording, the session that
  // has the focus (or else the one it started in) gets the microphone's level to draw.
  bool dictate(DictationStep step, fcitx::InputContext& ic) {
    switch (step) {
      case DictationStep::kRecord: {
        if (!dictation_.record(*config_.microphone)) return false;
        dictating_ = ic.watch();
        // Kept, not destroyed, between recordings: the tick may stop the recording it runs for.
        uint64_t next = fcitx::now(CLOCK_MONOTONIC) + kDictationTickUs;
        if (dictationTimer_) {
          dictationTimer_->setTime(next);
          dictationTimer_->setOneShot();
          return true;
        }
        // An accuracy of 0 means sd-event's default, 250ms, which would coalesce the ticks.
        dictationTimer_ = instance_->eventLoop().addTimeEvent(CLOCK_MONOTONIC, next, 1000, [this](fcitx::EventSourceTime* timer, uint64_t) {
          if (Session* session = dictationSession()) {
            Active active(session);
            session->controller.dictationTick(dictation_.level());
          }
          // Only where the focus is: marked text elsewhere is the app's to lose.
          if (Session* session = dictationSession(/*focused=*/true); session && session->controller.previewsDictation()) {
            dictation_.preview([this](const std::string& text) {
              Session* session = dictationSession(/*focused=*/true);
              if (!session) return;
              Active active(session);
              session->controller.previewDictation(text);
            });
          }
          DictationState::Phase phase = environment_.dictation.phase;
          if (phase == DictationState::kHolding || phase == DictationState::kHandsFree) {
            timer->setNextInterval(kDictationTickUs);
            timer->setOneShot();
          }
          return true;
        });
        return true;
      }
      case DictationStep::kTranscribe:
        if (dictationTimer_) dictationTimer_->setEnabled(false);
        dictation_.transcribe([this](const std::optional<std::string>& text) {
          // Wayland's input method drops what is committed to a field without the focus: there it
          // waits for one of Project Key's to have it. Elsewhere it goes where it was said.
          fcitx::InputContext* said = dictating_.get();
          bool dropsUnfocused = said && std::string_view(said->frontend()).starts_with("wayland");  // wayland, wayland_v2
          if (Session* session = dictationSession(dropsUnfocused)) {
            Active active(session);
            if (text) session->controller.insertDictation(*text);
            else session->controller.dictationFailed();
            return;
          }
          if (text && !text->empty()) unfocusedDictation_ = *text;
          environment_.dictation = {};
          panel_.hideBadge();
        });
        return true;
      case DictationStep::kCancel:
        if (dictationTimer_) dictationTimer_->setEnabled(false);
        dictation_.cancel();
        return true;
    }
    return false;
  }
  // What dictation shows in and types into: the field that has the focus, else (unless focused) the
  // one it started in.
  Session* dictationSession(bool focused = false) {
    for (fcitx::InputContext* ic : {instance_->mostRecentInputContext(), dictating_.get()}) {
      if (ic && instance_->inputMethodEngine(ic) == this && (!focused || ic->hasFocus())) return ic->propertyFor(&factory_);
    }
    return nullptr;
  }

  // The Fcitx5 menu's 檢查 Project Key 安裝: what an install needs, as a notification. ic is
  // the app the menu was opened for, whose candidates may go to Fcitx5's panel instead.
  void checkInstall(fcitx::InputContext* ic) {
    std::vector<std::string> problems;
    if (!environment_.lm || !environment_.lm->isDataModelLoaded()) {
      problems.push_back(std::string("詞庫沒有載入（") + PROJECTKEY_DATA_DIR + "/data.txt）：請重新安裝");
    }
    if (!environment_.isEnglish) {
      problems.push_back(std::string("英文詞表沒有載入（") + PROJECTKEY_DATA_DIR + "/english-words.txt）：請重新安裝");
    }
    if (access(PROJECTKEY_SETTINGS, X_OK) != 0) problems.push_back("找不到設定程式 " + std::string(PROJECTKEY_SETTINGS));
    for (std::string& problem : panel_.problems()) problems.push_back(std::move(problem));
    std::string notes;
    if (ic && panel_.ok() && !panel_.shows(*ic)) {
      notes = "這個 App 的候選字用 Fcitx5 的候選面板。";
      fcitx::RawConfig classicUi;
      fcitx::readAsIni(classicUi, "conf/classicui.conf");
      const std::string* theme = classicUi.valueByPath("Theme");
      if (!theme || *theme != "projectkey") {
        problems.push_back("Fcitx5 的主題不是 Project Key：在 Fcitx5 設定的「附加元件 → 經典使用者介面 → 主題」選 Project Key");
      }
    }
    std::string summary = problems.empty() ? "Project Key 已安裝完成" : "Project Key 安裝有 " + std::to_string(problems.size()) + " 個問題";
    // Lines between, none after: a notification server may show a trailing newline as an empty line.
    std::string body = problems.empty() ? "詞庫、英文字典、字型、候選字窗與設定程式都正常。" : "";
    for (const std::string& problem : problems) body += (body.empty() ? "• " : "\n• ") + problem;
    if (!notes.empty()) body += "\n" + notes;
    FCITX_INFO() << summary << "\n" << body;
    if (fcitx::AddonInstance* notifications = this->notifications()) {
      notifications->call<fcitx::INotifications::sendNotification>("Project Key", 0, "fcitx-projectkey", summary, body,
                                                                   std::vector<std::string>{}, -1, nullptr, nullptr);
    }
  }

  fcitx::Instance* instance_;
  Config config_;
  ConfigSettings settings_;
  bool keyboardVisible_ = false;
  Panel panel_;  // before the sessions that show it
  fcitx::EventDispatcher refineDispatcher_;  // before environment_, whose rerank thread posts to it until it goes
  fcitx::TrackableObjectReference<fcitx::InputContext> refining_;  // whose rerank the dispatcher delivers
  Environment environment_;
  Session::Dictate dictate_ = [this](DictationStep step, fcitx::InputContext& ic) { return dictate(step, ic); };  // before factory_, whose sessions hold a ref to it
  fcitx::FactoryFor<Session> factory_;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> modifierWatcher_, caretWatcher_, switchWatcher_, announcementWatcher_;
  fcitx::TrackableObjectReference<fcitx::InputContext> announcing_;  // switched to or from Project Key, until Fcitx5 announces it
  bool leaving_ = false;                        // from it
  std::unique_ptr<fcitx::EventSource> announced_;
  std::unique_ptr<fcitx::EventSource> refined_;  // until the last key's composition is reranked
  std::map<MenuCommand, fcitx::SimpleAction> menuActions_;
  fcitx::SimpleAction checkAction_;
  bool shownFullWidth_ = false;  // what the menu's 全形 shows
  std::string newerRelease_;  // the version the menu offers to update to, once found
  std::unique_ptr<fcitx::EventSourceTime> updateTimer_;
  Dictation dictation_{instance_->eventLoop(), environment_};
  DictationShortcut dictationShortcut_;
  fcitx::TrackableObjectReference<fcitx::InputContext> dictating_;  // where the recording started
  std::optional<std::string> unfocusedDictation_;  // said while no field of Project Key's had the focus
  std::unique_ptr<fcitx::EventSourceTime> dictationTimer_;  // while recording
  uint64_t ocrGeneration_ = 0;
  UpdateCheck updates_{instance_->eventLoop()};
  SettingsObject settingsObject_{environment_, config_, [this] { reloadAdvanced(); }, [this] {
    Interface::selection = Interface::Read();
    auto* ic = instance_->mostRecentInputContext();
    if (ic && instance_->inputMethodEngine(ic) == this) syncMenu(ic);
  }};
};

class Factory : public fcitx::AddonFactory {
  fcitx::AddonInstance* create(fcitx::AddonManager* manager) override { return new Engine(manager->instance()); }
};

}  // namespace ProjectKey

FCITX_ADDON_FACTORY(ProjectKey::Factory);
