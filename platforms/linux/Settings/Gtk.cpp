// Project Key's settings window for GNOME and other GTK desktops (libadwaita):
// the rows in Rows.h as GNOME preference rows, applied as they change, as on
// macOS and Windows. Like the Qt window (Qt.cpp), it reads and writes the
// addon's config through Fcitx5's controller on D-Bus. libadwaita follows the
// desktop's light or dark style by itself.
#include <adwaita.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <type_traits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "Rows.h"
#ifdef PROJECTKEY_ADVANCED_MODEL
#include "speech/Microphone.h"
#endif
#include "Diagnostics.h"
#include "model/LearningRecords.h"
#include "Messages.h"

using namespace ProjectKey::SettingsRows;

namespace {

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

// The row keeps the index last saved as its "saved" data.
void ChoiceChanged(AdwComboRow* combo, GParamSpec*, gpointer data) {
  const Row* row = static_cast<const Row*>(data);
  guint index = adw_combo_row_get_selected(combo);
  if (index >= row->values.size()) return;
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
    if (row->kind == Row::kToggle) gtk_widget_set_visible(widget, ShowInputSwitch(*row, value));
  }
}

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
  if (chosen >= row->methods->size()) return;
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
  if (selected >= values.size()) return;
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

// Runs f(label) once the main loop is back. From a label's activate-link: GTK still uses the
// clicked link after the handler returns, and new text frees it.
template <void (*f)(GtkLabel*)>
gboolean Later(GtkLabel* label, const char*, gpointer) {
  g_idle_add(+[](gpointer data) -> gboolean {
               f(GTK_LABEL(data));
               g_object_unref(data);
               return G_SOURCE_REMOVE;
             },
             g_object_ref(label));
  return true;
}

bool ParseGitHubReleasesArray(JsonArray* array, ReleaseManifest& out) {
  auto text = [](JsonObject* object, const char* name) {
    return std::string(json_object_has_member(object, name) ? json_object_get_string_member_with_default(object, name, "") : "");
  };
  for (guint i = 0; i < json_array_get_length(array); ++i) {
    JsonNode* elem = json_array_get_element(array, i);
    if (!JSON_NODE_HOLDS_OBJECT(elem)) continue;
    JsonObject* r = json_node_get_object(elem);
    GitHubRelease release;
    release.draft = json_object_has_member(r, "draft") && json_object_get_boolean_member(r, "draft");
    release.prerelease = json_object_has_member(r, "prerelease") && json_object_get_boolean_member(r, "prerelease");
    release.tag = text(r, "tag_name");
    release.htmlUrl = text(r, "html_url");
    release.publishedAt = text(r, "published_at");
    release.body = text(r, "body");
    if (json_object_has_member(r, "assets") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(r, "assets"))) {
      JsonArray* assets = json_object_get_array_member(r, "assets");
      for (guint a = 0; a < json_array_get_length(assets); ++a) {
        JsonNode* ae = json_array_get_element(assets, a);
        if (!JSON_NODE_HOLDS_OBJECT(ae)) continue;
        JsonObject* ao = json_node_get_object(ae);
        if (text(ao, "name") == "install.sh") {
          release.installShUrl = text(ao, "browser_download_url");
          release.installShDigest = text(ao, "digest");
        }
      }
    }
    AddRelease(out, release);
  }
  return !out.latest.empty();
}

bool ParseManifestJson(const char* data, gsize size, ReleaseManifest& out) {
  JsonParser* parser = json_parser_new();
  JsonNode* root = json_parser_load_from_data(parser, data, static_cast<gssize>(size), nullptr) ? json_parser_get_root(parser) : nullptr;
  if (!root) {
    g_object_unref(parser);
    return false;
  }
  if (JSON_NODE_HOLDS_ARRAY(root)) {
    bool ok = ParseGitHubReleasesArray(json_node_get_array(root), out);
    g_object_unref(parser);
    return ok;
  }
  if (!JSON_NODE_HOLDS_OBJECT(root)) {
    g_object_unref(parser);
    return false;
  }
  JsonObject* obj = json_node_get_object(root);
  if (json_object_has_member(obj, "tag_name")) {
    out.latest = json_object_get_string_member_with_default(obj, "tag_name", "");
  } else if (json_object_has_member(obj, "latest")) {
    out.latest = json_object_get_string_member_with_default(obj, "latest", "");
  }
  if (!out.latest.empty() && out.latest[0] == 'v') out.latest.erase(0, 1);
  if (json_object_has_member(obj, "html_url")) out.htmlUrl = json_object_get_string_member_with_default(obj, "html_url", "");
  if (json_object_has_member(obj, "assets") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(obj, "assets"))) {
    JsonArray* assets = json_object_get_array_member(obj, "assets");
    for (guint a = 0; a < json_array_get_length(assets); ++a) {
      JsonNode* ae = json_array_get_element(assets, a);
      if (!JSON_NODE_HOLDS_OBJECT(ae)) continue;
      JsonObject* ao = json_node_get_object(ae);
      if (std::string(json_object_get_string_member_with_default(ao, "name", "")) == "install.sh") {
        out.installShUrl = json_object_get_string_member_with_default(ao, "browser_download_url", "");
        out.installShDigest = json_object_get_string_member_with_default(ao, "digest", "");
      }
    }
  }
  if (json_object_has_member(obj, "releases") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(obj, "releases"))) {
    JsonArray* rels = json_object_get_array_member(obj, "releases");
    for (guint i = 0; i < json_array_get_length(rels); ++i) {
      JsonNode* elem = json_array_get_element(rels, i);
      if (!JSON_NODE_HOLDS_OBJECT(elem)) continue;
      JsonObject* r = json_node_get_object(elem);
      ChangelogRelease item;
      item.version = json_object_get_string_member_with_default(r, "version", "");
      item.date = json_object_get_string_member_with_default(r, "date", "");
      item.summary = json_object_get_string_member_with_default(r, "summary", "");
      item.url = json_object_get_string_member_with_default(r, "url", "");
      if (json_object_has_member(r, "sections") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(r, "sections"))) {
        JsonArray* secs = json_object_get_array_member(r, "sections");
        for (guint j = 0; j < json_array_get_length(secs); ++j) {
          JsonNode* se = json_array_get_element(secs, j);
          if (!JSON_NODE_HOLDS_OBJECT(se)) continue;
          JsonObject* so = json_node_get_object(se);
          ChangelogSection sec;
          sec.title = json_object_get_string_member_with_default(so, "title", "");
          if (json_object_has_member(so, "items") && JSON_NODE_HOLDS_ARRAY(json_object_get_member(so, "items"))) {
            JsonArray* items = json_object_get_array_member(so, "items");
            for (guint k = 0; k < json_array_get_length(items); ++k) {
              const char* s = json_array_get_string_element(items, k);
              if (s && *s) sec.items.emplace_back(s);
            }
          }
          if (!sec.items.empty()) item.sections.push_back(std::move(sec));
        }
      }
      if (!item.version.empty()) out.releases.push_back(std::move(item));
    }
  }
  g_object_unref(parser);
  return !out.latest.empty() || !out.releases.empty();
}

std::vector<ChangelogRelease> LoadBundledChangelog() {
  std::filesystem::path path = BundledChangelogPath();
  if (path.empty()) return {};
  std::ifstream file(path);
  if (!file) return {};
  std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  ReleaseManifest manifest;
  ParseManifestJson(content.data(), content.size(), manifest);
  return manifest.releases;
}

GtkWidget* BuildReleaseBody(const ChangelogRelease& rel, bool padded = true) {
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  if (padded) {
    gtk_widget_set_margin_top(box, 12);
    gtk_widget_set_margin_bottom(box, 12);
    gtk_widget_set_margin_start(box, 14);
    gtk_widget_set_margin_end(box, 14);
  }
  for (const auto& sec : rel.sections) {
    if (!sec.title.empty()) {
      GtkWidget* heading = gtk_label_new(sec.title.c_str());
      gtk_label_set_xalign(GTK_LABEL(heading), 0);
      gtk_widget_add_css_class(heading, "heading");
      gtk_widget_set_margin_top(heading, 4);
      gtk_box_append(GTK_BOX(box), heading);
    }
    for (const auto& item : sec.items) {
      std::string bullet = "• " + item;
      GtkWidget* line = gtk_label_new(bullet.c_str());
      gtk_label_set_xalign(GTK_LABEL(line), 0);
      gtk_label_set_wrap(GTK_LABEL(line), true);
      gtk_widget_add_css_class(line, "dim-label");
      gtk_box_append(GTK_BOX(box), line);
    }
  }
  if (!rel.url.empty() && rel.url.rfind("https://", 0) == 0) {
    GtkWidget* link = gtk_link_button_new_with_label(rel.url.c_str(), Interface::Tr("在 GitHub 查看完整發行說明"));
    gtk_widget_set_halign(link, GTK_ALIGN_START);
    gtk_box_append(GTK_BOX(box), link);
  }
  return box;
}

