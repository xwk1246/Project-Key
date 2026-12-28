#include <algorithm>
#include <cstring>
#include <functional>
#include <type_traits>

#include "model/LearningRecords.h"
#include "Gtk.h"

namespace {

namespace LearningRecords = ProjectKey::LearningRecords;

// 學習紀錄: what the addon learned, listed from its files and deleted from them
// (core/engine/model/LearningRecords.h); the addon reads a changed file again on its own.
struct LearningDialog {
  std::filesystem::path folder = UserData();
  std::vector<LearningRecords::Choice> choices;
  std::vector<LearningRecords::Typed> typed;
  GtkWidget* pages;    // an AdwViewStack: "choices", "typed"
  GtkListBox* lists[2];
  GtkWidget* empty[2];  // shown for a list with no rows
  GtkEditable* search;
  GtkWidget* deleteMatches;
  AdwToastOverlay* toasts;
};

// Of the most typed, only so many are listed; the search finds the rest.
constexpr size_t kTypedListed = 200;

std::string ReadingText(std::string reading) {
  std::replace(reading.begin(), reading.end(), '-', ' ');
  return reading;
}

bool Matches(const LearningRecords::Choice& choice, const std::string& query) {
  return choice.word.find(query) != std::string::npos || ReadingText(choice.reading).find(query) != std::string::npos;
}
bool Matches(const LearningRecords::Typed& typed, const std::string& query) { return typed.text.find(query) != std::string::npos; }

bool ShowingTyped(LearningDialog* ui) { return g_str_equal(adw_view_stack_get_visible_child_name(ADW_VIEW_STACK(ui->pages)), "typed"); }

void ShowEmpty(LearningDialog* ui) {
  for (int i = 0; i < 2; i++) {
    bool rows = gtk_list_box_get_row_at_index(ui->lists[i], 0);
    gtk_widget_set_visible(GTK_WIDGET(ui->lists[i]), rows);
    gtk_widget_set_visible(ui->empty[i], !rows);
  }
}

// Deletes from the files, then from what is kept here; false, with a toast, when the files could not be written.
template <class Record>
bool ForgetRecords(LearningDialog* ui, const std::vector<Record>& records) {
  bool forgotten;
  if constexpr (std::is_same_v<Record, LearningRecords::Choice>) {
    forgotten = LearningRecords::ForgetChoices(ui->folder, records);
  } else {
    std::vector<std::string> triples;
    for (const auto& typed : records) triples.push_back(typed.triple);
    forgotten = LearningRecords::ForgetTyped(ui->folder, triples);
  }
  if (!forgotten) {
    adw_toast_overlay_add_toast(ui->toasts, adw_toast_new(Interface::Tr("無法刪除")));
    return false;
  }
  ui->choices = LearningRecords::Choices(ui->folder);
  ui->typed = LearningRecords::TypedText(ui->folder);
  return true;
}

GtkWidget* RecordRow(LearningDialog* ui, const std::string& title, const std::string& subtitle, const char* tag,
                     std::function<bool()> forget) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_use_markup(ADW_PREFERENCES_ROW(row), false);  // what was typed, not markup
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title.c_str());
  adw_action_row_set_subtitle(ADW_ACTION_ROW(row), subtitle.c_str());
  if (tag) {
    GtkWidget* label = gtk_label_new(tag);
    gtk_widget_add_css_class(label, "caption");
    gtk_widget_add_css_class(label, "dim-label");
    adw_action_row_add_suffix(ADW_ACTION_ROW(row), label);
  }
  GtkWidget* remove = gtk_button_new_from_icon_name("user-trash-symbolic");
  gtk_widget_add_css_class(remove, "flat");
  gtk_widget_set_valign(remove, GTK_ALIGN_CENTER);
  gtk_widget_set_tooltip_text(remove, Interface::Tr("刪除"));
  gtk_accessible_update_property(GTK_ACCESSIBLE(remove), GTK_ACCESSIBLE_PROPERTY_LABEL, Interface::Tr("刪除"), -1);
  auto* action = new std::function<bool()>(std::move(forget));
  g_object_set_data_full(G_OBJECT(remove), "forget", action, +[](gpointer data) { delete static_cast<std::function<bool()>*>(data); });
  // Only the row goes, so the list keeps its scroll position.
  g_signal_connect(remove, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
    if (!(*static_cast<std::function<bool()>*>(g_object_get_data(G_OBJECT(button), "forget")))()) return;
    GtkWidget* row = gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_LIST_BOX_ROW);
    gtk_list_box_remove(GTK_LIST_BOX(gtk_widget_get_parent(row)), row);
    ShowEmpty(static_cast<LearningDialog*>(data));
  }), ui);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);
  return row;
}

