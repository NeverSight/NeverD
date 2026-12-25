//===- SignatureDownloadTests.cpp - GUI signature fetch from HTTP --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SignatureDownload.h"

#include "neverd/sigs/SignatureInstall.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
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

  bool listen() {
    connect(&server_, &QTcpServer::newConnection, this, [this] {
      while (auto *socket = server_.nextPendingConnection()) {
        connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
          buffer_[socket] += socket->readAll();
          if (!buffer_[socket].contains("\r\n\r\n"))
            return;
          const auto request = buffer_[socket];
          buffer_.remove(socket);
          const auto first = request.left(request.indexOf("\r\n"));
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

QString installedMarker() {
  const auto directory = neverd::sigs::userSignatureDirectory();
  const auto utf8 = directory.u8string();
  return QString::fromUtf8(reinterpret_cast<const char *>(utf8.data()),
                           static_cast<int>(utf8.size())) +
         QStringLiteral("/pe/marker");
}

} // namespace

class SignatureDownloadTests final : public QObject {
  Q_OBJECT
private slots:
  void init() {
    home_ = std::make_unique<QTemporaryDir>();
    QVERIFY(home_->isValid());
    savedHome_ = qgetenv("HOME");
    savedURL_ = qgetenv("NEVERD_SIGNATURE_URL");
    savedTag_ = qgetenv("NEVERD_SIGNATURE_TAG");
    savedSums_ = qgetenv("NEVERD_SIGNATURE_SUMS_URL");
    savedAPI_ = qgetenv("NEVERD_SIGNATURE_RELEASES_API_URL");
    savedDir_ = qgetenv("NEVERD_SIGNATURE_DIR");
    qputenv("HOME", home_->path().toUtf8());
    savedLocalAppData_ = qgetenv("LOCALAPPDATA");
    qputenv("LOCALAPPDATA", home_->path().toUtf8());
    qunsetenv("NEVERD_SIGNATURE_URL");
    qunsetenv("NEVERD_SIGNATURE_TAG");
    qunsetenv("NEVERD_SIGNATURE_SUMS_URL");
    qunsetenv("NEVERD_SIGNATURE_DIR");
  }

  void cleanup() {
    restore("HOME", savedHome_);
    restore("LOCALAPPDATA", savedLocalAppData_);
    restore("NEVERD_SIGNATURE_URL", savedURL_);
    restore("NEVERD_SIGNATURE_TAG", savedTag_);
    restore("NEVERD_SIGNATURE_SUMS_URL", savedSums_);
    restore("NEVERD_SIGNATURE_RELEASES_API_URL", savedAPI_);
    restore("NEVERD_SIGNATURE_DIR", savedDir_);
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
    download.start();
    QTRY_VERIFY_WITH_TIMEOUT(!installed.isEmpty() || !failed.isEmpty(), 15000);
    QVERIFY2(failed.isEmpty(),
             qPrintable(failed.isEmpty() ? QString()
                                         : failed.first().first().toString()));
    QCOMPARE(installed.size(), 1);
    QFile marker(installedMarker());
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
      savedAPI_, savedDir_;
};

QTEST_MAIN(SignatureDownloadTests)
#include "SignatureDownloadTests.moc"
