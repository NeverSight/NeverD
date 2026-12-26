//===- HarnessUpdate.h - Shared NeverD update check for Harness -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Harness entry point for the shared NeverD updater. Checks, downloads and
/// applies through the Qt-free update core and the workbench settings store.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GUI_APP_HARNESSUPDATE_H
#define NEVERD_TOOLS_HARNESS_GUI_APP_HARNESSUPDATE_H

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <QObject>
#include <QString>
#include <memory>
#include <optional>

class QNetworkAccessManager;
class QNetworkReply;

namespace neverd::harness {

class HarnessUpdate final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY changed)
  Q_PROPERTY(QString availableReleaseId READ availableReleaseId NOTIFY changed)
  Q_PROPERTY(QString status READ status NOTIFY changed)
  Q_PROPERTY(QString currentReleaseId READ currentReleaseId CONSTANT)
  Q_PROPERTY(QString installMode READ installMode NOTIFY changed)
  Q_PROPERTY(QString channel READ channel NOTIFY changed)
  Q_PROPERTY(bool autoCheck READ autoCheck WRITE setAutoCheck NOTIFY changed)
  Q_PROPERTY(bool busy READ busy NOTIFY changed)
  Q_PROPERTY(bool failed READ failed NOTIFY changed)
  Q_PROPERTY(QString packagePath READ packagePath NOTIFY changed)
  Q_PROPERTY(QString installCommand READ installCommand NOTIFY changed)
  Q_PROPERTY(QString releaseUrl READ releaseUrl NOTIFY changed)

public:
  explicit HarnessUpdate(QObject *parent = nullptr,
                         QNetworkAccessManager *network = nullptr);

  bool updateAvailable() const { return available_; }
  QString availableReleaseId() const { return availableReleaseId_; }
  QString status() const { return status_; }
  QString currentReleaseId() const;
  QString installMode() const;
  QString channel() const;
  bool autoCheck() const;
  void setAutoCheck(bool enabled);
  bool busy() const { return state_ == State::Busy; }
  bool failed() const { return state_ == State::Failed; }
  QString packagePath() const { return packagePath_; }
  QString installCommand() const { return installCommand_; }
  QString releaseUrl() const { return releaseUrl_; }

  Q_INVOKABLE void setChannel(const QString &channel);
  Q_INVOKABLE void check(bool manual);
  Q_INVOKABLE void downloadAndApply();
  Q_INVOKABLE void skipAvailable();
  Q_INVOKABLE void copyInstallCommand();
  Q_INVOKABLE void maybeCheckAtStartup();

signals:
  void changed();
  void checkFinished(bool newer);

private:
  enum class State { Idle, Busy, Failed };
  void clearOffer();
  void setStatus(const QString &text, State state = State::Idle);
  void fetchManifest();
  void fetchReleases();
  void handlePayload(const QByteArray &body, bool fromManifest);
  void verifyDownload();
  void applyVerified();
  bool consumeDownload();
  void beginInstallModeDetect();
  void ensureInstallMode();
  QString cacheDirectory() const;
  neverd::update::Channel selectedChannel() const;
  bool skipped(const QString &tag) const;

  QNetworkAccessManager *network_;
  QNetworkReply *reply_ = nullptr;
  neverd::update::InstallMode mode_ = neverd::update::InstallMode::Unknown;
  bool modeReady_ = false;
  bool modeDetectStarted_ = false;
  QString downloadDigest_;
  std::unique_ptr<neverd::support::Sha256FileWriter> downloadFile_;
  std::optional<neverd::update::UpdateRelease> release_;
  bool available_ = false;
  State state_ = State::Idle;
  bool manual_ = true;
  bool startupStarted_ = false;
  QString availableReleaseId_;
  QString status_;
  QString packagePath_;
  QString installCommand_;
  QString releaseUrl_;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_GUI_APP_HARNESSUPDATE_H
