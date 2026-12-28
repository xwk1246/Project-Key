// The Qt windows' downloads: 更新's check and update, 選字模型 and the speech models.
#include <QApplication>
#include <QProgressBar>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QPushButton>
#include <QMessageBox>
#include <QToolButton>
#include <QPointer>
#include <QProcess>
#include <QUrl>

#include <algorithm>
#include <memory>

#include "Qt.h"

namespace {

bool ParseQtManifest(const QByteArray& bytes, ReleaseManifest& out) {
  QJsonDocument doc = QJsonDocument::fromJson(bytes);
  auto text = [](const QJsonObject& object, const char* name) { return object.value(name).toString().toStdString(); };
  if (doc.isArray()) {
    for (const QJsonValue& v : doc.array()) {
      QJsonObject r = v.toObject();
      GitHubRelease release;
      release.draft = r.value("draft").toBool();
      release.prerelease = r.value("prerelease").toBool();
      release.tag = text(r, "tag_name");
      release.htmlUrl = text(r, "html_url");
      release.publishedAt = text(r, "published_at");
      release.body = text(r, "body");
      for (const QJsonValue& av : r.value("assets").toArray()) {
        QJsonObject a = av.toObject();
        if (a.value("name").toString() == "install.sh") {
          release.installShUrl = text(a, "browser_download_url");
          release.installShDigest = text(a, "digest");
        }
      }
      AddRelease(out, release);
    }
    return !out.latest.empty();
  }
  QJsonObject obj = doc.object();
  if (obj.isEmpty()) return false;
  out.latest = text(obj, "tag_name");
  if (out.latest.empty()) out.latest = text(obj, "latest");
  if (out.latest.starts_with('v')) out.latest.erase(0, 1);
  out.htmlUrl = text(obj, "html_url");
  for (const QJsonValue& av : obj.value("assets").toArray()) {
    QJsonObject a = av.toObject();
    if (a.value("name").toString() == "install.sh") {
      out.installShUrl = text(a, "browser_download_url");
      out.installShDigest = text(a, "digest");
    }
  }
  for (const QJsonValue& v : obj.value("releases").toArray()) {
    QJsonObject r = v.toObject();
    ChangelogRelease rel;
    rel.version = text(r, "version");
    rel.date = text(r, "date");
    rel.summary = text(r, "summary");
    rel.url = text(r, "url");
    for (const QJsonValue& sv : r.value("sections").toArray()) {
      QJsonObject so = sv.toObject();
      ChangelogSection sec;
      sec.title = text(so, "title");
      for (const QJsonValue& iv : so.value("items").toArray()) {
        std::string item = iv.toString().toStdString();
        if (!item.empty()) sec.items.push_back(std::move(item));
      }
      if (!sec.items.empty()) rel.sections.push_back(std::move(sec));
    }
    if (!rel.version.empty()) out.releases.push_back(std::move(rel));
  }
  return !out.latest.empty() || !out.releases.empty();
}

}  // namespace

std::vector<ChangelogRelease> LoadQtBundledChangelog() {
  std::filesystem::path path = BundledChangelogPath();
  if (path.empty()) return {};
  QFile file(QString::fromStdString(path.string()));
  if (!file.open(QIODevice::ReadOnly)) return {};
  ReleaseManifest manifest;
  ParseQtManifest(file.readAll(), manifest);
  return manifest.releases;
}

namespace {

QWidget* BuildQtReleaseBody(const ChangelogRelease& rel, bool indented = true) {
  auto* body = new QWidget;
  auto* box = new QVBoxLayout(body);
  box->setContentsMargins(indented ? 18 : 0, 4, indented ? 8 : 0, indented ? 8 : 0);
  box->setSpacing(4);
  for (const auto& sec : rel.sections) {
    if (!sec.title.empty()) {
      auto* h = new QLabel(QString::fromStdString(sec.title));
      QFont f = h->font();
      f.setBold(true);
      h->setFont(f);
      box->addWidget(h);
    }
    for (const std::string& item : sec.items) {
      auto* line = new QLabel(QString::fromStdString("• " + item));
      line->setWordWrap(true);
      box->addWidget(line);
    }
  }
  if (!rel.url.empty() && rel.url.rfind("https://", 0) == 0) {
    auto* link = new QLabel(QString("<a href=\"%1\">在 GitHub 查看完整發行說明</a>").arg(QString::fromStdString(rel.url).toHtmlEscaped()));
    link->setOpenExternalLinks(true);
    box->addWidget(link);
  }
  return body;
}

}  // namespace

