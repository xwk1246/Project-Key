// The Qt windows after installing (--welcome) and after an update (--whats-new).
#include <QApplication>
#include <QCheckBox>
#include <QButtonGroup>
#include <QDBusArgument>
#include <QDBusMetaType>
#include <QDBusReply>
#include <QFormLayout>
#include <QGridLayout>
#include <QIcon>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QToolButton>
#include <QProcess>
#include <QTimer>

#include <algorithm>

#include "Qt.h"

// One input method in a Fcitx5 group, as its controller sends it: (ss), the name and layout.
struct GroupEntry {
  QString inputMethod, layout;
};
Q_DECLARE_METATYPE(GroupEntry)

QDBusArgument& operator<<(QDBusArgument& argument, const GroupEntry& entry) {
  argument.beginStructure();
  argument << entry.inputMethod << entry.layout;
  argument.endStructure();
  return argument;
}

const QDBusArgument& operator>>(const QDBusArgument& argument, GroupEntry& entry) {
  argument.beginStructure();
  argument >> entry.inputMethod >> entry.layout;
  argument.endStructure();
  return argument;
}

namespace {

// The input method group in use: its name, default layout and input methods; no name when
// Fcitx5 is not running.
struct InputMethodGroup {
  QString name, layout;
  QList<GroupEntry> entries;
  bool has(const char* inputMethod) const {
    return std::any_of(entries.begin(), entries.end(), [inputMethod](const GroupEntry& entry) { return entry.inputMethod == inputMethod; });
  }
};

InputMethodGroup CurrentGroup(QDBusInterface& controller) {
  QDBusReply<QString> name = controller.call("CurrentInputMethodGroup");
  if (!name.isValid()) return {};
  QDBusMessage info = controller.call("InputMethodGroupInfo", name.value());
  if (info.type() != QDBusMessage::ReplyMessage || info.arguments().size() < 2) return {};
  return {name.value(), info.arguments()[0].toString(), qdbus_cast<QList<GroupEntry>>(info.arguments()[1])};
}

// The frame of the windows shown after installing and updating.
QVBoxLayout* NewOnboardingLayout(QWidget& window) {
  window.setWindowTitle("Project Key");
  auto* layout = new QVBoxLayout(&window);
  layout->setContentsMargins(24, 22, 24, 22);
  layout->setSpacing(16);
  return layout;
}

QLabel* AppIcon() {
  auto* icon = new QLabel;
  icon->setPixmap(QIcon::fromTheme("fcitx-projectkey").pixmap(44, 44));
  return icon;
}

void StyleCard(QFrame* card) {
  card->setObjectName("pkCard");
  card->setStyleSheet("QFrame#pkCard { border: 1px solid rgba(128,128,128,0.28); border-radius: 10px; background: rgba(128,128,128,0.06); }");
}

void OpenSettings(const QApplication& app) { QProcess::startDetached(app.applicationFilePath(), {}); }

// The window after installing (--welcome); see kInputMethod in Rows.h.
class WelcomeWindow {
 public:
  WelcomeWindow(QApplication& app, QDBusInterface& controller) : app(app), controller(controller) {
    const QVariantMap initial = ReadConfig(controller);
    dir = DirectionFromConfig([&](const char* k) { return Text(initial.value(k)).toStdString(); });
    auto* layout = NewOnboardingLayout(window);
    layout->addLayout(header());
    pages = new QStackedWidget;
    layout->addWidget(pages);
    auto* direction = directionPage();
    auto* enable = enablePage();
    pages->addWidget(direction);
    pages->addWidget(enable);
    connectDirection();
    connectEnable();
    QObject::connect(&poll, &QTimer::timeout, [this] { refresh(); });
    poll.start(500);
    syncUI();
    refresh();
    window.setMinimumWidth(600);
    TranslateWindow(window);
    window.adjustSize();
    window.show();
  }

 private:
  static constexpr char kChipCss[] =
      "QPushButton { padding: 5px 12px; border-radius: 7px; border: 1px solid rgba(128,128,128,0.32); background: rgba(128,128,128,0.05); }"
      "QPushButton:checked { border: 1.5px solid #1aa08b; background: rgba(20,128,111,0.18); }";

  // The steps' numbers in the header.
  static constexpr char kCrumbActive[] = "border-radius: 9px; background: #14806f; color: white; font-size: 11px; font-weight: bold;";
  static constexpr char kCrumbDone[] = "border-radius: 9px; background: #26a269; color: white; font-size: 11px; font-weight: bold;";
  static constexpr char kCrumbWaiting[] = "border-radius: 9px; background: rgba(128,128,128,0.22); font-size: 11px; font-weight: bold;";

