//===- AnalysisSession.cpp - Object-scoped ND analysis process
//-------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use ND's worker directly, or an explicitly configured external MCP tool
/// host.
//===----------------------------------------------------------------------===//
#include "AnalysisSession.h"

#include "common/binary/Tools.h"
#include "common/transport/Json.h"
#include "models/ModelProfile.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>
#include <QtConcurrentRun>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::AnalysisSession)
};

bool pathCharacter(QChar c) {
  return c.isLetterOrNumber() || c == '_' || c == '-' || c == '/' ||
         c == '\\' || c == '~';
}

/// \p text with \p location given as \p name where it stands whole.
QString replacedWhole(QString text, const QString &location,
                      const QString &name) {
  for (auto at = text.indexOf(location); at >= 0;
       at = text.indexOf(location, at)) {
    const auto end = at + location.size();
    const QStringView rest = QStringView(text).mid(end);
    // A longer path that starts or ends with the location names another
    // file; a full stop ends a sentence unless a name goes on after it.
    const bool longer =
        (at > 0 && (pathCharacter(text[at - 1]) || text[at - 1] == '.')) ||
        (!rest.isEmpty() &&
         (pathCharacter(rest[0]) ||
          (rest[0] == '.' && rest.size() > 1 && pathCharacter(rest[1]))));
    if (longer) {
      at = end;
      continue;
    }
    text.replace(at, location.size(), name);
    at += name.size();
  }
  return text;
}

QJsonValue named(const QJsonValue &value,
                 const QList<QPair<QString, QString>> &forms) {
  if (value.isString()) {
    auto text = value.toString();
    for (const auto &[location, name] : forms)
      text = replacedWhole(std::move(text), location, name);
    return text;
  }
  if (value.isArray()) {
    QJsonArray items;
    for (const auto &item : value.toArray())
      items.append(named(item, forms));
    return items;
  }
  if (value.isObject()) {
    auto object = value.toObject();
    for (auto it = object.begin(); it != object.end(); ++it)
      it.value() = named(it.value(), forms);
    return object;
  }
  return value;
}
} // namespace

QJsonObject namedInput(const QJsonObject &result, const QStringList &locations,
                       const QString &name) {
  QList<QPair<QString, QString>> forms;
  for (const auto &location : locations) {
    if (location.isEmpty())
      continue;
    forms.append({location, name});
    // As a JSON text inside the answer spells it.
    auto escaped = location;
    escaped.replace('\\', QStringLiteral("\\\\"));
    if (escaped != location)
      forms.append({escaped, name});
    if (location.contains('/'))
      forms.append(
          {QString(escaped).replace('/', QStringLiteral("\\/")), name});
  }
  return named(result, forms).toObject();
}

AnalysisSession::AnalysisSession(QObject *parent) : QObject(parent) {
#ifdef Q_OS_WIN
  Process.setCreateProcessArgumentsModifier(
      [](QProcess::CreateProcessArguments *args) {
        args->flags |= CREATE_NO_WINDOW;
      });
#endif
  connect(&Process, &QProcess::readyReadStandardOutput, this,
          &AnalysisSession::receive);
  // Drain diagnostics without allowing a child's stderr buffer to grow forever.
  connect(&Process, &QProcess::readyReadStandardError, this,
          [this] { Process.readAllStandardError(); });
  connect(&Process, &QProcess::errorOccurred, this, [this](auto) {
    failAll(Text::tr("ND process: %1").arg(Process.errorString()));
  });
  connect(&Process, &QProcess::finished, this, [this](int code, auto) {
    failAll(Text::tr("ND process exited (%1).").arg(code));
  });
}
void AnalysisSession::receive() {
  Buffer += Process.readAllStandardOutput();
  while (!Buffer.isEmpty()) {
    if (Buffer.size() < 4)
      return;
    const auto size = qFromBigEndian<quint32>(Buffer.constData());
    if (size == 0 || size > transport::MaxJsonBytes) {
      failAll(Text::tr("ND worker sent an invalid frame length."));
      Process.kill();
      return;
    }
    if (Buffer.size() < qsizetype(size) + 4)
      return;
    const auto json = Buffer.mid(4, size);
    Buffer.remove(0, size + 4);
    const auto document = QJsonDocument::fromJson(json);
    if (!document.isObject()) {
      failAll(Text::tr("ND sent malformed analysis JSON."));
      Process.kill();
      return;
    }
    dispatch(document.object());
  }
}

