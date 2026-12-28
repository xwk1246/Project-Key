// What Project Key's Qt windows share; each is in its own file (Qt.cpp has the settings and main).
#pragma once

#include <QComboBox>
#include <QDBusInterface>
#include <QHBoxLayout>
#include <QLabel>
#include <QNetworkAccessManager>
#include <QVBoxLayout>
#include <QVariantMap>

#include <functional>
#include <string>
#include <vector>

#include "Messages.h"
#include "Rows.h"

Q_DECLARE_METATYPE(std::function<void()>)  // languageRefresh; Qt 6 needs no declaration

using namespace ProjectKey::SettingsRows;

class QApplication;
class QListWidget;
class QScrollArea;
class QStackedWidget;

// QtShared.cpp
QString Text(const QVariant& value);
QVariantMap ReadConfig(QDBusInterface& controller);
bool WriteConfig(QDBusInterface& controller, const QString& key, const QString& value);
void Unsaved(QWidget* control);
void ClearLayout(QLayout* layout);
QLabel* DimLabel(const QString& text);
void TranslateWindow(QWidget& window);  // calls a widget's languageRefresh property too
QComboBox* LanguageChoice(QWidget& window);

// QtUpdates.cpp
struct QtUpdateUI {
  QNetworkAccessManager* network = nullptr;
  QLabel* title = nullptr;
  QLabel* subtitle = nullptr;
  QHBoxLayout* actions = nullptr;
  QVBoxLayout* whatsNewBox = nullptr;
  QVBoxLayout* historyBox = nullptr;
  std::string installShUrl;
  std::string installShDigest;
  bool checking = false;
  bool updating = false;
};

std::vector<ChangelogRelease> LoadQtBundledChangelog();
void PopulateQtHistory(QtUpdateUI* ui, const std::vector<ChangelogRelease>& releases);
void CheckForUpdateQt(QtUpdateUI* ui);
void CheckForModels(QNetworkAccessManager& network, QLabel* label, const AddOn* addOn = nullptr, std::function<void(bool)> showRemove = nullptr,
                    bool automatic = false);
QWidget* AddOnRow(QNetworkAccessManager& network, const AddOn& addOn, std::function<void()> changed);

// QtLearning.cpp
void ShowLearningRecords(QWidget* parent);

// QtLicenses.cpp
// 授權's page, over the one the stack shows.
void OpenLicenses(QStackedWidget* stack);

// QtSearch.cpp
// Puts the search over sidebar, which lists the pages. Call it once they are filled and before TranslateWindow.
void AddSearch(QVBoxLayout* side, QListWidget* sidebar, const std::vector<QScrollArea*>& pages, const std::vector<const char*>& pageTitles);
// The results again, once the window shows other settings or another language.
void RefreshSearch(QWidget& window);

// QtWelcome.cpp: each runs until its window closes.
int Welcome(QApplication& app, QDBusInterface& controller);
int WhatsNew(QApplication& app);