  QHBoxLayout* header() {
    auto* header = new QHBoxLayout;
    header->addWidget(AppIcon());
    auto* titleCol = new QVBoxLayout;
    titleCol->setSpacing(3);
    auto* title = new QLabel("Project Key");
    QFont titleFont = title->font();
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.5);
    titleFont.setBold(true);
    title->setFont(titleFont);
    titleCol->addWidget(title);
    auto* crumbRow = new QHBoxLayout;
    crumbRow->setSpacing(5);
    crumbNum1 = new QLabel("1");
    crumbNum1->setAlignment(Qt::AlignCenter);
    crumbNum1->setFixedSize(18, 18);
    crumbNum1->setStyleSheet(kCrumbActive);
    auto* crumbLbl1 = new QLabel("使用方向");
    auto* crumbSep = DimLabel("›");
    crumbNum2 = new QLabel("2");
    crumbNum2->setAlignment(Qt::AlignCenter);
    crumbNum2->setFixedSize(18, 18);
    crumbNum2->setStyleSheet(kCrumbWaiting);
    auto* crumbLbl2 = DimLabel("啟用與試打");
    for (auto* w : {crumbNum1, crumbLbl1, crumbSep, crumbNum2, crumbLbl2}) crumbRow->addWidget(w);
    crumbRow->addStretch();
    titleCol->addLayout(crumbRow);
    header->addLayout(titleCol);
    header->addStretch();
    header->addWidget(LanguageChoice(window));
    return header;
  }

  // Step 1: the usage direction, from a preset and then its details.
  QWidget* directionPage() {
    auto* page = new QWidget;
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(12);

    auto* dirHead = new QHBoxLayout;
    auto* dirTitle = new QLabel("先選一個最接近的使用方向");
    QFont boldFont = dirTitle->font();
    boldFont.setBold(true);
    dirTitle->setFont(boldFont);
    dirHead->addWidget(dirTitle);
    dirHead->addStretch();
    dirHead->addWidget(DimLabel("之後隨時可在設定微調"));
    column->addLayout(dirHead);

    column->addLayout(presets(boldFont));
    column->addWidget(details());

    guardLabel = new QLabel;
    guardLabel->setStyleSheet("color: #c2511a;");
    guardLabel->setAlignment(Qt::AlignRight);
    guardLabel->setVisible(false);
    column->addWidget(guardLabel);

    column->addSpacing(4);
    auto* footer = new QHBoxLayout;
    auto* settings = new QPushButton("設定…");
    settings->setFlat(true);
    footer->addWidget(settings);
    footer->addStretch();
    auto* nextBtn = new QPushButton("套用並繼續");
    nextBtn->setDefault(true);
    footer->addWidget(nextBtn);
    column->addLayout(footer);
    QObject::connect(settings, &QPushButton::clicked, [this] { OpenSettings(app); });
    QObject::connect(nextBtn, &QPushButton::clicked, [this] { showEnablePage(); });
    return page;
  }

  QGridLayout* presets(const QFont& boldFont) {
    auto* presetGrid = new QGridLayout;
    presetGrid->setSpacing(10);
    for (int i = 0; i < 4; ++i) {
      auto* btn = new QPushButton;
      btn->setCheckable(true);
      btn->setMinimumHeight(62);
      btn->setStyleSheet("QPushButton { text-align: left; padding: 0px; border-radius: 10px;"
                         "  border: 1.5px solid rgba(128,128,128,0.26); background: rgba(128,128,128,0.06); }"
                         "QPushButton:hover { border-color: rgba(128,128,128,0.45); }"
                         "QPushButton:checked { border: 1.5px solid #1aa08b; background: rgba(20, 128, 111, 0.18); }");
      auto* inner = new QHBoxLayout(btn);
      inner->setContentsMargins(12, 10, 12, 10);
      inner->setSpacing(12);
      auto* glyph = new QLabel(kWelcomePresets[i].glyph);
      glyph->setFixedSize(34, 34);
      glyph->setAlignment(Qt::AlignCenter);
      glyph->setStyleSheet("border-radius: 8px; background: rgba(128,128,128,0.16); font-weight: bold; font-size: 14px;");
      inner->addWidget(glyph);
      auto* meta = new QVBoxLayout;
      meta->setSpacing(2);
      auto* pTitle = new QLabel(kWelcomePresets[i].title);
      pTitle->setFont(boldFont);
      auto* pDesc = DimLabel(kWelcomePresets[i].detail);
      QFont descFont = pDesc->font();
      descFont.setPointSizeF(descFont.pointSizeF() * 0.88);
      pDesc->setFont(descFont);
      meta->addWidget(pTitle);
      meta->addWidget(pDesc);
      inner->addLayout(meta, 1);
      presetBtns[i] = btn;
      presetGrid->addWidget(btn, i / 2, i % 2);
    }
    return presetGrid;
  }

