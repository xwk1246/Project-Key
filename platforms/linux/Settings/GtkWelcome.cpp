// The GTK windows after installing (--welcome) and after an update (--whats-new).
#include <algorithm>
#include <cstring>
#include <optional>

#include "Gtk.h"

namespace {

// Fcitx5's input method group in use, its default layout and its input methods.
struct InputMethodGroup {
  std::string name, layout;
  std::vector<std::pair<std::string, std::string>> inputMethods;  // name, layout
};

std::optional<InputMethodGroup> CurrentGroup() {
  GVariant* name = g_dbus_connection_call_sync(Bus(), kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "CurrentInputMethodGroup",
                                               nullptr, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
  if (!name) return std::nullopt;
  InputMethodGroup group;
  const char* text = nullptr;
  g_variant_get(name, "(&s)", &text);
  group.name = text;
  g_variant_unref(name);
  GVariant* info = g_dbus_connection_call_sync(Bus(), kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "InputMethodGroupInfo",
                                               g_variant_new("(s)", group.name.c_str()), G_VARIANT_TYPE("(sa(ss))"),
                                               G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
  if (!info) return std::nullopt;
  GVariantIter* items = nullptr;
  g_variant_get(info, "(&sa(ss))", &text, &items);
  group.layout = text;
  const char *inputMethod = nullptr, *layout = nullptr;
  while (g_variant_iter_next(items, "(&s&s)", &inputMethod, &layout)) group.inputMethods.emplace_back(inputMethod, layout);
  g_variant_iter_free(items);
  g_variant_unref(info);
  return group;
}

bool InputMethodAdded(const std::optional<InputMethodGroup>& group) {
  return group && std::any_of(group->inputMethods.begin(), group->inputMethods.end(), [](const auto& item) { return item.first == kInputMethod; });
}

// Appends Project Key to the group; Fcitx5 drops it when it has not loaded the addon.
void AddInputMethod(const InputMethodGroup& group) {
  GVariantBuilder items;
  g_variant_builder_init(&items, G_VARIANT_TYPE("a(ss)"));
  for (const auto& [inputMethod, layout] : group.inputMethods) g_variant_builder_add(&items, "(ss)", inputMethod.c_str(), layout.c_str());
  g_variant_builder_add(&items, "(ss)", kInputMethod, "");
  GVariant* reply = g_dbus_connection_call_sync(Bus(), kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "SetInputMethodGroupInfo",
                                                g_variant_new("(ssa(ss))", group.name.c_str(), group.layout.c_str(), &items), nullptr,
                                                G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
  if (reply) g_variant_unref(reply);
}

bool InputMethodInUse() {
  GVariant* reply = g_dbus_connection_call_sync(Bus(), kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "CurrentInputMethod",
                                                nullptr, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, nullptr);
  if (!reply) return false;
  const char* name = nullptr;
  g_variant_get(reply, "(&s)", &name);
  bool inUse = std::string(name) == kInputMethod;
  g_variant_unref(reply);
  return inUse;
}

struct Welcome {
  GtkWidget *window = nullptr;
  GtkWidget *stack = nullptr;
  GtkWidget *crumbNum1 = nullptr, *crumbLbl1 = nullptr, *crumbNum2 = nullptr, *crumbLbl2 = nullptr;
  GtkWidget *presetButtons[4] = {};
  GtkWidget *langTrad = nullptr, *langSimp = nullptr, *langJa = nullptr, *jaMode = nullptr;
  GtkWidget *methodRow = nullptr, *familyDrop = nullptr, *layoutDrop = nullptr;
  GtkWidget *styleRow = nullptr, *zhuyinSeg = nullptr, *btnSentence = nullptr, *btnBoBan = nullptr;
  GtkWidget *digitBox = nullptr, *digitSwitch = nullptr;
  GtkWidget *mixedBox = nullptr, *mixedSwitch = nullptr;
  GtkWidget *switchDrop = nullptr, *btnHoriz = nullptr, *btnVert = nullptr;
  GtkWidget *guardLabel = nullptr;

  GtkWidget *add = nullptr, *added = nullptr, *shortcut = nullptr, *inUse = nullptr;
  GtkWidget *hints = nullptr, *text = nullptr, *summaryLabel = nullptr, *done = nullptr;
  GtkWidget* marks[3] = {};
  int step = -1;
  bool addFailed = false;
  bool syncing = false;
  bool dirty = false;
  bool pendingWrite = false;
  WelcomeDirection dir;
};

void FlushWelcomeConfig(Welcome* w) {
  if (!w->dirty && !w->pendingWrite) return;
  bool allOk = true;
  for (const auto& [k, v] : WelcomeConfigUpdates(w->dir)) {
    if (!WriteConfig(k.c_str(), v.c_str())) allOk = false;
  }
  w->pendingWrite = !allOk;
  if (allOk) w->dirty = false;
}

GtkWidget* KeycapLabel(const std::string& text) {
  GtkWidget* label = gtk_label_new(text.c_str());
  gtk_widget_add_css_class(label, "pk-keycap");
  return label;
}

GtkWidget* TextHint(const std::string& key, const std::string& labelText) {
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(box), KeycapLabel(key));
  GtkWidget* label = gtk_label_new(Interface::Tr(labelText.c_str()));
  gtk_widget_add_css_class(label, "dim-label");
  gtk_widget_add_css_class(label, "caption");
  gtk_box_append(GTK_BOX(box), label);
  return box;
}

void RebuildWelcomeHints(Welcome* w) {
  while (GtkWidget* child = gtk_widget_get_first_child(w->hints)) gtk_box_remove(GTK_BOX(w->hints), child);
  for (const auto& h : WelcomeTryHints(w->dir)) {
    gtk_box_append(GTK_BOX(w->hints), TextHint(h.key, h.label));
  }
  gtk_label_set_text(GTK_LABEL(w->summaryLabel), WelcomeDirectionSummary(w->dir, Interface::Tr).c_str());
}

void SyncWelcomeDirectionUI(Welcome* w) {
  w->syncing = true;
  int preset = MatchWelcomePreset(w->dir);
  for (int i = 0; i < 4; ++i) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->presetButtons[i]), i == preset);
  }
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->langTrad), w->dir.traditional);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->langSimp), w->dir.simplified);
  bool jaOn = w->dir.hasJapanese();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->langJa), jaOn);
  gtk_widget_set_visible(w->jaMode, jaOn);
  if (jaOn) {
    guint jaIdx = w->dir.japanese == "注音" ? 1 : (w->dir.japanese == "かな" ? 2 : 0);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(w->jaMode), jaIdx);
  }
  bool hasChinese = w->dir.hasChinese();
  gtk_widget_set_visible(w->methodRow, hasChinese);
  gtk_widget_set_visible(w->styleRow, hasChinese);
  if (hasChinese) {
    int fam = LayoutFamilyOf(w->dir.layout);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(w->familyDrop), static_cast<guint>(fam));
    const auto& layouts = LayoutsForFamily(fam);
    GtkStringList* model = gtk_string_list_new(nullptr);
    guint selIdx = 0;
    for (size_t i = 0; i < layouts.size(); ++i) {
      gtk_string_list_append(model, layouts[i]);
      if (w->dir.layout == layouts[i]) selIdx = static_cast<guint>(i);
    }
    gtk_drop_down_set_model(GTK_DROP_DOWN(w->layoutDrop), G_LIST_MODEL(model));
    g_object_unref(model);
    gtk_drop_down_set_selected(GTK_DROP_DOWN(w->layoutDrop), selIdx);

    bool isZh = w->dir.isZhuyin();
    const char* styleSrc = isZh ? "注音手感" : "拼音手感";
    g_object_set_data_full(G_OBJECT(w->styleRow), "source-title", g_strdup(styleSrc), g_free);
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(w->styleRow), Interface::Tr(styleSrc));
    gtk_widget_set_visible(w->zhuyinSeg, isZh);
    gtk_widget_set_visible(w->digitBox, !isZh);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->btnSentence), !w->dir.boBan);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->btnBoBan), w->dir.boBan);
    gtk_switch_set_active(GTK_SWITCH(w->digitSwitch), w->dir.digitPicks);
    bool mixedDisabled = isZh && w->dir.boBan;
    const char* styleSubSrc = mixedDisabled ? "" : "習慣手動切換中英時，可關閉「中英混打」";
    g_object_set_data_full(G_OBJECT(w->styleRow), "source-subtitle", g_strdup(styleSubSrc), g_free);
    adw_action_row_set_subtitle(ADW_ACTION_ROW(w->styleRow), *styleSubSrc ? Interface::Tr(styleSubSrc) : "");
    gtk_widget_set_sensitive(w->mixedBox, !mixedDisabled);
    gtk_switch_set_active(GTK_SWITCH(w->mixedSwitch), !mixedDisabled && w->dir.mixedInput);
  }
  gtk_drop_down_set_selected(GTK_DROP_DOWN(w->switchDrop), static_cast<guint>(w->dir.switchKey));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->btnHoriz), !w->dir.vertical);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w->btnVert), w->dir.vertical);
  RebuildWelcomeHints(w);
  w->syncing = false;
}