void FillLearning(LearningDialog* ui) {
  std::string query = gtk_editable_get_text(ui->search);
  for (GtkListBox* list : ui->lists) gtk_list_box_remove_all(list);
  size_t matches[2] = {0, 0};
  for (const auto& choice : ui->choices) {
    if (!Matches(choice, query)) continue;
    matches[0]++;
    gtk_list_box_append(ui->lists[0], RecordRow(ui, choice.word, ReadingText(choice.reading), choice.newWord ? Interface::Tr("新詞") : nullptr,
                                                [ui, choice] { return ForgetRecords(ui, std::vector{choice}); }));
  }
  for (const auto& typed : ui->typed) {
    if (!Matches(typed, query)) continue;
    if (matches[1]++ >= kTypedListed) continue;
    std::string count = Interface::Tr("%s 次");
    count.replace(count.find("%s"), 2, std::to_string(typed.count));
    const char* tag = typed.start ? Interface::Tr("句首") : typed.end ? Interface::Tr("句尾") : nullptr;
    gtk_list_box_append(ui->lists[1], RecordRow(ui, typed.text, count, tag, [ui, typed] { return ForgetRecords(ui, std::vector{typed}); }));
  }
  ShowEmpty(ui);
  gtk_widget_set_sensitive(ui->deleteMatches, !query.empty() && matches[ShowingTyped(ui)] > 0);
}

void DeleteMatches(LearningDialog* ui, GtkWidget* button) {
  std::string query = gtk_editable_get_text(ui->search);
  size_t count = 0;
  if (ShowingTyped(ui)) {
    count = std::count_if(ui->typed.begin(), ui->typed.end(), [&](const auto& typed) { return Matches(typed, query); });
  } else {
    count = std::count_if(ui->choices.begin(), ui->choices.end(), [&](const auto& choice) { return Matches(choice, query); });
  }
  std::string title = Interface::Tr("刪除 %s 筆項目？");
  title.replace(title.find("%s"), 2, std::to_string(count));
  AdwDialog* dialog = adw_alert_dialog_new(title.c_str(), Interface::Tr("此操作無法復原。"));
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "delete", Interface::Tr("刪除"), nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "delete", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
    if (!g_str_equal(response, "delete")) return;
    auto* ui = static_cast<LearningDialog*>(data);
    std::string query = gtk_editable_get_text(ui->search);
    if (ShowingTyped(ui)) {
      std::vector<LearningRecords::Typed> matched;
      std::copy_if(ui->typed.begin(), ui->typed.end(), std::back_inserter(matched), [&](const auto& typed) { return Matches(typed, query); });
      if (ForgetRecords(ui, matched)) FillLearning(ui);
    } else {
      std::vector<LearningRecords::Choice> matched;
      std::copy_if(ui->choices.begin(), ui->choices.end(), std::back_inserter(matched), [&](const auto& choice) { return Matches(choice, query); });
      if (ForgetRecords(ui, matched)) FillLearning(ui);
    }
  }), ui);
  adw_dialog_present(dialog, button);
}

void ClearLearning(LearningDialog* ui, GtkWidget* button) {
  AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr("清除所有學習紀錄？"), Interface::Tr("此操作無法復原。"));
  adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "clear", Interface::Tr("清除"), nullptr);
  adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "clear", ADW_RESPONSE_DESTRUCTIVE);
  adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
  g_signal_connect(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer data) {
    if (!g_str_equal(response, "clear")) return;
    auto* ui = static_cast<LearningDialog*>(data);
    if (!LearningRecords::Clear(ui->folder)) adw_toast_overlay_add_toast(ui->toasts, adw_toast_new(Interface::Tr("無法刪除")));
    ui->choices = LearningRecords::Choices(ui->folder);
    ui->typed = LearningRecords::TypedText(ui->folder);
    FillLearning(ui);
  }), ui);
  adw_dialog_present(dialog, button);
}

}  // namespace

