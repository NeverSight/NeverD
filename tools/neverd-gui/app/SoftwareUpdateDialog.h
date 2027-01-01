//===- SoftwareUpdateDialog.h - Check, download and apply updates -*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The workbench Software Update dialog: check, notes, download progress and
/// the install or release-page action for the detected install mode.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_SOFTWAREUPDATEDIALOG_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_SOFTWAREUPDATEDIALOG_H

#include "WrappingDialog.h"

#include "neverd/support/Checksum.h"
#include "neverd/update/Update.h"

#include <QElapsedTimer>
#include <QString>
#include <QTimer>
#include <memory>
#include <optional>

class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class QTextBrowser;

namespace neverd::gui {

class SoftwareUpdateDialog final : public WrappingDialog {
  Q_OBJECT
public:
  explicit SoftwareUpdateDialog(
      QWidget *parent = nullptr, QNetworkAccessManager *network = nullptr,
      std::optional<neverd::update::InstallMode> mode = std::nullopt);

  void startCheck(bool manual);
  const neverd::update::UpdateRelease *available() const {
    return available_ ? &*available_ : nullptr;
  }
  /// Digest of the downloaded package after successful verification.
  QString verifiedDownloadDigest() const {
    return state_ == State::Downloaded ? downloadDigest_ : QString();
  }

signals:
  void updateAvailable(const QString &releaseId);
  void upToDate();
  void installRequested(const QString &packagePath);

private:
  enum class State {
    Idle,
    Checking,
    UpToDate,
    Ready,
    Downloading,
    Downloaded,
    Failed
  };

  void changeEvent(QEvent *event) override;
  void alignSummary();
  void setState(State state);
  void fetchManifest();
  void fetchReleases();
  void handlePayload(const QByteArray &body, bool fromManifest);
  void showRelease();
  void showUpToDate();
  void fail(const QString &message);
  void download();
  void cancelDownload();
  void verifyDownload();
  void applyOrOpen();
  void copyInstallCommand();
  void skipVersion();
  void updateProgress(qint64 received, qint64 total);
  bool consumeDownload();
  void beginInstallModeDetect();
  void ensureInstallMode();
  QString installModeLabel() const;
  QString downloadDirectory() const;
  QString installCommand() const;
  bool skipped(const QString &tag) const;

  QNetworkAccessManager *network_;
  QNetworkReply *reply_ = nullptr;
  QLabel *versions_ = nullptr;
  QLabel *detail_ = nullptr;
  QLabel *status_ = nullptr;
  QLabel *progressText_ = nullptr;
  QTextBrowser *notes_ = nullptr;
  QProgressBar *progress_ = nullptr;
  QPushButton *primary_ = nullptr;
  QPushButton *later_ = nullptr;
  QPushButton *skip_ = nullptr;
  QPushButton *retry_ = nullptr;
  QPushButton *cancel_ = nullptr;
  QPushButton *copyCommand_ = nullptr;
  neverd::update::InstallMode mode_ = neverd::update::InstallMode::Unknown;
  std::optional<neverd::update::UpdateRelease> available_;
  QString packagePath_;
  QString sumsUrl_;
  QString downloadDigest_;
  State state_ = State::Idle;
  bool manual_ = true;
  bool modeReady_ = false;
  bool modeDetectStarted_ = false;
  QTimer copyFeedback_;
  QElapsedTimer speedClock_;
  QElapsedTimer progressClock_;
  qint64 lastReceived_ = 0;
  qint64 lastProgressMs_ = 0;
  qint64 smoothedSpeed_ = 0;
  std::unique_ptr<neverd::support::Sha256FileWriter> downloadFile_;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_SOFTWAREUPDATEDIALOG_H