void PopulateQtHistory(QtUpdateUI* ui, const std::vector<ChangelogRelease>& releases) {
  ClearLayout(ui->historyBox);
  for (const auto& rel : releases) {
    auto* card = new QFrame;
    card->setFrameShape(QFrame::StyledPanel);
    auto* v = new QVBoxLayout(card);
    v->setContentsMargins(8, 6, 8, 6);
    v->setSpacing(4);

    QString headerText = QString::fromStdString("v" + rel.version);
    if (rel.version == PROJECTKEY_VERSION) headerText += Interface::Tr("（目前版本）");
    if (!rel.date.empty()) headerText += QString::fromStdString(" · " + rel.date);
    auto* toggle = new QToolButton;
    toggle->setText(headerText);
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setArrowType(Qt::RightArrow);
    toggle->setCheckable(true);
    toggle->setAutoRaise(true);
    toggle->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    QFont tf = toggle->font();
    tf.setBold(true);
    toggle->setFont(tf);
    v->addWidget(toggle);

    if (!rel.summary.empty()) {
      auto* sum = new QLabel(QString::fromStdString(rel.summary));
      sum->setWordWrap(true);
      QPalette pal = sum->palette();
      pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
      sum->setPalette(pal);
      sum->setContentsMargins(20, 0, 0, 0);
      v->addWidget(sum);
    }

    QWidget* body = BuildQtReleaseBody(rel);
    body->setVisible(false);
    v->addWidget(body);

    QObject::connect(toggle, &QToolButton::toggled, body, [toggle, body](bool open) {
      toggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
      body->setVisible(open);
    });
    ui->historyBox->addWidget(card);
  }
}

namespace {

void RunQtUpdate(QtUpdateUI* ui, const std::string& command, const QString& note, const QString& updatedSettings) {
  if (ui->updating) return;
  if (command.empty()) {
    ui->title->setText(Interface::Tr("無法驗證更新來源"));
    ui->subtitle->setText(Interface::Tr("缺少有效的更新連結或 SHA-256 校驗碼，請至 GitHub 手動更新"));
    return;
  }
  ui->updating = true;
  ClearLayout(ui->actions);
  ClearLayout(ui->whatsNewBox);
  ui->title->setText(Interface::Tr("正在更新…"));
  ui->subtitle->setText(note);

  auto* bar = new QProgressBar;
  bar->setRange(0, 0);  // indeterminate pulse while install.sh / brew runs
  bar->setTextVisible(false);
  bar->setMaximumHeight(6);
  auto* logLine = new QLabel(Interface::Tr("準備開始更新…"));
  QPalette pal = logLine->palette();
  pal.setColor(QPalette::WindowText, pal.color(QPalette::PlaceholderText));
  logLine->setPalette(pal);
  QFont cf = logLine->font();
  cf.setPointSizeF(cf.pointSizeF() * 0.9);
  logLine->setFont(cf);
  ui->whatsNewBox->addWidget(bar);
  ui->whatsNewBox->addWidget(logLine);

  std::filesystem::path logPath = UpdateLogPath();
  std::error_code ec;
  std::filesystem::create_directories(logPath.parent_path(), ec);
  auto logFile = std::make_shared<std::ofstream>(logPath, std::ios::trunc);

  // Do not parent to the settings window so closing it never kills an active system upgrade mid-install.
  auto* update = new QProcess;
  update->setProcessChannelMode(QProcess::MergedChannels);
  QPointer<QLabel> guardTitle(ui->title);
  QPointer<QLabel> guardLog(logLine);
  QObject::connect(update, &QProcess::readyReadStandardOutput, update, [update, ui, guardTitle, guardLog, logFile] {
    while (update->canReadLine()) {
      QByteArray raw = update->readLine();
      if (logFile && logFile->is_open()) {
        logFile->write(raw.constData(), raw.size());
        logFile->flush();
      }
      std::string line = StripAnsiAndTrim(std::string_view(raw.constData(), static_cast<size_t>(raw.size())));
      if (!line.empty() && guardTitle && ui->updating) {
        if (line.rfind("==> ", 0) == 0) {
          std::string step = TrimSpaces(line.substr(4));
          if (!step.empty()) ui->subtitle->setText(QString::fromStdString(step));
        }
        if (guardLog) guardLog->setText(guardLog->fontMetrics().elidedText(QString::fromStdString(line), Qt::ElideRight, 420));
      }
    }
  });
  QObject::connect(update, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), update,
                   [update, ui, guardTitle, bar, guardLog, updatedSettings](int code, QProcess::ExitStatus status) {
    update->deleteLater();
    if (!guardTitle) {
      if (status == QProcess::NormalExit && code == 0) {
        QDBusInterface(kFcitx, "/controller", "org.fcitx.Fcitx.Controller1").call("Restart");
      }
      return;
    }
    ui->updating = false;
    if (status != QProcess::NormalExit || code != 0) {
      ClearLayout(ui->whatsNewBox);
      ui->title->setText(Interface::Tr("無法更新"));
      ui->subtitle->setText(Interface::Tr("詳細記錄在 ~/.cache/projectkey-update.log"));
      auto* retry = new QPushButton(Interface::Tr("重試"));
      QObject::connect(retry, &QPushButton::clicked, ui->title, [ui] { CheckForUpdateQt(ui); });
      ui->actions->addWidget(retry);
      return;
    }
    bar->setRange(0, 100);
    bar->setValue(100);
    if (guardLog) guardLog->setText(Interface::Tr("更新完成，正在重新啟動 Fcitx5…"));
    QDBusInterface(kFcitx, "/controller", "org.fcitx.Fcitx.Controller1").call("Restart");
    QString bin = updatedSettings.isEmpty() ? QString("projectkey-settings") : updatedSettings;
    if (!QProcess::startDetached(bin, {})) {
      ui->title->setText(Interface::Tr("已更新完成"));
      ui->subtitle->setText(Interface::Tr("請重新開啟設定視窗"));
      return;
    }
    QApplication::quit();
  });
  QObject::connect(update, &QProcess::errorOccurred, update, [update, ui, guardTitle](QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart) {
      update->deleteLater();
      if (!guardTitle) return;
      ui->updating = false;
      ClearLayout(ui->whatsNewBox);
      ui->title->setText(Interface::Tr("無法啟動更新"));
    }
  });
  update->start("/bin/sh", {"-c", QString::fromStdString(command)});
}