struct UpdatePageState : std::enable_shared_from_this<UpdatePageState> {
  AdwActionRow* statusRow = nullptr;
  GtkWidget* actionsBox = nullptr;
  AdwPreferencesGroup* topGroup = nullptr;
  GtkWidget* whatsNewRow = nullptr;
  GtkWidget* progressRow = nullptr;
  GtkProgressBar* progressBar = nullptr;
  GtkLabel* progressLog = nullptr;
  guint pulseTimer = 0;
  AdwPreferencesGroup* historyGroup = nullptr;
  std::vector<GtkWidget*> historyRows;
  std::string installShUrl;
  std::string installShDigest;
  bool checking = false;
  bool updating = false;
  bool alive = true;
  GCancellable* cancellable = g_cancellable_new();
  void detach() {
    alive = false;
    if (pulseTimer) {
      g_source_remove(pulseTimer);
      pulseTimer = 0;
    }
    if (cancellable) g_cancellable_cancel(cancellable);
  }
  ~UpdatePageState() {
    if (pulseTimer) g_source_remove(pulseTimer);
    if (cancellable) g_object_unref(cancellable);
  }
};

void PopulateHistory(UpdatePageState* ui, const std::vector<ChangelogRelease>& releases) {
  for (GtkWidget* row : ui->historyRows) adw_preferences_group_remove(ui->historyGroup, row);
  ui->historyRows.clear();
  for (const auto& rel : releases) {
    GtkWidget* exp = adw_expander_row_new();
    std::string title = "v" + rel.version;
    if (rel.version == PROJECTKEY_VERSION) title += Interface::Tr("（目前版本）");
    if (!rel.date.empty()) title += "  ·  " + rel.date;
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(exp), title.c_str());
    if (!rel.summary.empty()) adw_expander_row_set_subtitle(ADW_EXPANDER_ROW(exp), rel.summary.c_str());
    GtkWidget* childRow = adw_preferences_row_new();
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(childRow), false);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(childRow), BuildReleaseBody(rel));
    adw_expander_row_add_row(ADW_EXPANDER_ROW(exp), childRow);
    adw_preferences_group_add(ui->historyGroup, exp);
    ui->historyRows.push_back(exp);
  }
}

void StopProgressRow(UpdatePageState* ui) {
  if (ui->pulseTimer) {
    g_source_remove(ui->pulseTimer);
    ui->pulseTimer = 0;
  }
  if (ui->progressRow) {
    adw_preferences_group_remove(ui->topGroup, ui->progressRow);
    ui->progressRow = nullptr;
    ui->progressBar = nullptr;
    ui->progressLog = nullptr;
  }
}

void ClearActions(UpdatePageState* ui) {
  while (GtkWidget* child = gtk_widget_get_first_child(ui->actionsBox)) {
    gtk_box_remove(GTK_BOX(ui->actionsBox), child);
  }
  if (ui->whatsNewRow) {
    adw_preferences_group_remove(ui->topGroup, ui->whatsNewRow);
    ui->whatsNewRow = nullptr;
  }
  StopProgressRow(ui);
}

void CheckForUpdate(UpdatePageState* ui);

struct UpdateStreamContext {
  std::shared_ptr<UpdatePageState> ui;
  GDataInputStream* stream;
  std::shared_ptr<std::ofstream> log;
};

void ReadNextUpdateLine(UpdateStreamContext* sc) {
  g_data_input_stream_read_line_async(
      sc->stream, G_PRIORITY_DEFAULT, nullptr,
      +[](GObject* source, GAsyncResult* result, gpointer data) {
        auto* sc = static_cast<UpdateStreamContext*>(data);
        gsize len = 0;
        char* raw = g_data_input_stream_read_line_finish_utf8(G_DATA_INPUT_STREAM(source), result, &len, nullptr);
        if (!raw) {
          g_object_unref(sc->stream);
          delete sc;
          return;
        }
        if (sc->log && sc->log->is_open()) {
          (*sc->log) << raw << '\n';
          sc->log->flush();
        }
        std::string line = StripAnsiAndTrim(raw);
        g_free(raw);
        if (!line.empty() && sc->ui->alive && sc->ui->updating) {
          if (line.rfind("==> ", 0) == 0) {
            std::string step = TrimSpaces(line.substr(4));
            if (!step.empty()) adw_action_row_set_subtitle(sc->ui->statusRow, step.c_str());
          }
          if (sc->ui->progressLog) gtk_label_set_text(sc->ui->progressLog, line.c_str());
        }
        ReadNextUpdateLine(sc);
      },
      sc);
}

void RunUpdateProcess(UpdatePageState* ui, const std::string& command, const std::string& statusNote, const std::string& updatedSettings) {
  if (!ui->alive || ui->updating) return;
  if (command.empty()) {
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), Interface::Tr("無法驗證更新來源"));
    adw_action_row_set_subtitle(ui->statusRow, Interface::Tr("缺少有效的更新連結或 SHA-256 校驗碼，請至 GitHub 手動更新"));
    return;
  }
  const char* argv[] = {"/bin/sh", "-c", command.c_str(), nullptr};
  GSubprocessFlags flags = static_cast<GSubprocessFlags>(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_MERGE);
  GSubprocess* update = g_subprocess_newv(argv, flags, nullptr);
  if (!update) {
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), Interface::Tr("無法啟動更新"));
    return;
  }
  ui->updating = true;
  ClearActions(ui);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), Interface::Tr("正在更新…"));
  adw_action_row_set_subtitle(ui->statusRow, statusNote.c_str());

  // Native progress row inside the top card with pulsing bar + live log caption
  GtkWidget* row = adw_preferences_row_new();
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_top(box, 12);
  gtk_widget_set_margin_bottom(box, 12);
  gtk_widget_set_margin_start(box, 14);
  gtk_widget_set_margin_end(box, 14);
  GtkWidget* bar = gtk_progress_bar_new();
  gtk_progress_bar_set_pulse_step(GTK_PROGRESS_BAR(bar), 0.12);
  gtk_box_append(GTK_BOX(box), bar);
  GtkWidget* caption = gtk_label_new(Interface::Tr("準備開始更新…"));
  gtk_label_set_xalign(GTK_LABEL(caption), 0);
  gtk_label_set_ellipsize(GTK_LABEL(caption), PANGO_ELLIPSIZE_END);
  gtk_widget_add_css_class(caption, "caption");
  gtk_widget_add_css_class(caption, "dim-label");
  gtk_box_append(GTK_BOX(box), caption);
  gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
  adw_preferences_group_add(ui->topGroup, row);
  ui->progressRow = row;
  ui->progressBar = GTK_PROGRESS_BAR(bar);
  ui->progressLog = GTK_LABEL(caption);
  auto held = ui->shared_from_this();
  ui->pulseTimer = g_timeout_add(
      120,
      +[](gpointer data) -> gboolean {
        auto* ui = static_cast<UpdatePageState*>(data);
        if (!ui->alive || !ui->updating || !ui->progressBar) {
          ui->pulseTimer = 0;
          return G_SOURCE_REMOVE;
        }
        gtk_progress_bar_pulse(ui->progressBar);
        return G_SOURCE_CONTINUE;
      },
      ui);

  // Mirror stdout+stderr to ~/.cache/projectkey-update.log and stream lines to the UI
  std::filesystem::path logPath = UpdateLogPath();
  std::error_code ec;
  std::filesystem::create_directories(logPath.parent_path(), ec);
  auto logFile = std::make_shared<std::ofstream>(logPath, std::ios::trunc);
  if (GInputStream* pipe = g_subprocess_get_stdout_pipe(update)) {
    GDataInputStream* dataStream = g_data_input_stream_new(pipe);
    ReadNextUpdateLine(new UpdateStreamContext{held, dataStream, logFile});
  }

  struct Context {
    std::shared_ptr<UpdatePageState> ui;
    std::string settings;
  };
  auto* ctx = new Context{held, updatedSettings};
  g_subprocess_wait_check_async(
      update, nullptr,
      +[](GObject* source, GAsyncResult* result, gpointer data) {
        std::unique_ptr<Context> ctx(static_cast<Context*>(data));
        bool done = g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, nullptr);
        g_object_unref(source);
        ctx->ui->updating = false;
        if (done) {
          if (ctx->ui->alive) {
            if (ctx->ui->pulseTimer) {
              g_source_remove(ctx->ui->pulseTimer);
              ctx->ui->pulseTimer = 0;
            }
            if (ctx->ui->progressBar) gtk_progress_bar_set_fraction(ctx->ui->progressBar, 1.0);
            if (ctx->ui->progressLog) gtk_label_set_text(ctx->ui->progressLog, Interface::Tr("更新完成，正在重新啟動 Fcitx5…"));
          }
          if (GDBusConnection* bus = Bus()) {
            GVariant* restarted = g_dbus_connection_call_sync(bus, kFcitx, "/controller", "org.fcitx.Fcitx.Controller1", "Restart",
                                                              nullptr, nullptr, G_DBUS_CALL_FLAGS_NONE, 3000, nullptr, nullptr);
            if (restarted) g_variant_unref(restarted);
          }
          if (ctx->ui->alive) {
            const char* bin = ctx->settings.empty() ? "projectkey-settings" : ctx->settings.c_str();
            const char* settings[] = {bin, nullptr};
            bool launched = g_spawn_async(nullptr, const_cast<char**>(settings), nullptr, G_SPAWN_SEARCH_PATH, nullptr, nullptr, nullptr, nullptr);
            if (launched) {
              gtk_window_destroy(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(ctx->ui->statusRow))));
            } else {
              adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ctx->ui->statusRow), Interface::Tr("已更新完成"));
              adw_action_row_set_subtitle(ctx->ui->statusRow, Interface::Tr("請重新開啟設定視窗"));
            }
          }
        } else if (ctx->ui->alive) {
          StopProgressRow(ctx->ui.get());
          adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ctx->ui->statusRow), Interface::Tr("無法更新"));
          adw_action_row_set_subtitle(ctx->ui->statusRow, Interface::Tr("詳細記錄在 ~/.cache/projectkey-update.log"));
          GtkWidget* retry = gtk_button_new_with_label(Interface::Tr("重試"));
          gtk_widget_set_valign(retry, GTK_ALIGN_CENTER);
          g_signal_connect(retry, "clicked", G_CALLBACK(+[](GtkButton*, gpointer p) { CheckForUpdate(static_cast<UpdatePageState*>(p)); }), ctx->ui.get());
          gtk_box_append(GTK_BOX(ctx->ui->actionsBox), retry);
        }
      },
      ctx);
}

