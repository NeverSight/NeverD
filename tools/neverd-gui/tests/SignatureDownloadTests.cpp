//===- SignatureDownloadTests.cpp - GUI signature fetch from HTTP --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "Session.h"
#include "SignatureDownload.h"
#include "SignatureLibrary.h"
#include "Theme.h"
#include "WindowFrame.h"

#include "neverd/sigs/SignatureInstall.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QList>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <memory>

namespace {

QByteArray httpResponse(const QByteArray &body) {
  return "HTTP/1.1 200 OK\r\nContent-Length: " +
         QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" +
         body;
}

class FixtureServer final : public QObject {
public:
  QByteArray releases;
  QByteArray sums;
  QByteArray archive;
  QString archiveName;
  QByteArray lastAccept;
  QByteArray lastAgent;

  // In manual mode the test controls when each complete GET receives a
  // response. A speculative or cancelled connection may never send one.
  struct Request {
    QByteArray line;
    QPointer<QTcpSocket> socket;
  };
  bool holdReplies = false;
  int connections = 0;
  QList<Request> pending;

  bool listen() {
    connect(&server_, &QTcpServer::newConnection, this, [this] {
      while (auto *socket = server_.nextPendingConnection()) {
        ++connections;
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
          buffer_[socket] += socket->readAll();
          if (!buffer_[socket].contains("\r\n\r\n"))
            return;
          const auto request = buffer_[socket];
          buffer_.remove(socket);
          const auto first = request.left(request.indexOf("\r\n"));
          if (holdReplies) {
            pending.append(Request{first, socket});
            return;
          }
          if (first.contains("/releases")) {
            lastAccept.clear();
            lastAgent.clear();
            for (const auto &line : request.split('\n')) {
              const auto trimmed = line.trimmed();
              if (trimmed.toLower().startsWith("accept:"))
                lastAccept = trimmed.mid(7).trimmed();
              if (trimmed.toLower().startsWith("user-agent:"))
                lastAgent = trimmed.mid(11).trimmed();
            }
          }
          QByteArray body;
          if (first.contains("/releases"))
            body = releases;
          else if (first.contains("SHA256SUMS"))
            body = sums;
          else if (first.contains(archiveName.toUtf8()))
            body = archive;
          socket->write(body.isEmpty() ? QByteArray("HTTP/1.1 404 Not Found\r\n"
                                                    "Content-Length: 0\r\n"
                                                    "Connection: close\r\n\r\n")
                                       : httpResponse(body));
          socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket,
                &QObject::deleteLater);
      }
    });
    return server_.listen(QHostAddress::LocalHost, 0);
  }

  QString base() const {
    return QStringLiteral("http://127.0.0.1:%1").arg(server_.serverPort());
  }

private:
  QTcpServer server_;
  QHash<QTcpSocket *, QByteArray> buffer_;
};

bool writeArchive(const QString &root, const QString &name, QByteArray &archive,
                  QByteArray &sums) {
  const QString tree = root + QStringLiteral("/pack/signature");
  for (const auto *part : {"pe", "elf", "macho", "features"})
    QDir().mkpath(tree + QLatin1Char('/') + QLatin1String(part));
  QFile marker(tree + QStringLiteral("/pe/marker"));
  if (!marker.open(QIODevice::WriteOnly) || marker.write("ok") != 2)
    return false;
  marker.close();
  const QString path = root + QLatin1Char('/') + name;
  if (QProcess::execute(QStringLiteral("tar"),
                        {QStringLiteral("-cJf"), path, QStringLiteral("-C"),
                         root + QStringLiteral("/pack"),
                         QStringLiteral("signature")}) != 0)
    return false;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return false;
  archive = file.readAll();
  sums = QCryptographicHash::hash(archive, QCryptographicHash::Sha256).toHex() +
         "  " + name.toUtf8() + "\n";
  return true;
}

} // namespace

