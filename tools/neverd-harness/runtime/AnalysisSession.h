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
#include "StdioMcpClient.h"
#include "project/ProjectStore.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
namespace neverd::harness {
/// \p result, an answer about the input known by \p locations, with each
/// location given as \p name. A location counts where it stands whole, as
/// a JSON string's text escapes it as well; where a longer path continues
/// it, such as a source file "name.c" beside the input, it is the image's
/// own record and stays.
QJsonObject namedInput(const QJsonObject &result, const QStringList &locations,
                       const QString &name);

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
  bool ready() const { return Mcp ? Mcp->ready() : Ready; }
  /// A running provider belongs to the input and transport it opened.
  bool readyFor(const QString &executable, const AnalysisObject &object,
                Transport transport, const QString &attachment = {}) const;
  bool supportsReadOnly(const QString &tool) const;
  // Whether catalog \p tools offers \p tool as a read-only tool.
  static bool supportsReadOnlyIn(const QJsonArray &tools, const QString &tool);
  QJsonArray tools() const { return Tools; }
  QString identity() const { return Identity; }
  bool native() const { return !Mcp && !attached(); }
  bool attachedWorker() const { return !Mcp && attached(); }
  /// A shared workbench session moves with the user's edits.
  bool attached() const { return !Attachment.isEmpty(); }
  qint64 idleRequestId() const {
    if (Mcp)
      return Mcp->idleRequestId();
    return Ready && Pending.isEmpty() ? NextId : 0;
  }

private:
  qint64 request(const QString &method, const QJsonObject &params, Done done);
  void installTools(const QJsonArray &tools);
  Done namingFiles(Done done) const;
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
  QString LoadError;
  // The tools this session reads a file it could not load with.
  QStringList Readers;
  qint64 NextId = 0;
  int TimeoutMs = 0;
  std::unique_ptr<StdioMcpClient> Mcp;
  bool Ready = false;
  QString Executable;
  QString Attachment;
  AnalysisObject Input;
  QString Identity;
  /// Whether the provider said its answers name files rather than locate
  /// them (neverd.nameFiles); the worker's always do.
  bool NamesFiles = false;
  QStringList Locations;
  QString FileName;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_ANALYSISSESSION_H
