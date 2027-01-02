//===- SoftwareUpdateDialog.cpp - Check, download and apply updates -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SoftwareUpdateDialog.h"

#include "../Config.h"
#include "../ResourceLimits.h"
#include "DialogReturnKey.h"
#include "FlowLayout.h"
#include "HashingDownload.h"
#include "Icons.h"
#include "SettingsKeys.h"
#include "SingleLineHintLabel.h"
#include "Theme.h"
#include "UpdateSettings.h"
#include "WorkbenchStyle.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"

#include <QAbstractTextDocumentLayout>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSizePolicy>
#include <QStyle>
#include <QTextBrowser>
#include <QTextDocument>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <QtMath>
#include <algorithm>

namespace neverd::gui {
namespace {

namespace config = ::neverd::limits::gui_config;

QString formatBytes(qint64 bytes) {
  if (bytes < 0)
    return SoftwareUpdateDialog::tr("unknown size");
  return QLocale().formattedDataSize(bytes);
}

} // namespace

SoftwareUpdateDialog::SoftwareUpdateDialog(
    QWidget *parent, QNetworkAccessManager *network,
    std::optional<update::InstallMode> mode)
    : WrappingDialog(parent),
      network_(network ? network : new QNetworkAccessManager(this)),
      mode_(mode ? *mode : update::InstallMode::Unknown),
      modeReady_(mode.has_value()) {
  if (!modeReady_)
    beginInstallModeDetect();
  setObjectName(QStringLiteral("softwareUpdateDialog"));
  setWindowTitle(tr("Software Update"));
  auto *layout = new QVBoxLayout(this);
  layout->setHorizontalSizeConstraint(QLayout::SetMinimumSize);
  const int margin = config::kPdbPromptDialogMargin;
  layout->setContentsMargins(margin, margin, margin, margin);
  layout->setSpacing(config::kPdbPromptDialogGroupSpacing);

  auto *summary = new QVBoxLayout;
  summary->setSpacing(config::kPdbPromptDialogLineSpacing);
  layout->addLayout(summary);
  status_ = new QLabel(this);
  status_->setObjectName(QStringLiteral("updateStatus"));
  status_->setWordWrap(true);
  status_->setTextFormat(Qt::PlainText);
  status_->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                   Qt::TextSelectableByKeyboard);
  summary->addWidget(status_);

  // Keep the version pair together at the leading edge. Give the build
  // details their own line only when the two no longer fit side by side.
  auto *release = new FlowLayout;
  release->setSpacing(config::kPdbPromptDialogLineSpacing);
  release->setHorizontalSpacing(margin);
  summary->addLayout(release);
  versions_ = new SingleLineHintLabel(this);
  versions_->setObjectName(QStringLiteral("updateVersions"));
  versions_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  release->addWidget(versions_);

  detail_ = new SingleLineHintLabel(this);
  detail_->setObjectName(QStringLiteral("updateDetail"));
  detail_->setProperty("statusLine", true);
  detail_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
  detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  release->addWidget(detail_);

  notes_ = new QTextBrowser(this);
  notes_->setObjectName(QStringLiteral("updateNotes"));
  notes_->setProperty("readPanel", true);
  notes_->setFrameStyle(QFrame::NoFrame);
  notes_->document()->setDocumentMargin(config::kPdbPromptDialogGroupSpacing);
  const auto fitNotes = [this](const QSizeF &size) {
    const int line = notes_->fontMetrics().lineSpacing();
    const int inset = 2 * config::kPdbPromptDialogGroupSpacing;
    notes_->setMinimumHeight(
        2 * notes_->frameWidth() +
        std::clamp(qCeil(size.height()), 2 * line + inset, 9 * line + inset));
  };
  fitNotes({});
  connect(notes_->document()->documentLayout(),
          &QAbstractTextDocumentLayout::documentSizeChanged, this, fitNotes);
  layout->addWidget(notes_, 1);

  auto *transfer = new QVBoxLayout;
  transfer->setSpacing(config::kPdbPromptDialogLineSpacing);
  layout->addLayout(transfer);
  progress_ = new QProgressBar(this);
  progress_->setObjectName(QStringLiteral("updateProgress"));
  progress_->setTextVisible(false);
  progress_->setFixedHeight(config::kPdbPromptDialogProgressHeight);
  transfer->addWidget(progress_);