  QFrame* details() {
    auto* fineBox = new QFrame;
    StyleCard(fineBox);
    auto* fineOuter = new QVBoxLayout(fineBox);
    fineOuter->setContentsMargins(16, 14, 16, 14);
    fineOuter->setSpacing(12);
    fineOuter->addLayout(languages());

    auto* fineForm = new QFormLayout;
    fineForm->setHorizontalSpacing(14);
    fineForm->setVerticalSpacing(12);
    fineOuter->addLayout(fineForm);
    addMethod(fineForm);
    addTypingStyle(fineForm);
    addSwitching(fineForm);
    return fineBox;
  }

  // Two-line Input Languages block so long English labels never wrap or clip
  QVBoxLayout* languages() {
    auto* langBlock = new QVBoxLayout;
    langBlock->setSpacing(8);
    langBlock->addWidget(new QLabel("輸入語言"));
    auto* langRow = new QHBoxLayout;
    langRow->setSpacing(6);
    btnTrad = new QPushButton("繁體中文");
    btnSimp = new QPushButton("簡體中文");
    btnJa = new QPushButton("日文");
    for (auto* b : {btnTrad, btnSimp, btnJa}) {
      b->setCheckable(true);
      b->setStyleSheet(kChipCss);
    }
    jaMode = new QComboBox;
    jaMode->addItems({"羅馬字", "注音", "JIS かな"});
    langRow->addWidget(btnTrad);
    langRow->addWidget(btnSimp);
    langRow->addWidget(btnJa);
    langRow->addWidget(jaMode);
    langRow->addStretch();
    langBlock->addLayout(langRow);
    return langBlock;
  }

  void addMethod(QFormLayout* fineForm) {
    methodRowWidget = new QWidget;
    auto* methodRow = new QHBoxLayout(methodRowWidget);
    methodRow->setContentsMargins(0, 0, 0, 0);
    methodRow->setSpacing(6);
    familyCombo = new QComboBox;
    familyCombo->addItems({"注音", "拼音（Beta）", "雙拼"});
    layoutCombo = new QComboBox;
    methodRow->addWidget(familyCombo);
    methodRow->addWidget(layoutCombo);
    methodRow->addStretch();
    methodLabel = new QLabel("中文輸入方式：");
    fineForm->addRow(methodLabel, methodRowWidget);
  }

  void addTypingStyle(QFormLayout* fineForm) {
    styleRowWidget = new QWidget;
    auto* styleOuter = new QVBoxLayout(styleRowWidget);
    styleOuter->setContentsMargins(0, 0, 0, 0);
    styleOuter->setSpacing(4);
    auto* styleRow = new QHBoxLayout;
    styleRow->setContentsMargins(0, 0, 0, 0);
    styleRow->setSpacing(6);
    btnSentence = new QPushButton("整句選字");
    btnBoBan = new QPushButton("ㄅ半逐字");
    btnSentence->setCheckable(true);
    btnBoBan->setCheckable(true);
    btnSentence->setStyleSheet(kChipCss);
    btnBoBan->setStyleSheet(kChipCss);
    auto* zhGroup = new QButtonGroup(&window);
    zhGroup->addButton(btnSentence, 0);
    zhGroup->addButton(btnBoBan, 1);
    chkDigit = new QCheckBox("數字鍵選字");
    chkMixed = new QCheckBox("中英混打");
    styleRow->addWidget(btnSentence);
    styleRow->addWidget(btnBoBan);
    styleRow->addWidget(chkDigit);
    styleRow->addSpacing(6);
    styleRow->addWidget(chkMixed);
    styleRow->addStretch();
    styleOuter->addLayout(styleRow);
    styleHint = DimLabel("習慣手動切換中英時，可關閉「中英混打」");
    QFont hintFont = styleHint->font();
    hintFont.setPointSizeF(hintFont.pointSizeF() * 0.88);
    styleHint->setFont(hintFont);
    styleHint->setWordWrap(true);
    styleOuter->addWidget(styleHint);
    styleLabel = new QLabel("注音手感：");
    fineForm->addRow(styleLabel, styleRowWidget);
  }

  void addSwitching(QFormLayout* fineForm) {
    auto* switchOptRow = new QHBoxLayout;
    switchOptRow->setSpacing(6);
    switchCombo = new QComboBox;
    switchCombo->addItems({"單按 Shift 切換", "Caps Lock 切換", "Shift 與 Caps Lock"});
    btnHoriz = new QPushButton("橫式");
    btnVert = new QPushButton("直式");
    btnHoriz->setCheckable(true);
    btnVert->setCheckable(true);
    btnHoriz->setStyleSheet(kChipCss);
    btnVert->setStyleSheet(kChipCss);
    auto* oriGroup = new QButtonGroup(&window);
    oriGroup->addButton(btnHoriz, 0);
    oriGroup->addButton(btnVert, 1);
    switchOptRow->addWidget(switchCombo);
    switchOptRow->addWidget(btnHoriz);
    switchOptRow->addWidget(btnVert);
    switchOptRow->addStretch();
    fineForm->addRow("切換與候選列：", switchOptRow);
  }

