// The GTK windows' downloads: 更新's check and update, 選字模型 and the speech models.
#include <json-glib/json-glib.h>

#include <algorithm>
#include <cstring>

#include "Gtk.h"

namespace {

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

}  // namespace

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

namespace {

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

}  // namespace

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

namespace {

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

}  // namespace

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

namespace {

// The add-on (Rows.h) whose row the label is on, the 進階模型's or the 語音模型's; null on the
// 選字模型 row, whose downloads go to DownloadedModels().
const AddOn* AddOnOf(GtkLabel* label) { return static_cast<const AddOn*>(g_object_get_data(G_OBJECT(label), "addon")); }
std::filesystem::path FolderOf(GtkLabel* label) { return AddOnOf(label) ? AddOnOf(label)->downloaded() : DownloadedModels(); }
std::string InstalledText(GtkLabel* label) { return AddOnOf(label) ? Interface::Label(InstalledAddOnText(*AddOnOf(label))) : Interface::Label(InstalledModelsText()); }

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
  if (done) RefreshEnabledAround(GTK_WIDGET(download->label));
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
        const ModelsFile& doneFile = download->models.files[download->index];
        if (const AddOn* addOn = AddOnOf(download->label);
            addOn && std::string_view(addOn->folder) == ProjectKey::OcrModel::kFolder &&
            doneFile.name == ProjectKey::OcrModel::kRunnerName) {
          if (::chmod((download->stage.path / doneFile.name).c_str(), 0700) != 0) return EndModelsDownload(download, false);
        }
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

}  // namespace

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
        bool fetched = false;
        if (body && message && soup_message_get_status(message) == SOUP_STATUS_OK) {
          JsonParser* parser = json_parser_new();
          gsize size = 0;
          const char* text = static_cast<const char*>(g_bytes_get_data(body, &size));
          JsonNode* root = json_parser_load_from_data(parser, text, static_cast<gssize>(size), nullptr) ? json_parser_get_root(parser) : nullptr;
          JsonArray* array = root && JSON_NODE_HOLDS_ARRAY(root) ? json_node_get_array(root) : nullptr;
          if (array) fetched = true;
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
            if (AddOnVersion(*addOn).empty()) {
              if (fetched) gtk_label_set_text(label, Interface::Tr("尚未發布"));
              else ModelsFailure(label, true);
            } else {
              gtk_label_set_text(label, Interface::Label(InstalledAddOnText(*addOn)).c_str());
            }
          }
          g_object_unref(label);
        }
        g_object_unref(session);
      },
      nullptr);
  g_object_unref(message);
}

// 進階模型、語音模型或 OCR 模型: its version, or a link that downloads a newer one (CheckForModels), and 移除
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
                                        RefreshEnabledAround(button);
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