// A step's mark: done, the step to do now, or not yet.
void SetMark(GtkWidget* mark, int step, int row) {
  gtk_label_set_text(GTK_LABEL(mark), step > row ? "✓" : step == row ? "●" : "○");
  for (const char* style : {"success", "accent", "dim-label"}) gtk_widget_remove_css_class(mark, style);
  gtk_widget_add_css_class(mark, step > row ? "success" : step == row ? "accent" : "dim-label");
}

void RefreshWelcome(Welcome* welcome) {
  if (welcome->pendingWrite) FlushWelcomeConfig(welcome);
  std::optional<InputMethodGroup> group = CurrentGroup();
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(gtk_text_view_get_buffer(GTK_TEXT_VIEW(welcome->text)), &start, &end);
  bool added = InputMethodAdded(group), tried = !gtk_text_iter_equal(&start, &end);
  int step = WelcomeStep(added, added && InputMethodInUse(), tried);
  gtk_label_set_text(GTK_LABEL(welcome->added), Interface::Tr(added ? "已加入" : !group ? "Fcitx5 沒有執行" : "請重新啟動 Fcitx5"));
  gtk_widget_set_visible(welcome->added, step > 0 || !group || welcome->addFailed);
  gtk_widget_set_visible(welcome->add, step == 0 && group && !welcome->addFailed);
  if (step == welcome->step) return;
  welcome->step = step;
  for (int row = 0; row < 3; row++) SetMark(welcome->marks[row], step, row);
  gtk_widget_set_visible(welcome->shortcut, step <= 1);
  gtk_widget_set_visible(welcome->inUse, step > 1);
  gtk_widget_set_opacity(welcome->shortcut, step == 1 ? 1 : 0.55);
  gtk_widget_set_opacity(welcome->hints, step >= 2 ? 1 : 0.72);
  gtk_widget_set_opacity(welcome->text, step >= 2 ? 1 : 0.72);
  gtk_widget_set_sensitive(welcome->text, step >= 1);
  bool ready = step >= 2;
  gtk_button_set_label(GTK_BUTTON(welcome->done), Interface::Tr(ready ? "完成" : "稍後再試"));
  if (ready) gtk_widget_add_css_class(welcome->done, "suggested-action");
  else gtk_widget_remove_css_class(welcome->done, "suggested-action");
  if (step == 2 && std::string_view(gtk_stack_get_visible_child_name(GTK_STACK(welcome->stack))) == "enable") {
    gtk_widget_grab_focus(welcome->text);
  }
}

GtkWidget* Mark() {
  GtkWidget* mark = gtk_label_new("○");
  gtk_widget_set_size_request(mark, 20, -1);
  return mark;
}

GtkWidget* ActionRow(const char* title, GtkWidget* mark) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  adw_action_row_add_prefix(ADW_ACTION_ROW(row), mark);
  return row;
}

