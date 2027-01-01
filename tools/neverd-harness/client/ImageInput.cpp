//===- ImageInput.cpp - Clipboard and dropped image input -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The clients decode local images. The runtime owns storage.
//===----------------------------------------------------------------------===//
#include "ImageInput.h"

#include "Config.h"
#include "platform/AppPaths.h"

#include <QApplicationStatic>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QPainter>
#include <QRegularExpression>
#include <QtEndian>
#include <cmath>

namespace neverd::harness {
bool imageFiles(const QList<QUrl> &urls) {
  if (urls.isEmpty())
    return false;
  static const QStringList types{"png", "jpg", "jpeg", "webp", "gif", "bmp"};
  for (const auto &url : urls)
    if (!url.isLocalFile() || isRemotePath(url.toString()) ||
        !types.contains(QFileInfo(url.toLocalFile()).suffix().toLower()))
      return false;
  return true;
}
namespace {
// A long transcript can expose dozens of thumbnails at once. Limit full
// resolution decodes independently of the machine's logical core count.
struct DecodePool final : QThreadPool {
  DecodePool() { setMaxThreadCount(2); }
};
Q_APPLICATION_STATIC(DecodePool, Decoders)

bool bounded(QSize size) {
  return size.width() > 0 && size.height() > 0 &&
         qint64(size.width()) * size.height() <= kImageInputPixels;
}
} // namespace

QThreadPool *imageDecodePool() { return Decoders(); }

QByteArray imagePng(QImage image, QString &error) {
  if (image.isNull() || !bounded(image.size())) {
    error = QCoreApplication::translate(
        "neverd::harness::ComposerImages",
        "This image cannot be read or is too large.");
    return {};
  }
  // Paint into a new image so clipboard metadata, camera tags and source
  // paths never enter the project or the model request.
  if (qMax(image.width(), image.height()) > kImageMaxSide)
    image = image.scaled(kImageMaxSide, kImageMaxSide, Qt::KeepAspectRatio,
                         Qt::SmoothTransformation);
  QImage clean(image.size(), QImage::Format_RGBA8888);
  if (clean.isNull()) {
    error = QCoreApplication::translate("neverd::harness::ComposerImages",
                                        "Unable to encode this image.");
    return {};
  }
  {
    QPainter painter(&clean);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.drawImage(clean.rect(), image);
  }
  QByteArray png;
  for (;;) {
    png.clear();
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    if (!clean.save(&buffer, "PNG")) {
      error = QCoreApplication::translate("neverd::harness::ComposerImages",
                                          "Unable to encode this image.");
      return {};
    }
    if (png.size() <= kImageStoredBytes)
      break;
    const auto ratio =
        qMin(0.85, std::sqrt(double(kImageStoredBytes) / double(png.size())));
    clean = clean.scaled(qMax(1, int(clean.width() * ratio)),
                         qMax(1, int(clean.height() * ratio)),
                         Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
  }
  return png;
}
QByteArray imageFilePng(const QUrl &url, QString &error) {
  if (!imageFiles({url})) {
    error = QCoreApplication::translate(
        "neverd::harness::ComposerImages",
        "Choose local PNG, JPEG, WebP, GIF or BMP images.");
    return {};
  }
  const QFileInfo info(url.toLocalFile());
  QImageReader reader(info.absoluteFilePath());
  reader.setAutoTransform(true);
  reader.setDecideFormatFromContent(true);
  if (!info.isFile() || info.size() > kImageSourceBytes ||
      !QList<QByteArray>{"png", "jpeg", "webp", "gif", "bmp"}.contains(
          reader.format().toLower()) ||
      !bounded(reader.size()) ||
      (reader.supportsAnimation() && reader.imageCount() > 1)) {
    error = QCoreApplication::translate(
                "neverd::harness::ComposerImages",
                "Unsupported, animated or oversized image: %1")
                .arg(info.fileName());
    return {};
  }
  return imagePng(reader.read(), error);
}

QByteArray storedImagePng(const QString &root, const QVariantMap &reference) {
  static const QRegularExpression hash(QStringLiteral("\\A[0-9a-f]{64}\\z"));
  const auto sha = reference.value("sha256").toString();
  const auto bytes = reference.value("bytes").toLongLong();
  const auto width = reference.value("width").toUInt();
  const auto height = reference.value("height").toUInt();
  if (reference.value("kind") != "image" ||
      reference.value("mimeType") != "image/png" || !width || !height ||
      width > kImageMaxSide || height > kImageMaxSide || bytes < 45 ||
      bytes > kImageStoredBytes || !QDir::isAbsolutePath(root) ||
      isRemotePath(root) || !hash.match(sha).hasMatch())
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
  const QFileInfo info(dir.filePath(sha + ".png"));
  if (info.isSymLink() || info.isJunction() || !info.isFile() ||
      info.size() != bytes)
    return {};
  QFile file(info.absoluteFilePath());
  if (!file.open(QIODevice::ReadOnly))
    return {};
  auto data = file.read(bytes + 1);
  if (data.size() != bytes || !data.startsWith("\x89PNG\r\n\x1a\n") ||
      data.mid(12, 4) != "IHDR" ||
      qFromBigEndian<quint32>(data.constData() + 16) != width ||
      qFromBigEndian<quint32>(data.constData() + 20) != height ||
      QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex() !=
          sha.toLatin1())
    return {};
  return data;
}
} // namespace neverd::harness