void ApplyUpdateResult(UpdatePageState* ui, const ReleaseManifest& manifest, bool ok) {
  ui->checking = false;
  ClearActions(ui);
  if (!manifest.releases.empty()) PopulateHistory(ui, manifest.releases);
  if (!ok || manifest.latest.empty()) {
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), Interface::Tr("無法檢查更新"));
    adw_action_row_set_subtitle(ui->statusRow, Interface::Tr("無法連線至更新伺服器或達到查詢上限"));
    GtkWidget* retry = gtk_button_new_with_label(Interface::Tr("重試"));
    gtk_widget_set_valign(retry, GTK_ALIGN_CENTER);
    g_signal_connect(retry, "clicked", G_CALLBACK(+[](GtkButton*, gpointer p) { CheckForUpdate(static_cast<UpdatePageState*>(p)); }), ui);
    gtk_box_append(GTK_BOX(ui->actionsBox), retry);
    GtkWidget* dl = gtk_link_button_new_with_label(kReleasesPage, Interface::Tr("下載頁"));
    gtk_widget_set_valign(dl, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(ui->actionsBox), dl);
    return;
  }
  if (IsNewerThanInstalled(manifest.latest)) {
    std::string title = Interface::Tr("有新版本可更新 v") + manifest.latest;
    std::filesystem::path brew = HomebrewPrefix();
    std::string sub = std::string(Interface::Tr("目前版本 v")) + PROJECTKEY_VERSION + " · " + Interface::Tr(brew.empty() ? "透過 install.sh（pkexec）升級" : "由 Homebrew 管理");
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), title.c_str());
    adw_action_row_set_subtitle(ui->statusRow, sub.c_str());
    ui->installShUrl = manifest.installShUrl;
    ui->installShDigest = manifest.installShDigest;

    GtkWidget* updateBtn = gtk_button_new_with_label((Interface::Tr("更新到 ") + manifest.latest).c_str());
    gtk_widget_set_valign(updateBtn, GTK_ALIGN_CENTER);
    gtk_widget_add_css_class(updateBtn, "suggested-action");
    g_signal_connect(
        updateBtn, "clicked",
        G_CALLBACK(+[](GtkButton*, gpointer p) {
          auto* ui = static_cast<UpdatePageState*>(p);
          std::filesystem::path brew = HomebrewPrefix();
          if (!brew.empty()) {
            RunUpdateProcess(ui, UpdateCommand(brew), Interface::Tr("Homebrew 從原始碼建置，約需幾分鐘…"), UpdatedSettings(brew));
          } else {
            RunUpdateProcess(ui, ScriptUpdateCommand(ui->installShUrl, ui->installShDigest),
                             Interface::Tr("正在透過 install.sh 更新（可能需要輸入系統密碼）…"), "");
          }
        }),
        ui);
    gtk_box_append(GTK_BOX(ui->actionsBox), updateBtn);

    if (brew.empty()) {
      GtkWidget* copyBtn = gtk_button_new_with_label(Interface::Tr("複製指令"));
      gtk_widget_set_valign(copyBtn, GTK_ALIGN_CENTER);
      g_signal_connect(
          copyBtn, "clicked",
          G_CALLBACK(+[](GtkButton* btn, gpointer) {
            gdk_clipboard_set_text(gtk_widget_get_clipboard(GTK_WIDGET(btn)), kInstallCommand);
            gtk_button_set_label(btn, Interface::Tr("已複製"));
          }),
          nullptr);
      gtk_box_append(GTK_BOX(ui->actionsBox), copyBtn);
    }

    // Show "新版有什麼" right beneath the update row if release notes are present
    for (const auto& rel : manifest.releases) {
      if (rel.version == manifest.latest) {
        GtkWidget* row = adw_preferences_row_new();
        gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), false);
        GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
        gtk_widget_set_margin_top(box, 12);
        gtk_widget_set_margin_bottom(box, 12);
        gtk_widget_set_margin_start(box, 14);
        gtk_widget_set_margin_end(box, 14);
        GtkWidget* hdr = gtk_label_new(("v" + rel.version + " " + Interface::Tr("新版有什麼")).c_str());
        gtk_label_set_xalign(GTK_LABEL(hdr), 0);
        gtk_widget_add_css_class(hdr, "heading");
        gtk_box_append(GTK_BOX(box), hdr);
        gtk_box_append(GTK_BOX(box), BuildReleaseBody(rel, false));
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), box);
        adw_preferences_group_add(ui->topGroup, row);
        ui->whatsNewRow = row;
        break;
      }
    }
  } else {
    adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), (Interface::Tr("已是最新版本 v") + std::string(PROJECTKEY_VERSION)).c_str());
    adw_action_row_set_subtitle(ui->statusRow, Interface::Tr("目前沒有可用的更新"));
    GtkWidget* checkBtn = gtk_button_new_with_label(Interface::Tr("檢查更新"));
    gtk_widget_set_valign(checkBtn, GTK_ALIGN_CENTER);
    g_signal_connect(checkBtn, "clicked", G_CALLBACK(+[](GtkButton*, gpointer p) { CheckForUpdate(static_cast<UpdatePageState*>(p)); }), ui);
    gtk_box_append(GTK_BOX(ui->actionsBox), checkBtn);
  }
}

void FetchUpdateFrom(UpdatePageState* ui, const char* url, bool fallbackToGitHub) {
  if (!ui->alive) return;
  SoupSession* session = soup_session_new_with_options("user-agent", "ProjectKey", nullptr);
  SoupMessage* message = soup_message_new("GET", url);
  struct Req {
    std::shared_ptr<UpdatePageState> ui;
    bool fallback;
  };
  auto* req = new Req{ui->shared_from_this(), fallbackToGitHub};
  soup_session_send_and_read_async(
      session, message, G_PRIORITY_DEFAULT, ui->cancellable,
      +[](GObject* source, GAsyncResult* result, gpointer data) {
        std::unique_ptr<Req> req(static_cast<Req*>(data));
        SoupSession* session = SOUP_SESSION(source);
        GBytes* body = soup_session_send_and_read_finish(session, result, nullptr);
        SoupMessage* message = soup_session_get_async_result_message(session, result);
        ReleaseManifest manifest;
        bool ok = false;
        if (body && message && soup_message_get_status(message) == SOUP_STATUS_OK) {
          gsize size = 0;
          const char* raw = static_cast<const char*>(g_bytes_get_data(body, &size));
          ok = ParseManifestJson(raw, size, manifest) && !manifest.latest.empty();
        }
        if (body) g_bytes_unref(body);
        g_object_unref(session);
        if (!req->ui->alive) return;
        if (!ok && req->fallback) {
          FetchUpdateFrom(req->ui.get(), kReleases, false);
          return;
        }
        ApplyUpdateResult(req->ui.get(), manifest, ok);
      },
      req);
  g_object_unref(message);
}

