//===- GatewayProbe.h - One external client discovery ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Test a verified gateway without contacting a model or calling a tool.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H
#define NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H

#include "runtime/StdioMcpClient.h"

#include <QJsonArray>
#include <QJsonValue>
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
  void readEditorResult();
  void receive(const QJsonObject &frame);
  void send(const QJsonObject &frame);
  void requestStatus();
  void statusReceived(const QJsonArray &servers);
  void parseToolObjects(const QJsonValue &tools);
  void receiveCopilot(const QJsonObject &frame);
  void completed(bool success);
  void parseNames(const QJsonValue &tools, const QString &prefix = {});
  void listed(const QSet<QString> &names);
  void finish(const QString &scope);

  enum class Mode { Native, Module, Health, Editor };
  Mode Check = Mode::Native;
  StdioMcpClient Gateway;
  std::unique_ptr<QTemporaryDir> Home;
  QProcess Process;
  QTimer Deadline;
  QByteArray Profile, Output, Registration;
  QString Client, Session, Directory;
  QJsonArray Tools;
  QJsonValue PendingTools;
  std::function<void(QJsonObject)> Done;
  int Request = 0;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_GATEWAY_GATEWAYPROBE_H
