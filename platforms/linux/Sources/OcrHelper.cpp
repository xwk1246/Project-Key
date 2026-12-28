// On-demand Shottr-style screen OCR helper for Linux (projectkey-ocr).
// Runs out-of-process so Fcitx5 never holds OCR/UI memory. Captures the screen via X11
// (QScreen::grabWindow) or Wayland xdg-desktop-portal (immediately unlinking any portal temp file),
// shows a crosshair selection overlay, recognizes via the optional local OCR model (OcrProtocol.h)
// or native system tools (tesseract + zbarimg), copies/inserts the result, and shows a floating
// non-activating Toast with one-click line-break toggling and safe QR URL opening.
#include <gio/gio.h>
#include <cerrno>
#include <signal.h>
#include <unistd.h>

#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QCoreApplication>
#include <QCursor>
#include <QDesktopServices>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QImage>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QProcess>
#include <QPushButton>
#include <QScreen>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "common/InterfaceMessages.h"
#include "common/PanelMetrics.h"
#include "common/Settings.h"
#include "ocr/OcrModel.h"
#include "ocr/OcrPostProcess.h"
#include "ocr/OcrProtocol.h"
#include "ocr/OcrState.h"
#include "ocr/QrDecoder.h"

using namespace ProjectKey;
using namespace ProjectKey::Ocr;

namespace {

std::filesystem::path UserDataDir() {
  if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data) return std::filesystem::path(data) / "projectkey";
  if (const char* home = std::getenv("HOME"); home && *home) return std::filesystem::path(home) / ".local/share/projectkey";
  return {};
}

int ReadInterfaceLanguage() {
  std::filesystem::path cfg;
  if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) cfg = std::filesystem::path(xdg) / "projectkey/interface-language";
  else if (const char* home = std::getenv("HOME"); home && *home) cfg = std::filesystem::path(home) / ".config/projectkey/interface-language";
  int choice = 0;
  if (!cfg.empty()) {
    std::ifstream in(cfg);
    in >> choice;
  }
  if (choice > 0 && choice <= 4) return choice - 1;
  for (const char* key : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    const char* env = std::getenv(key);
    if (!env || !*env) continue;
    std::string_view locale(env);
    if (locale.substr(0, 2) == "ja") return 3;
    if (locale.substr(0, 2) != "zh") return 2;
    return (locale.find("CN") != std::string_view::npos || locale.find("SG") != std::string_view::npos ||
            locale.find("Hans") != std::string_view::npos)
               ? 1
               : 0;
  }
  return 2;
}

QString Tr(const char* source) {
  return QString::fromUtf8(Interface::Translate(source, ReadInterfaceLanguage()));
}

QString FormatCount(const char* templateKey, uint32_t count) {
  std::string text = Interface::Translate(templateKey, ReadInterfaceLanguage());
  size_t pos = text.find("%s");
  if (pos != std::string::npos) text.replace(pos, 2, std::to_string(count));
  return QString::fromUtf8(text.c_str());
}

void EmitInsert(const std::string& utf8) {
  if (utf8.empty()) return;
  uint32_t len = static_cast<uint32_t>(utf8.size());
  const uint8_t hdr[4] = {
      static_cast<uint8_t>(len & 0xFFu),
      static_cast<uint8_t>((len >> 8) & 0xFFu),
      static_cast<uint8_t>((len >> 16) & 0xFFu),
      static_cast<uint8_t>((len >> 24) & 0xFFu),
  };
  (void)write(STDOUT_FILENO, hdr, 4);
  const char* p = utf8.data();
  size_t rem = utf8.size();
  while (rem > 0) {
    ssize_t n = write(STDOUT_FILENO, p, rem);
    if (n < 0) {
      if (errno == EINTR) continue;
      break;
    }
    p += n;
    rem -= static_cast<size_t>(n);
  }
}