void ApplyQtUpdateResult(QtUpdateUI* ui, const ReleaseManifest& manifest, bool ok) {
  ui->checking = false;
  ClearLayout(ui->actions);
  ClearLayout(ui->whatsNewBox);
  if (!manifest.releases.empty()) PopulateQtHistory(ui, manifest.releases);
  if (!ok || manifest.latest.empty()) {
    ui->title->setText(Interface::Tr("無法檢查更新"));
    ui->subtitle->setText(Interface::Tr("無法連線至更新伺服器或達到查詢上限"));
    auto* retry = new QPushButton(Interface::Tr("重試"));
    QObject::connect(retry, &QPushButton::clicked, ui->title, [ui] { CheckForUpdateQt(ui); });
    ui->actions->addWidget(retry);
    auto* dl = new QPushButton(Interface::Tr("下載頁"));
    QObject::connect(dl, &QPushButton::clicked, ui->title, [] { QDesktopServices::openUrl(QUrl(kReleasesPage)); });
    ui->actions->addWidget(dl);
    return;
  }
  if (IsNewerThanInstalled(manifest.latest)) {
    std::filesystem::path brew = HomebrewPrefix();
    QString latest = QString::fromStdString(manifest.latest);
    ui->title->setText(Interface::Tr("有新版本可更新 v") + latest);
    ui->subtitle->setText(QString(Interface::Tr("目前版本 v")).append("%1 · %2").arg(PROJECTKEY_VERSION, Interface::Tr(brew.empty() ? "透過 install.sh（pkexec）升級" : "由 Homebrew 管理")));
    ui->installShUrl = manifest.installShUrl;
    ui->installShDigest = manifest.installShDigest;
    auto* btn = new QPushButton(Interface::Tr("更新到 ") + latest);
    QObject::connect(btn, &QPushButton::clicked, ui->title, [ui] {
      std::filesystem::path brew = HomebrewPrefix();
      if (!brew.empty()) {
        RunQtUpdate(ui, UpdateCommand(brew), Interface::Tr("Homebrew 從原始碼建置，約需幾分鐘…"), QString::fromStdString(UpdatedSettings(brew)));
      } else {
        RunQtUpdate(ui, ScriptUpdateCommand(ui->installShUrl, ui->installShDigest),
                    Interface::Tr("正在透過 install.sh 更新（可能需要輸入系統密碼）…"), "");
      }
    });
    ui->actions->addWidget(btn);
    if (brew.empty()) {
      auto* copy = new QPushButton(Interface::Tr("複製指令"));
      QObject::connect(copy, &QPushButton::clicked, copy, [copy] {
        QGuiApplication::clipboard()->setText(kInstallCommand);
        copy->setText(Interface::Tr("已複製"));
      });
      ui->actions->addWidget(copy);
    }
    for (const auto& rel : manifest.releases) {
      if (rel.version == manifest.latest) {
        auto* hdr = new QLabel(QString::fromStdString("v" + rel.version + " " + Interface::Tr("新版有什麼")));
        QFont f = hdr->font();
        f.setBold(true);
        hdr->setFont(f);
        ui->whatsNewBox->addWidget(hdr);
        ui->whatsNewBox->addWidget(BuildQtReleaseBody(rel, false));
        break;
      }
    }
  } else {
    ui->title->setText(QString(Interface::Tr("已是最新版本 v")).append("%1").arg(PROJECTKEY_VERSION));
    ui->subtitle->setText(Interface::Tr("目前沒有可用的更新"));
    auto* check = new QPushButton(Interface::Tr("檢查更新"));
    QObject::connect(check, &QPushButton::clicked, ui->title, [ui] { CheckForUpdateQt(ui); });
    ui->actions->addWidget(check);
  }
}

