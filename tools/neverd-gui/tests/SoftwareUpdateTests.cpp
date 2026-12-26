//===- SoftwareUpdateTests.cpp - Update dialog and settings tests ---------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SoftwareUpdateTests.h"

#include "../Config.h"
#include "SettingsKeys.h"
#include "SoftwareUpdateDialog.h"
#include "Theme.h"
#include "UpdateSettings.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/update/Update.h"

#include <QApplication>
#include <QClipboard>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QObject>
#include <QPushButton>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

using neverd::gui::autoCheckUpdates;
using neverd::gui::defaultAutoCheckUpdates;
using neverd::gui::SoftwareUpdateDialog;
using neverd::gui::updateChannel;

class LocalHttp final : public QObject {
public:
  explicit LocalHttp(QObject *parent = nullptr) : QObject(parent) {
    connect(&server_, &QTcpServer::newConnection, this, [this] {
      while (auto *socket = server_.nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
          const auto request = socket->readAll();
          const auto path = request.split(' ').value(1);
          const auto body = routes_.value(path);
          const auto status = body.isNull() ? "404 Not Found" : "200 OK";
          const QByteArray payload =
              body.isNull() ? QByteArray("missing") : body;
          socket->write(
              "HTTP/1.1 " + QByteArray(status) +
              "\r\nContent-Type: application/json\r\nContent-Length: " +
              QByteArray::number(payload.size()) +
              "\r\nConnection: close\r\n\r\n" + payload);
          socket->disconnectFromHost();
        });
      }
    });
  }

  bool listen() { return server_.listen(QHostAddress::LocalHost, 0); }
  quint16 port() const { return server_.serverPort(); }
  void route(const QByteArray &path, const QByteArray &body) {
    routes_.insert(path, body);
  }

private:
  QTcpServer server_;
  QHash<QByteArray, QByteArray> routes_;
};

void SoftwareUpdateTests::init() {
  QSettings settings;
  settings.remove(QLatin1String(neverd::gui::settings::AutoCheckUpdates));
  settings.remove(QLatin1String(neverd::gui::settings::UpdateChannel));
  settings.remove(QLatin1String(neverd::gui::settings::SkippedUpdateTag));
}

void SoftwareUpdateTests::developmentBuildsDoNotAutoCheckByDefault() {
  QCOMPARE(QLatin1String(neverd::ReleaseChannel), QLatin1String("dev"));
  QVERIFY(!defaultAutoCheckUpdates());
  QVERIFY(!autoCheckUpdates());
}

void SoftwareUpdateTests::channelDefaultsToNightlyOnDevelopmentBuilds() {
  QCOMPARE(QLatin1String(neverd::ReleaseChannel), QLatin1String("dev"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Nightly);
  QSettings().setValue(QLatin1String(neverd::gui::settings::UpdateChannel),
                       QStringLiteral("nightly"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Nightly);
  QSettings().setValue(QLatin1String(neverd::gui::settings::UpdateChannel),
                       QStringLiteral("stable"));
  QCOMPARE(updateChannel(), neverd::update::Channel::Stable);
}

void SoftwareUpdateTests::dialogShowsNewerReleaseFromLocalManifest() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray manifest = R"({
      "schema": 1,
      "channel": "stable",
      "tag": "v3389.0.2",
      "release_id": "3389.0.2",
      "commit": "abcdef1234567890",
      "notes": "Local fixture notes",
      "html_url": "https://example.test/release",
      "assets": [{
        "name": "NeverD.pkg",
        "url": "http://127.0.0.1/NeverD.pkg",
        "size": 2048,
        "sha256": "00",
        "install_modes": ["MacOSSignedPkg"]
      }]
    })";
  http.route("/update-manifest.json", manifest);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QLabel *>("updateVersions")
                  ->text()
                  .contains(QStringLiteral("3389.0.2")));
  QCOMPARE(dialog.findChild<QLabel *>("updateStatus")->text(),
           dialog.tr("A newer NeverD is available."));
  QVERIFY(dialog.findChild<QPushButton *>("updatePrimary")->isVisible());
  dialog.reject();
}

void SoftwareUpdateTests::dialogFallsBackToReleasesApi() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/releases", R"([
      {"tag_name":"v3389.0.3","draft":false,"body":"From API",
       "html_url":"https://example.test/api","assets":[]}
    ])");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/missing.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  QTRY_VERIFY(dialog.findChild<QLabel *>("updateVersions")
                  ->text()
                  .contains(QStringLiteral("3389.0.3")));
}