void CopyToClipboard(const std::string& utf8) {
  QString qs = QString::fromUtf8(utf8.data(), static_cast<int>(utf8.size()));
  if (QClipboard* cb = QGuiApplication::clipboard()) {
    cb->setText(qs, QClipboard::Clipboard);
  }
  // Persist clipboard past helper exit when wl-copy (Wayland) is available, feeding stdin so text
  // never appears in process command-line arguments.
  if (std::getenv("WAYLAND_DISPLAY")) {
    QString wlCopy = QStandardPaths::findExecutable(QStringLiteral("wl-copy"));
    if (!wlCopy.isEmpty()) {
      QProcess proc;
      proc.start(wlCopy, {});
      if (proc.waitForStarted(1000)) {
        proc.write(utf8.data(), static_cast<qint64>(utf8.size()));
        proc.closeWriteChannel();
        proc.waitForFinished(1500);
      }
    }
  }
}

// Wayland screenshot via xdg-desktop-portal; loads image into RAM and unlinks temp file immediately.
QImage CaptureViaPortal() {
  GError* err = nullptr;
  GDBusConnection* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &err);
  if (err) g_error_free(err);
  if (!bus) return {};

  struct PortalWait {
    GMainLoop* loop = nullptr;
    std::string uri;
    bool done = false;
  } state;
  state.loop = g_main_loop_new(nullptr, FALSE);

  std::string token = "pk_ocr_" + std::to_string(getpid());
  const char* unique = g_dbus_connection_get_unique_name(bus);
  std::string sender = unique ? unique : "";
  if (!sender.empty() && sender[0] == ':') sender.erase(0, 1);
  std::replace(sender.begin(), sender.end(), '.', '_');
  std::string reqPath = "/org/freedesktop/portal/desktop/request/" + sender + "/" + token;

  guint subId = g_dbus_connection_signal_subscribe(
      bus, "org.freedesktop.portal.Desktop", "org.freedesktop.portal.Request", "Response", reqPath.c_str(), nullptr,
      G_DBUS_SIGNAL_FLAGS_NONE,
      +[](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*, GVariant* params, gpointer data) {
        auto* st = static_cast<PortalWait*>(data);
        guint32 code = 1;
        GVariant* results = nullptr;
        g_variant_get(params, "(u@a{sv})", &code, &results);
        if (code == 0 && results) {
          const gchar* uriStr = nullptr;
          if (g_variant_lookup(results, "uri", "&s", &uriStr) && uriStr) st->uri = uriStr;
        }
        if (results) g_variant_unref(results);
        st->done = true;
        g_main_loop_quit(st->loop);
      },
      &state, nullptr);

  GVariantBuilder opts;
  g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add(&opts, "{sv}", "handle_token", g_variant_new_string(token.c_str()));
  g_variant_builder_add(&opts, "{sv}", "interactive", g_variant_new_boolean(FALSE));

  GVariant* reply = g_dbus_connection_call_sync(
      bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.portal.Screenshot",
      "Screenshot", g_variant_new("(sa{sv})", "", &opts), nullptr, G_DBUS_CALL_FLAGS_NONE, 10000, nullptr, &err);
  if (err) {
    g_error_free(err);
  }
  if (reply) {
    g_variant_unref(reply);
    guint timeoutId = g_timeout_add(
        10000,
        +[](gpointer data) -> gboolean {
          g_main_loop_quit(static_cast<PortalWait*>(data)->loop);
          return G_SOURCE_REMOVE;
        },
        &state);
    if (!state.done) g_main_loop_run(state.loop);
    g_source_remove(timeoutId);
  }

  g_dbus_connection_signal_unsubscribe(bus, subId);
  g_main_loop_unref(state.loop);
  g_object_unref(bus);

  if (state.uri.empty()) return {};
  QUrl url(QString::fromUtf8(state.uri.c_str()));
  if (!url.isLocalFile()) return {};
  QString localPath = url.toLocalFile();
  QImage img(localPath);
  // Immediately delete portal temporary screenshot file so images never persist on disk.
  std::error_code ec;
  std::filesystem::remove(localPath.toStdString(), ec);
  return img;
}

QImage CaptureScreen(QRect& virtualGeom) {
  QScreen* primary = QGuiApplication::primaryScreen();
  if (!primary) return {};
  virtualGeom = primary->virtualGeometry();
  if (std::getenv("WAYLAND_DISPLAY")) {
    QImage portal = CaptureViaPortal();
    if (!portal.isNull()) return portal;
  }
  QPixmap pm = primary->grabWindow(0, virtualGeom.x(), virtualGeom.y(), virtualGeom.width(), virtualGeom.height());
  return pm.toImage();
}