void InstallWelcomeCss() {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  GtkCssProvider* css = gtk_css_provider_new();
  gtk_css_provider_load_from_string(css,
      ".pk-preset { padding: 12px 14px; border-radius: 10px; font-weight: normal;"
      "  background: alpha(currentColor, 0.045); border: 1.5px solid alpha(currentColor, 0.13); box-shadow: none; }"
      ".pk-preset:hover { background: alpha(currentColor, 0.08); border-color: alpha(currentColor, 0.24); }"
      ".pk-preset:checked { background: alpha(#14806f, 0.16); border: 1.5px solid #1aa08b; color: inherit; box-shadow: none; }"
      ".pk-preset-glyph { min-width: 34px; min-height: 34px; border-radius: 8px; font-weight: 700; font-size: 15px;"
      "  background: alpha(currentColor, 0.09); }"
      ".pk-preset:checked .pk-preset-glyph { background: #14806f; color: white; }"
      ".pk-chip { padding: 5px 12px; border-radius: 7px; font-weight: 500;"
      "  background: alpha(currentColor, 0.05); border: 1px solid alpha(currentColor, 0.16); box-shadow: none; }"
      ".pk-chip:checked { background: alpha(#14806f, 0.18); border-color: #1aa08b; color: inherit; box-shadow: none; }"
      ".pk-crumb-num { min-width: 18px; min-height: 18px; border-radius: 999px; font-size: 11px; font-weight: 700;"
      "  background: alpha(currentColor, 0.12); }"
      ".pk-crumb-num.active { background: #14806f; color: white; }"
      ".pk-crumb-num.done { background: #26a269; color: white; }"
      ".pk-version-pill { padding: 2px 9px; border-radius: 999px; font-weight: 600; font-size: 12px;"
      "  background: alpha(#14806f, 0.16); border: 1px solid alpha(#14806f, 0.28); color: #199c87; }"
      ".pk-keycap { padding: 2px 7px; border-radius: 5px; font-size: 11px; font-weight: 600;"
      "  background: alpha(currentColor, 0.09); border: 1px solid alpha(currentColor, 0.18); }"
      ".pk-try-frame { border-radius: 10px; border: 1px solid alpha(currentColor, 0.18);"
      "  background: alpha(currentColor, 0.03); }"
      ".pk-try-frame textview { background: transparent; }"
      ".pk-link-btn { padding: 6px 10px; margin-left: -10px; }"
      ".pk-whatsnew-row { padding-top: 4px; padding-bottom: 4px; }");
  gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(css);
}

// The frame of the windows shown after installing and updating.
GtkWidget* NewOnboardingWindow(GtkApplication* app, GtkWidget* content) {
  GtkWidget* view = adw_toolbar_view_new();
  GtkWidget* bar = adw_header_bar_new();
  adw_header_bar_set_show_title(ADW_HEADER_BAR(bar), false);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), bar);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), content);
  GtkWidget* window = adw_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), "Project Key");
  gtk_window_set_icon_name(GTK_WINDOW(window), "fcitx-projectkey");
  gtk_window_set_default_size(GTK_WINDOW(window), 580, -1);
  gtk_window_set_resizable(GTK_WINDOW(window), false);
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), view);
  return window;
}

// Keeps a changed direction to be saved on leaving the page, and shows what it implies.
void WelcomeChanged(Welcome* w) {
  w->dirty = true;
  SyncWelcomeDirectionUI(w);
}

void SetWelcomeGuard(Welcome* w, const char* message) {
  gtk_label_set_text(GTK_LABEL(w->guardLabel), message);
  gtk_widget_set_visible(w->guardLabel, *message);
}

// 套用並繼續 and 調整方向: between the two steps.
void ShowWelcomeEnable(GtkButton*, gpointer data) {
  auto* w = static_cast<Welcome*>(data);
  FlushWelcomeConfig(w);
  RebuildWelcomeHints(w);
  gtk_stack_set_visible_child_name(GTK_STACK(w->stack), "enable");
  gtk_label_set_text(GTK_LABEL(w->crumbNum1), "✓");
  gtk_widget_remove_css_class(w->crumbNum1, "active");
  gtk_widget_add_css_class(w->crumbNum1, "done");
  gtk_widget_add_css_class(w->crumbLbl1, "dim-label");
  gtk_widget_add_css_class(w->crumbNum2, "active");
  gtk_widget_remove_css_class(w->crumbLbl2, "dim-label");
  if (w->step == 2) gtk_widget_grab_focus(w->text);
}

void ShowWelcomeDirection(GtkButton*, gpointer data) {
  auto* w = static_cast<Welcome*>(data);
  gtk_stack_set_visible_child_name(GTK_STACK(w->stack), "direction");
  gtk_label_set_text(GTK_LABEL(w->crumbNum1), "1");
  gtk_widget_remove_css_class(w->crumbNum1, "done");
  gtk_widget_add_css_class(w->crumbNum1, "active");
  gtk_widget_remove_css_class(w->crumbLbl1, "dim-label");
  gtk_widget_remove_css_class(w->crumbNum2, "active");
  gtk_widget_add_css_class(w->crumbLbl2, "dim-label");
}

GtkWidget* WelcomeHeader(Welcome* welcome) {
  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget* icon = gtk_image_new_from_icon_name("fcitx-projectkey");
  gtk_image_set_pixel_size(GTK_IMAGE(icon), 44);
  gtk_box_append(GTK_BOX(header), icon);
  GtkWidget* titleBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  GtkWidget* title = gtk_label_new("Project Key");
  gtk_widget_add_css_class(title, "title-2");
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_box_append(GTK_BOX(titleBox), title);
  GtkWidget* crumbRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  welcome->crumbNum1 = gtk_label_new("1");
  gtk_widget_add_css_class(welcome->crumbNum1, "pk-crumb-num");
  gtk_widget_add_css_class(welcome->crumbNum1, "active");
  welcome->crumbLbl1 = gtk_label_new("使用方向");
  gtk_widget_add_css_class(welcome->crumbLbl1, "caption");
  GtkWidget* crumbSep = DimLabel("›");
  gtk_widget_add_css_class(crumbSep, "caption");
  welcome->crumbNum2 = gtk_label_new("2");
  gtk_widget_add_css_class(welcome->crumbNum2, "pk-crumb-num");
  welcome->crumbLbl2 = DimLabel("啟用與試打");
  gtk_widget_add_css_class(welcome->crumbLbl2, "caption");
  for (GtkWidget* w : {welcome->crumbNum1, welcome->crumbLbl1, crumbSep, welcome->crumbNum2, welcome->crumbLbl2}) {
    gtk_box_append(GTK_BOX(crumbRow), w);
  }
  gtk_box_append(GTK_BOX(titleBox), crumbRow);
  gtk_widget_set_hexpand(titleBox, true);
  gtk_box_append(GTK_BOX(header), titleBox);
  gtk_box_append(GTK_BOX(header), LanguageChoice());
  return header;
}

