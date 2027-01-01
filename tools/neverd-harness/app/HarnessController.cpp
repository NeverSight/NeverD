//===- HarnessController.cpp - Harness desktop application state ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Persist user actions with project identities and keep file hashing off the
/// UI thread. Model actions are implemented in HarnessModelController.cpp.
//===----------------------------------------------------------------------===//

#include "HarnessController.h"

#include "Config.h"
#include "ConversationTitle.h"
#include "ToolCommands.h"
#include "gateway/GatewayProbe.h"
#include "platform/AppPaths.h"
#include "project/ImageStore.h"
#include "project/MemoryStore.h"
#include "runtime/Collaboration.h"
#include "runtime/CollaborationAgent.h"
#include "runtime/HarnessLoop.h"
#include "runtime/ProjectWork.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QMap>
#include <QProcess>
#include <QSslConfiguration>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QThreadPool>
#include <QUrl>
#include <QUuid>
#include <QtConcurrentRun>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
const QMap<QString, ToolAccess> &accessModes() {
  static const QMap<QString, ToolAccess> Modes{
      {"full", ToolAccess::Full},
      {"read-only", ToolAccess::ReadOnly},
      {"chat-only", ToolAccess::ChatOnly}};
  return Modes;
}

bool explicitObjectApproval(const QString &mode) {
  return mode == "ask" || mode == "allow" || mode == "deny";
}

QVariantMap objectView(const AnalysisObject &object) {
  const bool exists = QFileInfo(object.Path).isFile();
  return {{"id", object.Id},
          {"name", object.Name},
          {"path", object.Path},
          {"sha256", object.Sha256},
          {"exists", exists},
          {"scriptLanguage", exists ? object.ScriptLanguage : QString{}}};
}

QVariantMap projectView(const Project &project) {
  QVariantList objects;
  for (const auto &object : project.Objects)
    objects.append(objectView(object));
  return {{"id", project.Id},
          {"name", project.Name},
          {"directory", project.Directory},
          {"objects", objects}};
}

// Whether two listed folders are one. A folder that is gone has no canonical
// path, so two missing folders are one only when their text says so.
bool sameDirectory(const QString &left, const QString &right) {
  const QFileInfo first(left), second(right);
  if (QDir::cleanPath(first.absoluteFilePath()) ==
      QDir::cleanPath(second.absoluteFilePath()))
    return true;
  const QString canonical = first.canonicalFilePath();
  return !canonical.isEmpty() && canonical == second.canonicalFilePath();
}
} // namespace

QVariantMap HarnessController::manageTools(const QStringList &args) {
  const auto command = QCoreApplication::applicationFilePath();
  const QStringList arguments{"gateway", "--stdio", "--data-dir",
                              DataDirectory};
  if (args == QStringList{"clients"})
    return {{"clients", gatewayClients(command, arguments)}};
  // A system authorization prompt and a full archive migration can outlast
  // the workspace request deadline. Serialize backup access until completion.
  const auto action = args.value(0);
  const bool batch = action == "backup-overview" ||
                     action == "preview-backups" || action == "apply-backups";
  const bool history = action == "history" || action == "preview" ||
                       action == "restore" || action == "set-retention" ||
                       action == "delete-backup" || action == "clear-old";
  const bool protection =
      action == "encrypt-backups" || action == "create-backup-key" ||
      action == "recover-backups" || action == "rotate-backups" ||
      action == "resume-rotation" || action == "export-backups" ||
      action == "preview-import" || action == "import-backups";
  if (EncryptingBackups && (batch || history || action == "connect" ||
                            action == "disconnect" || protection))
    return {{"registration", "backup-locked"}};
  if (protection) {
    if (action == "encrypt-backups" && args.size() != 1)
      return {{"registration", "encryption-blocked"}};
    auto *watcher = new QFutureWatcher<QVariantMap>(this);
    const int request = ++ToolRequestId;
    EncryptingBackups = true;
    ++CredentialJobs;
    emit credentialChanged();
    // Keep agent.lock until the last private write, even on a stdio EOF.
    connect(this, &QObject::destroyed, watcher,
            [watcher] { watcher->waitForFinished(); });
    connect(watcher, &QFutureWatcher<QVariantMap>::finished, this,
            [this, watcher, request] {
              const auto result = watcher->result();
              watcher->deleteLater();
              EncryptingBackups = false;
              --CredentialJobs;
              emit credentialChanged();
              emit backupEncryptionFinished(
                  request, QJsonObject::fromVariantMap(result));
            });
    watcher->setFuture(QtConcurrent::run([args, command, arguments] {
      return gatewayBackups(args, command, arguments);
    }));
    return {{"requestId", request}};
  }
  if (batch)
    return gatewayBackups(args, command, arguments);
  if (history) {
    const int count = args.first() == "history"   ? 3
                      : args.first() == "preview" ? 4
                                                  : 5;
    if (args.size() != count || !QDir::isAbsolutePath(args[2]))
      return {{"registration", "restore-blocked"}};
    return manageGatewayClient(args.first(), args[1], command, arguments,
                               nullptr, args[2], args.value(3), args.value(4));
  }
  // Older windows send just the id. New ones also bind the operation to
  // the displayed file, which can change between listing and clicking.
  const bool clientRequest =
      args.size() == 2 || (args.size() == 3 && QDir::isAbsolutePath(args[2]));
  const auto path = args.size() == 3 ? args[2] : QString{};
  if (clientRequest && (args.first() == "connect" || args.first() == "status" ||
                        args.first() == "disconnect"))
    return manageGatewayClient(args.first(), args[1], command, arguments,
                               nullptr, path);
  if (args == QStringList{"cancel-test"}) {
    delete Probe.data();
    return {{"cancelled", true}};
  }
  if (clientRequest && args.first() == "test") {
    const auto client = args[1];
    QByteArray profile;
    const auto status = manageGatewayClient("status", client, command,
                                            arguments, &profile, path);
    if (profile.isEmpty())
      return status;
    delete Probe.data();
    Probe = new GatewayProbe(this);
    const auto request = ++ToolRequestId;
    Probe->start(client, command, arguments, profile,
                 [this, request, client, command, arguments, profile,
                  path = status.value("path").toString()](QJsonObject result) {
                   Probe = nullptr;
                   QByteArray current;
                   manageGatewayClient("status", client, command, arguments,
                                       &current, path);
                   if (profile != current)
                     result = {{"scope", "changed"}};
                   emit gatewayTested(request, result);
                 });
    return {{"requestId", request}};
  }
  auto result = toolCommand(DataDirectory, args);
  if (!result.contains("error")) {
    const QJsonObject server{{"command", command},
                             {"args", QJsonArray::fromStringList(arguments)}};
    const QJsonObject config{
        {"mcpServers", QJsonObject{{kGatewayServerName, server}}}};
    result["gateway"] = QString::fromUtf8(QJsonDocument(config).toJson());
  }
  return result;
}

HarnessController::HarnessController(QString directory, QObject *parent,
                                     QNetworkAccessManager *loginNetwork)
    : QObject(parent), DataDirectory(std::move(directory)),
      Login(nullptr, loginNetwork) {
  connect(&Login, &SubscriptionLogin::changed, this,
          &HarnessController::subscriptionLoginChanged);
  for (auto signal : {&HarnessController::workspaceChanged,
                      &HarnessController::sideChatChanged,
                      &HarnessController::settingsChanged})
    connect(this, signal, this, &HarnessController::sessionModelChanged);
  connect(this, &HarnessController::conversationChanged, this,
          &HarnessController::messagesChanged);
  // Also emitted when the main conversation or project changes.
  connect(this, &HarnessController::sideChatChanged, this,
          [this] { discardInactiveCompactions(false); });
  StreamTimer.setSingleShot(true);
  StreamTimer.setInterval(model_limits::kStreamUiUpdateMs);
  connect(&StreamTimer, &QTimer::timeout, this,
          &HarnessController::messagesChanged);
  RunSaveTimer.setInterval(model_limits::kRunAutosaveMs);
  connect(&RunSaveTimer, &QTimer::timeout, this, [this] {
    const auto dirty = DirtyRuns;
    for (const auto &session : dirty) {
      const auto *project = findProject(session.ProjectId);
      QString error;
      if (project && !ProjectStore::saveConversation(
                         *project,
                         ResearchRuntime::autosave(Conversations.value(session),
                                                   Runtimes.value(session)),
                         error, session.Id)) {
        if (auto *runtime = Runtimes.value(session))
          runtime->cancel();
        emit operationError(error);
      } else
        DirtyRuns.remove(session);
    }
    if (DirtyRuns.isEmpty())
      RunSaveTimer.stop();
  });
  DraftTimer.setSingleShot(true);
  DraftTimer.setInterval(kDraftSaveDelayMs);
  connect(&DraftTimer, &QTimer::timeout, this, [this] {
    QString error;
    if (!flush(error))
      emit operationError(error);
  });
  MemoryTimer.setSingleShot(true);
  MemoryTimer.setInterval(kMemoryIdleDelayMs);
  connect(&MemoryTimer, &QTimer::timeout, this,
          &HarnessController::drainMemory);
  connect(this, &HarnessController::credentialChanged, this, [this] {
    if (!credentialBusy())
      scheduleMemory();
  });
  connect(&Learner, &MemoryLearner::finished, this,
          [this](const QString &, int added, const QString &error) {
            MemoryStatus =
                added < 0 ? tr("Memory organization is paused. Pending records "
                               "are kept.")
                : error.isEmpty()
                    ? tr("Memory organized · new notes: %1").arg(added)
                    : tr("Memory organization did not finish: %1").arg(error);
            refreshMemory();
            emit memoryChanged();
            scheduleMemory();
          });
}

// A model preview or refresh must agree with initial loading about the
// configuration format. Do not apply any workspace settings or open the
// credential store just to read the model.
std::optional<ModelProfile>
HarnessController::readConfiguredModel(QJsonObject &config,
                                       QString &error) const {
  const QString path = QDir(DataDirectory).filePath("config.json");
  if (!ProjectStore::readJson(path, config, error, true))
    return std::nullopt;
  if (config.isEmpty() && !QFileInfo::exists(path))
    return ModelProfile{};
  if (config.value("version").toInt(-1) != kStorageVersion ||
      !config.value("projects").isArray()) {
    error = tr("The global configuration is invalid. Check %1.").arg(path);
    return std::nullopt;
  }
  if (!config.contains("model"))
    return ModelProfile{};
  auto profile = ModelProfile::fromJson(config["model"].toObject(), error);
  if (profile && profile->ProtocolDefault) {
    profile->ProtocolHome = DataDirectory;
    profile->applyModelRoute();
  }
  if (profile && profile->subscribed()) {
    if (profile->CredentialId.isEmpty()) {
      error = SubscriptionLogin::unavailable();
      return std::nullopt;
    }
    profile->CredentialHome = DataDirectory;
  }
  return profile;
}