void AnalysisSession::dispatch(const QJsonObject &response) {
  if (response["type"] == "hello") {
    if (response["protocol_major"] != 1 ||
        !response["capabilities"].toArray().contains("analysis_tools_open")) {
      failAll(
          Text::tr("This ND worker does not support native binary tools. Use "
                   "the worker from the matching NeverD installation."));
      Process.kill();
    }
    return;
  }
  if (response["type"] == "fatal") {
    failAll(response["error"].toObject()["message"].toString(
        Text::tr("ND worker protocol failure.")));
    return;
  }
  if (response["type"] != "response" || response["status"] == "progress")
    return;
  const auto id = response["request_id"].toString().toLongLong();
  auto done = Pending.take(id);
  if (auto *timer = Timers.take(id))
    timer->deleteLater();
  if (!done)
    return;
  const auto result = response["payload"];
  if (response.contains("error")) {
    const auto error = response["error"].toObject();
    QJsonObject failure{
        {"error", error["message"].toString(Text::tr("ND request failed."))}};
    if (error["code"].isString())
      failure["error_code"] = error["code"];
    done(std::move(failure));
  } else if (response["status"] == "cancelled")
    done({{"cancelled", true}, {"error", Text::tr("ND query cancelled.")}});
  else if (!result.isObject())
    done({{"error", Text::tr("ND returned a non-object result.")}});
  else
    done(result.toObject());
}

AnalysisSession::~AnalysisSession() {
  Process.disconnect(this);
  if (Process.state() != QProcess::NotRunning) {
    Process.kill();
    Process.waitForFinished(model_limits::kProcessExitWaitMs);
  }
}
void AnalysisSession::send(const QJsonObject &message) {
  const auto json = QJsonDocument(message).toJson(QJsonDocument::Compact);
  QByteArray frame(4, '\0');
  qToBigEndian<quint32>(quint32(json.size()), frame.data());
  Process.write(frame + json);
}
void AnalysisSession::sendCancellation(qint64 id) {
  send({{"protocol_major", 1},
        {"request_id", QString::number(++NextId)},
        {"operation", "cancel"},
        {"payload", QJsonObject{{"request_id", QString::number(id)}}}});
}
qint64 AnalysisSession::request(const QString &method,
                                const QJsonObject &params, Done done) {
  const auto id = ++NextId;
  Pending.insert(id, std::move(done));
  auto *timer = new QTimer(this);
  timer->setSingleShot(true);
  Timers.insert(id, timer);
  connect(timer, &QTimer::timeout, this, [this, id] {
    auto done = Pending.take(id);
    if (auto *timer = Timers.take(id))
      timer->deleteLater();
    sendCancellation(id);
    if (done)
      done({{"error", Text::tr("ND request timed out; engine computation may "
                               "still be finishing.")}});
  });
  timer->start(TimeoutMs);
  send({{"protocol_major", 1},
        {"request_id", QString::number(id)},
        {"operation", method},
        {"payload", params}});
  return id;
}
bool AnalysisSession::readyFor(const QString &executable,
                               const AnalysisObject &object,
                               Transport transport,
                               const QString &attachment) const {
  return ready() && executable == Executable &&
         (transport == Transport::Mcp) == bool(Mcp) &&
         attachment == Attachment && object.Id == Input.Id &&
         object.Path == Input.Path && object.Sha256 == Input.Sha256;
}

