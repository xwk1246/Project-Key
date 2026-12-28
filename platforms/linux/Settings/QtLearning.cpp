#include <QIcon>
#include <QLineEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabBar>
#include <QDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QToolButton>

#include <memory>

#include "model/LearningRecords.h"
#include "Qt.h"

namespace {

// 學習紀錄: what the addon learned, listed from its files and deleted from them
// (core/engine/model/LearningRecords.h); the addon reads a changed file again on its own.
namespace LearningRecords = ProjectKey::LearningRecords;

// Of the most typed, only so many are listed; the search finds the rest.
constexpr size_t kTypedListed = 200;

QString ReadingText(const std::string& reading) { return QString::fromStdString(reading).replace('-', ' '); }

bool Matches(const LearningRecords::Choice& choice, const QString& query) {
  return QString::fromStdString(choice.word).contains(query) || ReadingText(choice.reading).contains(query);
}
bool Matches(const LearningRecords::Typed& typed, const QString& query) { return QString::fromStdString(typed.text).contains(query); }

QString TrArg(const char* source, size_t number) { return QString::fromUtf8(Interface::Tr(source)).replace("%s", QString::number(number)); }

}  // namespace

void ShowLearningRecords(QWidget* parent) {
  // Without a parent, so TranslateWindow, which walks the settings window, never takes a learned word for a message.
  auto* dialog = new QDialog;
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  dialog->setWindowModality(Qt::ApplicationModal);
  dialog->setWindowTitle(Interface::Tr("學習紀錄"));
  dialog->resize(520, 600);
  if (parent) dialog->move(parent->window()->geometry().center() - QPoint(260, 300));

  struct State {
    std::filesystem::path folder = UserData();
    std::vector<LearningRecords::Choice> choices = LearningRecords::Choices(folder);
    std::vector<LearningRecords::Typed> typed = LearningRecords::TypedText(folder);
    void reload() {
      choices = LearningRecords::Choices(folder);
      typed = LearningRecords::TypedText(folder);
    }
  };
  ProjectKey::LearningFile::lastFailure = nullptr;
  auto state = std::make_shared<State>();
  if (auto reason = ProjectKey::LearningFile::lastFailure) {
    QMessageBox::warning(parent, Interface::Tr("學習紀錄"), Interface::Tr(reason));
    delete dialog;
    return;
  }

  auto* tabs = new QTabBar;
  tabs->addTab(Interface::Tr("選字紀錄"));
  tabs->addTab(Interface::Tr("常用字串"));
  tabs->setExpanding(false);
  auto* search = new QLineEdit;
  search->setPlaceholderText(Interface::Tr("搜尋"));
  search->setClearButtonEnabled(true);
  auto* list = new QListWidget;
  list->setSelectionMode(QAbstractItemView::NoSelection);
  auto* empty = DimLabel(Interface::Tr("沒有紀錄"));
  empty->setAlignment(Qt::AlignCenter);
  auto* pages = new QStackedWidget;
  pages->addWidget(list);
  pages->addWidget(empty);
  auto* deleteMatches = new QPushButton(Interface::Tr("刪除符合項目…"));
  auto* clear = new QPushButton(Interface::Tr("全部清除…"));
  auto* actions = new QHBoxLayout;
  actions->addWidget(deleteMatches);
  actions->addStretch();
  actions->addWidget(clear);
  auto* layout = new QVBoxLayout(dialog);
  layout->addWidget(tabs);
  layout->addWidget(search);
  layout->addWidget(pages, 1);
  layout->addLayout(actions);

  auto failed = [dialog] { QMessageBox::warning(dialog, Interface::Tr("學習紀錄"), Interface::Tr("無法刪除")); };
  auto showEmpty = [list, pages] { pages->setCurrentIndex(list->count() ? 0 : 1); };
  auto addRow = [list, showEmpty](const QString& title, const QString& subtitle, const char* tag, std::function<bool()> forget) {
    auto* row = new QWidget;
    auto* line = new QHBoxLayout(row);
    auto* text = new QVBoxLayout;
    auto* word = new QLabel(title);
    word->setTextFormat(Qt::PlainText);  // what was typed, not markup
    text->addWidget(word);
    text->addWidget(DimLabel(subtitle));
    line->addLayout(text, 1);
    if (tag) line->addWidget(DimLabel(Interface::Tr(tag)));
    auto* remove = new QToolButton;
    QIcon trash = QIcon::fromTheme("edit-delete");
    if (trash.isNull()) remove->setText(Interface::Tr("刪除"));  // a theme without it
    else remove->setIcon(trash);
    remove->setAutoRaise(true);
    remove->setToolTip(Interface::Tr("刪除"));
    remove->setAccessibleName(Interface::Tr("刪除"));
    line->addWidget(remove);
    auto* item = new QListWidgetItem(list);
    item->setSizeHint(row->sizeHint());
    list->setItemWidget(item, row);
    // Only the row goes, so the list keeps its scroll position.
    QObject::connect(remove, &QToolButton::clicked, list, [list, item, forget, showEmpty] {
      if (!forget()) return;
      delete list->takeItem(list->row(item));
      showEmpty();
    });
  };
  auto fill = [=] {
    QString query = search->text();
    list->clear();
    size_t matches = 0;
    if (tabs->currentIndex() == 0) {
      for (const auto& choice : state->choices) {
        if (!Matches(choice, query)) continue;
        matches++;
        addRow(QString::fromStdString(choice.word), ReadingText(choice.reading), choice.newWord ? "新詞" : nullptr, [=] {
          if (!LearningRecords::ForgetChoices(state->folder, {choice})) {
            failed();
            return false;
          }
          state->reload();
          return true;
        });
      }
    } else {
      for (const auto& typed : state->typed) {
        if (!Matches(typed, query) || matches++ >= kTypedListed) continue;
        addRow(QString::fromStdString(typed.text), TrArg("%s 次", typed.count), typed.start ? "句首" : typed.end ? "句尾" : nullptr, [=] {
          if (!LearningRecords::ForgetTyped(state->folder, {typed.triple})) {
            failed();
            return false;
          }
          state->reload();
          return true;
        });
      }
    }
    showEmpty();
    deleteMatches->setEnabled(!query.isEmpty() && matches > 0);
  };
  QObject::connect(search, &QLineEdit::textChanged, dialog, fill);
  QObject::connect(tabs, &QTabBar::currentChanged, dialog, fill);

  QObject::connect(deleteMatches, &QPushButton::clicked, dialog, [=] {
    QString query = search->text();
    std::vector<LearningRecords::Choice> choices;
    std::vector<std::string> triples;
    if (tabs->currentIndex() == 0) {
      std::copy_if(state->choices.begin(), state->choices.end(), std::back_inserter(choices), [&](const auto& c) { return Matches(c, query); });
    } else {
      for (const auto& typed : state->typed) {
        if (Matches(typed, query)) triples.push_back(typed.triple);
      }
    }
    QMessageBox question(QMessageBox::Warning, Interface::Tr("學習紀錄"), TrArg("刪除 %s 筆項目？", choices.size() + triples.size()),
                         QMessageBox::NoButton, dialog);
    question.setInformativeText(Interface::Tr("此操作無法復原。"));
    QPushButton* remove = question.addButton(Interface::Tr("刪除"), QMessageBox::DestructiveRole);
    question.setDefaultButton(question.addButton(Interface::Tr("取消"), QMessageBox::RejectRole));
    question.exec();
    if (question.clickedButton() != remove) return;
    bool forgotten = choices.empty() ? LearningRecords::ForgetTyped(state->folder, triples) : LearningRecords::ForgetChoices(state->folder, choices);
    if (!forgotten) failed();
    state->reload();
    fill();
  });
  QObject::connect(clear, &QPushButton::clicked, dialog, [=] {
    QMessageBox question(QMessageBox::Warning, Interface::Tr("學習紀錄"), Interface::Tr("清除所有學習紀錄？"), QMessageBox::NoButton, dialog);
    question.setInformativeText(Interface::Tr("此操作無法復原。"));
    QPushButton* confirm = question.addButton(Interface::Tr("清除"), QMessageBox::DestructiveRole);
    question.setDefaultButton(question.addButton(Interface::Tr("取消"), QMessageBox::RejectRole));
    question.exec();
    if (question.clickedButton() != confirm) return;
    if (!LearningRecords::Clear(state->folder)) failed();
    state->reload();
    fill();
  });
  fill();
  dialog->show();
}
