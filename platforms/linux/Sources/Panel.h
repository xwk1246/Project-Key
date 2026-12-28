// The Direction A candidate window and the 中／英 badge, drawn with Cairo and
// Pango: a port of the Windows CandidateWindow and ModeBadge
// (platforms/windows/Sources/TextService/CandidateWindow.cpp), with the same
// metrics and colors. They go on an X11 screen or, under Wayland, into input
// method popups (Screen.h); ok() is false when there is neither.
#pragma once

#include <cairo.h>
#include <fcitx-utils/dbus/bus.h>
#include <fcitx-utils/event.h>
#include <fcitx-utils/rect.h>
#include <fcitx/inputcontext.h>
#include <pango/pango.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "common/Client.h"
#include "common/Settings.h"
#include "common/PanelMetrics.h"
#include "common/SymbolKeyboard.h"
#include "Screen.h"
#include "DesktopKeyboard.h"

namespace ProjectKey {

class Panel {
 public:
  // settings gives the appearance, Setting::kAppearance: 0 深色, 1 模糊 (blurs what is behind
  // the windows), 2 淺色, 3 自動; 模糊 and 自動 are light or dark as the desktop is.
  Panel(fcitx::Instance* instance, const Settings& settings);
  ~Panel();
  Panel(const Panel&) = delete;
  Panel& operator=(const Panel&) = delete;

  // The on-screen keyboard, drawn as on macOS (DesktopKeyboard). While it shows, the candidates go
  // in it rather than in the candidate window.
  // romanized opens it afresh on 拼音's page or else 注音's; without it, as it was.
  void showKeyboard(fcitx::InputContext& ic, std::optional<bool> romanized = std::nullopt);
  void hideKeyboard();
  bool keyboardShown() const { return keyboard_ && keyboard_->mapped; }
  void setKeyboardContent(const std::optional<PanelContent>& content);
  // A click the keyboard does not handle itself: a tap to type, a candidate, ⌄ or ✕.
  std::function<void(const DesktopKeyboard::Click&)> keyboardClicked;
  bool ok() const { return screen_ != nullptr; }
  // Whether the windows can go at ic's caret; Fcitx5's panel stands in where not.
  bool shows(const fcitx::InputContext& ic) const { return screenFor(ic) != nullptr; }
  // Whether the caret ic has as it takes the focus may be an old one (Screen::repeatsOldCaret).
  bool repeatsOldCaret(const fcitx::InputContext& ic) const {
    const Screen* screen = screenFor(ic);
    return screen && screen->repeatsOldCaret();
  }
  // What keeps the windows from showing as they should, for the install check.
  std::vector<std::string> problems() const;
  // Grid columns a candidate takes, measured as the window draws it.
  int span(const std::string& candidate) const;
  float cellWidth(const std::string& candidate) const;

  // anchor is the caret in ic's coordinates. ic is the context showing the panel,
  // so one context hiding does not hide another's.
  void show(fcitx::InputContext& ic, const PanelContent& content, const fcitx::Rect& anchor, bool preedit = false);
  void hide(const fcitx::InputContext& ic);
  // Moves what ic shows to a new caret, without restarting the badge's fade.
  void follow(fcitx::InputContext& ic, const fcitx::Rect& anchor);
  void showBadge(fcitx::InputContext& ic, const std::string& label, const fcitx::Rect& anchor);
  void hideBadge();
  // Dictation in the badge's place, which stays and changes with it instead of fading; kHidden
  // fades it out.
  void showDictation(fcitx::InputContext& ic, const DictationView& view, const fcitx::Rect& anchor);
  // The Tab hint in a window of its own beside the candidate window, away from
  // the text (Environment::hintWindow); after show, which it is placed from.
  void showHint(fcitx::InputContext& ic, const PanelContent& hint);
  void hideHint(int durationMs = Metrics::kWindowFadeMs);
  // A click on a candidate or the chevron of the window ic shows.
  std::function<void(fcitx::InputContext& ic, const Metrics::PanelHit& hit)> clicked;
  // The wheel over that window: rows to go on, or back when negative.
  std::function<void(fcitx::InputContext& ic, int rows)> scrolled;

 private:
  struct Rect {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool empty() const { return right <= left || bottom <= top; }
    bool operator==(const Rect&) const = default;
  };