  progressText_ = new QLabel(this);
  progressText_->setObjectName(QStringLiteral("updateProgressText"));
  progressText_->setProperty("statusLine", true);
  progressText_->setTextFormat(Qt::PlainText);
  progressText_->setWordWrap(true);
  transfer->addWidget(progressText_);
  alignSummary();

  auto *buttons = new FlowLayout;
  buttons->setSpacing(config::kPdbPromptDialogGroupSpacing);
  skip_ = new QPushButton(tr("Skip this version"), this);
  skip_->setObjectName(QStringLiteral("updateSkip"));
  later_ = new QPushButton(this);
  later_->setObjectName(QStringLiteral("updateLater"));
  retry_ = new QPushButton(tr("Retry"), this);
  retry_->setObjectName(QStringLiteral("updateRetry"));
  cancel_ = new QPushButton(tr("Cancel"), this);
  cancel_->setObjectName(QStringLiteral("updateCancel"));
  copyCommand_ = new QPushButton(tr("Copy Install Command"), this);
  copyCommand_->setObjectName(QStringLiteral("updateCopyCommand"));
  primary_ = new QPushButton(tr("Download"), this);
  primary_->setObjectName(QStringLiteral("updatePrimary"));
  styleCommandButton(*copyCommand_, QStringLiteral("copy"));
  buttons->addItem(leadingCommandItem(*skip_));
  buttons->addWidget(copyCommand_);
  // Let supplementary commands wrap first. Keep the final choice together
  // and aligned to the reading edge even when it needs a separate row.
  auto *choice = new QHBoxLayout;
  // Share the tallest button's height. Centring fixed odd and even heights
  // independently can put their integer centres on different pixels.
  for (auto *button : {later_, retry_, cancel_, primary_}) {
    auto policy = button->sizePolicy();
    policy.setVerticalPolicy(QSizePolicy::Minimum);
    button->setSizePolicy(policy);
    choice->addWidget(button);
  }
  buttons->addLayout(choice);
  buttons->setAlignment(choice, Qt::AlignTrailing);
  // Keep the status and version together when retrying in a window
  // previously enlarged for long release notes.
  layout->addStretch();
  layout->addLayout(buttons);

  leaveWithoutDefaultButton(*this);
  showAsMainAction(*primary_);
  showAsMainAction(*retry_);
  copyFeedback_.setSingleShot(true);
  connect(later_, &QPushButton::clicked, this, &QDialog::reject);
  connect(skip_, &QPushButton::clicked, this,
          &SoftwareUpdateDialog::skipVersion);
  connect(retry_, &QPushButton::clicked, this, [this] { startCheck(true); });
  connect(cancel_, &QPushButton::clicked, this,
          &SoftwareUpdateDialog::cancelDownload);
  connect(copyCommand_, &QPushButton::clicked, this,
          &SoftwareUpdateDialog::copyInstallCommand);
  connect(primary_, &QPushButton::clicked, this, [this] {
    if (state_ == State::Downloaded)
      applyOrOpen();
    else if (state_ == State::Ready)
      download();
    else if (primary_->text() == tr("Open Release Page"))
      applyOrOpen();
  });

  setState(State::Idle);
  resize(config::kPdbPromptDialogDialogWidth + 80, minimumSizeHint().height());
}

void SoftwareUpdateDialog::startCheck(bool manual) {
  if (state_ == State::Checking || state_ == State::Downloading) {
    manual_ |= manual;
    return;
  }
  manual_ = manual;
  available_.reset();
  packagePath_.clear();
  status_->setText(tr("Checking for updates…"));
  versions_->setText(tr("Current version: %1").arg(QLatin1String(ReleaseId)));
  detail_->clear();
  notes_->clear();
  setState(State::Checking);
  fetchManifest();
}

void SoftwareUpdateDialog::fetchManifest() {
  const auto url =
      QUrl(QString::fromStdString(update::manifestUrl(updateChannel())));
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("NeverD-Update"));
  reply_ = network_->get(request);
  connect(reply_, &QNetworkReply::finished, this, [this] {
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
      fetchReleases();
      return;
    }
    handlePayload(reply->readAll(), true);
  });
}