// Optional downloaded local OCR model helper (<userData>/ocr/<version>/ocr-model) over OcrProtocol.h.
bool TryModelHelper(const std::filesystem::path& modelDir, const QImage& cropped, bool detectQr,
                    std::vector<OcrBlock>& blocks, std::vector<OcrBarcode>& barcodes) {
  std::filesystem::path helper = modelDir / OcrModel::kRunnerName;
  if (access(helper.c_str(), X_OK) != 0) return false;

  QImage rgba = cropped.convertToFormat(QImage::Format_RGBA8888);
  OcrIPC::Request req;
  req.width = static_cast<uint32_t>(rgba.width());
  req.height = static_cast<uint32_t>(rgba.height());
  req.stride = req.width * 4u;
  req.format = OcrIPC::PixelFormat::kRgba8;
  req.detectQrCode = detectQr;
  req.languages = {"zh-Hant", "zh-Hans", "en-US", "ja-JP"};
  req.pixels.resize(static_cast<size_t>(req.stride) * req.height);
  for (uint32_t y = 0; y < req.height; y++) {
    std::copy_n(rgba.constScanLine(static_cast<int>(y)), req.stride,
                req.pixels.data() + static_cast<size_t>(y) * req.stride);
  }
  std::vector<uint8_t> wire;
  if (!OcrIPC::EncodeRequest(req, wire)) return false;

  QProcess proc;
  proc.start(QString::fromStdString(helper.string()), {QString::fromStdString(modelDir.string())});
  if (!proc.waitForStarted(5000)) return false;

  uint32_t reqLen = static_cast<uint32_t>(wire.size());
  proc.write(reinterpret_cast<const char*>(&reqLen), sizeof(reqLen));
  proc.write(reinterpret_cast<const char*>(wire.data()), static_cast<qint64>(wire.size()));
  proc.closeWriteChannel();
  if (!proc.waitForFinished(15000)) {
    proc.kill();
    proc.waitForFinished(1000);
    return false;
  }

  QByteArray raw = proc.readAllStandardOutput();
  if (raw.size() < 4) return false;
  uint32_t respLen = static_cast<uint8_t>(raw[0]) | (static_cast<uint8_t>(raw[1]) << 8) |
                     (static_cast<uint8_t>(raw[2]) << 16) | (static_cast<uint8_t>(raw[3]) << 24);
  if (respLen == 0 || respLen > OcrIPC::kMaxFrameBytes || static_cast<size_t>(raw.size()) < 4u + respLen) {
    return false;
  }

  OcrIPC::Response resp;
  if (!OcrIPC::DecodeResponse(reinterpret_cast<const uint8_t*>(raw.constData() + 4), respLen, resp) ||
      resp.status != OcrIPC::Status::kOk) {
    return false;
  }
  blocks = std::move(resp.blocks);
  barcodes = std::move(resp.barcodes);
  return true;
}

// Native system fallback on Linux: zbarimg (QR) and tesseract (OCR), piped in-memory as PNG.
bool RecognizeWithSystemTools(const QImage& cropped, bool detectQr, std::vector<std::string>& lines,
                              std::vector<OcrBarcode>& barcodes) {
  QByteArray pngBytes;
  {
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    cropped.save(&buf, "PNG");
  }
  if (pngBytes.isEmpty()) return false;

  if (detectQr) {
    QString zbar = QStandardPaths::findExecutable(QStringLiteral("zbarimg"));
    if (!zbar.isEmpty()) {
      QProcess proc;
      proc.start(zbar, {QStringLiteral("--quiet"), QStringLiteral("--raw"), QStringLiteral("-")});
      if (proc.waitForStarted(3000)) {
        proc.write(pngBytes);
        proc.closeWriteChannel();
        if (proc.waitForFinished(5000)) {
          QString out = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
          if (!out.isEmpty()) {
            barcodes.push_back({"QR", out.toStdString()});
            return true;
          }
        }
      }
    }
  }

  QString tesseract = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
  if (tesseract.isEmpty()) return false;

  // Query installed tesseract languages so missing packs never fail the invocation.
  QString langArg = QStringLiteral("eng");
  {
    QProcess listProc;
    listProc.start(tesseract, {QStringLiteral("--list-langs")});
    if (listProc.waitForFinished(3000)) {
      QString langsOut = QString::fromUtf8(listProc.readAllStandardOutput());
      QStringList wanted = {QStringLiteral("chi_tra"), QStringLiteral("chi_sim"), QStringLiteral("eng"), QStringLiteral("jpn")};
      QStringList avail;
      for (const QString& w : wanted) {
        if (langsOut.contains(w)) avail.push_back(w);
      }
      if (!avail.isEmpty()) langArg = avail.join(QStringLiteral("+"));
    }
  }

  QProcess proc;
  proc.start(tesseract, {QStringLiteral("stdin"), QStringLiteral("stdout"), QStringLiteral("-l"), langArg, QStringLiteral("--psm"), QStringLiteral("6")});
  if (!proc.waitForStarted(3000)) return false;
  proc.write(pngBytes);
  proc.closeWriteChannel();
  if (!proc.waitForFinished(12000)) return false;
  QString out = QString::fromUtf8(proc.readAllStandardOutput());
  for (const QString& line : out.split(QLatin1Char('\n'))) {
    std::string s = line.toStdString();
    if (!s.empty()) lines.push_back(std::move(s));
  }
  return true;
}

