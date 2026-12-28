// Project Key's settings window for GNOME and other GTK desktops (libadwaita):
// the rows in Rows.h as GNOME preference rows, applied as they change, as on
// macOS and Windows. Like the Qt window (Qt.cpp), it reads and writes the
// addon's config through Fcitx5's controller on D-Bus. libadwaita follows the
// desktop's light or dark style by itself.
#include <algorithm>
#include <cmath>
#include <cstring>

#include "Diagnostics.h"
#include "Gtk.h"
#include "common/SymbolKeyboard.h"
#ifdef PROJECTKEY_ADVANCED_MODEL
#include "speech/Microphone.h"
#endif

namespace {

void ToggleChanged(GtkWidget* toggle, GParamSpec*, gpointer key) {
  gboolean on;
  g_object_get(toggle, "active", &on, nullptr);
  bool refused = TurnsOffLastLanguage(static_cast<const char*>(key), on ? "True" : "False", ConfigText);
  if (!refused && WriteConfig(static_cast<const char*>(key), on ? "True" : "False")) return;
  g_signal_handlers_block_by_func(toggle, reinterpret_cast<gpointer>(ToggleChanged), key);
  g_object_set(toggle, "active", !on, nullptr);
  g_signal_handlers_unblock_by_func(toggle, reinterpret_cast<gpointer>(ToggleChanged), key);
  if (!refused) Unsaved(GTK_WIDGET(toggle));
}

// Whether a drop-down or combo row shows the index last saved, its "saved" data: translating its names
// (TranslateWidgets) notifies of the selection too, with nothing to save.
bool ShowsSaved(gpointer choice, guint index) {
  return index == GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(choice), "saved"));
}

void ChoiceChanged(AdwComboRow* combo, GParamSpec*, gpointer data) {
  const Row* row = static_cast<const Row*>(data);
  guint index = adw_combo_row_get_selected(combo);
  if (index >= row->values.size() || ShowsSaved(combo, index)) return;
  bool refused = TurnsOffLastLanguage(row->key, row->values[index], ConfigText);
  if (!refused && WriteConfig(row->key, row->values[index])) {
    g_object_set_data(G_OBJECT(combo), "saved", GUINT_TO_POINTER(index));
    return;
  }
  g_signal_handlers_block_by_func(combo, reinterpret_cast<gpointer>(ChoiceChanged), data);
  adw_combo_row_set_selected(combo, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(combo), "saved")));
  g_signal_handlers_unblock_by_func(combo, reinterpret_cast<gpointer>(ChoiceChanged), data);
  if (!refused) Unsaved(GTK_WIDGET(combo));
}

void LayoutChanged(GtkDropDown* layout, GParamSpec*, gpointer data);

// 自訂選字鍵: saved once they can pick; until then the row says what is wrong.
void SelectionKeysChanged(GtkEditable* entry, AdwActionRow* row) {
  std::string keys = gtk_editable_get_text(entry), error = keys.empty() ? "" : SelectionKeysError(keys);
  adw_action_row_set_subtitle(row, error.c_str());
  if (error.empty()) gtk_widget_remove_css_class(GTK_WIDGET(entry), "error");
  else gtk_widget_add_css_class(GTK_WIDGET(entry), "error");
  if (!keys.empty() && error.empty() && !WriteConfig(kCustomSelectionKeys, keys.c_str())) Unsaved(GTK_WIDGET(row));
}

// A window's rows that RowEnabled may grey out, looked at again after every change.
struct Gated {
  std::vector<std::pair<const Row*, GtkWidget*>> rows;
};

void RefreshEnabled(Gated* gated) {
  std::map<std::string, std::string> config = ReadConfig();
  if (config.empty()) return;  // Fcitx5 gone: the groups are greyed already
  auto value = [&config](const std::string& key) {
    auto found = config.find(key);
    return found == config.end() ? std::string() : found->second;
  };
  for (const auto& [row, widget] : gated->rows) {
    gtk_widget_set_sensitive(widget, RowEnabled(*row, value));
    if (row->kind == Row::kToggle || row->kind == Row::kChoice || row->kind == Row::kWidthMarks || row->kind == Row::kEditSymbolKeyboard) gtk_widget_set_visible(widget, ShowRow(*row, value));
    if (row->kind == Row::kWidthMarks)
      gtk_widget_set_visible(GTK_WIDGET(g_object_get_data(G_OBJECT(widget), "control-note")), value("ControlPunctuation") == "Ctrl");
    if (row->kind == Row::kToggle && row->key && strcmp(row->key, "ZhuyinToEnglish") == 0) {
      if (const char* detail = RowDetail(*row, value)) {
        g_object_set_data_full(G_OBJECT(widget), "source-subtitle", g_strdup(detail), g_free);
        adw_action_row_set_subtitle(ADW_ACTION_ROW(widget), Interface::Tr(detail));
      }
    }
  }
  if (!gated->rows.empty()) RefreshSearch(gated->rows.front().second);
}

}  // namespace

void ShowSettings(GtkWidget* widget) {
  adw_navigation_view_pop_to_tag(ADW_NAVIGATION_VIEW(gtk_widget_get_ancestor(widget, ADW_TYPE_NAVIGATION_VIEW)), "settings");
}

// After a download or removal on widget's row: its window's rows again, as some show only with both speech models (ShowRow).
void RefreshEnabledAround(GtkWidget* widget) {
  for (; widget; widget = gtk_widget_get_parent(widget)) {
    if (auto* gated = static_cast<Gated*>(g_object_get_data(G_OBJECT(widget), "gated"))) return RefreshEnabled(gated);
  }
}

namespace {

// A kInputMethod's layout row, with the method's layouts and the given one selected, both saved;
// hidden when the method has only one.
void ShowLayouts(GtkDropDown* method, guint chosen, guint selected, const Row* row) {
  const InputMethod& shown = row->methods->at(chosen);
  auto* layout = GTK_DROP_DOWN(g_object_get_data(G_OBJECT(method), "layout"));
  std::vector<const char*> names = shown.shown.empty() ? shown.values : shown.shown;
  names.push_back(nullptr);
  GtkStringList* model = gtk_string_list_new(names.data());
  g_signal_handlers_block_by_func(layout, reinterpret_cast<gpointer>(LayoutChanged), const_cast<Row*>(row));
  gtk_drop_down_set_model(layout, G_LIST_MODEL(model));
  gtk_drop_down_set_selected(layout, selected);
  g_signal_handlers_unblock_by_func(layout, reinterpret_cast<gpointer>(LayoutChanged), const_cast<Row*>(row));
  g_object_unref(model);
  gtk_accessible_update_property(GTK_ACCESSIBLE(layout), GTK_ACCESSIBLE_PROPERTY_LABEL, shown.layoutsTitle, -1);
  gtk_widget_set_visible(GTK_WIDGET(layout), shown.values.size() > 1);
  g_object_set_data(G_OBJECT(method), "saved", GUINT_TO_POINTER(chosen));
  g_object_set_data(G_OBJECT(layout), "saved", GUINT_TO_POINTER(selected));
}

// Another method saves its first layout.
void MethodChanged(GtkDropDown* method, GParamSpec*, gpointer data) {
  const Row* row = static_cast<const Row*>(data);
  guint chosen = gtk_drop_down_get_selected(method);
  if (chosen >= row->methods->size() || ShowsSaved(method, chosen)) return;
  if (WriteConfig(row->key, row->methods->at(chosen).values.front())) return ShowLayouts(method, chosen, 0, row);
  g_signal_handlers_block_by_func(method, reinterpret_cast<gpointer>(MethodChanged), data);
  gtk_drop_down_set_selected(method, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(method), "saved")));
  g_signal_handlers_unblock_by_func(method, reinterpret_cast<gpointer>(MethodChanged), data);
  Unsaved(GTK_WIDGET(method));
}

void LayoutChanged(GtkDropDown* layout, GParamSpec*, gpointer data) {
  const Row* row = static_cast<const Row*>(data);
  auto* method = GTK_DROP_DOWN(g_object_get_data(G_OBJECT(layout), "method"));
  const std::vector<const char*>& values = row->methods->at(gtk_drop_down_get_selected(method)).values;
  guint selected = gtk_drop_down_get_selected(layout);
  if (selected >= values.size() || ShowsSaved(layout, selected)) return;
  if (WriteConfig(row->key, values[selected])) {
    g_object_set_data(G_OBJECT(layout), "saved", GUINT_TO_POINTER(selected));
    return;
  }
  g_signal_handlers_block_by_func(layout, reinterpret_cast<gpointer>(LayoutChanged), data);
  gtk_drop_down_set_selected(layout, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(layout), "saved")));
  g_signal_handlers_unblock_by_func(layout, reinterpret_cast<gpointer>(LayoutChanged), data);
  Unsaved(GTK_WIDGET(layout));
}