// The directions to start from, one button each.
GtkWidget* WelcomePresets(Welcome* welcome) {
  GtkWidget* presetGrid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(presetGrid), 10);
  gtk_grid_set_column_spacing(GTK_GRID(presetGrid), 10);
  gtk_grid_set_column_homogeneous(GTK_GRID(presetGrid), true);
  for (int i = 0; i < 4; ++i) {
    GtkWidget* btn = gtk_toggle_button_new();
    gtk_widget_add_css_class(btn, "pk-preset");
    GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget* glyph = gtk_label_new(kWelcomePresets[i].glyph);
    gtk_widget_add_css_class(glyph, "pk-preset-glyph");
    gtk_widget_set_valign(glyph, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(inner), glyph);
    GtkWidget* meta = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    GtkWidget* name = gtk_label_new(kWelcomePresets[i].title);
    gtk_widget_add_css_class(name, "heading");
    gtk_label_set_xalign(GTK_LABEL(name), 0);
    GtkWidget* desc = DimLabel(kWelcomePresets[i].detail);
    gtk_widget_add_css_class(desc, "caption");
    gtk_label_set_xalign(GTK_LABEL(desc), 0);
    gtk_box_append(GTK_BOX(meta), name);
    gtk_box_append(GTK_BOX(meta), desc);
    gtk_box_append(GTK_BOX(inner), meta);
    gtk_button_set_child(GTK_BUTTON(btn), inner);
    welcome->presetButtons[i] = btn;
    gtk_grid_attach(GTK_GRID(presetGrid), btn, i % 2, i / 2, 1, 1);
    g_object_set_data(G_OBJECT(btn), "preset", GINT_TO_POINTER(i));
    g_signal_connect(btn, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
      auto* w = static_cast<Welcome*>(data);
      if (w->syncing || !gtk_toggle_button_get_active(b)) return;
      ApplyWelcomePreset(w->dir, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "preset")));
      SetWelcomeGuard(w, "");
      WelcomeChanged(w);
    }), welcome);
  }
  return presetGrid;
}

// Input languages (two-line layout aligned with AdwActionRow's 12px inset)
GtkWidget* WelcomeLanguages(Welcome* welcome) {
  GtkWidget* langRow = adw_preferences_row_new();
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(langRow), false);
  GtkWidget* langOuter = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_top(langOuter, 12);
  gtk_widget_set_margin_bottom(langOuter, 12);
  gtk_widget_set_margin_start(langOuter, 12);
  gtk_widget_set_margin_end(langOuter, 12);
  GtkWidget* langTitle = gtk_label_new("輸入語言");
  gtk_label_set_xalign(GTK_LABEL(langTitle), 0);
  gtk_box_append(GTK_BOX(langOuter), langTitle);
  GtkWidget* langBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  welcome->langTrad = gtk_toggle_button_new_with_label("繁體中文");
  welcome->langSimp = gtk_toggle_button_new_with_label("簡體中文");
  welcome->langJa = gtk_toggle_button_new_with_label("日文");
  for (GtkWidget* b : {welcome->langTrad, welcome->langSimp, welcome->langJa}) gtk_widget_add_css_class(b, "pk-chip");
  const char* jaModes[] = {"羅馬字", "注音", "JIS かな", nullptr};
  welcome->jaMode = gtk_drop_down_new_from_strings(jaModes);
  for (GtkWidget* b : {welcome->langTrad, welcome->langSimp, welcome->langJa, welcome->jaMode}) {
    gtk_box_append(GTK_BOX(langBox), b);
  }
  gtk_box_append(GTK_BOX(langOuter), langBox);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(langRow), langOuter);
  return langRow;
}

// Chinese input method & layout
GtkWidget* WelcomeMethod(Welcome* welcome) {
  welcome->methodRow = adw_action_row_new();
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(welcome->methodRow), false);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(welcome->methodRow), "中文輸入方式");
  GtkWidget* methodBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_set_valign(methodBox, GTK_ALIGN_CENTER);
  const char* families[] = {"注音", "拼音（Beta）", "雙拼", nullptr};
  welcome->familyDrop = gtk_drop_down_new_from_strings(families);
  welcome->layoutDrop = gtk_drop_down_new(nullptr, nullptr);
  gtk_box_append(GTK_BOX(methodBox), welcome->familyDrop);
  gtk_box_append(GTK_BOX(methodBox), welcome->layoutDrop);
  adw_action_row_add_suffix(ADW_ACTION_ROW(welcome->methodRow), methodBox);
  return welcome->methodRow;
}

GtkWidget* WelcomeTypingStyle(Welcome* welcome) {
  welcome->styleRow = adw_action_row_new();
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(welcome->styleRow), false);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(welcome->styleRow), "注音手感");
  GtkWidget* styleBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_set_valign(styleBox, GTK_ALIGN_CENTER);
  welcome->zhuyinSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(welcome->zhuyinSeg, "linked");
  welcome->btnSentence = gtk_toggle_button_new_with_label("整句選字");
  welcome->btnBoBan = gtk_toggle_button_new_with_label("ㄅ半逐字");
  gtk_widget_add_css_class(welcome->btnSentence, "pk-chip");
  gtk_widget_add_css_class(welcome->btnBoBan, "pk-chip");
  gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(welcome->btnBoBan), GTK_TOGGLE_BUTTON(welcome->btnSentence));
  gtk_box_append(GTK_BOX(welcome->zhuyinSeg), welcome->btnSentence);
  gtk_box_append(GTK_BOX(welcome->zhuyinSeg), welcome->btnBoBan);
  gtk_box_append(GTK_BOX(styleBox), welcome->zhuyinSeg);

  welcome->digitBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  welcome->digitSwitch = gtk_switch_new();
  gtk_widget_set_valign(welcome->digitSwitch, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(welcome->digitBox), welcome->digitSwitch);
  gtk_box_append(GTK_BOX(welcome->digitBox), gtk_label_new("數字鍵選字"));
  gtk_box_append(GTK_BOX(styleBox), welcome->digitBox);

  welcome->mixedBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  welcome->mixedSwitch = gtk_switch_new();
  gtk_widget_set_valign(welcome->mixedSwitch, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(welcome->mixedBox), welcome->mixedSwitch);
  gtk_box_append(GTK_BOX(welcome->mixedBox), gtk_label_new("中英混打"));
  gtk_box_append(GTK_BOX(styleBox), welcome->mixedBox);
  adw_action_row_add_suffix(ADW_ACTION_ROW(welcome->styleRow), styleBox);
  return welcome->styleRow;
}

