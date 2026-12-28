// Project Key's settings window for KDE (Qt 5 or 6, whichever KDE's look is
// installed for; see CMakeLists.txt): the rows in Rows.h, applied as they
// change, as on macOS and Windows. The values go through Fcitx5's controller on
// D-Bus to the addon (Sources/ProjectKey.cpp), which saves them, so this window,
// the GTK one (Gtk.cpp) and Fcitx5's own configuration page edit the same settings.
#include <QApplication>
#include <QCheckBox>
#include <QButtonGroup>
#include <QProgressBar>
#include <QClipboard>
#include <QColorDialog>
#include <QDesktopServices>
#include <QFormLayout>
#include <QKeyEvent>
#include <QGridLayout>
#include <QGroupBox>
#include <QIcon>
#include <QLineEdit>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStyleOptionToolButton>
#include <QStylePainter>
#include <QDialog>
#include <QResizeEvent>
#include <QListWidget>
#include <QScrollBar>
#include <QMessageBox>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVariantAnimation>
#include <QProcess>
#include <QUrl>

#include <algorithm>
#include <memory>
#include <set>
#include <string_view>

#include <fcitx-utils/key.h>

#include "Diagnostics.h"
#include "Qt.h"
#include "common/SymbolKeyboard.h"
#ifdef PROJECTKEY_ADVANCED_MODEL
#include "speech/Microphone.h"
#endif

namespace {

QWidget* StatsCard(const StatsPage& page) {
  auto* card = new QGroupBox;
  card->setFlat(true);
  auto* layout = new QVBoxLayout(card);
  layout->setContentsMargins(14, 14, 14, 14);
  layout->setSpacing(12);
  if (!page.message.empty()) {
    layout->addWidget(new QLabel(QString::fromStdString(page.message)));
    return card;
  }
  auto& data = page.view;
  auto line = [&] {
    auto* row = new QHBoxLayout;
    layout->addLayout(row);
    return row;
  };
  auto* totals = line();
  for (int i = 0; i < 3; ++i)
    totals->addWidget(new QLabel(QString("%1<br><big><b>%2</b></big>").arg(kTotals[i], QString::fromStdString(data.totals[i]))), 1);
  QString legend = "少 ";
  for (auto* color : kHeat) legend += QString("<font color='%1'>▰</font>").arg(color);
  auto* heading = line();
  heading->addWidget(new QLabel(QString("<b>%1</b>").arg(Interface::Tr("鍵盤熱力圖"))));
  heading->addStretch();
  heading->addWidget(new QLabel(legend + " 多"));
  auto* board = new QFrame;
  board->setStyleSheet("QFrame{background:#151d21;border-radius:9px}");
  auto* grid = new QVBoxLayout(board);
  grid->setContentsMargins(5, 5, 5, 5);
  grid->setSpacing(0);
  auto* group = new QButtonGroup(board);
  auto* detail = new QLabel("點選按鍵查看次數");
  for (auto& keys : data.rows) {
    auto* row = new QHBoxLayout;
    row->setSpacing(0);
    grid->addLayout(row);
    for (auto& key : keys) {
      auto* cap = new QPushButton(QString::fromStdString(key.label).replace("&", "&&"));
      cap->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
      cap->setFixedHeight(30);
      cap->setStyleSheet(QString("QPushButton{background:%1;color:%2;font-size:%3px;border:1px solid transparent;"
                                 "border-radius:4px;padding:0;margin:1px;%4} QPushButton:checked,QPushButton:hover{border-color:white}")
          .arg(key.heat < 0 ? "#20292f" : kHeat[key.heat], key.heat < 0 ? "#93a1aa" : key.heat >= 4 ? "#062f29" : "white")
          .arg(key.width > 4 ? 9 : 11)
          .arg(key.join > 0 ? "margin-bottom:0;border-bottom-right-radius:0;border-bottom:0" :
               key.join < 0 ? "margin-top:0;border-top-right-radius:0;border-top-left-radius:0;border-top:0" : ""));
      cap->setEnabled(key.heat >= 0);
      cap->setToolTip(QString::fromStdString(key.detail));
      cap->setCheckable(true);
      group->addButton(cap);
      QObject::connect(cap, &QPushButton::clicked, detail, [cap, detail] { detail->setText(cap->toolTip()); });
      if (key.selected) {
        cap->setChecked(true);
        detail->setText(cap->toolTip());
      }
      row->addWidget(cap, key.width);
    }
  }
  layout->addWidget(board);
  layout->addWidget(detail);
  if (!data.other.empty()) {
    auto* other = new QLabel(Interface::Tr("其他按鍵　") + QString::fromStdString(data.other));
    other->setWordWrap(true);
    layout->addWidget(other);
  }
  layout->addWidget(new QLabel(QString("<b>%1</b>").arg(Interface::Tr("手指負荷估算（主鍵區，不含空白鍵）"))));
  for (auto& hand : data.hands) {
    auto* row = line();
    for (int i : {1, 2}) {
      if (i == 2) row->addSpacing(24);
      row->addWidget(new QLabel(hand[0].empty() ? (i == 1 ? "左手" : "右手") : QString::fromStdString(hand[0])), 1);
      row->addWidget(new QLabel(QString::fromStdString(hand[i])));
    }
    if (hand[0].empty() && data.left >= 0) {
      auto* bar = new QProgressBar;
      bar->setRange(0, 1000);
      bar->setValue(data.left);
      bar->setFixedHeight(7);
      bar->setTextVisible(false);
      bar->setStyleSheet("QProgressBar{background:#8597ab;border:none} QProgressBar::chunk{background:#189987}");
      layout->addWidget(bar);
    }
  }
  layout->addWidget(new QLabel(QString("<b>%1</b>").arg(Interface::Tr("最近 7 個使用日 · 擊鍵數"))));
  auto* chart = line();
  for (auto& day : data.days) {
    auto* column = new QVBoxLayout;
    column->addStretch();
    auto* bar = new QFrame;
    bar->setFixedHeight(std::max(1, day.height));
    bar->setStyleSheet("background:#189987;border-radius:3px;margin:0 4px");
    for (auto* w : std::initializer_list<QWidget*>{new QLabel(QString::fromStdString(day.count)), bar, new QLabel(QString::fromStdString(day.date))}) {
      if (auto* label = qobject_cast<QLabel*>(w)) label->setAlignment(Qt::AlignCenter);
      w->setToolTip(QString::fromStdString(day.detail));
      column->addWidget(w);
    }
    chart->addLayout(column, 1);
  }
  return card;
}

// A kKey or kShortcut row's button: once clicked, the first key pressed or released that the row
// takes (RecordedKey) becomes its key; Escape gives up.
class KeyButton : public QPushButton {
 public:
  KeyButton(QDBusInterface& controller, QString key, bool shortcut) : controller_(controller), key_(std::move(key)), shortcut_(shortcut) {
    connect(this, &QPushButton::clicked, this, [this] {
      recording_ = true;
      setText(QString::fromStdString(Interface::Label(RecordingLabel(false, false, false, false))));
      grabKeyboard();
    });
  }
  void show(const QString& name) {
    name_ = name;
    setText(QString::fromStdString(Interface::Label(KeyLabel(name.toStdString()))));
  }

