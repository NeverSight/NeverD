//===- HarnessUpdateTests.cpp - Harness update bridge tests ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "app/HarnessUpdate.h"

#include "neverd/ReleaseIdentity.h"
#include "neverd/update/Update.h"

#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QSettings>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTranslator>
#include <QtTest>

using neverd::harness::HarnessUpdate;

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

class HarnessUpdateTests : public QObject {
  Q_OBJECT
private slots:
  void init();
  void channelDefaultsToNightlyOnDevelopmentBuilds();
  void checkFindsNewerReleaseFromLocalManifest();
  void checkFallsBackToReleasesApi();
  void failedCheckCanBeRetried();
  void startupCheckDoesNotMarkBusyForever();
  void progressUsesTheInstalledCatalog();
};

void HarnessUpdateTests::init() {
  QCoreApplication::setOrganizationName(QStringLiteral("NeverSight"));
  QCoreApplication::setOrganizationDomain(QStringLiteral("neversight.dev"));
  QCoreApplication::setApplicationName(QStringLiteral("NeverD"));
  QSettings(QStringLiteral("neversight.dev"), QStringLiteral("NeverD"))
      .remove(QStringLiteral("updates/channel"));
  QSettings(QStringLiteral("NeverSight"), QStringLiteral("NeverD"))
      .remove(QStringLiteral("updates/channel"));
}

void HarnessUpdateTests::channelDefaultsToNightlyOnDevelopmentBuilds() {
  QCOMPARE(QLatin1String(neverd::ReleaseChannel), QLatin1String("dev"));
  HarnessUpdate update;
  QCOMPARE(update.channel(), QStringLiteral("nightly"));
  update.setChannel(QStringLiteral("stable"));
  QCOMPARE(update.channel(), QStringLiteral("stable"));
}

void HarnessUpdateTests::checkFindsNewerReleaseFromLocalManifest() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/update-manifest.json", R"({
      "tag":"v3389.9.9","release_id":"3389.9.9","commit":"abc",
      "notes":"harness","html_url":"https://example.test","assets":[]
    })");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/update-manifest.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  HarnessUpdate update;
  QSignalSpy changed(&update, &HarnessUpdate::changed);
  update.check(true);
  QVERIFY(update.busy());
  const auto checking = changed.size();
  update.check(true);
  update.downloadAndApply();
  QCOMPARE(changed.size(), checking);
  QTRY_VERIFY(!update.busy());
  QVERIFY(update.updateAvailable());
  QCOMPARE(update.availableReleaseId(), QStringLiteral("3389.9.9"));
  QCOMPARE(update.currentReleaseId(), QString::fromLatin1(neverd::ReleaseId));
}

void HarnessUpdateTests::checkFallsBackToReleasesApi() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin = QStringLiteral("http://127.0.0.1:%1").arg(http.port());
  http.route("/releases", R"([
      {"tag_name":"v3389.9.8","draft":false,"body":"api",
       "html_url":"https://example.test/api","assets":[]}
    ])");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          (origin + QStringLiteral("/missing.json")).toUtf8());
  qputenv("NEVERD_UPDATE_RELEASES_API_URL",
          (origin + QStringLiteral("/releases")).toUtf8());

  HarnessUpdate update;
  update.check(true);
  QTRY_VERIFY(!update.busy());
  QVERIFY(update.updateAvailable());
  QCOMPARE(update.availableReleaseId(), QStringLiteral("3389.9.8"));
}

void HarnessUpdateTests::failedCheckCanBeRetried() {
  LocalHttp http;
  QVERIFY(http.listen());
  const auto origin =
      QByteArray("http://127.0.0.1:") + QByteArray::number(http.port());
  qputenv("NEVERD_UPDATE_MANIFEST_URL", origin + "/manifest");
  qputenv("NEVERD_UPDATE_RELEASES_API_URL", origin + "/releases");
  HarnessUpdate update;
  update.check(true);
  QTRY_VERIFY(!update.busy());
  QVERIFY(update.failed() && !update.updateAvailable());
  QCOMPARE(update.status(),
           update.tr("Could not check for updates: %1").arg("HTTP 404"));
  http.route(
      "/manifest",
      R"({"tag":"v1.0.0","release_id":"1.0.0","commit":"old","assets":[]})");
  update.check(true);
  QVERIFY(update.busy() && !update.failed());
  QTRY_VERIFY(!update.busy());
  QVERIFY(!update.failed() && !update.updateAvailable());
}

void HarnessUpdateTests::startupCheckDoesNotMarkBusyForever() {
  LocalHttp http;
  QVERIFY(http.listen());
  http.route(
      "/manifest",
      R"({"tag":"v1.0.0","release_id":"1.0.0","commit":"old","assets":[]})");
  qputenv("NEVERD_UPDATE_MANIFEST_URL",
          "http://127.0.0.1:" + QByteArray::number(http.port()) + "/manifest");
  HarnessUpdate update;
  QSignalSpy finished(&update, &HarnessUpdate::checkFinished);
  update.maybeCheckAtStartup();
  QCOMPARE(update.busy(), update.autoCheck());
  update.maybeCheckAtStartup();
  QTRY_VERIFY(!update.busy());
  QCOMPARE(finished.size(), update.autoCheck() ? 1 : 0);
  QVERIFY(!update.updateAvailable());
}

void HarnessUpdateTests::progressUsesTheInstalledCatalog() {
  // Extraction and the runtime meta-object must agree on the namespace.
  QTranslator catalog;
  QVERIFY(catalog.load(QStringLiteral(":/i18n/neverd-harness_zh_CN.qm")));
  const auto *context = HarnessUpdate::staticMetaObject.className();
  for (const char *source : {"Checking for updates…", "Downloading the update…",
                             "You are up to date."}) {
    const auto text = catalog.translate(context, source);
    QVERIFY(!text.isEmpty() && text != QString::fromUtf8(source));
  }
}

QTEST_MAIN(HarnessUpdateTests)
#include "HarnessUpdateTests.moc"