void CheckForUpdate(UpdatePageState* ui) {
#ifdef PROJECTKEY_OFFLINE
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), (Interface::Tr("目前版本 v") + std::string(PROJECTKEY_VERSION)).c_str());
  adw_action_row_set_subtitle(ui->statusRow, "離線版：不會連線檢查更新");
  return;
#endif
  if (ui->checking || ui->updating) return;
  ui->checking = true;
  ClearActions(ui);
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(ui->statusRow), Interface::Tr("正在檢查更新…"));
  adw_action_row_set_subtitle(ui->statusRow, (Interface::Tr("目前版本 v") + std::string(PROJECTKEY_VERSION)).c_str());
  FetchUpdateFrom(ui, kAllReleases, true);
}

// The add-on (Rows.h) whose row the label is on, the 進階模型's or the 語音模型's; null on the
// 選字模型 row, whose downloads go to DownloadedModels().
const AddOn* AddOnOf(GtkLabel* label) { return static_cast<const AddOn*>(g_object_get_data(G_OBJECT(label), "addon")); }
std::filesystem::path FolderOf(GtkLabel* label) { return AddOnOf(label) ? AddOnOf(label)->downloaded() : DownloadedModels(); }
std::string InstalledText(GtkLabel* label) { return AddOnOf(label) ? Interface::Label(InstalledAddOnText(*AddOnOf(label))) : Interface::Label(InstalledModelsText()); }

void CheckForModels(GtkLabel* label);

void RetryModels(GtkLabel* label) {
  if (!AddOnOf(label) || g_object_get_data(G_OBJECT(label), "checking")) return;
  gtk_label_set_text(label, Interface::Tr("檢查中…"));
  CheckForModels(label);
}

void ModelsFailure(GtkLabel* label, bool checking) {
  if (!AddOnOf(label)) return gtk_label_set_text(label, Interface::Tr("無法下載"));
  std::string message = checking ? InstalledText(label) + "\n" + Interface::Tr("檢查失敗") : Interface::Tr("下載失敗");
  message += std::string(" <a href=\"#\">") + Interface::Tr("重試") + "</a>";
  gtk_label_set_markup(label, message.c_str());
}

// A models or add-on download in progress, one file after another.
struct ModelsDownload {
  GtkLabel* label;
  SoupSession* session;
  NewerModels models;
  ModelsStage stage;
  size_t index = 0;
  long long done = 0;
  std::ofstream out;
  GChecksum* hash = nullptr;
  GInputStream* in = nullptr;
  char buffer[1 << 16];
};

void EndModelsDownload(ModelsDownload* download, bool done) {
  if (!done) download->stage.abandon();
  if (done) gtk_label_set_text(download->label, InstalledText(download->label).c_str());
  else ModelsFailure(download->label, false);
  // A failed retry may have removed the last partial download.
  // The window may have been closed meanwhile, which frees the button but not the label this holds.
  if (auto* remove = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(download->label), "remove"));
      remove && gtk_widget_get_parent(GTK_WIDGET(download->label))) {
    gtk_widget_set_visible(remove, CanRemoveAddOn(*AddOnOf(download->label)));
  }
  if (download->in) g_object_unref(download->in);
  if (download->hash) g_checksum_free(download->hash);
  g_object_unref(download->label);
  g_object_unref(download->session);
  delete download;
}

void NextModelsFile(ModelsDownload* download);

void ReadModelsFile(ModelsDownload* download) {
  g_input_stream_read_async(
      download->in, download->buffer, sizeof download->buffer, G_PRIORITY_DEFAULT, nullptr,
      +[](GObject* source, GAsyncResult* result, gpointer data) {
        auto* download = static_cast<ModelsDownload*>(data);
        gssize read = g_input_stream_read_finish(G_INPUT_STREAM(source), result, nullptr);
        if (read < 0) return EndModelsDownload(download, false);
        if (read > 0) {
          download->out.write(download->buffer, read);
          g_checksum_update(download->hash, reinterpret_cast<const guchar*>(download->buffer), read);
          long long total = std::max(1LL, download->models.bytes());  // a file without a size must not divide by zero
          long long before = download->done * 100 / total;
          download->done += read;
          long long percent = download->done * 100 / total;
          if (percent != before) gtk_label_set_text(download->label, (Interface::Tr("下載中 ") + std::to_string(percent) + "%").c_str());
          return ReadModelsFile(download);
        }
        download->out.close();
        std::string digest = std::string("sha256:") + g_checksum_get_string(download->hash);
        g_checksum_free(download->hash);
        download->hash = nullptr;
        g_object_unref(download->in);
        download->in = nullptr;
        if (!download->out || digest != download->models.files[download->index].digest) return EndModelsDownload(download, false);
        download->index++;
        NextModelsFile(download);
      },
      download);
}