 protected:
  void keyPressEvent(QKeyEvent* event) override {
    if (!recording_) return QPushButton::keyPressEvent(event);
    record(event, false);
  }
  void keyReleaseEvent(QKeyEvent* event) override {
    if (!recording_) return QPushButton::keyReleaseEvent(event);
    if (event->key() != Qt::Key_Escape) record(event, true);
  }

 private:
  void record(QKeyEvent* event, bool released) {
    QString name;
    if (event->key() != Qt::Key_Escape) {
      // Qt gives the X keysym as the native key, on Wayland too.
      std::string keysym = fcitx::Key::keySymToString(static_cast<fcitx::KeySym>(event->nativeVirtualKey()));
      static const std::set<int> kModifiers = {Qt::Key_Shift, Qt::Key_Control, Qt::Key_Alt, Qt::Key_Meta, Qt::Key_AltGr,
                                               Qt::Key_Super_L, Qt::Key_Super_R, Qt::Key_Hyper_L, Qt::Key_Hyper_R};
      Qt::KeyboardModifiers held = event->modifiers();
      bool types = !event->text().isEmpty() && event->text()[0].isPrint();
      name = QString::fromStdString(RecordedKey(shortcut_, keysym, kModifiers.count(event->key()) > 0, released, types,
                                                held & Qt::ControlModifier, held & Qt::AltModifier, held & Qt::MetaModifier,
                                                held & Qt::ShiftModifier));
      if (name.isEmpty()) {
        // The modifiers held once this event is through: whether the platform counts the key's own varies.
        auto holds = [&](Qt::KeyboardModifier modifier, std::initializer_list<int> keys) {
          bool own = std::find(keys.begin(), keys.end(), event->key()) != keys.end();
          return own ? !released : bool(held & modifier);
        };
        return setText(QString::fromStdString(RecordingLabel(holds(Qt::ControlModifier, {Qt::Key_Control}), holds(Qt::AltModifier, {Qt::Key_Alt}),
                                                             holds(Qt::MetaModifier, {Qt::Key_Meta, Qt::Key_Super_L, Qt::Key_Super_R}),
                                                             holds(Qt::ShiftModifier, {Qt::Key_Shift}))));
      }
    }
    recording_ = false;
    releaseKeyboard();
    if (name.isEmpty()) return show(name_);
    if (WriteConfig(controller_, key_, name)) return show(name);
    show(name_);
    Unsaved(this);
  }

  QDBusInterface& controller_;
  QString key_, name_;
  bool shortcut_;
  bool recording_ = false;
};

// A kThemeColor row: a round button for each swatch (ThemeSwatches), and the chosen one's name
// under them. The last opens a color dialog for 自訂.
class ThemeColorField : public QWidget {
 public:
  ThemeColorField(QDBusInterface& controller, const Row& row) : controller_(controller), row_(row), order_(ThemeSwatches(row)) {
    auto* column = new QVBoxLayout(this);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(4);
    auto* buttons = new QHBoxLayout;
    buttons->setSpacing(6);
    for (int swatch : order_) {
      auto* button = new QToolButton;
      button->setCheckable(true);
      button->setFixedSize(22, 22);
      button->setToolTip(row.values[swatch]);
      button->setAccessibleName(row.values[swatch]);
      connect(button, &QToolButton::clicked, this, [this, swatch] {
        if (swatch == ProjectKey::Metrics::Colors::kCustomTheme) return pickCustom();
        choose(swatch);
      });
      buttons->addWidget(button);
      swatches_.push_back(button);
    }
    buttons->addStretch();
    column->addLayout(buttons);
    name_ = DimLabel(QString());
    column->addWidget(name_);
  }

  void show(const QVariantMap& config) {
    QString choice = Text(config.value(row_.key));
    choice_ = 0;
    for (size_t i = 0; i < row_.values.size(); i++) {
      if (choice == row_.values[i]) choice_ = static_cast<int>(i);
    }
    custom_ = CustomThemeColor(Text(config.value(QString::fromStdString(CustomColorKey(row_)))).toStdString());
    refresh();
  }

 private:
  void choose(int choice) {
    if (WriteConfig(controller_, row_.key, row_.values[choice])) {
      choice_ = choice;
    } else {
      Unsaved(this);
    }
    refresh();
  }

  void pickCustom() {
    refresh();  // the click checked it before any color is picked
    QColor color = QColorDialog::getColor(QColor::fromRgb(custom_), window());
    if (!color.isValid()) return;
    if (!WriteConfig(controller_, QString::fromStdString(CustomColorKey(row_)), color.name())) return Unsaved(this);
    custom_ = color.rgb() & 0xffffff;
    choose(ProjectKey::Metrics::Colors::kCustomTheme);
  }

  // A filled circle, ringed when chosen; 自訂 shows its color once one is picked (the default,
  // teal, is not), and a + until then.
  void refresh() {
    using namespace ProjectKey::Metrics::Colors;
    auto rgb = [](uint32_t color) { return QColor::fromRgb(color).name(); };
    auto filled = [](const QString& fill, const QString& ring) {
      return QString("QToolButton { border: 2px solid transparent; border-radius: 11px; padding: 2px; background: %1; background-clip: content; }"
                     "QToolButton:checked { border-color: %2; }").arg(fill, ring);
    };
    bool picked = choice_ == kCustomTheme || custom_ != kAccent;
    for (size_t i = 0; i < order_.size(); i++) {
      int swatch = order_[i];
      QToolButton* button = swatches_[i];
      if (swatch == kSystemTheme) {
        button->setStyleSheet(filled("qconicalgradient(cx: 0.5, cy: 0.5, angle: 90, stop: 0 #ff5f57, stop: 0.2 #febc2e, "
                                     "stop: 0.4 #28c840, stop: 0.6 #0a84ff, stop: 0.8 #bf5af2, stop: 1 #ff5f57)",
                                     "#8a8a8e"));
      } else if (swatch == kFollowTheme) {
        button->setText(QString());
        button->setStyleSheet("QToolButton { border: 1px solid palette(mid); border-radius: 11px; "
                              "background: qradialgradient(cx: 0.5, cy: 0.5, radius: 0.5, fx: 0.5, fy: 0.5, "
                              "stop: 0 palette(mid), stop: 0.3 palette(mid), stop: 0.35 transparent); }"
                              "QToolButton:checked { border-width: 2px; }");
      } else if (swatch == kMonochrome) {
        button->setText(QString());
        button->setStyleSheet(filled("#e8ecee", "#8a8a8e"));
      } else if (swatch == kCustomTheme && !picked) {
        QPixmap plus(10, 10);
        plus.fill(Qt::transparent);
        QPainter painter(&plus);
        painter.setPen(QPen(button->palette().mid(), 2, Qt::SolidLine, Qt::FlatCap));
        painter.drawLine(1, 5, 9, 5);
        painter.drawLine(5, 1, 5, 9);
        painter.end();
        button->setIconSize(plus.size());
        button->setIcon(QIcon(plus));
        button->setStyleSheet("QToolButton { border: 1px solid palette(mid); border-radius: 11px; color: palette(mid); }"
                              "QToolButton:checked { border-width: 2px; }");
      } else {
        QString color = rgb(swatch == kCustomTheme ? custom_ : ThemeOf(swatch).accent);
        button->setIcon(QIcon());
        button->setStyleSheet(filled(color, color));
      }
      button->setChecked(swatch == choice_);
    }
    name_->setText(QString::fromStdString(ThemeColorName(row_.values[choice_], choice_, custom_)));
  }