class SignatureDownloadTests final : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    neverd::gui::WindowFrame::frameDialogs(*qApp);
    neverd::gui::Theme::instance().apply();
  }

  void init() {
    home_ = std::make_unique<QTemporaryDir>();
    QVERIFY(home_->isValid());
    savedHome_ = qgetenv("HOME");
    savedURL_ = qgetenv("NEVERD_SIGNATURE_URL");
    savedTag_ = qgetenv("NEVERD_SIGNATURE_TAG");
    savedSums_ = qgetenv("NEVERD_SIGNATURE_SUMS_URL");
    savedDigest_ = qgetenv("NEVERD_SIGNATURE_SHA256");
    savedAPI_ = qgetenv("NEVERD_SIGNATURE_RELEASES_API_URL");
    savedDir_ = qgetenv("NEVERD_SIGNATURE_DIR");
    qputenv("HOME", home_->path().toUtf8());
    savedLocalAppData_ = qgetenv("LOCALAPPDATA");
    qputenv("LOCALAPPDATA", home_->path().toUtf8());
    qunsetenv("NEVERD_SIGNATURE_URL");
    qunsetenv("NEVERD_SIGNATURE_TAG");
    qunsetenv("NEVERD_SIGNATURE_SUMS_URL");
    qunsetenv("NEVERD_SIGNATURE_SHA256");
    qunsetenv("NEVERD_SIGNATURE_DIR");
  }

  void cleanup() {
    restore("HOME", savedHome_);
    restore("LOCALAPPDATA", savedLocalAppData_);
    restore("NEVERD_SIGNATURE_URL", savedURL_);
    restore("NEVERD_SIGNATURE_TAG", savedTag_);
    restore("NEVERD_SIGNATURE_SUMS_URL", savedSums_);
    restore("NEVERD_SIGNATURE_SHA256", savedDigest_);
    restore("NEVERD_SIGNATURE_RELEASES_API_URL", savedAPI_);
    restore("NEVERD_SIGNATURE_DIR", savedDir_);
  }

  void progressNamesTheLibraryAndKeepsItsCancelVisible() {
    using namespace neverd::gui;
    FixtureServer hold;
    hold.holdReplies = true;
    QVERIFY(hold.listen());
    const auto base = hold.base().toUtf8();
    qputenv("NEVERD_SIGNATURE_RELEASES_API_URL", base + "/releases");
    Session session(QStringLiteral("unused-worker"));
    QWidget host;
    host.resize(800, 600);
    host.show();
    SignatureLibrary library(session, &host);
    const QString dest = home_->filePath("工作台 with spaces/bin/signature");
    library.offerDownload(dest);
    auto *start = library.findChild<QPushButton *>("signatureStart");
    auto *cancel = library.findChild<QPushButton *>("signatureCancel");
    auto *status = library.findChild<QLabel *>("signatureStatus");
    auto *path = library.findChild<QLabel *>("signatureDestination");
    auto *percent = library.findChild<QLabel *>("signaturePercent");
    auto *amount = library.findChild<QLabel *>("signatureAmount");
    auto *bar = library.findChild<QProgressBar *>();
    auto *transfer = library.findChild<SignatureDownload *>();
    QVERIFY(start && cancel && status && path && percent && amount && bar &&
            transfer);
    QVERIFY(!library.windowTitle().isEmpty());
    QCOMPARE(path->accessibleName(), QDir::toNativeSeparators(dest));
    QCOMPARE(hold.connections, 0);
    QVERIFY(hold.pending.isEmpty());
    QVERIFY(!bar->isVisible());
    const auto promptSize = library.size();
    QTest::mouseClick(start, Qt::LeftButton);
    // The prompt also asks the releases listing for the download size.
    QTRY_VERIFY(hold.pending.size() >= 1);
    const auto discovery = hold.pending.takeFirst();

    QVERIFY(discovery.socket && discovery.line.startsWith("GET /releases "));
    QCOMPARE(transfer->stage(), SignatureDownload::Stage::Discovering);
    QVERIFY(library.isVisible() && bar->isVisible() && bar->height() >= 4);
    QVERIFY(!status->text().isEmpty() && status->isVisible());
    QCOMPARE(bar->accessibleName(), status->text());
    QVERIFY(bar->y() >= status->geometry().bottom());
    QVERIFY(!start->isVisible() && cancel->isVisible() && !cancel->isDefault());
    QVERIFY(library.rect().contains(cancel->geometry()));
    QCOMPARE(bar->maximum(), 0);
    QCOMPARE(library.size(), promptSize);
    QVERIFY(amount->text().isEmpty() && percent->text().isEmpty());
    QTest::keyClick(&library, Qt::Key_Escape);
    QTRY_VERIFY(!library.isVisible());
    QVERIFY(!transfer->running());

    // Hold a real reply open: a missing length is not zero percent.
    qputenv("NEVERD_SIGNATURE_URL", base + "/pack.tar.xz");
    qputenv("NEVERD_SIGNATURE_SUMS_URL", base + "/SHA256SUMS");
    for (const bool totalKnown : {false, true}) {
      library.offerDownload(dest);
      QCOMPARE(library.size(), promptSize);
      QTest::mouseClick(start, Qt::LeftButton);
      QTRY_VERIFY(!hold.pending.isEmpty());
      // Drop the prompt's size lookup, which is also a releases request.
      while (!hold.pending.isEmpty() &&
             hold.pending.first().line.startsWith("GET /releases "))
        hold.pending.removeFirst();
      QTRY_COMPARE(hold.pending.size(), 1);
      const auto checksum = hold.pending.takeFirst();
      QVERIFY(checksum.socket && checksum.line.startsWith("GET /SHA256SUMS "));
      QCOMPARE(transfer->stage(), SignatureDownload::Stage::Checksums);
      // A TCP connection is not an archive request. Keep a second socket
      // open while the checksum reply is still outstanding.
      const int connected = hold.connections;
      QTcpSocket idle;
      idle.connectToHost(QHostAddress::LocalHost, checksum.socket->localPort());
      QTRY_COMPARE(idle.state(), QAbstractSocket::ConnectedState);
      QTRY_VERIFY(hold.connections > connected);
      QVERIFY(hold.pending.isEmpty());
      checksum.socket->write(httpResponse("test"));
      checksum.socket->disconnectFromHost();
      QTRY_COMPARE(hold.pending.size(), 1);
      const auto archive = hold.pending.takeFirst();
      QVERIFY(archive.socket && archive.line.startsWith("GET /pack.tar.xz "));
      auto *reply = archive.socket.data();
      QCOMPARE(transfer->stage(), SignatureDownload::Stage::Downloading);
      reply->write(totalKnown
                       ? "HTTP/1.1 200 OK\r\nContent-Length: 131072\r\n\r\n"
                       : "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
      // Keep the transfer open past Qt's progress notification interval.
      reply->write(QByteArray(4096, 'x'));
      QTest::qWait(180);
      reply->write(QByteArray(49152 - 4096, 'x'));
      QTRY_VERIFY(amount->text().contains(QLocale().formattedDataSize(49152)));
      QVERIFY(amount->isVisible() && bar->isVisible());
      QVERIFY(library.rect().contains(amount->geometry()));
      QVERIFY(!amount->geometry().intersects(cancel->geometry()));
      QCOMPARE(bar->accessibleDescription(), amount->text());
      QCOMPARE(library.size(), promptSize);
      QCOMPARE(bar->maximum(), totalKnown ? 1000 : 0);
      if (totalKnown) {
        QCOMPARE(bar->value(), 375);
        QVERIFY(percent->text().contains(QLocale().toString(37)));
        QVERIFY(amount->text().contains(QLocale().formattedDataSize(131072)));
      } else {
        QVERIFY(percent->text().isEmpty());
      }
      QTest::mouseClick(cancel, Qt::LeftButton);
      QTRY_VERIFY(!library.isVisible() && !transfer->running());
      QVERIFY(!QFileInfo::exists(dest));
      QVERIFY(QDir(QFileInfo(dest).absolutePath()).isEmpty());
    }
  }

  void failedVerificationCanRetryAndInstallInBackground() {
    using namespace neverd::gui;
    FixtureServer server;
    server.archiveName = QStringLiteral("neverd-test-signatures.tar.xz");
    QVERIFY(writeArchive(home_->path(), server.archiveName, server.archive,
                         server.sums));
    QVERIFY(server.listen());
    qputenv("NEVERD_SIGNATURE_URL",
            (server.base() + "/" + server.archiveName).toUtf8());
    qputenv("NEVERD_SIGNATURE_SUMS_URL",
            (server.base() + "/SHA256SUMS").toUtf8());
    qputenv("NEVERD_SIGNATURE_SHA256", QByteArray(64, 'f'));
    Session session(QStringLiteral("unused-worker"));
    QWidget host;
    host.show();
    SignatureLibrary library(session, &host);
    const auto destination = home_->filePath("portable/bin/signature");
    library.offerDownload(destination);
    auto *start = library.findChild<QPushButton *>("signatureStart");
    auto *cancel = library.findChild<QPushButton *>("signatureCancel");
    auto *status = library.findChild<QLabel *>("signatureStatus");
    auto *bar = library.findChild<QProgressBar *>();
    auto *transfer = library.findChild<SignatureDownload *>();
    QVERIFY(start && cancel && status && bar && transfer);
    const auto download = start->text();
    const auto stop = cancel->text();
    QSignalSpy failed(transfer, &SignatureDownload::failed);
    QSignalSpy installed(transfer, &SignatureDownload::installed);
    QTest::mouseClick(start, Qt::LeftButton);
    QTRY_COMPARE(failed.size(), 1);
    QVERIFY(!transfer->running() && !bar->isVisible());
    QVERIFY(status->text().contains("SHA-256"));
    QVERIFY(start->isVisible() && start->text() != download);
    QVERIFY(QDir(QFileInfo(destination).absolutePath()).isEmpty());

    qunsetenv("NEVERD_SIGNATURE_SHA256");
    const auto retrySize = library.size();
    bool backgrounded = false;
    connect(transfer, &SignatureDownload::stageChanged, &library,
            [&](SignatureDownload::Stage stage) {
              if (stage != SignatureDownload::Stage::Installing)
                return;
              QVERIFY(bar->isVisible() && bar->maximum() == 0);
              QVERIFY(cancel->text() != stop && cancel->isVisible());
              QVERIFY(!status->text().isEmpty());
              QCoreApplication::sendPostedEvents(&library,
                                                 QEvent::LayoutRequest);
              QCOMPARE(library.size(), retrySize);
              QVERIFY(cancel->width() >= cancel->minimumSizeHint().width());
              QVERIFY(library.rect().contains(cancel->geometry()));
              QTest::mouseClick(cancel, Qt::LeftButton);
              backgrounded = !library.isVisible() && transfer->running();
              // A second invocation must show the same job, never retarget it.
              transfer->start(home_->filePath("other"));
              library.offerDownload(destination);
              QVERIFY(library.isVisible() && !start->isVisible());
              QTest::keyClick(&library, Qt::Key_Escape);
            });
    QTest::mouseClick(start, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(installed.size(), 1, 15000);
    QVERIFY(backgrounded && !library.isVisible() && !transfer->running());
    QCOMPARE(failed.size(), 1);
    QCOMPARE(installed.constFirst().constFirst().toString(), destination);
    QVERIFY(QFileInfo::exists(destination + "/pe/marker"));
    QVERIFY(!QFileInfo::exists(home_->filePath("other")));
    QCOMPARE(QDir(QFileInfo(destination).absolutePath())
                 .entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
             QStringList{"signature"});
  }

  void missingArchiveReportsTheHttpStatusNotTheRequestUrl() {
    using namespace neverd::gui;
    FixtureServer server;
    server.archiveName = QStringLiteral("missing.tar.xz");
    QVERIFY(server.listen());
    qputenv("NEVERD_SIGNATURE_URL",
            (server.base() + "/" + server.archiveName).toUtf8());
    qputenv("NEVERD_SIGNATURE_SUMS_URL",
            (server.base() + "/SHA256SUMS").toUtf8());
    Session session(QStringLiteral("unused-worker"));
    QWidget host;
    host.show();
    SignatureLibrary library(session, &host);
    library.offerDownload(home_->filePath("bin/signature"));
    auto *start = library.findChild<QPushButton *>("signatureStart");
    auto *status = library.findChild<QLabel *>("signatureStatus");
    auto *transfer = library.findChild<SignatureDownload *>();
    QVERIFY(start && status && transfer);
    QSignalSpy errors(transfer, &SignatureDownload::failed);
    QTest::mouseClick(start, Qt::LeftButton);
    QTRY_COMPARE(errors.size(), 1);
    QCOMPARE(status->text(),
             transfer->tr("Could not download signatures: %1").arg("HTTP 404"));
    QVERIFY(!status->text().contains(server.base()));
    QVERIFY(!transfer->running() && start->isVisible());
    QVERIFY(QDir(home_->filePath("bin")).isEmpty());
  }

  void discoversNewestNightlyArchive() {
    FixtureServer server;
    server.archiveName =
        QStringLiteral("neverd-3389.0.1-nightly.20261224-signatures.tar.xz");
    QVERIFY(writeArchive(home_->path(), server.archiveName, server.archive,
                         server.sums));
    QVERIFY(server.listen());
    const auto base = server.base();
    QJsonArray releases{
        QJsonObject{{"draft", true},
                    {"prerelease", true},
                    {"assets", QJsonArray{QJsonObject{
                                   {"name", "neverd-draft-signatures.tar.xz"},
                                   {"browser_download_url",
                                    base + "/draft-signatures.tar.xz"}}}}},
        QJsonObject{
            {"draft", false},
            {"assets", QJsonArray{QJsonObject{
                           {"name", "neverd-linux.tar.xz"},
                           {"browser_download_url", base + "/linux.tar.xz"}}}}},
        QJsonObject{{"draft", false},
                    {"prerelease", true},
                    {"assets",
                     QJsonArray{QJsonObject{{"name", server.archiveName},
                                            {"browser_download_url",
                                             base + "/" + server.archiveName}},
                                QJsonObject{{"name", "SHA256SUMS"},
                                            {"browser_download_url",
                                             base + "/SHA256SUMS"}}}}}};
    server.releases = QJsonDocument(releases).toJson(QJsonDocument::Compact);
    qputenv("NEVERD_SIGNATURE_RELEASES_API_URL",
            (base + QStringLiteral("/releases?per_page=20")).toUtf8());

    neverd::gui::SignatureDownload download;
    QSignalSpy installed(&download, &neverd::gui::SignatureDownload::installed);
    QSignalSpy failed(&download, &neverd::gui::SignatureDownload::failed);
    using Stage = neverd::gui::SignatureDownload::Stage;
    QList<Stage> phases;
    connect(&download, &neverd::gui::SignatureDownload::stageChanged, this,
            [&](Stage stage) { phases.push_back(stage); });
    const auto destination = home_->filePath("portable/bin/signature");
    download.start(destination);
    QTRY_VERIFY_WITH_TIMEOUT(!installed.isEmpty() || !failed.isEmpty(), 15000);
    QVERIFY2(failed.isEmpty(),
             qPrintable(failed.isEmpty() ? QString()
                                         : failed.first().first().toString()));
    QCOMPARE(installed.size(), 1);
    QCOMPARE(phases, QList<Stage>({Stage::Discovering, Stage::Checksums,
                                   Stage::Downloading, Stage::Installing}));
    QVERIFY(!download.running());
    QCOMPARE(installed.first().first().toString(), destination);
    QFile marker(destination + "/pe/marker");
    QVERIFY(marker.open(QIODevice::ReadOnly));
    QCOMPARE(marker.readAll(), QByteArray("ok"));
    QCOMPARE(server.lastAccept, QByteArray("application/vnd.github+json"));
    QVERIFY(!server.lastAgent.isEmpty());
  }

private:
  static void restore(const char *name, const QByteArray &value) {
    if (value.isNull())
      qunsetenv(name);
    else
      qputenv(name, value);
  }

  std::unique_ptr<QTemporaryDir> home_;
  QByteArray savedHome_, savedLocalAppData_, savedURL_, savedTag_, savedSums_,
      savedAPI_, savedDir_, savedDigest_;
};

QTEST_MAIN(SignatureDownloadTests)
#include "SignatureDownloadTests.moc"
