#include <archive.h>
#include <archive_entry.h>

#include <QBuffer>
#include <QImageReader>
#include <QJSEngine>
#include <QJsonDocument>
#include <QMutex>
#include <QPainter>
#include <QQuickImageProvider>
#include <QQuickPaintedItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTextDocument>
#include <QUuid>
#include <algorithm>
#include <utility>

#include "report.hh"
#include "session.hh"

namespace tsugumi::qt {
namespace {
// Only raster formats go through the image loader. Never load a project
// member as a URL or interpret it as active content.
auto ImageType(QByteArrayView bytes) -> QByteArray {
  if (bytes.startsWith("\x89PNG\r\n\x1a\n")) return "png";
  if (bytes.startsWith("\xff\xd8\xff")) return "jpeg";
  if (bytes.startsWith("GIF87a") || bytes.startsWith("GIF89a")) return "gif";
  if (bytes.startsWith(QByteArrayView("II*\0", 4)) ||
      bytes.startsWith(QByteArrayView("MM\0*", 4)))
    return "tiff";
  if (bytes.size() >= 12 && bytes.startsWith("RIFF") &&
      bytes.sliced(8, 4) == "WEBP")
    return "webp";
  if (bytes.size() >= 12 && bytes.sliced(4, 8) == "ftypheic") return "heic";
  return {};
}

// Both inline report images and individual previews use this allowlist.
auto DecodeImage(const QByteArray& data, QSize requested = {},
                 QSize* original = nullptr) -> QImage {
  const auto format = ImageType(data);
  if (format.isEmpty()) return {};
  QBuffer buffer;
  buffer.setData(data);
  buffer.open(QIODevice::ReadOnly);
  QImageReader reader(&buffer, format);
  reader.setAutoDetectImageFormat(false);
  reader.setAutoTransform(true);
  const auto size = reader.size();
  if (size.isEmpty()) return {};
  if (original) *original = size;
  if (requested.isEmpty()) {
    if (qint64(size.width()) * size.height() > 16000000) return {};
  } else if (size.width() > requested.width() ||
             size.height() > requested.height()) {
    reader.setScaledSize(
        size.scaled(requested, Qt::KeepAspectRatio).expandedTo({1, 1}));
  }
  return reader.read();
}

// QML gets a short URL. The loader thread takes a shared QByteArray under
// the lock and decodes it after releasing the lock. Switching files drops
// the previous member without affecting an in-flight image read.
class MemberImages final : public QQuickImageProvider {
 public:
  MemberImages() : QQuickImageProvider(Image) {}
  auto set(const QByteArray& data) -> QString {
    QMutexLocker lock(&mutex_);
    data_ = data;
    id_ = QString::number(++serial_);
    return "image://artifact/" + id_;
  }
  QImage requestImage(const QString& id, QSize* size,
                      const QSize& requested) override {
    QByteArray data;
    {
      QMutexLocker lock(&mutex_);
      if (id == id_) data = data_;
    }
    if (data.isEmpty()) {
      QImage blank(1, 1, QImage::Format_ARGB32_Premultiplied);
      blank.fill(Qt::transparent);
      return blank;
    }
    return DecodeImage(data, requested, size);
  }