// A key pressed or released while a kKey or kShortcut row records: the first that the row takes
// (RecordedKey) becomes its key; Escape gives up.
gboolean RecordedKeyEvent(GtkEventControllerKey* keys, guint keyval, GdkModifierType state, bool released, const Row* row) {
  auto* button = GTK_BUTTON(g_object_get_data(G_OBJECT(keys), "button"));
  std::string recorded;
  if (keyval != GDK_KEY_Escape) {
    const char* name = gdk_keyval_name(keyval);
    bool modifier = (keyval >= GDK_KEY_Shift_L && keyval <= GDK_KEY_Hyper_R) || keyval == GDK_KEY_ISO_Level3_Shift;
    recorded = RecordedKey(row->kind == Row::kShortcut, name ? name : "", modifier, released, gdk_keyval_to_unicode(keyval) != 0,
                           state & GDK_CONTROL_MASK, state & GDK_ALT_MASK, state & GDK_SUPER_MASK, state & GDK_SHIFT_MASK);
    if (recorded.empty()) {
      // The state is from before the event, so a modifier pressed or released is counted here.
      auto holds = [&](GdkModifierType mask, std::initializer_list<guint> keys) {
        bool own = std::find(keys.begin(), keys.end(), keyval) != keys.end();
        return own ? !released : (state & mask) != 0;
      };
      gtk_button_set_label(button, RecordingLabel(holds(GDK_CONTROL_MASK, {GDK_KEY_Control_L, GDK_KEY_Control_R}),
                                                  holds(GDK_ALT_MASK, {GDK_KEY_Alt_L, GDK_KEY_Alt_R, GDK_KEY_Meta_L, GDK_KEY_Meta_R}),
                                                  holds(GDK_SUPER_MASK, {GDK_KEY_Super_L, GDK_KEY_Super_R}),
                                                  holds(GDK_SHIFT_MASK, {GDK_KEY_Shift_L, GDK_KEY_Shift_R}))
                                       .c_str());
      return TRUE;
    }
  } else if (released) {
    return TRUE;
  }
  bool saved = !recorded.empty() && WriteConfig(row->key, recorded.c_str());
  gtk_button_set_label(button, saved ? Interface::Label(KeyLabel(recorded)).c_str() : static_cast<const char*>(g_object_get_data(G_OBJECT(button), "shown")));
  g_object_set_data(G_OBJECT(button), "recording", nullptr);
  gtk_widget_remove_controller(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(keys)), GTK_EVENT_CONTROLLER(keys));
  if (!recorded.empty() && !saved) Unsaved(GTK_WIDGET(button));
  return TRUE;
}

// A kKey or kShortcut row's button: once clicked, records its key (RecordedKeyEvent).
void RecordKey(GtkButton* button, gpointer data) {
  GtkWidget* window = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(button)));
  if (g_object_get_data(G_OBJECT(button), "recording")) return;
  GtkEventController* keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_object_set_data(G_OBJECT(keys), "button", button);
  g_object_set_data(G_OBJECT(button), "recording", keys);
  g_object_set_data_full(G_OBJECT(button), "shown", g_strdup(gtk_button_get_label(button)), g_free);
  gtk_button_set_label(button, Interface::Label(RecordingLabel(false, false, false, false)).c_str());
  g_signal_connect(keys, "key-pressed", G_CALLBACK((+[](GtkEventControllerKey* keys, guint keyval, guint, GdkModifierType state, gpointer data) -> gboolean {
                     return RecordedKeyEvent(keys, keyval, state, false, static_cast<const Row*>(data));
                   })),
                   data);
  g_signal_connect(keys, "key-released", G_CALLBACK((+[](GtkEventControllerKey* keys, guint keyval, guint, GdkModifierType state, gpointer data) {
                     RecordedKeyEvent(keys, keyval, state, true, static_cast<const Row*>(data));
                   })),
                   data);
  gtk_widget_add_controller(window, keys);
}

// A kThemeColor row: a round button for each swatch (ThemeSwatches), as GNOME Settings' accent
// colors, with the chosen one's name under the title. The last opens a color dialog for 自訂.
struct ThemeRow {
  const Row* row;
  GtkWidget* widget;
  std::vector<int> order;            // ThemeSwatches
  std::vector<GtkWidget*> swatches;  // in order's order
  GtkCssProvider* css;
  int choice;
  uint32_t custom;
  GCancellable* cancellable = g_cancellable_new();
};

// The swatches' colors and the ring around the chosen one; 自訂 shows its color once one is picked
// (the default, teal, is not), and a + until then.
void ShowTheme(ThemeRow* theme) {
  using namespace ProjectKey::Metrics::Colors;
  bool picked = theme->choice == kCustomTheme || theme->custom != kAccent;
  // Classes by the row's key, as the providers apply to the whole display.
  std::string swatch = std::string(".pk-") + theme->row->key + "-";
  char color[8];
  std::string css =
      ".pk-swatch { min-width: 20px; min-height: 20px; padding: 0; border-radius: 50%; box-shadow: inset 0 0 0 1px alpha(black, 0.12); }"
      ".pk-swatch.pk-chosen { outline-style: solid; outline-width: 2px; outline-offset: 2px; }" +
      swatch + "7 { background: conic-gradient(#ff5f57, #febc2e, #28c840, #0a84ff, #bf5af2, #ff5f57); outline-color: #8a8a8e; }" +
      swatch + "9 { background: radial-gradient(circle, alpha(currentColor, 0.6) 25%, transparent 30%); "
               "box-shadow: inset 0 0 0 1.5px alpha(currentColor, 0.5); outline-color: alpha(currentColor, 0.5); }" +
      swatch + "10 { background: #e8ecee; outline-color: #8a8a8e; }";
  for (int i = 0; i < kSystemTheme; i++) {
    std::snprintf(color, sizeof color, "#%06x", ThemeOf(i).accent);
    css += swatch + std::to_string(i) + " { background: " + color + "; outline-color: " + color + "; }";
  }
  std::snprintf(color, sizeof color, "#%06x", theme->custom & 0xffffff);
  css += swatch + (picked ? std::string("8 { background: ") + color + "; outline-color: " + color + "; }"
                          : "8 { background: linear-gradient(currentColor, currentColor) center / 8px 1.5px no-repeat, "
                            "linear-gradient(currentColor, currentColor) center / 1.5px 8px no-repeat; "
                            "box-shadow: inset 0 0 0 1.5px alpha(currentColor, 0.5); outline-color: alpha(currentColor, 0.5); }");
  gtk_css_provider_load_from_string(theme->css, css.c_str());
  for (size_t i = 0; i < theme->order.size(); i++) {
    bool chosen = theme->order[i] == theme->choice;
    (chosen ? gtk_widget_add_css_class : gtk_widget_remove_css_class)(theme->swatches[i], "pk-chosen");
    gtk_accessible_update_state(GTK_ACCESSIBLE(theme->swatches[i]), GTK_ACCESSIBLE_STATE_PRESSED,
                                chosen ? GTK_ACCESSIBLE_TRISTATE_TRUE : GTK_ACCESSIBLE_TRISTATE_FALSE, -1);
  }
  // The choice's name under the row's detail, which the subtitle would otherwise replace.
  std::string name = ThemeColorName(theme->row->values[theme->choice], theme->choice, theme->custom);
  adw_action_row_set_subtitle(ADW_ACTION_ROW(theme->widget), (theme->row->detail ? std::string(theme->row->detail) + "\n" + name : name).c_str());
}

void ChooseTheme(ThemeRow* theme, int choice) {
  if (!WriteConfig(theme->row->key, theme->row->values[choice])) return Unsaved(theme->widget);
  theme->choice = choice;
  ShowTheme(theme);
}

void PickedTheme(GObject* dialog, GAsyncResult* result, gpointer data) {
  GtkWidget* widget = GTK_WIDGET(data);
  GdkRGBA* rgba = gtk_color_dialog_choose_rgba_finish(GTK_COLOR_DIALOG(dialog), result, nullptr);  // null when dismissed/cancelled
  g_object_unref(dialog);
  auto* theme = static_cast<ThemeRow*>(g_object_get_data(G_OBJECT(widget), "theme"));
  if (!rgba || !theme || !gtk_widget_get_root(widget)) {
    if (rgba) gdk_rgba_free(rgba);
    g_object_unref(widget);
    return;
  }
  uint32_t rgb = 0;
  for (float c : {rgba->red, rgba->green, rgba->blue}) rgb = rgb << 8 | static_cast<uint32_t>(std::lround(std::clamp(c, 0.f, 1.f) * 255));
  gdk_rgba_free(rgba);
  char value[8];
  std::snprintf(value, sizeof value, "#%06x", rgb);
  if (!WriteConfig(CustomColorKey(*theme->row).c_str(), value)) {
    Unsaved(theme->widget);
    g_object_unref(widget);
    return;
  }
  theme->custom = rgb;
  ChooseTheme(theme, ProjectKey::Metrics::Colors::kCustomTheme);
  g_object_unref(widget);
}

GtkWidget* ThemeColorRow(const Row& row, const std::string& choice, const std::string& custom) {
  auto* theme = new ThemeRow{&row, adw_action_row_new(), ThemeSwatches(row), {}, gtk_css_provider_new(), 0, CustomThemeColor(custom)};
  for (size_t i = 0; i < row.values.size(); i++) {
    if (choice == row.values[i]) theme->choice = static_cast<int>(i);
  }
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(theme->css),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_signal_connect(theme->widget, "notify::root", G_CALLBACK(+[](GtkWidget* widget, GParamSpec*, gpointer data) {
                     if (gtk_widget_get_root(widget)) return;
                     auto* theme = static_cast<ThemeRow*>(data);
                     g_cancellable_cancel(theme->cancellable);
                   }),
                   theme);
  g_object_set_data_full(G_OBJECT(theme->widget), "theme", theme, +[](gpointer data) {
    auto* theme = static_cast<ThemeRow*>(data);
    g_cancellable_cancel(theme->cancellable);
    g_object_unref(theme->cancellable);
    gtk_style_context_remove_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(theme->css));
    g_object_unref(theme->css);
    delete theme;
  });
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  for (int swatch : theme->order) {
    GtkWidget* button = gtk_button_new();
    gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(button, "pk-swatch");
    gtk_widget_add_css_class(button, (std::string("pk-") + row.key + "-" + std::to_string(swatch)).c_str());
    gtk_widget_set_tooltip_text(button, Interface::Tr(row.values[swatch]));
    gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, row.values[swatch], -1);
    g_object_set_data(G_OBJECT(button), "swatch", GINT_TO_POINTER(swatch));
    g_signal_connect(button, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer data) {
                       auto* theme = static_cast<ThemeRow*>(data);
                       int swatch = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "swatch"));
                       if (swatch != ProjectKey::Metrics::Colors::kCustomTheme) return ChooseTheme(theme, swatch);
                       GtkColorDialog* dialog = gtk_color_dialog_new();
                       gtk_color_dialog_set_with_alpha(dialog, false);
                       GdkRGBA initial = {((theme->custom >> 16) & 0xff) / 255.f, ((theme->custom >> 8) & 0xff) / 255.f,
                                          (theme->custom & 0xff) / 255.f, 1};
                       g_object_ref(theme->widget);
                       gtk_color_dialog_choose_rgba(dialog, GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), &initial,
                                                    theme->cancellable, PickedTheme, theme->widget);
                     })),
                     theme);
    gtk_box_append(GTK_BOX(box), button);
    theme->swatches.push_back(button);
  }
  adw_action_row_add_suffix(ADW_ACTION_ROW(theme->widget), box);
  ShowTheme(theme);
  return theme->widget;
}

