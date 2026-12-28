// What the engine (Controller) and a platform exchange: what the candidate window and the badge show,
// the marked text, what the controller does to the app (Client), and the keys it is fed. Only the
// standard library, so a platform's drawing code and the Windows text service need no more of the engine.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/SymbolKeyboard.h"

namespace ProjectKey {

// Grid columns per candidate row: the default, and all iOS shows, up to the most Setting::kGridColumns allows.
constexpr int kGridColumns = 6, kMaxGridColumns = 9;

// What the candidate window shows; mirrors the macOS PKPanelContent. Strings
// are UTF-8; caret and ranges count UTF-16 code units, as TSF does.
struct PanelContent {
  std::vector<std::string> segments;
  std::vector<bool> doubtful;   // per segment
  int activeSegment = -1;       // -1 when not choosing
  std::string pendingReading;
  uint32_t caret = 0;           // UTF-16 units of the joined segments before the cursor
  bool showsProof = false;
  std::string spelling;         // a line over the proof row: the letters typed, ‸ at a cursor inside them (獨立輸入視窗 with pinyin); empty for none
  std::string keyHint;          // a key and what it does, drawn as a keycap at the end of the proof row; empty for none
  std::string replacedText;     // struck out before the proof text, with an arrow; empty for none
  // Visible rows of the candidate grid; empty hides the candidate area.
  std::vector<std::vector<std::string>> rows;
  int columns = kGridColumns;   // grid columns per row, Setting::kGridColumns
  int selectedRow = 0;          // only this row carries the labels; -1 while typing, none does
  std::string labels = "123456789";  // the selected row's labels, a key each in column order (Setting::kSelectionKeys)
  int selection = 0;            // index within the selected row; while typing, the guess in row 0 (-1 for none)
  std::string pageLabel;        // "1/3", empty for a single page
  bool expanded = false;        // several rows unfold; otherwise a page label means ↓ unfolds them
  bool gridAligned = false;     // candidates sit on the grid's columns, and the window is as wide as the grid: expanded, or Setting::kRowWidth 固定
  bool excluding = false;       // the selection is drawn in Colors::kDanger: Delete again excludes it
  bool vertical = false;        // Setting::kVertical: the one row shown stands as a column, a candidate per line
  bool transient = false;       // hint auto-fades like the badge (kBadgeFadeInMs / kBadgeHoldMs / kBadgeFadeOutMs)
  std::shared_ptr<const SymbolKeyboardView> symbolKeyboard;  // keyboard-style symbol table (#257)
  bool operator==(const PanelContent&) const = default;
};

// What dictation (Setting::kDictation) shows in the badge's place under the caret, which stays
// until the next one instead of fading (Client::showDictation).
struct DictationView {
  enum State { kHidden, kRecording, kTranscribing } state = kHidden;
  std::vector<float> bars;  // while recording, Metrics::kVoiceBars of them: each bar's height, 0 to 1
  std::string label;        // after the bars, or alone: the seconds left, 未偵測到聲音, 辨識中; empty for none
};

// What the platform does with the microphone and the speech model (Client::dictate).
enum class DictationStep {
  kRecord,      // start recording
  kTranscribe,  // stop, and transcribe what was recorded; the text goes to Controller::insertDictation
  kCancel,      // stop and drop the recording, or the transcription under way
};

// The marked text in the document.
struct Composition {
  std::string text;             // empty ends the composition
  uint32_t caret = 0;           // UTF-16 units
  uint32_t activeStart = 0, activeLength = 0;  // the segment being chosen; length 0 for none
  uint32_t replaceBefore = 0;   // UTF-16 units before the caret this composition takes the place of
  // For an app that draws the input itself (the Windows text service's compartment), also when `text` is
  // only a placeholder (獨立輸入視窗): the composition as it would stand inline, its cursor in UTF-16
  // units, and the sentence of the proof row.
  std::string typed;
  uint32_t typedCaret = 0;
  std::string sentence;
  // UTF-16 units of unfinished Zhuyin immediately before the editing caret.
  // The candidate window stays at the start of this reading until conversion.
  uint32_t pendingZhuyin = 0;
  uint32_t panelCaret() const { return pendingZhuyin <= caret ? caret - pendingZhuyin : caret; }
};

class Client {
 public:
  virtual ~Client() = default;
  // Inserts committed text in place of the composition, ending it.
  virtual void insertText(const std::string& text) = 0;
  virtual void setComposition(const Composition& composition) = 0;
  virtual void showPanel(const PanelContent& content) = 0;
  virtual void hidePanel() = 0;
  // The 中／英 badge under the caret.
  virtual void showIndicator(const std::string& label) = 0;
  virtual void beep() = 0;
  // Up to a few dozen characters before the caret; empty when unknown.
  virtual std::string textBeforeCaret() = 0;
  // Whether textBeforeCaret() reflects the document (even when empty), rather than being unavailable.
  virtual bool knowsTextBeforeCaret() const { return true; }
  // Text is selected in the document, which an edit before the caret would take with it.
  virtual bool hasSelection() const { return false; }
  // Whether the app keeps the mouse pointer out of sight, as games played with the mouse do until a screen opens (GameMode).
  virtual bool pointerHidden() const { return false; }
  // The Tab hint in a window of its own beside the candidate window, on platforms that set
  // Environment::hintWindow; elsewhere the hint takes the panel's proof row.
  virtual void showHint(const PanelContent&) {}
  virtual void hideHint() {}
  // Dictation in the badge's place; kHidden lets it fade.
  virtual void showDictation(const DictationView&) {}
  // Carries out a step of dictation; false when kRecord cannot open the microphone.
  virtual bool dictate(DictationStep) { return false; }
};

// Semantic hint of the focused text field, reported by the platform (TSF InputScope, Fcitx5
// CapabilityFlag, macOS Secure Input, iOS textDocumentProxy). All typing and mode rules stay in the engine.
enum class FieldKind : uint8_t {
  kNormal = 0,    // regular text field
  kPassword = 1,  // password / secure field: direct half-width ASCII pass-through; no learning, stats, Tab conversion, or badge
  kLatin = 2,     // email / login / half-width alphanumeric field: starts in direct half-width ASCII without changing global/app mode
};

enum class Key {
  kCharacter,  // anything else; see KeyEvent::characters
  kSpace, kReturn, kTab, kBackspace, kEscape, kLeft, kRight, kUp, kDown,
  kHome, kEnd, kPageUp, kPageDown, kForwardDelete,
  kF6, kF7, kF8, kF9, kF10,  // 日's conversions of the whole composition, as every Japanese input method has them
};

struct KeyEvent {
  Key key = Key::kCharacter;
  // What the key types in the system's layout, with Shift and Caps Lock applied: what its key cap says,
  // as the app would type it; empty for none.
  std::string characters;
  bool shift = false, control = false, alt = false, win = false, capsLock = false;
  bool isP = false;  // the P key, for ⌃⇧P whatever it types
  bool numpad = false;  // a key on the numeric keypad
  char digitKey = 0;    // '1' to '9' for the digit row's keys, whatever the layout types with them
  bool dead = false;    // the system's layout types nothing with it alone, but with the key after it (^ then e: ê)
  uint8_t physicalKey = 0;  // Linux input code; zero only for synthetic events
  bool repeat = false;      // key auto-repeat event (excluded from typing statistics)
  bool emojiList = false;  // the platform's own key for the emoji groups, which opens them where ~ would (Setting::kEmojiList)
  char altKey = 0;         // runner-up layout key when a touch lands near a key border (0 for none)
  float altPenalty = 0.0f; // positive log10 spatial penalty relative to the primary key
};

// What the badge draws for a ModeLabel: 繁, 簡, a or A over a fill of its left half (半形) or all of it (全形).
struct ModeGlyph {
  std::string glyph;
  float fill = 0;  // plain glyph, half fill or full fill
};

// None for anything ModeLabel does not give, such as dictation and status messages.
inline std::optional<ModeGlyph> ModeGlyphOf(const std::string& label) {
  // Every character ModeLabel uses is 3 bytes in UTF-8.
  if (label.size() != 3 && label.size() != 6 && label.size() != 9) return std::nullopt;
  std::string mode = label.substr(0, 3), suffix = label.substr(3);
  float fill = 0;
  if (suffix.starts_with("全") || suffix.starts_with("半")) {
    fill = suffix.starts_with("全") ? 1.0f : 0.5f;
    suffix.erase(0, 3);
  }
  if (mode == "あ" && suffix.empty()) return ModeGlyph{"あ", fill};
  if (mode != "Ａ" && mode != "ａ" && mode != "ㄅ" && mode != "拼") return std::nullopt;
  if (!suffix.empty() && suffix != "簡" && suffix != "繁") return std::nullopt;
  return ModeGlyph{mode == "Ａ" ? "A" : mode == "ａ" ? "a" : suffix == "簡" ? "簡" : "繁", fill};
}

}  // namespace ProjectKey