void FetchQtUpdate(QtUpdateUI* ui, const char* url, bool fallbackToGitHub) {
  QNetworkRequest request{QUrl(url)};
  request.setHeader(QNetworkRequest::UserAgentHeader, "ProjectKey");
  QNetworkReply* reply = ui->network->get(request);
  QObject::connect(reply, &QNetworkReply::finished, ui->title, [reply, ui, fallbackToGitHub] {
    reply->deleteLater();
    ReleaseManifest manifest;
    bool ok = reply->error() == QNetworkReply::NoError && ParseQtManifest(reply->readAll(), manifest) && !manifest.latest.empty();
    if (!ok && fallbackToGitHub) {
      FetchQtUpdate(ui, kReleases, false);
      return;
    }
    ApplyQtUpdateResult(ui, manifest, ok);
  });
}

}  // namespace

void CheckForUpdateQt(QtUpdateUI* ui) {
#ifdef PROJECTKEY_OFFLINE
  ui->title->setText(QString(Interface::Tr("目前版本 v")).append("%1").arg(PROJECTKEY_VERSION));
  ui->subtitle->setText("離線版：不會連線檢查更新");
  return;
#endif
  if (ui->checking || ui->updating) return;
  ui->checking = true;
  ClearLayout(ui->actions);
  ClearLayout(ui->whatsNewBox);
  ui->title->setText(Interface::Tr("正在檢查更新…"));
  ui->subtitle->setText(QString(Interface::Tr("目前版本 v")).append("%1").arg(PROJECTKEY_VERSION));
  FetchQtUpdate(ui, kAllReleases, true);
}

namespace {

void ModelsFailure(QNetworkAccessManager& network, QLabel* label, const AddOn* addOn, std::function<void(bool)> showRemove, bool checking) {
  if (!addOn) return label->setText(Interface::Tr("無法下載"));
  QString message = checking ? QString::fromStdString(Interface::Label(InstalledAddOnText(*addOn))) + "<br>" + Interface::Tr("檢查失敗")
                             : QString(Interface::Tr("下載失敗"));
  message += QString(" <a href=\"#\">%1</a>").arg(Interface::Tr("重試"));
  label->setText(message.replace("\n", "<br>"));
  QObject::connect(label, &QLabel::linkActivated, label, [&network, label, addOn, showRemove] {
    auto callback = showRemove;
    QObject::disconnect(label, &QLabel::linkActivated, nullptr, nullptr);
    label->setText(Interface::Tr("檢查中…"));
    CheckForModels(network, label, addOn, callback, false);
  });
}

// A models or, on an add-on's row (Rows.h), add-on download in progress, one file after another;
// it lives as long as the label. the row controls removal.
struct ModelsDownload : QObject {
  ModelsDownload(QNetworkAccessManager& network, QLabel* label, NewerModels models, ModelsStage stage, const AddOn* addOn,
                 std::function<void(bool)> showRemove)
      : QObject(label), network(network), label(label), models(std::move(models)), stage(std::move(stage)), addOn(addOn),
        showRemove(std::move(showRemove)) {}

