//===- WorkspaceClient.cpp - Workspace frontend to the Harness CLI --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Apply CLI state updates before notifying workspace views.

#include "WorkspaceClient.h"

#include "Config.h"
#include "models/ModelDefaults.h"
#include "platform/AppPaths.h"
#include "platform/Translation.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QUrl>
#include <utility>

#ifdef QT_GUI_LIB
#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QKeySequence>
#endif

#if defined(QT_GUI_LIB) && defined(Q_OS_MACOS)
#include <QProcess>
#elif defined(QT_GUI_LIB) && defined(Q_OS_WIN)
#include <QScopeGuard>
#include <objbase.h>
#include <qt_windows.h>
#include <shlobj.h>
#endif

namespace neverd::harness {
namespace {
constexpr int kRequestTimeoutMs = 30000;

void merge(QJsonObject &state, const QJsonObject &changes) {
  for (auto it = changes.constBegin(); it != changes.constEnd(); ++it)
    state.insert(it.key(), it.value());
}

bool updateMessages(QJsonObject &state, const QJsonObject &change) {
  auto messages = state.value("messages").toArray();
  if (!wire::replaceTail(messages, change))
    return false;
  state["messages"] = messages;
  return true;
}
} // namespace

SideChatClient::SideChatClient(WorkspaceClient &workspace, const QString &id)
    : QObject(&workspace), Workspace(workspace), Id(id) {}

void SideChatClient::setDraft(const QString &text) {
  if (text != draft())
    Workspace.request("side.setDraft", wire::arguments(text), Id);
}
void SideChatClient::cancel() { Workspace.request("side.cancel", {}, Id); }
void SideChatClient::resumeQueue() {
  Workspace.request("side.resumeQueue", {}, Id);
}
void SideChatClient::discardQueuedInput(const QString &id) {
  Workspace.request("side.discardQueuedInput", wire::arguments(id), Id);
}

bool SideChatClient::update(const QJsonObject &message) {
  auto fields = message.value("values").toObject();
  if (PendingDraftId)
    fields.remove("draft");
  merge(State, fields);
#define HARNESS_SIDE_PROPERTY(Type, Name, Signal)                              \
  if (fields.contains(#Name))                                                  \
    Changed.insert(#Signal);
#include "WorkspaceProtocol.def"
#undef HARNESS_SIDE_PROPERTY
  if (message.contains("tail")) {
    if (!updateMessages(State, message.value("tail").toObject()))
      return false;
    Changed.insert("messagesChanged");
  }
  return true;
}

void SideChatClient::notify() {
  const auto changed = std::exchange(Changed, {});
  if (changed.contains("draftChanged"))
    emit draftChanged();
  if (changed.contains("messagesChanged"))
    emit messagesChanged();
  if (changed.contains("titleChanged"))
    emit titleChanged();
  if (changed.contains("runChanged"))
    emit runChanged();
}

QVariantMap WorkspaceClient::modelDefaults(const QString &model,
                                           const QUrl &server,
                                           int serverContext,
                                           int serverOutput) const {
  const auto limits =
      harness::modelDefaults(model, server, serverContext, serverOutput);
  return {{"known", limits.Known},
          {"deepSeekServer", isDeepSeekServer(server)},
          {"contextTokens", limits.ContextTokens},
          {"outputTokens", limits.OutputTokens}};
}

int WorkspaceClient::chatNameLimit() const { return kManualTitleCharacters; }

WorkspaceClient::WorkspaceClient(const QString &directory, QObject *parent)
    : QObject(parent), Directory(directory) {
  NotifyTimer.setSingleShot(true);
  connect(&NotifyTimer, &QTimer::timeout, this, &WorkspaceClient::notify);
  connect(&Process, &HarnessProcess::received, this, &WorkspaceClient::receive);
  connect(&Process, &HarnessProcess::failed, this, &WorkspaceClient::fail);
}

void WorkspaceClient::captureDiagnostics() {
  connect(&Process, &HarnessProcess::diagnostic, this, &WorkspaceClient::notice,
          Qt::UniqueConnection);
}

bool WorkspaceClient::initialize(const QString &project, QString &error,
                                 bool automaticTitles) {
  if (!Process.start(Directory, interfaceLanguage(), error))
    return false;
  if (!Process.initialize("workspace", {{"project", project},
                                        {"interactiveObjectApprovals", true},
                                        {"automaticTitles", automaticTitles}}))
    fail(tr("Could not initialize NeverD Harness CLI."));
  if (!waitFor(Ready)) {
    error = TransportError;
    Process.close();
    return false;
  }
  Initialized = true;
  return true;
}

void WorkspaceClient::setLanguage(const QString &language) {
  if (Ready)
    Process.send({{"command", "language"}, {"language", language}});
}

bool WorkspaceClient::prepareClose() {
  return !Ready || call<bool>("prepareClose", {});
}

QString WorkspaceClient::pathFromUrl(const QString &url) const {
  return localPath(url);
}

QString WorkspaceClient::fileLinkPath(const QString &link) const {
  return QDir::toNativeSeparators(
      projectFileLink(activeProject()["directory"].toString(), link));
}

bool WorkspaceClient::revealFileLink(const QString &link,
                                     const QString &expected) {
  // A file or project may have changed while the menu was open. Reveal
  // only the original file; never launch the file itself, even for scripts.
  const auto path = fileLinkPath(link);
  if (!path.isEmpty() && path == expected) {
#ifdef QT_GUI_LIB
#ifdef Q_OS_MACOS
    if (QProcess::startDetached(QStringLiteral("/usr/bin/open"), {"-R", path}))
      return true;
#elif defined(Q_OS_WIN)
    // The terminal uses QCoreApplication and has no GUI platform plugin to
    // initialize COM. Balance S_OK and S_FALSE, leaving an existing apartment
    // with a different concurrency model untouched.
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const auto cleanup = qScopeGuard([apartment] {
      if (SUCCEEDED(apartment))
        CoUninitialize();
    });
    PIDLIST_ABSOLUTE item = nullptr;
    if ((SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE) &&
        SUCCEEDED(SHParseDisplayName(reinterpret_cast<LPCWSTR>(path.utf16()),
                                     nullptr, &item, 0, nullptr))) {
      const auto shown = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
      CoTaskMemFree(item);
      if (SUCCEEDED(shown))
        return true;
    }
#endif
#ifndef Q_OS_MACOS
    const auto folder = QUrl::fromLocalFile(QFileInfo(path).absolutePath());
    if (qobject_cast<QGuiApplication *>(QCoreApplication::instance()) &&
        QDesktopServices::openUrl(folder))
      return true;
#endif
#endif
  }
  emit operationError(tr("Could not show this file in its folder."));
  return false;
}

QString WorkspaceClient::shortcutText(const QString &sequence) const {
#ifdef QT_GUI_LIB
  return QKeySequence::fromString(sequence, QKeySequence::PortableText)
      .toString(QKeySequence::NativeText);
#else
  return sequence;
#endif
}

bool WorkspaceClient::exportSession(const QString &projectId,
                                    const QString &sessionId,
                                    const QString &sideChatId,
                                    const QUrl &destination) {
  // Only the Save As dialog has asked the user to confirm a replacement.
  const auto path = destination.toLocalFile();
  if (path.isEmpty() || isRemotePath(path)) {
    emit operationError(tr("Choose a local Markdown file."));
    return false;
  }
  const auto bytes = sessionMarkdown(projectId, sessionId, sideChatId).toUtf8();
  if (bytes.isEmpty())
    return false;
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() ||
      !file.commit()) {
    emit operationError(
        tr("Cannot export to %1: %2").arg(path, file.errorString()));
    return false;
  }
  emit notice(tr("Conversation exported to %1.").arg(path));
  return true;
}

bool WorkspaceClient::exportCurrentSession(const QString &fileName, bool side) {
  if (side && !Side)
    return false;
  const auto project = activeProject();
  return exportToPath(project, project["sessionId"].toString(),
                      side ? Side->id() : QString{}, fileName);
}

bool WorkspaceClient::exportToPath(const QVariantMap &project,
                                   const QString &sessionId,
                                   const QString &sideId,
                                   const QString &fileName) {
  const auto markdown =
      sessionMarkdown(project["id"].toString(), sessionId, sideId);
  if (markdown.isEmpty())
    return false;
  QString path = QDir::fromNativeSeparators(fileName.trimmed());
  if (path.isEmpty()) {
#ifdef QT_GUI_LIB
    QGuiApplication::clipboard()->setText(markdown);
    emit notice(tr("Conversation copied to the clipboard."));
    return true;
#else
    emit operationError(tr("Choose a local Markdown file."));
    return false;
#endif
  }
  if (path.startsWith("~/"))
    path = QDir::home().filePath(path.mid(2));
  if (isRemotePath(path) || path.endsWith('/') || path == "~" ||
      (!QDir::isAbsolutePath(path) && !QUrl(path).scheme().isEmpty())) {
    emit operationError(tr("Choose a local Markdown file."));
    return false;
  }
  const QFileInfo target(QDir(project["directory"].toString()), path);
  if (target.isDir()) {
    emit operationError(tr("Choose a local Markdown file."));
    return false;
  }
  path = target.absoluteFilePath();
  if (target.suffix().isEmpty())
    path += ".md";
  const auto directory = target.absolutePath();
  if (!QDir().mkpath(directory)) {
    emit operationError(tr("Cannot create directory: %1").arg(directory));
    return false;
  }
  // A typed path never silently replaces an existing file.
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
    emit operationError(
        tr("Cannot export to %1: %2").arg(path, file.errorString()));
    return false;
  }
  const auto bytes = markdown.toUtf8();
  if (file.write(bytes) != bytes.size() || !file.flush()) {
    const auto error = file.errorString();
    file.remove();
    emit operationError(tr("Cannot export to %1: %2").arg(path, error));
    return false;
  }
  emit notice(tr("Conversation exported to %1.").arg(path));
  return true;
}

#define HARNESS_ACTION(Return, Name, Signature, Arguments)                     \
  Return WorkspaceClient::Name Signature {                                     \
    return call<Return>(#Name, wire::arguments Arguments);                     \
  }
#include "WorkspaceProtocol.def"
#undef HARNESS_ACTION

bool WorkspaceClient::waitFor(const bool &completed) {
  QDeadlineTimer deadline(kRequestTimeoutMs);
  while (!completed && TransportError.isEmpty()) {
    if (deadline.hasExpired() ||
        !Process.waitForOutput(static_cast<int>(deadline.remainingTime()))) {
      if (!completed && TransportError.isEmpty())
        fail(tr("NeverD Harness CLI did not answer the request."));
      break;
    }
  }
  return completed && TransportError.isEmpty();
}

qint64 WorkspaceClient::postInput(const QString &objectId, const QString &runId,
                                  bool side) {
  if (!Ready || (side && !Side))
    return 0;
  const auto ticket = ++RequestId;
  // Use the same ordered stream as draft changes. In particular, don't
  // defer the read of the draft to the next event loop or the next chat.
  const auto message =
      !runId.isEmpty() ? wire::invoke(ticket, "steerDraft",
                                      wire::arguments(objectId, runId, side))
      : side ? wire::invoke(ticket, "sendSideRequest", {})
             : wire::invoke(ticket, "sendRequest", wire::arguments(objectId));
  if (!Process.send(message)) {
    fail(tr("Could not send a request to NeverD Harness CLI."));
    return 0;
  }
  Posted.insert(ticket);
  QTimer::singleShot(kRequestTimeoutMs, this, [this, ticket] {
    if (Posted.contains(ticket))
      fail(tr("NeverD Harness CLI did not answer the request."));
  });
  return ticket;
}

QJsonValue WorkspaceClient::request(const QString &name, const QJsonArray &args,
                                    const QString &sideId) {
  if (!Ready || (name == "setDraft" && args.at(0) == State.value("draft")))
    return {};
  if (name == "openEvidence" || name == "inspectObject" ||
      (name == "openTextLink" &&
       QUrl(args.at(0).toString()).scheme() == "nd-evidence"))
    ShowEvidence = true;
  if (name == "createSideChat" || name == "createSideChatFromSelection" ||
      name == "selectSideChat" || name == "branchFromMessage" ||
      (name == "createPublicDraft" && args.at(0).toBool()) ||
      (name == "prepareReplyRecovery" && args.at(2).toBool()))
    ShowChat = true;
  // Neither editor should wait for a CLI round trip on each keystroke.
  if (name == "setDraft" || name == "side.setDraft") {
    const bool side = name == "side.setDraft";
    if (side && (!Side || Side->id() != sideId))
      return {};
    auto &state = side ? Side->State : State;
    state["draft"] = args.at(0);
    (side ? Side->PendingDraftId : PendingDraftId) = ++RequestId;
    auto message = wire::invoke(RequestId, name, args);
    if (side)
      message["sideChat"] = sideId;
    if (!Process.send(message))
      fail(tr("Could not send a request to NeverD Harness CLI."));
    return {};
  }
  // Read the reply and update the cache now. QML notifications are deferred
  // until the calling action returns, so handlers can issue their own requests.
  ReplyReceived = false;
  auto message = wire::invoke(++RequestId, name, args);
  if (!sideId.isEmpty())
    message["sideChat"] = sideId;
  if (!Process.send(message)) {
    fail(tr("Could not send a request to NeverD Harness CLI."));
    return {};
  }
  return waitFor(ReplyReceived) ? Reply : QJsonValue{};
}

void WorkspaceClient::fail(const QString &error) {
  if (!TransportError.isEmpty())
    return;
  Ready = false;
  TransportError = error;
  for (const auto ticket : std::as_const(Posted))
    Events.append({{"type", "input_settled"}, {"id", ticket}});
  Posted.clear();
  if (Initialized) {
    Events.append({{"type", "operation_error"}, {"text", error}});
    NotifyTimer.start();
  }
}

void WorkspaceClient::receive(const QJsonObject &message) {
  const auto type = message.value("type").toString();
  if (type == "ready") {
    if (message.value("protocol").toInt() == wire::kVersion) {
      // A standalone terminal may be paired with an older installed CLI.
      RelatedChats = message.value("relatedChats").toBool();
      PassageThreads = message.value("passageThreads").toBool();
      Ready = true;
    } else
      fail(tr("Incompatible NeverD Harness CLI protocol."));
    return;
  }
  if (type == "error" && message.value("fatal").toBool()) {
    fail(message.value("text").toString());
    return;
  }
  if (type == "response") {
    const auto id = message.value("id").toInteger();
    if (id == PendingDraftId)
      PendingDraftId = 0;
    if (Side && id == Side->PendingDraftId) {
      Side->PendingDraftId = 0;
      Side->Changed.insert("draftChanged");
    }
    if (Posted.remove(id)) {
      Events.append({{"type", "input_settled"},
                     {"id", id},
                     {"accepted", message.value("result").toBool()}});
    } else {
      if (id != RequestId || ReplyReceived)
        return;
      Reply = message.value("result");
      ReplyReceived = true;
    }
    if (message.contains("error"))
      Events.append(
          {{"type", "operation_error"}, {"text", message.value("error")}});
  } else if (type == "workspace_state") {
    // The CLI publishes state before each reply. An older draft echo must
    // not undo further typing or a completed slash command in the editor.
    auto fields = message.value("values").toObject();
    if (PendingDraftId)
      fields.remove("draft");
    merge(State, fields);
    for (const auto &signal : message.value("changed").toArray())
      Changed.insert(signal.toString().toLatin1());
  } else if (type == "workspace_messages") {
    if (!updateMessages(State, message))
      fail(tr("Invalid workspace transcript update from NeverD Harness CLI."));
  } else if (type == "side_chat") {
    const auto id = message.value("id").toString();
    if ((Side ? Side->id() : QString{}) != id) {
      if (Side)
        Side->deleteLater();
      Side = id.isEmpty() ? nullptr : new SideChatClient(*this, id);
      Changed.insert("sideChatChanged");
    }
    if (Side && !Side->update(message))
      fail(tr("Invalid side chat transcript update from NeverD Harness CLI."));
  } else {
    Events.append(message);
  }
  NotifyTimer.start();
}

void WorkspaceClient::notify() {
  const auto changed = std::exchange(Changed, {});
  const auto events = std::exchange(Events, {});
#define HARNESS_STATE_SIGNAL(Name)                                             \
  if (changed.contains(#Name))                                                 \
    emit Name();
#include "WorkspaceProtocol.def"
#undef HARNESS_STATE_SIGNAL
  if (Side)
    Side->notify();
  for (const auto &event : events) {
    const auto type = event.value("type").toString();
    const auto text = event.value("text").toString();
    if (type == "input_settled")
      emit inputSettled(event.value("id").toInteger(),
                        event.value("accepted").toBool());
    else if (type == "operation_error")
      emit operationError(text);
    else if (type == "notice")
      emit notice(text);
    else if (type == "gateway_tested")
      emit gatewayTested(event.value("requestId").toInt(),
                         event.value("result").toObject().toVariantMap());
    else if (type == "backup_encryption_finished")
      emit backupEncryptionFinished(
          event.value("requestId").toInt(),
          event.value("result").toObject().toVariantMap());
    else if (type == "model_context_resolved")
      emit modelContextResolved(
          event.value("requestId").toInt(), event.value("tokens").toInt(), text,
          event.value("capabilities").toObject().toVariantMap());
    else if (type == "passage_updated")
      emit passageUpdated(event.value("thread").toObject().toVariantMap());
    else if (type == "advisor_resolved")
      emit advisorResolved(event.value("requestId").toString(),
                           event.value("answer").toString(), text);
    else if (type == "model_list_resolved")
      emit modelListResolved(event.value("requestId").toInt(),
                             event.value("models").toArray().toVariantList(),
                             text);
    else if (type == "model_settings_saved")
      emit modelSettingsSaved();
    else if (type == "evidence_opened" && ShowEvidence &&
             event.value("id") ==
                 State.value("evidence").toObject().value("id"))
      emit evidenceOpened(event.value("id").toString(),
                          event.value("title").toString());
    else if (type == "side_chat_opened" && ShowChat)
      emit sideChatOpened();
    else if (type == "desktop_url") {
#ifdef QT_GUI_LIB
      if (QDesktopServices::openUrl(QUrl(event.value("url").toString())))
        continue;
#endif
      emit operationError(text);
    }
  }
}
} // namespace neverd::harness