  // The first screen that reaches ic: on Wayland an X11 app's caret is on XWayland's.
  Screen* screenFor(const fcitx::InputContext& ic) const;
  // Moves the windows to the screen that reaches ic, closing them on the one they were on.
  void use(const fcitx::InputContext& ic);
  // Whether the windows should blur what is behind them: the setting asks for
  // it and the compositor (KWin) offers it.
  bool blurs();
  // Whether the windows are drawn light: 淺色, or 自動 and 模糊 while the desktop is light.
  bool light() const;
  void watchAppearance(fcitx::Instance* instance);
  void setFontOptions(bool blurred);
  void startTimer(std::unique_ptr<fcitx::EventSourceTime>& timer, bool (Panel::*tick)());
  // A window fading in or out, between two opacities; start is 0 when it is not.
  struct Fade {
    uint64_t start = 0;
    float from = 0, to = 1;
    int durationMs = Metrics::kWindowFadeMs;
    bool hiding() const { return start && to == 0; }
  };
  bool startFade(Fade& fade, float to, int durationMs = Metrics::kWindowFadeMs);
  float fadeAlpha(const Fade& fade) const;
  static bool endFade(Fade& fade, uint64_t now);
  void finishHide();
  void finishHideHint();
  // Frees the fonts the windows have drawn with, and the glyphs cairo keeps of them.
  void releaseFonts();

  // Candidate window.
  void paintPanel();
  void createPanelWindow();
  void layOutRows(const std::optional<PanelContent>& old);
  void mapWindows(fcitx::InputContext& ic, bool split, bool hint, bool preedit);
  bool tickPanel();
  void pressPanel(int x, int y, int rootX, int rootY);
  void dragPanel(int rootX, int rootY);
  void clickPanel(int x, int y);
  void hoverPanel(int x, int y);
  bool isDragHandleAt(int x, int y) const;
  Metrics::PanelHit hitPanel(int x, int y) const;
  // The content show() was last given, with the proof row in content_ again.
  PanelContent givenContent() const;
  float proofHeight() const;
  float rowHeight() const;
  float rowTop() const;
  float keyWidth(const PanelContent& content) const;
  float proofWidth(const PanelContent& content) const;
  float fittingWidth() const;
  float tailWidth() const;
  float cellsRight() const;
  Rect selectionRect() const;  // relative to the rows
  Rect shownSelectionRect() const;
  float shownRowTop() const;  // where the rows start, as drawn now
  bool proofMoves() const;
  void drawProofRow(cairo_t* cr, const PanelContent& content, bool below, float alpha, float width, float height);
  void drawProof(cairo_t* cr, const PanelContent& content, float top, float width);
  void drawCandidates(cairo_t* cr, float top, float width);
  void drawSymbolKeyboard(cairo_t* cr, float top, float width);

  // Tab hint, and the proof row.
  float proofUserScale() const;
  int hintHeight() const;
  bool needsRowWindows() const { return !screen_->compositorPlaces() || panel_->blurred; }
  void placeRows();
  void paintHint();
  void paintProof();
  void drawProofWindow(cairo_t* cr, const Frame& frame, const PanelContent& content, bool blurred, float windowScale);
  void paintProofWindow(Window& window, const PanelContent& content, float alpha, float windowScale);

  // Badge.
  void openBadge(fcitx::InputContext& ic, const fcitx::Rect& anchor);
  float badgeContentWidth() const;
  void unmapBadge();
  void placeBadge(const fcitx::Rect& caret);  // as Screen::caret gives it
  void avoidPanel();
  void paintBadge();
  bool tickBadge();
  // Transcribing, with a compositor to show the label's alpha.
  bool breathes() const { return dictation_ && !dictationLeaving_ && dictation_->state == DictationView::kTranscribing && badgeFades_; }

  struct Line;  // a laid-out line of text (Panel.cpp)
  float width(const std::string& text, PangoFontDescription* font) const;
  PangoLayout* layout(const std::string& text, PangoFontDescription* font) const;

  const Settings& settings_;
  fcitx::EventLoop& loop_;
  std::vector<std::unique_ptr<Screen>> screens_;
  std::unique_ptr<Window> keyboard_;
  Screen* keyboardScreen_ = nullptr;
  DesktopKeyboard keys_;
  float keyboardScale_ = 1;
  // Lays the keyboard out again, its window growing or shrinking upward.
  void relayoutKeyboard();
  void paintKeyboard();
  void drawKeyboardChrome(cairo_t* cr);
  void drawKeyboardProof(cairo_t* cr);
  Screen* screen_ = nullptr;  // the one of screens_ the windows are on
  float scale_ = 1;
  float panelScale_ = 1, proofScale_ = 1;
  bool light_ = false;  // light() as the windows last showed
  // Setting::kThemeColor's colors as the candidate window last showed.
  Metrics::Colors::Theme theme_ = Metrics::Colors::ThemeOf(Metrics::Colors::kTeal);
  // The desktop portal's org.freedesktop.appearance color-scheme (1 dark, 2 light, 0 no
  // preference) and accent-color (0xRRGGBB, or kNoColor for none), kept current by its
  // SettingChanged signal; unset until it answers.
  std::optional<uint32_t> colorScheme_, accentColor_;
  std::unique_ptr<fcitx::dbus::Slot> colorSchemeRead_, accentColorRead_, appearanceChanged_;