// 自訂標點寬度: under its row, a button for each mark, shaded for full-width and on the left half only for
// half-width, as the mode badge draws 全半形.
struct MarkButton {
  GtkWidget* button;
  int mark;  // of kWidthMarks
  size_t character;
};

struct WidthMarks {
  GtkWidget* row;
  int half;  // Setting::kHalfWidthMarks
  std::vector<MarkButton> marks{};
  GtkWidget* all[2][2]{};  // each of kMarkGroups' 全部全形 and 全部半形
};

int SavedMarks(const std::string& saved) { return saved.empty() ? kDefaultHalfWidthMarks : std::atoi(saved.c_str()); }

// A button takes the text on it as its name over a label given here, until that relation is gone.
void NameButton(GtkWidget* button, const std::string& name) {
  gtk_accessible_reset_relation(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_RELATION_LABELLED_BY);
  gtk_accessible_update_property(GTK_ACCESSIBLE(button), GTK_ACCESSIBLE_PROPERTY_LABEL, name.c_str(), -1);
}

void ShowMarks(WidthMarks* widths) {
  for (const auto& [button, mark, character] : widths->marks) {
    bool half = widths->half >> mark & 1;
    (half ? gtk_widget_add_css_class : gtk_widget_remove_css_class)(button, "half");
    GtkWidget* label = gtk_button_get_child(GTK_BUTTON(button));
    gtk_label_set_text(GTK_LABEL(label), WidthMarkCharacter(kWidthMarks[mark], half, character).c_str());
    std::string name = Interface::Format(half ? "%s：半形" : "%s：全形", Interface::Tr(kWidthMarks[mark][2]));
    gtk_widget_set_tooltip_text(button, name.c_str());
    NameButton(button, name);
  }
  for (int group = 0; group < 2; group++) {
    int bits = kMarkGroups[group].bits();
    gtk_widget_set_sensitive(widths->all[group][0], (widths->half & bits) != 0);
    gtk_widget_set_sensitive(widths->all[group][1], (widths->half & bits) != bits);
    for (int half = 0; half < 2; half++) {
      NameButton(widths->all[group][half],
                 std::string(Interface::Tr(kMarkGroups[group].title)) + " " + Interface::Tr(half ? "全部半形" : "全部全形"));
    }
  }
}

// A mark's button switches it; a group's, all of its marks. The others stay as saved, maybe by another window.
void MarksClicked(GtkButton* button, gpointer data) {
  auto* widths = static_cast<WidthMarks*>(data);
  int bits = 0;
  bool toHalf = false;
  for (const MarkButton& mark : widths->marks) {
    if (GTK_WIDGET(button) != mark.button) continue;
    bits = 1 << mark.mark;
    toHalf = !(widths->half & bits);
  }
  for (int group = 0; group < 2; group++) {
    for (int half = 0; half < 2; half++) {
      if (GTK_WIDGET(button) != widths->all[group][half]) continue;
      bits = kMarkGroups[group].bits();
      toHalf = half;
    }
  }
  int half = SavedMarks(ConfigText("HalfWidthMarks"));
  half = toHalf ? half | bits : half & ~bits;
  if (!WriteConfig("HalfWidthMarks", std::to_string(half).c_str())) return Unsaved(widths->row);
  widths->half = half;
  ShowMarks(widths);
}

// The marks' own row, which shows and greys out with the row that names them.
GtkWidget* WidthMarksRow(GtkWidget* row, const std::string& saved) {
  // Over Adwaita's button, 10% of the text's color, this makes the 30% of its pressed one.
  static GtkCssProvider* css = [] {
    auto* css = gtk_css_provider_new();
    gtk_css_provider_load_from_string(css,
        ".pk-mark { padding: 0; transition: all 150ms ease-out;"
        " background-image: linear-gradient(alpha(currentColor, 0.22), alpha(currentColor, 0.22));"
        " background-size: 100% 100%; background-repeat: no-repeat; }"
        ".pk-mark.half { padding-right: 27px; background-size: 50% 100%; }");
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    return css;
  }();
  (void)css;
  auto* widths = new WidthMarks{row, SavedMarks(saved)};
  g_object_set_data_full(G_OBJECT(row), "width-marks", widths, +[](gpointer data) { delete static_cast<WidthMarks*>(data); });
  GtkWidget* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_top, gtk_widget_set_margin_bottom}) margin(column, 12);
  for (int group = 0; group < 2; group++) {
    GtkWidget* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* title = gtk_label_new(kMarkGroups[group].title);
    gtk_widget_add_css_class(title, "heading");
    gtk_label_set_xalign(GTK_LABEL(title), 0);
    gtk_widget_set_hexpand(title, true);
    gtk_box_append(GTK_BOX(line), title);
    for (int half = 0; half < 2; half++) {
      GtkWidget* all = widths->all[group][half] = gtk_button_new_with_label(half ? "全部半形" : "全部全形");
      gtk_widget_add_css_class(all, "flat");
      g_signal_connect(all, "clicked", G_CALLBACK(MarksClicked), widths);
      gtk_box_append(GTK_BOX(line), all);
    }
    gtk_box_append(GTK_BOX(column), line);
    GtkWidget* flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    // Non-homogeneous flow boxes measure natural width as one child before GTK 4.18, collapsing to one column under GTK_ALIGN_START.
    gtk_flow_box_set_homogeneous(GTK_FLOW_BOX(flow), true);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), group == 0 ? 8 : 6);  // 符號 on two lines
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 2);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 2);
    gtk_widget_set_halign(flow, GTK_ALIGN_START);
    for (int i = kMarkGroups[group].first; i < kMarkGroups[group].last; i++) {
      for (size_t n = 0; n < std::string_view(kWidthMarks[i][1]).size(); n++) {
        GtkWidget* label = gtk_label_new("");
        PangoAttrList* large = pango_attr_list_new();
        pango_attr_list_insert(large, pango_attr_scale_new(1.4));
        gtk_label_set_attributes(GTK_LABEL(label), large);
        pango_attr_list_unref(large);
        GtkWidget* button = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(button), label);
        gtk_widget_add_css_class(button, "pk-mark");
        gtk_widget_set_size_request(button, 54, 44);
        g_signal_connect(button, "clicked", G_CALLBACK(MarksClicked), widths);
        widths->marks.push_back({button, i, n});
        gtk_flow_box_append(GTK_FLOW_BOX(flow), button);
        gtk_widget_set_focusable(gtk_widget_get_parent(button), false);  // the button takes the focus
      }
    }
    gtk_box_append(GTK_BOX(column), flow);
  }
  for (const char* text : {kFullWidthOnlyNote, kControlPunctuationNote}) {
    GtkWidget* note = gtk_label_new(text);
    gtk_label_set_wrap(GTK_LABEL(note), true);
    gtk_label_set_xalign(GTK_LABEL(note), 0);
    gtk_widget_add_css_class(note, "dim-label");
    gtk_widget_add_css_class(note, "caption");
    gtk_box_append(GTK_BOX(column), note);
  }
  g_object_set_data(G_OBJECT(row), "control-note", gtk_widget_get_last_child(column));
  g_object_set_data(G_OBJECT(row), "language-refresh", reinterpret_cast<gpointer>(+[](GtkWidget* row) {
    ShowMarks(static_cast<WidthMarks*>(g_object_get_data(G_OBJECT(row), "width-marks")));
  }));
  ShowMarks(widths);
  GtkWidget* panel = adw_preferences_row_new();
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(panel), false);
  gtk_widget_set_focusable(panel, false);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(panel), column);
  for (const char* property : {"visible", "sensitive"}) g_object_bind_property(row, property, panel, property, G_BINDING_SYNC_CREATE);
  return panel;
}

void Activate(GtkApplication* app);

// 恢復原廠設定's answer: the addon's defaults, and with 一併刪除資料 the user's files and choices
// too; then the window again, showing the defaults.
void Restore(AdwAlertDialog*, const char* response, gpointer data) {
  if (std::strcmp(response, "cancel") == 0) return;
  GtkWidget* button = GTK_WIDGET(data);
  GDBusConnection* bus = Bus();
  if (!bus) return Unsaved(button);
  GVariant* reply = g_dbus_connection_call_sync(bus, kFcitx, "/projectkey", "org.projectkey.Engine", "ResetSettings", nullptr,
                                                nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
  if (!reply) return Unsaved(button);
  g_variant_unref(reply);
  bool removed = true;
  if (std::strcmp(response, "data") == 0) {
    removed = RemoveUserData();
    std::string token = WriteClearAllToken();
    if (!token.empty()) {
      g_dbus_connection_call(bus, kFcitx, "/projectkey", "org.projectkey.Engine", "ClearAll",
                             g_variant_new("(s)", token.c_str()), nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr,
                             +[](GObject* source, GAsyncResult* result, gpointer) {
                               GError* error = nullptr;
                               GVariant* reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result, &error);
                               if (reply) {
                                 g_variant_unref(reply);
                                 return;
                               }
                               g_clear_error(&error);
                               DiscardClearAllToken();
                               g_dbus_connection_call(G_DBUS_CONNECTION(source), kFcitx, "/projectkey", "org.projectkey.Engine",
                                                      "ClearChoices", nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
                             }, nullptr);
    } else {
      g_dbus_connection_call(bus, kFcitx, "/projectkey", "org.projectkey.Engine", "ClearChoices", nullptr, nullptr,
                             G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    }
  }
  // Once the dialog, which the old window holds, is gone.
  GtkWindow* old = GTK_WINDOW(g_object_ref(gtk_widget_get_root(button)));
  g_object_set_data(G_OBJECT(old), "removed", GINT_TO_POINTER(removed));
  g_idle_add(+[](gpointer data) -> gboolean {
    GtkWindow* old = GTK_WINDOW(data);
    GtkApplication* app = gtk_window_get_application(old);
    bool removed = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(old), "removed"));
    Activate(app);
    gtk_window_destroy(old);
    g_object_unref(old);
    if (!removed) {
      AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr("無法刪除資料"), Interface::Tr("設定已恢復，自訂詞、排除詞或選字紀錄仍在資料夾中。"));
      adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", Interface::Tr("好"));
      adw_dialog_present(dialog, GTK_WIDGET(gtk_application_get_active_window(app)));
    }
    return G_SOURCE_REMOVE;
  }, old);
}