  // Step 2: enable, switch and try typing.
  QWidget* enablePage() {
    auto* page = new QWidget;
    auto* column = new QVBoxLayout(page);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(14);

    column->addWidget(steps());
    column->addWidget(modelsCard());

    column->addSpacing(4);
    auto* footer = new QHBoxLayout;
    auto* backBtn = new QPushButton("調整方向");
    backBtn->setFlat(true);
    footer->addWidget(backBtn);
    auto* settings = new QPushButton("設定…");
    settings->setFlat(true);
    footer->addWidget(settings);
    footer->addStretch();
    done = new QPushButton("稍後再試");
    footer->addWidget(done);
    column->addLayout(footer);
    QObject::connect(backBtn, &QPushButton::clicked, [this] { showDirectionPage(); });
    QObject::connect(settings, &QPushButton::clicked, [this] { OpenSettings(app); });
    QObject::connect(done, &QPushButton::clicked, &window, &QWidget::close);
    return page;
  }

  QFrame* steps() {
    auto* steps = new QFrame;
    StyleCard(steps);
    auto* grid = new QGridLayout(steps);
    grid->setContentsMargins(16, 14, 16, 14);
    grid->setHorizontalSpacing(12);
    grid->setVerticalSpacing(12);
    grid->setColumnStretch(2, 1);
    const char* titles[] = {"加入輸入法", "切換到 Project Key", "試打"};
    for (int row = 0; row < 3; row++) {
      marks[row] = new QLabel;
      marks[row]->setFixedWidth(20);
      marks[row]->setAlignment(Qt::AlignCenter);
      grid->addWidget(marks[row], row, 0);
      grid->addWidget(new QLabel(titles[row]), row, 1);
    }
    add = new QPushButton("加入");
    add->setDefault(true);
    added = DimLabel("已加入");
    auto* addCell = new QHBoxLayout;
    addCell->addWidget(add);
    addCell->addWidget(added);
    grid->addLayout(addCell, 0, 3, Qt::AlignRight);
    shortcut = new QLabel("<span style=\"padding:2px 6px; border:1px solid rgba(128,128,128,0.45); border-radius:4px; background:rgba(128,128,128,0.16); font-weight:600;\">Ctrl</span> + <span style=\"padding:2px 6px; border:1px solid rgba(128,128,128,0.45); border-radius:4px; background:rgba(128,128,128,0.16); font-weight:600;\">Space</span>");
    inUse = DimLabel("使用中");
    auto* switchCell = new QHBoxLayout;
    switchCell->addWidget(shortcut);
    switchCell->addWidget(inUse);
    grid->addLayout(switchCell, 1, 3, Qt::AlignRight);
    hints = DimLabel("");
    hints->setWordWrap(true);
    grid->addWidget(hints, 3, 1, 1, 3);
    text = new QPlainTextEdit;
    text->setFixedHeight(86);
    text->document()->setDocumentMargin(10);
    text->setStyleSheet("QPlainTextEdit { border: 1px solid rgba(128,128,128,0.36); border-radius: 8px; }");
    QFont textFont = text->font();
    textFont.setPointSizeF(textFont.pointSizeF() * 1.1);
    text->setFont(textFont);
    grid->addWidget(text, 4, 1, 1, 3);
    summaryLabel = DimLabel("");
    grid->addWidget(summaryLabel, 5, 1, 1, 3);
    return steps;
  }

  QFrame* modelsCard() {
    auto* modelsFrame = new QFrame;
    StyleCard(modelsFrame);
    auto* modelsRow = new QHBoxLayout(modelsFrame);
    modelsRow->setContentsMargins(16, 12, 16, 12);
    modelsRow->addWidget(new QLabel("選字模型"));
    modelsRow->addStretch();
    auto* models = DimLabel(Interface::Label(InstalledModelsText()).c_str());
    modelsRow->addWidget(models);
    CheckForModels(network, models, nullptr, nullptr, true);
    return modelsFrame;
  }

  void updateHints() {
    QStringList parts;
    for (const auto& h : WelcomeTryHints(dir)) {
      parts << QString("<span style=\"padding:2px 6px; border:1px solid rgba(128,128,128,0.45); border-radius:4px; background:rgba(128,128,128,0.16); font-weight:600;\">%1</span>&nbsp;%2")
                   .arg(QString::fromStdString(h.key).toHtmlEscaped(), QString::fromUtf8(Interface::Tr(h.label.c_str())).toHtmlEscaped());
    }
    hints->setText(parts.join("&nbsp;&nbsp;&nbsp;"));
    summaryLabel->setText(QString::fromStdString(WelcomeDirectionSummary(dir, Interface::Tr)));
  }