bool HarnessController::loadConfiguration(QJsonObject &config, QString &error) {
  const auto profile = readConfiguredModel(config, error);
  if (!profile)
    return false;
  if (!config.isEmpty()) {
    const QString path = QDir(DataDirectory).filePath("config.json");
    // Omitted settings take their defaults. The theme follows the workbench, so
    // "lightTheme" is kept only for older Harness builds.
    const auto optional = [&config](const char *field,
                                    bool (QJsonValue::*is)() const) {
      return !config.contains(field) || (config.value(field).*is)();
    };
    if ((config.contains("toolAccess") &&
         !accessModes().contains(config.value("toolAccess").toString())) ||
        !optional("sharing", &QJsonValue::isBool) ||
        !optional("lightTheme", &QJsonValue::isBool) ||
        !optional("guiPath", &QJsonValue::isString) ||
        !loadPromptSettings(config) ||
        !optional("mcpPath", &QJsonValue::isString)) {
      error = tr("The global configuration is invalid. Check %1.").arg(path);
      return false;
    }
    Access = accessModes().value(config.value("toolAccess").toString(),
                                 ToolAccess::Full);
    Sharing = config.value("sharing").toBool();
    for (const auto *field : {"useMemory", "generateMemory"})
      if (config.contains(field) && !config[field].isBool()) {
        error = tr("The global configuration is invalid. Check %1.").arg(path);
        return false;
      }
    UseMemory = config["useMemory"].toBool(true);
    GenerateMemory = config["generateMemory"].toBool(true);
    if (!optional("autoAddAnalysisObjects", &QJsonValue::isBool) ||
        !optional("projectObjectApprovals", &QJsonValue::isObject)) {
      error = tr("Invalid setting for adding analysis objects.");
      return false;
    }
    const auto approvals = config.value("projectObjectApprovals").toObject();
    for (auto it = approvals.begin(); it != approvals.end(); ++it) {
      const auto entry = it.value().toObject();
      if (!QDir::isAbsolutePath(it.key()) ||
          entry["projectId"].toString().isEmpty() ||
          !explicitObjectApproval(entry["mode"].toString())) {
        error = tr("Invalid setting for adding analysis objects.");
        return false;
      }
    }
    ProjectObjectApprovals = approvals;
    AutoAddAnalysisObjects = config["autoAddAnalysisObjects"].toBool();
    LightTheme = config.value("lightTheme").toBool();
    GuiPath = config.value("guiPath").toString();
    McpPath = config.value("mcpPath").toString();
    if (config.contains("model"))
      Profile = *profile;
    if (config.contains("savedSubscriptions")) {
      if (!config["savedSubscriptions"].isObject()) {
        error = tr("The global configuration is invalid. Check %1.").arg(path);
        return false;
      }
      const auto saved = config["savedSubscriptions"].toObject();
      for (auto it = saved.begin(); it != saved.end(); ++it) {
        auto other = ModelProfile::fromJson(it.value().toObject(), error);
        if (!other || !other->subscribed() || other->Plan == Profile.Plan ||
            subscriptionId(other->Plan) != it.key() ||
            other->CredentialId.isEmpty() || !other->validate(error)) {
          error =
              tr("The global configuration is invalid. Check %1.").arg(path);
          return false;
        }
        other->CredentialHome = DataDirectory;
        SavedSubscriptions.insert(it.key(), *other);
      }
    }
    if (Profile.subscribed() && config.contains("beforeSubscription")) {
      BeforeSubscription = ModelProfile::fromJson(
          config["beforeSubscription"].toObject(), error);
      if (!BeforeSubscription || BeforeSubscription->subscribed()) {
        error = tr("The global configuration is invalid. Check %1.").arg(path);
        return false;
      }
    }
  }
  return true;
}

bool HarnessController::initializeModelOnly(QString &error) {
  ModelOnly.emplace();
  return loadConfiguration(*ModelOnly, error);
}

bool HarnessController::initialize(QString &error) {
  QJsonObject config;
  if (!loadConfiguration(config, error))
    return false;
  if (!config.isEmpty()) {
    for (const auto &entry : config.value("projects").toArray()) {
      if (!entry.isString() || entry.toString().isEmpty()) {
        error = tr("The global configuration contains an invalid project "
                   "path: %1")
                    .arg(QDir(DataDirectory).filePath("config.json"));
        return false;
      }
      if (!KnownDirectories.contains(entry.toString()))
        KnownDirectories.append(entry.toString());
    }
    if (HarnessLoop::shouldPrepareReadTls(Profile, Access)) {
      // The first HTTPS post can synchronously initialize the TLS backend
      // on the UI thread. Overlap only Qt's local defaults with opening the
      // workspace. Never open a socket, retain a configuration or queue
      // work behind another job. Leave a worker for credential loading.
      auto *pool = QThreadPool::globalInstance();
      if (pool->maxThreadCount() - pool->activeThreadCount() > 1)
        pool->tryStart([] { (void)QSslConfiguration::defaultConfiguration(); });
    }
    // A listed folder that does not open stays listed, with the reason: a
    // drive may be away for a day, and the person removes what is gone.
    for (const auto &directory : KnownDirectories) {
      QString issue;
      auto project = ProjectStore::open(directory, issue);
      if (project && bindProject(*project, issue))
        continue;
      const QString folder = QFileInfo(directory).fileName();
      Unavailable.append({project            ? project->Name
                          : folder.isEmpty() ? directory
                                             : folder,
                          directory, issue});
    }
  }
  const QString wanted = config.value("activeProjectId").toString();
  if (findProject(wanted))
    selectProject(wanted);
  else if (!Projects.isEmpty())
    selectProject(Projects.front().Id);
  if (!writeCatalog(error))
    return false;
  emit settingsChanged();
  emit workspaceChanged();
  reloadCredential();
  return true;
}

Project *HarnessController::findProject(const QString &id) {
  for (auto &project : Projects)
    if (project.Id == id)
      return &project;
  return nullptr;
}

const Project *HarnessController::findProject(const QString &id) const {
  for (const auto &project : Projects)
    if (project.Id == id)
      return &project;
  return nullptr;
}

const AnalysisObject *HarnessController::findObject(const Project &project,
                                                    const QString &id) const {
  for (const auto &object : project.Objects)
    if (object.Id == id)
      return &object;
  return nullptr;
}

bool HarnessController::bindProject(Project project, QString &error) {
  if (const auto *existing = findProject(project.Id)) {
    if (QFileInfo(existing->Directory) != QFileInfo(project.Directory)) {
      error = tr("Two directories use the same project ID: %1\n%2")
                  .arg(existing->Directory, project.Directory);
      return false;
    }
    return true;
  }
  auto lock = std::make_unique<QLockFile>(
      QDir(ProjectStore::stateDirectory(project)).filePath("editor.lock"));
  if (!lock->tryLock()) {
    error = tr("The project is open in another Harness window, or its "
               "directory cannot be written: %1")
                .arg(project.Directory);
    return false;
  }
  SessionIndex index;
  if (!SessionIndex::load(project, index, error))
    return false;
  SessionIndexes.insert(project.Id, index);
  for (const auto &id : index.Ids)
    if (!loadSession(project, id, error)) {
      releaseSessions(project.Id);
      return false;
    }
  ProjectLocks.push_back(std::move(lock));
  Projects.append(std::move(project));
  const auto &bound = Projects.constLast();
  if (!WorkbenchClient && WorkbenchAttachment.isEmpty()) {
    auto *board = new ProjectWork(this);
    WorkBoards.insert(bound.Id, board);
    connect(board, &ProjectWork::changed, this,
            &HarnessController::workspaceChanged);
  }
  // Display hints are never stored on disk. Probe each registered
  // file once, off the UI thread; never consult workbench attachment paths.
  if (!WorkbenchClient && !bound.Objects.isEmpty()) {
    QtConcurrent::run([objects = bound.Objects] {
      QHash<QString, AnalysisObject> hints;
      for (auto object : objects) {
        object.ScriptLanguage = ProjectStore::scriptLanguageHint(object.Path);
        if (!object.ScriptLanguage.isEmpty())
          hints.insert(object.Id, object);
      }
      return hints;
    })
        .then(this, [this, id = bound.Id](
                        const QHash<QString, AnalysisObject> &hints) {
          auto *target = findProject(id);
          if (!target || hints.isEmpty())
            return;
          bool changed = false, selected = false;
          for (auto &object : target->Objects) {
            const auto hint = hints.constFind(object.Id);
            if (hint == hints.cend() || object.Path != hint->Path ||
                object.Sha256 != hint->Sha256)
              continue;
            object.ScriptLanguage = hint->ScriptLanguage;
            changed = true;
            selected |= ActiveId == id && SelectedObjectId == object.Id;
          }
          if (changed)
            emit workspaceChanged();
          if (selected)
            emit objectChanged();
        });
  }
  scheduleMemory();
  return true;
}

bool HarnessController::loadSession(const Project &project, const QString &id,
                                    QString &error) {
  const SessionKey session{project.Id, id};
  QJsonObject conversation;
  if (!ProjectStore::readConversation(project, conversation, error, id))
    return false;
  QString recoveryError;
  if (!ResearchRuntime::recoverChat(project, id, conversation, recoveryError))
    emit operationError(recoveryError);
  auto messages = conversation["messages"].toArray();
  bool interrupted = false;
  for (qsizetype i = 0; i < messages.size(); ++i) {
    auto message = messages[i].toObject();
    if (message["status"] == "running" || message["status"] == "pending") {
      message["status"] = "interrupted";
      messages[i] = message;
      interrupted = true;
    }
  }
  if (!conversation["pendingInputs"].toArray().isEmpty()) {
    conversation["queuePaused"] = true;
    interrupted = true;
  }
  if (interrupted) {
    conversation["messages"] = messages;
    if (!ProjectStore::saveConversation(project, conversation, error, id))
      return false;
  }
  GoalState goal;
  if (!GoalState::load(project, goal, error, id) ||
      !loadSideChats(project, session, error) ||
      !loadSessionModel(project, id, error))
    return false;
  for (const auto &side : SideChatIds.value(session))
    if (!loadSessionModel(project, side, error))
      return false;
  if (QFileInfo::exists(QDir(ProjectStore::sessionDirectory(project, id))
                            .filePath("router/experts.json"))) {
    if (!ensureRuntime(session)->openConversation(project, id, error)) {
      delete Runtimes.take(session);
      return false;
    }
  }
  Goals.insert(session, goal);
  Conversations.insert(session, conversation);
  return true;
}

QVariantList HarnessController::projects() const {
  QVariantList values;
  for (const auto &project : Projects) {
    auto view = projectView(project);
    QVariantList pinned, sessions, archived;
    const auto index = SessionIndexes.value(project.Id);
    for (const auto &id : index.Ids) {
      const SessionKey key{project.Id, id};
      const bool hidden = index.Archived.contains(id);
      const bool pin = index.Pinned.contains(id);
      // Number blank or duplicate titles before moving pinned rows to the top.
      const auto number = pinned.size() + sessions.size() + 1;
      auto &list = hidden ? archived : pin ? pinned : sessions;
      const auto conversation = Conversations.value(key);
      const auto messages = conversation["messages"].toArray();
      list.prepend(QVariantMap{
          {"id", id},
          {"pinned", pin},
          {"hasDraft", !conversation["draft"].toString().isEmpty() ||
                           !conversation["context"].toArray().isEmpty() ||
                           conversation.contains("stashedDraft")},
          {"number", hidden ? 0 : number},
          {"title", conversationTitle(conversation)},
          {"lastMessageAt",
           messages.isEmpty()
               ? QString{}
               : messages.last().toObject()["createdAt"].toString()},
          {"running", !hidden && sessionBusy(key)}});
    }
    view["sessions"] = pinned.isEmpty() ? sessions : pinned + sessions;
    view["archived"] = archived;
    values.append(view);
  }
  return values;
}