// Switch key & candidate orientation
GtkWidget* WelcomeSwitching(Welcome* welcome) {
  GtkWidget* switchOptRow = adw_action_row_new();
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(switchOptRow), false);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(switchOptRow), "切換與候選列");
  GtkWidget* switchOptBox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_valign(switchOptBox, GTK_ALIGN_CENTER);
  const char* switchKeys[] = {"單按 Shift 切換", "Caps Lock 切換", "Shift 與 Caps Lock", nullptr};
  welcome->switchDrop = gtk_drop_down_new_from_strings(switchKeys);
  GtkWidget* oriSeg = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(oriSeg, "linked");
  welcome->btnHoriz = gtk_toggle_button_new_with_label("橫式");
  welcome->btnVert = gtk_toggle_button_new_with_label("直式");
  gtk_widget_add_css_class(welcome->btnHoriz, "pk-chip");
  gtk_widget_add_css_class(welcome->btnVert, "pk-chip");
  gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(welcome->btnVert), GTK_TOGGLE_BUTTON(welcome->btnHoriz));
  gtk_box_append(GTK_BOX(oriSeg), welcome->btnHoriz);
  gtk_box_append(GTK_BOX(oriSeg), welcome->btnVert);
  gtk_box_append(GTK_BOX(switchOptBox), welcome->switchDrop);
  gtk_box_append(GTK_BOX(switchOptBox), oriSeg);
  adw_action_row_add_suffix(ADW_ACTION_ROW(switchOptRow), switchOptBox);
  return switchOptRow;
}

// Step 1: the usage direction, from a preset and then its details.
GtkWidget* WelcomeDirectionPage(Welcome* welcome) {
  GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
  GtkWidget* headingRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* heading = gtk_label_new("先選一個最接近的使用方向");
  gtk_widget_add_css_class(heading, "heading");
  gtk_widget_set_hexpand(heading, true);
  gtk_label_set_xalign(GTK_LABEL(heading), 0);
  gtk_box_append(GTK_BOX(headingRow), heading);
  GtkWidget* note = DimLabel("之後隨時可在設定微調");
  gtk_widget_add_css_class(note, "caption");
  gtk_box_append(GTK_BOX(headingRow), note);
  gtk_box_append(GTK_BOX(page), headingRow);
  gtk_box_append(GTK_BOX(page), WelcomePresets(welcome));

  GtkWidget* fineGroup = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(fineGroup), "微調選項");
  gtk_widget_set_margin_top(fineGroup, 2);
  for (auto row : {WelcomeLanguages, WelcomeMethod, WelcomeTypingStyle, WelcomeSwitching}) {
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(fineGroup), row(welcome));
  }
  gtk_box_append(GTK_BOX(page), fineGroup);

  welcome->guardLabel = gtk_label_new("");
  gtk_widget_add_css_class(welcome->guardLabel, "warning");
  gtk_widget_add_css_class(welcome->guardLabel, "caption");
  gtk_label_set_xalign(GTK_LABEL(welcome->guardLabel), 1);
  gtk_widget_set_visible(welcome->guardLabel, false);
  gtk_box_append(GTK_BOX(page), welcome->guardLabel);

  GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_margin_top(footer, 4);
  GtkWidget* settings = gtk_button_new_with_label("設定…");
  gtk_widget_add_css_class(settings, "flat");
  gtk_widget_add_css_class(settings, "pk-link-btn");
  gtk_box_append(GTK_BOX(footer), settings);
  GtkWidget* nextBtn = gtk_button_new_with_label("套用並繼續");
  gtk_widget_add_css_class(nextBtn, "suggested-action");
  gtk_widget_set_hexpand(nextBtn, true);
  gtk_widget_set_halign(nextBtn, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(footer), nextBtn);
  gtk_box_append(GTK_BOX(page), footer);
  g_signal_connect(settings, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { OpenSelf(); }), nullptr);
  g_signal_connect(nextBtn, "clicked", G_CALLBACK(ShowWelcomeEnable), welcome);
  return page;
}

GtkWidget* WelcomeSteps(Welcome* welcome) {
  GtkWidget* steps = adw_preferences_group_new();
  for (GtkWidget*& mark : welcome->marks) mark = Mark();
  GtkWidget* addRow = ActionRow("加入輸入法", welcome->marks[0]);
  welcome->add = gtk_button_new_with_label("加入");
  gtk_widget_add_css_class(welcome->add, "suggested-action");
  gtk_widget_set_valign(welcome->add, GTK_ALIGN_CENTER);
  welcome->added = DimLabel("已加入");
  adw_action_row_add_suffix(ADW_ACTION_ROW(addRow), welcome->add);
  adw_action_row_add_suffix(ADW_ACTION_ROW(addRow), welcome->added);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(steps), addRow);

  GtkWidget* switchRow = ActionRow("切換到 Project Key", welcome->marks[1]);
  adw_action_row_set_subtitle(ADW_ACTION_ROW(switchRow), "按快捷鍵或從選單列切換");
  welcome->shortcut = gtk_shortcut_label_new("<Control>space");
  gtk_widget_set_valign(welcome->shortcut, GTK_ALIGN_CENTER);
  welcome->inUse = DimLabel("使用中");
  adw_action_row_add_suffix(ADW_ACTION_ROW(switchRow), welcome->shortcut);
  adw_action_row_add_suffix(ADW_ACTION_ROW(switchRow), welcome->inUse);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(steps), switchRow);

  GtkWidget* tryRow = ActionRow("試打", welcome->marks[2]);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(steps), tryRow);
  return steps;
}

GtkWidget* WelcomeTryBox(Welcome* welcome) {
  GtkWidget* tryBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  welcome->hints = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_box_append(GTK_BOX(tryBox), welcome->hints);
  welcome->text = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(welcome->text), GTK_WRAP_WORD_CHAR);
  gtk_text_view_set_left_margin(GTK_TEXT_VIEW(welcome->text), 12);
  gtk_text_view_set_right_margin(GTK_TEXT_VIEW(welcome->text), 12);
  gtk_text_view_set_top_margin(GTK_TEXT_VIEW(welcome->text), 10);
  gtk_text_view_set_bottom_margin(GTK_TEXT_VIEW(welcome->text), 10);
  GtkWidget* frame = gtk_frame_new(nullptr);
  gtk_widget_add_css_class(frame, "pk-try-frame");
  gtk_frame_set_child(GTK_FRAME(frame), welcome->text);
  gtk_widget_set_size_request(frame, -1, 86);
  gtk_box_append(GTK_BOX(tryBox), frame);
  welcome->summaryLabel = DimLabel("");
  gtk_widget_add_css_class(welcome->summaryLabel, "caption");
  gtk_label_set_xalign(GTK_LABEL(welcome->summaryLabel), 0);
  gtk_box_append(GTK_BOX(tryBox), welcome->summaryLabel);
  return tryBox;
}