void PaintStats(GtkWidget* box, bool clear = false) {
  auto choice = [box](const char* key) -> int {
    auto* combo = static_cast<AdwComboRow*>(g_object_get_data(G_OBJECT(box), key));
    return combo ? static_cast<int>(adw_combo_row_get_selected(combo)) : 0;
  };
  auto page = TypingReport(clear, choice("StatsShape"), choice("StatsLegends"));
  auto* remove = GTK_WIDGET(g_object_get_data(G_OBJECT(box), "clear"));
  gtk_widget_set_sensitive(remove, page.canClear);
  while (auto* child = gtk_widget_get_first_child(box)) gtk_box_remove(GTK_BOX(box), child);
  auto add = [box](GtkWidget* child) { gtk_box_append(GTK_BOX(box), child); };
  auto label = [](const std::string& title, const char* style = nullptr) {
    auto* w = gtk_label_new(Interface::Tr(title.c_str()));
    if (style) gtk_widget_add_css_class(w, style);
    gtk_label_set_xalign(GTK_LABEL(w), 0);
    return w;
  };
  if (!page.message.empty()) {
    add(label(page.message, "dim-label"));
    return;
  }
  auto& data = page.view;
  auto columns = [&](int spacing) {
    auto* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, spacing);
    gtk_box_set_homogeneous(GTK_BOX(line), true);
    add(line);
    return GTK_BOX(line);
  };
  auto* totals = columns(8);
  for (int i = 0; i < 3; ++i) {
    auto* cell = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(cell), label(kTotals[i], "dim-label"));
    gtk_box_append(GTK_BOX(cell), label(data.totals[i], "title-2"));
    gtk_box_append(totals, cell);
  }
  add(gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  auto* heading = columns(4);
  gtk_box_append(heading, label("鍵盤熱力圖", "heading"));
  auto* legend = label("", "caption");
  std::string markup = std::string(Interface::Tr("少")) + " ";
  for (const char* color : kHeat) markup += std::string("<span foreground='") + color + "'>▰</span>";
  gtk_label_set_markup(GTK_LABEL(legend), (markup + " " + Interface::Tr("多")).c_str());
  gtk_label_set_xalign(GTK_LABEL(legend), 1);
  gtk_box_append(heading, legend);
  auto* board = gtk_grid_new();
  gtk_grid_set_column_homogeneous(GTK_GRID(board), true);
  gtk_widget_add_css_class(board, "pk-board");
  add(board);
  auto* detail = label("點選按鍵查看次數");
  add(detail);
  GtkToggleButton* group = nullptr;
  int y = 0;
  for (const auto& row : data.rows) {
    int x = 0;
    for (const auto& key : row) {
      auto* button = gtk_toggle_button_new_with_label(key.label.c_str());
      if (key.width > 4) gtk_widget_add_css_class(button, "wide");
      if (key.join) gtk_widget_add_css_class(button, key.join > 0 ? "enter-top" : "enter-bottom");
      gtk_grid_attach(GTK_GRID(board), button, x, y, key.width, 1);
      x += key.width;
      if (key.heat < 0) {
        gtk_widget_set_sensitive(button, false);
        continue;
      }
      gtk_widget_add_css_class(button, ("heat" + std::to_string(key.heat)).c_str());
      gtk_widget_set_tooltip_text(button, key.detail.c_str());
      if (group) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(button), group);
      else group = GTK_TOGGLE_BUTTON(button);
      g_signal_connect_object(button, "toggled", G_CALLBACK(+[](GtkToggleButton* b, GtkLabel* target) {
        if (gtk_toggle_button_get_active(b)) gtk_label_set_text(target, gtk_widget_get_tooltip_text(GTK_WIDGET(b)));
      }), detail, G_CONNECT_DEFAULT);
      if (key.selected) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), true);
    }
    ++y;
  }
  if (!data.other.empty()) {
    auto* other = label(Interface::Tr("其他按鍵　") + data.other, "caption");
    gtk_label_set_wrap(GTK_LABEL(other), true);
    add(other);
  }
  add(gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  add(label("手指負荷估算（主鍵區，不含空白鍵）", "heading"));
  auto* fingers = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  add(fingers);
  for (auto& hand : data.hands) {
    auto* pair = GTK_BOX(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 24));
    gtk_box_set_homogeneous(pair, true);
    gtk_box_append(GTK_BOX(fingers), GTK_WIDGET(pair));
    for (int side : {1, 2}) {
      auto* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
      auto* name = label(hand[0].empty() ? (side == 1 ? "左手" : "右手") : hand[0]);
      gtk_widget_set_hexpand(name, true);
      gtk_box_append(GTK_BOX(line), name);
      gtk_box_append(GTK_BOX(line), label(hand[side]));
      gtk_box_append(pair, line);
    }
    if (hand[0].empty() && data.left >= 0) {
      auto* bar = gtk_progress_bar_new();
      gtk_widget_add_css_class(bar, "pk-hands");
      gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(bar), data.left / 1000.);
      gtk_box_append(GTK_BOX(fingers), bar);
    }
  }
  add(gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  add(label("最近 7 個使用日 · 擊鍵數", "heading"));
  auto* chart = columns(3);
  for (auto& day : data.days) {
    auto* cell = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_set_valign(cell, GTK_ALIGN_END);
    gtk_widget_set_tooltip_text(cell, day.detail.c_str());
    auto* bar = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(bar, "pk-day");
    gtk_widget_set_size_request(bar, -1, std::max(day.height, 1));
    for (auto* w : {label(day.count, "caption"), bar, label(day.date, "caption")}) {
      if (GTK_IS_LABEL(w)) gtk_label_set_xalign(GTK_LABEL(w), .5);
      gtk_box_append(GTK_BOX(cell), w);
    }
    gtk_box_append(chart, cell);
  }
}

void StatsStyles() {
  static bool installed = false;
  if (installed) return;
  installed = true;
  std::string css = R"(
    .pk-board { padding: 5px; background: #151d21; border-radius: 9px; }
    .pk-board button { min-width: 0; min-height: 28px; padding: 0; margin: 1px; border: none;
      font-size: 11px; border-radius: 4px; background: #20292f; color: white; box-shadow: none; }
    .pk-board button.enter-top { margin-bottom: 0; border-radius: 4px 4px 0 4px; }
    .pk-board button.enter-bottom { margin-top: 0; border-radius: 0 0 4px 4px; }
    .pk-board button.wide { font-size: 9px; }
    .pk-board button:checked { outline: 1px solid white; outline-offset: 0; }
    .pk-board button:hover { filter: brightness(1.16); }
    .pk-board button.heat4, .pk-board button.heat5 { color: #062f29; }
    .pk-hands trough { background: #8597ab; min-height: 7px; }
    .pk-hands progress { background: #189987; min-height: 7px; }
    .pk-day { background: #189987; border-radius: 4px 4px 0 0; margin: 0 5px; }
  )";
  for (int i = 0; i < 6; ++i) css += ".pk-board button.heat" + std::to_string(i) + "{background:" + kHeat[i] + ";}";
  auto* provider = gtk_css_provider_new();
  gtk_css_provider_load_from_string(provider, css.c_str());
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                             GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(provider);
}

static std::string requestedFile;
void EditWords(GtkWindow* parent, const std::string& name) {
  using namespace ProjectKey::LearningFile;
  struct Editor { std::string path, original; GtkTextBuffer* buffer; GtkLabel* error; AdwDialog* dialog; };
  AdwDialog* dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, Interface::Tr(PhraseTitle(name)));
  adw_dialog_set_content_width(dialog, 640);
  adw_dialog_set_content_height(dialog, 450);
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), false);
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), false);
  GtkWidget* cancel = gtk_button_new_with_label(Interface::Tr("取消"));
  GtkWidget* save = gtk_button_new_with_label(Interface::Tr("儲存"));
  gtk_widget_add_css_class(save, "suggested-action");
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);
  auto* box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  auto* view = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_wrap_mode(view, GTK_WRAP_WORD_CHAR);
  auto* scroll = gtk_scrolled_window_new();
  gtk_widget_set_vexpand(scroll, true);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(view));
  auto* error = GTK_LABEL(gtk_label_new(nullptr));
  gtk_label_set_wrap(error, true);
  gtk_widget_add_css_class(GTK_WIDGET(error), "error");
  gtk_box_append(box, GTK_WIDGET(error));
  gtk_box_append(box, scroll);
  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(box));
  adw_dialog_set_child(dialog, toolbar);
  auto folder = UserData();
  auto* state = new Editor{(folder / name).string(), {}, gtk_text_view_get_buffer(view), error, dialog};
  g_object_set_data_full(G_OBJECT(dialog), "editor", state, [](gpointer p) { delete static_cast<Editor*>(p); });
  if (folder.empty() || !Read(state->path, state->original, true, Format::Phrases)) {
    gtk_label_set_text(error, Interface::Tr(lastFailure ? lastFailure : kReadError));
    gtk_widget_set_sensitive(save, false);
    gtk_widget_set_visible(scroll, false);
  } else {
    gtk_text_buffer_set_text(state->buffer, state->original.empty() ? PhraseTemplate(name) : state->original.c_str(), -1);
  }
  g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), dialog);
  g_signal_connect(save, "clicked", G_CALLBACK((+[](GtkButton*, gpointer data) {
    auto* state = static_cast<Editor*>(data);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(state->buffer, &start, &end);
    char* text = gtk_text_buffer_get_text(state->buffer, &start, &end, true);
    bool saved = UpdatePhrases(state->path, state->original, text);
    g_free(text);
    if (!saved) {
      gtk_label_set_text(state->error, Interface::Tr(lastFailure));
      return;
    }
    adw_dialog_close(state->dialog);
  })), state);
  adw_dialog_present(dialog, GTK_WIDGET(parent));
}

