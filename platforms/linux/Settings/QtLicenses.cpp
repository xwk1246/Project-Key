// 關於's 授權, and a page for each item of it, from the bundled licenses.json (tools/licenses.py), over the
// settings pages in the window's stack.
#include <QClipboard>
#include <QCommandLinkButton>
#include <QFile>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QScrollArea>
#include <QStackedWidget>
#include <QToolButton>

#include "Qt.h"

namespace {

// Empty when it cannot be read.
const QJsonObject& Licenses() {
  static const QJsonObject licenses = [] {
    QFile file(PROJECTKEY_DATA_DIR "/licenses.json");
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
  }();
  return licenses;
}

QString Tr(const QString& source) { return Interface::Tr(source.toUtf8().constData()); }

QLabel* Wrapped(QLabel* label) {
  label->setWordWrap(true);
  label->setOpenExternalLinks(true);
  label->setTextInteractionFlags(Qt::TextBrowserInteraction);
  return label;
}

QLabel* PlainLabel(const QString& text) {
  auto* label = Wrapped(new QLabel);
  label->setTextFormat(Qt::PlainText);
  label->setText(text);
  return label;
}

QLabel* BoldLabel(const QString& text, double scale = 1) {
  auto* label = PlainLabel(text);
  QFont font = label->font();
  font.setBold(true);
  font.setPointSizeF(font.pointSizeF() * scale);
  label->setFont(font);
  return label;
}

QLabel* Heading(const QString& text) {
  auto* heading = BoldLabel(Tr(text));
  heading->setContentsMargins(0, heading->fontMetrics().height(), 0, 0);
  return heading;
}

// {"text"} runs, with a "url" for a link or "bold".
QString Html(const QJsonArray& runs) {
  QString html;
  for (const QJsonValue& value : runs) {
    QJsonObject run = value.toObject();
    QString text = run["text"].toString().toHtmlEscaped(), url = run["url"].toString().toHtmlEscaped();
    html += !url.isEmpty() ? QString("<a href=\"%1\">%2</a>").arg(url, text) : run["bold"].toBool() ? "<b>" + text + "</b>" : text;
  }
  return html;
}

QLabel* RunsLabel(QLabel* label, const QJsonArray& runs) {
  label->setTextFormat(Qt::RichText);
  label->setText(Html(runs));
  return Wrapped(label);
}

// Over the page shown now, under its title and a button back to that page. Its column takes the content.
QVBoxLayout* Push(QStackedWidget* stack, const QString& title) {
  QWidget* from = stack->currentWidget();
  auto* scroll = new QScrollArea;
  scroll->setFrameShape(QFrame::NoFrame);
  scroll->setWidgetResizable(true);
  scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto* content = new QWidget;
  auto* column = new QVBoxLayout(content);
  column->setAlignment(Qt::AlignTop);
  auto* back = new QPushButton(QIcon::fromTheme("go-previous"), Interface::Tr("返回"));
  QObject::connect(back, &QPushButton::clicked, scroll, [stack, from] { stack->setCurrentWidget(from); });
  auto* line = new QHBoxLayout;
  line->addWidget(back);
  line->addSpacing(6);
  line->addWidget(BoldLabel(title, 1.3), 1);
  column->addLayout(line);
  scroll->setWidget(content);
  stack->addWidget(scroll);
  // Gone once a page under it shows: back, or another chosen in the sidebar.
  QObject::connect(stack, &QStackedWidget::currentChanged, scroll, [stack, scroll](int index) {
    if (index < stack->indexOf(scroll)) scroll->deleteLater();
  });
  // Once filled.
  QMetaObject::invokeMethod(scroll, [stack, scroll, back] {
    stack->setCurrentWidget(scroll);
    back->setFocus();
  }, Qt::QueuedConnection);
  return column;
}

// A license's text, as the file has it line for line.
QWidget* LicenseText(const QString& title, const QString& text, bool open) {
  auto* card = new QFrame;
  card->setFrameShape(QFrame::StyledPanel);
  auto* column = new QVBoxLayout(card);
  column->setContentsMargins(8, 6, 8, 6);
  auto* line = new QHBoxLayout;
  auto* toggle = new QToolButton;
  toggle->setText(title);
  toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  toggle->setCheckable(true);
  toggle->setAutoRaise(true);
  toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
  line->addWidget(toggle, 1);
  auto* copy = new QPushButton(Interface::Tr("複製"));
  copy->setAccessibleDescription(title);
  QObject::connect(copy, &QPushButton::clicked, copy, [copy, text] {
    QGuiApplication::clipboard()->setText(text);
    copy->setText(Interface::Tr("已複製"));
  });
  line->addWidget(copy);
  column->addLayout(line);
  auto* legal = PlainLabel(text);
  QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
  font.setPointSizeF(font.pointSizeF() * 0.9);
  legal->setFont(font);
  legal->setContentsMargins(4, 0, 4, 4);
  column->addWidget(legal);
  auto show = [toggle, legal, copy](bool on) {
    toggle->setArrowType(on ? Qt::DownArrow : Qt::RightArrow);
    legal->setVisible(on);
    copy->setVisible(on);
  };
  QObject::connect(toggle, &QToolButton::toggled, legal, show);
  toggle->setChecked(open);
  show(open);
  return card;
}

void OpenLicense(QStackedWidget* stack, const QJsonObject& item) {
  QVBoxLayout* page = Push(stack, item["name"].toString());
  page->addWidget(DimLabel(Tr(item["use"].toString())));
  auto* facts = new QFormLayout;
  facts->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  for (const QJsonValue& value : item["facts"].toArray()) {
    QJsonObject fact = value.toObject();
    facts->addRow(Tr(fact["label"].toString()) + "：", RunsLabel(new QLabel, fact["value"].toArray()));
  }
  page->addLayout(facts);
  QJsonArray texts = item["texts"].toArray(), notes = item["notes"].toArray(), records = item["records"].toArray();
  if (!texts.isEmpty()) page->addWidget(Heading("授權條文"));
  for (const QJsonValue& value : texts) {
    QJsonObject text = value.toObject();
    page->addWidget(LicenseText(text["title"].toString(), Licenses()["texts"].toObject()[text["id"].toString()].toString(), text["open"].toBool()));
  }
  if (!notes.isEmpty()) page->addWidget(Heading("說明"));
  for (const QJsonValue& value : notes) {
    QJsonObject note = value.toObject();
    auto* line = new QHBoxLayout;
    if (note["bullet"].toBool()) line->addWidget(new QLabel("•"), 0, Qt::AlignTop);
    line->addWidget(RunsLabel(new QLabel, note["value"].toArray()), 1);
    page->addLayout(line);
  }
  if (!records.isEmpty()) page->addWidget(Heading(texts.isEmpty() ? "項目" : "來源"));
  QString group;
  for (const QJsonValue& value : records) {
    QJsonObject record = value.toObject();
    if (QString next = record["group"].toString(); next != group) page->addWidget(DimLabel(group = next));
    auto* lines = new QVBoxLayout;
    lines->setSpacing(2);
    lines->setContentsMargins(0, 0, 0, 8);
    lines->addWidget(BoldLabel(record["name"].toString()));
    for (const QJsonValue& line : record["lines"].toArray()) lines->addWidget(RunsLabel(DimLabel(QString()), line.toArray()));
    page->addLayout(lines);
  }
}

}  // namespace

