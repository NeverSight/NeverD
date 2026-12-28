//===- ComposerImages.cpp - Clipboard and dropped image input -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The GUI owns clipboard access and image decoding. The runtime owns storage.
//===----------------------------------------------------------------------===//
#include "ComposerImages.h"

#include "Config.h"
#include "client/ImageInput.h"
#include "client/WorkspaceClient.h"
#include "platform/AppPaths.h"

#include <QBuffer>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGImageNode>
#include <QSGTexture>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

namespace neverd::harness {
ComposerImages::ComposerImages(WorkspaceClient &client) : Client(client) {}
void ComposerImages::watch(QQuickItem *surface, bool side) {
  (side ? Side : Main) = surface;
}
int ComposerImages::dropTarget(QQuickItem *source, qreal x, qreal y,
                               const QList<QUrl> &urls) const {
  if (!source || !std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &url) {
        return imageFiles({url});
      }))
    return 0;
  for (auto *item : {Side.data(), Main.data()})
    if (item && item->isVisible() && item->isEnabled() &&
        item->contains(item->mapFromItem(source, QPointF(x, y))))
      return item == Side ? 2 : 1;
  return 0;
}
QString ComposerImages::sessionId(bool side) const {
  return side ? (Client.sideChat() ? Client.sideChat()->id() : QString{})
              : Client.activeProject().value("sessionId").toString();
}
bool ComposerImages::files(const QList<QUrl> &urls, bool side) {
  const auto project = Client.activeId();
  const auto session = sessionId(side);
  if (!imageFiles(urls)) {
    emit Client.operationError(
        tr("Choose local PNG, JPEG, WebP, GIF or BMP images."));
    return false;
  }
  for (const auto &url : urls) {
    const QFileInfo info(url.toLocalFile());
    QString error;
    const auto png = imageFilePng(url, error);
    if (png.isEmpty()) {
      emit Client.operationError(error);
      return false;
    }
    if (!Client.attachImage(project, session, side, info.fileName(),
                            QString::fromLatin1(png.toBase64())))
      return false;
  }
  return true;
}
bool ComposerImages::canPaste() const {
  const auto *mime = QGuiApplication::clipboard()->mimeData();
  return mime &&
         (mime->hasImage() || (mime->hasUrls() && imageFiles(mime->urls())));
}
bool ComposerImages::paste(bool side) {
  const auto *mime = QGuiApplication::clipboard()->mimeData();
  if (!mime)
    return false;
  if (mime->hasImage()) {
    QString error;
    const auto png = imagePng(QGuiApplication::clipboard()->image(), error);
    if (png.isEmpty())
      emit Client.operationError(error);
    else
      Client.attachImage(Client.activeId(), sessionId(side), side,
                         tr("Screenshot"), QString::fromLatin1(png.toBase64()));
    return true;
  }
  if (!mime->hasUrls() || !imageFiles(mime->urls()))
    return false;
  files(mime->urls(), side);
  return true;
}

namespace {
// Only native code constructs these. No client-supplied path or URL enters
// the QML image loader, and no workspace object goes to the decoder thread.
struct Preview {
  QString Root, Hash;
  bool Thumbnail;
  bool operator==(const Preview &) const = default;
};

QImage decode(const Preview &preview) {
  QDir dir(preview.Root);
  for (const auto &part : {QStringLiteral("."), QStringLiteral("attachments"),
                           QStringLiteral("images")}) {
    if (!dir.cd(part))
      return {};
    const QFileInfo info(dir.absolutePath());
    if (info.isSymLink() || info.isJunction())
      return {};
  }
  const QFileInfo info(dir.filePath(preview.Hash + ".png"));
  QFile file(info.absoluteFilePath());
  if (info.isSymLink() || info.isJunction() || !info.isFile() ||
      !file.open(QIODevice::ReadOnly) || file.size() > kImageStoredBytes)
    return {};
  // Check and display the same bytes. A valid but replaced PNG must not
  // masquerade as the attachment that was sent to the model.
  auto data = file.read(kImageStoredBytes + 1);
  if (data.size() > kImageStoredBytes ||
      QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() !=
          preview.Hash.toLatin1())
    return {};
  QBuffer source(&data);
  source.open(QIODevice::ReadOnly);
  QImageReader reader(&source, "png");
  reader.setAutoDetectImageFormat(false);
  const auto size = reader.size();
  if (size.isEmpty() || qMax(size.width(), size.height()) > kImageMaxSide)
    return {};
  const QSize thumbnail(320, 240);
  if (preview.Thumbnail && size.boundedTo(thumbnail) != size)
    reader.setScaledSize(
        size.scaled(thumbnail, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
  return reader.read();
}
} // namespace

QVariant ComposerImages::preview(const QString &root, const QString &sha,
                                 bool thumbnail) const {
  static const QRegularExpression hash(QStringLiteral("\\A[0-9a-f]{64}\\z"));
  if (root.isEmpty() || isRemotePath(root) || !hash.match(sha).hasMatch() ||
      Client.activeProject().value("imageRoot").toString() != root)
    return {};
  return QVariant::fromValue(Preview{root, sha, thumbnail});
}

AttachmentPreview::AttachmentPreview(QQuickItem *parent) : QQuickItem(parent) {
  setFlag(ItemHasContents);
  connect(this, &AttachmentPreview::requestChanged, this,
          &AttachmentPreview::load);
}

void AttachmentPreview::load() {
  const auto revision = ++Revision;
  Pixels = {};
  update();
  const auto *preview = get_if<Preview>(&std::as_const(Request));
  Loading = preview != nullptr;
  if (!preview) {
    emit statusChanged();
    return;
  }
  auto *watcher = new QFutureWatcher<QImage>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, revision] {
            watcher->deleteLater();
            if (revision != Revision)
              return;
            Pixels = watcher->result();
            Loading = false;
            NewTexture = true;
            update();
            emit statusChanged();
          });
  watcher->setFuture(QtConcurrent::run(decode, *preview));
  emit statusChanged();
}

void AttachmentPreview::geometryChange(const QRectF &geometry,
                                       const QRectF &old) {
  QQuickItem::geometryChange(geometry, old);
  if (geometry.size() != old.size())
    update();
}

QSGNode *AttachmentPreview::updatePaintNode(QSGNode *old,
                                            UpdatePaintNodeData *) {
  auto *node = static_cast<QSGImageNode *>(old);
  if (Pixels.isNull() || NewTexture) {
    delete node;
    node = nullptr;
  }
  if (Pixels.isNull())
    return nullptr;
  // Zoom changes only the destination rectangle, never the texture size.
  if (!node) {
    auto *texture = window()->createTextureFromImage(Pixels);
    if (!texture)
      return nullptr;
    node = window()->createImageNode();
    node->setOwnsTexture(true);
    node->setTexture(texture);
    node->setFiltering(QSGTexture::Linear);
    NewTexture = false;
  }
  QRectF target(QPointF(),
                QSizeF(Pixels.size()).scaled(size(), Qt::KeepAspectRatio));
  target.moveCenter(boundingRect().center());
  node->setRect(target);
  return node;
}
} // namespace neverd::harness
