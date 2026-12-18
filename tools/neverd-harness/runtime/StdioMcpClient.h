//===- StdioMcpClient.h - One local MCP session ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Asynchronous stdio discovery and requests. The consumer owns tool policy.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_STDIOMCPCLIENT_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_STDIOMCPCLIENT_H

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <functional>

namespace neverd::harness {
class StdioMcpClient final : public QObject {
public:
  using Done = std::function<void(QJsonObject)>;
  explicit StdioMcpClient(QObject *parent = nullptr);
  ~StdioMcpClient() override;
  void start(const QString &executable, const QStringList &arguments,
             int timeoutSeconds, Done ready,
             const QJsonObject &capabilities = {});
  bool ready() const { return Ready; }
  qint64 idleRequestId() const {
    return Ready && Pending.isEmpty() ? NextId : 0;
  }
  QJsonArray tools() const { return Tools; }
  qint64 call(const QString &tool, const QJsonObject &arguments, Done done);
  qint64 readResource(const QString &uri, Done done);
  void cancel(qint64 id);
  /// Close a discovery-only session via EOF so the gateway can retire tools.
  void close(std::function<void()> done);

private:
  void initialize(const QJsonObject &capabilities);
  void listTools(const QString &cursor);
  bool send(const QJsonObject &message);
  qint64 request(const QString &method, const QJsonObject &params, Done done);
  void readOutput();
  void cancelRequest(qint64 id, bool timeout);
  void fail(const QString &error);
  struct Request {
    Done Complete;
    QTimer *Timer = nullptr;
  };
  QProcess Process;
  QByteArray Buffer;
  QHash<qint64, Request> Pending;
  QTimer Startup;
  Done OnReady;
  QJsonObject ServerCapabilities;
  QJsonArray Tools;
  QSet<QString> Names, Cursors;
  qint64 NextId = 0;
  qint64 DiscoveryBytes = 0;
  int TimeoutMs = 0;
  bool Ready = false;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_STDIOMCPCLIENT_H
