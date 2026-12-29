//===- ComposerImages.cpp - Clipboard and dropped image input -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The GUI owns clipboard access and image decoding. The runtime owns storage.
//===----------------------------------------------------------------------===//
#include "ComposerImages.h"

#include "client/ImageInput.h"
#include "client/WorkspaceClient.h"

#include <QBuffer>
#include <QClipboard>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImageReader>
#include <QMimeData>
#include <QQuickWindow>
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
// Only the active project's composer can issue a preview. Keep the complete
// reference for the same checks as Attach again and the terminal.
struct Preview {
  QString Root;
  QVariantMap Reference;
  bool Thumbnail;
  bool operator==(const Preview &) const = default;
};

QImage decode(const Preview &preview) {
  auto png = storedImagePng(preview.Root, preview.Reference);
  if (png.isEmpty())
    return {};
  QBuffer source(&png);
  source.open(QIODevice::ReadOnly);
  QImageReader reader(&source, "png");
  reader.setAutoDetectImageFormat(false);
  const auto size = reader.size();
  const QSize thumbnail(320, 240);
  if (preview.Thumbnail && size.boundedTo(thumbnail) != size)
    reader.setScaledSize(
        size.scaled(thumbnail, Qt::KeepAspectRatio).expandedTo(QSize(1, 1)));
  return reader.read();
}
} // namespace

QVariant ComposerImages::preview(const QString &root, const QVariantMap &ref,
                                 bool thumbnail) const {
  if (root.isEmpty() ||
      Client.activeProject().value("imageRoot").toString() != root)
    return {};
  return QVariant::fromValue(Preview{root, ref, thumbnail});
}
bool ComposerImages::reuse(const QString &root, const QVariantMap &ref,
                           bool side) {
  if (Client.activeProject().value("imageRoot").toString() != root)
    return false;
  const auto png = storedImagePng(root, ref);
  if (png.isEmpty()) {
    emit Client.operationError(QCoreApplication::translate(
        "ImageAttachments",
        "An attached image is missing or changed. Remove it "
        "and attach it again."));
    return false;
  }
  return Client.attachImage(Client.activeId(), sessionId(side), side,
                            ref.value("title").toString(),
                            QString::fromLatin1(png.toBase64()));
}

AttachmentPreview::AttachmentPreview() {
  setFlag(ItemHasContents);
  connect(this, &AttachmentPreview::requestChanged, this,
          &AttachmentPreview::reload);
}

void AttachmentPreview::reload() {
  const auto generation = ++Generation;
  Image = {};
  Replace = true;
  const auto *preview = get_if<Preview>(&std::as_const(Request));
  Loading = preview != nullptr;
  update();
  if (!preview) {
    emit statusChanged();
    return;
  }
  auto *watcher = new QFutureWatcher<QImage>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, generation] {
            watcher->deleteLater();
            // A recycled delegate can already be showing another conversation.
            if (Generation != generation)
              return;
            Image = watcher->result();
            Loading = false;
            Replace = true;
            update();
            emit statusChanged();
          });
  watcher->setFuture(QtConcurrent::run(imageDecodePool(), decode, *preview));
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
  // Zoom changes only the destination rectangle, never the texture size.
  if (Replace) {
    delete old;
    old = nullptr;
    Replace = false;
  }
  if (Image.isNull())
    return nullptr;
  auto *node = static_cast<QSGImageNode *>(old);
  if (!node) {
    auto *texture = window()->createTextureFromImage(Image);
    if (!texture)
      return nullptr;
    node = window()->createImageNode();
    node->setOwnsTexture(true);
    node->setTexture(texture);
    node->setFiltering(QSGTexture::Linear);
  }
  const auto fitted = QSizeF(Image.size()).scaled(size(), Qt::KeepAspectRatio);
  node->setRect(QRectF((width() - fitted.width()) / 2,
                       (height() - fitted.height()) / 2, fitted.width(),
                       fitted.height()));
  return node;
}
} // namespace neverd::harness