void EditSymbolKeyboard(GtkWindow* parent) {
  struct Editor {
    std::filesystem::path path;
    GtkTextBuffer* buffer;
    GtkLabel* error;
    AdwDialog* dialog;
    std::string original;
    bool existed = false;
  };
  AdwDialog* dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, Interface::Tr("自訂鍵盤符號表"));
  adw_dialog_set_content_width(dialog, 660);
  adw_dialog_set_content_height(dialog, 460);
  GtkWidget* header = adw_header_bar_new();
  adw_header_bar_set_show_start_title_buttons(ADW_HEADER_BAR(header), false);
  adw_header_bar_set_show_end_title_buttons(ADW_HEADER_BAR(header), false);
  GtkWidget* cancel = gtk_button_new_with_label(Interface::Tr("取消"));
  GtkWidget* save = gtk_button_new_with_label(Interface::Tr("儲存"));
  gtk_widget_add_css_class(save, "suggested-action");
  adw_header_bar_pack_start(ADW_HEADER_BAR(header), cancel);
  adw_header_bar_pack_end(ADW_HEADER_BAR(header), save);
  auto* box = GTK_BOX(gtk_box_new(GTK_ORIENTATION_VERTICAL, 0));
  auto* view = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_monospace(view, true);
  gtk_text_view_set_wrap_mode(view, GTK_WRAP_NONE);
  auto* scroll = gtk_scrolled_window_new();
  gtk_widget_set_vexpand(scroll, true);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(view));
  auto* error = GTK_LABEL(gtk_label_new(nullptr));
  gtk_label_set_wrap(error, true);
  gtk_widget_add_css_class(GTK_WIDGET(error), "error");
  gtk_box_append(box, GTK_WIDGET(error));
  gtk_box_append(box, scroll);
  GtkWidget* toolbar = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(toolbar), header);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(toolbar), GTK_WIDGET(box));
  adw_dialog_set_child(dialog, toolbar);
  auto folder = UserData();
  auto path = folder / ProjectKey::kSymbolKeyboardFile;
  auto* state = new Editor{path, gtk_text_view_get_buffer(view), error, dialog};
  g_object_set_data_full(G_OBJECT(dialog), "editor", state, [](gpointer p) { delete static_cast<Editor*>(p); });
  const auto readStatus = folder.empty()
                              ? ProjectKey::SymbolFileStatus::kReadError
                              : ProjectKey::ReadSymbolKeyboardFile(path.string(), state->original, state->existed);
  if (readStatus != ProjectKey::SymbolFileStatus::kOk) {
    gtk_label_set_text(error, Interface::Tr(ProjectKey::SymbolFileErrorMessage(readStatus)));
    gtk_widget_set_sensitive(save, false);
    gtk_widget_set_visible(scroll, false);
  } else {
    std::string initial = state->original.empty() ? ProjectKey::DefaultSymbolTableTemplate() : state->original;
    gtk_text_buffer_set_text(state->buffer, initial.c_str(), static_cast<int>(initial.size()));
  }
  g_signal_connect_swapped(cancel, "clicked", G_CALLBACK(adw_dialog_close), dialog);
  g_signal_connect(save, "clicked", G_CALLBACK((+[](GtkButton*, gpointer data) {
    auto* state = static_cast<Editor*>(data);
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(state->buffer, &start, &end);
    char* rawText = gtk_text_buffer_get_text(state->buffer, &start, &end, true);
    std::string body = rawText ? rawText : "";
    g_free(rawText);
    const auto saveStatus =
        ProjectKey::SaveSymbolKeyboardFile(state->path.string(), state->original, state->existed, body);
    if (saveStatus != ProjectKey::SymbolFileStatus::kOk) {
      gtk_label_set_text(state->error, Interface::Tr(ProjectKey::SymbolFileErrorMessage(saveStatus)));
      return;
    }
    adw_dialog_close(state->dialog);
  })), state);
  adw_dialog_present(dialog, GTK_WIDGET(parent));
}

void AskResetSymbolKeyboard(GtkButton* button, gpointer) {
  AdwDialog* dialog = adw_alert_dialog_new(
      Interface::Tr("還原預設鍵盤符號表？"),
      Interface::Tr("將刪除自訂的符號表設定，並恢復內建的「一般」、「數學」、「特殊」三頁。"));
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "reset", Interface::Tr("還原預設"), nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "reset", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
    if (!g_str_equal(response, "reset")) return;
    auto folder = UserData();
    if (folder.empty()) return;
    if (!ProjectKey::ResetSymbolKeyboardFile((folder / ProjectKey::kSymbolKeyboardFile).string())) {
      gtk_button_set_label(GTK_BUTTON(data), Interface::Tr("無法刪除資料"));
    }
  }), button);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

// A row with one button at its end.
GtkWidget* ButtonRow(const char* label, GCallback clicked, gpointer data = nullptr) {
  GtkWidget* row = adw_action_row_new();
  GtkWidget* button = gtk_button_new_with_label(label);
  gtk_widget_set_valign(button, GTK_ALIGN_CENTER);
  g_signal_connect(button, "clicked", clicked, data);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), button);
  return row;
}

GtkWidget* LinkRow(const char* title, const char* url, const char* label) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  GtkWidget* link = gtk_link_button_new_with_label(url, label);
  gtk_widget_set_valign(link, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), link);
  return row;
}

// A row that opens something else.
GtkWidget* OpenRow(const char* title, GCallback activated, gpointer data = nullptr) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), true);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("go-next-symbolic"));
  g_signal_connect(row, "activated", activated, data);
  return row;
}

void OpenUserFolder(GtkButton* button, gpointer) {
  std::filesystem::path folder = MadeUserFolder();
  GError* error = nullptr;
  gchar* uri = folder.empty() ? nullptr : g_filename_to_uri(folder.c_str(), nullptr, &error);
  if (uri && g_app_info_launch_default_for_uri(uri, nullptr, &error)) {
    g_free(uri);
    return;
  }
  if (error) g_warning("Project Key: cannot open %s: %s", folder.c_str(), error->message);
  g_clear_error(&error);
  g_free(uri);
  gtk_button_set_label(button, Interface::Tr("無法開啟"));
}

// Asks before 恢復原廠設定; Restore takes the answer.
void AskRestore(GtkButton* button, gpointer) {
  AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr(kRestoreTitle), Interface::Tr(kRestoreBody));
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "settings", Interface::Tr("恢復設定"), "data",
                                 Interface::Tr("一併刪除資料"), nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "data", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(Restore), button);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

void ShowDiagnostics(AdwActionRow* row, gpointer) {
  const auto snapshot = ReadConfig();
  const auto report = Diagnostics(true, !snapshot.empty(), [&](const char* key) {
    auto it = snapshot.find(key);
    return it == snapshot.end() ? std::string() : it->second;
  });
  auto* dialog = adw_alert_dialog_new(Interface::Tr("自我診斷"), Interface::Tr("僅在本機產生。分享前請確認內容。"));
  auto* alert = ADW_ALERT_DIALOG(dialog);
  auto* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(scroll), 280);
  auto* preview = GTK_TEXT_VIEW(gtk_text_view_new());
  gtk_text_view_set_wrap_mode(preview, GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_editable(preview, false);
  gtk_text_view_set_monospace(preview, true);
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(preview), report.c_str(), -1);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), GTK_WIDGET(preview));
#if ADW_CHECK_VERSION(1, 6, 0)
  adw_alert_dialog_set_prefer_wide_layout(alert, true);
#endif
  adw_alert_dialog_set_extra_child(alert, scroll);
  adw_alert_dialog_add_response(alert, "copy", Interface::Tr("複製診斷資訊"));
  adw_alert_dialog_add_response(alert, "done", Interface::Tr("完成"));
  adw_alert_dialog_set_close_response(alert, "done");
  g_object_set_data_full(G_OBJECT(dialog), "report", g_strdup(report.c_str()), g_free);
  g_signal_connect(dialog, "response", G_CALLBACK(+[](AdwAlertDialog* d, const char* response, gpointer data) {
    if (g_str_equal(response, "copy")) gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(d)), static_cast<char*>(data));
  }), g_object_get_data(G_OBJECT(dialog), "report"));
  adw_dialog_present(dialog, GTK_WIDGET(row));
}

// Asks before clearing the statistics shown in report.
void AskClearStats(GtkButton* button, gpointer report) {
  AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr("清除所有打字統計？"), Interface::Tr("此操作無法復原。"));
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "clear", Interface::Tr("清除"), nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "clear", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect_object(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer target) {
    if (!g_str_equal(response, "clear")) return;
    PaintStats(GTK_WIDGET(target), true);
  }), G_OBJECT(report), G_CONNECT_DEFAULT);
  adw_dialog_present(dialog, GTK_WIDGET(button));
}