// Step 2: enable, switch and try typing.
GtkWidget* WelcomeEnablePage(Welcome* welcome) {
  GtkWidget* page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 14);
  gtk_box_append(GTK_BOX(page), WelcomeSteps(welcome));
  gtk_box_append(GTK_BOX(page), WelcomeTryBox(welcome));

  GtkWidget* models = adw_preferences_group_new();
  GtkWidget* value = nullptr;
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(models), InfoRow("選字模型", &value, Interface::Label(InstalledModelsText()).c_str()));
  gtk_label_set_selectable(GTK_LABEL(value), false);
  g_object_set_data(G_OBJECT(value), "automatic", GINT_TO_POINTER(1));
  CheckForModels(GTK_LABEL(value));
  gtk_box_append(GTK_BOX(page), models);

  GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_margin_top(footer, 4);
  GtkWidget* backBtn = gtk_button_new_with_label("調整方向");
  gtk_widget_add_css_class(backBtn, "flat");
  gtk_widget_add_css_class(backBtn, "pk-link-btn");
  gtk_box_append(GTK_BOX(footer), backBtn);
  GtkWidget* settings = gtk_button_new_with_label("設定…");
  gtk_widget_add_css_class(settings, "flat");
  gtk_box_append(GTK_BOX(footer), settings);
  welcome->done = gtk_button_new_with_label("稍後再試");
  gtk_widget_set_hexpand(welcome->done, true);
  gtk_widget_set_halign(welcome->done, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(footer), welcome->done);
  gtk_box_append(GTK_BOX(page), footer);
  g_signal_connect(settings, "clicked", G_CALLBACK(+[](GtkButton*, gpointer) { OpenSelf(); }), nullptr);
  g_signal_connect(backBtn, "clicked", G_CALLBACK(ShowWelcomeDirection), welcome);
  return page;
}

void WelcomeLanguageToggled(GtkToggleButton* b, gpointer data) {
  auto* w = static_cast<Welcome*>(data);
  if (w->syncing) return;
  bool trad = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->langTrad));
  bool simp = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->langSimp));
  bool ja = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w->langJa));
  if (!trad && !simp && !ja) {
    w->syncing = true;
    gtk_toggle_button_set_active(b, true);
    w->syncing = false;
    SetWelcomeGuard(w, Interface::Tr("至少保留一種輸入語言"));
    return;
  }
  w->dir.traditional = trad;
  w->dir.simplified = simp;
  if (ja && !w->dir.hasJapanese()) w->dir.japanese = "羅馬字";
  if (!ja) w->dir.japanese = "關閉";
  SetWelcomeGuard(w, "");
  WelcomeChanged(w);
}

void ConnectWelcomeDirection(Welcome* welcome) {
  for (GtkWidget* language : {welcome->langTrad, welcome->langSimp, welcome->langJa}) {
    g_signal_connect(language, "toggled", G_CALLBACK(WelcomeLanguageToggled), welcome);
  }

  g_signal_connect(welcome->jaMode, "notify::selected", G_CALLBACK((+[](GtkDropDown* d, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing || !w->dir.hasJapanese()) return;
    static const char* vals[] = {"羅馬字", "注音", "かな"};
    guint idx = gtk_drop_down_get_selected(d);
    if (idx < 3) w->dir.japanese = vals[idx];
    WelcomeChanged(w);
  })), welcome);

  g_signal_connect(welcome->familyDrop, "notify::selected", G_CALLBACK(+[](GtkDropDown* d, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    int fam = static_cast<int>(gtk_drop_down_get_selected(d));
    const auto& layouts = LayoutsForFamily(fam);
    w->dir.layout = layouts.front();
    if (fam != 0) w->dir.boBan = false;
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->layoutDrop, "notify::selected", G_CALLBACK(+[](GtkDropDown* d, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    int fam = static_cast<int>(gtk_drop_down_get_selected(GTK_DROP_DOWN(w->familyDrop)));
    const auto& layouts = LayoutsForFamily(fam);
    guint idx = gtk_drop_down_get_selected(d);
    if (idx < layouts.size()) w->dir.layout = layouts[idx];
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->btnBoBan, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    w->dir.boBan = gtk_toggle_button_get_active(b);
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->digitSwitch, "notify::active", G_CALLBACK(+[](GtkSwitch* s, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    w->dir.digitPicks = gtk_switch_get_active(s);
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->mixedSwitch, "notify::active", G_CALLBACK(+[](GtkSwitch* s, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    w->dir.mixedInput = gtk_switch_get_active(s);
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->switchDrop, "notify::selected", G_CALLBACK(+[](GtkDropDown* d, GParamSpec*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    w->dir.switchKey = static_cast<int>(gtk_drop_down_get_selected(d));
    WelcomeChanged(w);
  }), welcome);

  g_signal_connect(welcome->btnVert, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (w->syncing) return;
    w->dir.vertical = gtk_toggle_button_get_active(b);
    WelcomeChanged(w);
  }), welcome);
}

}  // namespace

void ActivateWelcome(GtkApplication* app) {
  InstallWelcomeCss();
  auto* welcome = new Welcome;
  auto current = ReadConfig();
  welcome->dir = DirectionFromConfig([&](const char* k) {
    auto it = current.find(k);
    return it == current.end() ? std::string() : it->second;
  });

  GtkWidget* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
  gtk_widget_set_margin_top(outer, 4);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(outer, 24);

  gtk_box_append(GTK_BOX(outer), WelcomeHeader(welcome));

  welcome->stack = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(welcome->stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
  gtk_stack_set_transition_duration(GTK_STACK(welcome->stack), 220);
  gtk_stack_set_vhomogeneous(GTK_STACK(welcome->stack), false);
  gtk_stack_add_named(GTK_STACK(welcome->stack), WelcomeDirectionPage(welcome), "direction");
  gtk_stack_add_named(GTK_STACK(welcome->stack), WelcomeEnablePage(welcome), "enable");
  gtk_box_append(GTK_BOX(outer), welcome->stack);

  GtkWidget* window = NewOnboardingWindow(app, outer);
  welcome->window = window;
  ConnectWelcomeDirection(welcome);
  g_signal_connect(welcome->add, "clicked", G_CALLBACK(+[](GtkButton*, gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    std::optional<InputMethodGroup> group = CurrentGroup();
    if (group) AddInputMethod(*group);
    w->addFailed = !InputMethodAdded(CurrentGroup());
    FlushWelcomeConfig(w);
    RefreshWelcome(w);
  }), welcome);
  g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(welcome->text)), "changed",
                   G_CALLBACK(+[](GtkTextBuffer*, gpointer data) { RefreshWelcome(static_cast<Welcome*>(data)); }), welcome);
  g_signal_connect_swapped(welcome->done, "clicked", G_CALLBACK(gtk_window_close), window);

  guint poll = g_timeout_add(500, +[](gpointer data) -> gboolean {
    RefreshWelcome(static_cast<Welcome*>(data));
    return G_SOURCE_CONTINUE;
  }, welcome);
  g_object_set_data_full(G_OBJECT(window), "welcome", welcome, +[](gpointer data) { delete static_cast<Welcome*>(data); });
  g_object_set_data(G_OBJECT(window), "welcome-refresh", reinterpret_cast<gpointer>(+[](gpointer data) {
    auto* w = static_cast<Welcome*>(data);
    if (!w) return;
    SyncWelcomeDirectionUI(w);
    bool ready = w->step >= 2;
    gtk_button_set_label(GTK_BUTTON(w->done), Interface::Tr(ready ? "完成" : "稍後再試"));
  }));
  g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget*, gpointer poll) {
    g_source_remove(GPOINTER_TO_UINT(poll));
    WelcomeState st = ReadWelcomeState();
    st.lastSeenVersion = PROJECTKEY_VERSION;
    WriteWelcomeState(st);
  }), GUINT_TO_POINTER(poll));

  TranslateWidgets(window);
  SyncWelcomeDirectionUI(welcome);
  RefreshWelcome(welcome);
  gtk_window_present(GTK_WINDOW(window));
}

