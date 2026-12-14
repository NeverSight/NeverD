//===- AnalysisSession.h - Object-scoped ND analysis process ----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Asynchronous queries bound to one fingerprinted analysis object.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_ANALYSISSESSION_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_ANALYSISSESSION_H
#include "project/ProjectStore.h"

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <functional>
namespace neverd::harness {
class AnalysisSession final : public QObject {
public:
  enum class Transport { Worker, Mcp };
  using Done = std::function<void(QJsonObject)>;
  explicit AnalysisSession(QObject *parent = nullptr);
  ~AnalysisSession() override;
  void start(const QString &executable, const AnalysisObject &object,
             Transport transport, int timeoutSeconds, Done ready,
             const QString &attachment = {});
  qint64 call(const QString &tool, const QJsonObject &arguments, Done done);
  qint64 readResource(const QString &uri, Done done);
  void cancel(qint64 id);
  bool ready() const { return Ready; }
  bool supportsReadOnly(const QString &tool) const;
  QJsonArray tools() const { return Tools; }
  QString identity() const { return Identity; }
  qint64 idleRequestId() const {
    return Ready && Pending.isEmpty() ? NextId : 0;
  }

private:
  qint64 request(const QString &method, const QJsonObject &params, Done done);
  void send(const QJsonObject &message);
  void receive();
  void dispatch(const QJsonObject &response);
  void sendCancellation(qint64 id);
  void failAll(const QString &error);
  QProcess Process;
  QByteArray Buffer;
  QHash<qint64, Done> Pending;
  QHash<qint64, QTimer *> Timers;
  QJsonArray Tools;
  qint64 NextId = 0;
  int TimeoutMs = 0;
  Transport Mode = Transport::Worker;
  bool Ready = false;
  QString Identity;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_ANALYSISSESSION_H