void SoftwareUpdateDialog::fetchReleases() {
  const auto url = QUrl(QString::fromStdString(update::releasesApiUrl()));
  QNetworkRequest request(url);
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("NeverD-Update"));
  request.setRawHeader("Accept", "application/vnd.github+json");
  reply_ = network_->get(request);
  connect(reply_, &QNetworkReply::finished, this, [this] {
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
      fail(tr("Could not check for updates: %1")
               .arg(downloadErrorDetail(*reply)));
      return;
    }
    handlePayload(reply->readAll(), false);
  });
}

void SoftwareUpdateDialog::handlePayload(const QByteArray &body,
                                         bool fromManifest) {
  std::string error;
  std::optional<update::UpdateRelease> parsed;
  if (fromManifest)
    parsed = update::parseManifest(body.toStdString(), &error);
  else
    parsed = update::parseGitHubReleases(body.toStdString(), updateChannel(),
                                         &error);
  if (!parsed) {
    if (fromManifest) {
      fetchReleases();
      return;
    }
    fail(tr("Could not check for updates: %1")
             .arg(QString::fromStdString(error)));
    return;
  }

  auto installed = update::parseReleaseId(ReleaseId);
  if (!installed) {
    fail(tr("This build has no valid release identity."));
    return;
  }
  installed->GitCommit = GitCommit;
  parsed->Version.GitCommit = parsed->Commit;
  if (!update::isNewerRelease(*installed, parsed->Version)) {
    showUpToDate();
    return;
  }
  available_ = std::move(parsed);
  if (!manual_ && skipped(QString::fromStdString(available_->Tag))) {
    emit updateAvailable(QString());
    showUpToDate();
    return;
  }
  if (!modeReady_)
    beginInstallModeDetect();
  showRelease();
  emit updateAvailable(QString::fromStdString(available_->Version.ReleaseId));
}

void SoftwareUpdateDialog::showRelease() {
  const auto current = QString::fromLatin1(ReleaseId);
  const auto next = QString::fromStdString(available_->Version.ReleaseId);
  versions_->setText(tr("%1 → %2").arg(current, next));
  const auto commit = QString::fromStdString(available_->Commit).left(12);
  const auto *asset = update::assetForMode(*available_, mode_);
  const auto size = asset ? formatBytes(static_cast<qint64>(asset->Size))
                          : tr("unknown size");
  detail_->setText(tr("Commit %1 · %2 · %3")
                       .arg(commit.isEmpty() ? tr("unknown") : commit, size,
                            installModeLabel()));
  // Lay the browser out before wrapping the paragraph. Its hidden width
  // can be a fraction of the available space; using it would enlarge the
  // dialog for a long release even when the notes only need three lines.
  const auto notes = QString::fromStdString(available_->Notes).trimmed();
  if (!notes.isEmpty()) {
    notes_->show();
    layout()->activate();
  }
  notes_->setPlainText(notes);
  status_->setText(tr("A newer NeverD is available."));
  setState(State::Ready);
}

void SoftwareUpdateDialog::showUpToDate() {
  versions_->setText(tr("Current version: %1").arg(QLatin1String(ReleaseId)));
  detail_->clear();
  notes_->clear();
  status_->setText(tr("You are up to date."));
  setState(State::UpToDate);
  emit upToDate();
}

void SoftwareUpdateDialog::fail(const QString &message) {
  if (downloadFile_) {
    downloadFile_->abort();
    downloadFile_.reset();
  }
  status_->setText(message);
  setState(State::Failed);
}

