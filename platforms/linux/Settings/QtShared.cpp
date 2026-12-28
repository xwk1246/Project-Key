// What the Qt windows share: the config through Fcitx5's controller, and translated labels.
#include <QDBusArgument>
#include <QDBusVariant>
#include <QFileSystemWatcher>
#include <QPushButton>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QSignalBlocker>

#include "Qt.h"

// A config value as text; Fcitx5 sends each as a string inside a variant.
QString Text(const QVariant& value) {
  return value.canConvert<QDBusVariant>() ? value.value<QDBusVariant>().variant().toString() : value.toString();
}

// The addon's settings, keyed by their names in Config (Sources/ProjectKey.cpp);
// empty when Fcitx5 is not running or has no Project Key.
QVariantMap ReadConfig(QDBusInterface& controller) {
  QDBusMessage reply = controller.call("GetConfig", QString(kConfig));
  if (reply.type() != QDBusMessage::ReplyMessage || reply.arguments().isEmpty()) return {};
  QVariant value = reply.arguments().first().value<QDBusVariant>().variant();
  return qdbus_cast<QVariantMap>(value.value<QDBusArgument>());
}

// Whether Fcitx5 took the value: it may have stopped since the window opened.
bool WriteConfig(QDBusInterface& controller, const QString& key, const QString& value) {
  // The addon merges what it is given, so one key at a time leaves the others as they are.
  QDBusMessage reply = controller.call("SetConfig", QString(kConfig), QVariant::fromValue(QDBusVariant(QVariantMap{{key, value}})));
  return reply.type() == QDBusMessage::ReplyMessage;
}

// The control has gone back to what is saved.
void Unsaved(QWidget* control) {
  QMessageBox::warning(control->window(), "Project Key 設定", Interface::Tr("無法儲存：Fcitx5 沒有回應，設定沒有改變。"));
}

void ClearLayout(QLayout* layout) {
  while (QLayoutItem* item = layout->takeAt(0)) {
    if (QWidget* w = item->widget()) w->deleteLater();
    delete item;
  }
}

// A label in the dimmed (placeholder) color, set as its text color: with setForegroundRole(PlaceholderText),
// Qt 5.15.3 (Ubuntu 22.04) draws no text at all.
QLabel* DimLabel(const QString& text) {
  auto* label = new QLabel(text);
  QPalette palette = label->palette();
  palette.setColor(QPalette::WindowText, palette.color(QPalette::PlaceholderText));
  label->setPalette(palette);
  return label;
}

void TranslateWindow(QWidget& window) {
  auto translate = [](QString text) {
    int start = text.indexOf("　");
    QString prefix = start == 1 ? text.left(2) : QString();
    QString suffix = text.endsWith("：") ? "：" : "";
    auto source = text.mid(prefix.size(), text.size()-prefix.size()-suffix.size()).toUtf8();
    return prefix + QString::fromUtf8(Interface::Tr(source.constData())) + suffix;
  };
  if (window.windowTitle() != "Project Key") window.setWindowTitle(Interface::Tr("Project Key 設定"));
  auto update = [&](auto* item) {
    if (!item->property("sourceText").isValid()) item->setProperty("sourceText", item->text());
    auto source = item->property("sourceText").toString();
    if (item->text() == source || item->property("translated").toBool()) {
      auto result = translate(source);
      if (result != source) item->setProperty("translated", true);
      if (result != item->text()) item->setText(result);
    }
  };
  for (auto* label : window.findChildren<QLabel*>()) if (!label->text().isEmpty()) update(label);
  for (auto* button : window.findChildren<QAbstractButton*>()) update(button);
  for (auto* box : window.findChildren<QComboBox*>()) {
    if (box->property("languagePicker").toBool()) continue;
    QSignalBlocker block(box);
    for (int i = 0; i < box->count(); ++i) {
      constexpr int sourceRole = Qt::UserRole + 24;
      if (!box->itemData(i, sourceRole).isValid()) box->setItemData(i, box->itemText(i), sourceRole);
      box->setItemText(i, translate(box->itemData(i, sourceRole).toString()));
    }
  }
  for (auto* list : window.findChildren<QListWidget*>()) {
    for (int i = 0; i < list->count(); ++i) {
      auto* item = list->item(i);
      if (!item->data(Qt::UserRole+1).isValid()) item->setData(Qt::UserRole+1,item->text());
      item->setText(translate(item->data(Qt::UserRole+1).toString()));
    }
  }
  // A widget whose tooltips and accessible names are made of messages makes them again.
  for (auto* widget : window.findChildren<QWidget*>()) {
    if (QVariant refresh = widget->property("languageRefresh"); refresh.isValid()) refresh.value<std::function<void()>>()();
  }
  if (auto* search = window.findChild<QLineEdit*>("search")) {
    search->setPlaceholderText(Interface::Tr("搜尋"));
    search->setAccessibleName(Interface::Tr("搜尋"));
    RefreshSearch(window);
  }
}

QComboBox* LanguageChoice(QWidget& window) {
  auto* choice = new QComboBox;
  choice->setProperty("languagePicker", true);
  choice->addItems({Interface::Tr("跟隨系統"), "繁體中文", "简体中文", "English", "日本語"});
  choice->setCurrentIndex(Interface::selection);
  auto refresh = [choice, &window] {
    QSignalBlocker block(choice);
    choice->setCurrentIndex(Interface::selection);
    choice->setItemText(0, Interface::Tr("跟隨系統"));
    TranslateWindow(window);
  };
  QObject::connect(choice, qOverload<int>(&QComboBox::currentIndexChanged), choice, [refresh](int i) {
    if (i < 0 || i == Interface::selection) return;
    Interface::Set(i);
    refresh();
    QDBusInterface(kFcitx, "/projectkey", "org.projectkey.Engine").asyncCall("RefreshLanguage");
  });
  auto* monitor = new QFileSystemWatcher(choice);
  monitor->addPath(QString::fromStdString(Interface::Directory().string()));
  QObject::connect(monitor, &QFileSystemWatcher::directoryChanged, choice, [refresh] {
    int current = Interface::Read();
    if (current == Interface::selection) return;
    Interface::selection = current;
    refresh();
  });
  return choice;
}