  QDBusInterface& controller_;
  const Row& row_;
  std::vector<int> order_;  // ThemeSwatches
  std::vector<QToolButton*> swatches_;
  QLabel* name_;
  int choice_ = 0;
  uint32_t custom_ = 0;
};

// Keep the two input forms readable on small displays and with large fonts.
class InputColumns : public QWidget {
 public:
  QBoxLayout* columns = new QBoxLayout(QBoxLayout::LeftToRight, this);
 protected:
  void resizeEvent(QResizeEvent* event) override {
    QWidget::resizeEvent(event);
    columns->setDirection(width() < 650 ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
  }
};

// A mark of 自訂標點寬度: the style's own button, drawn pressed for full-width and on the left half only for
// half-width, as the mode badge draws 全半形.
class MarkButton : public QToolButton {
 public:
  MarkButton() {
    QObject::connect(&slide_, &QVariantAnimation::valueChanged, this, [this](const QVariant& value) {
      pressed_ = value.toReal();
      update();
    });
  }

  void show(bool half) {
    slide_.stop();
    slide_.setStartValue(pressed_);
    slide_.setEndValue(half ? 0.5 : 1.0);
    slide_.setDuration(isVisible() ? style()->styleHint(QStyle::SH_Widget_Animation_Duration, nullptr, this) : 0);
    slide_.start();
  }

 protected:
  void paintEvent(QPaintEvent*) override {
    QStylePainter painter(this);
    QStyleOptionToolButton option;
    initStyleOption(&option);
    option.text.clear();
    painter.drawComplexControl(QStyle::CC_ToolButton, option);
    QRect pressed(0, 0, qRound(width() * pressed_), height());
    painter.setClipRect(pressed);
    option.state |= QStyle::State_On | QStyle::State_Sunken;
    option.state &= ~QStyle::State_Raised;
    painter.drawComplexControl(QStyle::CC_ToolButton, option);
    painter.drawItemText(pressed, Qt::AlignCenter, palette(), isEnabled(), text(), QPalette::ButtonText);
  }

 private:
  QVariantAnimation slide_;
  qreal pressed_ = 1;  // how much of the width
};

static void EditWords(QWidget* parent, const std::string& name) {
  using namespace ProjectKey::LearningFile;
  const auto folder = UserData();
  const auto path = (folder / name).string();
  std::string original;
  const auto title = QString::fromUtf8(Interface::Tr(PhraseTitle(name)));
  if (folder.empty() || !Read(path, original, true, Format::Phrases)) {
    QMessageBox::warning(parent, title, Interface::Tr(lastFailure ? lastFailure : kReadError));
    return;
  }
  QDialog dialog(parent);
  dialog.setWindowTitle(title);
  dialog.resize(640, 450);
  auto* layout = new QVBoxLayout(&dialog);
  auto* editor = new QPlainTextEdit(QString::fromStdString(original.empty() ? PhraseTemplate(name) : original));
  layout->addWidget(editor);
  auto* buttons = new QHBoxLayout;
  buttons->addStretch();
  auto* cancel = new QPushButton(Interface::Tr("取消"));
  auto* save = new QPushButton(Interface::Tr("儲存"));
  buttons->addWidget(cancel);
  buttons->addWidget(save);
  layout->addLayout(buttons);
  QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
  QObject::connect(save, &QPushButton::clicked, [&] {
    if (UpdatePhrases(path, original, editor->toPlainText().toStdString())) dialog.accept();
    else QMessageBox::warning(&dialog, title, Interface::Tr(lastFailure));
  });
  dialog.exec();
}

static void EditSymbolKeyboard(QWidget* parent) {
  const auto folder = UserData();
  const auto path = folder / ProjectKey::kSymbolKeyboardFile;
  const auto title = QString::fromUtf8(Interface::Tr("自訂鍵盤符號表"));
  std::string original;
  bool existed = false;
  const auto readStatus = folder.empty() ? ProjectKey::SymbolFileStatus::kReadError
                                         : ProjectKey::ReadSymbolKeyboardFile(path.string(), original, existed);
  if (readStatus != ProjectKey::SymbolFileStatus::kOk) {
    QMessageBox::warning(parent, title, Interface::Tr(ProjectKey::SymbolFileErrorMessage(readStatus)));
    return;
  }
  QDialog dialog(parent);
  dialog.setWindowTitle(title);
  dialog.resize(660, 460);
  auto* layout = new QVBoxLayout(&dialog);
  auto* editor = new QPlainTextEdit(QString::fromStdString(original.empty() ? ProjectKey::DefaultSymbolTableTemplate() : original));
  editor->setLineWrapMode(QPlainTextEdit::NoWrap);
  QFont mono("monospace");
  mono.setStyleHint(QFont::Monospace);
  editor->setFont(mono);
  layout->addWidget(editor);
  auto* buttons = new QHBoxLayout;
  buttons->addStretch();
  auto* cancel = new QPushButton(Interface::Tr("取消"));
  auto* save = new QPushButton(Interface::Tr("儲存"));
  buttons->addWidget(cancel);
  buttons->addWidget(save);
  layout->addLayout(buttons);
  QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
  QObject::connect(save, &QPushButton::clicked, [&] {
    std::string text = editor->toPlainText().toStdString();
    auto saveStatus = ProjectKey::SaveSymbolKeyboardFile(path.string(), original, existed, text);
    if (saveStatus == ProjectKey::SymbolFileStatus::kOk) dialog.accept();
    else QMessageBox::warning(&dialog, title, Interface::Tr(ProjectKey::SymbolFileErrorMessage(saveStatus)));
  });
  dialog.exec();
}

// The settings window: a page for each of Groups()'s sections, with 更新 and 關於 after them.
class SettingsWindow {
 public:
  SettingsWindow(QApplication& app, QDBusInterface& controller) : app(app), controller(controller) {
    window.setWindowTitle("Project Key 設定");
    auto* layout = new QVBoxLayout(&window);
    if (!available) {
      auto* message = new QLabel("讀不到設定：Fcitx5 沒有在執行，或沒有安裝 Project Key。");
      message->setWordWrap(true);
      layout->addWidget(message);
    }
    auto* split = new QHBoxLayout;
    layout->addLayout(split);
    sidebar = new QListWidget;
    sidebar->setIconSize(QSize(16, 16));
    auto* sidePane = new QWidget;
    sidePane->setFixedWidth(180);
    side = new QVBoxLayout(sidePane);
    side->setContentsMargins(0, 0, 0, 0);
    side->addWidget(sidebar, 1);
    split->addWidget(sidePane);
    stack = new QStackedWidget;
    split->addWidget(stack);
    QObject::connect(sidebar, &QListWidget::currentItemChanged, [this](QListWidgetItem* item) {
      if (item) stack->setCurrentIndex(item->data(Qt::UserRole).toInt());
    });
    // A click on the page already selected too, back from 授權's.
    QObject::connect(sidebar, &QListWidget::itemClicked, [this](QListWidgetItem* item) {
      if (item->data(Qt::UserRole).isValid()) stack->setCurrentIndex(item->data(Qt::UserRole).toInt());
    });
    for (const Group& group : Groups()) addSection(group);
    refreshEnabled(config);
    showConfig.push_back([this](const QVariantMap& config) { refreshEnabled(config); });  // last: after 恢復原廠設定, with the controls shown again
    if (updatesColumn) addUpdates();
    addAbout();
    addContributors();
    fitPages();
    AddSearch(side, sidebar, pages, pageTitles);
  }