void SoftwareUpdateDialog::download() {
  if (!available_)
    return;
  ensureInstallMode();
  const auto *asset = update::assetForMode(*available_, mode_);
  if (!asset) {
    applyOrOpen();
    return;
  }
  QDir().mkpath(downloadDirectory());
  packagePath_ = downloadDirectory() + QLatin1Char('/') +
                 QString::fromStdString(asset->Name);
  QFile::remove(packagePath_);
  downloadFile_ = std::make_unique<neverd::support::Sha256FileWriter>(
      neverd::pathFromUTF8(packagePath_.toStdString()));
  if (!downloadFile_->ok()) {
    fail(tr("The download failed: %1").arg(packagePath_));
    return;
  }
  QNetworkRequest request(QUrl(QString::fromStdString(asset->Url)));
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("NeverD-Update"));
  reply_ = network_->get(request);
  reply_->setReadBufferSize(neverd::limits::gui::kArchiveDownloadReadBytes);
  speedClock_.start();
  progressClock_.invalidate();
  lastReceived_ = 0;
  lastProgressMs_ = 0;
  smoothedSpeed_ = 0;
  downloadDigest_.clear();
  status_->setText(tr("Downloading the update…"));
  progress_->setRange(0, 0);
  progressText_->clear();
  setState(State::Downloading);
  connect(reply_, &QNetworkReply::readyRead, this,
          &SoftwareUpdateDialog::consumeDownload);
  connect(reply_, &QNetworkReply::downloadProgress, this,
          &SoftwareUpdateDialog::updateProgress);
  connect(reply_, &QNetworkReply::finished, this, [this] {
    const bool wrote = consumeDownload();
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (!wrote) {
      QFile::remove(packagePath_);
      fail(tr("The download failed: %1").arg(packagePath_));
      return;
    }
    if (downloadFile_) {
      downloadDigest_ = QString::fromStdString(downloadFile_->finishHex());
      downloadFile_.reset();
    }
    if (reply->error() != QNetworkReply::NoError) {
      QFile::remove(packagePath_);
      fail(tr("The download failed: %1").arg(downloadErrorDetail(*reply)));
      return;
    }
    if (downloadDigest_.isEmpty()) {
      QFile::remove(packagePath_);
      fail(tr("The download failed: %1").arg(packagePath_));
      return;
    }
    verifyDownload();
  });
}

bool SoftwareUpdateDialog::consumeDownload() {
  if (!reply_ || !downloadFile_)
    return false;
  if (!consumeReply(reply_, *downloadFile_)) {
    downloadFile_->abort();
    downloadFile_.reset();
    fail(tr("The download failed: %1").arg(packagePath_));
    return false;
  }
  return true;
}

void SoftwareUpdateDialog::cancelDownload() {
  if (reply_) {
    reply_->abort();
    reply_ = nullptr;
  }
  if (downloadFile_) {
    downloadFile_->abort();
    downloadFile_.reset();
  }
  if (!packagePath_.isEmpty())
    QFile::remove(packagePath_);
  fail(tr("The download was cancelled."));
}

void SoftwareUpdateDialog::verifyDownload() {
  const auto *asset =
      available_ ? update::assetForMode(*available_, mode_) : nullptr;
  QString expected = asset ? QString::fromStdString(asset->Sha256) : QString();
  auto finish = [this, expected](const QString &digest) {
    const auto actual = downloadDigest_;
    if (digest.isEmpty() || actual.isEmpty() ||
        actual.compare(digest, Qt::CaseInsensitive) != 0) {
      QFile::remove(packagePath_);
      if (mode_ == update::InstallMode::WindowsInstaller)
        fail(tr("The downloaded installer does not match the expected SHA-256. "
                "The update was cancelled and the current installation was not "
                "changed."));
      else
        fail(tr("The downloaded file does not match SHA256SUMS."));
      return;
    }
#ifdef Q_OS_MACOS
    if (mode_ == update::InstallMode::MacOSSignedPkg) {
      QProcess signature;
      signature.start(QStringLiteral("pkgutil"),
                      {QStringLiteral("--check-signature"), packagePath_});
      signature.waitForFinished(30000);
      const auto output = QString::fromUtf8(signature.readAllStandardOutput() +
                                            signature.readAllStandardError());
      if (!update::macPackageSignatureAccepted(output.toStdString())) {
        QFile::remove(packagePath_);
        fail(tr("The package signature could not be verified: %1")
                 .arg(output.trimmed()));
        return;
      }
      QProcess stapler;
      stapler.start(QStringLiteral("xcrun"),
                    {QStringLiteral("stapler"), QStringLiteral("validate"),
                     packagePath_});
      stapler.waitForFinished(30000);
      if (stapler.exitCode() != 0) {
        QFile::remove(packagePath_);
        fail(tr("The package signature could not be verified: %1")
                 .arg(QString::fromUtf8(stapler.readAllStandardError() +
                                        stapler.readAllStandardOutput())
                          .trimmed()));
        return;
      }
    }
#endif
    status_->setText(tr("The update is ready to install."));
    setState(State::Downloaded);
  };

  if (!expected.isEmpty()) {
    finish(expected);
    return;
  }

  QString sums;
  for (const auto &item : available_->Assets)
    if (item.Name == "SHA256SUMS")
      sums = QString::fromStdString(item.Url);
  if (sums.isEmpty()) {
    QFile::remove(packagePath_);
    fail(tr("The downloaded file does not match SHA256SUMS."));
    return;
  }
  QNetworkRequest request{QUrl(sums)};
  reply_ = network_->get(request);
  connect(reply_, &QNetworkReply::finished, this, [this, finish, asset] {
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
      QFile::remove(packagePath_);
      fail(tr("The download failed: %1").arg(downloadErrorDetail(*reply)));
      return;
    }
    const auto digest = update::sha256FromSums(
        reply->readAll().toStdString(), asset ? asset->Name : std::string());
    finish(digest ? QString::fromStdString(*digest) : QString());
  });
}