void ShowLearningRecords(GtkWidget* parent) {
  ProjectKey::LearningFile::lastFailure = nullptr;
  auto* ui = new LearningDialog;
  ui->choices = LearningRecords::Choices(ui->folder);
  ui->typed = LearningRecords::TypedText(ui->folder);
  if (auto reason = ProjectKey::LearningFile::lastFailure) {
    delete ui;
    AdwDialog* error = adw_alert_dialog_new(Interface::Tr("學習紀錄"), Interface::Tr(reason));
    adw_alert_dialog_add_response(ADW_ALERT_DIALOG(error), "close", Interface::Tr("好"));
    adw_dialog_present(error, parent);
    return;
  }
  AdwDialog* dialog = adw_dialog_new();
  adw_dialog_set_title(dialog, Interface::Tr("學習紀錄"));
  adw_dialog_set_content_width(dialog, 560);
  adw_dialog_set_content_height(dialog, 640);
  g_object_set_data_full(G_OBJECT(dialog), "learning", ui, +[](gpointer data) { delete static_cast<LearningDialog*>(data); });

  ui->pages = adw_view_stack_new();
  const char* names[] = {"choices", "typed"};
  const char* titles[] = {Interface::Tr("選字紀錄"), Interface::Tr("常用字串")};
  const char* icons[] = {"edit-select-symbolic", "format-text-plaintext-symbolic"};  // for AdwViewSwitcher
  for (int i = 0; i < 2; i++) {
    GtkWidget* list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(list), GTK_SELECTION_NONE);
    gtk_widget_add_css_class(list, "boxed-list");
    gtk_widget_set_valign(list, GTK_ALIGN_START);
    ui->lists[i] = GTK_LIST_BOX(list);
    GtkWidget* empty = adw_status_page_new();
    adw_status_page_set_title(ADW_STATUS_PAGE(empty), Interface::Tr("沒有紀錄"));
    ui->empty[i] = empty;
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(box), list);
    gtk_box_append(GTK_BOX(box), empty);
    for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(box, 12);
    GtkWidget* clamp = adw_clamp_new();
    adw_clamp_set_child(ADW_CLAMP(clamp), box);
    GtkWidget* scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), clamp);
    gtk_widget_set_vexpand(scroll, true);
    adw_view_stack_add_titled_with_icon(ADW_VIEW_STACK(ui->pages), scroll, names[i], titles[i], icons[i]);
  }

  GtkWidget* header = adw_header_bar_new();
#if ADW_CHECK_VERSION(1, 7, 0)
  GtkWidget* switcher = adw_inline_view_switcher_new();
  adw_inline_view_switcher_set_stack(ADW_INLINE_VIEW_SWITCHER(switcher), ADW_VIEW_STACK(ui->pages));
#else
  GtkWidget* switcher = adw_view_switcher_new();
  adw_view_switcher_set_stack(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_STACK(ui->pages));
  adw_view_switcher_set_policy(ADW_VIEW_SWITCHER(switcher), ADW_VIEW_SWITCHER_POLICY_WIDE);
#endif
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(header), switcher);

  GtkWidget* search = gtk_search_entry_new();
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search), Interface::Tr("搜尋"));
  ui->search = GTK_EDITABLE(search);
  GtkWidget* searchClamp = adw_clamp_new();
  adw_clamp_set_child(ADW_CLAMP(searchClamp), search);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(searchClamp, 12);

  GtkWidget* actions = gtk_center_box_new();
  ui->deleteMatches = gtk_button_new_with_label(Interface::Tr("刪除符合項目…"));
  GtkWidget* clear = gtk_button_new_with_label(Interface::Tr("全部清除…"));
  gtk_widget_add_css_class(clear, "destructive-action");
  gtk_center_box_set_start_widget(GTK_CENTER_BOX(actions), ui->deleteMatches);
  gtk_center_box_set_end_widget(GTK_CENTER_BOX(actions), clear);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_top, gtk_widget_set_margin_bottom}) margin(actions, 12);

  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), header);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), searchClamp);
  adw_toolbar_view_add_bottom_bar(ADW_TOOLBAR_VIEW(view), actions);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), ui->pages);
  ui->toasts = ADW_TOAST_OVERLAY(adw_toast_overlay_new());
  adw_toast_overlay_set_child(ui->toasts, view);
  adw_dialog_set_child(dialog, GTK_WIDGET(ui->toasts));

  g_signal_connect_swapped(search, "search-changed", G_CALLBACK(FillLearning), ui);
  g_signal_connect_swapped(ui->pages, "notify::visible-child-name", G_CALLBACK(FillLearning), ui);
  g_signal_connect(ui->deleteMatches, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
    DeleteMatches(static_cast<LearningDialog*>(data), GTK_WIDGET(button));
  }), ui);
  g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer data) {
    ClearLearning(static_cast<LearningDialog*>(data), GTK_WIDGET(button));
  }), ui);
  FillLearning(ui);
  adw_dialog_present(dialog, parent);
}