  void syncUI() {
    syncing = true;
    int preset = MatchWelcomePreset(dir);
    for (int i = 0; i < 4; ++i) presetBtns[i]->setChecked(i == preset);
    btnTrad->setChecked(dir.traditional);
    btnSimp->setChecked(dir.simplified);
    bool jaOn = dir.hasJapanese();
    btnJa->setChecked(jaOn);
    jaMode->setVisible(jaOn);
    if (jaOn) jaMode->setCurrentIndex(dir.japanese == "注音" ? 1 : (dir.japanese == "かな" ? 2 : 0));

    bool hasCh = dir.hasChinese();
    methodLabel->setVisible(hasCh);
    methodRowWidget->setVisible(hasCh);
    styleLabel->setVisible(hasCh);
    styleRowWidget->setVisible(hasCh);
    if (hasCh) {
      int fam = LayoutFamilyOf(dir.layout);
      familyCombo->setCurrentIndex(fam);
      const auto& layouts = LayoutsForFamily(fam);
      layoutCombo->clear();
      int sel = 0;
      constexpr int sourceRole = Qt::UserRole + 24;
      for (size_t i = 0; i < layouts.size(); ++i) {
        layoutCombo->addItem(Interface::Tr(layouts[i]));
        layoutCombo->setItemData(static_cast<int>(i), QString::fromUtf8(layouts[i]), sourceRole);
        if (dir.layout == layouts[i]) sel = static_cast<int>(i);
      }
      layoutCombo->setCurrentIndex(sel);
      bool isZh = dir.isZhuyin();
      const char* styleSrc = isZh ? "注音手感" : "拼音手感";
      styleLabel->setProperty("sourceText", QString::fromUtf8(styleSrc) + "：");
      styleLabel->setProperty("translated", true);
      styleLabel->setText(QString::fromUtf8(Interface::Tr(styleSrc)) + "：");
      btnSentence->setVisible(isZh);
      btnBoBan->setVisible(isZh);
      chkDigit->setVisible(!isZh);
      btnSentence->setChecked(!dir.boBan);
      btnBoBan->setChecked(dir.boBan);
      chkDigit->setChecked(dir.digitPicks);
      bool mixedDisabled = isZh && dir.boBan;
      const char* hintSrc = "習慣手動切換中英時，可關閉「中英混打」";
      styleHint->setProperty("sourceText", QString::fromUtf8(hintSrc));
      styleHint->setProperty("translated", true);
      styleHint->setText(QString::fromUtf8(Interface::Tr(hintSrc)));
      styleHint->setVisible(!mixedDisabled);
      chkMixed->setEnabled(!mixedDisabled);
      chkMixed->setChecked(!mixedDisabled && dir.mixedInput);
    }
    switchCombo->setCurrentIndex(dir.switchKey);
    btnHoriz->setChecked(!dir.vertical);
    btnVert->setChecked(dir.vertical);
    updateHints();
    syncing = false;
  }

  // Keeps a changed direction to be saved on leaving the page, and shows what it implies.
  void changed() {
    dirty = true;
    syncUI();
  }

  void setGuard(const char* message) {
    guardLabel->setText(message);
    guardLabel->setVisible(*message);
  }

  void onLang(QPushButton* clicked) {
    if (syncing) return;
    if (!btnTrad->isChecked() && !btnSimp->isChecked() && !btnJa->isChecked()) {
      syncing = true;
      clicked->setChecked(true);
      syncing = false;
      setGuard(Interface::Tr("至少保留一種輸入語言"));
      return;
    }
    dir.traditional = btnTrad->isChecked();
    dir.simplified = btnSimp->isChecked();
    if (btnJa->isChecked() && !dir.hasJapanese()) dir.japanese = "羅馬字";
    if (!btnJa->isChecked()) dir.japanese = "關閉";
    setGuard("");
    changed();
  }

