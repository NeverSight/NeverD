//===- SignatureDownload.h - Download the signature library ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Download to the selected library's parent directory, verify the digest
/// when provided, then unpack and publish the tree off the GUI thread.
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

  enum class Stage { Idle, Discovering, Checksums, Downloading, Installing };
  Q_ENUM(Stage)
  void start(const QString &destination);
  void cancel();
  Stage stage() const { return stage_; }
  bool running() const { return stage_ != Stage::Idle; }
  /// Asks the release listing how large the signature archive is, without
  /// downloading it; reports 0 when the listing does not say.
  void lookUpSize();

signals:
  void sizeKnown(qint64 bytes);
  void stageChanged(Stage stage);
  void progress(qint64 received, qint64 total);
  void installed(const QString &path);
  void failed(const QString &message);

private:
  void setStage(Stage stage);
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
  Stage stage_ = Stage::Idle;
  QElapsedTimer progressClock_;
};

} // namespace neverd::gui
