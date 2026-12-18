//===- GatewayProbe.h - One external client discovery ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Test only a verified gateway, without sending a prompt or calling a tool.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H
#define NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H

#include "runtime/StdioMcpClient.h"

#include <QJsonArray>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>
#include <functional>
#include <memory>

namespace neverd::harness {
class GatewayProbe final : public QObject {
public:
  explicit GatewayProbe(QObject *parent);
  ~GatewayProbe() override;
  void start(const QString &client, const QString &command,
             const QStringList &arguments, const QByteArray &profile,
             std::function<void(QJsonObject)> done);

private:
  void checkClient();
  void readOutput();
  void receive(const QJsonObject &frame);
  void send(const QJsonObject &frame);
  void claudeStatus();
  void listed(const QSet<QString> &names);
  void finish(const QString &scope);
  StdioMcpClient Gateway;
  std::unique_ptr<QTemporaryDir> Home;
  QProcess Process;
  QTimer Deadline;
  QByteArray Profile, Output;
  QString Client;
  QJsonArray Tools;
  std::function<void(QJsonObject)> Done;
  int Request = 0;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H
