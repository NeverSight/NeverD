//===- SignatureDownload.h - Download the signature library ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Download the standalone signature archive into the user data directory.
/// The archive is written beside that directory, checked when a digest is
/// available, extracted into a sibling folder and renamed into place. Nothing
/// is written inside a macOS application bundle.
//===----------------------------------------------------------------------===//

#pragma once

#include "neverd/sigs/SignatureInstall.h"
#include "neverd/support/Checksum.h"

#include <QElapsedTimer>
#include <QNetworkRequest>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <memory>

class QNetworkAccessManager;
class QNetworkReply;

namespace neverd::gui {

class SignatureDownload final : public QObject {
  Q_OBJECT
public:
  explicit SignatureDownload(QNetworkAccessManager *network = nullptr,
                             QObject *parent = nullptr);
  ~SignatureDownload() override;

  void start();
  void cancel();
  bool running() const { return running_; }

signals:
  void progress(qint64 received, qint64 total);
  void installed(const QString &path);
  void failed(const QString &message);

private:
  void fetchReleases();
  void finishReleases();
  void beginResolvedDownload(const std::string &releasesJSON);
  void fetchSums();
  void fetchArchive();
  void consume();
  void finishSums();
  void finishArchive();
  void fail(const QString &message);
  QNetworkRequest githubRequest(const QUrl &url, bool json) const;

  QNetworkAccessManager *network_;
  QPointer<QNetworkReply> reply_;
  std::unique_ptr<neverd::support::Sha256FileWriter> file_;
  QString sums_;
  QString archivePath_;
  QString destination_;
  neverd::sigs::SignatureDownloadSource source_;
  bool running_ = false;
  bool fetchingSums_ = false;
  QElapsedTimer progressClock_;
};

} // namespace neverd::gui
