//===- HarnessUpdate.cpp - Shared NeverD update check for Harness ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "HarnessUpdate.h"

#include "HashingDownload.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/support/Checksum.h"
#include "neverd/support/FilePath.h"

#include <QClipboard>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QSettings>
#include <QUrl>
#include <QtConcurrent/QtConcurrentRun>

#ifdef Q_OS_DARWIN
#include <unistd.h>
#endif

namespace neverd::harness {
namespace {

QString workbenchOrganization() {
#ifdef Q_OS_DARWIN
  return QStringLiteral("neversight.dev");
#else
  return QStringLiteral("NeverSight");
#endif
}

QSettings workbenchSettings() {
  return QSettings(workbenchOrganization(), QStringLiteral("NeverD"));
}

constexpr auto AutoCheckKey = "updates/autoCheck";
constexpr auto ChannelKey = "updates/channel";
constexpr auto SkippedKey = "updates/skippedTag";

bool defaultAutoCheck() {
  return QLatin1String(neverd::ReleaseChannel) != QLatin1String("dev");
}

} // namespace

HarnessUpdate::HarnessUpdate(QObject *parent, QNetworkAccessManager *network)
    : QObject(parent),
      network_(network ? network : new QNetworkAccessManager(this)) {
  beginInstallModeDetect();
}

QString HarnessUpdate::currentReleaseId() const {
  return QString::fromLatin1(ReleaseId);
}

QString HarnessUpdate::installMode() const {
  return QString::fromUtf8(
      update::installModeName(mode_).data(),
      static_cast<int>(update::installModeName(mode_).size()));
}

QString HarnessUpdate::channel() const {
  return QString::fromUtf8(
      update::channelName(selectedChannel()).data(),
      static_cast<int>(update::channelName(selectedChannel()).size()));
}

bool HarnessUpdate::autoCheck() const {
  const auto settings = workbenchSettings();
  if (!settings.contains(QLatin1String(AutoCheckKey)))
    return defaultAutoCheck();
  return settings.value(QLatin1String(AutoCheckKey)).toBool();
}

void HarnessUpdate::setAutoCheck(bool enabled) {
  workbenchSettings().setValue(QLatin1String(AutoCheckKey), enabled);
  emit changed();
}

void HarnessUpdate::setChannel(const QString &channel) {
  if (channel != QLatin1String("stable") && channel != QLatin1String("nightly"))
    return;
  if (channel == this->channel() || busy())
    return;
  workbenchSettings().setValue(QLatin1String(ChannelKey), channel);
  // A badge for another channel is not a current download offer.
  clearOffer();
  setStatus({});
}

void HarnessUpdate::clearOffer() {
  release_.reset();
  available_ = false;
  availableReleaseId_.clear();
  installCommand_.clear();
  releaseUrl_.clear();
  packagePath_.clear();
}

update::Channel HarnessUpdate::selectedChannel() const {
  const auto stored =
      workbenchSettings().value(QLatin1String(ChannelKey)).toString();
  if (stored == QLatin1String("nightly") || stored == QLatin1String("stable"))
    return update::parseChannel(stored.toStdString());
  return update::selectedChannel();
}

QString HarnessUpdate::cacheDirectory() const {
  return QString::fromStdString(update::defaultUpdateCacheDirectory());
}

bool HarnessUpdate::skipped(const QString &tag) const {
  return workbenchSettings().value(QLatin1String(SkippedKey)).toString() == tag;
}

void HarnessUpdate::setStatus(const QString &text, State state) {
  state_ = state;
  status_ = text;
  emit changed();
}

void HarnessUpdate::maybeCheckAtStartup() {
  if (startupStarted_ || !autoCheck())
    return;
  startupStarted_ = true;
  check(false);
}

void HarnessUpdate::check(bool manual) {
  // The settings page and the title bar share one transfer. Raising the
  // sheet must never replace the reply still delivering a package.
  if (busy()) {
    manual_ |= manual;
    return;
  }
  manual_ = manual;
  clearOffer();
  setStatus(tr("Checking for updates…"), State::Busy);
  fetchManifest();
}

void HarnessUpdate::fetchManifest() {
  const auto url =
      QUrl(QString::fromStdString(update::manifestUrl(selectedChannel())));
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

void HarnessUpdate::fetchReleases() {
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
      setStatus(tr("Could not check for updates: %1")
                    .arg(neverd::gui::downloadErrorDetail(*reply)),
                State::Failed);
      emit checkFinished(false);
      return;
    }
    handlePayload(reply->readAll(), false);
  });
}