void NextModelsFile(ModelsDownload* download) {
  if (download->index == download->models.files.size()) {
    bool done = download->stage.finish();
    if (done) {
      g_dbus_connection_call(Bus(), kFcitx, "/projectkey", "org.projectkey.Engine", "ReloadModels", nullptr, nullptr,
                             G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
    }
    return EndModelsDownload(download, done);
  }
  const ModelsFile& file = download->models.files[download->index];
  download->out.open(download->stage.path / file.name, std::ios::binary);
  SoupMessage* message = soup_message_new("GET", file.url.c_str());
  if (!download->out || !message) {
    if (message) g_object_unref(message);
    return EndModelsDownload(download, false);
  }
  download->hash = g_checksum_new(G_CHECKSUM_SHA256);
  soup_session_send_async(
      download->session, message, G_PRIORITY_DEFAULT, nullptr,
      +[](GObject* source, GAsyncResult* result, gpointer data) {
        auto* download = static_cast<ModelsDownload*>(data);
        GInputStream* in = soup_session_send_finish(SOUP_SESSION(source), result, nullptr);
        SoupMessage* message = soup_session_get_async_result_message(SOUP_SESSION(source), result);
        if (!in || !message || soup_message_get_status(message) != SOUP_STATUS_OK) {
          if (in) g_object_unref(in);
          return EndModelsDownload(download, false);
        }
        download->in = in;
        ReadModelsFile(download);
      },
      download);
  g_object_unref(message);
}

// The models CheckForModels offered on the label.
void StartModelsDownload(GtkLabel* label) {
  auto* newer = static_cast<NewerModels*>(g_object_get_data(G_OBJECT(label), "models"));
  if (!newer) return;  // already started
  auto stage = StartModels(newer->date, FolderOf(label));
  if (!stage.lock) {
    g_object_set_data(G_OBJECT(label), "models", nullptr);
    return ModelsFailure(label, false);
  }
  if (auto* remove = static_cast<GtkWidget*>(g_object_get_data(G_OBJECT(label), "remove"))) gtk_widget_set_visible(remove, false);
  gtk_label_set_text(label, Interface::Tr("下載中 0%"));  // no link left to follow again
  g_object_ref(label);
  NextModelsFile(new ModelsDownload{label, soup_session_new_with_options("user-agent", "ProjectKey", nullptr), *newer, std::move(stage)});
  g_object_set_data(G_OBJECT(label), "models", nullptr);
}

// Offers the newest models release, or an add-on's on its row (Rows.h), as a link that downloads it.
void CheckForModels(GtkLabel* label) {
#ifdef PROJECTKEY_OFFLINE
  return;
#endif
  g_object_set_data(G_OBJECT(label), "checking", GINT_TO_POINTER(1));
  g_object_set_data(G_OBJECT(label), "models", nullptr);
  static std::vector<GtkLabel*> pending;
  g_object_ref(label);
  pending.push_back(label);
  if (pending.size() > 1) return;
  SoupSession* session = soup_session_new_with_options("user-agent", "ProjectKey", nullptr);
  SoupMessage* message = soup_message_new("GET", kAllReleases);

  soup_session_send_and_read_async(
      session, message, G_PRIORITY_DEFAULT, nullptr,
      +[](GObject* source, GAsyncResult* result, gpointer) {
        SoupSession* session = SOUP_SESSION(source);
        GBytes* body = soup_session_send_and_read_finish(session, result, nullptr);
        SoupMessage* message = soup_session_get_async_result_message(session, result);
        std::vector<ModelsRelease> releases;
        if (body && message && soup_message_get_status(message) == SOUP_STATUS_OK) {
          JsonParser* parser = json_parser_new();
          gsize size = 0;
          const char* text = static_cast<const char*>(g_bytes_get_data(body, &size));
          JsonNode* root = json_parser_load_from_data(parser, text, static_cast<gssize>(size), nullptr) ? json_parser_get_root(parser) : nullptr;
          JsonArray* array = root && JSON_NODE_HOLDS_ARRAY(root) ? json_node_get_array(root) : nullptr;
          for (guint i = 0; array && i < json_array_get_length(array); i++) {
            JsonObject* release = json_array_get_object_element(array, i);
            if (!release || !json_object_has_member(release, "tag_name") || !json_object_has_member(release, "assets")) continue;
            ModelsRelease parsed{json_object_get_string_member_with_default(release, "tag_name", ""),
                                 json_object_get_boolean_member_with_default(release, "draft", false) != FALSE, {}};
            JsonArray* assets = json_object_get_array_member(release, "assets");
            for (guint j = 0; assets && j < json_array_get_length(assets); j++) {
              JsonObject* file = json_array_get_object_element(assets, j);
              const char* digest = file ? json_object_get_string_member_with_default(file, "digest", nullptr) : nullptr;
              if (!digest) continue;
              parsed.files.push_back({json_object_get_string_member_with_default(file, "name", ""), digest,
                                      json_object_get_string_member_with_default(file, "browser_download_url", ""),
                                      json_object_get_int_member_with_default(file, "size", 0)});
            }
            releases.push_back(std::move(parsed));
          }
          g_object_unref(parser);
        }
        if (body) g_bytes_unref(body);
        for (auto* label : std::exchange(pending, {})) {
          g_object_set_data(G_OBJECT(label), "checking", nullptr);
          NewerModels newer = AddOnOf(label) ? FindNewerAddOn(releases, *AddOnOf(label)) : FindNewerModels(releases);
          if (!newer.date.empty()) {
            char* markup = g_markup_printf_escaped("<a href=\"#\">%s %s（%lld MB）</a>", Interface::Label(DownloadAction(AddOnOf(label))).c_str(), newer.date.c_str(), newer.bytes() / 1000000);
            gtk_label_set_markup(label, markup);
            g_free(markup);
            g_object_set_data_full(G_OBJECT(label), "models", new NewerModels(std::move(newer)),
                                   +[](gpointer data) { delete static_cast<NewerModels*>(data); });
            if (!AddOnOf(label)) g_signal_connect(label, "activate-link", G_CALLBACK(Later<StartModelsDownload>), nullptr);
            // The welcome window's 選字模型 row downloads it without asking.
            if (g_object_get_data(G_OBJECT(label), "automatic")) StartModelsDownload(label);
          } else if (const auto* addOn = AddOnOf(label)) {
            if (AddOnVersion(*addOn).empty()) ModelsFailure(label, true);
            else gtk_label_set_text(label, Interface::Label(InstalledAddOnText(*addOn)).c_str());
          }
          g_object_unref(label);
        }
        g_object_unref(session);
      },
      nullptr);
  g_object_unref(message);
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

#ifdef PROJECTKEY_ADVANCED_MODEL
// 進階模型 or 語音模型: its version, or a link that downloads a newer one (CheckForModels), and 移除
// once one is downloaded. The addon loads it, and drops it after a removal, when told to reload its models.
GtkWidget* AddOnRow(const AddOn& addOn) {
  GtkWidget* value = nullptr;
  GtkWidget* row = InfoRow(addOn.title, &value, Interface::Label(InstalledAddOnText(addOn)).c_str());
  gtk_label_set_selectable(GTK_LABEL(value), false);  // it may become a link
  g_object_set_data(G_OBJECT(value), "addon", const_cast<AddOn*>(&addOn));
  g_signal_connect(value, "activate-link", G_CALLBACK((+[](GtkLabel* label, const char* uri, gpointer data) -> gboolean {
                     return g_object_get_data(G_OBJECT(label), "models") ? Later<StartModelsDownload>(label, uri, data)
                                                                         : Later<RetryModels>(label, uri, data);
                   })), nullptr);
  GtkWidget* remove = gtk_button_new_with_label("移除");
  gtk_widget_set_valign(remove, GTK_ALIGN_CENTER);
  gtk_widget_set_visible(remove, CanRemoveAddOn(addOn));
  g_object_set_data(G_OBJECT(value), "remove", remove);
  g_object_set_data(G_OBJECT(remove), "label", value);
  g_signal_connect(remove, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer) {
                     const AddOn& addOn = *AddOnOf(GTK_LABEL(g_object_get_data(G_OBJECT(button), "label")));
                     AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr(addOn.removeTitle), Interface::Tr(addOn.removeBody));
                     adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "remove", Interface::Tr("移除"), nullptr);
                     adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "remove", ADW_RESPONSE_DESTRUCTIVE);
                     adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
                     adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
                     g_signal_connect(dialog, "response", G_CALLBACK((+[](AdwAlertDialog*, const char* response, gpointer data) {
                                        if (std::strcmp(response, "remove") != 0) return;
                                        auto* button = GTK_WIDGET(data);
                                        auto* label = GTK_LABEL(g_object_get_data(G_OBJECT(button), "label"));
                                        const AddOn& addOn = *AddOnOf(label);
                                        bool removed = RemoveAddOn(addOn);
                                        g_dbus_connection_call(Bus(), kFcitx, "/projectkey", "org.projectkey.Engine", "ReloadModels", nullptr,
                                                               nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
                                        if (!removed) {
                                          AdwDialog* failed = adw_alert_dialog_new(Interface::Tr("無法移除"), (std::string(addOn.title) + "的檔案仍在資料夾中。").c_str());
                                          adw_alert_dialog_add_response(ADW_ALERT_DIALOG(failed), "close", Interface::Tr("好"));
                                          adw_dialog_present(failed, button);
                                          return;
                                        }
                                        gtk_widget_set_visible(button, false);
                                        gtk_label_set_text(label, Interface::Label(InstalledAddOnText(addOn)).c_str());
                                        CheckForModels(label);  // offers it again
                                      })),
                                      button);
                     adw_dialog_present(dialog, GTK_WIDGET(button));
                   })),
                   nullptr);
  adw_action_row_add_suffix(ADW_ACTION_ROW(row), remove);
  CheckForModels(GTK_LABEL(value));
  return row;
}
#endif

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
    g_dbus_connection_call(bus, kFcitx, "/projectkey", "org.projectkey.Engine", "ClearChoices", nullptr, nullptr,
                           G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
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
  for (auto* child = gtk_widget_get_first_child(widget); child; child = gtk_widget_get_next_sibling(child))
    TranslateWidgets(child);
}

void RefreshLanguage(GtkDropDown* picker) {
  auto* root = GTK_WIDGET(gtk_widget_get_root(GTK_WIDGET(picker)));
  if (!root) return;
  TranslateWidgets(root);
  if (auto* stack = GTK_STACK(g_object_get_data(G_OBJECT(root), "settings-stack")))
    g_object_notify(G_OBJECT(stack), "visible-child-name");
  g_object_set_data(G_OBJECT(picker), "refreshing", GINT_TO_POINTER(1));
  const char* system[] = {Interface::Tr("跟隨系統"), nullptr};
  gtk_string_list_splice(GTK_STRING_LIST(gtk_drop_down_get_model(picker)), 0, 1, system);
  gtk_drop_down_set_selected(picker, Interface::selection);
  g_object_set_data(G_OBJECT(picker), "refreshing", nullptr);
}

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