// The settings window: a page for each of Groups()'s sections, with 更新 and 關於 after them.
class SettingsWindow {
 public:
  explicit SettingsWindow(GtkApplication* app) : app(app) {
    for (const Group& group : Groups()) addSection(group);
    g_object_set_data_full(G_OBJECT(stack), "gated", gated, +[](gpointer data) { delete static_cast<Gated*>(data); });
    if (available) RefreshEnabled(gated);
    addUpdates();
    addAbout();
  }

  void present() {
    AdwNavigationPage* content = contentPage();
    GtkWidget* sidebar = sidebarView(content);

    GtkWidget* split = adw_navigation_split_view_new();
    adw_navigation_split_view_set_sidebar(ADW_NAVIGATION_SPLIT_VIEW(split), adw_navigation_page_new(sidebar, "Project Key 設定"));
    GtkWidget* pages = adw_navigation_view_new();  // 授權's go over the settings
    adw_navigation_page_set_tag(content, "settings");
    adw_navigation_view_add(ADW_NAVIGATION_VIEW(pages), content);
    adw_navigation_split_view_set_content(ADW_NAVIGATION_SPLIT_VIEW(split), adw_navigation_page_new(pages, "Project Key 設定"));
    adw_navigation_split_view_set_min_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(split), 200);
    adw_navigation_split_view_set_max_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(split), 200);
    GtkWidget* window = adw_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Project Key 設定");
    gtk_window_set_icon_name(GTK_WINDOW(window), "fcitx-projectkey");
    gtk_stack_set_vhomogeneous(GTK_STACK(stack), false);
    fitMonitor(window);
    auto* narrow = adw_breakpoint_new(adw_breakpoint_condition_parse("max-width: 880px"));
    adw_breakpoint_add_setters(narrow, G_OBJECT(pair), "orientation", GTK_ORIENTATION_VERTICAL,
                               G_OBJECT(pair), "homogeneous", FALSE, nullptr);
    adw_application_window_add_breakpoint(ADW_APPLICATION_WINDOW(window), narrow);
    adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), split);
    g_object_set_data(G_OBJECT(window), "settings-stack", stack);
    TranslateWidgets(window);
    gtk_window_present(GTK_WINDOW(window));
    if (!requestedFile.empty()) EditWords(GTK_WINDOW(window), requestedFile);
  }

 private:
  // A page, as the sidebar lists it.
  struct Listed {
    const char* title;
    const char* icon;
    const char* category = nullptr;
  };
  // A section's groups, from its headings (Row::kHeading), and what its rows share while they are added.
  struct Section {
    std::vector<GtkWidget*> groups;
    bool filled = false;  // the last group has rows
    std::map<Row::Section, GtkWidget*> inputGroups;
    GtkWidget* keyboard = nullptr;  // the line of a language's toggle and its kInputMethod row
    GtkWidget* toggle = nullptr;
    std::map<std::string, GtkWidget*> statsChoices;

    AdwPreferencesGroup* group() const { return ADW_PREFERENCES_GROUP(groups.back()); }
    void add(GtkWidget* widget) {
      adw_preferences_group_add(group(), widget);
      filled = true;
    }
  };

  std::string text(const char* key) const {
    auto it = config.find(key);
    return it == config.end() ? std::string() : it->second;
  }

  void begin(Section& section, const char* title) {
    section.groups.push_back(adw_preferences_group_new());
    gtk_widget_set_sensitive(section.groups.back(), available);
    if (*title) adw_preferences_group_set_title(section.group(), title);
    section.filled = false;
  }

  void addSection(const Group& group) {
    Section section;
    begin(section, "");
    if (!strcmp(group.title, "一般設定")) {
      gtk_widget_set_sensitive(section.groups.back(), true);
      section.add(languageRow());
    }
    for (const Row& row : group.rows) {
#ifdef PROJECTKEY_ADVANCED_MODEL
      if (row.kind == Row::kMicrophone) {
        addRow(section, MicrophoneChoice(row, ProjectKey::Microphone::Names(), text(row.key)));
        continue;
      }
#endif
      addRow(section, row);
    }
    if (group.rows.front().kind == Row::kRestore) {
      adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(section.groups.front()), group.title);
      reset = section.groups.front();
      resetIcon = group.icon;
      return;
    }
    listed.push_back({group.title, group.icon, group.category});
    gtk_stack_add_named(GTK_STACK(stack), strcmp(group.title, kInputSettings) ? preferencesPage(section) : inputPage(section), group.title);
  }

  static GtkWidget* preferencesPage(const Section& section) {
    GtkWidget* page = adw_preferences_page_new();
    for (GtkWidget* group : section.groups) adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));
    return page;
  }

  // 中文: 注音 and 拼音 side by side, between the groups they share.
  GtkWidget* inputPage(const Section& section) {
    auto* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 20);
    for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(column, 24);
    gtk_widget_set_margin_top(column, 8);
    pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_set_homogeneous(GTK_BOX(pair), true);
    gtk_box_append(GTK_BOX(column), section.inputGroups.at(Row::Section::Keyboards));
    gtk_box_append(GTK_BOX(column), pair);
    for (auto i : {Row::Section::Zhuyin, Row::Section::Pinyin}) {
      gtk_widget_set_valign(section.inputGroups.at(i), GTK_ALIGN_START);
      gtk_box_append(GTK_BOX(pair), section.inputGroups.at(i));
    }
    gtk_box_append(GTK_BOX(column), section.inputGroups.at(Row::Section::Shared));
    auto* clamp = adw_clamp_new();
    adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 690);
    adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 640);
    adw_clamp_set_child(ADW_CLAMP(clamp), column);
    GtkWidget* page = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(page), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(page), clamp);
    return page;
  }

  static GtkWidget* languageRow() {
    auto* language = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(language), "介面語言");
    adw_action_row_set_subtitle(ADW_ACTION_ROW(language), "設定、選單和提示的顯示語言，不影響輸入方式。");
    auto* picker = LanguageChoice();
    adw_action_row_add_suffix(ADW_ACTION_ROW(language), picker);
    adw_action_row_set_activatable_widget(ADW_ACTION_ROW(language), picker);
    return language;
  }

  void addRow(Section& section, const Row& row) {
    GtkWidget* widget = nullptr;
    switch (row.kind) {
      case Row::kHeading: return addHeading(section, row);
      case Row::kToggle:
        if (!strcmp(row.key, "TraditionalChinese") || !strcmp(row.key, "Simplified")) return beginKeyboard(section, row);
        widget = toggleRow(row);
        break;
      case Row::kChoice: widget = choiceRow(section, row); break;
      case Row::kInputMethod: return addInputMethod(section, row);
      case Row::kThemeColor:
        widget = ThemeColorRow(row, text(row.key), text(CustomColorKey(row).c_str()));
        g_object_set_data_full(G_OBJECT(widget), "search-options", g_strdup(OptionNames(row).c_str()), g_free);
        break;
      case Row::kSelectionKeys: widget = selectionKeysRow(row); break;
      case Row::kWidthMarks: widget = adw_action_row_new(); break;
      case Row::kKey:
      case Row::kShortcut:
        widget = ButtonRow(Interface::Label(KeyLabel(text(row.key))).c_str(), G_CALLBACK(RecordKey), const_cast<Row*>(&row));
        break;
      case Row::kEditPhrases:
        widget = ButtonRow("編輯…", G_CALLBACK((+[](GtkButton* button, gpointer data) {
                             EditWords(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), static_cast<const Row*>(data)->key);
                           })),
                           const_cast<Row*>(&row));
        break;
      case Row::kEditSymbolKeyboard: {
        widget = adw_action_row_new();
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
        GtkWidget* editBtn = gtk_button_new_with_label("編輯…");
        g_signal_connect(editBtn, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) {
          EditSymbolKeyboard(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))));
        }), nullptr);
        GtkWidget* resetBtn = gtk_button_new_with_label("還原預設");
        g_signal_connect(resetBtn, "clicked", G_CALLBACK(AskResetSymbolKeyboard), nullptr);
        gtk_box_append(GTK_BOX(box), editBtn);
        gtk_box_append(GTK_BOX(box), resetBtn);
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), box);
        break;
      }
      case Row::kSpeechModel: widget = AddOnRow(SpeechAddOn(row.key)); break;
      case Row::kStats: return addStats(section, row);
      case Row::kShowFolder: widget = ButtonRow("顯示", G_CALLBACK(OpenUserFolder)); break;
      case Row::kRestore: widget = ButtonRow("恢復…", G_CALLBACK(AskRestore)); break;
      default:
        widget = ButtonRow("管理…", G_CALLBACK(+[](GtkButton* button, gpointer) { ShowLearningRecords(GTK_WIDGET(button)); }));
    }
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(widget), row.title);
    if (row.detail && row.kind != Row::kThemeColor) adw_action_row_set_subtitle(ADW_ACTION_ROW(widget), row.detail);  // ShowTheme shows it
    if (row.key && *row.key) gated->rows.emplace_back(&row, widget);
    section.add(widget);
    if (row.kind == Row::kWidthMarks) section.add(WidthMarksRow(widget, text(row.key)));
  }

  void addHeading(Section& section, const Row& row) {
    if (section.filled) {
      begin(section, row.title);
    } else if (*row.title) {
      adw_preferences_group_set_title(section.group(), row.title);
    }
    if (row.section != Row::Section::Plain) section.inputGroups.emplace(row.section, section.groups.back());
  }

  // 繁體中文 and 簡體中文: a toggle, shown on the line of its kInputMethod row.
  void beginKeyboard(Section& section, const Row& row) {
    section.keyboard = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(section.keyboard), row.title);
    if (row.detail) gtk_widget_set_tooltip_text(section.keyboard, row.detail);
    section.toggle = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(section.toggle), text(row.key) == "True");
    gtk_widget_set_valign(section.toggle, GTK_ALIGN_CENTER);
    gtk_accessible_update_property(GTK_ACCESSIBLE(section.toggle), GTK_ACCESSIBLE_PROPERTY_LABEL, row.title, -1);
    g_signal_connect(section.toggle, "notify::active", G_CALLBACK(ToggleChanged), const_cast<char*>(row.key));
    g_signal_connect_swapped(section.toggle, "notify::active", G_CALLBACK(RefreshEnabled), gated);
    gated->rows.emplace_back(&row, section.toggle);
  }

  GtkWidget* toggleRow(const Row& row) {
    GtkWidget* widget = adw_switch_row_new();
    adw_switch_row_set_active(ADW_SWITCH_ROW(widget), text(row.key) == "True");
    g_signal_connect(widget, "notify::active", G_CALLBACK(ToggleChanged), const_cast<char*>(row.key));
    g_signal_connect_swapped(widget, "notify::active", G_CALLBACK(RefreshEnabled), gated);  // once saved
    return widget;
  }

  GtkWidget* choiceRow(Section& section, const Row& row) {
    GtkWidget* widget = adw_combo_row_new();
    if (!strcmp(row.key, "StatsShape") || !strcmp(row.key, "StatsLegends")) section.statsChoices[row.key] = widget;
    std::vector<const char*> shown = row.shown.empty() ? row.values : row.shown;
    shown.push_back(nullptr);
    GtkStringList* model = gtk_string_list_new(shown.data());
    adw_combo_row_set_model(ADW_COMBO_ROW(widget), G_LIST_MODEL(model));
    g_object_unref(model);
    for (size_t i = 0; i < row.values.size(); i++) {
      if (text(row.key) == row.values[i]) adw_combo_row_set_selected(ADW_COMBO_ROW(widget), static_cast<guint>(i));
    }
    g_object_set_data(G_OBJECT(widget), "saved", GUINT_TO_POINTER(adw_combo_row_get_selected(ADW_COMBO_ROW(widget))));
    g_signal_connect(widget, "notify::selected", G_CALLBACK(ChoiceChanged), const_cast<Row*>(&row));
    g_signal_connect_swapped(widget, "notify::selected", G_CALLBACK(RefreshEnabled), gated);
    return widget;
  }

  void addInputMethod(Section& section, const Row& row) {
    GtkWidget* widget = gtk_drop_down_new(nullptr, nullptr);
    std::vector<const char*> names;
    for (const InputMethod& method : *row.methods) names.push_back(method.name);
    names.push_back(nullptr);
    GtkStringList* model = gtk_string_list_new(names.data());
    gtk_drop_down_set_model(GTK_DROP_DOWN(widget), G_LIST_MODEL(model));
    g_object_unref(model);
    GtkWidget* layout = gtk_drop_down_new(nullptr, nullptr);
    g_object_set_data(G_OBJECT(widget), "layout", layout);
    g_object_set_data(G_OBJECT(layout), "method", widget);
    auto [method, selected] = FindLayout(*row.methods, text(row.key));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(widget), static_cast<guint>(method));
    g_signal_connect(layout, "notify::selected", G_CALLBACK(LayoutChanged), const_cast<Row*>(&row));
    ShowLayouts(GTK_DROP_DOWN(widget), static_cast<guint>(method), static_cast<guint>(selected), &row);
    g_signal_connect(widget, "notify::selected", G_CALLBACK(MethodChanged), const_cast<Row*>(&row));
    g_signal_connect_swapped(widget, "notify::selected", G_CALLBACK(RefreshEnabled), gated);
    auto* selectors = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(selectors, GTK_ALIGN_CENTER);
    gtk_accessible_update_property(GTK_ACCESSIBLE(widget), GTK_ACCESSIBLE_PROPERTY_LABEL, row.title, -1);
    gtk_box_append(GTK_BOX(selectors), widget);
    gtk_box_append(GTK_BOX(selectors), layout);
    g_object_bind_property(section.toggle, "active", selectors, "visible", G_BINDING_SYNC_CREATE);
    g_object_set_data_full(G_OBJECT(section.keyboard), "search-options", g_strdup(LayoutNames(row).c_str()), g_free);
    adw_action_row_add_suffix(ADW_ACTION_ROW(section.keyboard), selectors);
    adw_action_row_add_suffix(ADW_ACTION_ROW(section.keyboard), section.toggle);
    section.add(section.keyboard);
  }

  GtkWidget* selectionKeysRow(const Row& row) {
    GtkWidget* widget = adw_action_row_new();
    GtkWidget* entry = gtk_entry_new();
    gtk_entry_set_max_length(GTK_ENTRY(entry), 9);
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "asdfghjkl");
    gtk_editable_set_text(GTK_EDITABLE(entry), text(row.key).c_str());
    gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
    g_signal_connect(entry, "changed", G_CALLBACK(SelectionKeysChanged), widget);
    adw_action_row_add_suffix(ADW_ACTION_ROW(widget), entry);
    return widget;
  }

  void addStats(Section& section, const Row& row) {
    StatsStyles();
    begin(section, row.title);
    auto* report = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    for (const auto& [key, combo] : section.statsChoices) {
      g_object_set_data(G_OBJECT(report), key.c_str(), combo);
      g_signal_connect_object(combo, "notify::selected", G_CALLBACK(+[](GObject*, GParamSpec*, GtkWidget* box) {
        PaintStats(box);
      }), report, G_CONNECT_DEFAULT);
    }
    auto* reload = gtk_button_new_with_label("更新");
    auto* clear = gtk_button_new_with_label("清除統計…");
    gtk_widget_add_css_class(clear, "flat");
    gtk_widget_add_css_class(clear, "error");
    gtk_widget_set_halign(clear, GTK_ALIGN_END);
    g_object_set_data(G_OBJECT(report), "clear", clear);
    adw_preferences_group_set_header_suffix(section.group(), reload);
    g_signal_connect_swapped(reload, "clicked", G_CALLBACK(+[](GtkWidget* box) { PaintStats(box); }), report);
    g_signal_connect(clear, "clicked", G_CALLBACK(AskClearStats), report);
    auto* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_add_css_class(card, "card");
    gtk_widget_set_margin_start(report, 14);
    gtk_widget_set_margin_end(report, 14);
    gtk_widget_set_margin_top(report, 14);
    gtk_widget_set_margin_bottom(report, 14);
    gtk_box_append(GTK_BOX(card), report);
    adw_preferences_group_add(section.group(), card);
    adw_preferences_group_add(section.group(), clear);
    PaintStats(report);
  }

  // Updates page (top: update check + What's New; middle: settings; bottom: collapsible Traditional Chinese history)
  void addUpdates() {
    auto* updateStateHolder = new std::shared_ptr<UpdatePageState>(std::make_shared<UpdatePageState>());
    UpdatePageState* updateState = updateStateHolder->get();
    GtkWidget* updatesPage = adw_preferences_page_new();
    g_object_set_data_full(G_OBJECT(updatesPage), "updateState", updateStateHolder, +[](gpointer p) {
      auto* holder = static_cast<std::shared_ptr<UpdatePageState>*>(p);
      (*holder)->detach();
      delete holder;
    });

    GtkWidget* updateTopGroup = adw_preferences_group_new();
    GtkWidget* statusRow = adw_action_row_new();
    GtkWidget* actionsBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_valign(actionsBox, GTK_ALIGN_CENTER);
    adw_action_row_add_suffix(ADW_ACTION_ROW(statusRow), actionsBox);
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(updateTopGroup), statusRow);
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(updatesPage), ADW_PREFERENCES_GROUP(updateTopGroup));

    GtkWidget* updatePrefs = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(updatePrefs), "更新設定");
    GtkWidget* checkForUpdates = adw_switch_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(checkForUpdates), kCheckForUpdatesRow.title);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(checkForUpdates), "每日在背景檢查新版本，有更新時於輸入法選單提示");
    adw_switch_row_set_active(ADW_SWITCH_ROW(checkForUpdates), text(kCheckForUpdatesRow.key) == "True");
    gtk_widget_set_sensitive(checkForUpdates, available);
    g_signal_connect(checkForUpdates, "notify::active", G_CALLBACK(ToggleChanged), const_cast<char*>(kCheckForUpdatesRow.key));
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(updatePrefs), checkForUpdates);
#ifdef PROJECTKEY_OFFLINE
    gtk_widget_set_visible(checkForUpdates, false);