  PangoContext* context_ = nullptr;
  static constexpr uint64_t kFontsKeptUs = 3'000'000;  // after the candidate window goes
  std::unique_ptr<fcitx::EventSourceTime> fontsTimer_;
  PangoFontDescription *proofFont_ = nullptr, *candidateFont_ = nullptr, *labelFont_ = nullptr, *pageFont_ = nullptr,
                       *keyFont_ = nullptr, *badgeFont_ = nullptr,
                       *badgeGlyphAsciiFont_ = nullptr, *badgeGlyphHanFont_ = nullptr,
                       *symbolTabFont_ = nullptr, *symbolKeyFont_ = nullptr, *symbolGlyphFont_ = nullptr, *symbolSmallFont_ = nullptr;
  float cellPadding_ = 0, emWidth_ = 0, columnWidth_ = 0, labelWidth_ = 0;
  // Candidates' text widths, which the controller's span and show both ask for, until the window goes.
  mutable std::unordered_map<std::string, float> textWidths_;

  std::unique_ptr<Window> panel_;
  bool synchronizedBackdrops_ = false;
  fcitx::InputContext* owner_ = nullptr;
  fcitx::Rect anchor_;  // owner_'s, for placing the window again
  std::optional<PanelContent> content_;
  bool proofBelow_ = false;  // window above the text: proof row last, next to the text
  bool rounded_ = false;     // a compositor shows the corners through
  Rect pillFrom_, pillTo_;  // the highlight slides from one to the other, relative to the rows
  Metrics::PanelResize<int> resize_{};
  uint64_t slideStart_ = 0, resizeStart_ = 0;
  // resizing_: the window changes size at the new caret position while
  // progress_ runs from 0 to 1: the rows move from oldRowTop_ and a proof row that comes, goes
  // or changes sides fades from its place in oldContent_ to its new one.
  bool sliding_ = false, resizing_ = false;
  Metrics::PanelHit hover_;  // the candidate under the pointer
  bool hoverDrag_ = false;
  bool draggingSymbol_ = false;
  bool swallowNextClick_ = false;
  int dragOffsetX_ = 0, dragOffsetY_ = 0;
  std::optional<std::pair<int, int>> symbolDraggedPos_;
  std::vector<std::vector<Metrics::CellBox>> cells_;  // where content_'s candidates sit, for drawing and hitPanel
  std::optional<SymbolKeyboardLayout> symbolLayout_;
  // content_'s candidates and labels laid out by show, drawn at every frame without shaping them again.
  std::vector<std::vector<Line>> words_;
  std::vector<Line> labels_;
  std::optional<PanelContent> oldContent_;
  bool oldProofBelow_ = false;
  float oldRowTop_ = 0, progress_ = 1;
  Fade panelFade_;
  std::unique_ptr<fcitx::EventSourceTime> panelTimer_;

  std::unique_ptr<Window> hint_;
  std::optional<PanelContent> hintContent_;
  std::optional<PanelContent> fadingHint_;  // what the hint shows as it fades out
  Fade hintFade_;
  std::unique_ptr<fcitx::EventSourceTime> hintHoldTimer_;

  // The proof row beyond the candidates in either layout.
  std::unique_ptr<Window> proof_;
  std::optional<PanelContent> proofContent_;  // the content as given, while proof_ shows

  std::unique_ptr<Window> badge_;
  std::string badgeLabel_;
  std::optional<DictationView> dictation_;  // shown instead of badgeLabel_
  bool dictationLeaving_ = false;  // dictation_ fading out
  fcitx::Rect badgeCaret_;
  float badgeAlpha_ = 1;
  bool badgeFades_ = false;  // a compositor shows its alpha
  uint64_t badgeStart_ = 0;
  uint64_t breathStart_ = 0;  // when dictation_ began transcribing
  std::unique_ptr<fcitx::EventSourceTime> badgeTimer_;
};

}  // namespace ProjectKey