// MARK: Shottr-Style Selection Overlay

class OcrOverlayWidget : public QWidget {
 public:
  OcrOverlayWidget(const QImage& snapshot, const QRect& geom, QColor accent)
      : snapshot_(snapshot), accent_(accent), hint_(Tr("拖曳框選文字或 QR Code · 按住空白鍵移動 · Esc 取消")) {
    setWindowFlags(Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::Tool);
    setAttribute(Qt::WA_QuitOnClose, true);
    setCursor(Qt::CrossCursor);
    setMouseTracking(true);
    setGeometry(geom);
    current_ = mapFromGlobal(QCursor::pos());
  }

  bool accepted() const { return accepted_; }
  SelectionRect selection() const { return selection_; }
  bool invertLineBreaks() const { return invertBreaks_; }
  QPoint releaseGlobalPos() const { return releaseGlobal_; }

 protected:
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.drawImage(rect(), snapshot_);
    p.fillRect(rect(), QColor(0, 0, 0, 96));

    if (dragging_ && selection_.width > 0 && selection_.height > 0) {
      QRect sel(selection_.x, selection_.y, selection_.width, selection_.height);
      double sx = static_cast<double>(snapshot_.width()) / std::max(1, width());
      double sy = static_cast<double>(snapshot_.height()) / std::max(1, height());
      QRectF src(sel.x() * sx, sel.y() * sy, sel.width() * sx, sel.height() * sy);
      p.drawImage(QRectF(sel), snapshot_, src);

      p.setPen(QPen(accent_, 2));
      p.setBrush(Qt::NoBrush);
      p.drawRect(sel);

      QString dim = QStringLiteral("%1 × %2").arg(selection_.width).arg(selection_.height);
      QFont f = font();
      f.setPointSize(10);
      f.setWeight(QFont::DemiBold);
      p.setFont(f);
      QRect fm = p.fontMetrics().boundingRect(dim);
      int pw = fm.width() + 16;
      int ph = fm.height() + 8;
      int px = std::clamp(sel.x(), 8, std::max(8, width() - pw - 8));
      int py = sel.y() >= ph + 10 ? sel.y() - ph - 6 : std::min(height() - ph - 8, sel.bottom() + 6);
      QRect pill(px, py, pw, ph);
      p.setPen(QColor(70, 76, 86));
      p.setBrush(QColor(20, 23, 28, 224));
      p.drawRoundedRect(pill, 6, 6);
      p.setPen(QColor(242, 245, 248));
      p.drawText(pill, Qt::AlignCenter, dim);
    } else {
      p.setPen(QColor(255, 255, 255, 115));
      p.drawLine(current_.x(), 0, current_.x(), height());
      p.drawLine(0, current_.y(), width(), current_.y());
    }