void AnalysisSession::start(const QString &executable,
                            const AnalysisObject &object, Transport transport,
                            int timeoutSeconds, Done ready,
                            const QString &attachment) {
  TimeoutMs = timeoutSeconds * 1000;
  Executable = executable;
  Attachment = attachment;
  Input = object;
  Identity = QUuid::createUuid().toString(QUuid::WithoutBraces);
  NamesFiles = false;
  FileName = QFileInfo(object.Path).fileName();
  Locations = {object.Path, QDir::toNativeSeparators(object.Path)};
  if (const auto canonical = QFileInfo(object.Path).canonicalFilePath();
      !canonical.isEmpty())
    Locations << canonical << QDir::toNativeSeparators(canonical);
  Locations.removeDuplicates();
  auto *watcher = new QFutureWatcher<FingerprintResult>(this);
  connect(
      watcher, &QFutureWatcher<FingerprintResult>::finished, this,
      [this, watcher, executable, object, attachment, transport, timeoutSeconds,
       ready = std::move(ready)] {
        const auto fingerprint = watcher->result();
        watcher->deleteLater();
        if (!fingerprint.Error.isEmpty() ||
            fingerprint.Sha256 != object.Sha256) {
          ready({{"error",
                  fingerprint.Error.isEmpty()
                      ? Text::tr(
                            "Analysis object changed since it was registered. "
                            "Add the new version as a separate object.")
                      : fingerprint.Error}});
          return;
        }
        if (transport == Transport::Mcp) {
          // Naming files rather than exposing their locations is a contract
          // of the object-bound ND adapter, not of generic tool providers.
          Mcp = std::make_unique<StdioMcpClient>();
          const auto args = attachment.isEmpty()
                                ? QStringList{"--file", object.Path}
                                : QStringList{"--attach", attachment};
          const QJsonObject capabilities{
              {"experimental",
               QJsonObject{{"neverd", QJsonObject{{"nameFiles", true}}}}}};
          Mcp->start(
              executable, args, timeoutSeconds,
              [this, ready](QJsonObject result) {
                if (result.contains("error"))
                  return ready(std::move(result));
                NamesFiles = result["capabilities"]
                                 .toObject()["experimental"]
                                 .toObject()["neverd"]
                                 .toObject()["nameFiles"]
                                 .toBool();
                installTools(Mcp->tools());
                ready({{"ready", true}});
              },
              capabilities);
          return;
        }
        auto startDone = std::make_shared<Done>(ready);
        auto connection = std::make_shared<QMetaObject::Connection>();
        *connection = connect(
            &Process, &QProcess::errorOccurred, this,
            [startDone, connection](auto) {
              QObject::disconnect(*connection);
              if (*startDone) {
                auto done = std::move(*startDone);
                done({{"error",
                       Text::tr(
                           "Unable to start the ND analysis provider. Check "
                           "its executable path and dependencies.")}});
              }
            });
        connect(
            &Process, &QProcess::started, this,
            [this, startDone, connection, object, attachment] {
              QObject::disconnect(*connection);
              request(
                  "analysis_tools_open",
                  {{"path", object.Path},
                   {"sha256", object.Sha256},
                   {"attachment", attachment}},
                  [this, startDone](QJsonObject result) {
                    auto done = std::move(*startDone);
                    if (result.contains("error"))
                      return done(result);
                    if (!result["tools"].isArray())
                      return done(
                          {{"error",
                            Text::tr("ND returned an invalid tool catalog.")}});
                    installTools(result["tools"].toArray());
                    if (!attached()) {
                      LoadError = result["load_error"].toString().trimmed();
                      if (result["document"].isString())
                        LoadError =
                            "This object is open as a source or VM document";
                      for (const auto &reader : result["readers"].toArray())
                        if (supportsReadOnly(reader.toString()))
                          Readers.append(reader.toString());
                    }
                    Ready = true;
                    done({{"ready", true}});
                  });
            },
            Qt::SingleShotConnection);
        Process.setWorkingDirectory(QFileInfo(executable).absolutePath());
        Process.start(executable, {}, QIODevice::ReadWrite);
      });
  watcher->setFuture(QtConcurrent::run(
      [path = object.Path] { return ProjectStore::fingerprint(path); }));
}
void AnalysisSession::installTools(const QJsonArray &tools) {
  for (const auto &tool : tools) {
    const auto name = tool.toObject().value("name").toString();
    if (!attached() || (name != "current_selection" && name != "navigate_gui" &&
                        name != "highlight_gui"))
      Tools.append(tool);
  }
}
bool AnalysisSession::supportsReadOnly(const QString &tool) const {
  return supportsReadOnlyIn(Tools, tool);
}
bool AnalysisSession::supportsReadOnlyIn(const QJsonArray &tools,
                                         const QString &tool) {
  for (const auto &value : tools) {
    const auto definition = value.toObject();
    if (definition["name"] == tool &&
        definition["annotations"].toObject()["readOnlyHint"].toBool())
      return true;
  }
  return false;
}
qint64 AnalysisSession::call(const QString &tool, const QJsonObject &arguments,
                             Done done) {
  if (!ready()) {
    done({{"error", Text::tr("ND analysis session is not ready.")}});
    return 0;
  }
  if (!supportsReadOnly(tool)) {
    if (!LoadError.isEmpty()) {
      const auto *query = binary_tools::findAnalysisQuery(tool.toStdString());
      if (!query || query->ReadsImage) {
        // The readers this session offers for the file it could not load.
        const QString readers =
            Readers.isEmpty()
                ? QString("Use read_file_bytes with a file offset.")
                : "Read it with " + Readers.join(", ") +
                      ", and its bytes with read_file_bytes by file offset.";
        done({{"error_code", "not_loaded"},
              {"error", LoadError + ". No image to read. " + readers},
              {"tool", tool}});
        return 0;
      }
    }
    done({{"error_code", "nd_tool_unavailable"},
          {"error", "The analysis provider does not advertise this read-only "
                    "tool. Use the "
                    "available tools for this object."},
          {"tool", tool}});
    return 0;
  }
  if (Mcp)
    return Mcp->call(tool, arguments, namingFiles(std::move(done)));
  return request("analysis_tool_call",
                 {{"name", tool}, {"arguments", arguments}, {"location", true}},
                 std::move(done));
}
AnalysisSession::Done AnalysisSession::namingFiles(Done done) const {
  // A provider that did not say it names files may locate the input it was
  // given; its reader is not given the host's file system.
  if (NamesFiles)
    return done;
  return [done = std::move(done), locations = Locations, name = FileName](
             QJsonObject result) { done(namedInput(result, locations, name)); };
}
void AnalysisSession::cancel(qint64 id) {
  if (Mcp)
    return Mcp->cancel(id);
  auto done = Pending.take(id);
  if (auto *timer = Timers.take(id))
    timer->deleteLater();
  if (!done)
    return;
  sendCancellation(id);
  done({{"error",
         Text::tr(
             "ND query cancelled; engine computation may still be finishing.")},
        {"cancelled", true}});
}
void AnalysisSession::failAll(const QString &error) {
  Ready = false;
  auto pending = std::move(Pending);
  Pending.clear();
  for (auto *timer : std::as_const(Timers))
    timer->deleteLater();
  Timers.clear();
  for (auto &done : pending)
    done({{"error", error}});
}
qint64 AnalysisSession::readResource(const QString &uri, Done done) {
  if (!ready() || !uri.startsWith("neverd://")) {
    done({{"error", "Expected a resource URI returned by this ND session."}});
    return 0;
  }
  if (Mcp)
    return Mcp->readResource(uri, namingFiles(std::move(done)));
  return request("analysis_tool_resource", {{"uri", uri}}, std::move(done));
}
} // namespace neverd::harness