QVariantList HarnessController::unavailableProjects() const {
  QVariantList values;
  // `records` says whether the folder holds Harness state that removing it
  // could also delete.
  for (const auto &entry : Unavailable)
    values.append(QVariantMap{
        {"name", entry.Name},
        {"directory", entry.Directory},
        {"issue", entry.Issue},
        {"records", QFileInfo(ProjectStore::stateDirectory(Project{
                                  {}, {}, localPath(entry.Directory), {}}))
                        .isDir()}});
  return values;
}

QVariantMap HarnessController::activeProject() const {
  const auto *project = findProject(ActiveId);
  if (!project)
    return {};
  auto view = projectView(*project);
  const auto index = SessionIndexes.value(project->Id);
  view["sessionId"] = index.Active;
  view["imageRoot"] = ProjectStore::stateDirectory(*project);
  view["objectApprovalMode"] = projectObjectApprovalMode(*project);
  view["sessionPinned"] = index.Pinned.contains(index.Active);
  if (const auto *board = WorkBoards.value(project->Id);
      board && Access == ToolAccess::Full) {
    view["coordination"] = board->view(index.Active);
    if (const auto *channel = Channels.value(project->Id))
      view["collaboration"] =
          channel->view(effectiveModel({project->Id, index.Active}));
  }
  view["sessionTitle"] = conversationTitle(activeConversation());
  if (activeConversation().contains("branchOrigin"))
    view["branchOrigin"] =
        activeConversation()["branchOrigin"].toObject().toVariantMap();
  return view;
}

QVariantMap HarnessController::selectedObject() const {
  const auto *project = findProject(ActiveId);
  const auto *object =
      project ? findObject(*project, SelectedObjectId) : nullptr;
  if (!object)
    return {};
  auto view = objectView(*object);
  // The override writes beside the file. Offer it only after a concrete
  // refusal in the current conversation, never from a file name or suffix.
  const auto *runtime = Runtimes.value(activeSession());
  auto *side = sideChat();
  if ((runtime && runtime->reportedUnknownMode(object->Id)) ||
      (side && side->chatRuntime()->reportedUnknownMode(object->Id)))
    view["canSetFunctionModes"] =
        view.value("exists").toBool() && !resolveWorker().isEmpty();
  return view;
}

QVariantList HarnessController::messages() const {
  return visibleMessages(activeConversation(), WorkbenchClient
                                                   ? TranscriptView::Workbench
                                                   : TranscriptView::Main);
}

bool HarnessController::flush(QString &error) {
  DraftTimer.stop();
  for (auto *chat : std::as_const(SideChats))
    if (!chat->flush(error))
      return false;
  if (!DraftDirty)
    return true;
  const auto *project = findProject(ActiveId);
  if (project && !ProjectStore::saveConversation(
                     *project,
                     ResearchRuntime::autosave(activeConversation(),
                                               Runtimes.value(activeSession())),
                     error, activeSession().Id))
    return false;
  DraftDirty = false;
  return true;
}

ShutdownStatus HarnessController::prepareShutdown() {
  for (auto *channel : std::as_const(Channels))
    channel->stopAgent();
  cancelSubscriptionLogin();
  cancelAdvisor(AdvisorId);
  for (const auto &id : PassageRuns.keys())
    cancelPassage(id);
  discardInactiveCompactions(true);
  cancelModelContext();
  cancelModelList();
  MemoryTimer.stop();
  Learner.cancel();
  if (credentialBusy()) {
    emit notice(tr("Accessing the system credential store. Complete or cancel "
                   "the system unlock prompt, then close again."));
    return ShutdownStatus::Pending;
  }
  if (!WritingProjects.isEmpty()) {
    emit notice(tr("Saving NeverD changes. Close again after the save is "
                   "confirmed."));
    return ShutdownStatus::Pending;
  }
  if (busy()) {
    emit notice(
        tr("Finishing file registration. Try closing again in a moment."));
    return ShutdownStatus::Pending;
  }
  bool hasRuns = false;
  for (const auto &session : Goals.keys())
    pauseSessionGoal(session);
  for (auto *chat : std::as_const(SideChats)) {
    if (chat->hasExperts()) {
      hasRuns = true;
      chat->chatRuntime()->stopExperts();
    }
    if (chat->running()) {
      hasRuns = true;
      chat->cancel();
    }
    QString error;
    if (!chat->flush(error)) {
      emit operationError(error);
      return ShutdownStatus::Failed;
    }
  }
  for (auto *runtime : std::as_const(Runtimes)) {
    if (runtime->hasExperts()) {
      hasRuns = true;
      runtime->stopExperts();
    }
    if (runtime->running()) {
      hasRuns = true;
      runtime->cancel();
    }
  }
  if (hasRuns) {
    emit notice(tr("Stopping analysis and saving records. Try closing again in "
                   "a moment."));
    return ShutdownStatus::Pending;
  }
  QString error;
  if (!flush(error)) {
    emit operationError(error);
    return ShutdownStatus::Failed;
  }
  return ShutdownStatus::Ready;
}

bool HarnessController::prepareClose() {
  return prepareShutdown() == ShutdownStatus::Ready;
}

bool HarnessController::saveSettings(QString &error) {
  if (WorkbenchClient)
    return true; // The workbench reads the desktop model settings as a client.
  QJsonObject config = {
      {"version", kStorageVersion},
      {"projects", QJsonArray::fromStringList(KnownDirectories)},
      {"activeProjectId", ActiveId},
      {"sharing", Sharing},
      {"useMemory", UseMemory},
      {"generateMemory", GenerateMemory},
      {"lightTheme", LightTheme},
      {"toolAccess", toolAccess()},
      {"autoAddAnalysisObjects", AutoAddAnalysisObjects},
      {"guiPath", GuiPath},
      {"additionalInstructions", GlobalPrompt.Text},
      {"replaceSystemPrompt", GlobalPrompt.Replace},
      {"projectPrompts", ProjectPrompts},
      {"mcpPath", McpPath}};
  if (!ProjectObjectApprovals.isEmpty())
    config["projectObjectApprovals"] = ProjectObjectApprovals;
  if (ModelOnly && !ModelOnly->isEmpty())
    config = *ModelOnly;
  config["model"] = Profile.toJson();
  if (SavedSubscriptions.isEmpty())
    config.remove("savedSubscriptions");
  else {
    QJsonObject saved;
    for (auto it = SavedSubscriptions.cbegin(); it != SavedSubscriptions.cend();
         ++it)
      saved.insert(it.key(), it.value().toJson());
    config["savedSubscriptions"] = saved;
  }
  if (BeforeSubscription)
    config["beforeSubscription"] = BeforeSubscription->toJson();
  else
    config.remove("beforeSubscription");
  return ProjectStore::writeJson(QDir(DataDirectory).filePath("config.json"),
                                 config, error);
}

bool HarnessController::writeCatalog(QString &error) {
  QJsonArray entries;
  if (Sharing) {
    for (const auto &project : Projects)
      for (const auto &object : project.Objects)
        entries.append(QJsonObject{{"projectId", project.Id},
                                   {"projectDirectory", project.Directory},
                                   {"objectId", object.Id},
                                   {"sha256", object.Sha256}});
  }
  return ProjectStore::writeJson(
      QDir(DataDirectory).filePath("catalog.json"),
      {{"version", kStorageVersion}, {"objects", entries}}, error);
}

bool HarnessController::createProject(const QString &name,
                                      const QString &directory) {
  QString error;
  auto project = ProjectStore::create(localPath(directory), name, error);
  if (!project) {
    emit operationError(error);
    return false;
  }
  return openProject(project->Directory);
}

bool HarnessController::openProject(const QString &directory) {
  QString error;
  const QString folder = localPath(directory);
  auto project = ProjectStore::open(folder, error);
  if (!project || !bindProject(*project, error)) {
    // A listed folder that still does not open shows its latest reason.
    for (auto &entry : Unavailable)
      if (sameDirectory(entry.Directory, folder) && entry.Issue != error) {
        entry.Issue = error;
        emit workspaceChanged();
      }
    emit operationError(error);
    return false;
  }
  const auto opened = [&](const QString &entry) {
    return sameDirectory(entry, project->Directory);
  };
  Unavailable.removeIf(
      [&](const UnavailableProject &entry) { return opened(entry.Directory); });
  if (std::none_of(KnownDirectories.cbegin(), KnownDirectories.cend(), opened))
    KnownDirectories.append(project->Directory);
  if (!selectProject(project->Id))
    return false;
  if (!writeCatalog(error))
    emit operationError(error);
  emit workspaceChanged();
  return true;
}

void HarnessController::releaseProject(qsizetype index) {
  const QString id = Projects[index].Id;
  // The learner may be organizing this project's memory; what it has not
  // finished stays pending in the folder.
  Learner.cancel();
  releaseSessions(id);
  delete Channels.take(id);
  delete WorkBoards.take(id);
  for (const auto &key : Inspectors.keys())
    if (key.startsWith(id + '/'))
      delete Inspectors.take(key);
  // The lock goes with the project, so its folder can be opened again.
  ProjectLocks.erase(ProjectLocks.begin() + index);
  Projects.removeAt(index);
}

void HarnessController::releaseSessions(const QString &projectId) {
  const auto index = SessionIndexes.take(projectId);
  for (const auto &id : index.Ids)
    releaseSession({projectId, id});
}

void HarnessController::releaseSession(const SessionKey &session) {
  for (const auto &id : PassageRuns.keys())
    if (PassageRuns.value(id).Session == session)
      cancelPassage(id);
  if (auto *channel = Channels.value(session.ProjectId))
    channel->leave(session.Id);
  if (auto *board = WorkBoards.value(session.ProjectId))
    board->leave(session.Id);
  delete Runtimes.take(session);
  SessionModels.remove(session);
  for (const auto &chat : SideChatIds.take(session)) {
    SessionModels.remove({session.ProjectId, chat});
    delete SideChats.take(session.ProjectId + '/' + chat);
  }
  ActiveSideIds.remove(session);
  Goals.remove(session);
  GoalBudgets.remove(session);
  Conversations.remove(session);
  DirtyRuns.remove(session);
}

