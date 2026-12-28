// What the GTK windows share: the config through Fcitx5's controller, rows, and translated labels.
#include <cstring>

#include "Gtk.h"

GDBusConnection* Bus() {
  static GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
  return bus;
}

// The addon's settings as text; empty when Fcitx5 is not running or has no Project Key.
// Fcitx5 not running yet, D-Bus starts it for this call, and it answers once Project Key
// has loaded its models: seconds after a login. So the wait is Qt's default, not 3 seconds.
std::map<std::string, std::string> ReadConfig() {
  std::map<std::string, std::string> config;
  GDBusConnection* bus = Bus();
  if (!bus) return config;
  GVariant* reply = g_dbus_connection_call_sync(bus, kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "GetConfig",
                                                g_variant_new("(s)", kConfig), nullptr, G_DBUS_CALL_FLAGS_NONE, 25000, nullptr,
                                                nullptr);
  if (!reply) return config;
  GVariant* boxed = g_variant_get_child_value(reply, 0);
  GVariant* values = g_variant_get_variant(boxed);
  if (g_variant_is_of_type(values, G_VARIANT_TYPE_VARDICT)) {
    GVariantIter iter;
    g_variant_iter_init(&iter, values);
    const char* key;
    GVariant* value;
    while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
      if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING)) config[key] = g_variant_get_string(value, nullptr);
      g_variant_unref(value);
    }
  }
  g_variant_unref(values);
  g_variant_unref(boxed);
  g_variant_unref(reply);
  return config;
}

// The addon merges what it is given, so one key at a time leaves the others as they are.
// Whether Fcitx5 took the value: it may have stopped since the window opened.
bool WriteConfig(const char* key, const char* value) {
  GDBusConnection* bus = Bus();
  if (!bus) return false;
  GVariantBuilder builder;
  g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&builder, "{sv}", key, g_variant_new_string(value));
  GVariant* reply = g_dbus_connection_call_sync(bus, kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "SetConfig",
                                                g_variant_new("(sv)", kConfig, g_variant_builder_end(&builder)), nullptr,
                                                G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
  if (reply) g_variant_unref(reply);
  return reply != nullptr;
}

// The row has gone back to what is saved.
void Unsaved(GtkWidget* row) {
  AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr("無法儲存"), Interface::Tr("Fcitx5 沒有回應，設定沒有改變。"));
  adw_alert_dialog_add_response(ADW_ALERT_DIALOG(dialog), "close", Interface::Tr("好"));
  adw_dialog_present(dialog, row);
}

// A setting as the addon has it now, for TurnsOffLastLanguage.
std::string ConfigText(const std::string& key) {
  std::map<std::string, std::string> config = ReadConfig();
  auto found = config.find(key);
  return found == config.end() ? std::string() : found->second;
}

// A row's value on the right, as GNOME's settings show plain facts.
GtkWidget* InfoRow(const char* title, GtkWidget** value, const char* text) {
  GtkWidget* row = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(row), title);
  *value = gtk_label_new(text);
  gtk_widget_add_css_class(*value, "dim-label");
  gtk_label_set_selectable(GTK_LABEL(*value), true);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), *value);
  return row;
}