  void fail() {
    stage.abandon();
    if (showRemove && addOn) showRemove(CanRemoveAddOn(*addOn));
    ModelsFailure(network, label, addOn, showRemove, false);
    deleteLater();
  }

  void next() {
    if (index == models.files.size()) {
      if (!stage.finish()) return fail();
      QDBusInterface(kFcitx, "/projectkey", "org.projectkey.Engine").call("ReloadModels");
      label->setText(QString::fromStdString(addOn ? Interface::Label(InstalledAddOnText(*addOn)) : Interface::Label(InstalledModelsText())));
      if (showRemove) showRemove(true);
      deleteLater();
      return;
    }
    ModelsFile file = models.files[index];
    auto* out = new QFile(QString::fromStdString((stage.path / file.name).string()), this);
    if (!out->open(QIODevice::WriteOnly)) return fail();
    auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    QNetworkRequest request{QUrl(QString::fromStdString(file.url))};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, "ProjectKey");
    QNetworkReply* reply = network.get(request);
    auto save = [reply, out, hash] {
      QByteArray data = reply->readAll();
      if (out->write(data) != data.size()) {
        reply->abort();
        return;
      }
      hash->addData(data);
    };
    QObject::connect(reply, &QNetworkReply::readyRead, this, save);
    QObject::connect(reply, &QNetworkReply::downloadProgress, this, [this](qint64 received, qint64) {
      label->setText(QString(Interface::Tr("下載中 ")).append("%1%").arg((done + received) * 100 / std::max(1LL, models.bytes())));
    });
    QObject::connect(reply, &QNetworkReply::finished, this, [this, reply, out, hash, save, file] {
      reply->deleteLater();
      save();
      bool written = out->error() == QFileDevice::NoError && out->flush() && out->size() == file.size;
      out->close();
      if (reply->error() != QNetworkReply::NoError || !written || "sha256:" + hash->result().toHex().toStdString() != file.digest) {
        return fail();
      }
      if (addOn && std::string_view(addOn->folder) == ProjectKey::OcrModel::kFolder &&
          file.name == ProjectKey::OcrModel::kRunnerName) {
        if (::chmod((stage.path / file.name).c_str(), 0700) != 0) return fail();
      }
      done += file.size;
      index++;
      next();
    });
  }

  QNetworkAccessManager& network;
  QLabel* label;
  NewerModels models;
  ModelsStage stage;
  const AddOn* addOn;  // null for the 選字模型
  std::function<void(bool)> showRemove;
  size_t index = 0;
  long long done = 0;
};

}  // namespace