void HarnessController::leaveActiveProject() {
  // No project is open: every view of one empties, as before the first.
  ActiveId.clear();
  SelectedObjectId.clear();
  Evidence = {};
  ExpandedDirectories.clear();
  closePreview();
  refreshFiles();
  readMemoryViews();
  emit evidenceChanged();
  emit reviewChanged();
  emit sideChatsChanged();
  emit sideChatChanged();
  emit goalChanged();
  emit workspaceChanged();
  emit conversationChanged();
  emit objectChanged();
  emit runChanged();
}

bool HarnessController::removeProject(const QString &directory,
                                      bool deleteRecords) {
  // The workbench binds one conversation of its own and keeps no list.
  if (!WorkbenchAttachment.isEmpty())
    return false;
  const QString folder = localPath(directory);
  const QString state =
      ProjectStore::stateDirectory(Project{{}, {}, folder, {}});
  const auto listed = [&](const QString &entry) {
    return sameDirectory(entry, folder);
  };
  const auto unavailable = [&](const UnavailableProject &entry) {
    return listed(entry.Directory);
  };
  qsizetype index = 0;
  while (index < Projects.size() && !listed(Projects[index].Directory))
    ++index;
  QString error;
  bool deleted = true;
  if (index == Projects.size()) {
    // A folder that did not open holds nothing here to let go of. Only one
    // on the list is touched.
    if (std::none_of(KnownDirectories.cbegin(), KnownDirectories.cend(),
                     listed) &&
        std::none_of(Unavailable.cbegin(), Unavailable.cend(), unavailable))
      return false;
    if (deleteRecords) {
      // Records go only under the project's own lock: another Harness may
      // have the folder open.
      if (QFileInfo(state).isDir()) {
        QLockFile lock(QDir(state).filePath("editor.lock"));
        if (!lock.tryLock()) {
          emit operationError(
              tr("The project is open in another Harness window, or its "
                 "directory cannot be written: %1")
                  .arg(folder));
          return false;
        }
      }
      deleted = ProjectStore::deleteState(folder);
    }
    for (const auto &entry : std::as_const(KnownDirectories))
      if (listed(entry)) {
        ProjectPrompts.remove(entry);
        ProjectObjectApprovals.remove(entry);
      }
    KnownDirectories.removeIf(listed);
    Unavailable.removeIf(unavailable);
    if (!saveSettings(error))
      emit operationError(error);
  } else {
    const Project project = Projects[index];
    if (WritingProjects.contains(project.Id) ||
        projectHasAnalysis(project.Id)) {
      emit operationError(
          tr("Stop this project's analysis before removing it."));
      return false;
    }
    // Removing forgets the project. What is kept and has not reached its
    // folder goes there first, unless the folder is gone: a save would make
    // it again.
    QString unsaved;
    if (!deleteRecords && QFileInfo(state).isDir()) {
      for (const auto &id : SessionIndexes.value(project.Id).Ids)
        pauseSessionGoal({project.Id, id});
      if (project.Id == ActiveId && DraftDirty &&
          !ProjectStore::saveConversation(
              project,
              ResearchRuntime::autosave(activeConversation(),
                                        Runtimes.value(activeSession())),
              error, activeSession().Id))
        unsaved = error;
      for (const auto &chat : projectSideChatIds(project.Id))
        if (!SideChats.value(project.Id + '/' + chat)->flush(error))
          unsaved = error;
    }
    // Its lock goes with it, so nothing here holds the records still.
    releaseProject(index);
    ProjectPrompts.remove(project.Directory);
    ProjectObjectApprovals.remove(project.Directory);
    if (deleteRecords)
      deleted = ProjectStore::deleteState(project.Directory);
    KnownDirectories.removeIf([&](const QString &entry) {
      return listed(entry) || sameDirectory(entry, project.Directory);
    });
    bool saved = false;
    if (project.Id == ActiveId) {
      // The project that followed it opens, or the last one; with none
      // left, none is open.
      ActiveId.clear();
      DraftDirty = false;
      DraftTimer.stop();
      saved = !Projects.isEmpty() &&
              selectProject(Projects[qMin(index, Projects.size() - 1)].Id);
      if (!saved)
        leaveActiveProject();
    } else {
      // Memory shared from the removed project leaves the open one's view.
      readMemoryViews();
      emit objectChanged();
    }
    if (!saved && !saveSettings(error))
      emit operationError(error);
    if (!writeCatalog(error))
      emit operationError(error);
    if (!unsaved.isEmpty())
      emit operationError(unsaved);
  }
  emit workspaceChanged();
  if (!deleted)
    emit operationError(tr("The project was removed from the list, but its "
                           "records could not be deleted: %1")
                            .arg(QDir::toNativeSeparators(state)));
  return true;
}

QString HarnessController::sessionMarkdown(const QString &projectId,
                                           const QString &sessionId,
                                           const QString &sideChatId) {
  // Use the live transcript, including unflushed replies. Exporting a sidebar
  // row must not activate that conversation or change the current draft.
  const SessionKey session{projectId, sessionId};
  const auto conversation = Conversations.constFind(session);
  if (conversation == Conversations.cend() ||
      (!sideChatId.isEmpty() &&
       !SideChatIds.value(session).contains(sideChatId))) {
    emit operationError(tr("This conversation is no longer available."));
    return {};
  }
  const auto *side = sideChatId.isEmpty()
                         ? nullptr
                         : SideChats.value(projectId + '/' + sideChatId);
  const auto entries =
      side ? side->transcript() : conversation->value("messages").toArray();
  if (entries.isEmpty()) {
    emit operationError(tr("There are no messages to export."));
    return {};
  }

  const auto title = side ? side->title() : conversationTitle(*conversation);
  QString markdown = "# " + (title.isEmpty() ? "NeverD Harness" : title) + '\n';
  for (const auto &entry : entries) {
    const auto message = entry.toObject();
    QString author = "NeverD";
    if (message["role"] == "user")
      author = message["goalId"].toString().isEmpty()
                   ? QCoreApplication::translate("ChatTranscript", "You")
                   : QCoreApplication::translate("ChatTranscript", "Goal");
    else if (const int round = message["goalRound"].toInt(); round > 0)
      author = QCoreApplication::translate("ChatTranscript",
                                           "NeverD · Goal round %1")
                   .arg(round);
    if (message["inherited"].toBool())
      author = QCoreApplication::translate("ChatTranscript",
                                           "%1 · Main conversation")
                   .arg(author);
    if (message["edited"].toBool())
      author += " · " + QCoreApplication::translate("ChatTranscript", "Edited");
    markdown += "\n## " + author + " · " + message["createdAt"].toString();
    const auto status = message["status"].toString();
    if (status != "saved" && status != "succeeded")
      markdown += " · " + status;
    if (message["role"] == "assistant" && !message["edited"].toBool()) {
      const auto delivery =
          message["turnUsage"].toObject()["delivery"].toString();
      if ((status == "succeeded" &&
           (delivery == "verified" || delivery == "unverified")) ||
          (status == "interrupted" && delivery == "mismatch"))
        markdown += " · delivery: " + delivery;
    }
    markdown += "\n\n";
    markdown += message["text"].toString();
    markdown += '\n';
  }
  return markdown;
}

bool HarnessController::renameSession(const QString &projectId,
                                      const QString &sessionId,
                                      const QString &sideChatId,
                                      const QString &name) {
  // The picker can name a background session. Never infer the target from
  // the current project, a row number or a possibly duplicated title.
  const SessionKey session{projectId, sessionId};
  if ((WorkbenchClient && (projectId != ActiveId || !sideChatId.isEmpty())) ||
      !Conversations.contains(session) ||
      !SessionIndexes.value(projectId).visible(sessionId) ||
      (!sideChatId.isEmpty() &&
       !SideChatIds.value(session).contains(sideChatId))) {
    emit operationError(tr("This conversation is no longer available."));
    return false;
  }
  const auto title = name.simplified();
  if (title.isEmpty() || title.size() > kManualTitleCharacters ||
      std::any_of(title.cbegin(), title.cend(), [](QChar c) {
        return c.category() == QChar::Other_Control;
      })) {
    emit operationError(tr("Enter a conversation title of up to %1 characters.")
                            .arg(kManualTitleCharacters));
    return false;
  }
  if (!sideChatId.isEmpty())
    return SideChats.value(projectId + '/' + sideChatId)->rename(title);

  auto value = Conversations.value(session);
  value["customTitle"] = title;
  if (!commitConversation(session, value))
    return false;
  emit workspaceChanged();
  return true;
}

bool HarnessController::setSessionPinned(const QString &projectId,
                                         const QString &id, bool pinned) {
  const auto *project = findProject(projectId);
  auto index = SessionIndexes.value(projectId);
  if (!project || (WorkbenchClient && projectId != ActiveId) ||
      !index.visible(id)) {
    emit operationError(tr("This conversation is no longer available."));
    return false;
  }
  if (index.Pinned.contains(id) == pinned)
    return true;
  if (pinned)
    index.Pinned.insert(id);
  else
    index.Pinned.remove(id);
  QString error;
  if (!index.save(*project, error)) {
    emit operationError(error);
    return false;
  }
  SessionIndexes[projectId] = std::move(index);
  emit workspaceChanged();
  return true;
}

bool HarnessController::archiveSession(const QString &projectId,
                                       const QString &id) {
  return changeSession({projectId, id}, SessionAction::Archive);
}

bool HarnessController::restoreSession(const QString &projectId,
                                       const QString &id) {
  return changeSession({projectId, id}, SessionAction::Restore);
}

bool HarnessController::deleteSession(const QString &projectId,
                                      const QString &id) {
  return changeSession({projectId, id}, SessionAction::Delete);
}

bool HarnessController::sessionBusy(const SessionKey &session,
                                    bool includePaused) const {
  const auto *runtime = Runtimes.value(session);
  const auto conversation = Conversations.value(session);
  if ((runtime && (runtime->running() || runtime->hasExperts() ||
                   runtime->reviewPending())) ||
      Goals.value(session).Status == "active" ||
      ((includePaused || !conversation["queuePaused"].toBool()) &&
       !conversation["pendingInputs"].toArray().isEmpty()))
    return true;
  for (const auto &id : SideChatIds.value(session)) {
    const auto *chat = SideChats.value(session.ProjectId + '/' + id);
    if (chat->running() || chat->hasExperts() || chat->reviewPending() ||
        ((includePaused || !chat->queuePaused()) &&
         !chat->pendingInputs().isEmpty()))
      return true;
  }
  return false;
}

bool HarnessController::changeSession(const SessionKey &session,
                                      SessionAction action) {
  const auto *project = findProject(session.ProjectId);
  auto index = SessionIndexes.value(session.ProjectId);
  // A bound chat can archive/restore a row of its own index only. Deletion
  // uses the stricter workbench path with the exact confirmed set of IDs.
  const bool attached = WorkbenchClient || !WorkbenchAttachment.isEmpty();
  if (!project ||
      (attached && (!WorkbenchClient || session.ProjectId != ActiveId ||
                    action == SessionAction::Delete)) ||
      !index.Ids.contains(session.Id))
    return false;
  if (sessionBusy(session)) {
    emit operationError(
        tr("Stop the analysis in this conversation or its side chat first."));
    return false;
  }

  if (action == SessionAction::Restore) {
    if (!index.Archived.remove(session.Id))
      return false;
  } else if (action == SessionAction::Archive) {
    if (index.Archived.contains(session.Id))
      return false;
    index.Archived.insert(session.Id);
  } else {
    index.Archived.remove(session.Id);
    index.Pinned.remove(session.Id);
    index.Ids.removeOne(session.Id);
  }

  return commitSessionIndex(*project, std::move(index),
                            action == SessionAction::Delete
                                ? QStringList{session.Id}
                                : QStringList{});
}