#endif
    GtkWidget* value = nullptr;
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(updatePrefs), InfoRow("選字模型", &value, Interface::Label(InstalledModelsText()).c_str()));
    gtk_label_set_selectable(GTK_LABEL(value), false);  // it may become a link
    CheckForModels(GTK_LABEL(value));
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(updatesPage), ADW_PREFERENCES_GROUP(updatePrefs));

    GtkWidget* historyGroup = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(historyGroup), "歷史更新紀錄");
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(updatesPage), ADW_PREFERENCES_GROUP(historyGroup));

    updateState->statusRow = ADW_ACTION_ROW(statusRow);
    g_object_set_data(G_OBJECT(statusRow), "not-setting", GINT_TO_POINTER(1));  // for the search
    updateState->actionsBox = actionsBox;
    updateState->topGroup = ADW_PREFERENCES_GROUP(updateTopGroup);
    updateState->historyGroup = ADW_PREFERENCES_GROUP(historyGroup);
    PopulateHistory(updateState, LoadBundledChangelog());
    CheckForUpdate(updateState);

    gtk_stack_add_named(GTK_STACK(stack), updatesPage, "更新");
    listed.push_back({"更新", "software-update-available-symbolic", "系統"});
  }

  void addAbout() {
    GtkWidget* credits = adw_preferences_group_new();
    adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(credits), "專案資訊");
    auto open = G_CALLBACK((+[](AdwActionRow*, gpointer option) { OpenSelf(static_cast<const char*>(option)); }));
    GtkWidget* value = nullptr;
    for (GtkWidget* row : {
             InfoRow("版本", &value, PROJECTKEY_VERSION),
             OpenRow("歡迎視窗", open, const_cast<char*>("--welcome")),
             OpenRow("更新摘要", open, const_cast<char*>("--whats-new")),
             OpenRow("自我診斷", G_CALLBACK(ShowDiagnostics)),
             LicensesRow(),
             LinkRow("GitHub", kRepository, "KoukeNeko/Project-Key"),
             LinkRow("贊助 Project Key", kSponsorUrl, "Buy Me a Coffee"),
             LinkRow("隱私權政策", kPrivacyUrl, "PRIVACY.md"),
             LinkRow("引擎與詞庫", kEngineUrl, "McBopomofo"),
         }) {
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), row);
    }
    GtkWidget* page = adw_preferences_page_new();
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(credits));
    if (GtkWidget* people = contributorsGroup()) adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(people));
    if (reset) adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(reset));
    gtk_stack_add_named(GTK_STACK(stack), page, "關於");
    listed.push_back({"關於", resetIcon, nullptr});
  }

  static GtkWidget* contributorsGroup() {
    auto people = Contributors();
    if (people.empty()) return nullptr;
    auto* group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
    adw_preferences_group_set_title(group, "貢獻者");
    auto* container = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    bool first = true;
    auto addSubgroup = [&](const char* title, const char* role) {
      auto* grid = GTK_GRID(gtk_grid_new());
      gtk_grid_set_column_homogeneous(grid, true);
      int index = 0;
      for (const auto& person : people) {
        if (person.role != role) continue;
        auto* button = gtk_link_button_new(person.profile.c_str());
        auto* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
        auto* avatar = ADW_AVATAR(adw_avatar_new(32, person.name.c_str(), true));
        if (auto* texture = gdk_texture_new_from_filename(person.avatar.c_str(), nullptr)) {
          adw_avatar_set_custom_image(avatar, GDK_PAINTABLE(texture));
          g_object_unref(texture);
        }
        gtk_box_append(GTK_BOX(box), GTK_WIDGET(avatar));
        gtk_box_append(GTK_BOX(box), gtk_label_new(person.name.c_str()));
        gtk_button_set_child(GTK_BUTTON(button), box);
        gtk_grid_attach(grid, button, index % 2, index / 2, 1, 1);
        ++index;
      }
      if (index == 0) {
        g_object_ref_sink(grid);
        g_object_unref(grid);
        return;
      }
      auto* heading = gtk_label_new(title);
      gtk_widget_set_halign(heading, GTK_ALIGN_START);
      gtk_widget_add_css_class(heading, "dim-label");
      gtk_widget_add_css_class(heading, "caption-heading");
      if (!first) gtk_widget_set_margin_top(heading, 8);
      first = false;
      gtk_box_append(GTK_BOX(container), heading);
      gtk_box_append(GTK_BOX(container), GTK_WIDGET(grid));
    };
    addSubgroup("程式碼貢獻", "code");
    addSubgroup("額外協助", "extra");
    addSubgroup("問題回報與建議", "issue");
    adw_preferences_group_add(group, container);
    return GTK_WIDGET(group);
  }

  // The page, under a header bar that names it.
  AdwNavigationPage* contentPage() {
    GtkWidget* view = adw_toolbar_view_new();
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
    if (!available) {
      GtkWidget* missing = adw_banner_new(Interface::Tr("讀不到設定：Fcitx5 沒有在執行，或沒有安裝 Project Key。"));
      adw_banner_set_revealed(ADW_BANNER(missing), true);
      adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), missing);
    }
    adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), stack);
    return adw_navigation_page_new(view, listed.front().title);
  }

  // The sidebar uses the same category headings as the Qt window. The page chosen in it names content.
  GtkWidget* sidebarView(AdwNavigationPage* content) {
    GtkWidget* list = gtk_list_box_new();
    gtk_widget_add_css_class(list, "navigation-sidebar");
    GtkSizeGroup* icons = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
    for (const Listed& item : listed) {
      GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
      GtkWidget* icon = g_utf8_strlen(item.icon, -1) == 1 ? gtk_label_new(item.icon) : gtk_image_new_from_icon_name(item.icon);
      gtk_size_group_add_widget(icons, icon);
      gtk_box_append(GTK_BOX(box), icon);
      gtk_box_append(GTK_BOX(box), gtk_label_new(item.title));
      GtkWidget* row = gtk_list_box_row_new();
      gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
      g_object_set_data(G_OBJECT(row), "page", const_cast<char*>(item.title));
      g_object_set_data(G_OBJECT(row), "category", const_cast<char*>(item.category));
      gtk_list_box_append(GTK_LIST_BOX(list), row);
    }
    g_object_unref(icons);
    // A list box keeps only the headers its header function sets.
    gtk_list_box_set_header_func(GTK_LIST_BOX(list), +[](GtkListBoxRow* row, GtkListBoxRow*, gpointer) {
      auto* category = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "category"));
      if (!category || gtk_list_box_row_get_header(row)) return;
      auto* label = gtk_label_new(category);
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_widget_add_css_class(label, "heading");
      gtk_widget_add_css_class(label, "dim-label");
      gtk_widget_set_margin_start(label, 12);
      gtk_widget_set_margin_top(label, 12);
      gtk_widget_set_margin_bottom(label, 5);
      gtk_list_box_row_set_header(row, label);
    }, nullptr, nullptr);
    g_object_set_data(G_OBJECT(list), "stack", stack);
    g_signal_connect(stack, "notify::visible-child-name", G_CALLBACK(+[](GtkStack* stack, GParamSpec*, gpointer data) {
      const char* title = gtk_stack_get_visible_child_name(stack);
      if (!title) return;
      adw_navigation_page_set_title(ADW_NAVIGATION_PAGE(data), Interface::Tr(title));
    }), content);
    g_signal_connect(list, "row-selected", G_CALLBACK((+[](GtkListBox* list, GtkListBoxRow* row, gpointer) {
                       if (!row) return;
                       auto* page = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "page"));
                       gtk_stack_set_visible_child_name(GTK_STACK(g_object_get_data(G_OBJECT(list), "stack")), page);
                     })),
                     nullptr);
    gtk_list_box_select_row(GTK_LIST_BOX(list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0));
    // Back from 授權's pages, by a click on the page already selected too. After the first selection, as the
    // stack is not in the window yet then.
    for (const char* signal : {"row-selected", "row-activated"}) g_signal_connect_swapped(list, signal, G_CALLBACK(ShowSettings), stack);
    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
    GtkWidget* view = adw_toolbar_view_new();
    GtkWidget* sidebarBar = adw_header_bar_new();
    adw_header_bar_set_title_widget(ADW_HEADER_BAR(sidebarBar), adw_window_title_new("Project Key 設定", ""));
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), sidebarBar);
    AddSearch(ADW_TOOLBAR_VIEW(view), scroll, GTK_LIST_BOX(list), GTK_STACK(stack));
    return view;
  }

  static void fitMonitor(GtkWidget* window) {
    int width = 940, height = 740;
    GListModel* monitors = gdk_display_get_monitors(gdk_display_get_default());
    if (auto* monitor = static_cast<GdkMonitor*>(g_list_model_get_item(monitors, 0))) {
      GdkRectangle area;
      gdk_monitor_get_geometry(monitor, &area);
      height = std::min(height, area.height - 100);
      width = std::min(width, area.width - 32);
      g_object_unref(monitor);
    }
    gtk_window_set_default_size(GTK_WINDOW(window), width, height);
    gtk_widget_set_size_request(window, 660, 440);
  }

  GtkApplication* app;
  const std::map<std::string, std::string> config = ReadConfig();
  const bool available = !config.empty();
  std::vector<Listed> listed;
  GtkWidget* stack = gtk_stack_new();
  GtkWidget* pair = nullptr;   // 注音 and 拼音, one over the other in a narrow window
  GtkWidget* reset = nullptr;  // 重設, which goes under 關於
  const char* resetIcon = "help-about-symbolic";
  Gated* gated = new Gated;  // the stack's once every row is in it
};

