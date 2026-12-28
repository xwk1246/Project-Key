#include "common/Settings.h"

#include "common/PanelMetrics.h"

namespace ProjectKey {

int Settings::DefaultValue(Setting setting) {
  switch (setting) {
    case Setting::kProofPreview:
    case Setting::kChoosingProof:
      return 2;  // 關閉
    case Setting::kAppearance:
#ifdef _WIN32
      return 5;  // 自動, numbered after Windows' materials
#else
      return 3;  // 自動, as macOS registers it
#endif
    case Setting::kCapsLockToggle:
    case Setting::kFullWidthToggle:
    case Setting::kShowWidthFill:
    case Setting::kAbbreviated:
    case Setting::kBoBan:
    case Setting::kOmitTones:
    case Setting::kFuzzySounds:
    case Setting::kCandidatePosition:
    case Setting::kGridColumns:
    case Setting::kRowWidth:
    case Setting::kKeyboardLayout:
    case Setting::kKeypadPicks:
    case Setting::kDictation:
    case Setting::kSimplified:
    case Setting::kSimplifiedToggle:
    case Setting::kTraditional:
    case Setting::kProofPreviewLastOn:
    case Setting::kChoosingProofLastOn:
    case Setting::kModePerApp:
    case Setting::kInputWindow:
    case Setting::kVertical:
    case Setting::kJapanesePrivate:
    case Setting::kJapaneseTraditional:
    case Setting::kJapanese:
    case Setting::kSpeechModel:
    case Setting::kSpeechChinese:  // 台灣黑熊
    case Setting::kSpaceAction:
    case Setting::kReturnAction:
    case Setting::kEmojiList:
    case Setting::kStatsShape:
    case Setting::kStatsLegends:
    case Setting::kTypingStats:
    case Setting::kCompositionLimit:
    case Setting::kDigitPicks:
    case Setting::kJuche:
    case Setting::kEnglishPhraseFirst:
    case Setting::kAddWordCursor:
    case Setting::kSelectionKeys:
    case Setting::kShiftSide:
    case Setting::kHalfWidthPunctuation:
    case Setting::kBackslashKey:
    case Setting::kSymbolKeyboard:
    case Setting::kCjkSpacing:
    case Setting::kZhuyinReconversion:
    case Setting::kGameMode:
    case Setting::kOcr:
    case Setting::kOcrAction:
    case Setting::kOcrEngine:
      return 0;
    case Setting::kControlPunctuation:
#ifdef __APPLE__
      return 0;  // Shift, as macOS' Zhuyin
#else
      return 1;  // Ctrl, as Microsoft 注音
#endif
    case Setting::kSwitchLife: return 50000000;
    case Setting::kInputWindowScale:
      static_assert(Metrics::kDefaultInputWindowScale == 100);
      return 100;
    case Setting::kHalfWidthMarks: return kDefaultHalfWidthMarks;
    case Setting::kSimplifiedKeyboardLayout:
      return -1;  // the same as 繁體中文's
    case Setting::kThemeColor:
      return 0;  // 青綠
    case Setting::kCustomThemeColor:
    case Setting::kCustomBadgeColor:
      return 0x14806f;
    case Setting::kBadgeColor:
      return Metrics::Colors::kFollowTheme;
    case Setting::kWheelScroll:
#ifdef _WIN32
      return 0;
#else
      return 1;
#endif
    default:
      return 1;  // every switch is on by default
  }
}

const char* Settings::Name(Setting setting) {
  switch (setting) {
    case Setting::kProofPreview: return "ProofPreview";
    case Setting::kChoosingProof: return "ChoosingProof";
    case Setting::kProofPreviewLastOn: return "ProofPreviewLastOn";
    case Setting::kChoosingProofLastOn: return "ChoosingProofLastOn";
    case Setting::kAbbreviated: return "Abbreviated";
    case Setting::kOmitTones: return "OmitTones";
    case Setting::kFuzzySounds: return "FuzzySounds";
    case Setting::kRememberChoices: return "RememberChoices";
    case Setting::kShiftToggle: return "ShiftToggle";
    case Setting::kShiftSide: return "ShiftSide";
    case Setting::kHalfWidthPunctuation: return "HalfWidthPunctuation";
    case Setting::kHalfWidthMarks: return "HalfWidthMarks";
    case Setting::kBackslashKey: return "BackslashKey";
    case Setting::kSymbolKeyboard: return "SymbolKeyboard";
    case Setting::kCjkSpacing: return "CjkSpacing";
    case Setting::kZhuyinReconversion: return "ZhuyinReconversion";
    case Setting::kFullWidthToggle: return "FullWidthToggle";
    case Setting::kCapsLockToggle: return "CapsLockToggle";
    case Setting::kEnglishToZhuyin: return "EnglishToZhuyin";
    case Setting::kZhuyinToEnglish: return "ZhuyinToEnglish";
    case Setting::kAppearance: return "Appearance";
    case Setting::kCandidatePosition: return "CandidatePosition";
    case Setting::kNextDoubtful: return "NextDoubtful";
    case Setting::kKeypadPicks: return "KeypadPicks";
    case Setting::kGridColumns: return "GridColumns";
    case Setting::kRowWidth: return "RowWidth";
    case Setting::kKeyboardLayout: return "KeyboardLayout";
    case Setting::kDictation: return "Dictation";
    case Setting::kSimplified: return "Simplified";
    case Setting::kSimplifiedToggle: return "SimplifiedToggle";
    case Setting::kCheckForUpdates: return "CheckForUpdates";
    case Setting::kTraditional: return "Traditional";
    case Setting::kSimplifiedKeyboardLayout: return "SimplifiedKeyboardLayout";
    case Setting::kThemeColor: return "ThemeColor";
    case Setting::kCustomThemeColor: return "CustomThemeColor";
    case Setting::kEnglishMode: return "EnglishMode";
    case Setting::kModePerApp: return "ModePerApp";
    case Setting::kShowModeOnFocus: return "ShowModeOnFocus";
    case Setting::kShowWidthFill: return "ShowWidthFill";
    case Setting::kInputWindow: return "InputWindow";
    case Setting::kInputWindowScale: return "InputWindowScale";
    case Setting::kBadgeColor: return "BadgeColor";
    case Setting::kCustomBadgeColor: return "CustomBadgeColor";
    case Setting::kVertical: return "Vertical";
    case Setting::kJapanese: return "Japanese";
    case Setting::kSpeechModel: return "SpeechModel";
    case Setting::kAutomaticSpeech: return "AutomaticSpeech";
    case Setting::kSpeechChinese: return "SpeechChinese";
    case Setting::kSpeechEnglish: return "SpeechEnglish";
    case Setting::kSpeechJapanese: return "SpeechJapanese";
    case Setting::kGameMode: return "GameMode";
    case Setting::kOcr: return "Ocr";
    case Setting::kOcrAction: return "OcrAction";
    case Setting::kOcrKeepLineBreaks: return "OcrKeepLineBreaks";
    case Setting::kOcrQrCode: return "OcrQrCode";
    case Setting::kOcrEngine: return "OcrEngine";
    case Setting::kSpaceAction: return "SpaceAction";
    case Setting::kReturnAction: return "ReturnAction";
    case Setting::kEmojiList: return "EmojiList";
    case Setting::kWheelScroll: return "WheelScroll";
    case Setting::kCompositionLimit: return "CompositionLimit";
    case Setting::kStatsShape: return "StatsShape";
    case Setting::kStatsLegends: return "StatsLegends";
    case Setting::kTypingStats: return "TypingStats";
    case Setting::kSwitchLife: return "SwitchLife";
    case Setting::kDigitPicks: return "DigitPicks";
    case Setting::kEnglishPhraseFirst: return "EnglishPhraseFirst";
    case Setting::kControlPunctuation: return "ControlPunctuation";
    case Setting::kJuche: return "Juche";
    case Setting::kBoBan: return "BoBan";
    case Setting::kTypingCandidates: return "TypingCandidates";
    case Setting::kTraditionalChinese: return "TraditionalChinese";
    case Setting::kAddWordCursor: return "AddWordCursor";
    case Setting::kShuangpinKeys: return "ShuangpinKeys";
    case Setting::kSelectionKeys: return "SelectionKeys";
    case Setting::kShowModeBadge: return "ShowModeBadge";
    case Setting::kTabSwitchesMode: return "TabSwitchesMode";
    case Setting::kMixedInput: return "MixedInput";
    case Setting::kJapanesePrivate: return "JapanesePrivate";
    case Setting::kJapaneseTraditional: return "JapaneseTraditional";
    case Setting::kCount: break;
  }
  return "";
}

}  // namespace ProjectKey
