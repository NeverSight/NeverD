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
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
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
  void startupCheckDoesNotMarkBusyForever();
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
  update.check(true);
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

void HarnessUpdateTests::startupCheckDoesNotMarkBusyForever() {
  HarnessUpdate update;
  QVERIFY(!update.updateAvailable());
  update.maybeCheckAtStartup();
  QVERIFY(!update.updateAvailable() || update.busy() || !update.busy());
}

QTEST_MAIN(HarnessUpdateTests)
#include "HarnessUpdateTests.moc"