 private:
  QMutex mutex_;
  QByteArray data_;
  quint64 serial_ = 0;
  QString id_;
};

auto Images(QQmlEngine& engine) -> MemberImages& {
  auto* provider = static_cast<MemberImages*>(engine.imageProvider("artifact"));
  if (!provider) {
    provider = new MemberImages;
    engine.addImageProvider("artifact", provider);
  }
  return *provider;
}

auto Preview(QQmlEngine& engine, const QByteArray& bytes, qint64 offset,
             qint64 limit, qint64 size) -> QVariantMap {
  if (!offset && limit == size && !ImageType(bytes).isEmpty())
    return {{"image", Images(engine).set(bytes)}};
  // A code point belongs to the page containing its first byte. Read up
  // to three extra bytes to finish it, then skip those on the next page.
  const auto continuation = [&](qsizetype at) {
    return at < bytes.size() && (uchar(bytes[at]) & 0xc0) == 0x80;
  };
  qsizetype begin = 0, end = limit;
  if (offset)
    while (begin < 3 && continuation(begin)) ++begin;
  while (continuation(end)) ++end;
  const auto text = QByteArrayView(bytes).sliced(begin, end - begin);
  if (!text.contains('\0') && text.isValidUtf8())
    return {{"text", QString::fromUtf8(text)}};
  return {{"binary", true},
          {"text", QString::fromLatin1(bytes.left(4096).toHex(' '))}};
}
}  // namespace

// HTML members are documents, never a browser frame. Resolve raster
// data URIs here. Returning a valid empty resource for everything else
// prevents fallback to a provider or a file on the local system.
class ReportDocument final : public QTextDocument {
 protected:
  QVariant loadResource(int type, const QUrl& url) override {
    if (type != ImageResource) return QByteArray("");
    if (url.scheme() == "data") {
      const auto uri = url.toEncoded();
      const auto comma = uri.indexOf(',');
      if (comma > 0 && uri.left(comma).endsWith(";base64")) {
        const auto data = QByteArray::fromBase64(uri.sliced(comma + 1));
        auto image = DecodeImage(data);
        if (!image.isNull()) return image;
      }
    }
    QImage blank(1, 1, QImage::Format_ARGB32_Premultiplied);
    blank.fill(Qt::transparent);
    return blank;
  }
};

// Layout belongs to the GUI thread. Only rasterize the visible region,
// including when scrolling a very tall report.
class HtmlPreview : public QQuickPaintedItem {
  Q_OBJECT
  Q_PROPERTY(QString html MEMBER html_ NOTIFY htmlChanged)
  Q_PROPERTY(qreal scrollOffset MEMBER top_ NOTIFY scrollOffsetChanged)
  Q_PROPERTY(
      qreal documentHeight READ documentHeight NOTIFY documentHeightChanged)
 public:
  HtmlPreview() {
    connect(this, &HtmlPreview::htmlChanged, this, [this] {
      document_.reset();
      if (!html_.isEmpty()) {
        document_ = std::make_unique<ReportDocument>();
        document_->setUndoRedoEnabled(false);
        document_->setDocumentMargin(14);
        document_->setDefaultStyleSheet(
            "body { color: #171717; background: white; }");
        document_->setHtml(html_);
      }
      polish();
    });
    connect(this, &HtmlPreview::scrollOffsetChanged, this, &QQuickItem::polish);
    connect(this, &QQuickItem::heightChanged, this, &QQuickItem::polish);
    connect(this, &QQuickItem::widthChanged, this, &QQuickItem::polish);
  }
  qreal documentHeight() const { return height_; }
  void updatePolish() override {
    if (!document_ || width() <= 0 || height() <= 0) {
      frame_ = {};
      if (height_) {
        height_ = 0;
        emit documentHeightChanged();
      }
      update();
      return;
    }
    if (document_->textWidth() != width()) document_->setTextWidth(width());
    const auto full = document_->size().height();
    if (height_ != full) {
      height_ = full;
      emit documentHeightChanged();
    }
    const qreal scale = window() ? window()->devicePixelRatio() : 1;
    frame_ = QImage(qCeil(width() * scale), qCeil(height() * scale),
                    QImage::Format_ARGB32_Premultiplied);
    frame_.setDevicePixelRatio(scale);
    frame_.fill(Qt::white);
    QPainter painter(&frame_);
    painter.translate(0, -top_);
    document_->drawContents(&painter, QRectF(0, top_, width(), height()));
    update();
  }
  void paint(QPainter* painter) override {
    painter->drawImage(QPointF(), frame_);
  }
 signals:
  void htmlChanged();
  void scrollOffsetChanged();
  void documentHeightChanged();

