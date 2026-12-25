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

#include "neverd/update/Update.h"

#include <QDialog>
#include <QElapsedTimer>
#include <QString>
#include <optional>

class QLabel;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class QTextBrowser;

namespace neverd::gui {

class SoftwareUpdateDialog final : public QDialog {
  Q_OBJECT
public:
  explicit SoftwareUpdateDialog(
      QWidget *parent = nullptr, QNetworkAccessManager *network = nullptr,
      std::optional<neverd::update::InstallMode> mode = std::nullopt);

  void startCheck(bool manual);
  const neverd::update::UpdateRelease *available() const {
    return available_ ? &*available_ : nullptr;
  }

signals:
  void updateAvailable(const QString &releaseId);
  void upToDate();
  void installRequested(const QString &packagePath);

private:
  enum class State { Idle, Checking, Ready, Downloading, Downloaded, Failed };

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
  State state_ = State::Idle;
  bool manual_ = true;
  QElapsedTimer speedClock_;
  qint64 lastReceived_ = 0;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_SOFTWAREUPDATEDIALOG_H