void Activate(GtkApplication* app) {
  const std::map<std::string, std::string> config = ReadConfig();
  const bool available = !config.empty();
  auto text = [&config](const char* key) {
    auto it = config.find(key);
    return it == config.end() ? std::string() : it->second;
  };

  // A page for each section, listed in a sidebar as the other platforms' windows list them.
  struct Listed {
    const char* title;
    const char* icon;
    const char* category = nullptr;
  };
  std::vector<Listed> listed;
  GtkWidget* list = gtk_list_box_new();
  GtkWidget* stack = gtk_stack_new();
  GtkWidget* reset = nullptr;  // 重設, which goes under 關於
  const Group* resetSection = nullptr;
  auto* gated = new Gated;  // owned by the stack, below
  GtkWidget* pair = nullptr;
  for (const Group& section : Groups()) {
    std::vector<GtkWidget*> groups;  // the page's, from its headings (Row::kHeading)
    bool filled = false;             // the last group has rows
    auto begin = [&groups, &filled, available](const char* title) {
      groups.push_back(adw_preferences_group_new());
      gtk_widget_set_sensitive(groups.back(), available);
      if (*title) adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(groups.back()), title);
      filled = false;
    };
    begin("");
    if (!strcmp(section.title, "一般設定")) {
      gtk_widget_set_sensitive(groups.back(), true);
      auto* language = adw_action_row_new();
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(language), "介面語言");
      adw_action_row_set_subtitle(ADW_ACTION_ROW(language), "設定、選單和提示的顯示語言，不影響輸入方式。");
      auto* picker = LanguageChoice();
      adw_action_row_add_suffix(ADW_ACTION_ROW(language), picker);
      adw_action_row_set_activatable_widget(ADW_ACTION_ROW(language), picker);
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(groups.back()), language);
      filled = true;
    }
    std::map<Row::Section, GtkWidget*> inputGroups;
    GtkWidget* keyboard = nullptr;
    GtkWidget* toggle = nullptr;
    auto add = [&groups, &filled, gated](GtkWidget* widget, const Row& row) {
      if (row.detail && row.kind != Row::kThemeColor) adw_action_row_set_subtitle(ADW_ACTION_ROW(widget), row.detail);  // ShowTheme shows it
      if (row.key && *row.key) gated->rows.emplace_back(&row, widget);
      adw_preferences_group_add(ADW_PREFERENCES_GROUP(groups.back()), widget);
      filled = true;
    };
    std::map<std::string, GtkWidget*> statsChoices;
    for (const Row& listed : section.rows) {
#ifdef PROJECTKEY_ADVANCED_MODEL
      const Row& row = listed.kind == Row::kMicrophone ? MicrophoneChoice(listed, ProjectKey::Microphone::Names(), text(listed.key)) : listed;
#else
      const Row& row = listed;
#endif
      GtkWidget* widget = nullptr;
      if (row.kind == Row::kHeading) {
        if (filled) {
          begin(row.title);
        } else if (*row.title) {
          adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(groups.back()), row.title);
        }
        if (row.section != Row::Section::Plain) inputGroups.emplace(row.section, groups.back());
        continue;
      } else if (row.kind == Row::kToggle) {
        if (!strcmp(row.key, "TraditionalChinese") || !strcmp(row.key, "Simplified")) {
          keyboard = adw_action_row_new();
          adw_preferences_row_set_title(ADW_PREFERENCES_ROW(keyboard), row.title);
          if (row.detail) gtk_widget_set_tooltip_text(keyboard, row.detail);
          toggle = gtk_switch_new();
          gtk_switch_set_active(GTK_SWITCH(toggle), text(row.key) == "True");
          gtk_widget_set_valign(toggle, GTK_ALIGN_CENTER);
          gtk_accessible_update_property(GTK_ACCESSIBLE(toggle), GTK_ACCESSIBLE_PROPERTY_LABEL, row.title, -1);
          g_signal_connect(toggle, "notify::active", G_CALLBACK(ToggleChanged), const_cast<char*>(row.key));
          g_signal_connect_swapped(toggle, "notify::active", G_CALLBACK(RefreshEnabled), gated);
          gated->rows.emplace_back(&row, toggle);
          continue;
        }
        widget = adw_switch_row_new();
        adw_switch_row_set_active(ADW_SWITCH_ROW(widget), text(row.key) == "True");
        g_signal_connect(widget, "notify::active", G_CALLBACK(ToggleChanged), const_cast<char*>(row.key));
        g_signal_connect_swapped(widget, "notify::active", G_CALLBACK(RefreshEnabled), gated);  // once saved
      } else if (row.kind == Row::kChoice) {
        widget = adw_combo_row_new();
        if (!strcmp(row.key, "StatsShape") || !strcmp(row.key, "StatsLegends")) statsChoices[row.key] = widget;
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
      } else if (row.kind == Row::kInputMethod) {
        widget = gtk_drop_down_new(nullptr, nullptr);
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
        g_object_bind_property(toggle, "active", selectors, "visible", G_BINDING_SYNC_CREATE);
        adw_action_row_add_suffix(ADW_ACTION_ROW(keyboard), selectors);
        adw_action_row_add_suffix(ADW_ACTION_ROW(keyboard), toggle);
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(groups.back()), keyboard);
        filled = true;
        continue;
      } else if (row.kind == Row::kThemeColor) {
        widget = ThemeColorRow(row, text(row.key), text(CustomColorKey(row).c_str()));
      } else if (row.kind == Row::kSelectionKeys) {
        widget = adw_action_row_new();
        GtkWidget* entry = gtk_entry_new();
        gtk_entry_set_max_length(GTK_ENTRY(entry), 9);
        gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "asdfghjkl");
        gtk_editable_set_text(GTK_EDITABLE(entry), text(row.key).c_str());
        gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
        g_signal_connect(entry, "changed", G_CALLBACK(SelectionKeysChanged), widget);
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), entry);
      } else if (row.kind == Row::kKey || row.kind == Row::kShortcut) {
        widget = adw_action_row_new();
        GtkWidget* change = gtk_button_new_with_label(Interface::Label(KeyLabel(text(row.key))).c_str());
        gtk_widget_set_valign(change, GTK_ALIGN_CENTER);
        g_signal_connect(change, "clicked", G_CALLBACK(RecordKey), const_cast<Row*>(&row));
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), change);
      } else if (row.kind == Row::kEditPhrases) {
        widget = adw_action_row_new();
        GtkWidget* edit = gtk_button_new_with_label("編輯…");
        gtk_widget_set_valign(edit, GTK_ALIGN_CENTER);
        g_signal_connect(edit, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer data) {
                           EditWords(GTK_WINDOW(gtk_widget_get_root(GTK_WIDGET(button))), static_cast<const Row*>(data)->key);
                         })),
                         const_cast<Row*>(&row));
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), edit);
#ifdef PROJECTKEY_ADVANCED_MODEL
      } else if (row.kind == Row::kSpeechModel) {
        widget = AddOnRow(SpeechAddOn(row.key));
#endif
      } else if (row.kind == Row::kStats) {
        StatsStyles();
        begin(row.title);
        auto* report = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
        for (const auto& [key, combo] : statsChoices) {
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
        adw_preferences_group_set_header_suffix(ADW_PREFERENCES_GROUP(groups.back()), reload);
        g_signal_connect_swapped(reload, "clicked", G_CALLBACK(+[](GtkWidget* box) { PaintStats(box); }), report);
        g_signal_connect(clear, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer label) {
          AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr("清除所有打字統計？"), Interface::Tr("此操作無法復原。"));
          adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "clear", Interface::Tr("清除"), nullptr);
          adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "clear", ADW_RESPONSE_DESTRUCTIVE);
          adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
          g_signal_connect_object(dialog, "response", G_CALLBACK(+[](AdwAlertDialog*, const char* response, gpointer target) {
            if (!g_str_equal(response, "clear")) return;
            PaintStats(GTK_WIDGET(target), true);
          }), G_OBJECT(label), G_CONNECT_DEFAULT);
          adw_dialog_present(dialog, GTK_WIDGET(button));
        }), report);
        auto* card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        gtk_widget_add_css_class(card, "card");
        gtk_widget_set_margin_start(report, 14);
        gtk_widget_set_margin_end(report, 14);
        gtk_widget_set_margin_top(report, 14);
        gtk_widget_set_margin_bottom(report, 14);
        gtk_box_append(GTK_BOX(card), report);
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(groups.back()), card);
        adw_preferences_group_add(ADW_PREFERENCES_GROUP(groups.back()), clear);
        PaintStats(report);
        continue;
      } else if (row.kind == Row::kShowFolder) {
        widget = adw_action_row_new();
        GtkWidget* show = gtk_button_new_with_label("顯示");
        gtk_widget_set_valign(show, GTK_ALIGN_CENTER);
        g_signal_connect(show, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer) {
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
                         })),
                         nullptr);
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), show);
      } else if (row.kind == Row::kRestore) {
        widget = adw_action_row_new();
        GtkWidget* restore = gtk_button_new_with_label("恢復…");
        gtk_widget_set_valign(restore, GTK_ALIGN_CENTER);
        g_signal_connect(restore, "clicked", G_CALLBACK((+[](GtkButton* button, gpointer) {
                           AdwDialog* dialog = adw_alert_dialog_new(Interface::Tr(kRestoreTitle), Interface::Tr(kRestoreBody));
                           adw_alert_dialog_add_responses(ADW_ALERT_DIALOG(dialog), "cancel", Interface::Tr("取消"), "settings", Interface::Tr("恢復設定"), "data",
                                                          Interface::Tr("一併刪除資料"), nullptr);
                           adw_alert_dialog_set_response_appearance(ADW_ALERT_DIALOG(dialog), "data", ADW_RESPONSE_DESTRUCTIVE);
                           adw_alert_dialog_set_default_response(ADW_ALERT_DIALOG(dialog), "cancel");
                           adw_alert_dialog_set_close_response(ADW_ALERT_DIALOG(dialog), "cancel");
                           g_signal_connect(dialog, "response", G_CALLBACK(Restore), button);
                           adw_dialog_present(dialog, GTK_WIDGET(button));
                         })),
                         nullptr);
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), restore);
      } else {
        widget = adw_action_row_new();
        GtkWidget* manage = gtk_button_new_with_label("管理…");
        gtk_widget_set_valign(manage, GTK_ALIGN_CENTER);
        g_signal_connect(manage, "clicked", G_CALLBACK(+[](GtkButton* button, gpointer) { ShowLearningRecords(GTK_WIDGET(button)); }), nullptr);
        adw_action_row_add_suffix(ADW_ACTION_ROW(widget), manage);
      }
      adw_preferences_row_set_title(ADW_PREFERENCES_ROW(widget), row.title);
      add(widget, row);
    }
    if (section.rows.front().kind == Row::kRestore) {
      adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(groups.front()), section.title);
      reset = groups.front();
      resetSection = &section;
      continue;
    }
    listed.push_back({section.title, section.icon, section.category});
    GtkWidget* page;
    if (!strcmp(section.title, kInputSettings)) {
      auto* column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 20);
      for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(column, 24);
      gtk_widget_set_margin_top(column, 8);
      pair = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
      gtk_box_set_homogeneous(GTK_BOX(pair), true);
      gtk_box_append(GTK_BOX(column), inputGroups.at(Row::Section::Keyboards));
      gtk_box_append(GTK_BOX(column), pair);
      for (auto i : {Row::Section::Zhuyin, Row::Section::Pinyin}) {
        gtk_widget_set_valign(inputGroups.at(i), GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(pair), inputGroups.at(i));
      }
      gtk_box_append(GTK_BOX(column), inputGroups.at(Row::Section::Shared));
      auto* clamp = adw_clamp_new();
      adw_clamp_set_maximum_size(ADW_CLAMP(clamp), 690);
      adw_clamp_set_tightening_threshold(ADW_CLAMP(clamp), 640);
      adw_clamp_set_child(ADW_CLAMP(clamp), column);
      page = gtk_scrolled_window_new();
      gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(page), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
      gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(page), clamp);
    } else {
      page = adw_preferences_page_new();
      for (GtkWidget* group : groups) adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(group));
    }
    gtk_stack_add_named(GTK_STACK(stack), page, section.title);
  }
  g_object_set_data_full(G_OBJECT(stack), "gated", gated, +[](gpointer data) { delete static_cast<Gated*>(data); });
  if (available) RefreshEnabled(gated);

  // Updates page (top: update check + What's New; middle: settings; bottom: collapsible Traditional Chinese history)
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
  updateState->actionsBox = actionsBox;
  updateState->topGroup = ADW_PREFERENCES_GROUP(updateTopGroup);
  updateState->historyGroup = ADW_PREFERENCES_GROUP(historyGroup);
  PopulateHistory(updateState, LoadBundledChangelog());
  CheckForUpdate(updateState);

  gtk_stack_add_named(GTK_STACK(stack), updatesPage, "更新");
  listed.push_back({"更新", "software-update-available-symbolic", "系統"});

  GtkWidget* credits = adw_preferences_group_new();
  adw_preferences_group_set_title(ADW_PREFERENCES_GROUP(credits), "專案資訊");
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), InfoRow("版本", &value, PROJECTKEY_VERSION));
  GtkWidget* diagnostics = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(diagnostics), "自我診斷");
  gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(diagnostics), true);
  adw_action_row_add_suffix(ADW_ACTION_ROW(diagnostics), gtk_image_new_from_icon_name("go-next-symbolic"));
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), diagnostics);
  g_signal_connect(diagnostics, "activated", G_CALLBACK(+[](AdwActionRow* row, gpointer) {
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
  }), nullptr);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), InfoRow("授權", &value, "MITNC-1.0"));
  GtkWidget* repo = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(repo), "GitHub");
  GtkWidget* project = gtk_link_button_new_with_label(kRepository, "KoukeNeko/Project-Key");
  gtk_widget_set_valign(project, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(repo), project);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), repo);
  GtkWidget* privacy = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(privacy), "隱私權政策");
  GtkWidget* policyLink = gtk_link_button_new_with_label(kPrivacyUrl, "PRIVACY.md");
  gtk_widget_set_valign(policyLink, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(privacy), policyLink);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), privacy);
  GtkWidget* engine = adw_action_row_new();
  adw_preferences_row_set_title(ADW_PREFERENCES_ROW(engine), "引擎與詞庫");
  GtkWidget* link = gtk_link_button_new_with_label(kEngineUrl, "McBopomofo");
  gtk_widget_set_valign(link, GTK_ALIGN_CENTER);
  adw_action_row_add_suffix(ADW_ACTION_ROW(engine), link);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(credits), engine);
  GtkWidget* page = adw_preferences_page_new();
  adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(credits));
  auto people = Contributors();
  if (!people.empty()) {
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
    adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), group);
  }
  if (reset) adw_preferences_page_add(ADW_PREFERENCES_PAGE(page), ADW_PREFERENCES_GROUP(reset));
  gtk_stack_add_named(GTK_STACK(stack), page, "關於");
  listed.push_back({"關於", resetSection ? resetSection->icon : "help-about-symbolic", nullptr});

  // The page, under a header bar that names it.
  GtkWidget* view = adw_toolbar_view_new();
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), adw_header_bar_new());
  if (!available) {
    GtkWidget* missing = adw_banner_new(Interface::Tr("讀不到設定：Fcitx5 沒有在執行，或沒有安裝 Project Key。"));
    adw_banner_set_revealed(ADW_BANNER(missing), true);
    adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), missing);
  }
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), stack);
  AdwNavigationPage* content = adw_navigation_page_new(view, listed.front().title);

  // The sidebar uses the same category headings as the Qt window.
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
  GtkWidget* scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), list);
  GtkWidget* sidebarView = adw_toolbar_view_new();
  GtkWidget* sidebarBar = adw_header_bar_new();
  adw_header_bar_set_title_widget(ADW_HEADER_BAR(sidebarBar), adw_window_title_new("Project Key 設定", ""));
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(sidebarView), sidebarBar);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(sidebarView), scroll);

  GtkWidget* split = adw_navigation_split_view_new();
  adw_navigation_split_view_set_sidebar(ADW_NAVIGATION_SPLIT_VIEW(split), adw_navigation_page_new(sidebarView, "Project Key 設定"));
  adw_navigation_split_view_set_content(ADW_NAVIGATION_SPLIT_VIEW(split), content);
  adw_navigation_split_view_set_min_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(split), 200);
  adw_navigation_split_view_set_max_sidebar_width(ADW_NAVIGATION_SPLIT_VIEW(split), 200);
  GtkWidget* window = adw_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), "Project Key 設定");
  gtk_window_set_icon_name(GTK_WINDOW(window), "fcitx-projectkey");
  gtk_stack_set_vhomogeneous(GTK_STACK(stack), false);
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
  GtkWidget *add, *added, *shortcut, *inUse, *hints, *text, *done;
  GtkWidget* marks[3];
  int step = -1;
  bool addFailed = false;
};

