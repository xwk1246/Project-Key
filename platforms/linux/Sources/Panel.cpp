#include "Panel.h"

#include <dbus_public.h>
#include <fcitx-utils/dbus/matchrule.h>
#include <fcitx/addonmanager.h>
#include <fcitx/instance.h>
#include <gio/gio.h>
#include <pango/pangocairo.h>

#include <sys/mman.h>
#ifdef __GLIBC__
#include <malloc.h>  // malloc_trim
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>

#include "controller/Controller.h"
#include "common/PanelMetrics.h"

namespace ProjectKey {

namespace {

using namespace Metrics;
using namespace Metrics::Colors;

// Windows' corners, fonts and sizes (platforms/windows/Sources/Common/Layout.h).
constexpr float kPillRadius = 4;
constexpr float kProofSize = 14, kCandidateSize = 19, kLabelSize = 12, kPageSize = 11, kKeySize = 11, kBadgeSize = 15;
constexpr char kTextFont[] = "Noto Sans CJK TC";
constexpr char kMonoFont[] = "Noto Sans Mono, DejaVu Sans Mono, monospace";
constexpr char kKeyFont[] = "Noto Sans, sans-serif";
constexpr char kReplacedArrow[] = " → ";
// Let the compositor's blur show through both rows. Keep the small mode
// badge more opaque so its glyph stays readable over bright backgrounds.
constexpr float kRowTint = 0.72f;
constexpr float kBadgeTint = 0.85f;

// The colors on the dark or the light fill; the accent and danger are the same on both, and the
// soft accent is the theme's (Panel::theme_).
struct Palette {
  uint32_t background, line, text, muted;
  float lip, edge;  // black at these alphas: the keycap's lip, and the badge's edge
};
constexpr Palette kDarkPalette{kBackground, kLine, kText, kMuted, 0.35f, 0.5f};
constexpr Palette kLightPalette{Light::kBackground, Light::kLine, Light::kText, Light::kMuted, 0.15f, 0.12f};

const Palette& PaletteOf(bool light) {
  return light ? kLightPalette : kDarkPalette;
}

// The desktop portal's settings, where KDE, GNOME and others say whether apps should be light or dark.
constexpr char kPortal[] = "org.freedesktop.portal.Desktop", kPortalPath[] = "/org/freedesktop/portal/desktop";
constexpr char kPortalSettings[] = "org.freedesktop.portal.Settings", kAppearanceNamespace[] = "org.freedesktop.appearance";
constexpr uint64_t kPortalTimeoutUs = 5'000'000;  // the portal may start on the first call, at login

// The setting of the given signature at the message's read position, in `variants` variants: one
// in the signal, two from Read. (Message::peekType cannot tell: on a plain value it throws.)
template <typename T>
std::optional<T> PortalValue(fcitx::dbus::Message& message, int variants, const char* signature) {
  using fcitx::dbus::Container;
  for (int i = 1; i < variants; i++) message >> Container(Container::Type::Variant, fcitx::dbus::Signature("v"));
  T value{};
  message >> Container(Container::Type::Variant, fcitx::dbus::Signature(signature)) >> value;
  return message ? std::optional<T>(value) : std::nullopt;
}

std::optional<uint32_t> ColorScheme(fcitx::dbus::Message& message, int variants) {
  return PortalValue<uint32_t>(message, variants, "u");
}

// The accent-color, red, green and blue from 0 to 1 (GNOME 47 and KDE give one); a value outside
// that range means none, as the portal's documentation says.
std::optional<uint32_t> AccentColor(fcitx::dbus::Message& message, int variants) {
  auto rgb = PortalValue<fcitx::dbus::DBusStruct<double, double, double>>(message, variants, "(ddd)");
  if (!rgb) return std::nullopt;
  auto [red, green, blue] = rgb->data();
  uint32_t color = 0;
  for (double c : {red, green, blue}) {
    if (!(c >= 0 && c <= 1)) return kNoColor;
    color = color << 8 | static_cast<uint32_t>(std::lround(c * 255));
  }
  return color;
}

// GNOME's interface settings where its schema has `key`, else null.
GSettings* GnomeInterface(const char* key) {
  GSettingsSchemaSource* source = g_settings_schema_source_get_default();
  GSettingsSchema* schema = source ? g_settings_schema_source_lookup(source, "org.gnome.desktop.interface", TRUE) : nullptr;
  bool found = schema && g_settings_schema_has_key(schema, key);
  if (schema) g_settings_schema_unref(schema);
  return found ? g_settings_new("org.gnome.desktop.interface") : nullptr;
}

// GNOME's own setting, for a GNOME without the portal: true unless it prefers dark, false
// elsewhere. Nothing here runs GLib's main loop to hear it change, so it is read at each showing.
bool GnomePrefersLight() {
  static GSettings* settings = GnomeInterface("color-scheme");
  if (!settings) return false;
  gchar* scheme = g_settings_get_string(settings, "color-scheme");
  bool light = g_strcmp0(scheme, "prefer-dark") != 0;
  g_free(scheme);
  return light;
}

// GNOME's Reduce Animation (enable-animations off): the windows then show and move without
// slides or fades, as they do for Windows' and macOS's reduce motion. Read at each use, as above.
bool ReducesMotion() {
  static GSettings* settings = GnomeInterface("enable-animations");
  return settings && !g_settings_get_boolean(settings, "enable-animations");
}

constexpr uint64_t kFrameUs = 16667;  // 60 frames a second

uint64_t NowMs() {
  return fcitx::now(CLOCK_MONOTONIC) / 1000;
}

float Ease(float t) {
  return 1 - std::pow(1 - t, 3.f);
}

// Replaces the window with the group popped to the source, at an opacity.
void PaintGroup(cairo_t* cr, float alpha) {
  if (alpha >= 1) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_paint(cr);
    return;
  }
  // SOURCE with an alpha would keep part of the last frame, which is the last showing's.
  cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
  cairo_paint(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
  cairo_paint_with_alpha(cr, alpha);
}

void SetColor(cairo_t* cr, uint32_t rgb, float alpha = 1) {
  cairo_set_source_rgba(cr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0, (rgb & 0xff) / 255.0, alpha);
}

void RoundedRect(cairo_t* cr, double left, double top, double right, double bottom, double radius) {
  radius = std::min({radius, (right - left) / 2, (bottom - top) / 2});
  cairo_new_sub_path(cr);
  cairo_arc(cr, right - radius, top + radius, radius, -M_PI / 2, 0);
  cairo_arc(cr, right - radius, bottom - radius, radius, 0, M_PI / 2);
  cairo_arc(cr, left + radius, bottom - radius, radius, M_PI / 2, M_PI);
  cairo_arc(cr, left + radius, top + radius, radius, M_PI, 3 * M_PI / 2);
  cairo_close_path(cr);
}

// The blur mask uses the outer radius. Cairo strokes both sides of its path.
void WindowOutline(cairo_t* cr, double width, double height, bool rounded, double stroke) {
  double inset = stroke / 2;
  RoundedRect(cr, inset, inset, width - inset, height - inset, rounded ? kWindowRadius - inset : 0);
  cairo_set_line_width(cr, stroke);
}

// A window's background with a 1px edge, rounded where a compositor shows the
// corners; over a blur, a tint of it, as over Acrylic on Windows.
void DrawBackground(cairo_t* cr, float width, float height, bool rounded, bool blurred, bool light) {
  const Palette& colors = PaletteOf(light);
  WindowOutline(cr, width, height, rounded, 1);
  SetColor(cr, colors.background, blurred ? kRowTint : 1);
  cairo_fill_preserve(cr);
  SetColor(cr, colors.line, blurred ? 0.6f : 1);
  cairo_stroke(cr);
}

}  // namespace

// One line of text laid out with a font, and where to draw it.
struct Panel::Line {
  PangoLayout* layout = nullptr;
  float width = 0, height = 0, baseline = 0;
  explicit Line(PangoLayout* l) : layout(l) {
    PangoRectangle logical;
    pango_layout_get_extents(layout, nullptr, &logical);
    width = std::ceil(static_cast<float>(logical.width) / PANGO_SCALE);
    height = static_cast<float>(logical.height) / PANGO_SCALE;
    baseline = static_cast<float>(pango_layout_get_baseline(layout)) / PANGO_SCALE;
  }
  Line(Line&& other) noexcept
      : layout(std::exchange(other.layout, nullptr)), width(other.width), height(other.height), baseline(other.baseline) {}
  ~Line() {
    if (layout) g_object_unref(layout);
  }
  Line(const Line&) = delete;
  Line& operator=(const Line&) = delete;
  void draw(cairo_t* cr, float x, float y) const {
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
  }
  // Centered vertically in a line box starting at `top`.
  void draw(cairo_t* cr, float x, float top, float lineHeight) const { draw(cr, x, top + (lineHeight - height) / 2); }
};

namespace {

// FreeType and HarfBuzz map the fonts' files, and measuring and drawing the candidates of key after key
// reads pages all over them, 30 MB with the CJK and emoji fonts: they go back each time the window is
// shown (10 MB less while a sentence is composed) and when it is gone. They stay in the system's file cache.
// shortcut: reads /proc/self/maps at every key, 0.5 ms of it; remember the fonts' mappings if that shows.
void ReleaseFontPages() {
  std::ifstream maps("/proc/self/maps");
  for (std::string line; std::getline(maps, line);) {
    unsigned long long start = 0, end = 0;
    char permissions[5] = "";
    // Read-only mappings alone ("r--p"): nothing written is in them to lose.
    if (std::sscanf(line.c_str(), "%llx-%llx %4s", &start, &end, permissions) != 3 || permissions[1] != '-') continue;
    std::string_view path(line);
    for (std::string_view type : {".ttc", ".ttf", ".otf", ".otc"}) {
      if (path.ends_with(type)) madvise(reinterpret_cast<void*>(start), end - start, MADV_DONTNEED);
    }
  }
}

// Its own font map, so that dropping the context frees the fonts it loaded; the default one is shared with
// the rest of Fcitx5.
PangoContext* NewContext() {
  PangoFontMap* map = pango_cairo_font_map_new();
  PangoContext* context = pango_font_map_create_context(map);
  g_object_unref(map);  // the context holds it
  return context;
}

// cairo keeps the last 256 scaled fonts nobody uses (CAIRO_SCALED_FONT_MAX_HOLDOVERS) with every glyph they
// drew and the FreeType faces under them, 5 to 10 MB with CJK text, and frees one only when another font takes
// its place: throwaway fonts push them out (1.4 ms).
void FlushCairoFonts() {
  cairo_font_face_t* face = cairo_toy_font_face_create("sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
  cairo_font_options_t* options = cairo_font_options_create();
  cairo_matrix_t size, identity;
  cairo_matrix_init_identity(&identity);
  for (int i = 0; i < 300; i++) {
    cairo_matrix_init_scale(&size, 1 + i * 0.001, 1);  // each a font of its own
    cairo_scaled_font_destroy(cairo_scaled_font_create(face, &size, &identity, options));
  }
  cairo_font_options_destroy(options);
  cairo_font_face_destroy(face);
}

PangoFontDescription* Font(const char* family, float size, PangoWeight weight) {
  PangoFontDescription* font = pango_font_description_from_string(family);
  pango_font_description_set_absolute_size(font, size * PANGO_SCALE);
  pango_font_description_set_weight(font, weight);
  return font;
}

}  // namespace

Panel::Panel(fcitx::Instance* instance, const Settings& settings) : settings_(settings), loop_(instance->eventLoop()) {
  // X windows cannot be placed at a Wayland app's caret; input method popups can, and on
  // GNOME, which has none, its shell can. An X11 app under XWayland has its caret on the X
  // screen, where popups cannot go, so X windows serve it there too.
  const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
  bool gnome = desktop && std::string_view(desktop).find("GNOME") != std::string_view::npos;
  if (!std::getenv("WAYLAND_DISPLAY")) {
    screens_.push_back(OpenX11Screen(loop_));
  } else {
    screens_.push_back(gnome ? OpenGnomeScreen(instance) : OpenWaylandScreen(instance));
    if (!gnome && std::getenv("DISPLAY")) screens_.push_back(OpenX11Screen(loop_));
  }
  std::erase(screens_, nullptr);
  if (screens_.empty()) return;
  screen_ = screens_.front().get();
  scale_ = screen_->scale();

  context_ = NewContext();
  proofFont_ = Font(kTextFont, kProofSize, PANGO_WEIGHT_NORMAL);
  candidateFont_ = Font(kTextFont, kCandidateSize, PANGO_WEIGHT_NORMAL);
  labelFont_ = Font(kMonoFont, kLabelSize, PANGO_WEIGHT_MEDIUM);
  pageFont_ = Font(kMonoFont, kPageSize, PANGO_WEIGHT_MEDIUM);
  keyFont_ = Font(kKeyFont, kKeySize, PANGO_WEIGHT_MEDIUM);
  badgeFont_ = Font(kTextFont, kBadgeSize, PANGO_WEIGHT_MEDIUM);
  badgeGlyphAsciiFont_ = Font(kTextFont, 18, PANGO_WEIGHT_BOLD);
  badgeGlyphHanFont_ = Font(kTextFont, 17.5f, PANGO_WEIGHT_BOLD);
  symbolTabFont_ = Font(kTextFont, 13, PANGO_WEIGHT_NORMAL);
  symbolKeyFont_ = Font(kKeyFont, 10.5f, PANGO_WEIGHT_MEDIUM);
  symbolGlyphFont_ = Font(kTextFont, 14, PANGO_WEIGHT_NORMAL);
  symbolSmallFont_ = Font(kTextFont, 11, PANGO_WEIGHT_NORMAL);
  // Every column fits a two-character word.
  labelWidth_ = width("6", labelFont_);
  cellPadding_ = kCellSide + labelWidth_ + kLabelGap + kCellSide;
  emWidth_ = width("國", candidateFont_);
  columnWidth_ = cellPadding_ + width("國國", candidateFont_);
  watchAppearance(instance);
}

Panel::~Panel() {
  fontsTimer_.reset();
  panelTimer_.reset();
  badgeTimer_.reset();
  panel_.reset();
  hint_.reset();
  proof_.reset();
  badge_.reset();
  for (PangoFontDescription* font : {proofFont_, candidateFont_, labelFont_, pageFont_, keyFont_, badgeFont_,
                                     badgeGlyphAsciiFont_, badgeGlyphHanFont_,
                                     symbolTabFont_, symbolKeyFont_, symbolGlyphFont_, symbolSmallFont_}) {
    if (font) pango_font_description_free(font);
  }
  if (context_) g_object_unref(context_);
}

PangoLayout* Panel::layout(const std::string& text, PangoFontDescription* font) const {
  PangoLayout* layout = pango_layout_new(context_);
  pango_layout_set_font_description(layout, font);
  pango_layout_set_text(layout, text.data(), static_cast<int>(text.size()));
  return layout;
}

float Panel::width(const std::string& text, PangoFontDescription* font) const {
  return text.empty() ? 0 : Line(layout(text, font)).width;
}

std::vector<std::string> Panel::problems() const {
  std::vector<std::string> problems;
  if (!screen_) {
    problems.push_back("連不上 X11 或 Wayland 顯示，候選字窗改用 Fcitx5 的面板");
  } else if (std::string problem = screens_.front()->problem(); !problem.empty()) {
    problems.push_back(problem);
  }
  // The other fonts fall back to a generic family; this one has no stand-in.
  PangoFontFamily** families = nullptr;
  int count = 0;
  pango_font_map_list_families(pango_cairo_font_map_get_default(), &families, &count);
  bool found = std::any_of(families, families + count,
                           [](PangoFontFamily* family) { return g_ascii_strcasecmp(pango_font_family_get_name(family), kTextFont) == 0; });
  g_free(families);
  if (!found) problems.push_back(std::string("缺少 ") + kTextFont + " 字型（Debian／Ubuntu 的 fonts-noto-cjk），候選字會用別的字型");
  return problems;
}

// A cell's natural width: side padding, label, gap, text, side padding.
float Panel::cellWidth(const std::string& candidate) const {
  auto [known, added] = textWidths_.try_emplace(candidate);
  if (added) known->second = width(candidate, candidateFont_);
  return cellPadding_ + known->second;
}

int Panel::span(const std::string& candidate) const {
  if (int units = EstimatedFullWidthUnits(candidate); units > 0) {
    return EstimatedColumns(units, cellPadding_, emWidth_, columnWidth_, kMaxGridColumns);
  }
  int span = static_cast<int>(std::ceil((cellWidth(candidate) + kCellGap) / (columnWidth_ + kCellGap)));
  return std::clamp(span, 1, kMaxGridColumns);
}

// MARK: Windows

Screen* Panel::screenFor(const fcitx::InputContext& ic) const {
  for (const auto& screen : screens_) {
    if (screen->reaches(ic)) return screen.get();
  }
  return nullptr;
}

void Panel::use(const fcitx::InputContext& ic) {
  Screen* screen = screenFor(ic);
  if (!screen || screen == screen_) return;
  if (panel_) finishHide();
  unmapBadge();  // dictation shows again on the new screen
  panelTimer_.reset();
  badgeTimer_.reset();
  panel_.reset();
  hint_.reset();
  proof_.reset();
  badge_.reset();
  owner_ = nullptr;
  screen_ = screen;
}

bool Panel::blurs() {
  return settings_.get(Setting::kAppearance) == 1 && screen_->blurs();
}

// No preference (0) is light: GNOME's default style says so, and libadwaita draws it light.
bool Panel::light() const {
  int appearance = settings_.get(Setting::kAppearance);
  if (appearance == 0 || appearance == 2) return appearance == 2;
  return colorScheme_ ? *colorScheme_ != 1 : GnomePrefersLight();
}

// Asks the portal once, without waiting, and follows its changes.
void Panel::watchAppearance(fcitx::Instance* instance) {
  fcitx::AddonInstance* dbus = instance->addonManager().addon("dbus");
  fcitx::dbus::Bus* bus = dbus ? dbus->call<fcitx::IDBusModule::bus>() : nullptr;
  if (!bus) return;
  appearanceChanged_ = bus->addMatch(
      fcitx::dbus::MatchRule(kPortal, kPortalPath, kPortalSettings, "SettingChanged", {kAppearanceNamespace}),
      [this](fcitx::dbus::Message& message) {
        std::string ns, key;
        message >> ns >> key;
        if (ns != kAppearanceNamespace) return true;
        if (key == "color-scheme") {
          if (std::optional<uint32_t> scheme = ColorScheme(message, 1)) colorScheme_ = scheme;
        } else if (key == "accent-color") {
          if (std::optional<uint32_t> accent = AccentColor(message, 1)) accentColor_ = accent;
        }
        return true;
      });
  fcitx::dbus::Message call = bus->createMethodCall(kPortal, kPortalPath, kPortalSettings, "Read");
  call << std::string(kAppearanceNamespace) << std::string("color-scheme");
  colorSchemeRead_ = call.callAsync(kPortalTimeoutUs, [this](fcitx::dbus::Message& reply) {
    if (!reply.isError() && !colorScheme_) colorScheme_ = ColorScheme(reply, 2);  // a change may have come first
    return true;
  });
  call = bus->createMethodCall(kPortal, kPortalPath, kPortalSettings, "Read");
  call << std::string(kAppearanceNamespace) << std::string("accent-color");
  accentColorRead_ = call.callAsync(kPortalTimeoutUs, [this](fcitx::dbus::Message& reply) {
    if (!reply.isError() && !accentColor_) accentColor_ = AccentColor(reply, 2);
    return true;
  });
}

// Over a blur the text sits on a translucent window, where subpixel
// antialiasing would fringe; Windows draws it grayscale there too.
void Panel::setFontOptions(bool blurred) {
  cairo_font_options_t* options = cairo_font_options_create();
  if (blurred) cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
  pango_cairo_context_set_font_options(context_, options);
  cairo_font_options_destroy(options);
}

// A repeating frame timer. It is never destroyed while it may be running its
// callback: a finished animation just lets the one-shot lapse.
void Panel::startTimer(std::unique_ptr<fcitx::EventSourceTime>& timer, bool (Panel::*tick)()) {
  uint64_t next = fcitx::now(CLOCK_MONOTONIC) + kFrameUs;
  // Fcitx5 5.0 (Ubuntu 22.04) throws once its loop has ended, as it takes the focus from each field
  // while exiting: no animation then, rather than aborting Fcitx5 on its way out.
  try {
    if (timer) {
      timer->setTime(next);
      timer->setOneShot();
      return;
    }
    // An accuracy of 0 means sd-event's default, 250ms, which would coalesce the frames.
    timer = loop_.addTimeEvent(CLOCK_MONOTONIC, next, 1000, [this, tick](fcitx::EventSourceTime* source, uint64_t) {
      if ((this->*tick)()) {
        source->setNextInterval(kFrameUs);
        source->setOneShot();
      }
      return true;
    });
  } catch (const fcitx::EventLoopException&) {
  }
}

// MARK: Candidate window

PanelContent Panel::givenContent() const {
  return proofContent_ ? *proofContent_ : *content_;
}

float Panel::proofHeight() const {
  return content_ && content_->showsProof ? ProofRowHeight(!content_->spelling.empty()) : 0;
}

float Panel::rowHeight() const {
  if (content_ && content_->symbolKeyboard && symbolLayout_) return symbolLayout_->height;
  return content_ ? RowsHeight(cells_, content_->vertical && !content_->pageLabel.empty()) : 0;
}

float Panel::rowTop() const {
  bool hasBody = !content_->rows.empty() || content_->symbolKeyboard;
  bool both = content_->showsProof && hasBody;
  return proofBelow_ ? 0 : proofHeight() + (both ? 1 : 0);
}

float Panel::keyWidth(const PanelContent& c) const {
  return std::max(kKeyHeight, width(c.keyHint, keyFont_) + 2 * kKeyPadding);
}

float Panel::proofWidth(const PanelContent& c) const {
  std::string sentence;
  for (const std::string& segment : c.segments) sentence += segment;
  sentence += c.pendingReading;
  float key = c.keyHint.empty() ? 0 : kKeyGap + keyWidth(c);
  if (!c.replacedText.empty()) key += width(c.replacedText + kReplacedArrow, proofFont_);
  return kProofLeft + std::max(width(sentence, proofFont_) + key, width(c.spelling, proofFont_)) + kProofRight;
}

float Panel::fittingWidth() const {
  float result = content_->showsProof ? proofWidth(*content_) : 0;
  if (content_->symbolKeyboard && symbolLayout_) return std::max(result, symbolLayout_->width);
  if (content_->rows.empty()) return result;
  // The same from typing to choosing: a row is as wide as its cells, and a page label and chevron follow;
  // 直式's page label is under the column.
  bool tail = !content_->pageLabel.empty() && !content_->vertical;
  return std::max(result, cellsRight() + (tail ? tailWidth() : kRowLeft));
}

float Panel::cellsRight() const {
  return CellsRight(cells_, !content_->pageLabel.empty(), content_->gridAligned, columnWidth_, content_->columns);
}

// The first row's end: with more rows, the page label and a chevron, down while folded and
// up while unfolded. Width reserves the widest label for the current page count (e.g. 99/99
// for two-digit totals), so the tail does not change as the page does.
float Panel::tailWidth() const {
  return kPageLeft + width(ReservedPageLabel(content_->pageLabel), pageFont_) + kChevronGap + kChevronWidth + kChevronInset;
}

Panel::Rect Panel::selectionRect() const {
  if (!content_) return {};
  const auto& rows = content_->rows;
  // While typing (selectedRow -1), the one row, drawn as when choosing though its digits type
  // Zhuyin, so choosing from it changes nothing on screen.
  int labeledRow = std::max(0, content_->selectedRow);
  if (labeledRow >= static_cast<int>(rows.size())) return {};
  const auto& row = rows[labeledRow];
  if (content_->selection < 0 || content_->selection >= static_cast<int>(row.size())) return {};
  CellBox box = cells_[labeledRow][content_->selection];
  float top = kRowTop + labeledRow * (kCellHeight + kCellGap) + box.top;
  return {box.left, top, box.left + box.width, top + kCellHeight};
}

float Panel::shownRowTop() const {
  return oldRowTop_ + (rowTop() - oldRowTop_) * progress_;
}

// Whether the proof row fades between two places rather than staying where it is.
bool Panel::proofMoves() const {
  return oldContent_ && (oldContent_->showsProof != content_->showsProof || oldProofBelow_ != proofBelow_);
}

Panel::Rect Panel::shownSelectionRect() const {
  if (!sliding_) return pillTo_;
  float t = Ease(std::min(1.f, static_cast<float>(NowMs() - slideStart_) / kSlideMs));
  auto mix = [t](float a, float b) { return a + (b - a) * t; };
  return {mix(pillFrom_.left, pillTo_.left), mix(pillFrom_.top, pillTo_.top), mix(pillFrom_.right, pillTo_.right),
          mix(pillFrom_.bottom, pillTo_.bottom)};
}

void Panel::createPanelWindow() {
  // On Wayland the compositor can move the window above the text once it sees its size.
  panel_ = screen_->createWindow([this] { paintPanel(); },
                                 [this] {
                                   if (owner_ && content_ && panel_->mapped) show(*owner_, givenContent(), anchor_);
                                 });
  panel_->pressed = [this](int x, int y, int rootX, int rootY) { pressPanel(x, y, rootX, rootY); };
  panel_->dragged = [this](int rootX, int rootY) { dragPanel(rootX, rootY); };
  panel_->clicked = [this](int x, int y) { clickPanel(x, y); };
  panel_->moved = [this](int x, int y) { hoverPanel(x, y); };
  panel_->scrolled = [this](int notches) {
    if (scrolled && owner_ && content_ && !panelFade_.hiding()) scrolled(*owner_, notches);
  };
}

// Measures the words and labels that changed since the old content, then places every candidate in its row.
void Panel::layOutRows(const std::optional<PanelContent>& old) {
  if (content_->symbolKeyboard) {
    words_.clear();
    cells_.clear();
    symbolLayout_ = BuildSymbolKeyboardLayout(*content_->symbolKeyboard, [this](const std::string& label) {
      return width(label, symbolTabFont_);
    });
    return;
  }
  symbolLayout_.reset();
  draggingSymbol_ = false;
  hoverDrag_ = false;
  symbolDraggedPos_.reset();
  // Laid out once for these rows, not on each frame or pointer move: Pango shapes every candidate.
  if (!old || old->rows != content_->rows) {
    words_.clear();
    for (const auto& row : content_->rows) {
      std::vector<Line>& lines = words_.emplace_back();
      for (const std::string& word : row) lines.emplace_back(layout(word, candidateFont_));
    }
  }
  if (!old || old->labels != content_->labels) {
    labels_.clear();
    for (size_t i = 0; i < content_->labels.size(); i++) labels_.emplace_back(layout(content_->labels.substr(i, 1), labelFont_));
  }
  cells_.clear();
  for (const auto& row : content_->rows) {
    std::vector<int> spans;
    std::vector<float> naturalWidths;
    for (const std::string& word : row) {
      spans.push_back(span(word));
      naturalWidths.push_back(cellWidth(word));
    }
    float pageLine = content_->pageLabel.empty() ? 0 : PageLineWidth(width(ReservedPageLabel(content_->pageLabel), pageFont_));
    cells_.push_back(content_->vertical ? ColumnCells(naturalWidths, pageLine) : RowCells(spans, naturalWidths, columnWidth_, content_->gridAligned));
  }
}

// Shows the candidates, with the proof row and the hint in their own windows where they have them.
void Panel::mapWindows(fcitx::InputContext& ic, bool split, bool hint, bool preedit) {
  synchronizedBackdrops_ = panel_->blurred && (split || hint) && screen_->synchronizedBackdrops(ic);
  if (synchronizedBackdrops_) panel_->map(ic);
  if (split && proof_) {
    proof_->setOpacity(fadeAlpha(panelFade_));
    proof_->map(ic);
  }
  if (hint && hint_) {
    hint_->setOpacity(fadeAlpha(hintFade_));
    hint_->map(ic);
  }
  panel_->setOpacity(fadeAlpha(panelFade_));  // before the window shows
  if (!synchronizedBackdrops_) panel_->map(ic);
  if (preedit && panel_->blurred && (split || hint)) {
    panel_->afterPreedit([this] {
      if (!owner_ || !content_ || panelFade_.hiding()) return;
      bool remapped = false;
      for (auto* row : {proof_.get(), hint_.get()}) {
        if (!row || !row->mapped || !row->backdropParent) continue;
        row->map(*owner_);
        remapped = true;
      }
      if (!remapped) return;
      panel_->map(*owner_);  // last popup keeps tracking the caret
      paintPanel();
    });
  }
}

float Panel::proofUserScale() const {
  return settings_.flag(Setting::kInputWindow)
             ? Metrics::InputWindowScale(settings_.get(Setting::kInputWindowScale))
             : 1.f;
}

void Panel::show(fcitx::InputContext& ic, const PanelContent& content, const fcitx::Rect& anchor, bool preedit) {
  if (!ok()) return;
  use(ic);
  scale_ = screen_->scale();  // GNOME's extension reports it after Project Key loads
  const float userProofScale = proofUserScale();
  proofScale_ = scale_ * userProofScale;
  light_ = light();
  theme_ = ThemeOf(settings_.get(Setting::kThemeColor), accentColor_.value_or(kNoColor), settings_.get(Setting::kCustomThemeColor));
  if (!panel_) createPanelWindow();
  bool wasVisible = panel_->mapped && !panelFade_.hiding();
  // Keep the candidates next to the caret and the proof beyond them.
  bool hasBody = !content.rows.empty() || content.symbolKeyboard;
  bool split = content.showsProof && hasBody;
  bool proofOnly = content.showsProof && !hasBody;
  float prevPanelScale = panelScale_;
  panelScale_ = proofOnly ? proofScale_ : scale_;
  bool animate = wasVisible && content_ && panelScale_ == prevPanelScale && !ReducesMotion();
  Rect from = shownSelectionRect();
  const Frame current = panel_->frame;
  std::optional<PanelContent> old = content_;
  bool oldProofBelow = proofBelow_;
  float oldRowTop = content_ ? shownRowTop() : 0;
  owner_ = &ic;
  anchor_ = anchor;
  content_ = content;
  if (split) content_->showsProof = false;
  layOutRows(old);
  hover_ = {};  // the rows may have moved under a pointer that has not
  if (!wasVisible) {
    rounded_ = screen_->composited();
    panel_->setBlur(blurs());
    if (!needsRowWindows()) {
      proof_.reset();
      hint_.reset();
    }
    startFade(panelFade_, 1);
  }

  float separator = content_->showsProof && hasBody ? 1.f : 0.f;
  int width = static_cast<int>(std::ceil(fittingWidth() * panelScale_));
  int height = static_cast<int>(std::ceil((proofHeight() + separator + rowHeight()) * panelScale_));
  int gap = static_cast<int>(std::lround(kGapToText * scale_));
  fcitx::Rect caret = screen_->caret(ic, anchor);
  int left = caret.left() - static_cast<int>(std::lround(kAnchorInset * scale_));
  int proofWindowHeight = split ? static_cast<int>(std::ceil(ProofRowHeight(!content.spelling.empty()) * proofScale_)) : 0;
  int proofGap = static_cast<int>(std::lround(kProofWindowGap * scale_));
  int proofRoom = split ? proofWindowHeight + proofGap : 0;
  int hintRoom = hintContent_ ? hintHeight() + static_cast<int>(std::lround(kHintGap * scale_)) : 0;
  // Wayland chooses a side from the surface size. Keep it stable when the
  // grid unfolds or collapses back to just the proof row.
  int gridRows = screen_->compositorPlaces() ? Controller::kExpandedRows : 1;
  int needed = (content.symbolKeyboard ? height + proofRoom
                                       : PlacementHeight(content.vertical, content.columns, scale_,
                                                         ProofRowHeight(!content.spelling.empty()) * userProofScale,
                                                         height + proofRoom, gridRows)) +
               hintRoom;
  proofBelow_ = panel_->above() || PlaceAbove(caret.top() - gap, screen_->height() - caret.bottom() - gap, needed);
  bool column = content.vertical && !content.rows.empty();
  bool pagedColumn = column && !content.pageLabel.empty();
  int edge = proofBelow_ ? caret.top() - gap : caret.bottom() + gap;
  int top = edge + CandidateTopOffset(proofBelow_, pagedColumn, FullPageHeight(column, content.columns, scale_), height);
  // Reserve space for the whole stack even on a short page.
  panel_->minimumSurfaceHeight = needed + gap + caret.height();
  int proofWindowWidth = split ? static_cast<int>(std::ceil(proofWidth(content) * proofScale_)) : 0;
  const auto& shownHint = hintContent_ ? hintContent_ : fadingHint_;
  int hintWidth = shownHint ? static_cast<int>(std::ceil(proofWidth(*shownHint) * scale_)) : 0;
  auto span = AlignedPopups(left, screen_->width(), width, proofWindowWidth, hintWidth);
  left = span.left;
  panel_->minimumSurfaceWidth = split || shownHint ? span.right() : 0;
  if (content.symbolKeyboard && symbolDraggedPos_ && screen_->canDrag()) {
    left = symbolDraggedPos_->first;
    top = symbolDraggedPos_->second;
  }

  Rect to = selectionRect();
  sliding_ = animate && !from.empty() && !to.empty() && !(from == to);
  if (sliding_) {
    pillFrom_ = from;
    slideStart_ = NowMs();
  }
  pillTo_ = to;

  resize_ = {{left, top, width, height}, {current.x, current.y, current.width, current.height}, proofBelow_ && !pagedColumn};
  // Wayland has already moved the surface. Interpolating its local origin
  // across a side change would slide the rows through the transparent gap.
  if (screen_->compositorPlaces()) {
    resize_.from.x = left;
    resize_.from.y = top + (resize_.pinMaxY ? height - current.height : 0);
  }
  resizing_ = animate && (resize_.changes() || oldRowTop != rowTop() || old->showsProof != content_->showsProof || oldProofBelow != proofBelow_);
  panel_->cornerRadius = kWindowRadius * (proofOnly ? userProofScale : 1.f);
  if (resizing_) {
    const auto start = resize_.at(0);
    panel_->place({start.x, start.y, start.width, start.height});
    resizeStart_ = NowMs();
    oldContent_ = std::move(old);
    oldProofBelow_ = oldProofBelow;
    oldRowTop_ = oldRowTop;
    progress_ = 0;
  } else {
    oldContent_.reset();
    progress_ = 1;
    panel_->place({left, top, width, height});
  }
  if (split) {
    proofContent_ = content;
    panel_->proofFrame = {0, 0, proofWindowWidth, proofWindowHeight};
    if (needsRowWindows()) {
      if (!proof_) proof_ = screen_->createWindow([this] { paintProof(); }, [this] { paintProof(); });
      proof_->cornerRadius = kWindowRadius * userProofScale;
      if (!proof_->mapped) proof_->setBlur(blurs());
    }
  } else if (proofContent_) {
    proofContent_.reset();
    panel_->proofFrame = {};
    if (proof_) proof_->unmap();
  }
  if (shownHint) panel_->hintFrame = {0, 0, hintWidth, hintHeight()};
  placeRows();
  mapWindows(ic, split, shownHint.has_value(), preedit);
  paintPanel();
  if (badge_ && badge_->mapped) {  // the badge and the panel both sit under the caret
    avoidPanel();
    paintBadge();
  }
  if (sliding_ || resizing_ || panelFade_.start) startTimer(panelTimer_, &Panel::tickPanel);
  screen_->sync();
}

PanelHit Panel::hitPanel(int x, int y) const {
  if (!clicked || !owner_ || !content_ || panelFade_.hiding() || x < 0) return {};
  if (content_->symbolKeyboard && symbolLayout_) {
    return HitSymbolKeyboard(*symbolLayout_, x / panelScale_, y / panelScale_ - shownRowTop());
  }
  return HitCandidates(cells_, !content_->pageLabel.empty() && !content_->vertical, cellsRight(), x / panelScale_, y / panelScale_ - shownRowTop());
}

bool Panel::isDragHandleAt(int x, int y) const {
  if (!screen_ || !screen_->canDrag() || !owner_ || !content_ || !content_->symbolKeyboard || !symbolLayout_ ||
      panelFade_.hiding() || x < 0) {
    return false;
  }
  return IsSymbolDragArea(*symbolLayout_, x / panelScale_, y / panelScale_ - shownRowTop());
}

void Panel::pressPanel(int x, int y, int rootX, int rootY) {
  if (!isDragHandleAt(x, y) || !panel_) {
    swallowNextClick_ = false;
    return;
  }
  if (resizing_) {
    resizing_ = false;
    oldContent_.reset();
    progress_ = 1;
    Frame settled{panel_->frame.x, panel_->frame.y, resize_.target.width, resize_.target.height};
    resize_.target = {settled.x, settled.y, settled.width, settled.height};
    panel_->place(settled);
    placeRows();
  }
  draggingSymbol_ = true;
  swallowNextClick_ = true;
  hoverDrag_ = true;
  dragOffsetX_ = rootX - panel_->frame.x;
  dragOffsetY_ = rootY - panel_->frame.y;
  paintPanel();
  screen_->flush();
}

void Panel::dragPanel(int rootX, int rootY) {
  if (!draggingSymbol_ || !panel_ || !screen_ || !screen_->canDrag()) return;
  Frame f = panel_->frame;
  const int nextX = std::clamp(rootX - dragOffsetX_, -f.width + 48, screen_->width() - 48);
  const int nextY = std::clamp(rootY - dragOffsetY_, 0, screen_->height() - 36);
  if (nextX == f.x && nextY == f.y) return;
  f.x = nextX;
  f.y = nextY;
  symbolDraggedPos_ = {f.x, f.y};
  resize_.target.x = f.x;
  resize_.target.y = f.y;
  panel_->place(f);
  placeRows();
  if (badge_ && badge_->mapped) {
    avoidPanel();
    paintBadge();
  }
  screen_->flush();
}

void Panel::clickPanel(int x, int y) {
  if (draggingSymbol_ || swallowNextClick_) {
    draggingSymbol_ = false;
    swallowNextClick_ = false;
    hoverDrag_ = isDragHandleAt(x, y);
    paintPanel();
    return;
  }
  PanelHit hit = hitPanel(x, y);
  if (hit.kind != PanelHit::kNone) clicked(*owner_, hit);
}

void Panel::hoverPanel(int x, int y) {
  if (draggingSymbol_) return;
  const bool nextHoverDrag = isDragHandleAt(x, y);
  PanelHit hit = nextHoverDrag ? PanelHit{} : hitPanel(x, y);
  bool hoverable = hit.kind == PanelHit::kCandidate ||
                   (hit.kind >= PanelHit::kSymbolTab && hit.kind <= PanelHit::kSymbolActionEnter);
  if (!hoverable) hit = {};
  if (nextHoverDrag == hoverDrag_ && hit.kind == hover_.kind && hit.row == hover_.row && hit.index == hover_.index) return;
  hoverDrag_ = nextHoverDrag;
  hover_ = hit;
  paintPanel();
}

// From where the window is now, so one fading out turns back. False without a
// compositor, as a window then has no alpha to fade with, and with reduced motion.
bool Panel::startFade(Fade& fade, float to, int durationMs) {
  if (!screen_->composited() || ReducesMotion()) return false;
  float from = fade.start ? fadeAlpha(fade) : to > 0 ? 0 : 1;
  fade = {NowMs(), from, to, durationMs};
  return true;
}

float Panel::fadeAlpha(const Fade& fade) const {
  if (!fade.start) return 1;
  float t = std::min(1.f, static_cast<float>(NowMs() - fade.start) / fade.durationMs);
  return fade.from + (fade.to - fade.from) * t;
}

// Ends a fade whose time is up; whether that was a window fading out.
bool Panel::endFade(Fade& fade, uint64_t now) {
  if (!fade.start || now - fade.start < static_cast<uint64_t>(fade.durationMs)) return false;
  bool out = fade.hiding();
  fade = {};
  return out;
}

bool Panel::tickPanel() {
  if (!panel_->mapped) {  // its connection closed
    if (panelFade_.hiding()) finishHide();
    return false;
  }
  uint64_t now = NowMs();
  if (endFade(hintFade_, now)) finishHideHint();
  if (endFade(panelFade_, now)) {
    finishHide();
    return false;
  }
  if (sliding_ && now - slideStart_ >= static_cast<uint64_t>(kSlideMs)) sliding_ = false;
  if (resizing_) {
    float t = std::min(1.f, static_cast<float>(now - resizeStart_) / kResizeMs);
    float e = Ease(t);
    const auto frame = resize_.at(e);
    panel_->place({frame.x, frame.y, frame.width, frame.height});
    placeRows();
    progress_ = e;
    if (t >= 1) {
      resizing_ = false;
      oldContent_.reset();
    }
  }
  paintPanel();
  return sliding_ || resizing_ || panelFade_.start || hintFade_.start;
}

void Panel::hide(const fcitx::InputContext& ic) {
  if (!panel_ || &ic != owner_) return;
  owner_ = nullptr;  // ic may be going away; the fade needs only what it drew
  hideHint();
  if (panel_->mapped && startFade(panelFade_, 0)) {
    startTimer(panelTimer_, &Panel::tickPanel);
    return;
  }
  finishHide();
}

void Panel::finishHide() {
  if (panelTimer_) panelTimer_->setEnabled(false);
  sliding_ = resizing_ = false;
  panelFade_ = {};
  oldContent_.reset();
  progress_ = 1;
  panel_->unmap();
  content_.reset();
  symbolLayout_.reset();
  draggingSymbol_ = false;
  swallowNextClick_ = false;
  hoverDrag_ = false;
  symbolDraggedPos_.reset();
  words_.clear();
  labels_.clear();
  textWidths_.clear();
  if (proofContent_) {
    proofContent_.reset();
    panel_->proofFrame = {};
    if (proof_) proof_->unmap();
  }
  finishHideHint();
  ReleaseFontPages();
  // The fonts go too once nothing has been typed for a while: loading them again costs the next window 3 ms.
  try {
    fontsTimer_ = loop_.addTimeEvent(CLOCK_MONOTONIC, fcitx::now(CLOCK_MONOTONIC) + kFontsKeptUs, 0, [this](fcitx::EventSourceTime*, uint64_t) {
      if (!panel_ || !panel_->mapped) releaseFonts();
      return true;
    });
  } catch (const fcitx::EventLoopException&) {  // Fcitx5 5.0, exiting (startTimer)
  }
}

void Panel::releaseFonts() {
  g_object_unref(context_);
  context_ = NewContext();
  FlushCairoFonts();
#ifdef __GLIBC__
  malloc_trim(0);
#endif
}

// MARK: Tab hint

void Panel::showHint(fcitx::InputContext& ic, const PanelContent& hint) {
  if (!ok() || !panel_ || !panel_->mapped || &ic != owner_) return;
  if (hint.transient && hintContent_ && hintContent_->transient && hintContent_->segments == hint.segments) return;
  if (hintHoldTimer_) hintHoldTimer_->setEnabled(false);
  if (needsRowWindows() && !hint_) hint_ = screen_->createWindow([this] { paintHint(); }, [this] { paintHint(); });
  if (!hintContent_ || hintFade_.hiding()) {
    if (hint_) hint_->setBlur(blurs());
    startFade(hintFade_, 1, hint.transient ? kBadgeFadeInMs : kWindowFadeMs);
  }
  fadingHint_.reset();
  bool reflow = !hintContent_ || proofWidth(*hintContent_) != proofWidth(hint);
  hintContent_ = hint;
  // Placed without room for a hint under it, the window may have to go above the text now.
  if (reflow) show(ic, givenContent(), anchor_, /*preedit=*/true);
  else if (screen_->compositorPlaces()) paintPanel();
  else paintHint();
  if (hintFade_.start) startTimer(panelTimer_, &Panel::tickPanel);
  if (hint.transient) {
    try {
      uint64_t fireAt = fcitx::now(CLOCK_MONOTONIC) + static_cast<uint64_t>(kBadgeFadeInMs + kBadgeHoldMs) * 1000;
      if (hintHoldTimer_) {
        hintHoldTimer_->setTime(fireAt);
        hintHoldTimer_->setOneShot();
      } else {
        hintHoldTimer_ = loop_.addTimeEvent(
            CLOCK_MONOTONIC, fireAt, 0, [this](fcitx::EventSourceTime*, uint64_t) {
              if (hintContent_ && hintContent_->transient) hideHint(kBadgeFadeOutMs);
              return true;
            });
      }
    } catch (const fcitx::EventLoopException&) {
    }
  }
  screen_->sync();
}

void Panel::hideHint(int durationMs) {
  if (hintHoldTimer_) hintHoldTimer_->setEnabled(false);
  if (!hintContent_ || hintFade_.hiding()) return;
  fadingHint_ = std::move(hintContent_);
  hintContent_.reset();
  if (startFade(hintFade_, 0, durationMs)) {
    startTimer(panelTimer_, &Panel::tickPanel);
    return;
  }
  finishHideHint();
  if (screen_->compositorPlaces()) paintPanel();
  screen_->sync();
}

void Panel::finishHideHint() {
  if (hintHoldTimer_) hintHoldTimer_->setEnabled(false);
  hintFade_ = {};
  panel_->hintFrame = {};
  if (hint_) hint_->unmap();
  hintContent_.reset();
  fadingHint_.reset();
}

int Panel::hintHeight() const {
  return static_cast<int>(std::ceil(kSingleRowHeight * scale_));
}

// Anchor every row to the current animation frame, including a fading Tab hint.
void Panel::placeRows() {
  Frame next = panel_->frame;
  auto attach = [&](Frame& row, float gap, Window* window) {
    if (!row.height) return;
    row = next.adjacent(proofBelow_, static_cast<int>(std::lround(gap * scale_)), row.width, row.height);
    if (window) window->place(row);
    next = row;
  };
  attach(panel_->proofFrame, kProofWindowGap, proof_.get());
  attach(panel_->hintFrame, kHintGap, hint_.get());

  // Match the parent's actual surface during every animation frame, including
  // when a shrinking candidate row still exceeds the target width.
  if (screen_->compositorPlaces() && panel_->blurred) {
    auto [width, height] = panel_->surfaceExtent();
    for (Window* row : {proof_.get(), hint_.get()}) {
      if (!row) continue;
      row->backdropParent = panel_.get();
      row->minimumSurfaceWidth = width;
      row->minimumSurfaceHeight = height;
    }
  }
}

void Panel::paintHint() {
  const std::optional<PanelContent>& shown = hintContent_ ? hintContent_ : fadingHint_;
  if (shown && hint_->mapped) paintProofWindow(*hint_, *shown, fadeAlpha(hintFade_), scale_);
}

void Panel::paintPanel() {
  if (!content_ || !panel_->mapped) return;
  cairo_t* cr = panel_->beginPaint();
  if (!cr) return;
  bool blurred = panel_->blurred;
  cairo_push_group(cr);
  setFontOptions(blurred);
  pango_cairo_update_context(cr, context_);
  float width = panel_->frame.width / panelScale_, height = panel_->frame.height / panelScale_;

  cairo_save(cr);
  cairo_scale(cr, panelScale_, panelScale_);
  cairo_rectangle(cr, 0, 0, width, height);
  cairo_clip(cr);
  DrawBackground(cr, width, height, rounded_, blurred, light_);

  // The proof row hugs the edge next to the text (the bottom above it), so it stays put while
  // the window resizes; when it comes, goes or changes sides, it fades between its places.
  bool moves = proofMoves();
  if (moves && oldContent_->showsProof) drawProofRow(cr, *oldContent_, oldProofBelow_, 1 - progress_, width, height);
  if (content_->showsProof) drawProofRow(cr, *content_, proofBelow_, moves ? progress_ : 1, width, height);
  if (content_->symbolKeyboard && symbolLayout_) {
    bool clip = !moves && proofBelow_ && content_->showsProof;
    if (clip) {
      cairo_save(cr);
      cairo_rectangle(cr, 0, 0, width, height - proofHeight() - 1);
      cairo_clip(cr);
    }
    drawSymbolKeyboard(cr, shownRowTop(), width);
    if (clip) cairo_restore(cr);
  } else if (!content_->rows.empty()) {
    // While the window grows above the text, rows laid out for the final size
    // would run over the pinned proof row; keep them above it.
    bool clip = !moves && proofBelow_ && content_->showsProof;
    if (clip) {
      cairo_save(cr);
      cairo_rectangle(cr, 0, 0, width, height - proofHeight() - 1);
      cairo_clip(cr);
    }
    drawCandidates(cr, shownRowTop(), width);
    if (clip) cairo_restore(cr);
  }

  cairo_restore(cr);
  // Smithay can move only the newest popup after a preedit change. Keep
  // every visible pixel in that popup, even when blur needs separate regions.
  if (screen_->compositorPlaces()) {
    auto drawRow = [&](const Frame& row, const PanelContent& content, float opacity, float rowScale) {
      cairo_save(cr);
      cairo_translate(cr, 0, row.y - panel_->frame.y);
      cairo_rectangle(cr, 0, 0, row.width, row.height);
      cairo_clip(cr);
      cairo_push_group(cr);
      cairo_scale(cr, rowScale, rowScale);
      drawProofWindow(cr, row, content, blurred, rowScale);
      cairo_pop_group_to_source(cr);
      cairo_paint_with_alpha(cr, opacity);
      cairo_restore(cr);
    };
    if (proofContent_) drawRow(panel_->proofFrame, *proofContent_, 1, proofScale_);
    const auto& hint = hintContent_ ? hintContent_ : fadingHint_;
    if (hint) drawRow(panel_->hintFrame, *hint, fadeAlpha(hintFade_), scale_);
  }
  cairo_pop_group_to_source(cr);
  float alpha = fadeAlpha(panelFade_);
  PaintGroup(cr, panel_->setOpacity(alpha) ? 1 : alpha);
  // Synchronized Wayland children latch on the parent commit. Other backends
  // keep their usual stacking order.
  if (!synchronizedBackdrops_) panel_->endPaint(cr);
  if (proof_) paintProof();
  if (hint_ && hint_->mapped) paintHint();
  if (synchronizedBackdrops_) panel_->endPaint(cr);
}

void Panel::paintProof() {
  if (proofContent_ && proof_->mapped) paintProofWindow(*proof_, *proofContent_, fadeAlpha(panelFade_), proofScale_);
}

// A window showing a proof row alone: the Tab hint, or the proof row.
void Panel::paintProofWindow(Window& window, const PanelContent& content, float alpha, float windowScale) {
  if (window.backdropParent && window.commitBackdrop(alpha)) return;
  cairo_t* cr = window.beginPaint();
  if (!cr) return;
  if (window.backdropParent) {
    // Only the backdrop belongs to this surface. Clear recycled buffers so
    // neither text nor the rounded tint can lag behind the candidate popup.
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    window.setOpacity(alpha);
    window.endPaint(cr);
    return;
  }
  bool blurred = window.blurred;
  cairo_push_group(cr);
  setFontOptions(blurred);
  pango_cairo_update_context(cr, context_);
  cairo_scale(cr, windowScale, windowScale);
  drawProofWindow(cr, window.frame, content, blurred, windowScale);
  cairo_pop_group_to_source(cr);
  PaintGroup(cr, window.setOpacity(alpha) ? 1 : alpha);
  window.endPaint(cr);
}

void Panel::drawProofWindow(cairo_t* cr, const Frame& frame, const PanelContent& content, bool blurred, float windowScale) {
  float width = frame.width / windowScale;
  DrawBackground(cr, width, frame.height / windowScale, rounded_, blurred, light_);
  drawProof(cr, content, 0, width);
}

// A proof row, with the line between it and the rows, at the edge next to the text.
void Panel::drawProofRow(cairo_t* cr, const PanelContent& c, bool below, float alpha, float width, float height) {
  float rowHeight = ProofRowHeight(!c.spelling.empty());
  float top = below ? height - rowHeight : 0;
  cairo_push_group(cr);
  if (!c.rows.empty() || c.symbolKeyboard) {
    SetColor(cr, PaletteOf(light_).line, panel_->blurred ? 0.6f : 1);
    cairo_rectangle(cr, 0, below ? top - 1 : rowHeight, width, 1);
    cairo_fill(cr);
  }
  drawProof(cr, c, top, width);
  cairo_pop_group_to_source(cr);
  cairo_paint_with_alpha(cr, alpha);
}

void Panel::drawProof(cairo_t* cr, const PanelContent& c, float top, float windowWidth) {
  float x = kProofLeft;
  // The line stays centered; marks sit in the space below it, so they come and
  // go without moving the text.
  float lineTop = top + kProofPad;
  const Palette& colors = PaletteOf(light_);
  if (!c.spelling.empty()) {
    SetColor(cr, colors.muted);
    Line(layout(c.spelling, proofFont_)).draw(cr, x, lineTop, kProofLine);
    lineTop += kProofLine;
  }
  float markTop = lineTop + kProofLine + kMarkGap;
  const uint32_t accentSoft = light_ ? theme_.lightAccentSoft : theme_.accentSoft;
  if (!c.keyHint.empty()) {
    float w = keyWidth(c);
    float right = windowWidth - kProofRight;
    float capTop = lineTop + (kProofLine - kKeyHeight) / 2, capBottom = capTop + kKeyHeight;
    // A key: a face with a hairline edge, raised on a darker lip along its bottom.
    cairo_set_source_rgba(cr, 0, 0, 0, colors.lip);
    cairo_set_line_width(cr, kKeyLip);
    cairo_move_to(cr, right - w + kKeyRadius, capBottom + kKeyLip / 2);
    cairo_line_to(cr, right - kKeyRadius, capBottom + kKeyLip / 2);
    cairo_stroke(cr);
    RoundedRect(cr, right - w + 0.25, capTop + 0.25, right - 0.25, capBottom - 0.25, kKeyRadius);
    SetColor(cr, colors.muted, 0.16f);
    cairo_fill_preserve(cr);
    SetColor(cr, colors.muted, 0.35f);
    cairo_set_line_width(cr, 0.5);
    cairo_stroke(cr);
    Line key(layout(c.keyHint, keyFont_));
    SetColor(cr, colors.text);
    key.draw(cr, right - w + (w - key.width) / 2, capTop, kKeyHeight);
  }
  if (!c.replacedText.empty()) {
    Line replaced(layout(c.replacedText, proofFont_));
    PangoAttrList* attributes = pango_attr_list_new();
    pango_attr_list_insert(attributes, pango_attr_strikethrough_new(TRUE));
    pango_layout_set_attributes(replaced.layout, attributes);
    pango_attr_list_unref(attributes);
    SetColor(cr, colors.muted);
    replaced.draw(cr, x, lineTop, kProofLine);
    x += replaced.width;
    Line arrow(layout(kReplacedArrow, proofFont_));
    arrow.draw(cr, x, lineTop, kProofLine);
    x += arrow.width;
  }
  uint32_t length = 0;
  for (const std::string& segment : c.segments) length += Utf16Length(segment);
  const bool hint = !c.replacedText.empty();  // a conversion preview, not the proof row's Tab
  // The pending reading, or a caret line when there is none, sits at the cursor.
  auto drawCursor = [&](float& at) {
    if (!c.pendingReading.empty()) {
      Line line(layout(c.pendingReading, proofFont_));
      SetColor(cr, colors.muted);
      line.draw(cr, at, lineTop, kProofLine);
      at += line.width;
    } else if (c.caret < length && c.activeSegment < 0) {
      SetColor(cr, accentSoft);
      cairo_rectangle(cr, at, lineTop + 1, 1, kProofLine - 2);
      cairo_fill(cr);
    }
  };
  if (c.caret == 0) drawCursor(x);
  uint32_t start = 0;
  for (size_t i = 0; i < c.segments.size(); i++) {
    const std::string& segment = c.segments[i];
    uint32_t segmentLength = Utf16Length(segment);
    bool active = static_cast<int>(i) == c.activeSegment;
    // A conversion preview shows its result in full text color.
    uint32_t color = active ? accentSoft : hint ? colors.text : colors.muted;
    float left = x;
    uint32_t split = c.caret > start && c.caret < start + segmentLength ? c.caret - start : 0;
    auto drawText = [&](const std::string& text) {
      Line line(layout(text, proofFont_));
      SetColor(cr, color);
      line.draw(cr, x, lineTop, kProofLine);
      x += line.width;
    };
    if (split) {
      size_t bytes = Utf8Bytes(segment, split);
      drawText(segment.substr(0, bytes));
      drawCursor(x);
      drawText(segment.substr(bytes));
    } else {
      drawText(segment);
    }
    bool doubtful = i < c.doubtful.size() && c.doubtful[i];
    if (active || doubtful) {
      SetColor(cr, accentSoft, active ? 1 : kDoubtMarkAlpha);
      RoundedRect(cr, left + kMarkInset, markTop, x - kMarkInset, markTop + kMarkHeight, 1);
      cairo_fill(cr);
    }
    start += segmentLength;
    if (c.caret == start && start > 0) drawCursor(x);
  }
}

void Panel::drawCandidates(cairo_t* cr, float top, float windowWidth) {
  Rect pill = shownSelectionRect();
  pill.top += top;
  pill.bottom += top;
  const Palette& colors = PaletteOf(light_);
  if (!pill.empty()) {
    if (content_->selectedRow >= 0) {
      SetColor(cr, content_->excluding ? kDanger : theme_.accent);
    } else {
      SetColor(cr, colors.text, kGuessAlpha);
    }
    RoundedRect(cr, pill.left, pill.top, pill.right, pill.bottom, kPillRadius);
    cairo_fill(cr);
  }
  for (size_t r = 0; r < content_->rows.size(); r++) {
    float rowTop = top + kRowTop + r * (kCellHeight + kCellGap);
    bool labeled = static_cast<int>(r) == std::max(0, content_->selectedRow);  // as selectionRect says
    const auto& row = content_->rows[r];
    for (size_t i = 0; i < row.size(); i++) {
      float x = cells_[r][i].left, cellTop = rowTop + cells_[r][i].top;
      bool on = labeled && content_->selectedRow >= 0 && static_cast<int>(i) == content_->selection;  // on the accent
      if (!on && hover_.kind == PanelHit::kCandidate && hover_.row == static_cast<int>(r) && hover_.index == static_cast<int>(i)) {
        SetColor(cr, colors.text, kHoverAlpha);
        RoundedRect(cr, x, cellTop, x + cells_[r][i].width, cellTop + kCellHeight, kPillRadius);
        cairo_fill(cr);
      }
      const Line& word = words_[r][i];
      float wordTop = cellTop + kCellTop + (kCellLine - word.height) / 2;
      if (labeled && i < labels_.size()) {
        // The label shares the candidate's baseline.
        const Line& label = labels_[i];
        if (on) {
          cairo_set_source_rgba(cr, 1, 1, 1, 0.72);
        } else {
          SetColor(cr, colors.muted);
        }
        label.draw(cr, x + kCellSide, wordTop + word.baseline - label.baseline);
      }
      if (on) {
        cairo_set_source_rgb(cr, 1, 1, 1);
      } else {
        SetColor(cr, colors.text);
      }
      word.draw(cr, x + kCellSide + labelWidth_ + kLabelGap, wordTop);
    }
  }
  if (!content_->pageLabel.empty()) {  // the chevron and page label sit on the first row
    float x = windowWidth - kChevronInset - kChevronWidth, middle = top + kChevronMiddle;
    if (content_->vertical) {  // no grid to unfold: ←→ turn the pages, so the label alone, under the column
      SetColor(cr, colors.muted);
      Line page(layout(content_->pageLabel, pageFont_));
      const CellBox& first = cells_[0][0];
      page.draw(cr, first.left + first.width - kCellSide - page.width, top + RowsHeight(cells_) - kRowBottom, kPageLine);
      return;
    }
    float tip = content_->expanded ? -kChevronHeight / 2 : kChevronHeight / 2;  // up or down
    SetColor(cr, colors.muted);
    cairo_save(cr);
    cairo_move_to(cr, x, middle - tip);
    cairo_line_to(cr, x + kChevronWidth / 2, middle + tip);
    cairo_line_to(cr, x + kChevronWidth, middle - tip);
    cairo_set_line_width(cr, kChevronLine);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);
    cairo_restore(cr);
    Line page(layout(content_->pageLabel, pageFont_));
    page.draw(cr, x - kChevronGap - page.width, top + kRowTop + kCellTop, kCellLine);
  }
}

void Panel::drawSymbolKeyboard(cairo_t* cr, float top, float /*windowWidth*/) {
  if (!content_ || !content_->symbolKeyboard || !symbolLayout_) return;
  const SymbolKeyboardView& view = *content_->symbolKeyboard;
  const SymbolKeyboardLayout& layout = *symbolLayout_;
  const Palette& colors = PaletteOf(light_);
  const uint32_t accentSoft = light_ ? theme_.lightAccentSoft : theme_.accentSoft;
  const bool blurred = panel_ && panel_->blurred;
  const uint32_t keyFillRgb = light_ ? 0xffffffu : 0x2d3338u;
  const float keyFillAlpha = light_ ? (blurred ? 0.65f : 0.95f) : (blurred ? 0.60f : 0.92f);
  const uint32_t fnKeyFillRgb = light_ ? 0xe7ebeeu : 0x262b30u;
  const float fnKeyFillAlpha = light_ ? (blurred ? 0.50f : 0.90f) : (blurred ? 0.45f : 0.85f);
  const float tabRadius = rounded_ ? SymbolMetrics::kTabRadius : 0;
  const float keyRadius = rounded_ ? SymbolMetrics::kKeyRadius : 0;

  // 0. Top centered drag handle pill (when backend supports window dragging)
  if (screen_ && screen_->canDrag()) {
    const bool active = draggingSymbol_ || hoverDrag_;
    const float cx = layout.dragRect.x + layout.dragRect.w / 2.f;
    const float cy = top + layout.dragRect.y + SymbolMetrics::kDragBarHeight / 2.f + 1.f;
    const float hw = SymbolMetrics::kDragPillWidth / 2.f;
    const float hh = SymbolMetrics::kDragPillHeight / 2.f;
    RoundedRect(cr, cx - hw, cy - hh, cx + hw, cy + hh, hh);
    if (active) SetColor(cr, colors.text);
    else SetColor(cr, colors.muted, 0.55f);
    cairo_fill(cr);
  }

  // 1. Category tabs
  for (const auto& tab : layout.tabs) {
    const bool active = tab.index == view.activeTab;
    const bool hovered = hover_.kind == PanelHit::kSymbolTab && hover_.index == tab.index;
    const float x = tab.rect.x, y = top + tab.rect.y, w = tab.rect.w, h = tab.rect.h;
    if (active || hovered) {
      RoundedRect(cr, x, y, x + w, y + h, tabRadius);
      if (active) SetColor(cr, theme_.accent);
      else SetColor(cr, colors.text, kHoverAlpha);
      cairo_fill(cr);
    }
    Line line(this->layout(tab.label, symbolTabFont_));
    if (active) cairo_set_source_rgb(cr, 1, 1, 1);
    else SetColor(cr, hovered ? colors.text : colors.muted);
    line.draw(cr, x + (w - line.width) / 2.f, y, h);
  }

  // 2. Pin button
  {
    const bool hovered = hover_.kind == PanelHit::kSymbolPin;
    const float x = layout.pinRect.x, y = top + layout.pinRect.y, w = layout.pinRect.w, h = layout.pinRect.h;
    if (view.pinned) {
      RoundedRect(cr, x + 0.5, y + 0.5, x + w - 0.5, y + h - 0.5, tabRadius);
      SetColor(cr, theme_.accent, 0.22f);
      cairo_fill_preserve(cr);
      SetColor(cr, accentSoft);
      cairo_set_line_width(cr, 1.0);
      cairo_stroke(cr);
    } else if (hovered) {
      RoundedRect(cr, x, y, x + w, y + h, tabRadius);
      SetColor(cr, colors.text, kHoverAlpha);
      cairo_fill(cr);
    }
    Line line(this->layout("釘選", symbolKeyFont_));
    SetColor(cr, view.pinned ? accentSoft : hovered ? colors.text : colors.muted);
    line.draw(cr, x + (w - line.width) / 2.f, y, h);
  }

  // 3. Close button
  {
    const bool hovered = hover_.kind == PanelHit::kSymbolClose;
    const float x = layout.closeRect.x, y = top + layout.closeRect.y, w = layout.closeRect.w, h = layout.closeRect.h;
    if (hovered) {
      RoundedRect(cr, x, y, x + w, y + h, tabRadius);
      SetColor(cr, colors.text, kHoverAlpha);
      cairo_fill(cr);
    }
    Line line(this->layout("✕", symbolTabFont_));
    SetColor(cr, hovered ? colors.text : colors.muted);
    line.draw(cr, x + (w - line.width) / 2.f, y, h);
  }

  // 4. 4-row ANSI keyboard
  for (const auto& item : layout.keys) {
    const bool isSlot = item.kind == SymbolKeyItem::Kind::kSlot;
    const bool selected = isSlot && item.slot == view.selectedSlot;
    const bool hovered = (isSlot && hover_.kind == PanelHit::kSymbolKey && hover_.index == item.slot) ||
                         (item.kind == SymbolKeyItem::Kind::kTab && hover_.kind == PanelHit::kSymbolActionTab) ||
                         (item.kind == SymbolKeyItem::Kind::kEnter && hover_.kind == PanelHit::kSymbolActionEnter) ||
                         (item.kind == SymbolKeyItem::Kind::kBackspace && hover_.kind == PanelHit::kSymbolClose);
    const std::string& sym = isSlot && item.slot >= 0 && item.slot < kSymbolSlotCount ? view.symbols[item.slot] : std::string();
    const bool emptySlot = isSlot && sym.empty();
    const float x = item.rect.x, y = top + item.rect.y, w = item.rect.w, h = item.rect.h;

    RoundedRect(cr, x + 0.5, y + 0.5, x + w - 0.5, y + h - 0.5, keyRadius);
    if (selected) SetColor(cr, theme_.accent);
    else if (isSlot && !emptySlot) SetColor(cr, keyFillRgb, keyFillAlpha);
    else SetColor(cr, fnKeyFillRgb, fnKeyFillAlpha);
    cairo_fill(cr);
    if (!selected && hovered) {
      RoundedRect(cr, x + 0.5, y + 0.5, x + w - 0.5, y + h - 0.5, keyRadius);
      SetColor(cr, colors.text, kHoverAlpha);
      cairo_fill(cr);
    }
    if (!selected) {
      RoundedRect(cr, x + 0.5, y + 0.5, x + w - 0.5, y + h - 0.5, keyRadius);
      SetColor(cr, colors.line, blurred ? 0.75f : 1.0f);
      cairo_set_line_width(cr, 1.0);
      cairo_stroke(cr);
    }

    if (!item.legend.empty()) {
      Line legend(this->layout(item.legend, symbolKeyFont_));
      if (selected) cairo_set_source_rgba(cr, 1, 1, 1, 0.78);
      else SetColor(cr, colors.muted);
      legend.draw(cr, x + 4.5f, y + 1.5f, 13.0f);
    }

    if (isSlot && !sym.empty()) {
      const float maxW = w - 6.0f;
      PangoLayout* pl = this->layout(sym, symbolGlyphFont_);
      Line line(pl);
      if (line.width > maxW) {
        PangoLayout* smallPl = this->layout(sym, symbolSmallFont_);
        pango_layout_set_width(smallPl, static_cast<int>(maxW * PANGO_SCALE));
        pango_layout_set_ellipsize(smallPl, PANGO_ELLIPSIZE_END);
        Line small(smallPl);
        if (selected) cairo_set_source_rgb(cr, 1, 1, 1);
        else SetColor(cr, colors.text);
        const float symX = x + std::max(3.0f, (w - std::min(small.width, maxW)) / 2.0f + 2.0f);
        small.draw(cr, symX, y + 11.0f, h - 12.0f);
      } else {
        if (selected) cairo_set_source_rgb(cr, 1, 1, 1);
        else SetColor(cr, colors.text);
        const float symX = x + std::max(3.0f, (w - line.width) / 2.0f + 2.0f);
        line.draw(cr, symX, y + 11.0f, h - 12.0f);
      }
    }
  }
}

void Panel::follow(fcitx::InputContext& ic, const fcitx::Rect& anchor) {
  if (!ok()) return;
  use(ic);
  if (badge_ && badge_->mapped) {
    placeBadge(screen_->caret(ic, anchor));
    paintBadge();
  }
  if (&ic == owner_ && content_ && panel_->mapped) show(ic, givenContent(), anchor);
}

// MARK: Badge

void Panel::showBadge(fcitx::InputContext& ic, const std::string& label, const fcitx::Rect& anchor) {
  // A hidden Wayland popup still follows text-input focus changes. Give each
  // mode flash its own surface so stale popup placements cannot show its pixels.
  if (badge_ && screen_->compositorPlaces()) {
    unmapBadge();
    badge_.reset();
  }
  badgeLabel_ = label;
  dictation_.reset();
  dictationLeaving_ = false;
  openBadge(ic, anchor);
}

void Panel::showDictation(fcitx::InputContext& ic, const DictationView& view, const fcitx::Rect& anchor) {
  if (view.state == DictationView::kHidden) {
    if (!dictation_ || dictationLeaving_) return;
    if (!badge_ || !badge_->mapped) return hideBadge();
    dictationLeaving_ = true;  // fades out as the badge does, as it last showed
    badgeStart_ = NowMs() - kBadgeFadeInMs - kBadgeHoldMs;
    startTimer(badgeTimer_, &Panel::tickBadge);
    return;
  }
  bool showing = dictation_ && !dictationLeaving_ && badge_ && badge_->mapped;
  bool resized = !showing || dictation_->label != view.label || dictation_->state != view.state;
  if (view.state == DictationView::kTranscribing && (!showing || dictation_->state != view.state)) breathStart_ = NowMs();
  dictation_ = view;
  dictationLeaving_ = false;
  if (!showing) return openBadge(ic, anchor);
  if (resized) placeBadge(badgeCaret_);
  paintBadge();
  if (view.state == DictationView::kTranscribing) startTimer(badgeTimer_, &Panel::tickBadge);  // to breathe
  screen_->sync();
}

void Panel::openBadge(fcitx::InputContext& ic, const fcitx::Rect& anchor) {
  if (!ok()) return;
  use(ic);
  scale_ = screen_->scale();
  light_ = light();
  if (!badge_) {
    badge_ = screen_->createWindow([this] { paintBadge(); },
                                   [this] {
                                     if (!badge_->mapped) return;
                                     placeBadge(badgeCaret_);
                                     paintBadge();
                                   });
  }
  badge_->needsCaret = !dictation_;  // dictation shows wherever it can, as it records
  placeBadge(screen_->caret(ic, anchor));
  badgeStart_ = NowMs();
  // Without a compositor a window cannot fade or round its corners: it shows square at full strength.
  badgeFades_ = screen_->composited() && !ReducesMotion();
  badgeAlpha_ = badgeFades_ ? 0 : 1;
  badge_->setBlur(blurs());  // the same appearance as the panel
  badge_->map(ic);
  paintBadge();
  startTimer(badgeTimer_, &Panel::tickBadge);
  screen_->sync();
}

// Under the caret, above it at the screen's end, beside the panel when they overlap.
float Panel::badgeContentWidth() const {
  if (!dictation_) return ModeGlyphOf(badgeLabel_) ? 0 : width(badgeLabel_, badgeFont_);  // a mode's glyph fits the square
  return DictationWidth(!dictation_->bars.empty(), dictation_->label.empty() ? 0 : width(dictation_->label, badgeFont_));
}

void Panel::placeBadge(const fcitx::Rect& caret) {
  badgeCaret_ = caret;
  int width = static_cast<int>(std::ceil(std::max(kBadgeSide, badgeContentWidth() + 2 * kBadgePadding) * scale_));
  int height = static_cast<int>(std::ceil(kBadgeSide * scale_));
  int gap = static_cast<int>(std::lround(kGapToText * scale_));
  int x = caret.left(), y = caret.bottom() + gap;
  if (badge_->above() || y + height > screen_->height()) y = caret.top() - gap - height;
  badge_->place({x, y, width, height});
  avoidPanel();
}

// Both hang from the caret, so their tops already line up: the badge moves to
// the panel's right, or its left when the screen ends; then the same for 直式's proof window.
void Panel::avoidPanel() {
  if (!badge_ || !panel_ || !panel_->mapped) return;
  auto avoid = [this](const Frame& p) {
    const Frame& b = badge_->frame;
    bool overlap = b.x < p.x + p.width && p.x < b.x + b.width && b.y < p.y + p.height && p.y < b.y + b.height;
    if (!overlap) return;
    int gap = static_cast<int>(std::lround(kGapToText * scale_));
    int x = p.x + p.width + gap;
    if (x + b.width > screen_->width()) x = p.x - gap - b.width;
    badge_->place({x, b.y, b.width, b.height});
  };
  const auto& target = resize_.target;
  avoid({target.x, target.y, target.width, target.height});
  if (proofContent_) avoid(panel_->proofFrame);
}

void Panel::hideBadge() {
  dictation_.reset();
  dictationLeaving_ = false;
  unmapBadge();
}

void Panel::unmapBadge() {
  if (!badge_) return;
  if (badgeTimer_) badgeTimer_->setEnabled(false);
  badge_->unmap();
}

// 120ms in, 800ms held, 250ms out; dictation stays in until it is hidden, breathing while it transcribes.
bool Panel::tickBadge() {
  if (!badge_->mapped) return false;
  float elapsed = static_cast<float>(NowMs() - badgeStart_);
  if (dictation_ && !dictationLeaving_) {
    badgeAlpha_ = badgeFades_ ? std::min(1.f, elapsed / kBadgeFadeInMs) : 1;
    paintBadge();
    return badgeAlpha_ < 1 || breathes();
  }
  if (elapsed >= kBadgeFadeInMs + kBadgeHoldMs + kBadgeFadeOutMs) {
    hideBadge();
    return false;
  }
  if (!badgeFades_) return true;
  badgeAlpha_ = elapsed < kBadgeFadeInMs                 ? elapsed / kBadgeFadeInMs
                : elapsed < kBadgeFadeInMs + kBadgeHoldMs ? 1
                                                          : 1 - (elapsed - kBadgeFadeInMs - kBadgeHoldMs) / kBadgeFadeOutMs;
  paintBadge();
  return true;
}

void Panel::paintBadge() {
  if (!badge_ || !badge_->mapped) return;
  cairo_t* cr = badge_->beginPaint();
  if (!cr) return;
  cairo_push_group(cr);
  setFontOptions(badge_->blurred);
  pango_cairo_update_context(cr, context_);
  cairo_scale(cr, scale_, scale_);
  float width = badge_->frame.width / scale_;
  const Palette& colors = PaletteOf(light_);
  WindowOutline(cr, width, kBadgeSide, badgeFades_, 0.5);
  SetColor(cr, colors.background, badge_->blurred ? kBadgeTint : 1);
  cairo_fill_preserve(cr);
  cairo_set_source_rgba(cr, 0, 0, 0, colors.edge);
  cairo_stroke(cr);
  SetColor(cr, colors.text);
  if (dictation_) {
    float x = (width - badgeContentWidth()) / 2;
    for (float bar : dictation_->bars) {
      float height = kBarMin + (kBarMax - kBarMin) * bar;
      RoundedRect(cr, x, (kBadgeSide - height) / 2, x + kBarWidth, (kBadgeSide + height) / 2, kBarWidth / 2);
      cairo_fill(cr);
      x += kBarWidth + kBarGap;
    }
    if (!dictation_->bars.empty()) x += kBarLabelGap - kBarGap;
    if (breathes()) SetColor(cr, colors.text, BreathAlpha(static_cast<float>(NowMs() - breathStart_)));
    if (!dictation_->label.empty()) Line(layout(dictation_->label, badgeFont_)).draw(cr, x, 0, kBadgeSide);
  } else if (std::optional<ModeGlyph> mode = ModeGlyphOf(badgeLabel_)) {
    // As the Windows badge: the fill knocks the glyph out so the backdrop shows through it; past the fill
    // the glyph is in the theme color.
    PangoFontDescription* font = (mode->glyph == "A" || mode->glyph == "a") ? badgeGlyphAsciiFont_ : badgeGlyphHanFont_;
    Line glyph(layout(mode->glyph, font));
    // Centered by its ink, as on macOS: the line box leaves room above for ascenders, so a would sit low.
    PangoRectangle ink;
    pango_layout_get_extents(glyph.layout, &ink, nullptr);
    float x = (width - static_cast<float>(2 * ink.x + ink.width) / PANGO_SCALE) / 2;
    float y = (kBadgeSide - static_cast<float>(2 * ink.y + ink.height) / PANGO_SCALE) / 2;
    float split = width * mode->fill;
    // 切換提示色: its own choice, the theme's, or the text color.
    int choice = settings_.get(Setting::kBadgeColor);
    uint32_t system = accentColor_.value_or(kNoColor);
    Theme theme = choice == kFollowTheme ? ThemeOf(settings_.get(Setting::kThemeColor), system, settings_.get(Setting::kCustomThemeColor))
                                         : ThemeOf(choice, system, settings_.get(Setting::kCustomBadgeColor));
    uint32_t accent = choice == kMonochrome ? colors.text : light_ ? theme.lightAccentSoft : theme.accentSoft;
    cairo_save(cr);
    WindowOutline(cr, width, kBadgeSide, badgeFades_, 0.5);
    cairo_clip(cr);
    cairo_push_group(cr);
    SetColor(cr, accent);
    cairo_rectangle(cr, 0, 0, split, kBadgeSide);
    cairo_fill(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_DEST_OUT);
    glyph.draw(cr, x, y);
    cairo_pop_group_to_source(cr);
    cairo_paint(cr);
    cairo_rectangle(cr, split, 0, width - split, kBadgeSide);
    cairo_clip(cr);
    SetColor(cr, accent);
    glyph.draw(cr, x, y);
    cairo_restore(cr);
  } else {
    Line line(layout(badgeLabel_, badgeFont_));
    line.draw(cr, (width - line.width) / 2, 0, kBadgeSide);
  }
  cairo_pop_group_to_source(cr);
  PaintGroup(cr, badge_->setOpacity(badgeAlpha_) ? 1 : badgeAlpha_);
  badge_->endPaint(cr);
}

}  // namespace ProjectKey