void Activate(GtkApplication* app) { SettingsWindow(app).present(); }

}  // namespace

int main(int argc, char** argv) {
  ProjectKey::EnableStorage();
  // No application ID, so GNOME matches the window to projectkey-settings.desktop by its program name.
  g_set_prgname("projectkey-settings");
  AdwApplication* app = adw_application_new(nullptr, G_APPLICATION_NON_UNIQUE);
  // --welcome / --whats-new open onboarding/update windows; GApplication would reject custom options.
  if (argc == 3 && std::string_view(argv[1]) == "--edit" && PhraseTitle(argv[2])) {
    requestedFile = argv[2];
    argc = 1;
  }
  bool welcome = argc > 1 && std::string_view(argv[1]) == "--welcome";
  bool whatsNew = argc > 1 && std::string_view(argv[1]) == "--whats-new";
  bool whatsNewAuto = argc > 1 && std::string_view(argv[1]) == "--whats-new-auto";
  if (whatsNewAuto) {
    if (!ShouldShowWhatsNew(ReadWelcomeState(), PROJECTKEY_VERSION, true)) {
      g_object_unref(app);
      return 0;
    }
    whatsNew = true;
  }
  if (whatsNew) {
    g_signal_connect(app, "activate", G_CALLBACK(ActivateWhatsNew), nullptr);
  } else if (welcome) {
    g_signal_connect(app, "activate", G_CALLBACK(ActivateWelcome), nullptr);
  } else {
    g_signal_connect(app, "activate", G_CALLBACK(Activate), nullptr);
  }
  int status = g_application_run(G_APPLICATION(app), (welcome || whatsNew) ? 1 : argc, argv);
  g_object_unref(app);
  return status;
}