bool HarnessController::commitSessionIndex(const Project &project,
                                           SessionIndex index,
                                           const QStringList &removed) {
  QString error;
  if (!flush(error)) {
    emit operationError(error);
    return false;
  }
  // A project always opens to a live conversation, even if the last one
  // was removed from a different project's settings page.
  QJsonObject blank;
  if (!index.visible(index.Active)) {
    const auto replacement = std::find_if(
        index.Ids.crbegin(), index.Ids.crend(),
        [&](const QString &id) { return !index.Archived.contains(id); });
    if (replacement != index.Ids.crend()) {
      index.Active = *replacement;
    } else {
      index.Active = QUuid::createUuid().toString(QUuid::WithoutBraces);
      index.Ids.append(index.Active);
      if (!ProjectStore::readConversation(project, blank, error,
                                          index.Active)) {
        emit operationError(error);
        return false;
      }
    }
  }

  // Stage all the conversations before a single atomic index write.
  // In particular, a failed clear must not leave half a history.
  QStringList targets;
  for (const auto &id : removed) {
    targets.append(SideChatIds.value({project.Id, id}));
    targets.append(id);
  }
  const bool saved = targets.isEmpty()
                         ? index.save(project, error)
                         : index.saveAfterDeletion(project, targets, error);
  if (!saved) {
    emit operationError(error);
    return false;
  }
  const bool switched =
      ActiveId == project.Id && activeSession().Id != index.Active;
  if (!blank.isEmpty()) {
    const SessionKey created{project.Id, index.Active};
    Conversations.insert(created, blank);
    Goals.insert(created, {});
  }
  if (auto *board = WorkBoards.value(project.Id))
    for (const auto &id : std::as_const(index.Archived))
      board->leave(id);
  if (auto *channel = Channels.value(project.Id))
    for (const auto &id : std::as_const(index.Archived))
      channel->leave(id);
  SessionIndexes[project.Id] = std::move(index);
  if (!targets.isEmpty())
    images::collectUnused(project);
  for (const auto &target : targets)
    forgetSessionModel(project, target);
  for (const auto &id : removed) {
    forgetSessionPrompt(project, id);
    releaseSession({project.Id, id});
  }
  if (switched)
    showSession(project);
  else
    emit workspaceChanged();
  if (!error.isEmpty())
    emit operationError(error);
  return true;
}

bool HarnessController::createSession(const QString &projectId) {
  return createSessionWithHistory(projectId, {}, {});
}

bool HarnessController::createSessionWithHistory(const QString &projectId,
                                                 const QJsonObject &seed,
                                                 const QJsonObject &context,
                                                 QString *detachedId) {
  const auto *project = findProject(projectId);
  // Never accept an externally supplied branch, detached thread or
  // cross-project session from the workbench.
  if (!project ||
      (WorkbenchClient && (projectId != ActiveId || !seed.isEmpty() ||
                           !context.isEmpty() || detachedId)))
    return false;
  return commitNewSession(*project, seed, context, detachedId);
}

bool HarnessController::commitNewSession(const Project &project,
                                         const QJsonObject &seed,
                                         const QJsonObject &context,
                                         QString *detachedId) {
  const auto &projectId = project.Id;
  auto index = SessionIndexes.value(projectId);
  const SessionKey session{projectId,
                           QUuid::createUuid().toString(QUuid::WithoutBraces)};
  index.Ids.append(session.Id);
  if (!detachedId)
    index.Active = session.Id;
  QString error;
  QJsonObject empty;
  if (!ProjectStore::readConversation(project, empty, error, session.Id)) {
    emit operationError(error);
    return false;
  }
  // Publish the new index only after the visible draft and its matching
  // model history are durable. The original conversation is never truncated.
  if (!seed.isEmpty()) {
    for (auto it = seed.begin(); it != seed.end(); ++it)
      empty.insert(it.key(), it.value());
    if (!ProjectStore::writeJson(
            QDir(ProjectStore::sessionDirectory(project, session.Id))
                .filePath("router/context.json"),
            context, error) ||
        !ProjectStore::saveConversation(project, empty, error, session.Id)) {
      emit operationError(error);
      return false;
    }
  }
  Conversations.insert(session, empty);
  Goals.insert(session, {});
  if (detachedId) {
    // A tool may finish in an inactive chat. Publish its sibling without
    // switching the user's project, clearing a draft or starting a turn.
    if (index.save(project, error)) {
      *detachedId = session.Id;
      SessionIndexes[projectId] = std::move(index);
      emit workspaceChanged();
      return true;
    }
    emit operationError(error);
  } else if (activateSession(project, index))
    return true;
  Goals.remove(session);
  Conversations.remove(session);
  return false;
}

bool HarnessController::selectSession(const QString &projectId,
                                      const QString &id) {
  const auto *project = findProject(projectId);
  auto index = SessionIndexes.value(projectId);
  if (!project || !index.visible(id))
    return false;
  if (ActiveId == projectId && index.Active == id) {
    closePreview();
    return true;
  }
  index.Active = id;
  return activateSession(*project, index);
}

bool HarnessController::selectProject(const QString &id) {
  return id == ActiveId || selectSession(id, SessionIndexes.value(id).Active);
}

bool HarnessController::activateSession(const Project &project,
                                        SessionIndex index) {
  QString error;
  if (!flush(error) ||
      (SessionIndexes.value(project.Id).Active != index.Active &&
       !index.save(project, error))) {
    emit operationError(error);
    return false;
  }
  SessionIndexes[project.Id] = std::move(index);
  showSession(project);
  return true;
}

void HarnessController::showSession(const Project &project) {
  const bool changedProject = ActiveId != project.Id;
  ActiveId = project.Id;
  SelectedObjectId.clear();
  Evidence = {};
  closePreview();
  if (changedProject) {
    ExpandedDirectories.clear();
    refreshFiles();
    QString error;
    if (!saveSettings(error))
      emit operationError(error);
  }
  readMemoryViews();
  emit evidenceChanged();
  emit reviewChanged();
  emit sideChatsChanged();
  emit sideChatChanged();
  emit goalChanged();
  emit workspaceChanged();
  emit conversationChanged();
  emit objectChanged();
  emit runChanged();
}

void HarnessController::selectObject(const QString &id) {
  const auto *project = findProject(ActiveId);
  if (!project || (!id.isEmpty() && !findObject(*project, id)))
    return;
  SelectedObjectId = id;
  readMemoryViews();
  emit objectChanged();
}

void HarnessController::addObject(const QString &path) {
  const auto *project = findProject(ActiveId);
  if (!project)
    return;
  const auto session = activeSession();
  fingerprintObject(path, [this, session](const FingerprintResult &result) {
    auto *target = findProject(session.ProjectId);
    QString error;
    if (!target || !ProjectStore::addObject(*target, result, error)) {
      emit operationError(target ? error
                                 : tr("The target project was closed."));
      return;
    }
    if (activeSession() == session)
      selectObject(target->Objects.back().Id);
    objectAdded(*target);
    emit notice(tr("Added %1. Its file fingerprint is saved; analysis has not "
                   "started.")
                    .arg(QFileInfo(result.Path).fileName()));
  });
}

void HarnessController::fingerprintObject(
    const QString &path, std::function<void(FingerprintResult)> ready) {
  auto *watcher = new QFutureWatcher<FingerprintResult>(this);
  ++PendingImports;
  emit busyChanged();
  connect(watcher, &QFutureWatcher<FingerprintResult>::finished, this,
          [this, watcher, ready = std::move(ready)] {
            auto result = watcher->result();
            watcher->deleteLater();
            --PendingImports;
            emit busyChanged();
            ready(std::move(result));
          });
  watcher->setFuture(QtConcurrent::run([path] {
    return ProjectStore::fingerprint(path, /*withDisplayHint=*/true);
  }));
}

void HarnessController::objectAdded(const Project &project) {
  for (const auto &id : projectSideChatIds(project.Id))
    SideChats.value(project.Id + '/' + id)->updateProject(project);
  QString error;
  if (!writeCatalog(error))
    emit operationError(error);
  emit workspaceChanged();
}

namespace {
// Only the application data directory owns grants. A project can carry a copy
// of an interrupted conversation but cannot supply an approval decision.
QString approvalPath(const QString &dataDirectory, const QString &id) {
  return QDir(dataDirectory).filePath("object-approvals/" + id + ".json");
}

QJsonObject fileIdentity(const QString &path) {
  const QFileInfo file(path);
  if (!file.isFile() || file.canonicalFilePath() != path)
    return {};
  // Do not read file contents while waiting for permission.
  return {{"path", path},
          {"size", file.size()},
          {"modified", file.lastModified().toMSecsSinceEpoch()},
          {"changed", file.metadataChangeTime().toMSecsSinceEpoch()}};
}

QJsonObject sourceIdentity(const AnalysisObject *source) {
  if (!source)
    return {};
  return {{"id", source->Id},
          {"path", source->Path},
          {"name", source->Name},
          {"sha256", source->Sha256}};
}
} // namespace

bool HarnessController::ObjectImport::active() const {
  return Host.Loop && (Call ? !plugin::terminal(Call->snapshot().Phase)
                            : Host.Loop->resumingImport());
}

bool HarnessController::ObjectImport::save(const QString &phase,
                                           QString &error) {
  Record["phase"] = phase;
  return RecordPath.isEmpty() ||
         ProjectStore::writeJson(RecordPath, Record, error);
}

void HarnessController::ObjectImport::retireOnCheckpoint() const {
  if (RecordPath.isEmpty())
    return;
  Host.Loop->CloseImport = [path = RecordPath](bool cancelled) {
    if (!cancelled) {
      QFile::remove(path);
      return;
    }
    // A resumed prompt has no live plugin call to cancel. Revoke the grant
    // before acknowledging cancellation, but keep an issued write verifiable.
    QJsonObject record;
    QString error;
    if (ProjectStore::readJson(path, record, error) &&
        (record["phase"] == "waiting" || record["phase"] == "approved")) {
      record["phase"] = "cancelled";
      if (!ProjectStore::writeJson(path, record, error))
        QFile::remove(path);
    }
  };
}

void HarnessController::ObjectImport::fail(const QString &error,
                                           const char *code) const {
  if (Call)
    Call->fail({code, error.toStdString()});
  else
    Host.Loop->finishImportRecovery({}, error);
}

void HarnessController::ObjectImport::decline() const {
  const auto message =
      HarnessController::tr("The user declined to add this analysis object. "
                            "Continue with existing objects.");
  if (Call)
    fail(message, "denied");
  else
    Host.Loop->finishImportRecovery(
        {{"error_code", "denied"}, {"error", message}, {"cancelled", false}});
}