void HarnessUpdate::handlePayload(const QByteArray &body, bool fromManifest) {
  std::string error;
  std::optional<update::UpdateRelease> parsed;
  if (fromManifest)
    parsed = update::parseManifest(body.toStdString(), &error);
  else
    parsed = update::parseGitHubReleases(body.toStdString(), selectedChannel(),
                                         &error);
  if (!parsed) {
    if (fromManifest) {
      fetchReleases();
      return;
    }
    setStatus(tr("Could not check for updates: %1")
                  .arg(QString::fromStdString(error)),
              State::Failed);
    emit checkFinished(false);
    return;
  }

  auto installed = update::installedRelease();
  if (!installed) {
    setStatus(tr("This build has no valid release identity."), State::Failed);
    emit checkFinished(false);
    return;
  }
  parsed->Version.GitCommit = parsed->Commit;
  if (!update::isNewerRelease(*installed, parsed->Version) ||
      (!manual_ && skipped(QString::fromStdString(parsed->Tag)))) {
    available_ = false;
    setStatus(tr("You are up to date."));
    emit checkFinished(false);
    return;
  }

  release_ = std::move(parsed);
  available_ = true;
  availableReleaseId_ = QString::fromStdString(release_->Version.ReleaseId);
  releaseUrl_ = QString::fromStdString(release_->HtmlUrl);
  setStatus(tr("A newer NeverD is available."));
  emit checkFinished(true);
}

void HarnessUpdate::copyInstallCommand() {
  if (installCommand_.isEmpty())
    return;
  if (auto *clipboard = QGuiApplication::clipboard())
    clipboard->setText(installCommand_);
}

void HarnessUpdate::skipAvailable() {
  if (busy())
    return;
  if (release_)
    workbenchSettings().setValue(QLatin1String(SkippedKey),
                                 QString::fromStdString(release_->Tag));
  available_ = false;
  emit changed();
}

void HarnessUpdate::downloadAndApply() {
  if (busy())
    return;
  if (!release_) {
    check(true);
    return;
  }
  ensureInstallMode();
  const auto *asset = update::assetForMode(*release_, mode_);
  if (!asset || !update::installModeCanDownload(mode_)) {
    applyVerified();
    return;
  }
  QDir().mkpath(cacheDirectory());
  packagePath_ =
      cacheDirectory() + QLatin1Char('/') + QString::fromStdString(asset->Name);
  QFile::remove(packagePath_);
  downloadFile_ = std::make_unique<neverd::support::Sha256FileWriter>(
      neverd::pathFromUTF8(packagePath_.toStdString()));
  if (!downloadFile_->ok()) {
    setStatus(tr("The download failed: %1").arg(packagePath_), State::Failed);
    return;
  }
  QNetworkRequest request(QUrl(QString::fromStdString(asset->Url)));
  request.setHeader(QNetworkRequest::UserAgentHeader,
                    QStringLiteral("NeverD-Update"));
  reply_ = network_->get(request);
  reply_->setReadBufferSize(neverd::limits::gui::kArchiveDownloadReadBytes);
  downloadDigest_.clear();
  setStatus(tr("Downloading the update…"), State::Busy);
  connect(reply_, &QNetworkReply::readyRead, this,
          [this] { consumeDownload(); });
  connect(reply_, &QNetworkReply::finished, this, [this] {
    const bool wrote = consumeDownload();
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (downloadFile_) {
      downloadDigest_ = QString::fromStdString(downloadFile_->finishHex());
      downloadFile_.reset();
    }
    if (!wrote || reply->error() != QNetworkReply::NoError) {
      QFile::remove(packagePath_);
      setStatus(tr("The download failed: %1")
                    .arg(wrote ? neverd::gui::downloadErrorDetail(*reply)
                               : packagePath_),
                State::Failed);
      return;
    }
    if (downloadDigest_.isEmpty()) {
      QFile::remove(packagePath_);
      setStatus(tr("The download failed: %1").arg(packagePath_), State::Failed);
      return;
    }
    verifyDownload();
  });
}

bool HarnessUpdate::consumeDownload() {
  if (!reply_ || !downloadFile_)
    return false;
  if (!neverd::gui::consumeReply(reply_, *downloadFile_)) {
    downloadFile_->abort();
    downloadFile_.reset();
    if (reply_)
      reply_->abort();
    return false;
  }
  return true;
}

void HarnessUpdate::beginInstallModeDetect() {
  if (modeReady_ || modeDetectStarted_)
    return;
  modeDetectStarted_ = true;
  auto *watcher = new QFutureWatcher<update::InstallMode>(this);
  connect(watcher, &QFutureWatcher<update::InstallMode>::finished, this,
          [this, watcher] {
            mode_ = watcher->result();
            modeReady_ = true;
            watcher->deleteLater();
            emit changed();
          });
  watcher->setFuture(
      QtConcurrent::run([] { return update::detectInstallMode(); }));
}

void HarnessUpdate::ensureInstallMode() {
  if (modeReady_)
    return;
  mode_ = update::detectInstallMode();
  modeReady_ = true;
}

