// 關於's 授權, and a page for each item of it, from the bundled licenses.json (tools/licenses.py), over the
// settings pages in the window's AdwNavigationView.
#include "Gtk.h"

namespace {

// The file's object, kept while the window is open; null when it cannot be read.
JsonObject* Licenses() {
  static JsonParser* parser = [] {
    JsonParser* read = json_parser_new_immutable();
    GError* error = nullptr;
    if (!json_parser_load_from_file(read, PROJECTKEY_DATA_DIR "/licenses.json", &error)) {
      g_warning("Project Key: %s", error->message);
      g_clear_error(&error);
    }
    return read;
  }();
  JsonNode* root = json_parser_get_root(parser);
  return root && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : nullptr;
}

const char* TextOf(JsonObject* object, const char* name) { return json_object_get_string_member_with_default(object, name, ""); }

template <class Each>
void ForObjects(JsonObject* object, const char* name, Each each) {
  JsonArray* array = json_object_get_array_member(object, name);
  for (guint i = 0; i < json_array_get_length(array); i++) each(json_array_get_object_element(array, i));
}

bool Has(JsonObject* object, const char* name) { return json_array_get_length(json_object_get_array_member(object, name)) > 0; }

GtkWidget* WrappedLabel(const char* text) {
  GtkWidget* label = gtk_label_new(text);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_wrap(GTK_LABEL(label), true);
  gtk_label_set_wrap_mode(GTK_LABEL(label), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_natural_wrap_mode(GTK_LABEL(label), GTK_NATURAL_WRAP_NONE);  // as wide as the text, where there is room
  return label;
}

// {"text"} runs, with a "url" for a link or "bold".
GtkWidget* RunsLabel(JsonArray* runs) {
  std::string markup;
  for (guint i = 0; i < json_array_get_length(runs); i++) {
    JsonObject* run = json_array_get_object_element(runs, i);
    char* text = g_markup_escape_text(TextOf(run, "text"), -1);
    if (const char* url = TextOf(run, "url"); *url) {
      char* link = g_markup_printf_escaped("<a href=\"%s\">", url);
      markup += std::string(link) + text + "</a>";
      g_free(link);
    } else {
      bool bold = json_object_get_boolean_member_with_default(run, "bold", false);
      markup += bold ? std::string("<b>") + text + "</b>" : text;
    }
    g_free(text);
  }
  GtkWidget* label = WrappedLabel("");
  gtk_label_set_markup(GTK_LABEL(label), markup.c_str());
  return label;
}

// A row of plain text: what the file says may have an & in it.
GtkWidget* PlainRow(GType type, const char* title) {
  auto* row = GTK_WIDGET(g_object_new(type, "use-markup", FALSE, "title", title, nullptr));
  return row;
}

// A row that opens a page, with its license.
GtkWidget* LicenseRow(const char* title, const char* detail, const char* license) {
  GtkWidget* row = PlainRow(ADW_TYPE_ACTION_ROW, title);
  adw_action_row_set_subtitle(ADW_ACTION_ROW(row), detail);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), DimLabel(license));
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), gtk_image_new_from_icon_name("go-next-symbolic"));
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), true);
  return row;
}

AdwPreferencesGroup* AddGroup(GtkWidget* page, const char* title) {
  auto* group = ADW_PREFERENCES_GROUP(adw_preferences_group_new());
  adw_preferences_group_set_title(group, title);
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), group);
  return group;
}

// Over what the window shows, under a header bar with the button back.
void Push(GtkWidget* from, GtkWidget* content, const char* title) {
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), content);
  TranslateWidgets(content);
  auto* pages = ADW_NAVIGATION_VIEW(gtk_widget_get_ancestor(from, ADW_TYPE_NAVIGATION_VIEW));
  adw_navigation_view_push(pages, adw_navigation_page_new(view, title));
}

// A license's text, as the file has it line for line.
GtkWidget* LicenseTextRow(const char* title, const char* text, bool open) {
  GtkWidget* row = PlainRow(ADW_TYPE_EXPANDER_ROW, title);
  GtkWidget* legal = WrappedLabel(text);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_top, gtk_widget_set_margin_bottom}) margin(legal, 12);
  gtk_label_set_selectable(GTK_LABEL(legal), true);
  gtk_widget_add_css_class(legal, "monospace");
  PangoAttrList* size = pango_attr_list_new();
  pango_attr_list_insert(size, pango_attr_scale_new(0.75));  // the 80 columns most of them have fit the page
  gtk_label_set_attributes(GTK_LABEL(legal), size);
  pango_attr_list_unref(size);
  GtkWidget* copy = gtk_button_new_with_label("複製");
  gtk_widget_set_valign(copy, GTK_ALIGN_CENTER);
  gtk_accessible_update_property(GTK_ACCESSIBLE(copy), GTK_ACCESSIBLE_PROPERTY_DESCRIPTION, title, -1);
  g_signal_connect(copy, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer text) {
                     gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(button)), static_cast<const char*>(text));
                     gtk_button_set_label(button, Interface::Tr("已複製"));
                   })),
                   const_cast<char*>(text));  // Licenses' own
  adw_expander_row_add_suffix(ADW_EXPANDER_ROW(row), copy);
  GtkWidget* child = adw_preferences_row_new();
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(child), false);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(child), legal);
  adw_expander_row_add_row(ADW_EXPANDER_ROW(row), child);
  adw_expander_row_set_expanded(ADW_EXPANDER_ROW(row), open);
  return row;
}