RequestObjectImport
HarnessController::objectImportFor(const SessionKey &session,
                                   const QString &sideChatId) {
  if (!WorkbenchAttachment.isEmpty())
    return {};
  return {
      [this, session, sideChatId](
          ObjectImportHost host, const QString &sourceId, const QString &path,
          const QString &reason, ObjectImportCall call) {
        requestObjectImport(session, sideChatId, std::move(host), sourceId,
                            path, reason, std::move(call));
      },
      [this, session, sideChatId](ObjectImportHost host, const QString &id,
                                  const QString &digest) {
        resumeObjectImport(session, sideChatId, std::move(host), id, digest);
      }};
}

void HarnessController::requestObjectImport(
    const SessionKey &session, const QString &sideChatId, ObjectImportHost host,
    const QString &sourceId, const QString &path, const QString &reason,
    ObjectImportCall call) {
  const auto &projectId = session.ProjectId;
  const auto *project = findProject(projectId);
  const auto *source = project ? findObject(*project, sourceId) : nullptr;
  const auto fail = [&](const QString &message) {
    call->fail({"object_import", message.toStdString()});
  };
  if (!project || (!sourceId.isEmpty() && !source)) {
    fail(tr("The target project or dependency source is no longer available."));
    return;
  }
  if (path.trimmed().isEmpty() || reason.trimmed().isEmpty()) {
    fail(tr("Provide the dependency file path and the reason for adding it."));
    return;
  }
  // A network path reaches another machine as soon as it is resolved, before
  // any approval; the model may only name local files.
  if (isRemotePath(path) || isRemotePath(localPath(path.trimmed()))) {
    fail(tr("Network paths cannot be added as analysis objects. Provide a "
            "local file path."));
    return;
  }
  const auto base =
      source ? QFileInfo(source->Path).absolutePath() : project->Directory;
  const auto inputPath = localPath(path.trimmed());
  const QFileInfo file(QDir(base).absoluteFilePath(inputPath));
  auto canonical = file.canonicalFilePath();
  if (canonical.isEmpty() && !QDir::isAbsolutePath(inputPath) &&
      file.fileName() == inputPath) {
    // PE import names often use different casing than filenames on Unix.
    QString match;
    for (const auto &candidate : QDir(base).entryInfoList(QDir::Files))
      if (candidate.fileName().compare(inputPath, Qt::CaseInsensitive) == 0) {
        if (!match.isEmpty()) {
          fail(tr(
              "Several dependencies match this name. Specify the full path."));
          return;
        }
        match = candidate.canonicalFilePath();
      }
    canonical = match;
  }
  if (canonical.isEmpty() || !QFileInfo(canonical).isFile()) {
    fail(tr("Dependency file not found: %1. Provide the full path of an "
            "existing file.")
             .arg(QDir::toNativeSeparators(file.absoluteFilePath())));
    return;
  }
  const auto state =
      QFileInfo(ProjectStore::stateDirectory(*project)).canonicalFilePath();
  const auto relative = QDir(state).relativeFilePath(canonical);
  if (!state.isEmpty() && !QDir::isAbsolutePath(relative) && relative != ".." &&
      !relative.startsWith("../")) {
    fail(tr("Harness project state files cannot be analysis objects."));
    return;
  }

  ObjectImport request{QUuid::createUuid().toString(QUuid::WithoutBraces),
                       projectId,
                       session.Id,
                       sideChatId,
                       source ? source->Name : QString{},
                       canonical,
                       reason.trimmed(),
                       call,
                       std::move(host),
                       {},
                       {}};
  for (const auto &entry : project->Objects)
    if (QFileInfo(entry.Path) == QFileInfo(canonical)) {
      finishObjectImport(request, entry, "already_registered");
      return;
    }
  const auto mode = effectiveObjectApproval(*project);
  if (mode == "deny") {
    request.decline();
    return;
  }
  const bool automatic = mode == "allow";
  if (!automatic && !InteractiveObjectApprovals) {
    fail(tr("This session cannot show approval requests. Submit the request in "
            "the desktop Harness, or register the object manually first."));
    return;
  }
  const auto fileInfo = fileIdentity(canonical);
  if (fileInfo.isEmpty()) {
    fail(tr("The requested file changed."));
    return;
  }
  request.Record = {
      {"version", 1},
      {"id", request.Id},
      {"project", projectId},
      {"directory", QFileInfo(project->Directory).canonicalFilePath()},
      {"session", session.Id},
      {"sideChat", sideChatId},
      {"scope", request.Host.Scope},
      {"source", sourceIdentity(source)},
      {"file", fileInfo},
      {"reason", request.Reason},
      {"automatic", automatic}};
  QString error;
  const auto save = [&](const QString &digest, QString &issue) {
    request.RecordPath = approvalPath(DataDirectory, request.Id);
    request.Record["checkpoint"] = digest;
    return request.save(automatic ? "approved" : "waiting", issue);
  };
  if (!request.Host.Loop->prepareImport(request.Id, save, error)) {
    if (!request.RecordPath.isEmpty())
      QFile::remove(request.RecordPath);
    fail(error);
    return;
  }
  request.retireOnCheckpoint();
  if (automatic)
    importRequestedObject(std::move(request));
  else
    queueObjectApproval(std::move(request));
}

void HarnessController::resumeObjectImport(const SessionKey &session,
                                           const QString &sideChatId,
                                           ObjectImportHost host,
                                           const QString &id,
                                           const QString &digest) {
  const auto path = approvalPath(DataDirectory, id);
  QJsonObject record;
  QString error;
  const auto *project = findProject(session.ProjectId);
  if (!project || !ProjectStore::readJson(path, record, error) ||
      record["version"].toInt() != 1 || record["id"] != id ||
      record["checkpoint"] != digest ||
      record["project"] != session.ProjectId ||
      record["directory"] !=
          QFileInfo(project->Directory).canonicalFilePath() ||
      record["session"] != session.Id || record["sideChat"] != sideChatId ||
      record["scope"] != host.Scope || !record["automatic"].isBool()) {
    host.Loop->finishImportRecovery(
        {}, tr("Missing or mismatched workspace object approval. "
               "Check the original conversation, project and scope."));
    return;
  }
  const auto phase = record["phase"].toString();
  const auto sourceInfo = record["source"].toObject();
  const auto *source = findObject(*project, sourceInfo["id"].toString());
  const auto file = record["file"].toObject();
  ObjectImport request{id,
                       session.ProjectId,
                       session.Id,
                       sideChatId,
                       sourceInfo["name"].toString(),
                       file["path"].toString(),
                       record["reason"].toString(),
                       {},
                       std::move(host),
                       path,
                       record};
  request.retireOnCheckpoint();
  if (phase == "denied") {
    request.decline();
    return;
  }
  if (phase == "cancelled") {
    request.Host.Loop->finishImportRecovery(
        {{"error_code", "cancelled"},
         {"error", tr("Analysis object request cancelled.")},
         {"cancelled", true}});
    return;
  }
  if (sourceInfo != sourceIdentity(source) || file.isEmpty() ||
      file != fileIdentity(request.Path) || request.Reason.isEmpty()) {
    request.fail(
        tr("The object or its source changed since the approval request."));
    return;
  }
  if (phase == "waiting") {
    // Never upgrade a pending prompt when the global default has changed.
    if (!InteractiveObjectApprovals || record["automatic"].toBool()) {
      request.fail(
          tr("Continue in a workspace that can show the pending approval."));
      return;
    }
    queueObjectApproval(std::move(request));
  } else if (phase == "approved" || phase == "executing") {
    importRequestedObject(std::move(request));
  } else {
    request.fail(tr("Unknown object approval state."));
  }
}

void HarnessController::queueObjectApproval(ObjectImport request) {
  const auto id = request.Id;
  const auto remove = [guard = QPointer<HarnessController>(this), id] {
    if (guard && guard->ObjectApprovals.removeIf(
                     [&](const auto &request) { return request.Id == id; }))
      emit guard->analysisObjectApprovalsChanged();
  };
  const auto call = request.Call;
  auto *loop = request.Host.Loop.data();
  ObjectApprovals.append(std::move(request));
  if (call)
    call->onCancel([remove, call] {
      remove();
      call->fail(
          {"cancelled", tr("Analysis object request cancelled.").toStdString()},
          true);
    });
  else
    connect(loop, &HarnessLoop::finished, this, remove);
  emit analysisObjectApprovalsChanged();
}

QVariantList HarnessController::analysisObjectApprovals() const {
  QVariantList result;
  for (const auto &request : ObjectApprovals) {
    const auto *project = findProject(request.ProjectId);
    result.append(QVariantMap{
        {"id", request.Id},
        {"projectId", request.ProjectId},
        {"sessionId", request.SessionId},
        {"sideChatId", request.SideChatId},
        {"project", project ? project->Name : request.ProjectId},
        {"projectPath",
         project ? QDir::toNativeSeparators(project->Directory) : QString{}},
        {"source", request.SourceName},
        {"path", QDir::toNativeSeparators(request.Path)},
        {"reason", request.Reason}});
  }
  return result;
}

// Keep permissions in the local workspace, never in a project that can
// be copied or shared. Neither a new project at an old path nor a copy
// of an existing project inherits its grant.
QString
HarnessController::projectObjectApprovalMode(const Project &project) const {
  const auto entry = ProjectObjectApprovals[project.Directory].toObject();
  return entry["projectId"].toString() == project.Id
             ? entry["mode"].toString()
             : QStringLiteral("inherit");
}

QString
HarnessController::effectiveObjectApproval(const Project &project) const {
  const auto mode = projectObjectApprovalMode(project);
  // A desktop choice must not opt a non-interactive client into new imports.
  if (mode == "inherit" || (mode == "allow" && !InteractiveObjectApprovals))
    return AutoAddAnalysisObjects ? QStringLiteral("allow")
                                  : QStringLiteral("ask");
  return mode;
}

void HarnessController::setObjectApproval(const Project &project,
                                          const QString &mode) {
  if (mode == "inherit")
    ProjectObjectApprovals.remove(project.Directory);
  else
    ProjectObjectApprovals[project.Directory] =
        QJsonObject{{"projectId", project.Id}, {"mode", mode}};
}

bool HarnessController::resolveAnalysisObjectApproval(const QString &id,
                                                      bool allow) {
  return decideObjectApproval(id, allow, false);
}

bool HarnessController::rememberAnalysisObjectApproval(const QString &id,
                                                       bool allow) {
  return decideObjectApproval(id, allow, true);
}