  void connectDirection() {
    for (int i = 0; i < 4; ++i) {
      QObject::connect(presetBtns[i], &QPushButton::clicked, [this, i] {
        if (syncing) return;
        ApplyWelcomePreset(dir, i);
        setGuard("");
        changed();
      });
    }
    QObject::connect(btnTrad, &QPushButton::clicked, [this] { onLang(btnTrad); });
    QObject::connect(btnSimp, &QPushButton::clicked, [this] { onLang(btnSimp); });
    QObject::connect(btnJa, &QPushButton::clicked, [this] { onLang(btnJa); });
    QObject::connect(jaMode, QOverload<int>::of(&QComboBox::currentIndexChanged), [this](int idx) {
      if (syncing || !dir.hasJapanese()) return;
      static const char* vals[] = {"羅馬字", "注音", "かな"};
      if (idx >= 0 && idx < 3) dir.japanese = vals[idx];
      changed();
    });
    QObject::connect(familyCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), [this](int fam) {
      if (syncing) return;
      dir.layout = LayoutsForFamily(fam).front();
      if (fam != 0) dir.boBan = false;
      changed();
    });
    QObject::connect(layoutCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), [this](int idx) {
      if (syncing || idx < 0) return;
      const auto& layouts = LayoutsForFamily(familyCombo->currentIndex());
      if (static_cast<size_t>(idx) < layouts.size()) dir.layout = layouts[idx];
      changed();
    });
    QObject::connect(btnSentence, &QPushButton::clicked, [this] { if (!syncing) { dir.boBan = false; changed(); } });
    QObject::connect(btnBoBan, &QPushButton::clicked, [this] { if (!syncing) { dir.boBan = true; changed(); } });
    QObject::connect(chkDigit, &QCheckBox::toggled, [this](bool on) { if (!syncing) { dir.digitPicks = on; changed(); } });
    QObject::connect(chkMixed, &QCheckBox::toggled, [this](bool on) { if (!syncing) { dir.mixedInput = on; changed(); } });
    QObject::connect(switchCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), [this](int idx) {
      if (!syncing && idx >= 0) { dir.switchKey = idx; changed(); }
    });
    QObject::connect(btnHoriz, &QPushButton::clicked, [this] { if (!syncing) { dir.vertical = false; changed(); } });
    QObject::connect(btnVert, &QPushButton::clicked, [this] { if (!syncing) { dir.vertical = true; changed(); } });
  }

  void flushConfig() {
    if (!dirty && !pendingWrite) return;
    bool allOk = true;
    for (const auto& [k, v] : WelcomeConfigUpdates(dir)) {
      if (!WriteConfig(controller, QString::fromStdString(k), QString::fromStdString(v))) allOk = false;
    }
    pendingWrite = !allOk;
    if (allOk) dirty = false;
  }

  void refresh() {
    if (pendingWrite) flushConfig();
    InputMethodGroup group = CurrentGroup(controller);
    bool isAdded = group.has(kInputMethod), tried = !text->toPlainText().isEmpty();
    QDBusReply<QString> current = controller.call("CurrentInputMethod");
    int now = WelcomeStep(isAdded, isAdded && current.isValid() && current.value() == kInputMethod, tried);
    added->setText(Interface::Tr(isAdded ? "已加入" : group.name.isEmpty() ? "Fcitx5 沒有執行" : "請重新啟動 Fcitx5"));
    added->setVisible(now > 0 || group.name.isEmpty() || addFailed);
    add->setVisible(now == 0 && !group.name.isEmpty() && !addFailed);
    if (now == step) return;
    step = now;
    for (int row = 0; row < 3; row++) {
      QColor color = step > row ? QColor(39, 174, 96) : step == row ? window.palette().color(QPalette::Highlight)
                                                                  : window.palette().color(QPalette::PlaceholderText);
      marks[row]->setText(QString("<span style=\"color:%1\">%2</span>").arg(color.name(), step > row ? "✓" : step == row ? "●" : "○"));
    }
    shortcut->setVisible(step <= 1);
    inUse->setVisible(step > 1);
    shortcut->setEnabled(step == 1);
    hints->setEnabled(step >= 1);
    text->setEnabled(step >= 1);
    done->setText(Interface::Tr(step >= 2 ? "完成" : "稍後再試"));
    done->setDefault(step >= 2);
    if (step == 2 && pages->currentIndex() == 1) text->setFocus();
  }

  void showEnablePage() {
    flushConfig();
    updateHints();
    pages->setCurrentIndex(1);
    crumbNum1->setText("✓");
    crumbNum1->setStyleSheet(kCrumbDone);
    crumbNum2->setStyleSheet(kCrumbActive);
    if (step == 2) text->setFocus();
  }

  void showDirectionPage() {
    pages->setCurrentIndex(0);
    crumbNum1->setText("1");
    crumbNum1->setStyleSheet(kCrumbActive);
    crumbNum2->setStyleSheet(kCrumbWaiting);
  }

  void connectEnable() {
    QObject::connect(add, &QPushButton::clicked, [this] {
      InputMethodGroup group = CurrentGroup(controller);
      if (!group.name.isEmpty()) {
        group.entries.append(GroupEntry{kInputMethod, ""});
        controller.call("SetInputMethodGroupInfo", group.name, group.layout, QVariant::fromValue(group.entries));
      }
      addFailed = !CurrentGroup(controller).has(kInputMethod);
      flushConfig();
      refresh();
    });
    QObject::connect(text, &QPlainTextEdit::textChanged, [this] { refresh(); });
  }

  QApplication& app;
  QDBusInterface& controller;
  QWidget window;
  WelcomeDirection dir;
  bool dirty = false;         // changed since it was saved
  bool pendingWrite = false;  // could not be saved; tried again by refresh
  bool syncing = false;       // syncUI is setting the controls
  int step = -1;
  bool addFailed = false;
  QStackedWidget* pages;
  QLabel *crumbNum1, *crumbNum2;
  QPushButton* presetBtns[4] = {};
  QPushButton *btnTrad, *btnSimp, *btnJa;
  QComboBox* jaMode;
  QLabel *methodLabel, *styleLabel, *styleHint;
  QWidget *methodRowWidget, *styleRowWidget;
  QComboBox *familyCombo, *layoutCombo;
  QPushButton *btnSentence, *btnBoBan;
  QCheckBox *chkDigit, *chkMixed;
  QComboBox* switchCombo;
  QPushButton *btnHoriz, *btnVert;
  QLabel* guardLabel;
  QLabel* marks[3];
  QPushButton *add, *done;
  QLabel *added, *inUse, *shortcut, *hints, *summaryLabel;
  QPlainTextEdit* text;
  QNetworkAccessManager network;
  QTimer poll;
};

}  // namespace