  void show() {
    TranslateWindow(window);
    window.show();
  }

 private:
  // The rows RowEnabled may grey out, field and label alike, looked at again after every change.
  struct GatedRow {
    QFormLayout* form;
    const Row* row;
    QWidget* field;
    QWidget* detail = nullptr;
  };
  // What a section's rows share while they are added.
  struct Section {
    QVBoxLayout* column = nullptr;
    QFormLayout* form = nullptr;  // where the next row goes
    InputColumns* pair = nullptr;  // 注音 and 拼音 side by side
    QCheckBox* language = nullptr;  // the toggle the next kInputMethod row goes with
    QComboBox* shape = nullptr;    // 打字統計's choices
    QComboBox* legends = nullptr;
  };

  // A form on each page, as KDE's own settings pages lay theirs out: labels ending in 「：」 to
  // the left of their controls and check boxes in the controls' column.
  static QFormLayout* NewForm(QVBoxLayout* column) {
    auto* form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::FieldsStayAtSizeHint);
    form->setFormAlignment(Qt::AlignHCenter | Qt::AlignTop);
    column->addLayout(form);
    return form;
  }

  static QString Label(const char* title) { return QString(title) + "："; }

  static QLabel* Bold(const char* title) {
    auto* heading = new QLabel(title);
    QFont font = heading->font();
    font.setBold(true);
    heading->setFont(font);
    return heading;
  }

  QVBoxLayout* addPage(const char* title, const char* icon, const char* category) {
    if (category) {
      auto* heading = new QListWidgetItem(category, sidebar);
      heading->setFlags(Qt::NoItemFlags);
      QFont font = sidebar->font();
      font.setBold(true);
      heading->setFont(font);
    }
    QString name = QString::fromUtf8(icon);
    auto* item = new QListWidgetItem(name.size() == 1 ? name + "　" + title : QString(title), sidebar);
    if (name.size() > 1) item->setIcon(QIcon::fromTheme(name, QIcon::fromTheme(name.section("-symbolic", 0, 0))));
    item->setData(Qt::UserRole, stack->count());
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    auto* column = new QVBoxLayout(content);
    column->setAlignment(Qt::AlignTop);
    scroll->setWidget(content);
    stack->addWidget(scroll);
    pages.push_back(scroll);
    pageTitles.push_back(title);
    return column;
  }

  void refreshEnabled(const QVariantMap& config) {
    auto value = [&config](const std::string& key) { return Text(config.value(QString::fromStdString(key))).toStdString(); };
    for (const GatedRow& each : gated) {
      bool on = RowEnabled(*each.row, value);
      each.field->setEnabled(available && on);
      QWidget* label = each.form->labelForField(each.field);
      if (each.row->kind == Row::kWidthMarks) each.field->findChild<QLabel*>("control-note")->setVisible(value("ControlPunctuation") == "Ctrl");
      if (each.row->kind == Row::kToggle || each.row->kind == Row::kChoice || each.row->kind == Row::kWidthMarks || each.row->kind == Row::kEditSymbolKeyboard) {
        bool visible = ShowRow(*each.row, value);
        each.field->setVisible(visible);
        if (each.detail) each.detail->setVisible(visible);
        if (label) label->setVisible(visible);
      }
      if (each.detail && each.row->key && strcmp(each.row->key, "ZhuyinToEnglish") == 0) {
        if (const char* detail = RowDetail(*each.row, value)) {
          if (auto* noteLabel = qobject_cast<QLabel*>(each.detail)) {
            QString source = QString::fromUtf8(detail);
            QString translated = QString::fromUtf8(Interface::Tr(detail));
            noteLabel->setProperty("sourceText", source);
            noteLabel->setProperty("translated", translated != source);
            noteLabel->setText(translated);
          }
        }
      }
      if (label) label->setEnabled(on);
    }
    RefreshSearch(window);
  }

  void refreshSaved() {
    QVariantMap saved = ReadConfig(controller);
    if (!saved.isEmpty()) refreshEnabled(saved);
  }

  // Whether the change would turn off the only language left.
  bool turnsOffLastLanguage(const QString& key, const QString& value) {
    return TurnsOffLastLanguage(key.toStdString(), value.toStdString(), [this](const std::string& other) {
      return Text(ReadConfig(controller).value(QString::fromStdString(other))).toStdString();
    });
  }

  QCheckBox* addToggle(QFormLayout* target, const Row& row, bool inlineControl = false) {
    QString key = row.key;
    auto* box = new QCheckBox(row.title);
    box->setChecked(Text(config.value(key)) == "True");
    box->setEnabled(available);
    QObject::connect(box, &QCheckBox::toggled, [this, key, box](bool on) {
      bool refused = turnsOffLastLanguage(key, on ? "True" : "False");
      if (!refused && WriteConfig(controller, key, on ? "True" : "False")) return;
      QSignalBlocker quiet(box);
      box->setChecked(!on);
      if (!refused) Unsaved(box);
    });
    QObject::connect(box, &QCheckBox::toggled, [this] { refreshSaved(); });  // once saved, above
    showConfig.push_back([box, key](const QVariantMap& config) {
      QSignalBlocker quiet(box);
      box->setChecked(Text(config.value(key)) == "True");
    });
    if (!inlineControl) target->addRow(QString(), box);
    return box;
  }

  // A row enabled only while the toggle it is enabled with is on: its field and label alike.
  void enableWith(QFormLayout* target, const Row& row, QWidget* field) { gated.push_back({target, &row, field}); }

  void addSection(const Group& group) {
    Section section;
    if (group.rows.front().kind == Row::kRestore) {
      // Updates page sits right above 關於 in the final sidebar run.
      updatesColumn = addPage("更新", "software-update-available", "系統");
      // 重設 goes under 關於, below a line and a bold heading.
      QVBoxLayout* column = addPage("關於", group.icon, nullptr);
      about = NewForm(column);
      auto* line = new QFrame;
      line->setFrameShape(QFrame::HLine);
      line->setFrameShadow(QFrame::Sunken);
      column->addWidget(line);
      section.form = NewForm(column);
      section.form->addRow(Bold(group.title));
    } else {
      section.column = addPage(group.title, group.icon, group.category);
      section.form = NewForm(section.column);
    }
    if (QString(group.title) == "一般設定") section.form->addRow("介面語言", LanguageChoice(window));
    for (const Row& row : group.rows) {
#ifdef PROJECTKEY_ADVANCED_MODEL
      if (row.kind == Row::kMicrophone) {
        addRow(section, MicrophoneChoice(row, ProjectKey::Microphone::Names(), Text(config.value(row.key)).toStdString()));
        continue;
      }
#endif
      addRow(section, row);
    }
  }