 private:
  QString html_;
  qreal top_ = 0, height_ = 0;
  std::unique_ptr<ReportDocument> document_;
  QImage frame_;
};

void InstallReportPreview() {
  RegisterReportEngine();
  qmlRegisterType<HtmlPreview>("Tsugumi.Desktop", 1, 0, "HtmlPreview");
}

// Stream members straight to a ZIP on the destination volume. Only publish
// after the last page, entry and central directory have all succeeded.
class ArtifactZip {
 public:
  explicit ArtifactZip(const QString& path) : file_(path) {}
  ~ArtifactZip() {
    if (writer_) {
      archive_write_fail(writer_);
      archive_write_free(writer_);
    }
  }

  bool open() {
    return writer_ && file_.open(QIODevice::WriteOnly) &&
           archive_write_set_format_zip(writer_) == ARCHIVE_OK &&
           archive_write_set_bytes_per_block(writer_, 0) == ARCHIVE_OK &&
           archive_write_open(
               writer_, &file_, nullptr,
               [](struct archive*, void* target, const void* bytes,
                  size_t size) -> la_ssize_t {
                 auto n = static_cast<QSaveFile*>(target)->write(
                     static_cast<const char*>(bytes), size);
                 return n == static_cast<qint64>(size) ? n : -1;
               },
               nullptr) == ARCHIVE_OK;
  }

  bool append(const QByteArray& bytes) {
    if (bytes.isEmpty()) return true;
    if (bytes.size() > remaining_ ||
        archive_write_data(writer_, bytes.constData(), bytes.size()) !=
            bytes.size())
      return false;
    remaining_ -= bytes.size();
    return true;
  }
  bool complete() {
    return !remaining_ && archive_write_finish_entry(writer_) == ARCHIVE_OK;
  }

  QString start(const Session& session, const QString& run,
                const QVariantMap& data, qint64 size) {
    const auto id = data.value("artifact_id").toString();
    const auto path = data.value("member").toString();
    const auto invalid = session.label("成果物のパスが無効です。");
    const QUuid runId(run), artifactId(id);
    if (size < 0 || runId.isNull() || runId.toString(QUuid::WithoutBraces) != run ||
        run != data.value("run_id").toString() || artifactId.isNull() ||
        artifactId.toString(QUuid::WithoutBraces) != id.toLower())
      return invalid;
    // Refuse aliases that would overwrite files on case-insensitive volumes.
    QString prefix = run + "/" + id + "/";
    const auto parts = path.split('/');
    for (qsizetype i = 0; i < parts.size(); ++i) {
      const auto& part = parts.at(i);
      if (part.isEmpty() || part.endsWith('.') || part.endsWith(' ') ||
          part.contains('\\') || part.contains(':') ||
          std::ranges::any_of(part, [](QChar ch) { return ch.unicode() < 32; }))
        return invalid;
      prefix += part;
      const bool directory = i + 1 < parts.size();
      const auto key =
          prefix.normalized(QString::NormalizationForm_C).toCaseFolded();
      const auto previous = paths_.constFind(key);
      if (previous != paths_.cend() && (!directory || *previous != prefix))
        return session.label("成果物のパスが重複しています: {0}")
            .replace("{0}", path);
      paths_[key] = directory ? prefix : QString();
      if (directory) prefix += '/';
    }
    auto* entry = archive_entry_new();
    archive_entry_set_pathname_utf8(entry, prefix.toUtf8().constData());
    archive_entry_set_size(entry, size);
    archive_entry_set_filetype(entry, AE_IFREG);
    archive_entry_set_perm(entry, 0644);
    auto result = archive_write_header(writer_, entry);
    archive_entry_free(entry);
    remaining_ = size;
    return result == ARCHIVE_OK
               ? QString()
               : session.label("成果物をダウンロードできませんでした。");
  }

  bool save() {
    const bool ok = archive_write_close(writer_) == ARCHIVE_OK;
    return archive_write_free(std::exchange(writer_, nullptr)) == ARCHIVE_OK &&
           ok && file_.commit();
  }