bool HarnessController::decideObjectApproval(const QString &id, bool allow,
                                             bool remember) {
  for (qsizetype i = 0; i < ObjectApprovals.size(); ++i) {
    if (ObjectApprovals[i].Id != id)
      continue;
    auto request = ObjectApprovals[i];
    if (!request.active())
      return false;
    QString issue;
    // The request may belong to a side chat or a background project.
    // Never transfer a remembered grant to the currently selected project.
    const auto *project = findProject(request.ProjectId);
    if (remember) {
      if (!InteractiveObjectApprovals || !project ||
          request.Record["directory"] !=
              QFileInfo(project->Directory).canonicalFilePath()) {
        emit operationError(tr("Target project is no longer open."));
        return false;
      }
      if (allow &&
          fileIdentity(request.Path) != request.Record["file"].toObject()) {
        emit operationError(
            tr("The approved file changed. Request the current path again."));
        return false;
      }
    }
    if (!request.save(allow ? "approved" : "denied", issue)) {
      emit operationError(issue);
      return false;
    }
    ObjectApprovals.removeAt(i);
    // The recorded one-time decision is authoritative on recovery. Only
    // after it is durable can this affect future requests.
    if (remember) {
      const auto previous = ProjectObjectApprovals;
      setObjectApproval(*project, allow ? "allow" : "deny");
      if (!saveSettings(issue)) {
        ProjectObjectApprovals = previous;
        emit operationError(tr("This decision applies only once. Could not "
                               "save the project preference: %1")
                                .arg(issue));
      } else {
        emit workspaceChanged();
      }
    }
    emit analysisObjectApprovalsChanged();
    if (!request.active())
      return true;
    if (allow)
      importRequestedObject(std::move(request));
    else
      request.decline();
    return true;
  }
  return false;
}

void HarnessController::importRequestedObject(ObjectImport request) {
  const auto path = request.Path;
  if (request.Call)
    request.Call->onCancel([call = request.Call] {
      call->fail(
          {"cancelled", tr("Analysis object request cancelled.").toStdString()},
          true);
    });
  if (!request.active())
    return;
  const auto valid = [this](const ObjectImport &request) {
    const auto *project = findProject(request.ProjectId);
    if (request.Record["automatic"].toBool() &&
        (!project || effectiveObjectApproval(*project) != "allow")) {
      request.fail(
          tr("Automatic object addition was disabled. Request approval "
             "before trying again."),
          "approval_required");
      return false;
    }
    if (fileIdentity(request.Path) != request.Record["file"].toObject()) {
      request.fail(
          tr("The approved file changed. Request the current path again."));
      return false;
    }
    return true;
  };
  if (!valid(request))
    return;
  fingerprintObject(path, [this, request = std::move(request),
                           valid](const FingerprintResult &result) mutable {
    if (!request.active() || !valid(request))
      return;
    auto *target = findProject(request.ProjectId);
    if (!target || !result.Error.isEmpty()) {
      request.fail(target ? result.Error
                          : tr("Target project is no longer open."));
      return;
    }
    const auto decision =
        request.Record["automatic"].toBool() ? "automatic" : "approved";
    if (request.Record["phase"] == "executing") {
      // An issued write is never replayed. Only the exact object allocated
      // for this call, still backed by the same bytes, proves success.
      const auto *object =
          findObject(*target, request.Record["objectId"].toString());
      if (!object || object->Path != request.Path ||
          object->Sha256 != request.Record["sha256"] ||
          object->Sha256 != result.Sha256) {
        request.fail(tr("Cannot confirm the interrupted registration. Inspect "
                        "the project before continuing."));
        return;
      }
      finishObjectImport(request, *object, decision);
      return;
    }
    for (const auto &entry : target->Objects)
      if (QFileInfo(entry.Path) == QFileInfo(request.Path)) {
        finishObjectImport(request, entry, "already_registered");
        return;
      }
    const auto beforeWrite = [&](const AnalysisObject &object, QString &error) {
      request.Record["objectId"] = object.Id;
      request.Record["sha256"] = object.Sha256;
      return request.save("executing", error);
    };
    QString error;
    if (!ProjectStore::addObject(*target, result, error, beforeWrite)) {
      request.fail(error);
      return;
    }
    const auto added = target->Objects.back();
    objectAdded(*target);
    emit notice(tr("Harness added the analysis object %1.").arg(added.Name));
    finishObjectImport(request, added, decision);
  });
}

void HarnessController::finishObjectImport(const ObjectImport &request,
                                           const AnalysisObject &object,
                                           const char *decision) {
  request.Host.Imported(object);
  const QJsonObject result{{"objectId", object.Id},
                           {"name", object.Name},
                           {"sha256", object.Sha256},
                           {"decision", decision}};
  if (request.Call)
    NphTools::succeed(request.Call, result);
  else
    request.Host.Loop->finishImportRecovery(result);
}

void HarnessController::relocateObject(const QString &projectId,
                                       const QString &objectId,
                                       const QString &path) {
  const auto *project = findProject(projectId);
  if (!project || !findObject(*project, objectId))
    return;
  if (WritingProjects.contains(projectId) || projectHasAnalysis(projectId)) {
    emit operationError(tr(
        "Finish or stop this project's analysis before relocating the file."));
    return;
  }
  auto *watcher = new QFutureWatcher<FingerprintResult>(this);
  ++PendingImports;
  emit busyChanged();
  connect(
      watcher, &QFutureWatcher<FingerprintResult>::finished, this,
      [this, watcher, projectId, objectId] {
        const auto result = watcher->result();
        watcher->deleteLater();
        --PendingImports;
        emit busyChanged();
        auto *target = findProject(projectId);
        if (!target)
          return;
        if (WritingProjects.contains(projectId) ||
            projectHasAnalysis(projectId)) {
          emit operationError(tr("The project started an analysis, so the "
                                 "file binding was not changed. Stop it and "
                                 "try again."));
          return;
        }
        const auto *bound = findObject(*target, objectId);
        if (!bound)
          return;
        const auto previous = bound->Path;
        QString error;
        if (!ProjectStore::relocateObject(*target, objectId, result, error)) {
          emit operationError(error);
          return;
        }
        // The asserted function modes and the user's names live in the
        // NeverD project beside the file, which a move may leave behind.
        QStringList carried;
        QString carryError;
        if (!ProjectStore::carryNeverDProject(previous, result.Path, carried,
                                              carryError))
          emit operationError(
              tr("The file was relocated, but its NeverD project files "
                 "stayed beside the old location: %1")
                  .arg(carryError));
        for (const auto &id : SessionIndexes.value(projectId).Ids)
          if (auto *runtime = Runtimes.value({projectId, id}))
            runtime->retireEngines();
        for (const auto &chatId : projectSideChatIds(projectId)) {
          auto *chat = SideChats.value(projectId + '/' + chatId);
          chat->retireEngines();
          chat->updateProject(*target);
        }
        for (const auto &key : Inspectors.keys())
          if (key.startsWith(projectId + '/'))
            delete Inspectors.take(key);
        if (!writeCatalog(error))
          emit operationError(error);
        emit workspaceChanged();
        emit objectChanged();
        emit notice(carried.isEmpty()
                        ? tr("File relocated. The object's memory and "
                             "conversations are kept.")
                        : tr("File relocated. The object's memory, "
                             "conversations and NeverD project files are "
                             "kept."));
      });
  watcher->setFuture(QtConcurrent::run([path] {
    return ProjectStore::fingerprint(path, /*withDisplayHint=*/true);
  }));
}

bool HarnessController::swapDraft(bool side, int cursor) {
  if (side) {
    auto *chat = sideChat();
    QString error;
    if (chat && chat->swapDraft(cursor, error))
      return true;
    if (!error.isEmpty())
      emit operationError(error);
    return false;
  }
  if (ActiveId.isEmpty())
    return false;
  auto value = activeConversation();
  return exchangeDraft(value, cursor) &&
         commitConversation(activeSession(), value);
}

void HarnessController::setDraft(const QString &text) {
  if (ActiveId.isEmpty() || draft() == text)
    return;
  Conversations[activeSession()]["draft"] = text;
  if (text.isEmpty())
    Conversations[activeSession()].remove("recoveryDraft");
  DraftDirty = true;
  DraftTimer.start();
}

bool HarnessController::saveRequest(const QString &objectId) {
  const auto *project = findProject(ActiveId);
  const auto context = activeConversation()["context"].toArray();
  const bool withImages = !images::references(context).isEmpty();
  if (!project || (draft().trimmed().isEmpty() && !withImages) ||
      (!objectId.isEmpty() && !findObject(*project, objectId)))
    return false;
  auto next = activeConversation();
  auto messages = next.value("messages").toArray();
  if (withImages) {
    messages.append(
        ConversationInput::capture(draft(), objectId, context).message());
    next["context"] = QJsonArray{};
  } else
    messages.append(QJsonObject{
        {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
        {"role", "user"},
        {"text", draft().trimmed()},
        {"objectId", objectId},
        {"createdAt",
         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"status", "saved"}});
  next["messages"] = messages;
  next["draft"] = "";
  next.remove("recoveryDraft");
  if (!commitConversation(activeSession(), next))
    return false;
  emit notice(tr("Request saved."));
  return true;
}

void HarnessController::collectFiles(const QString &path, int depth) {
  const auto entries = QDir(path).entryInfoList(
      QDir::AllEntries | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name);
  for (const auto &entry : entries) {
    if (isHarnessStatePath(entry.fileName()))
      continue;
    const bool directory = entry.isDir() && !entry.isSymLink();
    const QString absolute = entry.absoluteFilePath();
    Files.append(
        QVariantMap{{"name", entry.fileName()},
                    {"path", absolute},
                    {"directory", directory},
                    {"depth", depth},
                    {"expanded", ExpandedDirectories.contains(absolute)}});
    if (directory && ExpandedDirectories.contains(absolute))
      collectFiles(absolute, depth + 1);
  }
}

void HarnessController::refreshFiles() {
  Files.clear();
  if (const auto *project = findProject(ActiveId))
    collectFiles(project->Directory, 0);
  emit filesChanged();
}

void HarnessController::toggleDirectory(const QString &path) {
  if (ExpandedDirectories.contains(path))
    ExpandedDirectories.remove(path);
  else
    ExpandedDirectories.insert(path);
  refreshFiles();
}

void HarnessController::openTextLink(const QString &link) {
  const QUrl url(link);
  if (url.scheme() == "nd-evidence") {
    openEvidence(url.host());
    return;
  }
  if (url.scheme() == "https" || url.scheme() == "http") {
    emit desktopUrlRequested(url.toString(), tr("Could not open the link."));
    return;
  }
  const auto *project = findProject(ActiveId);
  if (!project)
    return;
  if (!url.isLocalFile() && !url.isRelative() &&
      !(link.size() > 2 && link[1] == ':' && link[0].isLetter())) {
    emit operationError(
        tr("This type of link cannot be opened from the conversation."));
    return;
  }
  const auto target = projectFileLink(project->Directory, link);
  if (target.isEmpty()) {
    emit operationError(tr("File links must point to an existing text file in "
                           "the current project."));
    return;
  }
  previewFile(target);
}
void HarnessController::previewFile(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    emit operationError(tr("Cannot open the file: %1").arg(file.errorString()));
    return;
  }
  if (file.size() > kMaxPreviewBytes) {
    emit operationError(tr("This version previews text files up to %1 KiB.")
                            .arg(kMaxPreviewBytes / 1024));
    return;
  }
  const QByteArray bytes = file.readAll();
  QStringDecoder decoder(QStringDecoder::Utf8);
  const QString text = decoder(bytes);
  if (bytes.contains('\0') || decoder.hasError()) {
    emit operationError(tr("This file is not UTF-8 text. Open it in a "
                           "suitable application."));
    return;
  }
  PreviewTitle = QFileInfo(path).fileName();
  PreviewPath = QFileInfo(path).absoluteFilePath();
  PreviewText = text;
  emit previewChanged();
}