void OpenLicenses(QStackedWidget* stack) {
  QVBoxLayout* page = Push(stack, Interface::Tr("授權"));
  const QJsonObject& licenses = Licenses();
  auto* source = new QLabel(QString("<a href=\"%1\">%2</a>").arg(kNoticesUrl, Interface::Tr("在 GitHub 查看原始檔案")));
  source->setOpenExternalLinks(true);
  if (licenses.isEmpty()) {
    page->addWidget(Heading("無法讀取授權內容"));
    page->addWidget(DimLabel(Interface::Tr("檔案可能已損壞，請重新安裝 Project Key")));
    page->addWidget(source);
    return;
  }
  for (const QJsonValue& groupValue : licenses["groups"].toArray()) {
    QJsonObject group = groupValue.toObject();
    if (QString title = group["title"].toString(); !title.isEmpty()) page->addWidget(Heading(title));
    for (const QJsonValue& value : group["items"].toArray()) {
      QJsonObject item = value.toObject();
      QString license = item["license"].toString();
      auto* row = new QCommandLinkButton(item["name"].toString(), Tr(item["use"].toString()) + (license.isEmpty() ? "" : " · " + license));
      QObject::connect(row, &QPushButton::clicked, row, [stack, item] { OpenLicense(stack, item); });
      page->addWidget(row);
    }
  }
  auto* trademarks = Wrapped(DimLabel(licenses["trademarks"].toString()));
  trademarks->setContentsMargins(0, trademarks->fontMetrics().height(), 0, 0);
  page->addWidget(trademarks);
  page->addWidget(source);
}