// Keep source strings separate from translated labels and configuration values.
void TranslateWidgets(GtkWidget* widget) {
  if ((GTK_IS_DROP_DOWN(widget) || ADW_IS_COMBO_ROW(widget)) &&
      !g_object_get_data(G_OBJECT(widget), "language-picker")) {
    // Translate display strings only. Replacing the model would reset selection and write settings.
    auto* expression = gtk_cclosure_expression_new(G_TYPE_STRING, nullptr, 0, nullptr,
        G_CALLBACK(+[](GtkStringObject* item, gpointer) -> char* {
          return g_strdup(Interface::Tr(gtk_string_object_get_string(item)));
        }), nullptr, nullptr);
    if (GTK_IS_DROP_DOWN(widget)) gtk_drop_down_set_expression(GTK_DROP_DOWN(widget), expression);
    else adw_combo_row_set_expression(ADW_COMBO_ROW(widget), expression);
    gtk_expression_unref(expression);
  }
  if (GTK_IS_DROP_DOWN(widget) || GTK_IS_EDITABLE(widget) || GTK_IS_TEXT_VIEW(widget)) return;
  auto property = [widget](const char* key) {
    auto* object = G_OBJECT(widget);
    std::string id = std::string("source-") + key;
    auto* source = static_cast<char*>(g_object_get_data(object, id.c_str()));
    if (!source) {
      g_object_get(object, key, &source, nullptr);
      if (!source) return;
      if (Interface::Translate(source, 2) == source) { g_free(source); return; }
      g_object_set_data_full(object, id.c_str(), source, g_free);
    }
    g_object_set(object, key, Interface::Tr(source), nullptr);
  };
  if (GTK_IS_LABEL(widget)) property("label");
  if (ADW_IS_PREFERENCES_ROW(widget) || ADW_IS_PREFERENCES_GROUP(widget) || ADW_IS_WINDOW_TITLE(widget) ||
      GTK_IS_WINDOW(widget)) property("title");
  if (ADW_IS_ACTION_ROW(widget)) property("subtitle");
  // A row whose tooltips and accessible names are made of messages makes them again.
  if (auto* refresh = reinterpret_cast<void (*)(GtkWidget*)>(g_object_get_data(G_OBJECT(widget), "language-refresh"))) refresh(widget);
  for (auto* child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    TranslateWidgets(child);
}

namespace {

void RefreshLanguage(GtkDropDown* picker) {
  auto* root = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(picker)));
  if (!root) return;
  TranslateWidgets(root);
  if (auto* refreshFn = reinterpret_cast<void (*)(gpointer)>(g_object_get_data(G_OBJECT(root), "welcome-refresh"))) {
    refreshFn(g_object_get_data(G_OBJECT(root), "welcome"));
  }
  if (auto* stack = GTK_STACK(g_object_get_data(G_OBJECT(root), "settings-stack")))
    g_object_notify(G_OBJECT(stack), "visible-child-name");
  RefreshSearch(root);
  g_object_set_data(G_OBJECT(picker), "refreshing", GINT_TO_POINTER(1));
  const char* system[] = {Interface::Tr("跟隨系統"), nullptr};
  gtk_string_list_splice(GTK_STRING_LIST(gtk_drop_down_get_model(picker)), 0, 1, system);
  gtk_drop_down_set_selected(picker, Interface::selection);
  g_object_set_data(G_OBJECT(picker), "refreshing", nullptr);
}

}  // namespace

GtkWidget* LanguageChoice() {
  const char* names[] = {Interface::Tr("跟隨系統"), "繁體中文", "简体中文", "English", "日本語", nullptr};
  auto* choice = gtk_drop_down_new_from_strings(names);
  g_object_set_data(G_OBJECT(choice), "language-picker", GINT_TO_POINTER(1));
  gtk_widget_set_valign(choice, GTK_ALIGN_CENTER);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(choice), Interface::selection);
  g_signal_connect(choice, "notify::selected", G_CALLBACK(+[](GtkDropDown* d, GParamSpec*, gpointer data) {
    guint index = gtk_drop_down_get_selected(d);
    if (g_object_get_data(G_OBJECT(d), "refreshing") || index > 4 || index == static_cast<guint>(Interface::selection)) return;
    Interface::Set(index);
    RefreshLanguage(d);
    if (auto* bus = Bus())
      g_dbus_connection_call(bus, kFcitx, "/projectkey", "org.projectkey.Engine", "RefreshLanguage", nullptr, nullptr,
                             G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, nullptr, nullptr, nullptr);
  }), nullptr);
  auto* dir = g_file_new_for_path(Interface::Directory().c_str());
  auto* monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_NONE, nullptr, nullptr);
  g_object_unref(dir);
  if (monitor) {
    g_object_set_data_full(G_OBJECT(choice), "language-monitor", monitor, g_object_unref);
    g_signal_connect_object(monitor, "changed", G_CALLBACK(+[](GFileMonitor*, GFile*, GFile*, GFileMonitorEvent, gpointer data) {
      int current = Interface::Read();
      if (current == Interface::selection) return;
      Interface::selection = current;
      RefreshLanguage(GTK_DROP_DOWN(data));
    }), choice, G_CONNECT_DEFAULT);
  }
  return choice;
}

// Opens this app again, with an option for another of its windows.
void OpenSelf(const char* option) {
  char* self = g_file_read_link("/proc/self/exe", nullptr);
  if (!self) return;
  const char* command[] = {self, option, nullptr};
  g_spawn_async(nullptr, const_cast<char**>(command), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, nullptr);
  g_free(self);
}

GtkWidget* DimLabel(const char* text) {
  GtkWidget* label = gtk_label_new(text);
  gtk_widget_add_css_class(label, "dim-label");
  return label;
}