void HarnessController::closePreview() {
  PreviewTitle.clear();
  PreviewPath.clear();
  PreviewText.clear();
  emit previewChanged();
}

void HarnessController::showProjectFolder() {
  const auto *project = findProject(ActiveId);
  if (project)
    emit desktopUrlRequested(QUrl::fromLocalFile(project->Directory).toString(),
                             tr("Could not open the project folder."));
}

QString HarnessController::toolAccess() const {
  return accessModes().key(Access);
}

ProjectWork *HarnessController::sharedWork(const SessionKey &session) const {
  auto *board = WorkBoards.value(session.ProjectId);
  return board && board->joined(session.Id) ? board : nullptr;
}

bool HarnessController::collaboration(const QString &projectId,
                                      const QString &sessionId,
                                      const QVariantMap &request) {
  const auto *project = findProject(projectId);
  if (!project || WorkbenchClient || !WorkbenchAttachment.isEmpty() ||
      Access != ToolAccess::Full || !WorkBoards.contains(projectId) ||
      SessionKey{projectId, sessionId} != activeSession() ||
      !SessionIndexes.value(projectId).visible(sessionId))
    return false;
  const auto action = request.value("action").toString();
  auto *channel = Channels.value(projectId);
  if (action == "connect" && !channel) {
    channel = new Collaboration(this);
    if (!channel->start(request, DataDirectory,
                        project->Directory + QChar::Null + projectId)) {
      delete channel;
      return false;
    }
    Channels.insert(projectId, channel);
    connect(this, &HarnessController::credentialChanged, channel,
            &Collaboration::stopAgent);
    connect(this, &HarnessController::modelSettingsSaved, channel,
            &Collaboration::stopAgent);
    connect(channel, &Collaboration::changed, this,
            &HarnessController::workspaceChanged);
  } else if (!channel || !channel->matches(request)) {
    return false;
  } else if (action == "disconnect") {
    delete Channels.take(projectId);
  } else if (action == "agentEnable") {
    const auto session = activeSession();
    if (sessionBusy(session, true) || credentialBusy())
      return false;
    const auto profile = effectiveModel(session);
    QString key, error;
    if (!profile.validate(error) || !profile.carriesKeysSafely() ||
        !readModelKey(key, error))
      return false;
    auto *runtime = ensureRuntime(session);
    if (!runtime->openConversation(*project, sessionId, error)) {
      emit operationError(error);
      return false;
    }
    return channel->enableAgent(request, sessionId, profile, key,
                                runtime->sessionUsage());
  } else if (action == "agentStop" || action == "agentStart") {
    auto *agent = channel->agentFor(sessionId);
    return agent && agent->apply(request);
  } else {
    return channel->apply(request);
  }
  emit workspaceChanged();
  return true;
}

bool HarnessController::updateCoordination(const QString &projectId,
                                           const QString &sessionId,
                                           const QString &mode,
                                           const QString &topic) {
  const SessionKey target{projectId, sessionId};
  auto *board = WorkBoards.value(projectId);
  if (!board || WorkbenchClient || !WorkbenchAttachment.isEmpty() ||
      Access != ToolAccess::Full || target != activeSession() ||
      !SessionIndexes.value(projectId).visible(sessionId) ||
      sessionBusy(target, true))
    return false;
  return board->configure(sessionId, mode, topic);
}

bool HarnessController::previewPeerReport(const QString &projectId,
                                          const QString &sessionId,
                                          const QString &peer,
                                          const QString &report) {
  const auto *project = findProject(projectId);
  const SessionKey target{projectId, sessionId};
  const auto *work = sharedWork(target);
  if (!project || !work || target != activeSession())
    return false;
  const auto path =
      work->verifiedReport(sessionId, peer, report, project->Directory);
  if (path.isEmpty())
    return false;
  const auto file = QDir(project->Directory).absoluteFilePath(path);
  previewFile(file);
  return PreviewPath == file;
}

bool HarnessController::updateToolAccess(const QString &mode) {
  const auto next = accessModes().constFind(mode);
  if (next == accessModes().cend() || !WorkbenchAttachment.isEmpty())
    return false;
  if (*next == Access)
    return true;
  // A request queued under a lower ceiling must not inherit a later grant.
  // Check every project, not just the conversation visible in this client.
  for (auto it = Conversations.keyBegin(); it != Conversations.keyEnd(); ++it) {
    if (sessionBusy(*it, true)) {
      emit operationError(tr("Finish active requests and clear queued messages "
                             "before changing tool access."));
      return false;
    }
  }
  const auto previous = std::exchange(Access, *next);
  QString error;
  if (!saveSettings(error)) {
    Access = previous;
    emit operationError(error);
    return false;
  }
  qDeleteAll(Channels);
  Channels.clear();
  for (auto *board : std::as_const(WorkBoards))
    board->clear();
  emit workspaceChanged();
  for (auto *runtime : std::as_const(Runtimes))
    runtime->clearExpertChecks();
  for (auto *chat : std::as_const(SideChats))
    chat->chatRuntime()->clearExpertChecks();
  emit runChanged();
  emit settingsChanged();
  return true;
}

bool HarnessController::updateSettings(bool sharing, bool lightTheme,
                                       const QString &guiPath) {
  return updateWorkspaceSettings(sharing, lightTheme, guiPath,
                                 AutoAddAnalysisObjects);
}

bool HarnessController::updateWorkspaceSettings(bool sharing, bool lightTheme,
                                                const QString &guiPath,
                                                bool autoAddObjects) {
  return updateProjectWorkspaceSettings(sharing, lightTheme, guiPath,
                                        autoAddObjects, {}, {});
}

bool HarnessController::updateProjectWorkspaceSettings(
    bool sharing, bool lightTheme, const QString &guiPath, bool autoAddObjects,
    const QString &projectId, const QString &mode) {
  // The settings sheet stages the global and project controls together.
  // Write them atomically, and reject stale forms before changing either.
  const auto previous = ProjectObjectApprovals;
  if (!projectId.isEmpty() || !mode.isEmpty()) {
    const auto *project = findProject(projectId);
    if (!InteractiveObjectApprovals || !project || projectId != ActiveId ||
        (mode != "inherit" && !explicitObjectApproval(mode))) {
      emit operationError(tr("Invalid setting for adding analysis objects."));
      return false;
    }
    setObjectApproval(*project, mode);
  }
  const bool oldSharing = Sharing;
  const bool oldLight = LightTheme;
  const bool oldAutoAdd = AutoAddAnalysisObjects;
  const QString oldPath = GuiPath;
  Sharing = sharing;
  LightTheme = lightTheme;
  AutoAddAnalysisObjects = autoAddObjects;
  GuiPath = guiPath.trimmed();
  QString error;
  if (!saveSettings(error)) {
    Sharing = oldSharing;
    LightTheme = oldLight;
    AutoAddAnalysisObjects = oldAutoAdd;
    ProjectObjectApprovals = previous;
    GuiPath = oldPath;
    emit operationError(error);
    return false;
  }
  if (!writeCatalog(error))
    emit operationError(error);
  readMemoryViews();
  emit settingsChanged();
  if (previous != ProjectObjectApprovals)
    emit workspaceChanged();
  emit objectChanged();
  return true;
}

void HarnessController::openInGui(const QString &objectId) {
  const auto *project = findProject(ActiveId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!object)
    return;
  const QString program = findDesktopExecutable(GuiPath);
  if (program.isEmpty()) {
    emit operationError(tr("The NeverD workbench was not found. Choose its "
                           "executable in application settings."));
    return;
  }
  if (!QFileInfo(object->Path).isFile()) {
    emit operationError(
        tr("The original file was moved or no longer exists: %1")
            .arg(object->Path));
    return;
  }
  QProcess process;
  process.setProgram(program);
  process.setArguments({"--", object->Path});
  process.setWorkingDirectory(QFileInfo(program).absolutePath());
  if (!process.startDetached())
    emit operationError(tr("Could not start the NeverD workbench: %1")
                            .arg(process.errorString()));
  else
    emit notice(tr("Started the NeverD workbench for %1.").arg(object->Name));
}

void HarnessController::readMemoryViews() {
  Memory.clear();
  SharedMemory.clear();
  ProjectMemory.clear();
  const auto *project = findProject(ActiveId);
  const auto *object =
      project ? findObject(*project, SelectedObjectId) : nullptr;
  if (!project)
    return;
  QString error;
  QJsonArray records;
  if (!MemoryStore::read(*project, {}, records, error, true)) {
    emit operationError(error);
    return;
  }
  ProjectMemory = records.toVariantList();
  if (!object)
    return;
  // Read source projects, never trust a cached index as the memory contents.
  QJsonArray shared;
  if (Sharing) {
    for (const auto &other : Projects) {
      if (other.Id == project->Id)
        continue;
      for (const auto &candidate : other.Objects) {
        if (candidate.Sha256 != object->Sha256)
          continue;
        QJsonArray notes;
        if (!MemoryStore::read(other, candidate.Id, notes, error)) {
          emit operationError(error);
          continue;
        }
        for (const auto &entry : std::as_const(notes)) {
          auto view = entry.toObject();
          view["sourceProject"] = other.Name;
          view["sha256"] = candidate.Sha256;
          shared.append(view);
        }
      }
    }
  }
  if (!MemoryStore::read(*project, object->Id, records, error, true, &shared)) {
    emit operationError(error);
    return;
  }
  Memory = records.toVariantList();
  SharedMemory = shared.toVariantList();
}

void HarnessController::refreshMemory() {
  readMemoryViews();
  emit objectChanged();
}

bool HarnessController::addMemory(const QString &objectId,
                                  const QString &text) {
  const auto *project = findProject(ActiveId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!project || (!objectId.isEmpty() && !object))
    return false;
  QString error;
  if (!MemoryStore::append(*project, objectId, text, error)) {
    emit operationError(error);
    return false;
  }
  refreshMemory();
  emit notice(tr("Memory saved to the current project."));
  return true;
}

bool HarnessController::transferMemory(const QString &projectId,
                                       const QString &objectId,
                                       const QString &path, bool importing) {
  const auto *project = findProject(projectId);
  const auto *object = project ? findObject(*project, objectId) : nullptr;
  if (!object)
    return false;
  QString error;
  const bool success =
      importing ? ProjectStore::importMemory(*project, *object, path, error)
                : ProjectStore::exportMemory(*project, *object, path, error);
  if (!success) {
    emit operationError(error);
    return false;
  }
  refreshMemory();
  emit notice(importing ? tr("Memory imported. Duplicate records were merged.")
                        : tr("Memory exported."));
  return true;
}
} // namespace neverd::harness