    if (!hint_.isEmpty()) {
      QFont f = font();
      f.setPointSize(10);
      p.setFont(f);
      QRect fm = p.fontMetrics().boundingRect(hint_);
      int bw = fm.width() + 28;
      int bh = fm.height() + 14;
      QRect bar((width() - bw) / 2, height() - bh - 34, bw, bh);
      p.setPen(QColor(70, 76, 86));
      p.setBrush(QColor(20, 23, 28, 218));
      p.drawRoundedRect(bar, 10, 10);
      p.setPen(QColor(238, 242, 246));
      p.drawText(bar, Qt::AlignCenter, hint_);
    }
  }

  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::RightButton) {
      close();
      return;
    }
    if (event->button() == Qt::LeftButton) {
      dragging_ = true;
      panning_ = false;
      anchor_ = event->pos();
      current_ = anchor_;
      selection_ = SelectionRect::FromPoints(anchor_.x(), anchor_.y(), current_.x(), current_.y());
      update();
    }
  }

  void mouseMoveEvent(QMouseEvent* event) override {
    QPoint pt = event->pos();
    if (dragging_) {
      if (panning_) {
        int32_t dx = pt.x() - panLast_.x();
        int32_t dy = pt.y() - panLast_.y();
        selection_ = selection_.movedBy(dx, dy).clampedTo(0, 0, width(), height());
        anchor_ += QPoint(dx, dy);
        panLast_ = pt;
      } else {
        selection_ = SelectionRect::FromPoints(anchor_.x(), anchor_.y(), pt.x(), pt.y()).clippedTo(0, 0, width(), height());
      }
    }
    current_ = pt;
    update();
  }

  void mouseReleaseEvent(QMouseEvent* event) override {
    if (event->button() == Qt::LeftButton && dragging_) {
      dragging_ = false;
      panning_ = false;
      if (selection_.isValid()) {
        accepted_ = true;
        invertBreaks_ = (event->modifiers() & Qt::ShiftModifier) != 0;
        releaseGlobal_ = mapToGlobal(event->pos());
      }
      close();
    }
  }

  void keyPressEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Escape) {
      close();
      return;
    }
    if (event->key() == Qt::Key_Space && dragging_ && !panning_) {
      panning_ = true;
      panLast_ = current_;
    }
  }

  void keyReleaseEvent(QKeyEvent* event) override {
    if (event->key() == Qt::Key_Space) panning_ = false;
  }

  void closeEvent(QCloseEvent* event) override {
    QWidget::closeEvent(event);
    QCoreApplication::quit();
  }

 private:
  QImage snapshot_;
  QColor accent_;
  QString hint_;
  bool dragging_ = false;
  bool panning_ = false;
  bool accepted_ = false;
  bool invertBreaks_ = false;
  QPoint anchor_;
  QPoint current_;
  QPoint panLast_;
  QPoint releaseGlobal_;
  SelectionRect selection_;
};

// MARK: Shottr-Style Non-Activating Toast

class OcrToastWidget : public QWidget {
 public:
  OcrToastWidget(OcrResult result, bool keepBreaks, OcrAction action, bool engineMissing, QColor accent, QPoint anchorGlobal)
      : action_(action), engineMissing_(engineMissing), accent_(accent) {
    setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus);
    setAttribute(Qt::WA_ShowWithoutActivating);
    setAttribute(Qt::WA_QuitOnClose, true);
    setFixedWidth(360);

    uint64_t gen = session_.beginCapture(keepBreaks);
    session_.beginRecognize(gen, false);
    session_.complete(gen, std::move(result));

