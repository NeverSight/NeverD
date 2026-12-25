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

#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>

class QNetworkAccessManager;
class QNetworkReply;
class QFile;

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
  void fetchSums();
  void fetchArchive();
  void consume();
  void finishSums();
  void finishArchive();
  void fail(const QString &message);

  QNetworkAccessManager *network_;
  QPointer<QNetworkReply> reply_;
  QFile *file_ = nullptr;
  QString sums_;
  QString archivePath_;
  QString destination_;
  bool running_ = false;
  bool fetchingSums_ = false;
};

} // namespace neverd::gui