namespace {

struct WhatsNewUI {
  WhatsNewDigest digest;
  GtkWidget* listBox = nullptr;
  GtkWidget* btnLocal = nullptr;
  GtkWidget* btnAll = nullptr;
  GtkWidget* autoShow = nullptr;
  bool localOnly = true;
  bool autoShowEnabled = true;
};

void PopulateWhatsNewList(WhatsNewUI* ui) {
  while (GtkWidget* child = gtk_widget_get_first_child(ui->listBox)) gtk_box_remove(GTK_BOX(ui->listBox), child);
  for (const auto& sec : ui->digest.sections) {
    std::vector<const WhatsNewEntry*> shown;
    for (const auto& item : sec.items) {
      if (!ui->localOnly || item.local) shown.push_back(&item);
    }
    if (shown.empty()) continue;
    GtkWidget* heading = gtk_label_new(sec.title.c_str());
    gtk_widget_add_css_class(heading, "heading");
    gtk_label_set_xalign(GTK_LABEL(heading), 0);
    gtk_widget_set_margin_top(heading, 4);
    gtk_box_append(GTK_BOX(ui->listBox), heading);
    for (const auto* item : shown) {
      std::string text = "• " + item->title + (item->detail.empty() ? "" : ("：" + item->detail));
      GtkWidget* row = gtk_label_new(text.c_str());
      gtk_label_set_xalign(GTK_LABEL(row), 0);
      gtk_label_set_wrap(GTK_LABEL(row), true);
      gtk_widget_add_css_class(row, "dim-label");
      gtk_box_append(GTK_BOX(ui->listBox), row);
    }
  }
}

GtkWidget* WhatsNewHeader(const WhatsNewDigest& digest) {
  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget* icon = gtk_image_new_from_icon_name("fcitx-projectkey");
  gtk_image_set_pixel_size(GTK_IMAGE(icon), 44);
  gtk_box_append(GTK_BOX(header), icon);
  GtkWidget* titleCol = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget* titleRow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget* title = gtk_label_new("已更新至 Project Key");
  gtk_widget_add_css_class(title, "title-3");
  gtk_box_append(GTK_BOX(titleRow), title);
  std::string badgeText = digest.versionBadge.empty() ? ("v" + std::string(PROJECTKEY_VERSION)) : digest.versionBadge;
  GtkWidget* badge = gtk_label_new(badgeText.c_str());
  gtk_widget_add_css_class(badge, "pk-version-pill");
  gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
  gtk_box_append(GTK_BOX(titleRow), badge);
  gtk_box_append(GTK_BOX(titleCol), titleRow);
  std::string subText;
  if (digest.releaseCount > 1) {
    subText = Interface::Format("涵蓋 %s 個版本更新", std::to_string(digest.releaseCount));
  } else if (!digest.fromVersion.empty()) {
    subText = Interface::Format("從 %s 升級", digest.fromVersion);
  }
  if (!digest.date.empty()) subText += (subText.empty() ? "" : " · ") + digest.date;
  if (!subText.empty()) {
    GtkWidget* sub = DimLabel(subText.c_str());
    gtk_widget_add_css_class(sub, "caption");
    gtk_label_set_xalign(GTK_LABEL(sub), 0);
    gtk_box_append(GTK_BOX(titleCol), sub);
  }
  gtk_box_append(GTK_BOX(header), titleCol);
  return header;
}

GtkWidget* WhatsNewHighlights(const WhatsNewDigest& digest) {
  GtkWidget* hlGroup = adw_preferences_group_new();
  if (digest.highlights.empty()) {
    GtkWidget* emptyRow = adw_action_row_new();
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(emptyRow), "本次更新沒有可顯示的摘要。");
    adw_preferences_group_add(ADW_PREFERENCES_GROUP(hlGroup), emptyRow);
  } else {
    for (const auto& h : digest.highlights) {
      GtkWidget* row = adw_action_row_new();
      gtk_widget_add_css_class(row, "pk-whatsnew-row");
      adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), false);
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), h.title.c_str());
      if (!h.detail.empty()) adw_action_row_set_subtitle(ADW_ACTION_ROW(row), h.detail.c_str());
      const char* iconName = h.isFix ? "object-select-symbolic" : "input-keyboard-symbolic";
      adw_action_row_add_prefix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name(iconName));
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(hlGroup), row);
    }
  }
  return hlGroup;
}