namespace ProjectKey {

namespace {

// The macOS keyboard's colors (OnScreenKeyboardPanel.mm CurrentPalette): a color and its alpha.
struct Tint {
  uint32_t rgb;
  float alpha = 1;
};
struct KeyboardPalette {
  Tint background, surface, key, keyHover, keyFunction, keyFunctionHover, keyTone, keyEdge, keyLip;
  Tint text, muted, subLabel, rule, edge, accent, soft;
};

KeyboardPalette KeyboardPaletteOf(bool light, const Theme& theme) {
  namespace Osk = OskMetrics;
  if (light) {
    return {{Osk::Light::kBackground}, {Osk::Light::kSurface}, {Osk::Light::kKey}, {Osk::Light::kKeyHover},
            {Osk::Light::kKeyFn}, {Osk::Light::kKeyFnHover}, {Osk::Light::kKeyTone}, {0x000000, 0.06f},
            {0x000000, 0.16f}, {Light::kText}, {Light::kMuted}, {Osk::Light::kSubLabel}, {Light::kLine},
            {0x000000, 0.12f}, {theme.accent}, {theme.lightAccentSoft}};
  }
  return {{kBackground}, {Osk::Dark::kSurface}, {Osk::Dark::kKey}, {Osk::Dark::kKeyHover}, {Osk::Dark::kKeyFn},
          {Osk::Dark::kKeyFnHover}, {Osk::Dark::kKeyTone}, {0xffffff, 0.07f}, {0x000000, 0.38f}, {kText}, {kMuted},
          {Osk::Dark::kSubLabel}, {kLine}, {0xffffff, 0.08f}, {theme.accent}, {theme.accentSoft}};
}

void SetTint(cairo_t* cr, Tint tint) { SetColor(cr, tint.rgb, tint.alpha); }

void FillRounded(cairo_t* cr, float x, float y, float w, float h, float radius, Tint tint) {
  RoundedRect(cr, x, y, x + w, y + h, radius);
  SetTint(cr, tint);
  cairo_fill(cr);
}

// The macOS panel's fonts: PingFang TC for regular text, the system font for heavier and the
// monospaced one for numbers and key hints.
enum class Face { kText, kMono };

struct KeyboardText {
  PangoLayout* layout;
  float width, height;
  KeyboardText(PangoContext* context, const std::string& text, float size, PangoWeight weight, Face face) {
    PangoFontDescription* font = Font(face == Face::kMono ? kMonoFont : kTextFont, size, weight);
    layout = pango_layout_new(context);
    pango_layout_set_font_description(layout, font);
    pango_layout_set_text(layout, text.data(), static_cast<int>(text.size()));
    pango_font_description_free(font);
    PangoRectangle logical;
    pango_layout_get_extents(layout, nullptr, &logical);
    width = static_cast<float>(logical.width) / PANGO_SCALE;
    height = static_cast<float>(logical.height) / PANGO_SCALE;
  }
  ~KeyboardText() { g_object_unref(layout); }
  KeyboardText(const KeyboardText&) = delete;
  KeyboardText& operator=(const KeyboardText&) = delete;
  void draw(cairo_t* cr, float x, float y, Tint tint) const {
    SetTint(cr, tint);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
  }
  void drawCentered(cairo_t* cr, const DesktopKeyboard::Item& item, Tint tint, float dy = 0) const {
    draw(cr, item.x + (item.w - width) / 2, item.y + (item.h - height) / 2 + dy, tint);
  }
};

void DrawKeyboardButton(cairo_t* cr, PangoContext* context, const KeyboardPalette& p, const DesktopKeyboard& keys,
                        const DesktopKeyboard::Item& item, bool hovered) {
  using Hit = DesktopKeyboard::Hit;
  if (hovered) FillRounded(cr, item.x, item.y, item.w, item.h, 5, p.keyHover);
  Tint color = hovered ? p.text : p.muted;
  std::string label = "✕";
  if (item.kind == Hit::kLayoutSwitch) label = DesktopKeyboard::MetaFor(keys.page).switchLabel;
  if (item.kind == Hit::kPin) {
    label = keys.pinned ? "釘選" : "浮動";
    if (keys.pinned && !hovered) color = p.soft;
  }
  KeyboardText(context, label, 11.5f, PANGO_WEIGHT_MEDIUM, Face::kText).drawCentered(cr, item, color);
}

void DrawKeyboardChevron(cairo_t* cr, const KeyboardPalette& p, const DesktopKeyboard& keys, const DesktopKeyboard::Item& item,
                         bool hovered) {
  if (hovered) FillRounded(cr, item.x, item.y, item.w, item.h, 7, p.keyHover);
  float cx = item.x + item.w / 2, cy = item.y + item.h / 2, turn = keys.content->expanded ? -2 : 2;
  cairo_move_to(cr, cx - 4, cy - turn);
  cairo_line_to(cr, cx, cy + turn);
  cairo_line_to(cr, cx + 4, cy - turn);
  cairo_set_line_width(cr, 1.6);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  SetTint(cr, hovered ? p.text : p.muted);
  cairo_stroke(cr);
}

void DrawKeyboardCandidate(cairo_t* cr, PangoContext* context, const KeyboardPalette& p, const DesktopKeyboard& keys,
                           const DesktopKeyboard::Item& item, bool hovered) {
  const PanelContent& content = *keys.content;
  const bool selected = (item.row == content.selectedRow && item.index == content.selection) ||
                        (content.selectedRow < 0 && item.row == 0 && item.index == content.selection);
  const bool inDrawer = item.y >= keys.candidateTop() + OskMetrics::kCandRowHeight - 1;
  std::optional<Tint> fill;
  if (selected) fill = content.excluding ? Tint{kDanger} : p.accent;
  else if (hovered) fill = p.keyHover;
  else if (inDrawer) fill = p.key;
  if (fill) FillRounded(cr, item.x, item.y, item.w, item.h, DesktopKeyboard::kCandidateRadius, *fill);
  Tint color = selected ? Tint{0xffffff} : p.text;
  if (inDrawer) {
    KeyboardText(context, item.text, 17, PANGO_WEIGHT_NORMAL, Face::kText).drawCentered(cr, item, color);
    return;
  }
  KeyboardText number(context, std::to_string(item.index + 1), DesktopKeyboard::kCandidateNumberSize, PANGO_WEIGHT_MEDIUM, Face::kMono);
  KeyboardText word(context, item.text, DesktopKeyboard::kCandidateSize, PANGO_WEIGHT_NORMAL, Face::kText);
  float x = item.x + DesktopKeyboard::kCandidatePadX, middle = item.y + item.h / 2;
  number.draw(cr, x, middle - number.height / 2 + 1.5f, selected ? Tint{0xffffff, 0.74f} : p.muted);
  word.draw(cr, x + number.width + 5, middle - word.height / 2, color);
}

void DrawKeyboardKey(cairo_t* cr, PangoContext* context, const KeyboardPalette& p, const DesktopKeyboard& keys,
                     const DesktopKeyboard::Item& item, bool hovered) {
  const OskKey& key = item.key;
  const bool primary = key.action == OskKeyAction::kReturn && keys.composing();
  const bool space = key.action == OskKeyAction::kSpace;
  const bool comma = key.input == "，" || key.input == ",";
  FillRounded(cr, item.x, item.y + 1.5f, item.w, item.h, OskMetrics::kKeyRadius, p.keyLip);
  Tint fill = p.key;
  if (primary) fill = hovered ? Tint{Mix(p.accent.rgb, 0xffffff, 0.10f)} : p.accent;
  else if (hovered) fill = key.isFunction ? p.keyFunctionHover : p.keyHover;
  else if (key.isTone) fill = p.keyTone;
  else if (key.isFunction) fill = p.keyFunction;
  FillRounded(cr, item.x, item.y, item.w, item.h, OskMetrics::kKeyRadius, fill);
  RoundedRect(cr, item.x + 0.5, item.y + 0.5, item.x + item.w - 0.5, item.y + item.h - 0.5, OskMetrics::kKeyRadius - 0.5);
  SetTint(cr, p.keyEdge);
  cairo_set_line_width(cr, 1);
  cairo_stroke(cr);
  float size = 17, dy = 0;
  PangoWeight weight = PANGO_WEIGHT_MEDIUM;
  Tint color = p.text;
  if (primary) {
    size = 13.5f;
    weight = PANGO_WEIGHT_SEMIBOLD;
    color = {0xffffff};
  } else if (key.isTone) {
    size = 21;
    dy = 3;
  } else if (space) {
    size = 13;
    weight = PANGO_WEIGHT_NORMAL;
    color = p.muted;
  } else if (comma) {
    size = 18;
  } else if (key.isFunction) {
    size = 13;
  }
  KeyboardText(context, key.label, size, weight, Face::kText).drawCentered(cr, item, color, dy);
  if (!key.subLabel.empty()) {
    KeyboardText sub(context, key.subLabel, 9.5f, PANGO_WEIGHT_MEDIUM, Face::kMono);
    sub.draw(cr, item.x + item.w - sub.width - 5, item.y + item.h - sub.height - 2, p.subLabel);
  }
}

void DrawKeyboardItem(cairo_t* cr, PangoContext* context, const KeyboardPalette& p, const DesktopKeyboard& keys,
                      const DesktopKeyboard::Item& item, bool hovered) {
  using Hit = DesktopKeyboard::Hit;
  switch (item.kind) {
    case Hit::kLayoutSwitch:
    case Hit::kPin:
    case Hit::kClose: return DrawKeyboardButton(cr, context, p, keys, item, hovered);
    case Hit::kExpand: return DrawKeyboardChevron(cr, p, keys, item, hovered);
    case Hit::kCandidate: return DrawKeyboardCandidate(cr, context, p, keys, item, hovered);
    case Hit::kPunctuation:
      if (hovered) FillRounded(cr, item.x, item.y, item.w, item.h, 7, p.keyHover);
      KeyboardText(context, item.text, 16, PANGO_WEIGHT_NORMAL, Face::kText).drawCentered(cr, item, p.text);
      return;
    case Hit::kKey: return DrawKeyboardKey(cr, context, p, keys, item, hovered);
    case Hit::kDrag:
    case Hit::kNone: return;
  }
}

}  // namespace

void Panel::showKeyboard(fcitx::InputContext& ic, std::optional<bool> romanized) {
  auto* screen = screenFor(ic);
  if (!screen) return;
  if (keyboardScreen_ != screen) {
    hideKeyboard();
    keyboardScreen_ = screen;
    keyboard_ = screen->createWindow([this] { paintKeyboard(); }, [] {});
    if (!keyboard_) {
      keyboardScreen_ = nullptr;
      return;
    }
    keyboard_->clicked = [this](int x, int y) {
      DesktopKeyboard::Click click = keys_.click(x / keyboardScale_, y / keyboardScale_);
      relayoutKeyboard();
      using Hit = DesktopKeyboard::Hit;
      bool forwarded = click.tap || click.kind == Hit::kCandidate || click.kind == Hit::kExpand || click.kind == Hit::kClose;
      if (forwarded && keyboardClicked) keyboardClicked(click);
    };
    keyboard_->moved = [this](int x, int y) {
      int hovered = x < 0 ? -1 : keys_.itemAt(x / keyboardScale_, y / keyboardScale_);
      if (hovered == keys_.hovered) return;
      keys_.hovered = hovered;
      paintKeyboard();
    };
    keyboard_->needsCaret = false;
  }
  if (romanized) keys_.open(*romanized);
  keyboardScale_ = screen->scale();
  light_ = light();
  theme_ = ThemeOf(settings_.get(Setting::kThemeColor), accentColor_.value_or(kNoColor), settings_.get(Setting::kCustomThemeColor));
  relayoutKeyboard();
  int width = static_cast<int>(std::ceil(OskMetrics::kPanelWidth * keyboardScale_));
  int height = static_cast<int>(std::ceil(keys_.height() * keyboardScale_));
  int x = screen->compositorPlaces() ? 0 : std::max(0, (screen->width() - width) / 2);
  int y = screen->compositorPlaces() ? 160 : std::max(0, screen->height() - height - static_cast<int>(48 * keyboardScale_));
  keyboard_->place({x, y, width, height});
  keyboard_->map(ic);
  paintKeyboard();
}

void Panel::hideKeyboard() {
  if (keyboard_) keyboard_->unmap();
  keys_.content.reset();
}

void Panel::setKeyboardContent(const std::optional<PanelContent>& content) {
  if (!keyboardShown() || keys_.content == content) return;
  keys_.content = content;
  relayoutKeyboard();
}

void Panel::relayoutKeyboard() {
  if (!keyboard_) return;
  keys_.layout([this](const std::string& text, float size, bool mono) {
    return KeyboardText(context_, text, size, mono ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL, mono ? Face::kMono : Face::kText).width;
  });
  keys_.hovered = -1;
  int height = static_cast<int>(std::ceil(keys_.height() * keyboardScale_));
  if (keyboard_->mapped && height != keyboard_->frame.height) {
    Frame frame = keyboard_->frame;
    if (!keyboardScreen_->compositorPlaces()) frame.y = std::max(0, frame.y + frame.height - height);  // the bottom stays
    frame.height = height;
    keyboard_->place(frame);
  }
  paintKeyboard();
}

void Panel::paintKeyboard() {
  if (!keyboard_ || !keyboard_->mapped) return;
  cairo_t* cr = keyboard_->beginPaint();
  if (!cr) return;
  using namespace OskMetrics;
  const KeyboardPalette p = KeyboardPaletteOf(light_, theme_);
  const bool composing = keys_.composing();
  setFontOptions(false);
  pango_cairo_update_context(cr, context_);
  cairo_save(cr);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_rgba(cr, 0, 0, 0, 0);
  cairo_paint(cr);
  cairo_restore(cr);
  cairo_save(cr);
  cairo_scale(cr, keyboardScale_, keyboardScale_);
  const float width = kPanelWidth, height = keys_.height();
  const float radius = keyboardScreen_->composited() ? kCornerRadius : 0;

  RoundedRect(cr, 0, 0, width, height, radius);
  cairo_clip(cr);
  SetTint(cr, p.background);
  cairo_paint(cr);
  const float candidateTop = keys_.candidateTop();
  SetTint(cr, p.surface);
  cairo_rectangle(cr, 0, candidateTop + kCandRowHeight, width, height - candidateTop - kCandRowHeight);
  cairo_fill(cr);

  auto rule = [&](float y) {
    SetTint(cr, p.rule);
    cairo_rectangle(cr, 0, y - 1, width, 1);
    cairo_fill(cr);
  };
  drawKeyboardChrome(cr);
  rule(kChromeHeight);
  if (composing) {
    drawKeyboardProof(cr);
    rule(kChromeHeight + kProofHeight);
  } else {
    KeyboardText hint(context_, "滑鼠點擊開始輸入", 11.5f, PANGO_WEIGHT_NORMAL, Face::kText);
    hint.draw(cr, width - 12 - hint.width, candidateTop + (kCandRowHeight - hint.height) / 2, p.muted);
  }
  rule(candidateTop + kCandRowHeight);
  if (float drawer = keys_.drawerHeight()) rule(candidateTop + kCandRowHeight + drawer);

  for (int i = 0; i < static_cast<int>(keys_.items.size()); i++) DrawKeyboardItem(cr, context_, p, keys_, keys_.items[i], i == keys_.hovered);

  cairo_reset_clip(cr);
  RoundedRect(cr, 0.5, 0.5, width - 0.5, height - 0.5, std::max(0.0f, radius - 0.5f));
  SetTint(cr, p.edge);
  cairo_set_line_width(cr, 1);
  cairo_stroke(cr);
  cairo_restore(cr);
  keyboard_->endPaint(cr);
}

void Panel::drawKeyboardChrome(cairo_t* cr) {
  using namespace OskMetrics;
  const KeyboardPalette p = KeyboardPaletteOf(light_, theme_);
  const DesktopKeyboard::PageMeta meta = DesktopKeyboard::MetaFor(keys_.page);
  DesktopKeyboard::Item badge{DesktopKeyboard::Hit::kNone, 12, (kChromeHeight - 18) / 2, 18, 18};
  FillRounded(cr, badge.x, badge.y, badge.w, badge.h, 5, p.accent);
  KeyboardText(context_, meta.badge, 11, PANGO_WEIGHT_SEMIBOLD, Face::kText).drawCentered(cr, badge, {0xffffff});
  KeyboardText title(context_, meta.title, 11.5f, PANGO_WEIGHT_NORMAL, Face::kText);
  title.draw(cr, badge.x + badge.w + 7, (kChromeHeight - title.height) / 2, p.muted);
}

void Panel::drawKeyboardProof(cairo_t* cr) {
  using namespace OskMetrics;
  const KeyboardPalette p = KeyboardPaletteOf(light_, theme_);
  const PanelContent& content = *keys_.content;
  const float top = kChromeHeight;
  float x = DesktopKeyboard::kProofPadX;
  for (size_t i = 0; i < content.segments.size(); i++) {
    const bool active = static_cast<int>(i) == content.activeSegment;
    const bool doubtful = i < content.doubtful.size() && content.doubtful[i];
    KeyboardText segment(context_, content.segments[i], 13.5f, PANGO_WEIGHT_NORMAL, Face::kText);
    float y = top + (kProofHeight - segment.height) / 2;
    segment.draw(cr, x, y, active ? p.soft : p.text);
    if (active || doubtful) {
      SetTint(cr, {p.soft.rgb, active ? 1 : 0.7f});
      cairo_rectangle(cr, x + 1, y + segment.height + 2, std::max(segment.width - 2, 2.0f), 2);
      cairo_fill(cr);
    }
    x += segment.width;
  }
  if (!content.pendingReading.empty()) {
    KeyboardText reading(context_, content.pendingReading, 12, PANGO_WEIGHT_MEDIUM, Face::kText);
    if (x > DesktopKeyboard::kProofPadX) x += 8;
    DesktopKeyboard::Item pill{DesktopKeyboard::Hit::kNone, x, top + (kProofHeight - (reading.height + 4)) / 2, reading.width + 12, reading.height + 4};
    FillRounded(cr, pill.x, pill.y, pill.w, pill.h, 4, p.surface);
    reading.drawCentered(cr, pill, p.soft);
  }
  KeyboardText hint(context_, "點字選詞 · ⏎ 送出", 11, PANGO_WEIGHT_NORMAL, Face::kText);
  hint.draw(cr, kPanelWidth - DesktopKeyboard::kProofPadX - hint.width, top + (kProofHeight - hint.height) / 2, p.muted);
}

}  // namespace ProjectKey
