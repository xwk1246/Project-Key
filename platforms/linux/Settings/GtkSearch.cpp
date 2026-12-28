// The settings window's search (common/SettingsSearch.h): an entry over the sidebar, whose results stand in
// for the pages while it has text.
#include "Gtk.h"
#include "common/SettingsSearch.h"

namespace {

struct Search {
  struct Setting {
    std::string title;
    const char* page;
    GtkWidget* row;
    std::string line;  // as FindSettings takes it
  };
  std::vector<Setting> settings;
  GtkWidget* entry = gtk_search_entry_new();
  GtkWidget* side = gtk_stack_new();  // "pages", "results", "none"
  GtkWidget* results = gtk_list_box_new();
  GtkListBox* pages;
};

// Adds the rows under widget, before TranslateWidgets changes their text.
void AddSettings(Search* search, GtkWidget* widget, const char* page, std::string& group) {
  auto text = [](GtkWidget* from, const char* property) {
    char* value = nullptr;
    g_object_get(from, property, &value, nullptr);
    std::string copy = value ? value : "";
    g_free(value);
    return copy;
  };
  if (ADW_IS_PREFERENCES_GROUP(widget)) group = text(widget, "title");
  if (ADW_IS_PREFERENCES_ROW(widget)) {
    if (!ADW_IS_ACTION_ROW(widget) || g_object_get_data(G_OBJECT(widget), "not-setting")) return;  // a past release too
    std::string title = text(widget, "title");
    std::vector<std::string> line = {title, page, group, text(widget, "subtitle")};
    GtkWidget* control = adw_action_row_get_activatable_widget(ADW_ACTION_ROW(widget));
    GListModel* options = ADW_IS_COMBO_ROW(widget)                 ? adw_combo_row_get_model(ADW_COMBO_ROW(widget))
                          : control && GTK_IS_DROP_DOWN(control) ? gtk_drop_down_get_model(GTK_DROP_DOWN(control))  // 介面語言
                                                                 : nullptr;
    for (guint i = 0; options && i < g_list_model_get_n_items(options); i++)
      line.push_back(gtk_string_list_get_string(GTK_STRING_LIST(options), i));
    if (auto* more = static_cast<char*>(g_object_get_data(G_OBJECT(widget), "search-options"))) line.push_back(more);
    search->settings.push_back({title, page, widget, ProjectKey::SettingLine(line)});
    return;
  }
  for (auto* child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child)) AddSettings(search, child, page, group);
}

void FillSearch(Search* search) {
  gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(search->entry), Interface::Tr("搜尋"));
  gtk_accessible_update_property(GTK_ACCESSIBLE(search->entry), GTK_ACCESSIBLE_PROPERTY_LABEL, Interface::Tr("搜尋"), -1);
  gtk_list_box_remove_all(GTK_LIST_BOX(search->results));
  std::string query = gtk_editable_get_text(GTK_EDITABLE(search->entry));
  bool any = false;
  // Without those that apply only with another setting on: an exact match among them would leave out the near ones.
  std::vector<size_t> shown;
  std::string lines;
  for (size_t i = 0; i < search->settings.size(); i++) {
    if (!gtk_widget_get_visible(search->settings[i].row)) continue;
    shown.push_back(i);
    lines += search->settings[i].line;
  }
  for (size_t line : ProjectKey::FindSettings(query, lines)) {
    const size_t found = shown[line];
    const Search::Setting& setting = search->settings[found];
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    for (const char* text : {setting.title.c_str(), setting.page}) {
      GtkWidget* label = gtk_label_new(Interface::Tr(text));
      gtk_label_set_xalign(GTK_LABEL(label), 0);
      gtk_label_set_wrap(GTK_LABEL(label), true);
      gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
      gtk_box_append(GTK_BOX(box), label);
    }
    for (const char* style : {"dim-label", "caption"}) gtk_widget_add_css_class(gtk_widget_get_last_child(box), style);
    gtk_widget_set_margin_top(box, 6);
    gtk_widget_set_margin_bottom(box, 6);
    GtkWidget* row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
    g_object_set_data(G_OBJECT(row), "setting", GSIZE_TO_POINTER(found));
    gtk_list_box_append(GTK_LIST_BOX(search->results), row);
    any = true;
  }
  bool searching = query.find_first_not_of(' ') != query.npos;
  gtk_stack_set_visible_child_name(GTK_STACK(search->side), !searching ? "pages" : any ? "results" : "none");
}