void SoftwareUpdateDialog::applyOrOpen() {
  if (state_ == State::Downloaded && update::installModeCanApply(mode_)) {
    emit installRequested(packagePath_);
    return;
  }
  if (state_ == State::Downloaded &&
      update::installModeIsSystemPackage(mode_) && !packagePath_.isEmpty()) {
    if (!QDesktopServices::openUrl(QUrl::fromLocalFile(packagePath_)))
      QDesktopServices::openUrl(
          QUrl::fromLocalFile(QFileInfo(packagePath_).absolutePath()));
    return;
  }
  const auto url =
      available_ && !available_->HtmlUrl.empty()
          ? QString::fromStdString(available_->HtmlUrl)
          : QStringLiteral("https://github.com/NeverSight/NeverD/releases");
  QDesktopServices::openUrl(QUrl(url));
}

void SoftwareUpdateDialog::copyInstallCommand() {
  const auto command = installCommand();
  if (command.isEmpty())
    return;
  QGuiApplication::clipboard()->setText(command);
  // The confirmation can be shorter but a pixel taller. Keep the whole
  // footprint, and don't capture the temporary limits on a second click.
  if (!copyFeedback_.isActive()) {
    const auto minimum = copyCommand_->minimumSize();
    const auto maximum = copyCommand_->maximumSize();
    const auto idle = copyCommand_->icon();
    copyCommand_->setFixedSize(copyCommand_->size());
    copyCommand_->setIcon(icon(QStringLiteral("copied")));
    copyCommand_->setText(tr("Copied"));
    connect(
        &copyFeedback_, &QTimer::timeout, this,
        [this, minimum, maximum, idle] {
          copyCommand_->setIcon(idle);
          copyCommand_->setText(tr("Copy Install Command"));
          copyCommand_->setMinimumSize(minimum);
          copyCommand_->setMaximumSize(maximum);
        },
        Qt::SingleShotConnection);
  }
  copyFeedback_.start(config::kCopyFeedbackMs);
}

void SoftwareUpdateDialog::skipVersion() {
  if (available_)
    QSettings().setValue(QLatin1String(settings::SkippedUpdateTag),
                         QString::fromStdString(available_->Tag));
  reject();
}

void SoftwareUpdateDialog::updateProgress(qint64 received, qint64 total) {
  const bool done = total > 0 && received >= total;
  if (!done && progressClock_.isValid() &&
      progressClock_.elapsed() <
          neverd::limits::gui::kDownloadProgressIntervalMs)
    return;
  progressClock_.restart();
  progress_->setMaximum(total > 0 ? 1000 : 0);
  if (total > 0)
    progress_->setValue(static_cast<int>(received * 1000 / total));
  const auto now = std::max<qint64>(1, speedClock_.elapsed());
  const auto dt = std::max<qint64>(1, now - lastProgressMs_);
  const auto instant = (received - lastReceived_) * 1000 / dt;
  smoothedSpeed_ =
      smoothedSpeed_ == 0 ? instant : (smoothedSpeed_ * 3 + instant) / 4;
  lastReceived_ = received;
  lastProgressMs_ = now;
  progressText_->setText(tr("%1 of %2 · %3/s")
                             .arg(formatBytes(received), formatBytes(total),
                                  formatBytes(smoothedSpeed_)));
}

void SoftwareUpdateDialog::beginInstallModeDetect() {
  if (modeReady_ || modeDetectStarted_)
    return;
  modeDetectStarted_ = true;
  auto *watcher = new QFutureWatcher<update::InstallMode>(this);
  connect(watcher, &QFutureWatcher<update::InstallMode>::finished, this,
          [this, watcher] {
            mode_ = watcher->result();
            modeReady_ = true;
            watcher->deleteLater();
            if (available_ && state_ == State::Ready)
              showRelease();
          });
  watcher->setFuture(
      QtConcurrent::run([] { return update::detectInstallMode(); }));
}