void SoftwareUpdateTests::skipPersistsTheOfferedTag() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/update-manifest.json", R"({
      "tag":"v3389.0.4","release_id":"3389.0.4","commit":"c",
      "notes":"skip","html_url":"https://example.test","assets":[]
    })");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());

  SoftwareUpdateDialog dialog;
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updateSkip")->isVisible());
  dialog.findChild<QPushButton *>("updateSkip")->click();
  QCOMPARE(QSettings()
               .value(QLatin1String(neverd::gui::settings::SkippedUpdateTag))
               .toString(),
           QStringLiteral("v3389.0.4"));
}

void SoftwareUpdateTests::downloadDirectoryUsesTheUserUpdateCache() {
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());
  QCOMPARE(
      QString::fromStdString(neverd::update::defaultUpdateCacheDirectory()),
      cache.path());
}

void SoftwareUpdateTests::systemPackageDialogOffersOpenAndCopy() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray package = "deb-bytes";
  const auto digest =
      QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
  http.route("/update-manifest.json",
             QJsonDocument(
                 QJsonObject{{"tag", "v3389.0.5"},
                             {"release_id", "3389.0.5"},
                             {"commit", "d"},
                             {"notes", "deb"},
                             {"html_url", "https://example.test"},
                             {"assets",
                              QJsonArray{QJsonObject{
                                  {"name", "neverd.deb"},
                                  {"url", origin + "/neverd.deb"},
                                  {"size", 9},
                                  {"sha256", QString::fromLatin1(digest)},
                                  {"install_modes", QJsonArray{"LinuxDeb"}}}}}})
                 .toJson());
  http.route("/neverd.deb", package);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());

  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::LinuxDeb);
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updatePrimary")->isVisible());
  QCOMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
           dialog.tr("Download"));
  dialog.findChild<QPushButton *>("updatePrimary")->click();
  QTRY_COMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
               dialog.tr("Open Package"));
  auto *copy = dialog.findChild<QPushButton *>("updateCopyCommand");
  QVERIFY(copy->isVisible());
  copy->click();
  QCOMPARE(copy->text(), dialog.tr("Copied"));
  QVERIFY(QApplication::clipboard()->text().contains(
      QStringLiteral("sudo apt install")));
  QVERIFY(dialog.findChild<QLabel *>("updateStatus")
              ->text()
              .contains(QStringLiteral("neverd.deb")));
}

void SoftwareUpdateTests::portableDialogDownloadsTheMatchingArchive() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  const QByteArray package = "portable-bytes";
  const auto digest =
      QCryptographicHash::hash(package, QCryptographicHash::Sha256).toHex();
  http.route("/update-manifest.json",
             QJsonDocument(
                 QJsonObject{
                     {"tag", "v3389.0.6"},
                     {"release_id", "3389.0.6"},
                     {"commit", "e"},
                     {"notes", "portable"},
                     {"html_url", "https://example.test"},
                     {"assets",
                      QJsonArray{QJsonObject{
                          {"name", "neverd-linux.tar.xz"},
                          {"url", origin + "/portable.tar.xz"},
                          {"size", 14},
                          {"sha256", QString::fromLatin1(digest)},
                          {"install_modes", QJsonArray{"LinuxPortableTar"}}}}}})
                 .toJson());
  http.route("/portable.tar.xz", package);
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  QTemporaryDir cache;
  QVERIFY(cache.isValid());
  qputenv("NEVERD_UPDATE_CACHE_DIR", cache.path().toUtf8());

  SoftwareUpdateDialog dialog(nullptr, nullptr,
                              neverd::update::InstallMode::LinuxPortableTar);
  dialog.startCheck(true);
  dialog.show();
  QTRY_VERIFY(dialog.findChild<QPushButton *>("updatePrimary")->isVisible());
  QCOMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
           dialog.tr("Download"));
  dialog.findChild<QPushButton *>("updatePrimary")->click();
  QTRY_COMPARE(dialog.findChild<QPushButton *>("updatePrimary")->text(),
               dialog.tr("Install && Restart"));
  QVERIFY(QFile::exists(cache.path() + QStringLiteral("/neverd-linux.tar.xz")));
}

QTEST_MAIN(SoftwareUpdateTests)