// A step's mark: done, the step to do now, or not yet.
void SetMark(GtkWidget* mark, int step, int row) {
  gtk_label_set_text(GTK_LABEL(mark), step > row ? "✓" : step == row ? "●" : "○");
  for (const char* style : {"success", "accent", "dim-label"}) gtk_widget_remove_css_class(mark, style);
  gtk_widget_add_css_class(mark, step > row ? "success" : step == row ? "accent" : "dim-label");
}

void RefreshWelcome(Welcome* welcome) {
  std::optional<InputMethodGroup> group = CurrentGroup();
  GtkTextIter start, end;
  gtk_text_buffer_get_bounds(gtk_text_view_get_buffer(GTK_TEXT_VIEW(welcome->text)), &start, &end);
  bool added = InputMethodAdded(group), tried = !gtk_text_iter_equal(&start, &end);
  int step = WelcomeStep(added, added && InputMethodInUse(), tried);
  // Fcitx5 not running, or running without the addon it would add.
  gtk_label_set_text(GTK_LABEL(welcome->added), Interface::Tr(added ? "已加入" : !group ? "Fcitx5 沒有執行" : "請重新啟動 Fcitx5"));
  gtk_widget_set_visible(welcome->added, step > 0 || !group || welcome->addFailed);
  gtk_widget_set_visible(welcome->add, step == 0 && group && !welcome->addFailed);
  if (step == welcome->step) return;
  welcome->step = step;
  for (int row = 0; row < 3; row++) SetMark(welcome->marks[row], step, row);
  gtk_widget_set_visible(welcome->shortcut, step <= 1);
  gtk_widget_set_visible(welcome->inUse, step > 1);
  gtk_widget_set_opacity(welcome->shortcut, step == 1 ? 1 : 0.55);
  gtk_widget_set_opacity(welcome->hints, step >= 2 ? 1 : 0.5);
  gtk_widget_set_opacity(welcome->text, step >= 2 ? 1 : 0.5);
  gtk_widget_set_sensitive(welcome->text, step >= 1);
  if (step == 3) {
    gtk_widget_add_css_class(welcome->done, "suggested-action");
  } else {
    gtk_widget_remove_css_class(welcome->done, "suggested-action");
  }
  if (step == 2) gtk_widget_grab_focus(welcome->text);  // the switch landed: type here next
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

GtkWidget* DimLabel(const char* text) {
  GtkWidget* label = gtk_label_new(text);
  gtk_widget_add_css_class(label, "dim-label");
  return label;
}

GtkWidget* Hint(const char* accelerator, const char* text) {
  GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_append(GTK_BOX(box), gtk_shortcut_label_new(accelerator));
  GtkWidget* label = DimLabel(text);
  gtk_widget_add_css_class(label, "caption");
  gtk_box_append(GTK_BOX(box), label);
  return box;
}

void ActivateWelcome(GtkApplication* app) {
  auto* welcome = new Welcome;
  GtkWidget* content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 20);
  for (auto margin : {gtk_widget_set_margin_start, gtk_widget_set_margin_end, gtk_widget_set_margin_bottom}) margin(content, 24);

  GtkWidget* header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget* icon = gtk_image_new_from_icon_name("fcitx-projectkey");  // the input method's own icon
  gtk_image_set_pixel_size(GTK_IMAGE(icon), 48);
  gtk_box_append(GTK_BOX(header), icon);
  GtkWidget* title = gtk_label_new("Project Key");
  gtk_widget_add_css_class(title, "title-2");
  gtk_box_append(GTK_BOX(header), title);
  gtk_widget_set_hexpand(title, true);
  gtk_widget_set_halign(title, GTK_ALIGN_START);
  gtk_box_append(GTK_BOX(header), LanguageChoice());
  gtk_box_append(GTK_BOX(content), header);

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
  welcome->shortcut = gtk_shortcut_label_new("<Control>space");  // Fcitx5's default trigger key
  gtk_widget_set_valign(welcome->shortcut, GTK_ALIGN_CENTER);
  welcome->inUse = DimLabel("使用中");
  adw_action_row_add_suffix(ADW_ACTION_ROW(switchRow), welcome->shortcut);
  adw_action_row_add_suffix(ADW_ACTION_ROW(switchRow), welcome->inUse);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(steps), switchRow);
  GtkWidget* tryRow = ActionRow("試打", welcome->marks[2]);
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(steps), tryRow);
  gtk_box_append(GTK_BOX(content), steps);

  GtkWidget* tryBox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  welcome->hints = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 14);
  gtk_box_append(GTK_BOX(welcome->hints), Hint("space", "選字"));
  gtk_box_append(GTK_BOX(welcome->hints), Hint("Return", "送出"));
  gtk_box_append(GTK_BOX(welcome->hints), Hint("Shift_L", "單按切換語言"));
  gtk_box_append(GTK_BOX(tryBox), welcome->hints);
  welcome->text = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(welcome->text), GTK_WRAP_WORD_CHAR);
  for (auto margin : {gtk_text_view_set_left_margin, gtk_text_view_set_right_margin, gtk_text_view_set_top_margin, gtk_text_view_set_bottom_margin}) {
    margin(GTK_TEXT_VIEW(welcome->text), 8);
  }
  GtkWidget* frame = gtk_frame_new(nullptr);
  gtk_frame_set_child(GTK_FRAME(frame), welcome->text);
  gtk_widget_set_size_request(frame, -1, 76);
  gtk_box_append(GTK_BOX(tryBox), frame);
  gtk_box_append(GTK_BOX(content), tryBox);

  // The newest 選字模型 is downloaded.
  GtkWidget* models = adw_preferences_group_new();
  GtkWidget* value = nullptr;
  adw_preferences_group_add(ADW_PREFERENCES_GROUP(models), InfoRow("選字模型", &value, Interface::Label(InstalledModelsText()).c_str()));
  gtk_label_set_selectable(GTK_LABEL(value), false);  // it may become a link
  g_object_set_data(G_OBJECT(value), "automatic", GINT_TO_POINTER(1));
  CheckForModels(GTK_LABEL(value));
  gtk_box_append(GTK_BOX(content), models);

  GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkWidget* settings = gtk_button_new_with_label("設定…");
  gtk_widget_add_css_class(settings, "flat");
  gtk_box_append(GTK_BOX(footer), settings);
  welcome->done = gtk_button_new_with_label("完成");
  gtk_widget_set_hexpand(welcome->done, true);
  gtk_widget_set_halign(welcome->done, GTK_ALIGN_END);
  gtk_box_append(GTK_BOX(footer), welcome->done);
  gtk_box_append(GTK_BOX(content), footer);

  GtkWidget* view = adw_toolbar_view_new();
  GtkWidget* bar = adw_header_bar_new();
  adw_header_bar_set_show_title(ADW_HEADER_BAR(bar), false);
  adw_toolbar_view_add_top_bar(ADW_TOOLBAR_VIEW(view), bar);
  adw_toolbar_view_set_content(ADW_TOOLBAR_VIEW(view), content);
  GtkWidget* window = adw_application_window_new(app);
  gtk_window_set_title(GTK_WINDOW(window), "Project Key");
  gtk_window_set_icon_name(GTK_WINDOW(window), "fcitx-projectkey");
  gtk_window_set_default_size(GTK_WINDOW(window), 520, -1);
  gtk_window_set_resizable(GTK_WINDOW(window), false);
  adw_application_window_set_content(ADW_APPLICATION_WINDOW(window), view);

  g_signal_connect(welcome->add, "clicked", G_CALLBACK((+[](GtkButton*, gpointer data) {
                     auto* welcome = static_cast<Welcome*>(data);
                     std::optional<InputMethodGroup> group = CurrentGroup();
                     if (group) AddInputMethod(*group);
                     welcome->addFailed = !InputMethodAdded(CurrentGroup());
                     RefreshWelcome(welcome);
                   })),
                   welcome);
  g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(welcome->text)), "changed",
                   G_CALLBACK((+[](GtkTextBuffer*, gpointer data) { RefreshWelcome(static_cast<Welcome*>(data)); })), welcome);
  g_signal_connect(settings, "clicked", G_CALLBACK((+[](GtkButton*, gpointer) {
                     // The settings window is this program without --welcome.
                     char* self = g_file_read_link("/proc/self/exe", nullptr);
                     const char* command[] = {self, nullptr};
                     if (self) g_spawn_async(nullptr, const_cast<char**>(command), nullptr, G_SPAWN_DEFAULT, nullptr, nullptr, nullptr, nullptr);
                     g_free(self);
                   })),
                   nullptr);
  g_signal_connect_swapped(welcome->done, "clicked", G_CALLBACK(gtk_window_close), window);
  // Neither Fcitx5's input methods nor the one in use say when they change.
  guint poll = g_timeout_add(500, +[](gpointer data) -> gboolean {
    RefreshWelcome(static_cast<Welcome*>(data));
    return G_SOURCE_CONTINUE;
  }, welcome);
  g_object_set_data_full(G_OBJECT(window), "welcome", welcome, +[](gpointer data) { delete static_cast<Welcome*>(data); });
  g_signal_connect(window, "destroy", G_CALLBACK((+[](GtkWidget*, gpointer poll) { g_source_remove(GPOINTER_TO_UINT(poll)); })),
                   GUINT_TO_POINTER(poll));
  RefreshWelcome(welcome);
  TranslateWidgets(window);
  gtk_window_present(GTK_WINDOW(window));
}

}  // namespace

int main(int argc, char** argv) {
  ProjectKey::EnableStorage();
  // No application ID, so GNOME matches the window to projectkey-settings.desktop by its program name.
  g_set_prgname("projectkey-settings");
  AdwApplication* app = adw_application_new(nullptr, G_APPLICATION_NON_UNIQUE);
  // --welcome opens the window after installing instead; GApplication would reject the option.
  if (argc == 3 && std::string_view(argv[1]) == "--edit" && PhraseTitle(argv[2])) {
    requestedFile = argv[2];
    argc = 1;
  }
  bool welcome = argc > 1 && std::string(argv[1]) == "--welcome";
  g_signal_connect(app, "activate", welcome ? G_CALLBACK(ActivateWelcome) : G_CALLBACK(Activate), nullptr);
  int status = g_application_run(G_APPLICATION(app), welcome ? 1 : argc, argv);
  g_object_unref(app);
  return status;
}