// Collapsible full changelog drawer
GtkWidget* WhatsNewDetails(WhatsNewUI* ui) {
  GtkWidget* detailsGroup = adw_preferences_group_new();
  GtkWidget* expander = adw_expander_row_new();
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(expander), false);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(expander), "查看完整修正與改進");
  std::string countStr = ui->digest.localItemCount < ui->digest.totalItemCount
      ? Interface::Format("本機 %s 項 · 共 %s 項", std::to_string(ui->digest.localItemCount), std::to_string(ui->digest.totalItemCount))
      : Interface::Format("%s 項", std::to_string(ui->digest.totalItemCount));
  adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(expander), countStr.c_str());

  GtkWidget* drawer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_top, gtk_widget_set_margin_bottom}) margin(drawer, 12);
  GtkWidget* toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  ui->btnLocal = gtk_toggle_button_new_with_label((std::string(Interface::Tr("共通與本機")) + " " + std::to_string(ui->digest.localItemCount)).c_str());
  ui->btnAll = gtk_toggle_button_new_with_label((std::string(Interface::Tr("全部平台")) + " " + std::to_string(ui->digest.totalItemCount)).c_str());
  gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(ui->btnAll), GTK_TOGGLE_BUTTON(ui->btnLocal));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(ui->btnLocal), true);
  gtk_box_append(GTK_BOX(toolbar), ui->btnLocal);
  gtk_box_append(GTK_BOX(toolbar), ui->btnAll);
  if (!ui->digest.url.empty() && ui->digest.url.rfind("https://", 0) == 0) {
    GtkWidget* link = gtk_link_button_new_with_label(ui->digest.url.c_str(), Interface::Tr("在 GitHub 查看完整發行說明"));
    gtk_widget_set_hexpand(link, true);
    gtk_widget_set_halign(link, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(toolbar), link);
  }
  gtk_box_append(GTK_BOX(drawer), toolbar);

  GtkWidget* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 220);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), true);
  ui->listBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_bottom(ui->listBox, 8);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), ui->listBox);
  gtk_box_append(GTK_BOX(drawer), scroll);
  adw_expander_row_add_row(ADW_EXPANDER_ROW(expander), drawer);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(detailsGroup), expander);

  g_signal_connect(ui->btnLocal, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
    if (!gtk_toggle_button_get_active(b)) return;
    auto* u = static_cast<WhatsNewUI*>(data);
    u->localOnly = true;
    PopulateWhatsNewList(u);
  }), ui);
  g_signal_connect(ui->btnAll, "toggled", G_CALLBACK(+[](GtkToggleButton* b, gpointer data) {
    if (!gtk_toggle_button_get_active(b)) return;
    auto* u = static_cast<WhatsNewUI*>(data);
    u->localOnly = false;
    PopulateWhatsNewList(u);
  }), ui);
  PopulateWhatsNewList(ui);
  return detailsGroup;
}

}  // namespace

void ActivateWhatsNew(GtkApplication* app) {
  InstallWelcomeCss();
  WelcomeState st = ReadWelcomeState();
  auto* ui = new WhatsNewUI;
  ui->autoShowEnabled = st.showWhatsNewOnUpdate;
  ui->digest = BuildWhatsNewDigest(LoadBundledChangelog(), st.lastSeenVersion, PROJECTKEY_VERSION, "Linux");

  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
  gtk_widget_set_margin_top(content, 4);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(content, 24);

  gtk_box_append(GTK_BOX(content), WhatsNewHeader(ui->digest));

  if (!ui->digest.summary.empty()) {
    GtkWidget* summary = gtk_label_new(ui->digest.summary.c_str());
    gtk_label_set_xalign(GTK_LABEL(summary), 0);
    gtk_label_set_wrap(GTK_LABEL(summary), true);
    gtk_widget_add_css_class(summary, "dim-label");
    gtk_box_append(GTK_BOX(content), summary);
  }

  gtk_box_append(GTK_BOX(content), WhatsNewHighlights(ui->digest));

  if (ui->digest.totalItemCount > 0) gtk_box_append(GTK_BOX(content), WhatsNewDetails(ui));

  // Footer
  GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  gtk_widget_set_margin_top(footer, 4);
  ui->autoShow = gtk_check_button_new_with_label("更新後自動顯示");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(ui->autoShow), ui->autoShowEnabled);
  gtk_widget_set_hexpand(ui->autoShow, true);
  gtk_widget_set_halign(ui->autoShow, GTK_ALIGN_START);
  g_signal_connect(ui->autoShow, "toggled", G_CALLBACK(+[](GtkCheckButton* b, gpointer data) {
    static_cast<WhatsNewUI*>(data)->autoShowEnabled = gtk_check_button_get_active(b);
  }), ui);
  gtk_box_append(GTK_BOX(footer), ui->autoShow);
  GtkWidget* settingsBtn = gtk_button_new_with_label("偏好設定…");
  gtk_widget_add_css_class(settingsBtn, "flat");
  gtk_box_append(GTK_BOX(footer), settingsBtn);
  GtkWidget* okBtn = gtk_button_new_with_label("知道了");
  gtk_widget_add_css_class(okBtn, "suggested-action");
  gtk_box_append(GTK_BOX(footer), okBtn);
  gtk_box_append(GTK_BOX(content), footer);

  GtkWidget* window = NewOnboardingWindow(app, content);

  g_signal_connect(settingsBtn, "clicked", G_CALLBACK((+[](GtkButton*, gpointer) { OpenSelf(); })), nullptr);
  g_signal_connect_swapped(okBtn, "clicked", G_CALLBACK(gtk_window_close), window);
  g_object_set_data_full(G_OBJECT(window), "whatsnew", ui, +[](gpointer data) { delete static_cast<WhatsNewUI*>(data); });
  g_signal_connect(window, "destroy", G_CALLBACK(+[](GtkWidget* win, gpointer) {
    auto* u = static_cast<WhatsNewUI*>(g_object_get_data(G_OBJECT(win), "whatsnew"));
    WelcomeState next = ReadWelcomeState();
    next.lastSeenVersion = PROJECTKEY_VERSION;
    if (u) next.showWhatsNewOnUpdate = u->autoShowEnabled;
    WriteWelcomeState(next);
  }), nullptr);

  TranslateWidgets(window);
  gtk_window_present(GTK_WINDOW(window));
}
