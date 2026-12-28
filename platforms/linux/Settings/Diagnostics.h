#pragma once
#include "Rows.h"
#include <sys/utsname.h>
#include <algorithm>
#include <cstdlib>
#include <initializer_list>
#include <sstream>
#include <string_view>

namespace ProjectKey::SettingsRows {
// Never print environment strings or config values directly, even for known keys.
inline const char* DiagnosticEnvironment(const char* name, std::initializer_list<const char*> choices) {
  if (auto value = std::getenv(name))
    for (auto choice : choices)
      if (std::string_view(value) == choice) return choice;
  return "unknown";
}

template <typename Lookup>
std::string Diagnostics(bool gtk, bool available, Lookup lookup) {
  std::ostringstream out;
  utsname os{};
  uname(&os);
  out << "Project Key Diagnostics v1\nVersion: " PROJECTKEY_VERSION "\nPlatform: Linux "
      << std::string(os.release).substr(0, std::string(os.release).find_first_not_of("0123456789."))
      << " " << os.machine << "\nFramework: Fcitx5 / " << (gtk ? "GTK" : "Qt")
      << "\nDesktop: " << DiagnosticEnvironment("XDG_CURRENT_DESKTOP", {"GNOME", "KDE", "sway", "niri", "Hyprland", "XFCE", "ubuntu:GNOME"})
      << "\nSession: " << DiagnosticEnvironment("XDG_SESSION_TYPE", {"wayland", "x11"})
      << "\n\n[Settings]\n";
  if (!available) out << "Fcitx5 config unavailable\n";
  // New settings require explicit review before appearing in a report.
  static constexpr std::string_view fields[] = {
      "TraditionalChinese", "KeyboardLayout", "Simplified", "SimplifiedKeyboardLayout", "BoBan", "OmitTones",
      "DigitPicks", "CompositionLimit", "ShuangpinKeys", "Abbreviated", "FuzzySounds", "MixedInput", "CjkSpacing", "ZhuyinReconversion", "EnglishMode",
      "CapsLockToggle", "EnglishPhraseFirst", "Japanese", "JapanesePrivate", "JapaneseTraditional", "ModePerApp",
      "ShowModeOnFocus", "Juche", "ShiftToggle", "ShiftSide", "SimplifiedToggle", "FullWidthToggle", "ControlPunctuation", "HalfWidthPunctuation", "BackslashKey", "SymbolKeyboard",
      "EmojiList", "EnglishToZhuyin", "ZhuyinToEnglish", "TabSwitchesMode", "Dictation", "AutomaticSpeech", "SpeechChinese", "SpeechEnglish", "SpeechJapanese",
      "CandidatePosition", "NextDoubtful", "SelectionKeys", "KeypadPicks", "WheelScroll",
      "SpaceAction", "ReturnAction", "AddWordCursor", "TypingCandidates", "Vertical", "GridColumns", "RowWidth",
      "Appearance", "ShowModeBadge", "ShowWidthFill", "ProofPreview", "ChoosingProof", "InputWindow", "InputWindowScale", "RememberChoices"};
  if (available) for (const auto& group : Groups()) for (const auto& row : group.rows) {
    if (row.kind != Row::kToggle && row.kind != Row::kChoice && row.kind != Row::kInputMethod) continue;
    std::string_view key(row.key);
    if (std::find(std::begin(fields), std::end(fields), key) == std::end(fields)) continue;
    const auto value = lookup(row.key);
    const char* safe = "unknown";
    if (row.kind == Row::kToggle) safe = value == "True" ? "true" : value == "False" ? "false" : "unknown";
    auto match = [&](const auto& choices) {
      for (auto choice : choices) if (value == choice) safe = choice;
    };
    match(row.values);
    if (row.methods) for (const auto& method : *row.methods) match(method.values);
    out << key << ": " << safe << "\n";
  }
  out << "\n[Speech]\n" << std::boolalpha
      << "BlackBearInstalled: " << !AddOnVersion(kSpeechModels[0]).empty()
      << "\nQwenInstalled: " << !AddOnVersion(kSpeechModels[1]).empty();
  return out.str();
}
}  // namespace ProjectKey::SettingsRows