    setStyleSheet(QStringLiteral(
        "QWidget#OcrToast { background: #1d2026; border: 1px solid #383e48; border-left: 4px solid %1; border-radius: 10px; }"
        "QLabel#Title { color: #f2f5f8; font-weight: 600; font-size: 13px; }"
        "QLabel#Preview { color: #b8c0cc; font-size: 12px; }"
        "QPushButton { background: #2b303a; color: #f0f3f7; border: 1px solid #444c59; border-radius: 6px; padding: 4px 10px; font-size: 12px; }"
        "QPushButton:hover { border-color: %1; }")
                      .arg(accent_.name()));
    setObjectName(QStringLiteral("OcrToast"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(16, 12, 14, 12);
    layout->setSpacing(6);

    title_ = new QLabel(headerText(), this);
    title_->setObjectName(QStringLiteral("Title"));
    layout->addWidget(title_);

    const OcrResult& res = session_.lastResult();
    if (!res.empty()) {
      preview_ = new QLabel(QString::fromStdString(FormatPreview(session_.activeText(), 3, 140)), this);
      preview_->setObjectName(QStringLiteral("Preview"));
      preview_->setWordWrap(true);
      layout->addWidget(preview_);

      auto* buttons = new QHBoxLayout();
      buttons->setSpacing(8);
      if (res.canToggleLineBreaks() && action_ != OcrAction::kInsert) {
        toggleBtn_ = new QPushButton(Tr(session_.keepLineBreaks() ? "移除換行" : "保留換行"), this);
        QObject::connect(toggleBtn_, &QPushButton::clicked, [this] {
          if (auto updated = session_.toggleLineBreaks()) {
            if (action_ != OcrAction::kInsert) {
              CopyToClipboard(*updated);
            }
            title_->setText(headerText());
            preview_->setText(QString::fromStdString(FormatPreview(*updated, 3, 140)));
            toggleBtn_->setText(Tr(session_.keepLineBreaks() ? "移除換行" : "保留換行"));
            timer_->start(4200);
          }
        });
        buttons->addWidget(toggleBtn_);
      }
      if (!res.openableUrl.empty()) {
        auto* openBtn = new QPushButton(Tr("開啟連結"), this);
        QObject::connect(openBtn, &QPushButton::clicked, [this] {
          const std::string& url = session_.lastResult().openableUrl;
          if (!url.empty()) QDesktopServices::openUrl(QUrl(QString::fromUtf8(url.c_str())));
          close();
        });
        buttons->addWidget(openBtn);
      }
      if (action_ == OcrAction::kCopy) {
        auto* insBtn = new QPushButton(Tr("插入"), this);
        QObject::connect(insBtn, &QPushButton::clicked, [this] {
          EmitInsert(session_.activeText());
          close();
        });
        buttons->addWidget(insBtn);
      }
      buttons->addStretch();
      layout->addLayout(buttons);
    }

    adjustSize();
    QScreen* scr = QGuiApplication::screenAt(anchorGlobal);
    if (!scr) scr = QGuiApplication::primaryScreen();
    if (scr) {
      QRect avail = scr->availableGeometry();
      move(avail.right() - width() - 18, avail.bottom() - height() - 18);
    }

    timer_ = new QTimer(this);
    timer_->setSingleShot(true);
    QObject::connect(timer_, &QTimer::timeout, [this] { close(); });
    timer_->start(4200);
  }

 protected:
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
  void enterEvent(QEnterEvent*) override { timer_->stop(); }
#else
  void enterEvent(QEvent*) override { timer_->stop(); }
#endif
  void leaveEvent(QEvent*) override { timer_->start(1500); }
  void mousePressEvent(QMouseEvent* event) override {
    if (event->button() == Qt::RightButton) close();
  }
  void closeEvent(QCloseEvent* event) override {
    QWidget::closeEvent(event);
    QCoreApplication::quit();
  }

 private:
  QString headerText() const {
    if (engineMissing_) return Tr("尚無可用的 OCR 引擎，請在設定下載並切換至本機離線模型");
    const OcrResult& res = session_.lastResult();
    if (res.empty()) return Tr("未偵測到文字");
    uint32_t chars = CountChars(session_.activeText());
    if (action_ == OcrAction::kCopyAndInsert) return FormatCount("已複製並輸入 %s 字", chars);
    if (action_ == OcrAction::kInsert) return FormatCount("已輸入 %s 字", chars);
    if (res.kind == OcrKind::kBarcode) return Tr("已複製 QR Code");
    return FormatCount("已複製 %s 字", chars);
  }

  OcrSessionState session_;
  OcrAction action_ = OcrAction::kCopy;
  bool engineMissing_ = false;
  QColor accent_;
  QLabel* title_ = nullptr;
  QLabel* preview_ = nullptr;
  QPushButton* toggleBtn_ = nullptr;
  QTimer* timer_ = nullptr;
};

}  // namespace

