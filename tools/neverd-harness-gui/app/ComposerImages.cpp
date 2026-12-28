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

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QMimeData>
#include <QRegularExpression>
#include <algorithm>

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
QUrl ComposerImages::fileUrl(const QString &root, const QString &sha) const {
  static const QRegularExpression hash(QStringLiteral("\\A[0-9a-f]{64}\\z"));
  if (root.isEmpty() || isRemotePath(root) || !hash.match(sha).hasMatch() ||
      Client.activeProject().value("imageRoot").toString() != root)
    return {};
  QDir dir(root);
  for (const auto &part : {QStringLiteral("."), QStringLiteral("attachments"),
                           QStringLiteral("images")}) {
    if (!dir.cd(part))
      return {};
    const QFileInfo info(dir.absolutePath());
    if (info.isSymLink() || info.isJunction())
      return {};
  }
  const QFileInfo file(dir.filePath(sha + ".png"));
  if (file.isSymLink() || file.isJunction() || !file.isFile() ||
      file.size() > kImageStoredBytes)
    return {};
  return QUrl::fromLocalFile(file.absoluteFilePath());
}
} // namespace neverd::harness