  void addRow(Section& section, const Row& row) {
    switch (row.kind) {
      case Row::kHeading: addHeading(section, row); break;
      case Row::kToggle:
        if (!strcmp(row.key, "TraditionalChinese") || !strcmp(row.key, "Simplified")) return addLanguage(section, row);
        enableWith(section.form, row, addToggle(section.form, row));
        break;
      case Row::kChoice: addChoice(section, row); break;
      case Row::kInputMethod: addInputMethod(section, row); break;
      case Row::kSelectionKeys: addSelectionKeys(section.form, row); break;
      case Row::kThemeColor: addThemeColor(section.form, row); break;
      case Row::kWidthMarks: addWidthMarks(section.form, row); break;
      case Row::kKey:
      case Row::kShortcut: addKey(section.form, row); break;
      case Row::kEditPhrases: addEditPhrases(section.form, row); break;
      case Row::kEditSymbolKeyboard: addEditSymbolKeyboard(section.form, row); break;
      case Row::kSpeechModel:
        section.form->addRow(Label(row.title), AddOnRow(network, SpeechAddOn(row.key), [this] { refreshSaved(); }));
        break;
      case Row::kStats: addStats(section, row); break;
      case Row::kShowFolder: addShowFolder(section.form, row); break;
      case Row::kRestore: addRestore(section.form, row); break;
      default: addLearningRecords(section.form, row);
    }
    if (row.detail) {
      auto* detail = DimLabel(row.detail);
      if (section.pair) detail->setWordWrap(true);
      section.form->addRow(QString(), detail);
      if (row.kind == Row::kToggle || row.kind == Row::kWidthMarks || row.kind == Row::kEditSymbolKeyboard) gated.back().detail = detail;
    }
  }

  void addHeading(Section& section, const Row& row) {
    if (row.section == Row::Section::Zhuyin || row.section == Row::Section::Pinyin) {
      if (!section.pair) {
        section.pair = new InputColumns;
        section.column->addWidget(section.pair);
      }
      auto* column = new QVBoxLayout;
      section.pair->columns->addLayout(column, 1);
      section.form = NewForm(column);
      section.form->setRowWrapPolicy(QFormLayout::WrapLongRows);
    } else if (row.section == Row::Section::Shared) {
      section.form = NewForm(section.column);
    }
    // One form keeps the page's controls in one column: the heading is a row of it, a line's
    // height below the rows before it.
    QLabel* heading = Bold(row.title);
    if (section.form->rowCount() > 0) heading->setContentsMargins(0, heading->fontMetrics().height(), 0, 0);
    section.form->addRow(heading);
  }

  // 繁體中文 and 簡體中文: a toggle on the line of its kInputMethod row.
  void addLanguage(Section& section, const Row& row) {
    section.language = addToggle(section.form, row, true);
    if (row.detail) section.language->setToolTip(row.detail);
    enableWith(section.form, row, section.language);
  }