int main(int argc, char* argv[]) {
  signal(SIGPIPE, SIG_IGN);
  QApplication app(argc, argv);

  // Command-line overrides passed by ProjectKey.cpp from Fcitx5 config:
  // --action <0|1|2> --keep-breaks <0|1> --qr <0|1> --engine <0|1> --accent <hex>
  int actionInt = Settings::DefaultValue(Setting::kOcrAction);
  bool keepBreaks = Settings::DefaultValue(Setting::kOcrKeepLineBreaks) != 0;
  bool detectQr = Settings::DefaultValue(Setting::kOcrQrCode) != 0;
  int engineInt = Settings::DefaultValue(Setting::kOcrEngine);
  uint32_t accentRgb = Metrics::Colors::kAccent;

  for (int i = 1; i + 1 < argc; i += 2) {
    std::string_view flag(argv[i]);
    const char* val = argv[i + 1];
    if (flag == "--action") actionInt = std::clamp(std::atoi(val), 0, 2);
    else if (flag == "--keep-breaks") keepBreaks = std::atoi(val) != 0;
    else if (flag == "--qr") detectQr = std::atoi(val) != 0;
    else if (flag == "--engine") engineInt = std::clamp(std::atoi(val), 0, 1);
    else if (flag == "--accent") accentRgb = static_cast<uint32_t>(std::strtoul(val, nullptr, 16)) & 0xFFFFFFu;
  }

  QRect virtualGeom;
  QImage screen = CaptureScreen(virtualGeom);
  if (screen.isNull()) return 1;

  QColor accent((accentRgb >> 16) & 0xFF, (accentRgb >> 8) & 0xFF, accentRgb & 0xFF);
  OcrOverlayWidget overlay(screen, virtualGeom, accent);
  overlay.show();
  overlay.activateWindow();
  app.exec();

  if (!overlay.accepted()) return 0;
  if (overlay.invertLineBreaks()) keepBreaks = !keepBreaks;

  SelectionRect sel = overlay.selection();
  double sx = static_cast<double>(screen.width()) / std::max(1, virtualGeom.width());
  double sy = static_cast<double>(screen.height()) / std::max(1, virtualGeom.height());
  QRect cropRect(static_cast<int>(std::lround(sel.x * sx)), static_cast<int>(std::lround(sel.y * sy)),
                 std::max(1, static_cast<int>(std::lround(sel.width * sx))),
                 std::max(1, static_cast<int>(std::lround(sel.height * sy))));
  QImage cropped = screen.copy(cropRect.intersected(screen.rect()));
  screen = QImage();  // release full-screen capture before running OCR

  std::vector<OcrBlock> blocks;
  std::vector<std::string> lines;
  std::vector<OcrBarcode> barcodes;
  bool usedBlocks = false;
  bool engineFound = false;

  // Built-in zero-dependency QR decoding (quirc) works even without zbarimg or OCR models.
  if (detectQr) {
    QImage rgba = cropped.convertToFormat(QImage::Format_RGBA8888);
    barcodes = DecodeQrRgba(rgba.constBits(), static_cast<uint32_t>(rgba.width()),
                            static_cast<uint32_t>(rgba.height()), static_cast<uint32_t>(rgba.bytesPerLine()));
    if (!barcodes.empty()) engineFound = true;
  }

  if (!engineFound && static_cast<OcrEngineMode>(engineInt) == OcrEngineMode::kModel) {
    std::filesystem::path modelDir = OcrModel::FindInstalled(UserDataDir());
    if (!modelDir.empty() && TryModelHelper(modelDir, cropped, detectQr, blocks, barcodes)) {
      usedBlocks = true;
      engineFound = true;
    }
  }
  if (!engineFound) {
    engineFound = RecognizeWithSystemTools(cropped, detectQr, lines, barcodes);
  }

  OcrOptions opts;
  opts.keepLineBreaks = keepBreaks;
  opts.detectQrCode = detectQr;
  opts.cleanCjkSpaces = true;
  OcrResult result = usedBlocks ? BuildResult(blocks, barcodes, opts) : BuildResultFromLines(lines, barcodes, opts);

  OcrAction action = static_cast<OcrAction>(actionInt);
  if (!result.empty()) {
    const std::string& text = result.text(keepBreaks);
    if (action == OcrAction::kCopy || action == OcrAction::kCopyAndInsert) {
      CopyToClipboard(text);
    }
    if (action == OcrAction::kCopyAndInsert || action == OcrAction::kInsert) {
      EmitInsert(text);
    }
  }

  OcrToastWidget toast(std::move(result), keepBreaks, action, !engineFound, accent, overlay.releaseGlobalPos());
  toast.show();
  return app.exec();
}