int Welcome(QApplication& app, QDBusInterface& controller) {
  qDBusRegisterMetaType<GroupEntry>();
  qDBusRegisterMetaType<QList<GroupEntry>>();
  WelcomeWindow window(app, controller);
  int code = app.exec();
  WelcomeState st = ReadWelcomeState();
  st.lastSeenVersion = PROJECTKEY_VERSION;
  WriteWelcomeState(st);
  return code;
}

namespace {

QHBoxLayout* WhatsNewHeader(const WhatsNewDigest& digest) {
  auto* header = new QHBoxLayout;
  header->addWidget(AppIcon());
  auto* titleCol = new QVBoxLayout;
  titleCol->setSpacing(3);
  auto* titleRow = new QHBoxLayout;
  auto* title = new QLabel(Interface::Tr("已更新至 Project Key"));
  QFont tf = title->font();
  tf.setPointSizeF(tf.pointSizeF() * 1.35);
  tf.setBold(true);
  title->setFont(tf);
  titleRow->addWidget(title);
  std::string badgeStr = digest.versionBadge.empty() ? ("v" + std::string(PROJECTKEY_VERSION)) : digest.versionBadge;
  auto* badge = new QLabel(QString::fromStdString(badgeStr));
  badge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  badge->setStyleSheet("padding: 2px 9px; border-radius: 9px; background: rgba(20,128,111,0.20); color: #2bc4ab; font-weight: 600;");
  titleRow->addWidget(badge);
  titleRow->addStretch();
  titleCol->addLayout(titleRow);
  std::string subStr;
  if (digest.releaseCount > 1) subStr = Interface::Format("涵蓋 %s 個版本更新", std::to_string(digest.releaseCount));
  else if (!digest.fromVersion.empty()) subStr = Interface::Format("從 %s 升級", digest.fromVersion);
  if (!digest.date.empty()) subStr += (subStr.empty() ? "" : " · ") + digest.date;
  if (!subStr.empty()) titleCol->addWidget(DimLabel(subStr.c_str()));
  header->addLayout(titleCol);
  return header;
}

QFrame* WhatsNewHighlights(const WhatsNewDigest& digest) {
  auto* hlFrame = new QFrame;
  StyleCard(hlFrame);
  auto* hlBox = new QVBoxLayout(hlFrame);
  hlBox->setContentsMargins(16, 14, 16, 14);
  hlBox->setSpacing(10);
  if (digest.highlights.empty()) {
    hlBox->addWidget(new QLabel(Interface::Tr("本次更新沒有可顯示的摘要。")));
  } else {
    for (size_t i = 0; i < digest.highlights.size(); ++i) {
      if (i > 0) {
        auto* sep = new QFrame;
        sep->setFrameShape(QFrame::HLine);
        sep->setStyleSheet("color: rgba(128,128,128,0.22);");
        hlBox->addWidget(sep);
      }
      const auto& h = digest.highlights[i];
      auto* itemTitle = new QLabel(QString::fromStdString(h.title));
      QFont bf = itemTitle->font();
      bf.setBold(true);
      itemTitle->setFont(bf);
      itemTitle->setWordWrap(true);
      hlBox->addWidget(itemTitle);
      if (!h.detail.empty()) {
        auto* detail = DimLabel(h.detail.c_str());
        detail->setWordWrap(true);
        hlBox->addWidget(detail);
      }
    }
  }
  return hlFrame;
}

// 查看完整修正與改進: every change, behind a toggle. The digest outlives the window.
void AddWhatsNewDetails(QWidget& window, QVBoxLayout* layout, const WhatsNewDigest& digest) {
  std::string countStr = digest.localItemCount < digest.totalItemCount
      ? Interface::Format("本機 %s 項 · 共 %s 項", std::to_string(digest.localItemCount), std::to_string(digest.totalItemCount))
      : Interface::Format("%s 項", std::to_string(digest.totalItemCount));
  auto* toggle = new QToolButton;
  toggle->setText(QString(" %1  ·  %2").arg(Interface::Tr("查看完整修正與改進"), QString::fromStdString(countStr)));
  toggle->setCheckable(true);
  toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  toggle->setArrowType(Qt::RightArrow);
  toggle->setStyleSheet("QToolButton { padding: 10px 14px; border-radius: 10px; border: 1px solid rgba(128,128,128,0.28); background: rgba(128,128,128,0.06); text-align: left; }");
  layout->addWidget(toggle);

  auto* drawer = new QWidget;
  drawer->setVisible(false);
  auto* dLayout = new QVBoxLayout(drawer);
  dLayout->setContentsMargins(0, 4, 0, 0);
  auto* bar = new QHBoxLayout;
  auto* btnLocal = new QPushButton(QString("%1 %2").arg(Interface::Tr("共通與本機")).arg(digest.localItemCount));
  auto* btnAll = new QPushButton(QString("%1 %2").arg(Interface::Tr("全部平台")).arg(digest.totalItemCount));
  btnLocal->setCheckable(true);
  btnAll->setCheckable(true);
  btnLocal->setChecked(true);
  auto* grp = new QButtonGroup(&window);
  grp->addButton(btnLocal, 0);
  grp->addButton(btnAll, 1);
  bar->addWidget(btnLocal);
  bar->addWidget(btnAll);
  bar->addStretch();
  if (!digest.url.empty() && digest.url.rfind("https://", 0) == 0) {
    auto* gh = new QLabel(QString("<a href=\"%1\">%2</a>").arg(QString::fromStdString(digest.url).toHtmlEscaped(), Interface::Tr("在 GitHub 查看完整發行說明")));
    gh->setOpenExternalLinks(true);
    bar->addWidget(gh);
  }
  dLayout->addLayout(bar);

  auto* scroll = new QScrollArea;
  scroll->setWidgetResizable(true);
  scroll->setMaximumHeight(220);
  auto* listHost = new QWidget;
  auto* listBox = new QVBoxLayout(listHost);
  listBox->setSpacing(6);
  scroll->setWidget(listHost);
  dLayout->addWidget(scroll);
  layout->addWidget(drawer);

  auto populate = [&digest, listBox](bool localOnly) {
    ClearLayout(listBox);
    for (const auto& sec : digest.sections) {
      std::vector<const WhatsNewEntry*> shown;
      for (const auto& item : sec.items) if (!localOnly || item.local) shown.push_back(&item);
      if (shown.empty()) continue;
      auto* sh = new QLabel(QString::fromStdString(sec.title));
      QFont bf = sh->font();
      bf.setBold(true);
      sh->setFont(bf);
      listBox->addWidget(sh);
      for (const auto* item : shown) {
        std::string line = "• " + item->title + (item->detail.empty() ? "" : ("：" + item->detail));
        auto* lbl = new QLabel(QString::fromStdString(line));
        lbl->setWordWrap(true);
        listBox->addWidget(lbl);
      }
    }
    listBox->addStretch();
  };
  populate(true);
  QObject::connect(btnLocal, &QPushButton::clicked, [populate] { populate(true); });
  QObject::connect(btnAll, &QPushButton::clicked, [populate] { populate(false); });
  QObject::connect(toggle, &QToolButton::toggled, [&window, toggle, drawer](bool open) {
    toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
    drawer->setVisible(open);
    window.adjustSize();
  });
}

}  // namespace