  void addChoice(Section& section, const Row& row) {
    QString key = row.key;
    QStringList values, shown;
    for (const char* value : row.values) values << value;
    for (const char* text : row.shown.empty() ? row.values : row.shown) shown << text;
    auto* combo = new QComboBox;
    if (key == "StatsShape") section.shape = combo;
    if (key == "StatsLegends") section.legends = combo;
    combo->addItems(shown);
    // The index last saved, which a refused change goes back to.
    auto show = [combo, key, values](const QVariantMap& config) {
      int index = std::max(0, static_cast<int>(values.indexOf(Text(config.value(key)))));
      QSignalBlocker quiet(combo);
      combo->setCurrentIndex(index);
      combo->setProperty("saved", index);
    };
    show(config);
    showConfig.push_back(show);
    combo->setEnabled(available);
    // qOverload: Qt 5 also has a QString overload of the signal.
    QObject::connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), [this, key, values, combo](int index) {
      if (index < 0) return;
      bool refused = turnsOffLastLanguage(key, values[index]);
      if (!refused && WriteConfig(controller, key, values[index])) {
        combo->setProperty("saved", index);
        return;
      }
      QSignalBlocker quiet(combo);
      combo->setCurrentIndex(combo->property("saved").toInt());
      if (!refused) Unsaved(combo);
    });
    QObject::connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), [this] { refreshSaved(); });
    section.form->addRow(Label(row.title), combo);
    enableWith(section.form, row, combo);
  }

  void addInputMethod(const Section& section, const Row& row) {
    QString key = row.key;
    QCheckBox* language = section.language;
    const std::vector<InputMethod>& methods = *row.methods;  // Groups()'s, which outlive the window
    auto* method = new QComboBox;
    for (const InputMethod& choice : methods) method->addItem(choice.name);
    auto* layout = new QComboBox;
    auto* line = new QHBoxLayout;
    line->addWidget(language);
    line->addWidget(method);
    line->addWidget(layout);
    section.form->addRow(line);
    language->setProperty("searchOptions", QString::fromStdString(LayoutNames(row)));
    method->setAccessibleName(row.title);
    auto show = [&methods, method, layout, language](size_t chosen, size_t selected) {
      const InputMethod& shown = methods[chosen];
      QSignalBlocker quietMethod(method), quietLayout(layout);
      method->setCurrentIndex(static_cast<int>(chosen));
      method->setProperty("saved", static_cast<int>(chosen));
      layout->clear();
      for (const char* name : shown.shown.empty() ? shown.values : shown.shown) {
        layout->addItem(Interface::Tr(name));
        layout->setItemData(layout->count() - 1, name, Qt::UserRole + 24);
      }
      layout->setCurrentIndex(static_cast<int>(selected));
      layout->setProperty("saved", static_cast<int>(selected));
      layout->setAccessibleName(shown.layoutsTitle);
      method->setVisible(language->isChecked());
      layout->setVisible(language->isChecked() && shown.values.size() > 1);
    };
    QObject::connect(language, &QCheckBox::toggled, method, [language, method, layout] {
      method->setVisible(language->isChecked());
      layout->setVisible(language->isChecked() && layout->count() > 1);
    });
    auto showSaved = [&methods, key, show](const QVariantMap& config) {
      auto [chosen, selected] = FindLayout(methods, Text(config.value(key)).toStdString());
      show(chosen, selected);
    };
    showSaved(config);
    showConfig.push_back(showSaved);
    method->setEnabled(available);
    layout->setEnabled(available);
    // Another method saves its first layout.
    QObject::connect(method, qOverload<int>(&QComboBox::currentIndexChanged), [this, key, &methods, method, show](int index) {
      if (index < 0) return;
      if (WriteConfig(controller, key, methods[index].values.front())) return show(index, 0);
      QSignalBlocker quiet(method);
      method->setCurrentIndex(method->property("saved").toInt());
      Unsaved(method);
    });
    QObject::connect(layout, qOverload<int>(&QComboBox::currentIndexChanged), [this, key, &methods, method, layout](int index) {
      if (index < 0) return;
      if (WriteConfig(controller, key, methods[method->currentIndex()].values[index])) {
        layout->setProperty("saved", index);
        return;
      }
      QSignalBlocker quiet(layout);
      layout->setCurrentIndex(layout->property("saved").toInt());
      Unsaved(layout);
    });
    QObject::connect(method, qOverload<int>(&QComboBox::currentIndexChanged), [this] { refreshSaved(); });
    enableWith(section.form, row, method);
    enableWith(section.form, row, layout);
  }

  void addSelectionKeys(QFormLayout* form, const Row& row) {
    QString key = row.key;
    // 自訂選字鍵: saved once they can pick; until then the note under it says what is wrong.
    auto* field = new QLineEdit;
    auto* error = new QLabel;
    QPalette palette = error->palette();
    palette.setColor(QPalette::WindowText, Qt::red);
    error->setPalette(palette);
    field->setMaxLength(9);
    field->setPlaceholderText("asdfghjkl");
    auto check = [this, field, error, key](const QString& text) {
      std::string keys = text.toStdString(), problem = keys.empty() ? "" : SelectionKeysError(keys);
      error->setText(QString::fromStdString(problem));
      error->setVisible(!problem.empty());
      if (!keys.empty() && problem.empty() && !WriteConfig(controller, key, text)) Unsaved(field);
    };
    auto show = [field, error, key](const QVariantMap& config) {
      QSignalBlocker quiet(field);
      field->setText(Text(config.value(key)));
      error->hide();
    };
    show(config);
    showConfig.push_back(show);
    field->setEnabled(available);
    QObject::connect(field, &QLineEdit::textEdited, check);
    form->addRow(Label(row.title), field);
    form->addRow(QString(), error);
    error->hide();
    enableWith(form, row, field);
  }

  void addThemeColor(QFormLayout* form, const Row& row) {
    auto* field = new ThemeColorField(controller, row);
    field->setProperty("searchOptions", QString::fromStdString(OptionNames(row)));
    field->show(config);
    field->setEnabled(available);
    showConfig.push_back([field](const QVariantMap& config) { field->show(config); });
    form->addRow(Label(row.title), field);
  }

  // 自訂標點寬度: a button for each mark, which switches it, and 全部全形 and 全部半形 for each group.
  void addWidthMarks(QFormLayout* form, const Row& row) {
    struct Mark {
      MarkButton* button;
      int mark;  // of kWidthMarks
      size_t character;
    };
    struct Widths {
      int half = 0;  // Setting::kHalfWidthMarks
      std::vector<Mark> marks;
      QToolButton* all[2][2];
    };
    auto widths = std::make_shared<Widths>();
    auto* field = new QWidget;
    auto refresh = [widths] {
      for (const auto& [button, mark, character] : widths->marks) {
        bool half = widths->half >> mark & 1;
        button->show(half);
        button->setText(QString::fromStdString(WidthMarkCharacter(kWidthMarks[mark], half, character)));
        QString name = QString::fromStdString(Interface::Format(half ? "%s：半形" : "%s：全形", Interface::Tr(kWidthMarks[mark][2])));
        button->setToolTip(name);
        button->setAccessibleName(name);
      }
      for (int group = 0; group < 2; group++) {
        int bits = kMarkGroups[group].bits();
        widths->all[group][0]->setEnabled((widths->half & bits) != 0);
        widths->all[group][1]->setEnabled((widths->half & bits) != bits);
        for (int half = 0; half < 2; half++) {
          widths->all[group][half]->setAccessibleName(
              QString("%1 %2").arg(Interface::Tr(kMarkGroups[group].title), Interface::Tr(half ? "全部半形" : "全部全形")));
        }
      }
    };
    auto savedMarks = [](const QVariantMap& config) {
      QString saved = Text(config.value("HalfWidthMarks"));
      return saved.isEmpty() ? kDefaultHalfWidthMarks : saved.toInt();
    };
    // The other marks stay as saved, maybe by another window.
    auto save = [this, widths, refresh, savedMarks, field](int bits, bool toHalf) {
      int half = savedMarks(ReadConfig(controller));
      half = toHalf ? half | bits : half & ~bits;
      if (!WriteConfig(controller, "HalfWidthMarks", QString::number(half))) return Unsaved(field);
      widths->half = half;
      refresh();
    };
    auto* column = new QVBoxLayout(field);
    column->setContentsMargins(0, 0, 0, 0);
    for (int group = 0; group < 2; group++) {
      const MarkGroup& marks = kMarkGroups[group];
      auto* line = new QHBoxLayout;
      line->addWidget(new QLabel(marks.title));
      for (int half = 0; half < 2; half++) {
        auto* all = widths->all[group][half] = new QToolButton;
        all->setText(half ? "全部半形" : "全部全形");
        all->setAutoRaise(true);
        QObject::connect(all, &QToolButton::clicked, [save, half, bits = marks.bits()] { save(bits, half); });
        line->addWidget(all);
      }
      line->addStretch();
      column->addLayout(line);
      // 符號 on two lines, which fit the narrowest window.
      QHBoxLayout* boxes = nullptr;
      for (int i = marks.first; i < marks.last; i++) {
        if (group == 0 ? !boxes : (i - marks.first) % 6 == 0) {
          boxes = new QHBoxLayout;
          boxes->setSpacing(6);
          boxes->setAlignment(Qt::AlignLeft);
          column->addLayout(boxes);
        }
        for (size_t n = 0; n < std::string_view(kWidthMarks[i][1]).size(); n++) {
          auto* mark = new MarkButton;
          mark->setFixedSize(36, 36);
          QFont font = mark->font();
          font.setPixelSize(18);
          mark->setFont(font);
          QObject::connect(mark, &QToolButton::clicked, [widths, save, i] { save(1 << i, !(widths->half >> i & 1)); });
          boxes->addWidget(mark);
          widths->marks.push_back({mark, i, n});
        }
      }
    }
    for (const char* text : {kFullWidthOnlyNote, kControlPunctuationNote}) {
      auto* note = DimLabel(text);
      note->setWordWrap(true);
      if (text == kControlPunctuationNote) note->setObjectName("control-note");
      column->addWidget(note);
    }
    auto show = [widths, refresh, savedMarks](const QVariantMap& config) {
      widths->half = savedMarks(config);
      refresh();
    };
    show(config);
    showConfig.push_back(show);
    field->setProperty("languageRefresh", QVariant::fromValue(std::function<void()>(refresh)));
    form->addRow(Label(row.title), field);
    enableWith(form, row, field);
  }

  void addKey(QFormLayout* form, const Row& row) {
    QString key = row.key;
    auto* button = new KeyButton(controller, key, row.kind == Row::kShortcut);
    button->show(Text(config.value(key)));
    button->setEnabled(available);
    showConfig.push_back([button, key](const QVariantMap& config) { button->show(Text(config.value(key))); });
    form->addRow(Label(row.title), button);
    enableWith(form, row, button);
  }

  void addEditPhrases(QFormLayout* form, const Row& row) {
    auto* edit = new QPushButton("編輯…");
    QObject::connect(edit, &QPushButton::clicked, [edit, name = std::string(row.key)] {
      EditWords(edit->window(), name);
    });
    form->addRow(Label(row.title), edit);
  }

  void addEditSymbolKeyboard(QFormLayout* form, const Row& row) {
    auto* field = new QWidget;
    auto* box = new QHBoxLayout(field);
    box->setContentsMargins(0, 0, 0, 0);
    box->setSpacing(6);
    auto* edit = new QPushButton("編輯…");
    auto* reset = new QPushButton("還原預設");
    QObject::connect(edit, &QPushButton::clicked, [edit] { EditSymbolKeyboard(edit->window()); });
    QObject::connect(reset, &QPushButton::clicked, [reset] {
      if (QMessageBox::question(reset->window(), Interface::Tr("還原預設鍵盤符號表？"),
                                Interface::Tr("將刪除自訂的符號表設定，並恢復內建的「一般」、「數學」、「特殊」三頁。"),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
      }
      auto folder = UserData();
      if (folder.empty()) return;
      if (!ProjectKey::ResetSymbolKeyboardFile((folder / ProjectKey::kSymbolKeyboardFile).string())) {
        reset->setText(Interface::Tr("無法刪除資料"));
      }
    });
    box->addWidget(edit);
    box->addWidget(reset);
    form->addRow(Label(row.title), field);
    enableWith(form, row, field);
  }

  void addStats(const Section& section, const Row& row) {
    QComboBox *shape = section.shape, *legends = section.legends;
    auto* report = new QVBoxLayout;
    auto* reload = new QPushButton("更新");
    auto* clear = new QPushButton("清除統計…");
    auto refresh = [report, clear, shape, legends](bool remove) {
      auto page = TypingReport(remove, shape ? shape->currentIndex() : 0, legends ? legends->currentIndex() : 0);
      clear->setEnabled(page.canClear);
      if (auto* item = report->takeAt(0)) {
        delete item->widget();
        delete item;
      }
      report->addWidget(StatsCard(page));
    };
    for (auto* choice : {shape, legends})
      if (choice) QObject::connect(choice, qOverload<int>(&QComboBox::currentIndexChanged), clear, [refresh] { refresh(false); });
    QObject::connect(reload, &QPushButton::clicked, clear, [refresh] { refresh(false); });
    QObject::connect(clear, &QPushButton::clicked, [clear, refresh] {
      if (QMessageBox::question(clear, Interface::Tr("打字統計"), Interface::Tr("清除所有打字統計？此操作無法復原。"), QMessageBox::Yes | QMessageBox::No,
                                QMessageBox::No) == QMessageBox::Yes) refresh(true);
    });
    section.form->addRow(Bold(row.title), reload);
    section.form->addRow(report);
    section.form->addRow(clear);
    refresh(false);
  }

  void addShowFolder(QFormLayout* form, const Row& row) {
    auto* show = new QPushButton("顯示");
    QObject::connect(show, &QPushButton::clicked, [show] {
      std::filesystem::path folder = MadeUserFolder();
      if (folder.empty() || !QDesktopServices::openUrl(QUrl::fromLocalFile(QString::fromStdString(folder.string())))) {
        show->setText(Interface::Tr("無法開啟"));
      }
    });
    form->addRow(Label(row.title), show);
  }

  void addRestore(QFormLayout* form, const Row& row) {
    auto* restore = new QPushButton("恢復…");
    restore->setEnabled(available);
    QObject::connect(restore, &QPushButton::clicked, [this, restore] {
      QMessageBox question(QMessageBox::Question, "Project Key 設定", Interface::Tr(kRestoreTitle), QMessageBox::NoButton, restore->window());
      question.setInformativeText(Interface::Tr(kRestoreBody));
      QPushButton* settings = question.addButton(Interface::Tr("恢復設定"), QMessageBox::AcceptRole);
      QPushButton* data = question.addButton(Interface::Tr("一併刪除資料"), QMessageBox::DestructiveRole);
      question.setDefaultButton(question.addButton(Interface::Tr("取消"), QMessageBox::RejectRole));
      question.exec();
      if (question.clickedButton() != settings && question.clickedButton() != data) return;
      QDBusInterface engine(kFcitx, "/projectkey", "org.projectkey.Engine");
      if (engine.call("ResetSettings").type() != QDBusMessage::ReplyMessage) return Unsaved(restore);
      QVariantMap config = ReadConfig(controller);
      for (const auto& show : showConfig) show(config);
      if (question.clickedButton() != data) return;
      if (!RemoveUserData()) restore->setText(Interface::Tr("無法刪除資料"));
      std::string token = WriteClearAllToken();
      if (token.empty() || engine.call("ClearAll", QString::fromStdString(token)).type() == QDBusMessage::ErrorMessage) {
        DiscardClearAllToken();
        engine.call("ClearChoices");
      }
    });
    form->addRow(Label(row.title), restore);
  }

  void addLearningRecords(QFormLayout* form, const Row& row) {
    auto* manage = new QPushButton("管理…");
    QObject::connect(manage, &QPushButton::clicked, [manage] { ShowLearningRecords(manage); });
    form->addRow(Label(row.title), manage);
  }

  void addUpdates() {
    updateUI->network = &network;
    auto* topCard = new QFrame;
    topCard->setFrameShape(QFrame::StyledPanel);
    auto* topLayout = new QVBoxLayout(topCard);
    topLayout->setContentsMargins(12, 12, 12, 12);
    auto* topRow = new QHBoxLayout;
    auto* titleCol = new QVBoxLayout;
    titleCol->setSpacing(2);
    updateUI->title = Bold("正在檢查更新…");
    updateUI->subtitle = DimLabel(QString(Interface::Tr("目前版本 v")).append("%1").arg(PROJECTKEY_VERSION).toUtf8().constData());
    titleCol->addWidget(updateUI->title);
    titleCol->addWidget(updateUI->subtitle);
    topRow->addLayout(titleCol, 1);
    updateUI->actions = new QHBoxLayout;
    topRow->addLayout(updateUI->actions);
    topLayout->addLayout(topRow);
    updateUI->whatsNewBox = new QVBoxLayout;
    topLayout->addLayout(updateUI->whatsNewBox);
    updatesColumn->addWidget(topCard);

    QFormLayout* updatePrefs = NewForm(updatesColumn);
    QLabel* prefsHeading = Bold("更新設定");
    prefsHeading->setContentsMargins(0, prefsHeading->fontMetrics().height(), 0, 0);
    updatePrefs->addRow(prefsHeading);
#ifndef PROJECTKEY_OFFLINE
    addToggle(updatePrefs, kCheckForUpdatesRow);
#endif
    auto* models = new QLabel(QString::fromStdString(Interface::Label(InstalledModelsText())));
    updatePrefs->addRow("選字模型：", models);
    CheckForModels(network, models);

    QLabel* historyHeading = Bold("歷史更新紀錄");
    historyHeading->setContentsMargins(0, historyHeading->fontMetrics().height(), 0, 0);
    updatesColumn->addWidget(historyHeading);
    updateUI->historyBox = new QVBoxLayout;
    updateUI->historyBox->setSpacing(6);
    updatesColumn->addLayout(updateUI->historyBox);
    PopulateQtHistory(updateUI.get(), LoadQtBundledChangelog());
    CheckForUpdateQt(updateUI.get());
  }

  static QLabel* Link(const char* url, const char* title) {
    auto* link = new QLabel(QString("<a href=\"%1\">%2</a>").arg(url).arg(title));
    link->setOpenExternalLinks(true);
    return link;
  }

  // Opens this app again with an option, for the window it shows.
  QPushButton* openButton(const char* option) {
    auto* open = new QPushButton("顯示");
    QObject::connect(open, &QPushButton::clicked, [this, option] { QProcess::startDetached(app.applicationFilePath(), {option}); });
    return open;
  }

  void addAbout() {
    auto* version = new QLabel(PROJECTKEY_VERSION);
    version->setTextInteractionFlags(Qt::TextSelectableByMouse);
    about->addRow(Bold("專案資訊"));
    about->addRow("版本：", version);
    about->addRow("歡迎視窗：", openButton("--welcome"));
    about->addRow("更新摘要：", openButton("--whats-new"));
    auto* diagnostics = new QPushButton("自我診斷");
    about->addRow(diagnostics);
    QObject::connect(diagnostics, &QPushButton::clicked, &window, [this] { showDiagnostics(); });
    auto* licenses = new QPushButton("MITNC-1.0");
    QObject::connect(licenses, &QPushButton::clicked, [this] { OpenLicenses(stack); });
    about->addRow("授權：", licenses);
    about->addRow(QString(), DimLabel("Project Key 與所用軟體、詞庫、模型的授權條文"));
    about->addRow("GitHub：", Link(kRepository, "KoukeNeko/Project-Key"));
    about->addRow("贊助 Project Key：", Link(kSponsorUrl, "Buy Me a Coffee"));
    about->addRow("隱私權政策：", Link(kPrivacyUrl, "PRIVACY.md"));
    about->addRow("引擎與詞庫：", Link(kEngineUrl, "McBopomofo"));
  }

  void showDiagnostics() {
    const auto snapshot = ReadConfig(controller);
    const auto report = Diagnostics(false, !snapshot.isEmpty(), [&](const char* key) {
      return Text(snapshot.value(key)).toStdString();
    });
    QDialog dialog(&window);
    dialog.setWindowTitle(Interface::Tr("自我診斷"));
    auto* column = new QVBoxLayout(&dialog);
    column->addWidget(new QLabel(Interface::Tr("僅在本機產生。分享前請確認內容。")));
    auto* preview = new QPlainTextEdit(QString::fromStdString(report));
    preview->setReadOnly(true);
    column->addWidget(preview);
    auto* copy = new QPushButton(Interface::Tr("複製診斷資訊"));
    column->addWidget(copy);
    QObject::connect(copy, &QPushButton::clicked, &dialog, [copy, preview] {
      QGuiApplication::clipboard()->setText(preview->toPlainText());
      copy->setText(Interface::Tr("已複製"));
    });
    auto* done = new QPushButton(Interface::Tr("完成"));
    column->addWidget(done);
    QObject::connect(done, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.resize(520, 540);
    dialog.exec();
  }

  void addContributors() {
    auto people = Contributors();
    if (people.empty()) return;
    about->addRow(Bold("貢獻者"));
    auto addSubgroup = [&](const char* title, const char* role) {
      auto* grid = new QGridLayout;
      int index = 0;
      for (const auto& person : people) {
        if (person.role != role) continue;
        auto* button = new QPushButton(QString::fromStdString(person.name));
        button->setFlat(true);
        button->setStyleSheet("text-align: left; padding: 6px;");
        QPixmap photo(QString::fromStdString(person.avatar));
        if (!photo.isNull()) {
          QPixmap circle(photo.size());
          circle.fill(Qt::transparent);
          QPainter painter(&circle);
          painter.setRenderHint(QPainter::Antialiasing);
          painter.setPen(Qt::NoPen);
          painter.setBrush(QBrush(photo));
          painter.drawEllipse(circle.rect());
          painter.end();
          button->setIcon(QIcon(circle));
          button->setIconSize(QSize(32, 32));
        }
        QObject::connect(button, &QPushButton::clicked, [url = QString::fromStdString(person.profile)] {
          QDesktopServices::openUrl(QUrl(url));
        });
        grid->addWidget(button, index / 2, index % 2);
        ++index;
      }
      if (index == 0) {
        delete grid;
        return;
      }
      auto* sub = new QLabel(title);
      sub->setStyleSheet("color: palette(placeholder-text); font-size: 12px; margin-top: 6px;");
      about->addRow(sub);
      about->addRow(grid);
    };
    addSubgroup("程式碼貢獻", "code");
    addSubgroup("額外協助", "extra");
    addSubgroup("問題回報與建議", "issue");
  }

  void fitPages() {
    // Each tab as tall as its rows, capped so the scrollable Updates history never stretches the window.
    QScreen* screen = window.screen() ? window.screen() : QGuiApplication::primaryScreen();
    int room = screen ? std::min(740, screen->availableGeometry().height() - 100) : 740;  // the title bar and the margins
    for (QScrollArea* scroll : pages) {
      scroll->widget()->setMinimumWidth(460);
      QSize size = scroll->widget()->sizeHint();
      int bar = size.height() > room ? scroll->verticalScrollBar()->sizeHint().width() : 0;
      scroll->setMinimumSize(scroll == pages.front() ? 480 : size.width() + bar, std::min(size.height(), room));
    }
    sidebar->setCurrentRow(1);  // First item after the language heading.
    window.resize(screen ? std::min(940, screen->availableGeometry().width() - 32) : 940, room);
  }

  QApplication& app;
  QDBusInterface& controller;
  const QVariantMap config = ReadConfig(controller);  // as the window opened
  const bool available = !config.isEmpty();
  QWidget window;
  QVBoxLayout* side;  // the search and the sidebar
  QListWidget* sidebar;
  QStackedWidget* stack;
  std::vector<QScrollArea*> pages;
  std::vector<const char*> pageTitles;
  // Each setting's control shows the config again, after 恢復原廠設定.
  std::vector<std::function<void(const QVariantMap&)>> showConfig;
  QNetworkAccessManager network;
  QVBoxLayout* updatesColumn = nullptr;
  QFormLayout* about = nullptr;
  std::vector<GatedRow> gated;
  std::unique_ptr<QtUpdateUI> updateUI = std::make_unique<QtUpdateUI>();
};

}  // namespace

int main(int argc, char** argv) {
  ProjectKey::EnableStorage();
  QApplication app(argc, argv);
  if (argc == 3 && std::string_view(argv[1]) == "--edit" && PhraseTitle(argv[2])) {
    EditWords(nullptr, argv[2]);
    return 0;
  }
  // Also the class in the window's WM_CLASS, by which GNOME on X11 matches it to projectkey-settings.desktop
  // (its name and icon); that property is Latin-1, so a Han name showed garbled there.
  QApplication::setApplicationName("projectkey-settings");
  QApplication::setDesktopFileName("projectkey-settings");
  QApplication::setWindowIcon(QIcon::fromTheme("fcitx-projectkey"));

  QDBusInterface controller(kFcitx, "/controller", "org.fcitx.Fcitx.Controller1");
  if (app.arguments().contains("--whats-new-auto")) {
    return ShouldShowWhatsNew(ReadWelcomeState(), PROJECTKEY_VERSION, true) ? WhatsNew(app) : 0;
  }
  if (app.arguments().contains("--whats-new")) return WhatsNew(app);
  if (app.arguments().contains("--welcome")) return Welcome(app, controller);
  SettingsWindow window(app, controller);
  window.show();
  return QApplication::exec();
}