 private:
  QSaveFile file_;
  struct archive* writer_ = archive_write_new();
  QHash<QString, QString> paths_;
  qint64 remaining_ = 0;
};

QString Session::beginArchive(const QUrl& destination) {
  auto zip = std::make_shared<ArtifactZip>(destination.toLocalFile());
  if (archive_ || member_ || !destination.isLocalFile() || !zip->open())
    return label("成果物をダウンロードできませんでした。");
  archive_ = std::move(zip);
  return {};
}

QString Session::finishArchive(bool publish) {
  auto zip = std::exchange(archive_, {});
  if (publish && (member_ || !zip || !zip->save()))
    return label("成果物をダウンロードできませんでした。");
  return {};
}

void Session::cancelMember() {
  if (auto* active = std::exchange(member_, nullptr)) active->kill();
  if (auto* engine = qobject_cast<QQmlEngine*>(qjsEngine(this));
      engine && engine->imageProvider("artifact"))
    Images(*engine).set({});
}

void Session::member(QVariantMap data, const QUrl& destination,
                     QJSValue callback) {
  auto* engine = qobject_cast<QQmlEngine*>(qjsEngine(this));
  if (!engine || !callback.isCallable()) return;
  if (member_) cancelMember();
  auto* task = new QProcess(this);
  member_ = task;
  const auto size = data.value("size_bytes").toLongLong();
  const auto offset = data.value("offset").toLongLong();
  const auto requested = data.value("limit").toLongLong();
  const auto limit = qMin<qint64>(size - offset, requested);
  const auto count = qMin<qint64>(size - offset, limit + 3);
  QSaveFile* file = nullptr;
  const auto run = data.take("archive_run");
  auto zip = run.isValid() ? archive_ : nullptr;
  if (run.isValid()) {
    const auto error = zip ? zip->start(*this, run.toString(), data, size)
                           : label("成果物をダウンロードできませんでした。");
    if (!error.isEmpty()) {
      member_ = nullptr;
      task->deleteLater();
      callback.call({error});
      return;
    }
  } else if (!destination.isEmpty()) {
    file = new QSaveFile(destination.toLocalFile(), task);
    if (!destination.isLocalFile() || !file->open(QIODevice::WriteOnly)) {
      member_ = nullptr;
      task->deleteLater();
      callback.call({file->errorString()});
      return;
    }
  } else if (limit < 0 || requested <= 0 || requested > (32 << 20) ||
             offset < 0) {
    member_ = nullptr;
    task->deleteLater();
    callback.call({label("プレビューできません")});
    return;
  }
  if (file || zip) {
    data.remove("limit");
    data.remove("offset");
    connect(
        task, &QProcess::readyReadStandardOutput, task,
        [this, task, file, zip] {
          if (member_ != task) return;
          const auto bytes = task->readAllStandardOutput();
          if (zip ? !zip->append(bytes) : file->write(bytes) != bytes.size())
            task->kill();
        });
  } else
    data["limit"] = count;
  auto finish = [this, task, file, zip, callback, engine, size, limit, offset,
                 count](int code) mutable {
    task->deleteLater();
    if (member_ != task) return;
    member_ = nullptr;
    QString error;
    QVariantMap preview;
    if (code || task->exitStatus() != QProcess::NormalExit) {
      error =
          QString::fromUtf8(task->readAllStandardError()).trimmed().left(800);
      if (error.isEmpty()) error = label("読み込み失敗");
    } else if (file || zip) {
      if (zip ? !zip->complete() : (file->pos() != size || !file->commit()))
        error = label("成果物をダウンロードできませんでした。");
    } else {
      const auto bytes = task->readAllStandardOutput();
      if (bytes.size() != count)
        error = label("読み込み中に成果物が変更されました。");
      else
        preview = Preview(*engine, bytes, offset, limit, size);
    }
    callback.call({error, engine->toScriptValue(preview)});
  };
  connect(task, &QProcess::errorOccurred, engine, [finish](auto e) mutable {
    if (e == QProcess::FailedToStart) finish(-1);
  });
  connect(task, &QProcess::finished, engine, finish);
  task->start(cli_, {"desktop", "member", "--project", directory()});
  task->write(QJsonDocument(QJsonObject::fromVariantMap(data))
                  .toJson(QJsonDocument::Compact));
  task->closeWriteChannel();
}
}  // namespace tsugumi::qt

#include "artifacts.moc"