int WhatsNew(QApplication& app) {
  WelcomeState st = ReadWelcomeState();
  WhatsNewDigest digest = BuildWhatsNewDigest(LoadQtBundledChangelog(), st.lastSeenVersion, PROJECTKEY_VERSION, "Linux");

  QWidget window;
  auto* layout = NewOnboardingLayout(window);

  layout->addLayout(WhatsNewHeader(digest));

  if (!digest.summary.empty()) {
    auto* sum = new QLabel(QString::fromStdString(digest.summary));
    sum->setWordWrap(true);
    layout->addWidget(sum);
  }

  layout->addWidget(WhatsNewHighlights(digest));

  if (digest.totalItemCount > 0) AddWhatsNewDetails(window, layout, digest);

  layout->addSpacing(4);
  auto* footer = new QHBoxLayout;
  auto* chkAuto = new QCheckBox(Interface::Tr("更新後自動顯示"));
  chkAuto->setChecked(st.showWhatsNewOnUpdate);
  footer->addWidget(chkAuto);
  footer->addStretch();
  auto* settings = new QPushButton(Interface::Tr("偏好設定…"));
  settings->setFlat(true);
  footer->addWidget(settings);
  auto* ok = new QPushButton(Interface::Tr("知道了"));
  ok->setDefault(true);
  footer->addWidget(ok);
  layout->addLayout(footer);

  QObject::connect(settings, &QPushButton::clicked, [&app] { OpenSettings(app); });
  QObject::connect(ok, &QPushButton::clicked, &window, &QWidget::close);

  window.setFixedWidth(560);
  window.show();
  int code = app.exec();
  WelcomeState next = ReadWelcomeState();
  next.lastSeenVersion = PROJECTKEY_VERSION;
  next.showWhatsNewOnUpdate = chkAuto->isChecked();
  WriteWelcomeState(next);
  return code;
}
