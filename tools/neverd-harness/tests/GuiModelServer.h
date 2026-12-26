//===- GuiModelServer.h - Held loopback model for GUI tests ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Hold Responses requests until a UI test has checked the pending state.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_HARNESS_TESTS_GUIMODELSERVER_H
#define NEVERD_TOOLS_NEVERD_HARNESS_TESTS_GUIMODELSERVER_H

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>

namespace neverd::harness::test {
class ModelServer final : public QObject {
public:
  ModelServer() {
    connect(&Tcp, &QTcpServer::newConnection, this, [this] {
      auto *socket = Tcp.nextPendingConnection();
      connect(
          socket, &QTcpSocket::readyRead, this,
          [this, socket, bytes = QByteArray{}]() mutable {
            bytes += socket->readAll();
            const auto end = bytes.indexOf("\r\n\r\n");
            if (end < 0)
              return;
            qsizetype length = 0;
            for (const auto &line : bytes.left(end).split('\n'))
              if (line.toLower().startsWith("content-length:"))
                length = line.mid(15).trimmed().toLongLong();
            if (bytes.size() < end + 4 + length)
              return;
            if (bytes.startsWith("GET /models ")) {
              Catalog.append(socket);
              socket->disconnect(this);
              return;
            }
            Requests.append(
                QJsonDocument::fromJson(bytes.mid(end + 4, length)).object());
            Sockets.append(socket);
            socket->disconnect(this);
          });
    });
  }

  void respond(qsizetype index, const QJsonObject &output) {
    const QJsonObject body{
        {"status", "completed"},
        {"output", QJsonArray{output}},
        {"usage", QJsonObject{{"input_tokens", 12}, {"output_tokens", 7}}}};
    sendJson(Sockets.at(index), body);
  }

  static void sendJson(QTcpSocket *socket, const QJsonObject &body) {
    const auto bytes = QJsonDocument(body).toJson(QJsonDocument::Compact);
    socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
                  "Connection: close\r\nContent-Length: " +
                  QByteArray::number(bytes.size()) + "\r\n\r\n" + bytes);
    socket->disconnectFromHost();
  }

  QTcpServer Tcp;
  QList<QJsonObject> Requests;
  QList<QTcpSocket *> Sockets, Catalog;
};

inline QJsonObject answer(const QString &text) {
  return {{"type", "message"},
          {"role", "assistant"},
          {"content",
           QJsonArray{QJsonObject{{"type", "output_text"}, {"text", text}}}}};
}
} // namespace neverd::harness::test

#endif // NEVERD_TOOLS_NEVERD_HARNESS_TESTS_GUIMODELSERVER_H