void HarnessUpdate::verifyDownload() {
  const auto *asset =
      release_ ? update::assetForMode(*release_, mode_) : nullptr;
  auto finish = [this, asset](const QString &digest) {
    const auto actual = downloadDigest_;
    if (digest.isEmpty() || actual.isEmpty() ||
        actual.compare(digest, Qt::CaseInsensitive) != 0) {
      QFile::remove(packagePath_);
      setStatus(tr("The downloaded file does not match SHA256SUMS."),
                State::Failed);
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
        setStatus(tr("The package signature could not be verified."),
                  State::Failed);
        return;
      }
      QProcess stapler;
      stapler.start(QStringLiteral("xcrun"),
                    {QStringLiteral("stapler"), QStringLiteral("validate"),
                     packagePath_});
      stapler.waitForFinished(30000);
      if (stapler.exitCode() != 0) {
        QFile::remove(packagePath_);
        setStatus(tr("The package signature could not be verified."),
                  State::Failed);
        return;
      }
    }
#endif
    setStatus(tr("The update is ready to install."), State::Busy);
    applyVerified();
  };

  const auto expected =
      asset ? update::expectedAssetDigest(*asset) : std::nullopt;
  if (expected) {
    finish(QString::fromStdString(*expected));
    return;
  }
  const auto *sums = release_ ? update::sumsAsset(*release_) : nullptr;
  if (!sums) {
    QFile::remove(packagePath_);
    setStatus(tr("The downloaded file does not match SHA256SUMS."),
              State::Failed);
    return;
  }
  QNetworkRequest request{QUrl(QString::fromStdString(sums->Url))};
  reply_ = network_->get(request);
  connect(reply_, &QNetworkReply::finished, this, [this, finish, asset] {
    auto *reply = reply_;
    reply_ = nullptr;
    reply->deleteLater();
    if (reply->error() != QNetworkReply::NoError) {
      QFile::remove(packagePath_);
      setStatus(tr("The download failed: %1")
                    .arg(neverd::gui::downloadErrorDetail(*reply)),
                State::Failed);
      return;
    }
    const auto digest = update::expectedAssetDigest(
        asset ? *asset : update::UpdateAsset{}, reply->readAll().toStdString());
    finish(digest ? QString::fromStdString(*digest) : QString());
  });
}

void HarnessUpdate::applyVerified() {
  ensureInstallMode();
  if (mode_ == update::InstallMode::MacOSSignedPkg && !packagePath_.isEmpty()) {
    QDesktopServices::openUrl(QUrl::fromLocalFile(packagePath_));
    setStatus(tr("Opened the verified package in Installer."));
    return;
  }
  if (update::installModeIsSystemPackage(mode_) && !packagePath_.isEmpty()) {
    installCommand_ = QString::fromStdString(
        update::systemPackageInstallCommand(mode_, packagePath_.toStdString()));
    setStatus(tr("Downloaded package: %1\nInstall with: %2")
                  .arg(packagePath_, installCommand_));
    return;
  }
  if (update::installModeUsesUpdateHelper(mode_) && !packagePath_.isEmpty()) {
    update::PortableApplyRequest request;
    request.Mode = mode_;
    request.ArchivePath = packagePath_.toStdString();
    request.ArchiveSha256 = downloadDigest_.toStdString();
    request.InstallRoot = update::portableInstallRoot(
        QCoreApplication::applicationFilePath().toStdString());
    request.HelperDirectory = update::defaultUpdateCacheDirectory();
    request.GuiPid = QCoreApplication::applicationPid();
    request.Relaunch = true;
#ifdef Q_OS_MACOS
    request.RelaunchPath = request.InstallRoot;
    if (!request.RelaunchPath.empty() &&
        request.RelaunchPath.find("NeverD Harness.app") == std::string::npos)
      request.RelaunchPath += "/NeverD Harness.app";
#elif defined(Q_OS_WIN)
    request.RelaunchPath =
        request.InstallRoot + "\\bin\\neverd-harness-gui.exe";
#else
    request.RelaunchPath = request.InstallRoot + "/bin/neverd-harness-gui";
#endif
    std::string error;
    const auto helper = update::writePortableApplyHelper(request, &error);
    const auto plan = update::planPortableApply(request, &error);
    if (!helper || !plan) {
      setStatus(QString::fromStdString(error), State::Failed);
      return;
    }
    QStringList arguments;
    for (std::size_t i = 1; i < plan->LaunchCommand.size(); ++i)
      arguments.append(QString::fromStdString(plan->LaunchCommand[i]));
    const bool started = QProcess::startDetached(
        QString::fromStdString(plan->LaunchCommand.front()), arguments);
    if (!started && mode_ == update::InstallMode::WindowsInstaller) {
      setStatus(tr("Could not start the NeverD update. The current "
                   "installation was not changed."),
                State::Failed);
      return;
    }
    QCoreApplication::quit();
    return;
  }
  const auto url =
      !releaseUrl_.isEmpty()
          ? releaseUrl_
          : QStringLiteral("https://github.com/NeverSight/NeverD/releases");
  QDesktopServices::openUrl(QUrl(url));
  setStatus(tr("Opened the release page."));
}

} // namespace neverd::harness