void SoftwareUpdateDialog::ensureInstallMode() {
  if (modeReady_)
    return;
  mode_ = update::detectInstallMode();
  modeReady_ = true;
}

void SoftwareUpdateDialog::changeEvent(QEvent *event) {
  WrappingDialog::changeEvent(event);
  if (event->type() == QEvent::LayoutDirectionChange)
    alignSummary();
}

void SoftwareUpdateDialog::alignSummary() {
  // A version pair or byte count has no strong RTL character. Keep the
  // whole summary on the same edge without changing the order of the digits.
  const auto leading = QStyle::visualAlignment(
      layoutDirection(), Qt::AlignLeading | Qt::AlignVCenter);
  for (auto *line : {status_, versions_, detail_, progressText_})
    line->setAlignment(leading);
}

void SoftwareUpdateDialog::setState(State state) {
  state_ = state;
  const bool offered = state == State::Ready || state == State::Downloaded;
  const bool downloading = state == State::Downloading;
  const bool package =
      state == State::Downloaded && update::installModeIsSystemPackage(mode_);
  const bool done = state == State::UpToDate || state == State::Downloaded;
  const auto mark = state == State::Failed ? "message_critical"
                    : package              ? "package"
                    : done                 ? "copied"
                                           : "sync";
  setWindowIcon(icon(QString::fromLatin1(mark)));
  // Keep the role in the style sheet. A theme change must not restore
  // the old title weight after the label starts showing a package path.
  setStatusTone(*status_, package || state == State::Failed
                              ? QString()
                              : QStringLiteral("heading"));
  detail_->setVisible(!detail_->text().isEmpty());
  notes_->setVisible(!notes_->document()->isEmpty());
  progress_->setVisible(downloading);
  progressText_->setVisible(downloading);
  cancel_->setVisible(downloading);
  retry_->setVisible(state == State::Failed);
  skip_->setVisible(offered);
  later_->setVisible(!downloading);
  later_->setText(offered ? tr("Later") : tr("Close"));
  showAsMainAction(*later_, state == State::UpToDate);
  primary_->setVisible(offered);
  copyCommand_->setVisible(package);
  if (state == State::Ready) {
    if (update::installModeCanDownload(mode_) && available_ &&
        update::assetForMode(*available_, mode_))
      primary_->setText(tr("Download"));
    else
      primary_->setText(tr("Open Release Page"));
  } else if (state == State::Downloaded) {
    if (update::installModeCanApply(mode_))
      primary_->setText(tr("Install && Restart"));
    else if (update::installModeIsSystemPackage(mode_))
      primary_->setText(tr("Open Package"));
    else
      primary_->setText(tr("Open Release Page"));
    if (package) {
      status_->setText(tr("Downloaded package: %1\nInstall with: %2")
                           .arg(packagePath_, installCommand()));
    }
  }
}

QString SoftwareUpdateDialog::installModeLabel() const {
  switch (mode_) {
  case update::InstallMode::MacOSSignedPkg:
    return tr("macOS signed package");
  case update::InstallMode::MacOSPortableTar:
    return tr("macOS portable archive");
  case update::InstallMode::WindowsPortableZip:
    return tr("Windows portable archive");
  case update::InstallMode::WindowsInstaller:
    return tr("Windows installed package");
  case update::InstallMode::LinuxPortableTar:
    return tr("Linux portable archive");
  case update::InstallMode::LinuxDeb:
    return tr("Debian package");
  case update::InstallMode::LinuxArch:
    return tr("Arch package");
  case update::InstallMode::Unknown:
    break;
  }
  return tr("Unknown");
}

QString SoftwareUpdateDialog::downloadDirectory() const {
  return QString::fromStdString(update::defaultUpdateCacheDirectory());
}

QString SoftwareUpdateDialog::installCommand() const {
  return QString::fromStdString(
      update::systemPackageInstallCommand(mode_, packagePath_.toStdString()));
}

bool SoftwareUpdateDialog::skipped(const QString &tag) const {
  return skippedUpdateTag() == tag;
}

} // namespace neverd::gui
