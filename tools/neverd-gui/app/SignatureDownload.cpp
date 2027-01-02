//===- SignatureDownload.cpp - Download the signature library -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SignatureDownload.h"

#include "../ResourceLimits.h"
#include "HashingDownload.h"

#include "neverd/sigs/SignatureInstall.h"
#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"

#ifndef NEVERD_VERSION_STRING
#define NEVERD_VERSION_STRING "3389.0.1"
#endif

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QtConcurrent/QtConcurrentRun>
#include <utility>

namespace neverd::gui {

SignatureDownload::SignatureDownload(QNetworkAccessManager *network,
                                     QObject *parent)
    : QObject(parent),
      network_(network ? network : new QNetworkAccessManager(this)) {}

SignatureDownload::~SignatureDownload() { cancel(); }

QNetworkRequest SignatureDownload::githubRequest(const QUrl &url,
                                                 bool json) const {
  QNetworkRequest Request(url);
  Request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                       QNetworkRequest::NoLessSafeRedirectPolicy);
  Request.setHeader(
      QNetworkRequest::UserAgentHeader,
      QString::fromStdString(
          neverd::sigs::signatureGitHubUserAgent(NEVERD_VERSION_STRING)));
  if (json)
    Request.setRawHeader("Accept", neverd::sigs::SignatureGitHubJSONAccept);
  return Request;
}

void SignatureDownload::setStage(Stage stage) {
  stage_ = stage;
  emit stageChanged(stage);
}

void SignatureDownload::start(const QString &destination) {
  if (running())
    return;
  const QFileInfo dest(destination);
  if (destination.isEmpty()) {
    emit failed(tr("Cannot resolve the signature directory."));
    return;
  }
  if (!QDir().mkpath(dest.absolutePath())) {
    emit failed(tr("Cannot create %1").arg(dest.absolutePath()));
    return;
  }
  destination_ = destination;
  sums_.clear();
  if (neverd::sigs::signatureDownloadNeedsReleaseQuery())
    fetchReleases();
  else
    beginResolvedDownload({});
}

void SignatureDownload::cancel() {
  // Once unpacking starts an atomic install runs to completion, even
  // when the user chooses to leave it in the background.
  if (stage_ == Stage::Installing)
    return;
  if (reply_) {
    reply_->disconnect(this);
    reply_->abort();
    reply_->deleteLater();
    reply_.clear();
  }
  if (file_) {
    file_->abort();
    file_.reset();
  } else if (!archivePath_.isEmpty()) {
    // A finished writer has handed us the file for verification.
    QFile::remove(archivePath_);
  }
  archivePath_.clear();
  stage_ = Stage::Idle;
}

void SignatureDownload::lookUpSize() {
  if (!neverd::sigs::signatureDownloadNeedsReleaseQuery()) {
    emit sizeKnown(0);
    return;
  }
  auto *reply = network_->get(githubRequest(
      QUrl(QString::fromStdString(neverd::sigs::signatureReleasesAPIURL())),
      true));
  connect(reply, &QNetworkReply::finished, this, [this, reply] {
    reply->deleteLater();
    qint64 size = 0;
    if (reply->error() == QNetworkReply::NoError) {
      const auto source = neverd::sigs::resolveSignatureDownload(
          NEVERD_VERSION_STRING, reply->readAll().toStdString());
      size = static_cast<qint64>(source.ArchiveSize);
    }
    emit sizeKnown(size);
  });
}

void SignatureDownload::fetchReleases() {
  reply_ = network_->get(githubRequest(
      QUrl(QString::fromStdString(neverd::sigs::signatureReleasesAPIURL())),
      true));
  connect(reply_, &QNetworkReply::finished, this,
          &SignatureDownload::finishReleases);
  setStage(Stage::Discovering);
}

void SignatureDownload::finishReleases() {
  auto *Reply = reply_.data();
  reply_.clear();
  if (!Reply)
    return;
  Reply->deleteLater();
  if (!running())
    return;
  std::string JSON;
  if (Reply->error() == QNetworkReply::NoError)
    JSON = Reply->readAll().toStdString();
  beginResolvedDownload(JSON);
}

void SignatureDownload::beginResolvedDownload(const std::string &releasesJSON) {
  source_ = neverd::sigs::resolveSignatureDownload(NEVERD_VERSION_STRING,
                                                   releasesJSON);
  fetchSums();
}