// Offers the newest models release, or with addOn that add-on's (Rows.h), as a link that
// downloads it, or with automatic downloads it at once; hide removal while writing.
void CheckForModels(QNetworkAccessManager& network, QLabel* label, const AddOn* addOn, std::function<void(bool)> showRemove,
                    bool automatic) {
#ifdef PROJECTKEY_OFFLINE
  return;
#endif
  auto* reply = network.findChild<QNetworkReply*>("projectkey-releases");
  if (!reply || reply->isFinished()) {
    QNetworkRequest request{QUrl(kAllReleases)};
    request.setHeader(QNetworkRequest::UserAgentHeader, "ProjectKey");
    reply = network.get(request);
    reply->setObjectName("projectkey-releases");
    QObject::connect(reply, &QNetworkReply::finished, reply, &QObject::deleteLater);
  }
  QObject::connect(reply, &QNetworkReply::finished, label, [&network, reply, label, addOn, showRemove, automatic] {
    // Leave the response available to the other rows sharing this request.
    std::vector<ModelsRelease> releases;
    QJsonDocument doc = QJsonDocument::fromJson(reply->peek(reply->bytesAvailable()));
    bool fetched = reply->error() == QNetworkReply::NoError && doc.isArray();
    for (const QJsonValue& value : doc.array()) {
      QJsonObject release = value.toObject();
      ModelsRelease parsed{release.value("tag_name").toString().toStdString(), release.value("draft").toBool(), {}};
      for (const QJsonValue& asset : release.value("assets").toArray()) {
        QJsonObject file = asset.toObject();
        if (!file.value("digest").isString()) continue;
        parsed.files.push_back({file.value("name").toString().toStdString(), file.value("digest").toString().toStdString(),
                                file.value("browser_download_url").toString().toStdString(),
                                static_cast<long long>(file.value("size").toDouble())});
      }
      releases.push_back(std::move(parsed));
    }
    NewerModels newer = addOn ? FindNewerAddOn(releases, *addOn) : FindNewerModels(releases);
    if (newer.date.empty()) {
      if (addOn && AddOnVersion(*addOn).empty()) {
        if (fetched) label->setText(Interface::Tr("尚未發布"));
        else ModelsFailure(network, label, addOn, showRemove, true);
      } else if (addOn) {
        label->setText(QString::fromStdString(Interface::Label(InstalledAddOnText(*addOn))));
      }
      return;
    }
    auto start = [&network, label, newer, addOn, showRemove] {
      auto stage = StartModels(newer.date, addOn ? addOn->downloaded() : DownloadedModels());
      if (!stage.lock) return ModelsFailure(network, label, addOn, showRemove, false);
      if (showRemove) showRemove(false);
      label->setText(Interface::Tr("下載中 0%"));
      (new ModelsDownload(network, label, newer, std::move(stage), addOn, showRemove))->next();
    };
    if (automatic) return start();
    label->setText(QString("<a href=\"#\">%1 %2（%3 MB）</a>").arg(QString::fromStdString(Interface::Label(DownloadAction(addOn))), QString::fromStdString(newer.date)).arg(newer.bytes() / 1000000));
    QObject::connect(label, &QLabel::linkActivated, label, [label, start] {
      QObject::disconnect(label, &QLabel::linkActivated, nullptr, nullptr);
      start();
    });
  });
}

// 進階模型、語音模型或 OCR 模型: its version or a link that downloads a newer one, and 移除 once one is downloaded;
// changed() after a download or removal, as some rows show only with both speech models (ShowRow).
QWidget* AddOnRow(QNetworkAccessManager& network, const AddOn& addOn, std::function<void()> changed) {
  auto* advanced = new QWidget;
  auto* advancedLayout = new QHBoxLayout(advanced);
  advancedLayout->setContentsMargins(0, 0, 0, 0);
  auto* advancedText = new QLabel(QString::fromStdString(Interface::Label(InstalledAddOnText(addOn))));
  auto* remove = new QPushButton("移除");
  remove->setVisible(CanRemoveAddOn(addOn));
  advancedLayout->addWidget(advancedText);
  advancedLayout->addWidget(remove);
  advancedLayout->addStretch();
  auto offerAdvanced = [&network, &addOn, advancedText, remove, changed] {
    QObject::disconnect(advancedText, &QLabel::linkActivated, nullptr, nullptr);  // an offer from before a removal
    CheckForModels(network, advancedText, &addOn, [remove, changed](bool visible) {
      remove->setVisible(visible);
      changed();
    });
  };
  offerAdvanced();
  QObject::connect(remove, &QPushButton::clicked, [&addOn, remove, advancedText, offerAdvanced, changed] {
    QMessageBox question(QMessageBox::Question, remove->window()->windowTitle(), Interface::Tr(addOn.removeTitle), QMessageBox::NoButton, remove->window());
    question.setInformativeText(Interface::Tr(addOn.removeBody));
    QPushButton* removeButton = question.addButton(Interface::Tr("移除"), QMessageBox::DestructiveRole);
    question.setDefaultButton(question.addButton(Interface::Tr("取消"), QMessageBox::RejectRole));
    question.exec();
    if (question.clickedButton() != removeButton) return;
    bool removed = RemoveAddOn(addOn);
    QDBusInterface(kFcitx, "/projectkey", "org.projectkey.Engine").call("ReloadModels");
    if (!removed) return advancedText->setText(Interface::Tr("無法移除"));
    remove->setVisible(false);
    advancedText->setText(QString::fromStdString(Interface::Label(InstalledAddOnText(addOn))));
    changed();
    offerAdvanced();
  });
  return advanced;
}