void OpenLicense(GtkWidget* row, gpointer data) {
  auto* item = static_cast<JsonObject*>(data);
  GtkWidget* page = adw_preferences_page_new();
  AdwPreferencesGroup* facts = AddGroup(page, "");
  // Escaped, as a group's description is always markup.
  char* use = g_markup_escape_text(Interface::Tr(TextOf(item, "use")), -1);
  adw_preferences_group_set_description(facts, use);
  g_free(use);
  ForObjects(item, "facts", [&](JsonObject* fact) {
    GtkWidget* line = PlainRow(ADW_TYPE_ACTION_ROW, TextOf(fact, "label"));
    GtkWidget* value = RunsLabel(json_object_get_array_member(fact, "value"));
    gtk_label_set_selectable(GTK_LABEL(value), true);
    gtk_label_set_xalign(GTK_LABEL(value), 1);
    gtk_label_set_justify(GTK_LABEL(value), GTK_JUSTIFY_RIGHT);
    gtk_label_set_max_width_chars(GTK_LABEL(value), 48);
    gtk_widget_set_margin_top(value, 8);
    gtk_widget_set_margin_bottom(value, 8);
    adw_action_row_add_suffix(ADW_ACTION_ROW(line), value);
    adw_preferences_group_add(facts, line);
  });
  if (Has(item, "texts")) {
    AdwPreferencesGroup* texts = AddGroup(page, "授權條文");
    JsonObject* bodies = json_object_get_object_member(Licenses(), "texts");
    ForObjects(item, "texts", [&](JsonObject* text) {
      adw_preferences_group_add(texts, LicenseTextRow(TextOf(text, "title"), TextOf(bodies, TextOf(text, "id")),
                                                      json_object_get_boolean_member(text, "open")));
    });
  }
  if (Has(item, "notes")) {
    GtkWidget* notes = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    ForObjects(item, "notes", [&](JsonObject* note) {
      GtkWidget* line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
      if (json_object_get_boolean_member(note, "bullet")) {
        GtkWidget* bullet = gtk_label_new("•");
        gtk_widget_set_valign(bullet, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(line), bullet);
      }
      gtk_box_append(GTK_BOX(line), RunsLabel(json_object_get_array_member(note, "value")));
      gtk_box_append(GTK_BOX(notes), line);
    });
    adw_preferences_group_add(AddGroup(page, "說明"), notes);
  }
  if (Has(item, "records")) {
    GtkWidget* records = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    std::string group;
    ForObjects(item, "records", [&](JsonObject* record) {
      if (const char* next = TextOf(record, "group"); group != next) {
        group = next;
        GtkWidget* kind = WrappedLabel(next);
        gtk_widget_add_css_class(kind, "dim-label");
        gtk_widget_add_css_class(kind, "caption-heading");
        gtk_box_append(GTK_BOX(records), kind);
      }
      GtkWidget* lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
      GtkWidget* name = WrappedLabel(TextOf(record, "name"));
      gtk_widget_add_css_class(name, "heading");
      gtk_box_append(GTK_BOX(lines), name);
      JsonArray* texts = json_object_get_array_member(record, "lines");
      for (guint i = 0; i < json_array_get_length(texts); i++) {
        GtkWidget* line = RunsLabel(json_array_get_array_element(texts, i));
        for (const char* style : {"dim-label", "caption"}) gtk_widget_add_css_class(line, style);
        gtk_box_append(GTK_BOX(lines), line);
      }
      gtk_box_append(GTK_BOX(records), lines);
    });
    adw_preferences_group_add(AddGroup(page, Has(item, "texts") ? "來源" : "項目"), records);
  }
  Push(row, page, Interface::Tr(TextOf(item, "name")));  // as its row
}

void OpenLicenses(GtkWidget* row, gpointer) {
  GtkWidget* source = WrappedLabel("");
  char* link = g_markup_printf_escaped("<a href=\"%s\">%s</a>", kNoticesUrl, Interface::Tr("在 GitHub 查看原始檔案"));
  gtk_label_set_markup(GTK_LABEL(source), link);
  g_free(link);
  gtk_widget_set_margin_top(source, 12);
  JsonObject* licenses = Licenses();
  if (!licenses) {
    GtkWidget* missing = adw_status_page_new();
    adw_status_page_set_title(ADW_STATUS_PAGE(missing), Interface::Tr("無法讀取授權內容"));
    adw_status_page_set_description(ADW_STATUS_PAGE(missing), Interface::Tr("檔案可能已損壞，請重新安裝 Project Key"));
    gtk_widget_set_halign(source, GTK_ALIGN_CENTER);
    adw_status_page_set_child(ADW_STATUS_PAGE(missing), source);
    return Push(row, missing, Interface::Tr("授權"));
  }
  GtkWidget* page = adw_preferences_page_new();
  ForObjects(licenses, "groups", [&](JsonObject* group) {
    AdwPreferencesGroup* rows = AddGroup(page, TextOf(group, "title"));
    ForObjects(group, "items", [&](JsonObject* item) {
      GtkWidget* line = LicenseRow(TextOf(item, "name"), TextOf(item, "use"), TextOf(item, "license"));
      g_signal_connect(line, "activated", G_CALLBACK(OpenLicense), item);
      adw_preferences_group_add(rows, line);
    });
  });
  AdwPreferencesGroup* foot = AddGroup(page, "");
  GtkWidget* trademarks = WrappedLabel(TextOf(licenses, "trademarks"));
  for (const char* style : {"dim-label", "caption"}) gtk_widget_add_css_class(trademarks, style);
  adw_preferences_group_add(foot, trademarks);
  adw_preferences_group_add(foot, source);
  Push(row, page, Interface::Tr("授權"));
}

}  // namespace

GtkWidget* LicensesRow() {
  GtkWidget* row = LicenseRow("授權", "Project Key 與所用軟體、詞庫、模型的授權條文", "MITNC-1.0");
  g_signal_connect(row, "activated", G_CALLBACK(OpenLicenses), nullptr);
  return row;
}
