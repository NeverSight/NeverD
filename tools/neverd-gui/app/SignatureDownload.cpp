//===- SignatureDownload.cpp - Download the signature library -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SignatureDownload.h"

#include "../ResourceLimits.h"

#include "neverd/sigs/SignatureInstall.h"

#ifndef NEVERD_VERSION_STRING
#define NEVERD_VERSION_STRING "3389.0.1"
#endif

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>

namespace neverd::gui {
namespace {

QString fromPath(const std::filesystem::path &Path) {
  const auto UTF8 = Path.u8string();
  return QString::fromUtf8(reinterpret_cast<const char *>(UTF8.data()),
                           static_cast<int>(UTF8.size()));
}

QString fileSHA256(const QString &Path) {
  QFile File(Path);
  if (!File.open(QIODevice::ReadOnly))
    return {};
  QCryptographicHash Hash(QCryptographicHash::Sha256);
  if (!Hash.addData(&File))
    return {};
  return QString::fromLatin1(Hash.result().toHex());
}

} // namespace

SignatureDownload::SignatureDownload(QNetworkAccessManager *network,
                                     QObject *parent)
    : QObject(parent),
      network_(network ? network : new QNetworkAccessManager(this)) {}

SignatureDownload::~SignatureDownload() { cancel(); }

void SignatureDownload::start() {
  cancel();
  destination_ = fromPath(neverd::sigs::signatureInstallDirectory());
  if (destination_.isEmpty()) {
    emit failed(tr("Cannot resolve the user signature directory."));
    return;
  }
  const QFileInfo Dest(destination_);
  if (!QDir().mkpath(Dest.absolutePath())) {
    emit failed(tr("Cannot create %1").arg(Dest.absolutePath()));
    return;
  }
  running_ = true;
  fetchSums();
}

void SignatureDownload::cancel() {
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
    reply_->deleteLater();
    reply_.clear();
  }
  if (file_) {
    file_->close();
    file_->remove();
    file_->deleteLater();
    file_ = nullptr;
  }
  running_ = false;
  fetchingSums_ = false;
}

void SignatureDownload::fetchSums() {
  fetchingSums_ = true;
  QNetworkRequest Request(
      QUrl(QString::fromStdString(
          neverd::sigs::signatureSumsURL(NEVERD_VERSION_STRING))));
  Request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  reply_ = network_->get(Request);
  connect(reply_, &QNetworkReply::finished, this,
          &SignatureDownload::finishSums);
}

void SignatureDownload::finishSums() {
  auto *Reply = reply_.data();
  reply_.clear();
  if (!Reply)
    return;
  Reply->deleteLater();
  if (!running_)
    return;
  if (Reply->error() == QNetworkReply::NoError)
    sums_ = QString::fromUtf8(Reply->readAll());
  fetchingSums_ = false;
  fetchArchive();
}

void SignatureDownload::fetchArchive() {
  const auto Name = neverd::sigs::signatureArchiveName(NEVERD_VERSION_STRING);
  archivePath_ = QFileInfo(destination_).absolutePath() + QLatin1Char('/') +
                 QString::fromStdString(Name) + QStringLiteral(".download");
  file_ = new QFile(archivePath_, this);
  if (!file_->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
    fail(tr("Cannot write %1").arg(archivePath_));
    return;
  }
  QNetworkRequest Request(QUrl(
      QString::fromStdString(
          neverd::sigs::signatureArchiveURL(NEVERD_VERSION_STRING))));
  Request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  reply_ = network_->get(Request);
  connect(reply_, &QNetworkReply::readyRead, this, &SignatureDownload::consume);
  connect(reply_, &QNetworkReply::downloadProgress, this,
          [this](qint64 Received, qint64 Total) {
            if (Received > neverd::limits::gui::kSignatureDownloadMaxBytes ||
                Total > neverd::limits::gui::kSignatureDownloadMaxBytes) {
              fail(tr("The signature archive exceeds the download limit."));
              return;
            }
            emit progress(Received, Total);
          });
  connect(reply_, &QNetworkReply::finished, this,
          &SignatureDownload::finishArchive);
}

void SignatureDownload::consume() {
  if (!reply_ || !file_)
    return;
  const auto Bytes = reply_->readAll();
  if (file_->write(Bytes) != Bytes.size())
    fail(tr("Cannot write %1").arg(archivePath_));
}

void SignatureDownload::finishArchive() {
  consume();
  auto *Reply = reply_.data();
  reply_.clear();
  if (!Reply)
    return;
  Reply->deleteLater();
  if (!running_)
    return;
  if (file_) {
    file_->close();
  }
  if (Reply->error() != QNetworkReply::NoError) {
    fail(Reply->errorString());
    return;
  }
  const auto Status =
      Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (Status && Status != 200) {
    fail(tr("The signature download failed with HTTP %1.").arg(Status));
    return;
  }
  const auto Name = neverd::sigs::signatureArchiveName(NEVERD_VERSION_STRING);
  const auto Expected = neverd::sigs::expectedSignatureDigest(
      sums_.toStdString(), Name);
  if (!Expected.empty()) {
    const auto Actual = fileSHA256(archivePath_).toStdString();
    if (Actual != Expected) {
      fail(tr("The signature archive SHA-256 does not match."));
      return;
    }
  }
  std::string Error;
  const auto Archive =
      std::filesystem::u8path(archivePath_.toUtf8().constData());
  const auto Destination =
      std::filesystem::u8path(destination_.toUtf8().constData());
  if (!neverd::sigs::installSignatureArchive(Archive, Destination, Error)) {
    fail(QString::fromStdString(Error));
    return;
  }
  QFile::remove(archivePath_);
  running_ = false;
  if (file_) {
    file_->deleteLater();
    file_ = nullptr;
  }
  emit installed(destination_);
}

void SignatureDownload::fail(const QString &message) {
  const bool WasRunning = running_;
  cancel();
  if (WasRunning)
    emit failed(message);
}

} // namespace neverd::gui