void OpenSetting(Search* search, GtkListBoxRow* result) {
  const Search::Setting& setting = search->settings[GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(result), "setting"))];
  for (int i = 0; auto* row = gtk_list_box_get_row_at_index(search->pages, i); i++) {
    if (g_str_equal(g_object_get_data(G_OBJECT(row), "page"), setting.page)) gtk_list_box_select_row(search->pages, row);
  }
  ShowSettings(setting.row);
  // Once the page is laid out.
  g_idle_add_full(G_PRIORITY_LOW, +[](gpointer data) -> gboolean {
    auto* row = GTK_WIDGET(data);
    if (auto* window = gtk_widget_get_root(row)) {
      gtk_viewport_scroll_to(GTK_VIEWPORT(gtk_widget_get_ancestor(row, GTK_TYPE_VIEWPORT)), row, nullptr);
      gtk_widget_grab_focus(row);
      gtk_window_set_focus_visible(GTK_WINDOW(window), true);
      gtk_widget_add_css_class(row, "accent");  // a disabled row takes no focus
      // Opened again, it is marked for the whole time again.
      if (guint marked = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(row), "search-mark"))) g_source_remove(marked);
      guint mark = g_timeout_add_full(G_PRIORITY_DEFAULT, 1500, +[](gpointer data) -> gboolean {
        gtk_widget_remove_css_class(GTK_WIDGET(data), "accent");
        g_object_set_data(G_OBJECT(data), "search-mark", nullptr);
        return G_SOURCE_REMOVE;
      }, g_object_ref(row), g_object_unref);
      g_object_set_data(G_OBJECT(row), "search-mark", GUINT_TO_POINTER(mark));
    }
    return G_SOURCE_REMOVE;
  }, g_object_ref(setting.row), g_object_unref);
}

}  // namespace

void AddSearch(AdwToolbarView* sidebar, GtkWidget* scroll, GtkListBox* pages, GtkStack* stack) {
  auto* search = new Search;
  search->pages = pages;
  for (int i = 0; auto* row = gtk_list_box_get_row_at_index(pages, i); i++) {
    auto* page = static_cast<const char*>(g_object_get_data(G_OBJECT(row), "page"));
    std::string group;
    AddSettings(search, gtk_stack_get_child_by_name(stack, page), page, group);
  }
  gtk_widget_add_css_class(search->results, "navigation-sidebar");
  gtk_list_box_set_selection_mode(GTK_LIST_BOX(search->results), GTK_SELECTION_NONE);
  GtkWidget* found = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(found), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(found), search->results);
  GtkWidget* none = gtk_label_new("沒有符合的設定");
  gtk_widget_add_css_class(none, "dim-label");
  gtk_stack_add_named(GTK_STACK(search->side), scroll, "pages");
  gtk_stack_add_named(GTK_STACK(search->side), found, "results");
  gtk_stack_add_named(GTK_STACK(search->side), none, "none");
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(search->entry, 6);
  adw_toolbar_view_add_top_bar(sidebar, search->entry);
  adw_toolbar_view_set_content(sidebar, search->side);
  g_signal_connect_swapped(search->entry, "search-changed", G_CALLBACK(FillSearch), search);
  g_signal_connect(search->entry, "activate", G_CALLBACK(+[](GtkWidget*, gpointer data) {
    auto* search = static_cast<Search*>(data);
    FillSearch(search);  // search-changed waits for a pause in the typing
    if (auto* first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(search->results), 0)) OpenSetting(search, first);
  }), search);
  g_signal_connect(search->results, "row-activated", G_CALLBACK(+[](GtkListBox*, GtkListBoxRow* row, gpointer data) {
    OpenSetting(static_cast<Search*>(data), row);
  }), search);
  g_signal_connect(search->entry, "stop-search", G_CALLBACK(+[](GtkEditable* entry, gpointer) { gtk_editable_set_text(entry, ""); }), nullptr);
  g_object_set_data_full(G_OBJECT(stack), "settings-search", search, +[](gpointer data) { delete static_cast<Search*>(data); });
  FillSearch(search);
}

void RefreshSearch(GtkWidget* widget) {
  auto* root = gtk_widget_get_root(widget);
  auto* stack = root ? g_object_get_data(G_OBJECT(root), "settings-stack") : nullptr;
  if (auto* search = stack ? g_object_get_data(G_OBJECT(stack), "settings-search") : nullptr) FillSearch(static_cast<Search*>(search));
}