void SignatureDownload::fetchSums() {
  if (source_.SumsURL.empty())
    return fetchArchive();
  reply_ = network_->get(
      githubRequest(QUrl(QString::fromStdString(source_.SumsURL)), false));
  connect(reply_, &QNetworkReply::finished, this,
          &SignatureDownload::finishSums);
  setStage(Stage::Checksums);
}

void SignatureDownload::finishSums() {
  auto *Reply = reply_.data();
  reply_.clear();
  if (!Reply)
    return;
  Reply->deleteLater();
  if (!running())
    return;
  if (Reply->error() == QNetworkReply::NoError)
    sums_ = QString::fromUtf8(Reply->readAll());
  fetchArchive();
}

void SignatureDownload::fetchArchive() {
  archivePath_ = QFileInfo(destination_).absolutePath() + QLatin1Char('/') +
                 QString::fromStdString(source_.ArchiveName) +
                 QStringLiteral(".download");
  file_ = std::make_unique<neverd::support::Sha256FileWriter>(
      neverd::pathFromUTF8(archivePath_.toStdString()));
  if (!file_->ok()) {
    fail(tr("Cannot write %1").arg(archivePath_));
    return;
  }
  reply_ = network_->get(
      githubRequest(QUrl(QString::fromStdString(source_.ArchiveURL)), false));
  reply_->setReadBufferSize(neverd::limits::gui::kArchiveDownloadReadBytes);
  progressClock_.invalidate();
  connect(reply_, &QNetworkReply::readyRead, this, &SignatureDownload::consume);
  connect(reply_, &QNetworkReply::downloadProgress, this,
          [this](qint64 Received, qint64 Total) {
            if (Received > neverd::limits::gui::kSignatureDownloadMaxBytes ||
                Total > neverd::limits::gui::kSignatureDownloadMaxBytes) {
              fail(tr("The signature archive exceeds the download limit."));
              return;
            }
            const bool Done = Total > 0 && Received >= Total;
            if (!Done && progressClock_.isValid() &&
                progressClock_.elapsed() <
                    neverd::limits::gui::kDownloadProgressIntervalMs)
              return;
            progressClock_.restart();
            emit progress(Received, Total);
          });
  connect(reply_, &QNetworkReply::finished, this,
          &SignatureDownload::finishArchive);
  setStage(Stage::Downloading);
}

void SignatureDownload::consume() {
  if (!reply_ || !file_)
    return;
  if (!consumeReply(reply_, *file_))
    fail(tr("Cannot write %1").arg(archivePath_));
}

void SignatureDownload::finishArchive() {
  consume();
  auto *Reply = reply_.data();
  reply_.clear();
  if (!Reply)
    return;
  Reply->deleteLater();
  if (!running())
    return;
  std::string Actual;
  if (file_)
    Actual = file_->finishHex();
  file_.reset();
  const auto Status =
      Reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
  if (Reply->error() != QNetworkReply::NoError || (Status && Status != 200)) {
    fail(tr("Could not download signatures: %1")
             .arg(downloadErrorDetail(*Reply)));
    return;
  }
  const auto Expected = neverd::sigs::expectedSignatureDigest(
      sums_.toStdString(), source_.ArchiveName);
  if (Actual.empty()) {
    fail(tr("Cannot write %1").arg(archivePath_));
    return;
  }
  if (!Expected.empty() && Actual != Expected) {
    fail(tr("The signature archive SHA-256 does not match."));
    return;
  }
  // Unpacking a full signature tree can take much longer than the final
  // network chunk. Do not block painting or retain the dialog in the job.
  using Result = std::pair<bool, std::string>;
  auto *install = new QFutureWatcher<Result>(this);
  connect(install, &QFutureWatcher<Result>::finished, this, [this, install] {
    const auto [ok, error] = install->result();
    install->deleteLater();
    stage_ = Stage::Idle;
    if (ok) {
      emit installed(destination_);
      return;
    }
    auto message = tr("Cannot install signatures in %1.").arg(destination_);
    if (!error.empty())
      message += QLatin1Char('\n') + QString::fromStdString(error);
    emit failed(message);
  });
  setStage(Stage::Installing);
  install->setFuture(QtConcurrent::run(
      [archive = std::exchange(archivePath_, {}), destination = destination_] {
        std::string error;
        const bool installed = neverd::sigs::installSignatureArchive(
            neverd::pathFromUTF8(archive.toStdString()),
            neverd::pathFromUTF8(destination.toStdString()), error);
        QFile::remove(archive);
        return Result{installed, std::move(error)};
      }));
}

void SignatureDownload::fail(const QString &message) {
  cancel();
  emit failed(message);
}

} // namespace neverd::gui
