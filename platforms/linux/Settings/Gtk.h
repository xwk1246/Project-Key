// What Project Key's GTK windows share; each is in its own file (Gtk.cpp has the settings and main).
#pragma once

#include <adwaita.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "Messages.h"
#include "Rows.h"

using namespace ProjectKey::SettingsRows;

// GtkShared.cpp
GDBusConnection* Bus();
std::map<std::string, std::string> ReadConfig();
bool WriteConfig(const char* key, const char* value);
void Unsaved(GtkWidget* row);
std::string ConfigText(const std::string& key);
GtkWidget* InfoRow(const char* title, GtkWidget** value, const char* text);
GtkWidget* DimLabel(const char* text);
void TranslateWidgets(GtkWidget* widget);
GtkWidget* LanguageChoice();
void OpenSelf(const char* option = nullptr);

// GtkUpdates.cpp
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

std::vector<ChangelogRelease> LoadBundledChangelog();
void PopulateHistory(UpdatePageState* ui, const std::vector<ChangelogRelease>& releases);
void CheckForUpdate(UpdatePageState* ui);
void CheckForModels(GtkLabel* label);
GtkWidget* AddOnRow(const AddOn& addOn);

// GtkLearning.cpp
void ShowLearningRecords(GtkWidget* parent);

// GtkLicenses.cpp
// 關於's 授權, which opens its pages over the settings.
GtkWidget* LicensesRow();

// GtkSearch.cpp
// Puts the search in sidebar, over scroll with the list of the stack's pages. Call it before TranslateWidgets.
void AddSearch(AdwToolbarView* sidebar, GtkWidget* scroll, GtkListBox* pages, GtkStack* stack);
// The results again, once widget's window shows other settings or another language.
void RefreshSearch(GtkWidget* widget);

// GtkWelcome.cpp
void ActivateWelcome(GtkApplication* app);
void ActivateWhatsNew(GtkApplication* app);

// Gtk.cpp
// Back from 授權's pages to the settings' in the window that widget, one of their own, is in.
void ShowSettings(GtkWidget* widget);
void RefreshEnabledAround(GtkWidget* widget);
