#include "Session.h"

#include "../ResourceLimits.h"
#include "BytecodeReader.h"
#include "DiagnosticText.h"
#include "PluginServices.h"
#include "ProjectDatabase.h"
#include "ProjectFileWatcher.h"
#include "SettingsKeys.h"

#include "neverd/sigs/SignatureInstall.h"
#include "neverd/support/FilePath.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <filesystem>

namespace neverd::gui {
namespace {
constexpr char StringEncodingsKey[] = "strings/encodings";
constexpr char StringPreferredKey[] = "strings/preferred";
constexpr char StringMinLengthKey[] = "strings/minLength";
/// The project's record of the user's answers about its debug information:
/// the PDB, DWARF or MAP file to load, or {"mode":"none"} for one declined,
/// and {"mode":"none"} for a declined symbol table.
constexpr char PdbInputState[] = "pdb-input.json";
constexpr char DwarfInputState[] = "dwarf-input.json";
constexpr char MapInputState[] = "map-input.json";
constexpr char SymbolsInputState[] = "symbols-input.json";

/// Keep \p options' answers about debug information with the project.
void insertChoices(QHash<QString, QByteArray> &state,
                   const LoadOptions &options) {
  if (!options.pdb.isEmpty())
    state.insert(QLatin1String(PdbInputState),
                 QJsonDocument(options.pdb).toJson(QJsonDocument::Compact));
  if (!options.dwarf.isEmpty())
    state.insert(QLatin1String(DwarfInputState),
                 QJsonDocument(options.dwarf).toJson(QJsonDocument::Compact));
  if (!options.map.isEmpty())
    state.insert(QLatin1String(MapInputState),
                 QJsonDocument(options.map).toJson(QJsonDocument::Compact));
  if (!options.symbols.isEmpty())
    state.insert(QLatin1String(SymbolsInputState),
                 QJsonDocument(options.symbols).toJson(QJsonDocument::Compact));
}

/// A debug file choice's key in the project's debug files and in a
/// database's workbench state.
struct DebugChoice {
  const char *Key, *State;
};
constexpr DebugChoice DebugChoices[] = {{"pdb", PdbInputState},
                                        {"dwarf", DwarfInputState},
                                        {"map", MapInputState},
                                        {"symbols", SymbolsInputState}};

/// \p choice with a path inside \p folder relative to it, so the project's
/// debug files name a file the project keeps wherever it is checked out.
QJsonObject withRelativePath(QJsonObject choice, const QDir &folder) {
  const QString path = choice.value(QStringLiteral("path")).toString();
  if (path.isEmpty() || QDir::isRelativePath(path))
    return choice;
  const QString relative = folder.relativeFilePath(path);
  if (QDir::isRelativePath(relative) &&
      !relative.startsWith(QLatin1String("..")))
    choice.insert(QStringLiteral("path"), relative);
  return choice;
}

QJsonObject withAbsolutePath(QJsonObject choice, const QDir &folder) {
  const QString path = choice.value(QStringLiteral("path")).toString();
  if (!path.isEmpty() && QDir::isRelativePath(path))
    choice.insert(QStringLiteral("path"),
                  QDir::cleanPath(folder.absoluteFilePath(path)));
  return choice;
}

/// Read the project's own files beside \p input over what a database
/// recorded: the bookmarks and debug files shared with the project, and the
/// user's place, desktop and call path in it.
void overlayProjectFiles(const QString &input,
                         QHash<QString, QByteArray> &state) {
  const auto compact = [](const QJsonDocument &document) {
    return document.toJson(QJsonDocument::Compact);
  };
  if (const auto bookmarks = ProjectDatabase::readProjectFile(
          input, ProjectDatabase::BookmarksSuffix);
      bookmarks && bookmarks->isArray())
    state.insert(QLatin1String(ProjectDatabase::BookmarksState),
                 compact(QJsonDocument(
                     ProjectDatabase::bookmarkRows(bookmarks->array()))));
  if (const auto debug = ProjectDatabase::readProjectFile(
          input, ProjectDatabase::DebugFilesSuffix);
      debug && debug->isObject()) {
    const QDir folder = QFileInfo(input).dir();
    for (const auto &choice : DebugChoices)
      if (const auto value =
              debug->object().value(QLatin1String(choice.Key)).toObject();
          !value.isEmpty())
        state.insert(QLatin1String(choice.State),
                     compact(QJsonDocument(withAbsolutePath(value, folder))));
  }
  if (const auto workbench = ProjectDatabase::readProjectFile(
          input, ProjectDatabase::WorkbenchSuffix);
      workbench && workbench->isObject())
    for (const char *key :
         {ProjectDatabase::LocationState, ProjectDatabase::DesktopState,
          ProjectDatabase::PathfinderState}) {
      const auto value = workbench->object().value(QLatin1String(key));
      if (value.isObject())
        state.insert(QLatin1String(key),
                     compact(QJsonDocument(value.toObject())));
      else if (value.isArray())
        state.insert(QLatin1String(key),
                     compact(QJsonDocument(value.toArray())));
    }
}

bool isEdit(const QString &operation) {
  static const QSet<QString> edits{QStringLiteral("annotation_set"),
                                   QStringLiteral("rename"),
                                   QStringLiteral("code_edit"),
                                   QStringLiteral("function_create"),
                                   QStringLiteral("function_delete"),
                                   QStringLiteral("function_edit"),
                                   QStringLiteral("item_define"),
                                   QStringLiteral("patch_apply"),
                                   QStringLiteral("patch_revert"),
                                   QStringLiteral("operand_format"),
                                   QStringLiteral("local_types_declare"),
                                   QStringLiteral("local_types_forget"),
                                   QStringLiteral("type_libraries_set"),
                                   QStringLiteral("undo"),
                                   QStringLiteral("redo"),
                                   QStringLiteral("save"),
                                   QStringLiteral("analysis_section_add"),
                                   QStringLiteral("analysis_section_remove")};
  return edits.contains(operation);
}

bool silentFailure(const QString &status, const QString &code) {
  return status == QLatin1String("cancelled") ||
         code == QLatin1String("worker_stopped") ||
         code == QLatin1String("session_changed");
}

QString patchLogBytes(const QString &bytes) {
  const auto limit = ::neverd::limits::gui::kPatchLogHexCharacters;
  return bytes.left(limit) +
         (bytes.size() > limit ? QStringLiteral("…") : QString());
}

QString patchLogInstructions(const QJsonObject &plan, const QString &field) {
  const auto rows = plan.value(field).toArray();
  QStringList text;
  for (const auto &value : rows) {
    if (text.size() == ::neverd::limits::gui::kPatchLogInstructions)
      break;
    text.append(value.toObject().value("text").toString().simplified());
  }
  if (rows.size() > text.size() || plan.value(field + "_truncated").toBool())
    text.append(QStringLiteral("…"));
  return text.join(QStringLiteral("; "));
}
} // namespace

Session::Session(QString workerPath, QObject *parent)
    : QObject(parent), queries_(&client_), analysis_(queries_, workerPath),
      workerPath_(std::move(workerPath)),
      sessionEpoch_(queries_.sessionEpoch()) {
  connect(this, &Session::opened, this, &Session::refreshBytePatches);
  connect(this, &Session::revisionChanged, this, &Session::refreshBytePatches);
  connect(this, &Session::unloaded, this, [this] {
    patchRanges_.clear();
    emit bytePatchesChanged();
    highlightLocks_.clear();
  });
  queries_.setCacheBudgetMiB(::neverd::limits::gui::kSessionCacheMiB);
  connect(&analysis_, &AnalysisPool::diagnostic, this,
          [this](const QString &text) { emit message(text, 0); });
  connect(&analysis_, &AnalysisPool::sourceRefined, this,
          &Session::sourceRefined);
  connect(&analysis_, &AnalysisPool::loadProgress, this,
          [this](const QJsonObject &payload) {
            if (!opening_)
              return;
            const auto phase = payload.value("phase").toString();
            const bool debug = phase == "debug" || phase == "debug-apply";
            emit loadProgress(debug ? phase : QStringLiteral("prepare_views"),
                              -1, payload.value("detail").toString());
          });
  connect(&client_, &EngineClient::message, this, &Session::receive);
  connect(&client_, &EngineClient::diagnostic, this,
          [this](const QString &text) {
            // Engine stderr is diagnostics, never protocol data.
            for (const auto &line :
                 text.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
              emit message(line, 0);
          });
  connect(&client_, &EngineClient::failure, this,
          [this](const QString &text) { setError(text); });
  connect(&client_, &EngineClient::stopped, this, [this] {
    connected_ = false;
    starting_ = false;
    opening_ = false;
    queries_.setAvailable(false);
    if (loaded_) {
      loaded_ = false;
      emit unloaded();
    }
    emit stateChanged();
    if (restartPending_) {
      restartPending_ = false;
      startWorker();
    }
  });
  connect(&queries_, &QueryService::contextChanged, this, [this] {
    if (sessionEpoch_ != queries_.sessionEpoch())
      sessionEpoch_ = queries_.sessionEpoch();
    // The views that show a reader the content ask for it again; what they
    // ask of the worker goes at once; they take what is there already, the
    // view worked in and those with the change still to show before the
    // others; and then everyone else hears of the revision.
    emit shownRevisionChanged();
    queries_.sendAhead();
    emit shownRevisionAsked();
    emit shownRevisionTaken();
    emit revisionChanged();
    emit stateChanged();
  });
  connect(&queries_, &QueryService::pendingChanged, this, [this] {
    finishTransition();
    emit stateChanged();
  });
  connect(&queries_, &QueryService::loadProgress, this,
          [this](const QJsonObject &payload) {
            // A step of one unit only begins and ends; its fraction is
            // unknown in between.
            const double total = payload.value("total").toDouble();
            const double done = payload.value("done").toDouble();
            emit loadProgress(payload.value("phase").toString(),
                              total > 1 ? std::clamp(done / total, 0.0, 1.0)
                                        : -1.0,
                              payload.value("detail").toString());
          });
  connect(&queries_, &QueryService::backgroundSnapshotReady, this,
          &Session::applyBackgroundSnapshot);
  // A change on disk settles before the project takes it: git and editors
  // write several files, some by replacing them.
  projectSync_.setSingleShot(true);
  projectSync_.setInterval(
      ::neverd::limits::gui::kSessionSessionSetIntervalMilliseconds);
  connect(&projectSync_, &QTimer::timeout, this, &Session::syncProject);
  projectWatcher_ = new ProjectFileWatcher;
  projectWatcherThread_ = new QThread;
  projectWatcher_->moveToThread(projectWatcherThread_);
  connect(projectWatcherThread_, &QThread::finished, projectWatcher_,
          &QObject::deleteLater);
  connect(projectWatcherThread_, &QThread::finished, projectWatcherThread_,
          &QObject::deleteLater);
  connect(projectWatcher_, &ProjectFileWatcher::changed, this,
          [this](quint64 generation) {
            if (generation == projectWatchGeneration_)
              projectSync_.start();
          });
  connect(projectWatcher_, &ProjectFileWatcher::filesReady, this,
          [this](quint64 generation, const ProjectFileWatcher::Files &files) {
            if (generation != projectWatchGeneration_)
              return;
            if (!loaded_ || opening_ || !transition_.isEmpty()) {
              projectSync_.start();
              return;
            }
            takeProjectFiles(files);
          });
  projectWatcherThread_->setObjectName(QStringLiteral("Project file watcher"));
  projectWatcherThread_->start();
  startWorker();
}

Session::~Session() {
  // A native directory open may still be waiting for permission. The I/O
  // objects own no session state and retire themselves when that call returns;
  // closing a window must not join the blocked thread on the UI thread.
  projectWatcherThread_->quit();
  pluginServices_.reset();
  disconnect(&client_, nullptr, this, nullptr);
  disconnect(&queries_, nullptr, this, nullptr);
}

PluginServices &Session::pluginServices() {
  if (!pluginServices_)
    pluginServices_ = std::make_unique<PluginServices>(*this);
  return *pluginServices_;
}

QString Session::fileName() const { return QFileInfo(filePath_).fileName(); }

Address Session::entryAddress() const {
  return addressValue(metadata_.value("entry_address")).value_or(0);
}

bool Session::indexReady() const {
  return background_.value("state").toString() == QLatin1String("ready");
}

bool Session::analysisComplete() const {
  return loaded_ && !opening_ &&
         (indexReady() || (background_.value("state").toString() ==
                               QLatin1String("unavailable") &&
                           queries_.analysisComplete()));
}

bool Session::busy() const {
  const auto state = background_.value("state").toString();
  return opening_ || queries_.hasPending() ||
         state == QLatin1String("building") ||
         state == QLatin1String("pending");
}

void Session::setError(const QString &text, const QString &display) {
  // Metrics and failure callbacks keep the protocol message.
  error_ = text;
  emit message(display.isNull() ? text : display, 2);
  emit stateChanged();
}

void Session::startWorker() {
  starting_ = true;
  emit message(tr("Starting analysis worker…"), 0);
  client_.start(workerPath_);
}

void Session::receive(const QJsonObject &incoming) {
  const auto type = incoming.value("type").toString();
  if (type == QLatin1String("hello")) {
    if (incoming.value("protocol_major").toInt() != 1) {
      setError(tr("Incompatible analysis worker protocol."));
      client_.stop();
      return;
    }
    connected_ = true;
    starting_ = false;
    const auto zenella = incoming.value("bundled_processors")
                             .toObject()
                             .value("Zenella")
                             .toString();
    if (pluginServices_ || !zenella.isEmpty())
      pluginServices().setBundledZenella(zenella);
    capabilities_.clear();
    for (const auto &value : incoming.value("capabilities").toArray())
      capabilities_.insert(value.toString());
    queries_.setPageDeltas(
        capabilities_.contains(QStringLiteral("page_delta")));
    queries_.setAvailable(true);
    emit message(tr("Analysis engine %1 ready")
                     .arg(incoming.value("engine_version").toString()),
                 0);
    emit stateChanged();
    // Before any file opens, so its listing starts with them.
    if (stringOptionsNeedMigration()) {
      const auto proceed = [this] {
        applyStringOptions(false);
        openPending();
      };
      read(
          QStringLiteral("string_encodings"), {}, this,
          [this, proceed](const QJsonObject &payload) {
            migrateStringOptions(payload.value("items").toArray());
            proceed();
          },
          [proceed](const QString &, const QString &) { proceed(); });
    } else {
      applyStringOptions(false);
      openPending();
    }
  } else if (type == QLatin1String("heartbeat")) {
    applyBackgroundSnapshot(incoming);
  } else if (type == QLatin1String("fatal")) {
    const auto reason =
        incoming.value("error").toObject().value("message").toString();
    setError(reason, workerDiagnostic(reason));
    client_.stop();
  }
}

void Session::applyBackgroundSnapshot(const QJsonObject &incoming) {
  // Older workers can explicitly report no listing after applying debug
  // information. An idle, sequenced heartbeat for this revision then has
  // no discovery job to wait for. Missing fields are not such a signal.
  const bool noListing = waitingForDiscovery_ &&
                         incoming.value("background").isNull() &&
                         incoming.value("active_request_id").isNull() &&
                         incoming.value("background_sequence").isString() &&
                         incoming.value("revision").isString();
  if (!loaded_ || (!incoming.value("background").isObject() && !noListing) ||
      incoming.value("project_id").toString() != queries_.projectId() ||
      (incoming.contains("revision") &&
       incoming.value("revision").toString() != queries_.revision()))
    return;
  // A periodic heartbeat can be written after a newer executor reply.
  // The worker's publication sequence orders both channels without guessing
  // an ordering for opaque listing generations or project revisions.
  const auto sequence = incoming.value("background_sequence");
  if (!sequence.isUndefined()) {
    bool valid = false;
    const auto next = sequence.toString().toULongLong(&valid);
    if (!valid || (BackgroundSequence && next <= *BackgroundSequence))
      return;
    BackgroundSequence = next;
  } else if (BackgroundSequence) {
    return;
  }
  const auto background = incoming.value("background").toObject();
  const auto state = background.value("state").toString();
  if (noListing || state == QLatin1String("unavailable") ||
      background.value("discovery_complete")
          .toBool(state == QLatin1String("building") ||
                  state == QLatin1String("ready"))) {
    if (std::exchange(waitingForDiscovery_, false))
      emit message(tr("Preparing the decompiler"), 0);
    analysis_.setSnapshotBlocked(false);
  }
  if (noListing)
    return;
  if (background != background_) {
    background_ = background;
    const auto generation = background.value("generation").toString();
    const bool newGeneration = generation != generation_;
    generation_ = generation;
    const auto functions =
        background.value("functions").toInteger(functionCount_);
    const bool moreFunctions =
        functionCount_ >= 0 && functions != functionCount_;
    functionCount_ = functions;
    if (newGeneration || moreFunctions)
      queries_.listingChanged();
    emit backgroundChanged();
    if (newGeneration)
      emit generationChanged();
    if (moreFunctions)
      emit functionsChanged();
    emit stateChanged();
  }
}

QString Session::platformName() const {
  const auto platform =
      metadata_.value("load_options").toObject().value("platform").toString();
#define NEVERD_PLATFORM(ShortName, Name)                                       \
  if (!platform.isEmpty() && platform == QLatin1String(ShortName))             \
    return QCoreApplication::translate("Platforms", Name);
#include "Processors.def"
  return {};
}

void Session::setFastViews(bool fast) {
  fastViews_ = fast;
  // A replica starts for it only once the owner has a project; each open
  // says again whether its worker reads ahead.
  analysis_.setFastViews(
      fast && capabilities_.contains(QStringLiteral("prepare_fast_view")));
}

QueryService::SubscriptionId
Session::read(const QString &operation, const QJsonObject &payload,
              QObject *owner, Reply done, Failure failed,
              QueryService::QuerySpec::Priority priority) {
  // A bounded FAST read can use the loaded owner while the analysis worker
  // finishes a Full request. The owner returns a miss before a whole-image
  // read.
  const bool boundedFast = operation == QLatin1String("decompile") &&
                           (payload.value("bounded_fast").toBool() ||
                            payload.value("fast_preview").toBool());
  auto &service = !boundedFast && AnalysisService::handles(operation)
                      ? analysis_.queries(payload, owner ? owner : &reads_)
                      : queries_;
  return service.subscribe(
      {operation, payload, QueryService::QuerySpec::Latest, {}, priority},
      owner ? owner : &reads_,
      [this, operation, done = std::move(done),
       failed = std::move(failed)](const QJsonObject &response) {
        const auto status = response.value("status").toString();
        if (status == QLatin1String("ok")) {
          if (done)
            done(response.value("payload").toObject());
          return;
        }
        const auto error = response.value("error").toObject();
        const auto code = error.value("code").toString(status);
        if (silentFailure(status, code))
          return;
        const auto text = error.value("message").toString(code);
        if (failed)
          failed(code, text);
        else
          emit message(workerDiagnostic(operation, text), 1);
      });
}

void Session::produceBinary(const QString &operation,
                            const QJsonObject &payload, QObject *owner,
                            Reply done, Failure failed) {
  if (operation != "patch_export" && operation != "source_patch")
    return;
  const QPointer<QObject> alive(owner);
  command(
      operation, payload,
      [this, operation, address = payload.value("address").toString(), alive,
       done = std::move(done)](const QJsonObject &result) {
        if (operation == "source_patch")
          emit message(tr("Rewritten function at %1 saved to %2")
                           .arg(address, result.value("path").toString()),
                       0);
        if (alive && done)
          done(result);
      },
      [alive, failed = std::move(failed)](const QString &code,
                                          const QString &message) {
        if (alive && failed)
          failed(code, message);
      });
}

namespace {
/// What to say when \p reason keeps a file from opening.  A workbench holding
/// the project is the usual reason, which the lock's own error does not say.
QString fileHeldMessage(const QString &reason) {
  return QCoreApplication::translate(
             "neverd::gui::Session",
             "This file may already be open in another NeverD (%1)")
      .arg(reason);
}
} // namespace

QString Session::heldMessage(const QString &path, const QString &reason) {
  return ProjectDatabase::isDatabase(path)
             ? ProjectDatabase::databaseHeldMessage(reason)
             : fileHeldMessage(reason);
}

void Session::command(const QString &operation, const QJsonObject &payload,
                      Callback done, Failure failed, QString expectedRevision,
                      bool leaves) {
  // Only edits and their saving make the project dirty while in flight; an
  // open, reload or analysis does not.
  const bool edit = isEdit(operation);
  if (edit)
    ++pendingWrites_;
  const auto epoch = queries_.sessionEpoch();
  // Rejections complete asynchronously too, so the completion always runs.
  queries_.enqueueCommand(
      operation, payload, this,
      [this, operation, epoch, edit, done = std::move(done),
       failed = std::move(failed)](const QJsonObject &response) {
        if (edit)
          --pendingWrites_;
        const auto status = response.value("status").toString();
        const bool opening = operation == QLatin1String("open");
        if (epoch == queries_.sessionEpoch() || (opening && status == "ok")) {
          const auto payload = response.value("payload").toObject();
          if (status == QLatin1String("ok")) {
            if (payload.contains("dirty"))
              dirty_ = payload.value("dirty").toBool();
            if (operation == QLatin1String("analysis_section_add") ||
                operation == QLatin1String("analysis_section_remove") ||
                operation == QLatin1String("reload")) {
              metadata_ = payload;
              background_ = payload.value("background").toObject();
              generation_ = background_.value("generation").toString();
              functionCount_ = -1;
              emit functionsChanged();
              emit generationChanged();
              emit backgroundChanged();
            }
            // An opened database holds the project until it is written back.
            if (edit && openedFromDatabase_)
              markDatabaseDirty();
            if (edit && operation != QLatin1String("save"))
              edited_ = true;
            if (done)
              done(payload);
          } else {
            const auto error = response.value("error").toObject();
            const auto code = error.value("code").toString(status);
            // The project's files changed on disk before the workbench
            // noticed: it takes them now, and the edit can be made again.
            if (code == QLatin1String("foreign_edits"))
              projectSync_.start();
            const QString reason = error.value("message").toString(code);
            if (!silentFailure(status, code)) {
              if (code == QLatin1String("project_locked"))
                setError(fileHeldMessage(reason));
              else
                setError(reason, workerDiagnostic(operation, reason));
            }
            if (failed)
              failed(code, reason);
            if (operation == QLatin1String("save"))
              cancelTransition();
          }
        } else if (failed) {
          failed(QStringLiteral("context_changed"),
                 QStringLiteral(
                     "Project context changed before the command receipt"));
        }
        emit stateChanged();
      },
      std::move(expectedRevision), leaves);
}

void Session::resetState() {
  analysis_.setSnapshotBlocked(true);
  ++projectWatchGeneration_;
  QMetaObject::invokeMethod(projectWatcher_, &ProjectFileWatcher::clear,
                            Qt::QueuedConnection);
  projectSync_.stop();
  projectFiles_.clear();
  loaded_ = false;
  dirty_ = false;
  edited_ = false;
  openedFromDatabase_ = false;
  databaseDirty_ = false;
  databaseState_.clear();
  databaseIdentity_.clear();
  metadata_ = {};
  history_ = {};
  historyReads_ = 0;
  stepWanted_ = Step::None;
  background_ = {};
  BackgroundSequence.reset();
  waitingForDiscovery_ = false;
  generation_.clear();
  functionCount_ = -1;
}

void Session::open(const QString &path, LoadOptions options) {
  const QFileInfo file(path);
  if (!file.isFile()) {
    setError(tr("Select an existing binary file."));
    return;
  }
  const QString target = file.absoluteFilePath();
  // Saving or discarding would only give up the open program for a file that
  // will not open, and an open already waiting for that answer goes on.
  if (dirty())
    if (const QString held =
            ProjectDatabase::lockHeldElsewhere(target, filePath_);
        !held.isEmpty()) {
      setError(heldMessage(target, held));
      emit openFailed();
      return;
    }
  pendingFile_ = target;
  pendingOptions_ = options;
  if (dirty()) {
    requestTransition(QStringLiteral("open"));
    return;
  }
  if (!connected_) {
    if (!starting_ && !restartPending_)
      startWorker();
    emit stateChanged();
    return;
  }
  openPending();
}

namespace {
void rememberFile(const QString &requested) {
  QSettings store;
  auto recent = store.value(settings::RecentFiles).toStringList();
  recent.removeAll(requested);
  recent.prepend(requested);
  while (recent.size() > ::neverd::limits::gui::kSessionMaxRecentFiles)
    recent.removeLast();
  store.setValue(settings::RecentFiles, recent);
  // When each was last opened, for the quick start.
  QVariantMap openedAt;
  const QVariantMap known = store.value(settings::RecentOpened).toMap();
  for (const QString &file : recent)
    if (known.contains(file))
      openedAt.insert(file, known.value(file));
  openedAt.insert(requested, QDateTime::currentDateTime());
  store.setValue(settings::RecentOpened, openedAt);
}

/// What opening a path needs once databases are unpacked or consulted.
struct PreparedOpen {
  QString input, database, error;
  QStringList notes, warnings;
  QHash<QString, QByteArray> state;
  /// Of a database the user opened.
  QByteArray databaseIdentity;
  bool recoveredEdits = false;
};

/// Runs off the GUI thread: unpack a database, or bring back a binary's
/// sidecars from its database when they are missing.
PreparedOpen unpackOrRestore(const QString &requested,
                             const QString &heldInput) {
  PreparedOpen prepared;
  if (ProjectDatabase::isDatabase(requested)) {
    prepared.database = requested;
    prepared.input = ProjectDatabase::unpack(
        requested, ProjectDatabase::workingDirectory(requested),
        &prepared.error, &prepared.recoveredEdits, heldInput);
    if (prepared.error.isEmpty())
      if (const auto contents =
              ProjectDatabase::read(requested, &prepared.error)) {
        prepared.state = contents->state;
        prepared.databaseIdentity = ProjectDatabase::identity(*contents);
      }
    return prepared;
  }
  prepared.input = requested;
  if (!ProjectDatabase::canKeepBeside(requested)) {
    // A file in a folder this user cannot write to, such as a system
    // directory or a read-only mount, keeps its database, sidecars and lock
    // in the user's data directory, beside a copy of it.  IDA asks for
    // another place for its database instead.
    prepared.input = ProjectDatabase::workingCopy(requested, &prepared.error);
    if (!prepared.error.isEmpty())
      return prepared;
    prepared.notes.append(
        QCoreApplication::translate(
            "neverd::gui::Session",
            "%1 is in a folder you cannot write to; its database is kept in "
            "%2")
            .arg(QDir::toNativeSeparators(requested),
                 QDir::toNativeSeparators(
                     QFileInfo(prepared.input).absolutePath())));
  }
  // A project an older NeverD kept as files beside the input moves into its
  // folder before anything reads it.
  ProjectDatabase::migrate(prepared.input);
  prepared.database = ProjectDatabase::pathFor(prepared.input);
  if (!QFileInfo::exists(prepared.database))
    return prepared;
  QString error;
  const auto contents = ProjectDatabase::read(prepared.database, &error);
  if (!contents) {
    prepared.warnings.append(error);
    return prepared;
  }
  QFile input(prepared.input);
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!input.open(QIODevice::ReadOnly) || !hash.addData(&input) ||
      QString::fromLatin1(hash.result().toHex()) != contents->inputSha256) {
    prepared.warnings.append(
        QCoreApplication::translate(
            "neverd::gui::Session",
            "%1 describes a different version of this file and was not used; "
            "saving replaces it.")
            .arg(prepared.database));
    return prepared;
  }
  prepared.state = contents->state;
  bool sidecarsPresent = false;
  for (const auto &suffix : ProjectDatabase::sidecarSuffixes())
    sidecarsPresent =
        sidecarsPresent || QFileInfo::exists(ProjectDatabase::projectFilePath(
                               prepared.input, suffix));
  if (!sidecarsPresent)
    for (auto it = contents->sidecars.cbegin(); it != contents->sidecars.cend();
         ++it) {
      if (const auto error = ProjectDatabase::prepareFolder(prepared.input);
          !error.isEmpty()) {
        prepared.warnings.append(error);
        break;
      }
      QSaveFile sidecar(
          ProjectDatabase::projectFilePath(prepared.input, it.key()));
      if (!sidecar.open(QIODevice::WriteOnly) ||
          sidecar.write(it.value()) != it.value().size() || !sidecar.commit())
        prepared.warnings.append(QCoreApplication::translate(
                                     "neverd::gui::Session",
                                     "Could not restore %1 from the database.")
                                     .arg(sidecar.fileName()));
    }
  return prepared;
}

/// Runs off the GUI thread: the files of the project \p requested opens,
/// and the state it keeps.  \p heldInput is the file this workbench's worker
/// has open, whose lock it holds.
PreparedOpen prepareOpen(const QString &requested, const QString &heldInput) {
  PreparedOpen prepared = unpackOrRestore(requested, heldInput);
  if (prepared.error.isEmpty() && !prepared.input.isEmpty())
    overlayProjectFiles(prepared.input, prepared.state);
  return prepared;
}
} // namespace

void Session::openPending() {
  if (pendingFile_.isEmpty() || opening_ || !connected_ || restartPending_)
    return;
  const auto requested = std::exchange(pendingFile_, {});
  const auto options = std::exchange(pendingOptions_, {});
  opening_ = true;
  openingFile_ = requested;
  error_.clear();
  emit message(tr("Loading %1…").arg(QFileInfo(requested).fileName()), 0);
  emit stateChanged();
  if (options.bytecode != BytecodeKind::None) {
    openBytecode(requested, options.bytecode);
    return;
  }
  auto *watcher = new QFutureWatcher<PreparedOpen>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, requested, options] {
            const PreparedOpen prepared = watcher->result();
            watcher->deleteLater();
            for (const auto &note : prepared.notes)
              emit message(note, 0);
            for (const auto &warning : prepared.warnings)
              emit message(warning, 1);
            if (!prepared.error.isEmpty()) {
              opening_ = false;
              setError(prepared.error);
              emit stateChanged();
              if (!pendingFile_.isEmpty())
                openPending();
              else
                emit openFailed();
              return;
            }
            sendOpen(requested, prepared.input, prepared.database,
                     prepared.state, prepared.databaseIdentity, options,
                     prepared.recoveredEdits);
          });
  watcher->setFuture(
      QtConcurrent::run([requested, held = loaded_ ? filePath_ : QString()] {
        return prepareOpen(requested, held);
      }));
}

void Session::openBytecode(const QString &path, BytecodeKind kind) {
  // Like a native open this must finish even if view reads are cancelled.
  BytecodeReader{path, kind, -1, {}}.read(
      queries_, &reads_,
      [this, path](const QJsonObject &report, const QString &error) {
        opening_ = false;
        if (!pendingFile_.isEmpty()) {
          openPending();
          return;
        }
        if (!error.isEmpty()) {
          setError(
              tr("Cannot open %1: %2").arg(QFileInfo(path).fileName(), error));
          emit openFailed();
          return;
        }
        // Keep the old image intact until the new document is ready.
        if (loaded_)
          closeFile();
        else if (!filePath_.isEmpty())
          // Saving, discarding or a worker exit already unloaded the image.
          forgetNativeProject();
        rememberFile(path);
        emit message(
            tr("Opened %1 · %2 · read-only")
                .arg(QFileInfo(path).fileName(), report["language"].toString()),
            0);
        emit bytecodeOpened(path, report);
        emit stateChanged();
      });
}

void Session::sendOpen(const QString &requested, const QString &path,
                       const QString &database,
                       const QHash<QString, QByteArray> &state,
                       const QByteArray &databaseIdentity, LoadOptions options,
                       bool recoveredEdits) {
  if (options.pdb.isEmpty())
    options.pdb =
        QJsonDocument::fromJson(state.value(QLatin1String(PdbInputState)))
            .object();
  if (options.dwarf.isEmpty())
    options.dwarf =
        QJsonDocument::fromJson(state.value(QLatin1String(DwarfInputState)))
            .object();
  if (options.map.isEmpty())
    options.map =
        QJsonDocument::fromJson(state.value(QLatin1String(MapInputState)))
            .object();
  if (options.symbols.isEmpty())
    options.symbols =
        QJsonDocument::fromJson(state.value(QLatin1String(SymbolsInputState)))
            .object();
  QJsonObject payload{{"path", path},
                      {"debug_info", options.debugInfo},
                      {"analysis", options.analysis},
                      // Expensive views run in the analysis pool's separate
                      // sessions. The owner cannot share its pipeline cache
                      // with them, so warming it only delays browsing reads.
                      {"warm", false},
                      {"prepare_views", false},
                      // This client gates large replicas on discovery
                      // completion before opting in to an owned SDK snapshot.
                      {"step_discovery", options.analysis},
                      {"write_behind", true}};
  if (QSettings().value(settings::AutoSignatures).toBool())
    payload.insert(QStringLiteral("signature_directory"),
                   bundledSignatureTree());
  const auto inputSize = QFileInfo(path).size();
  if (options.analysis && options.pdb.value("mode") == "verified" &&
      inputSize > ::neverd::limits::gui::
                      kSessionSendOpenLargeQFileInfoFilePathSizeLimit &&
      capabilities_.contains(QStringLiteral("initial_analysis_snapshot")))
    payload.insert(QStringLiteral("initial_analysis_snapshot"), true);
  if (options.analysis &&
      inputSize >= ::neverd::limits::gui::kSessionIdleRenderMinimumImageBytes &&
      inputSize <= ::neverd::limits::gui::
                       kSessionSendOpenLargeQFileInfoFilePathSizeLimit)
    payload.insert(QStringLiteral("initial_render_snapshot"), true);
  if (!options.pdb.isEmpty())
    payload.insert(QStringLiteral("pdb"), options.pdb);
  if (!options.dwarf.isEmpty())
    payload.insert(QStringLiteral("dwarf"), options.dwarf);
  if (!options.map.isEmpty())
    payload.insert(QStringLiteral("map"), options.map);
  if (!options.symbols.isEmpty())
    payload.insert(QStringLiteral("symbols"), options.symbols);
  if (options.armFunctionModes)
    payload.insert(QStringLiteral("arm_function_modes"),
                   *options.armFunctionModes);
  if (!options.loader.isEmpty())
    payload.insert(QStringLiteral("loader"), options.loader);
  if (!options.archiveMember.isUndefined())
    payload.insert(QStringLiteral("archive_member"), options.archiveMember);
  if (!options.hybridView.isEmpty())
    payload.insert(QStringLiteral("hybrid_view"), options.hybridView);
  if (!options.machoSlice.isEmpty())
    payload.insert(QStringLiteral("macho_slice"), options.machoSlice);
  if (options.loader == QLatin1String("plugin")) {
    payload.insert(QStringLiteral("plugin"), options.plugin);
    payload.insert(QStringLiteral("processor"), options.processor);
    payload.insert(QStringLiteral("offset"), hexAddress(options.offset));
    if (options.entry)
      payload.insert(QStringLiteral("entry"), hexAddress(*options.entry));
  }
  if (options.loader == QLatin1String("binary")) {
    payload.insert(QStringLiteral("processor"), options.processor);
    payload.insert(QStringLiteral("base"), hexAddress(options.base));
    payload.insert(QStringLiteral("offset"), hexAddress(options.offset));
    payload.insert(QStringLiteral("size"), hexAddress(options.size));
    if (options.entry)
      payload.insert(QStringLiteral("entry"), hexAddress(*options.entry));
    if (!options.platform.isEmpty())
      payload.insert(QStringLiteral("platform"), options.platform);
  }
  command(
      QStringLiteral("open"), payload,
      [this, requested, path, database, state, databaseIdentity, options,
       recoveredEdits](const QJsonObject &payload) {
        resetState();
        loadOptions_ = options;
        metadata_ = payload;
        if (format() == QLatin1String("Plugin")) {
          // A saved load.json can select a processor without a new dialog.
          loadOptions_.analysis = false;
          loadOptions_.debugInfo = false;
        }
        const auto openingSnapshot =
            metadata_.take(QStringLiteral("initial_render_snapshot"))
                .toObject();
        const auto earlySnapshot =
            metadata_.take(QStringLiteral("initial_analysis_snapshot"))
                .toObject();
        // The functions the opened file lists; idle-time discovery can add
        // to them before the first heartbeat reports a count.
        functionCount_ = payload.value("function_count").toInteger(-1);
        filePath_ = path;
        projectPath_ = requested;
        databasePath_ = database;
        databaseState_ = state;
        databaseIdentity_ = databaseIdentity;
        loaded_ = true;
        openedFromDatabase_ = ProjectDatabase::isDatabase(requested);
        databaseDirty_ = openedFromDatabase_ && recoveredEdits;
        recordDebugChoices(false);
        // A project made for another build of the input, as after a pull
        // brought a new binary but not its project, may not match it.
        if (const auto project = payload.value("project").toObject();
            project.value("recorded").isObject() &&
            !project.value("matches").toBool(true))
          emit message(
              tr("The project's files describe another build of %1 (SHA-256 "
                 "%2…); their addresses may not match this one. The next "
                 "edit records this build.")
                  .arg(QFileInfo(projectPath_).fileName(),
                       project.value("recorded")
                           .toObject()
                           .value("sha256")
                           .toString()
                           .left(12)),
              1);
        rememberFile(requested);
        for (const auto &warning : payload.value("warnings").toArray())
          emit message(warning.toString(), 1);
        if (const auto matches = payload.value("signature_matches");
            matches.isDouble())
          emit message(tr("Signature pack applied: %1 byte matches")
                           .arg(matches.toInt()),
                       0);
        const QString fileName = QFileInfo(requested).fileName();
        const QString displayName = formatDisplayName();
        const int functionCount = payload.value("function_count").toInt();
        emit message(displayName.isEmpty()
                         ? tr("%1: %2 %3, %4 functions")
                               .arg(fileName, format(), architecture())
                               .arg(functionCount)
                         : tr("%1: %2, %3 functions")
                               .arg(fileName, displayName)
                               .arg(functionCount),
                     0);
        // A binary file's platform, and what detection read it from.
        if (const auto platform = platformName(); !platform.isEmpty()) {
          const auto load = payload.value("load_options").toObject();
          emit message(
              load.value("platform_source").toString() ==
                      QLatin1String("detected")
                  ? tr("Platform: %1, read from the code: %2")
                        .arg(platform,
                             load.value("platform_evidence").toString())
                  : tr("Platform: %1, as chosen").arg(platform),
              0);
        }
        if (const auto pdb = payload.value("pdb").toObject();
            pdb.value("mode").toString() == QLatin1String("none"))
          emit message(tr("Opened without the PDB the input names, as "
                          "chosen"),
                       0);
        else if (!pdb.isEmpty())
          reportPdb(pdb);
        if (payload.value("symbols").toObject().value("mode").toString() ==
            QLatin1String("none"))
          emit message(tr("Opened without its symbol table, as chosen"), 0);
        if (payload.value("dwarf").toObject().value("mode").toString() ==
            QLatin1String("none"))
          emit message(tr("Opened without its DWARF debug information, as "
                          "chosen"),
                       0);
        else if (const auto debug = payload.value("debug_info").toObject();
                 debug.value("kind").toString() == QLatin1String("dwarf"))
          emit message(tr("DWARF loaded: %1")
                           .arg(QDir::toNativeSeparators(
                               debug.value("path").toString())),
                       0);
        if (payload.value("map").toObject().value("mode").toString() ==
            QLatin1String("none"))
          emit message(tr("Opened without the MAP file beside the input, as "
                          "chosen"),
                       0);
        reportMaps(payload.value("debug_info").toObject());
        // A binary file's MAP is held against the image only as it loads.
        if (!options.acceptedMap.isEmpty() &&
            payload.value("debug_info").toObject().value("kind").toString() !=
                QLatin1String("map"))
          emit message(tr("MAP not loaded: %1 does not fit the image as loaded")
                           .arg(QDir::toNativeSeparators(options.acceptedMap)),
                       1);
        if (std::exchange(reloading_, false))
          emit message(tr("Reloaded the input file"), 0);
        // The owner only supplies an opening analysis snapshot when it can
        // discover in place. Otherwise wait until its SDK image copy retires.
        const auto arch = architecture();
        const bool native =
            format() != QLatin1String("Plugin") &&
            (arch == QLatin1String("x86") || arch == QLatin1String("x86_64") ||
             arch == QLatin1String("arm") || arch == QLatin1String("arm64") ||
             arch == QLatin1String("aarch64"));
        const auto imageBytes = QFileInfo(filePath_).size();
        const bool large =
            functionCount_ > ::neverd::limits::gui::
                                 kSessionSendOpenLargeFunctionCountLimit ||
            imageBytes > ::neverd::limits::gui::
                             kSessionSendOpenLargeQFileInfoFilePathSizeLimit;
        analysis_.setSingleReplica(large);
        const bool prepareLarge =
            options.analysis && native && large &&
            capabilities_.contains(QStringLiteral("prepare_analysis_views"));
        analysis_.setSnapshotBlocked(
            options.analysis && native && large && earlySnapshot.isEmpty(),
            prepareLarge ? earlySnapshot : QJsonObject{});
        // Idle-time work, which a file opened without idle analysis asks for
        // none of.
        analysis_.setRendersAhead(idleAnalysis());
        analysis_.setOwnerReadsKept(
            format() != QLatin1String("Plugin") &&
            capabilities_.contains(QStringLiteral("kept_renders")));
        analysis_.setFastViews(
            format() != QLatin1String("Plugin") && fastViews_ &&
            capabilities_.contains(QStringLiteral("prepare_fast_view")));
        const bool prefetchEntry =
            functionCount_ >=
            ::neverd::limits::gui::kSessionSendOpenFunctionCountLimit;
        const bool prepareProject =
            functionCount_ >=
                ::neverd::limits::gui::kSessionIdleRenderMinimumFunctions &&
            imageBytes >=
                ::neverd::limits::gui::kSessionIdleRenderMinimumImageBytes &&
            capabilities_.contains(QStringLiteral("render_ahead")) &&
            capabilities_.contains(QStringLiteral("prepare_call_summaries"));
        if (options.analysis && native && !large &&
            (prefetchEntry || prepareProject)) {
          const auto start = [this, opened = epoch(), entry = entryAddress(),
                              prefetchEntry] {
            if (!loaded_ || epoch() != opened)
              return;
            if (prefetchEntry)
              analysis_.prefetchSource(entry);
            else
              analysis_.startIdleRenders();
          };
          // Restoring saved workbench settings can change the project revision
          // and retire an opening read. Try again once those reads have
          // drained.
          connect(&queries_, &QueryService::idle, this, start,
                  Qt::SingleShotConnection);
          // Queue the kept-page inventory before restoring the desktop can
          // enqueue scans. The replica does its analysis outside the owner.
          if (!prefetchEntry)
            analysis_.startIdleRenders(openingSnapshot);
        }
        if (prepareLarge) {
          waitingForDiscovery_ = earlySnapshot.isEmpty();
          // Queue once before publishing opened(). An immediate F5 joins the
          // same lane. Cancelling pane reads must not cancel its preparation.
          analysis_.prepareViews(&reads_, [this, openedEpoch = epoch()](
                                              const QJsonObject &reply) {
            if (!loaded_ || epoch() != openedEpoch ||
                reply.value("status") == "ok" ||
                reply.value("status") == "cancelled")
              return;
            const auto reason =
                reply.value("error").toObject().value("message").toString();
            const auto notice = tr("Could not prepare source views: %1");
            setError(notice.arg(reason), notice.arg(workerDiagnostic(reason)));
          });
        }
        opening_ = false;
        syncProject();
        emit opened();
        emit stateChanged();
        refreshHistory();
        refreshContributions();
        if (!pendingFile_.isEmpty())
          openPending();
      },
      [this, requested](const QString &, const QString &reason) {
        opening_ = false;
        reloading_ = false;
        // A file that did not open must say so, not leave a blank workbench.
        setError(tr("Could not open %1: %2")
                     .arg(QDir::toNativeSeparators(requested),
                          reason.isEmpty() ? tr("unknown error") : reason));
        emit stateChanged();
        if (!pendingFile_.isEmpty())
          openPending();
        else
          emit openFailed();
      });
}

void Session::forgetNativeProject() {
  resetState();
  filePath_.clear();
  projectPath_.clear();
  databasePath_.clear();
  loadOptions_ = {};
}

void Session::closeFile() {
  if (!loaded_)
    return;
  if (dirty()) {
    requestTransition(QStringLiteral("close"));
    return;
  }
  // The worker has no unload operation: restart it without a file.
  pendingFile_.clear();
  forgetNativeProject();
  emit unloaded();
  restartPending_ = true;
  client_.stop();
}

void Session::reload(std::optional<LoadOptions> options) {
  if (!loaded_)
    return;
  reloadOptions_ = std::move(options);
  if (dirty()) {
    requestTransition(QStringLiteral("reload"));
    return;
  }
  // A fresh worker reads the file's bytes as they are now; the annotations
  // come from what was saved, and the user returns to the same place.  The
  // file opened is the one the user named: a working copy is refreshed from
  // it.
  saveDatabaseState();
  pendingFile_ = projectPath_.isEmpty() ? filePath_ : projectPath_;
  pendingOptions_ = std::exchange(reloadOptions_, {}).value_or(loadOptions_);
  reloading_ = true;
  resetState();
  emit unloaded();
  restartPending_ = true;
  client_.stop();
}

void Session::restart() {
  if (dirty()) {
    requestTransition(QStringLiteral("restart"));
    return;
  }
  // Recover the last native project, not a request left by a failed start.
  saveDatabaseState();
  pendingFile_ = projectPath_.isEmpty() ? filePath_ : projectPath_;
  pendingOptions_ = loadOptions_;
  resetState();
  // The workbench owns read-only documents; restarting must not clear them.
  if (!pendingFile_.isEmpty())
    emit unloaded();
  restartPending_ = true;
  client_.stop();
}

bool Session::requestQuit() {
  if (!dirty())
    return true;
  requestTransition(QStringLiteral("quit"));
  return false;
}

void Session::requestTransition(const QString &action) {
  transition_ = action;
  transitionReady_ = false;
  emit transitionRequested(action);
}

void Session::resolveTransition(const QString &choice) {
  if (transition_.isEmpty())
    return;
  if (choice == QLatin1String("cancel")) {
    cancelTransition();
    return;
  }
  if (choice == QLatin1String("save")) {
    command(QStringLiteral("save"), {}, [this](const QJsonObject &) {
      dirty_ = false;
      edited_ = false;
      if (openedFromDatabase_)
        writeDatabase(databasePath_);
      transitionReady_ = true;
      finishTransition();
    });
    return;
  }
  // Discard: staged annotations disappear with the session, and a database
  // the user opened keeps what it held.
  if (openedFromDatabase_) {
    if (const auto error = ProjectDatabase::finishRecovery(filePath_);
        !error.isEmpty()) {
      setError(error);
      return;
    }
  }
  dirty_ = false;
  edited_ = false;
  databaseDirty_ = false;
  transitionReady_ = true;
  finishTransition();
}

void Session::cancelTransition() {
  transition_.clear();
  transitionReady_ = false;
  pendingFile_.clear();
  reloadOptions_.reset();
}

void Session::finishTransition() {
  if (!transitionReady_ || pendingWrites_ > 0 || transition_.isEmpty())
    return;
  const auto action = std::exchange(transition_, {});
  transitionReady_ = false;
  dirty_ = false;
  edited_ = false;
  databaseDirty_ = false;
  if (action == QLatin1String("quit")) {
    emit quitApproved();
  } else if (action == QLatin1String("open")) {
    // Reopen through a fresh worker so discarded edits cannot linger.
    const auto path = pendingFile_;
    resetState();
    emit unloaded();
    pendingFile_ = path;
    restartPending_ = true;
    client_.stop();
  } else if (action == QLatin1String("close")) {
    closeFile();
  } else if (action == QLatin1String("reload")) {
    reload(std::exchange(reloadOptions_, {}));
  } else if (action == QLatin1String("restart")) {
    restart();
  }
}

void Session::refreshHistory() {
  if (!loaded_)
    return;
  ++historyReads_;
  // A step asked for while this read was on its way is taken now that the
  // history says whether there is one.
  const auto read = [this] {
    if (historyReads_ <= 0 || --historyReads_ > 0)
      return;
    const auto wanted = std::exchange(stepWanted_, Step::None);
    if (wanted == Step::Undo)
      undo();
    else if (wanted == Step::Redo)
      redo();
  };
  this->read(
      QStringLiteral("history"), {{"limit", 1}}, &reads_,
      [this, read](const QJsonObject &payload) {
        history_ = payload;
        emit historyChanged();
        emit stateChanged();
        read();
      },
      [read](const QString &, const QString &) { read(); });
}

void Session::save() {
  if (!loaded_)
    return;
  // A binary's project keeps its edits beside it as they are made; a
  // database the user opened is written back.
  command(QStringLiteral("save"), {}, [this](const QJsonObject &) {
    dirty_ = false;
    edited_ = false;
    refreshHistory();
    emit message(tr("Project changes saved"), 0);
    if (openedFromDatabase_)
      writeDatabase(databasePath_);
  });
}

void Session::commitComments() {
  if (!loaded_)
    return;
  // Staged comments become a step of the history ahead of the edit that needs
  // them committed, and are written behind the reply as that edit is.  Saving,
  // closing and packing a database still wait for the files.
  command(QStringLiteral("save"), {{"write_behind", true}},
          [this](const QJsonObject &) {
            dirty_ = false;
            edited_ = false;
            refreshHistory();
          });
}

void Session::packDatabase(const QString &path) {
  if (!loaded_ || path.isEmpty())
    return;
  // What is staged or still on its way to the worker belongs in the
  // database too; the worker commits it in order before this save.
  if (!dirty()) {
    writeDatabase(path);
    return;
  }
  command(QStringLiteral("save"), {}, [this, path](const QJsonObject &) {
    dirty_ = false;
    edited_ = false;
    refreshHistory();
    writeDatabase(path);
  });
}

namespace {
/// What writing a database came to.
struct DatabaseWrite {
  QString error;
  /// What it holds now, once written.
  QByteArray identity;
  /// It no longer holds what the caller expected, and was left as it is.
  bool changed = false;
};

/// Runs off the GUI thread.  An empty \p expected writes whatever \p path
/// holds.
DatabaseWrite writeProjectDatabase(const QString &path, const QString &input,
                                   const QHash<QString, QByteArray> &state,
                                   const QByteArray &expected) {
  DatabaseWrite write;
  // One that cannot be read cannot be said to hold what it did, as while
  // another process commits to it; replacing it then reports what is wrong.
  if (!expected.isEmpty() && QFileInfo::exists(path))
    if (const auto contents = ProjectDatabase::read(path);
        !contents || ProjectDatabase::identity(*contents) != expected) {
      write.changed = true;
      return write;
    }
  write.error = ProjectDatabase::save(path, input, state);
  if (write.error.isEmpty())
    if (const auto contents = ProjectDatabase::read(path))
      write.identity = ProjectDatabase::identity(*contents);
  return write;
}
} // namespace

void Session::markDatabaseDirty() {
  databaseDirty_ = true;
  ++databaseEdits_;
}

void Session::writeDatabase(const QString &path, bool replace) {
  if (path.isEmpty())
    return;
  if (databaseWriting_) {
    databaseWriteWaiting_ = {path, replace};
    return;
  }
  databaseWriting_ = true;
  auto state = stateProvider_ ? stateProvider_() : QHash<QString, QByteArray>{};
  insertChoices(state, loadOptions_);
  // Quitting waits for the database like it waits for an edit.
  ++pendingWrites_;
  emit stateChanged();
  const bool opened =
      openedFromDatabase_ && ProjectDatabase::sameFile(path, databasePath_);
  auto *watcher = new QFutureWatcher<DatabaseWrite>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, path, opened, edits = databaseEdits_] {
            const DatabaseWrite write = watcher->result();
            watcher->deleteLater();
            // The write stays pending while the user answers, so that what
            // the save was for waits too.
            if (write.changed) {
              emit databaseConflict(path);
              return;
            }
            --pendingWrites_;
            databaseWriting_ = false;
            if (write.error.isEmpty()) {
              if (opened) {
                databaseIdentity_ = write.identity;
                // An edit made since the write read the files is not in it.
                if (edits == databaseEdits_)
                  databaseDirty_ = false;
              } else if (path == databasePath_) {
                databaseDirty_ = false;
              }
              emit message(tr("Database saved: %1").arg(path), 0);
            } else {
              setError(tr("Could not save the database: %1").arg(write.error));
              // Going on to quit or to open another file would lose the edits,
              // which the next unpack of this database replaces.
              cancelTransition();
              databaseWriteWaiting_.reset();
            }
            emit databaseSaved(write.error.isEmpty());
            if (const auto waiting =
                    std::exchange(databaseWriteWaiting_, std::nullopt))
              writeDatabase(waiting->first, waiting->second);
            finishTransition();
            emit stateChanged();
          });
  // Changes since this workbench last saw the database are another's.
  const QByteArray expected =
      !replace && opened ? databaseIdentity_ : QByteArray();
  watcher->setFuture(
      QtConcurrent::run([path, input = filePath_, state, expected] {
        return writeProjectDatabase(path, input, state, expected);
      }));
}

void Session::resolveDatabaseConflict(const QString &path, bool replace) {
  --pendingWrites_;
  databaseWriting_ = false;
  // What waited was this same write of the project, which the answer settles.
  databaseWriteWaiting_.reset();
  if (replace) {
    writeDatabase(path, true);
    return;
  }
  cancelTransition();
  emit message(tr("%1 was left as it is; this workbench's changes are not in "
                  "it.")
                   .arg(QFileInfo(path).fileName()),
               1);
  emit databaseSaved(false);
  emit stateChanged();
}

void Session::saveDatabaseState() {
  if (!loaded_ || readOnly() || !stateProvider_)
    return;
  auto state = stateProvider_();
  if (openedFromDatabase_) {
    insertChoices(state, loadOptions_);
    if (QFileInfo::exists(databasePath_))
      if (const auto error = ProjectDatabase::saveState(databasePath_, state);
          !error.isEmpty())
        emit message(tr("Could not update the database: %1").arg(error), 1);
    return;
  }
  // A binary's project keeps its user's place, desktop and call path beside
  // it, in a file that is the user's own rather than the project's.
  QJsonObject workbench;
  for (const char *key :
       {ProjectDatabase::LocationState, ProjectDatabase::DesktopState,
        ProjectDatabase::PathfinderState}) {
    const auto value = QJsonDocument::fromJson(state.value(QLatin1String(key)));
    if (value.isObject())
      workbench.insert(QLatin1String(key), value.object());
    else if (value.isArray())
      workbench.insert(QLatin1String(key), value.array());
  }
  if (const auto error = ProjectDatabase::writeProjectFile(
          filePath_, ProjectDatabase::WorkbenchSuffix,
          QJsonDocument(workbench));
      !error.isEmpty())
    emit message(error, 1);
}

void Session::saveBookmarks(const QJsonArray &rows) {
  if (!loaded_ || readOnly())
    return;
  if (const auto error = ProjectDatabase::writeProjectFile(
          filePath_, ProjectDatabase::BookmarksSuffix,
          QJsonDocument(ProjectDatabase::bookmarkFile(rows)));
      !error.isEmpty()) {
    setError(error);
    return;
  }
  if (openedFromDatabase_) {
    markDatabaseDirty();
    emit stateChanged();
  }
}

void Session::syncProject() {
  if (!loaded_ || opening_ || !transition_.isEmpty())
    return;
  QMetaObject::invokeMethod(
      projectWatcher_,
      [watcher = projectWatcher_, input = filePath_,
       generation = projectWatchGeneration_] {
        watcher->read(input, generation);
      },
      Qt::QueuedConnection);
}

void Session::takeProjectFiles(const QHash<QString, QByteArray> &files) {
  const auto before = std::exchange(projectFiles_, files);
  if (projectFiles_ == before && !before.isEmpty())
    return;
  if (!before.isEmpty() &&
      projectFiles_.value(QLatin1String(ProjectDatabase::BookmarksSuffix)) !=
          before.value(QLatin1String(ProjectDatabase::BookmarksSuffix)))
    emit projectFileChanged(QLatin1String(ProjectDatabase::BookmarksSuffix));
  // A read-only project follows the writer's files as they are.
  if (readOnly()) {
    if (!before.isEmpty())
      command(QStringLiteral("reload"), {}, {});
    return;
  }
  if (!capabilities_.contains(QStringLiteral("project_sync")))
    return;
  command(
      QStringLiteral("project_sync"), {},
      [this](const QJsonObject &result) {
        if (!result.value("changed").toBool())
          return;
        refreshHistory();
        if (result.value("history_only").toBool())
          return;
        emit functionsChanged();
        const qint64 kept = result.value("comments_kept").toInteger();
        emit message(
            kept ? tr("The project's files changed on disk and were loaded; "
                      "undo starts here. Unsaved comments kept on top: %1")
                       .arg(kept)
                 : tr("The project's files changed on disk and were loaded; "
                      "undo starts here."),
            0);
      },
      [this](const QString &code, const QString &) {
        if (code == QLatin1String("input_changed"))
          emit message(tr("The input file changed on disk; reload it to "
                          "continue editing."),
                       1);
      });
}

void Session::recordDebugChoices(bool loadedNow) {
  if (!loaded_ || readOnly())
    return;
  const QDir folder = QFileInfo(filePath_).dir();
  const QJsonObject chosen[] = {loadOptions_.pdb, loadOptions_.dwarf,
                                loadOptions_.map, loadOptions_.symbols};
  QJsonObject choices;
  for (std::size_t i = 0; i < std::size(DebugChoices); ++i)
    if (!chosen[i].isEmpty())
      choices.insert(QLatin1String(DebugChoices[i].Key),
                     withRelativePath(chosen[i], folder));
  if (choices.isEmpty())
    return;
  // The same choices leave the file, and an opened database, as they are.
  if (const auto saved = ProjectDatabase::readProjectFile(
          filePath_, ProjectDatabase::DebugFilesSuffix);
      saved && saved->object() == choices)
    return;
  if (const auto error = ProjectDatabase::writeProjectFile(
          filePath_, ProjectDatabase::DebugFilesSuffix, QJsonDocument(choices));
      !error.isEmpty()) {
    emit message(error, 1);
    return;
  }
  // A database written before projects kept their debug files still names
  // the choices it opened with; only a newly loaded file makes it out of
  // date.
  if (openedFromDatabase_ && loadedNow) {
    markDatabaseDirty();
    emit stateChanged();
  }
}

bool Session::acceptsEdit(std::optional<quint64> epoch) {
  if (!loaded_)
    return false;
  if (epoch && *epoch != queries_.sessionEpoch()) {
    emit message(tr("The edit was prepared for a session that is no longer "
                    "open and was not applied."),
                 1);
    return false;
  }
  if (!transition_.isEmpty()) {
    emit message(tr("Edits are paused while the pending save, open or close "
                    "completes."),
                 1);
    return false;
  }
  return true;
}

void Session::editBytePatch(const QString &operation,
                            const QJsonObject &request, quint64 epoch,
                            std::function<void()> done, Failure failed) {
  if ((operation != "patch_apply" && operation != "patch_revert") ||
      !keepsBytePatches() || !acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  command(
      operation, request,
      [this, operation, request, done](const QJsonObject &result) {
        const auto address = result.value("address").toString();
        if (!result.value("saved").toBool()) {
          emit message(tr("Patch at %1 made no changes.").arg(address), 0);
        } else if (operation == "patch_revert") {
          emit message(
              tr("Restored original bytes at %1 (%2 ranges).")
                  .arg(address)
                  .arg(std::max(1,
                                int(request.value("ranges").toArray().size()))),
              0);
        } else {
          auto text =
              tr("Applied patch at %1 (bytes: %2): %3 → %4")
                  .arg(address)
                  .arg(result.value("size").toInteger())
                  .arg(patchLogBytes(result.value("original").toString()),
                       patchLogBytes(result.value("current").toString()));
          const auto before = patchLogInstructions(result, "covers");
          const auto after = patchLogInstructions(result, "decoded");
          if (!before.isEmpty() && !after.isEmpty())
            text += '\n' + tr("Instructions: %1 → %2").arg(before, after);
          emit message(text, 0);
        }
        refreshHistory();
        emit functionsChanged();
        if (done)
          done();
      },
      std::move(failed));
}

void Session::editDataPresentation(const QString &operation,
                                   const QJsonObject &request, quint64 epoch) {
  if ((operation != "item_define" && operation != "operand_format") ||
      !acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  command(operation, request,
          [this](const QJsonObject &) { refreshHistory(); });
}

void Session::defineItem(Address address, const QString &action,
                         std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  // Like a rename, a data item commits at once over saved comments.
  if (commentsStaged())
    commitComments();
  command(
      QStringLiteral("item_define"),
      {{"address", hexAddress(address)}, {"action", action}},
      [this, address, action](const QJsonObject &result) {
        refreshHistory();
        // The item the cursor was in starts at the address answered.
        const auto at = displayAddress(
            addressValue(result.value("address")).value_or(address));
        if (!result.value("saved").toBool())
          emit message((action == QLatin1String("code")
                            ? tr("An instruction is already defined at %1")
                            : tr("The bytes at %1 are already undefined"))
                           .arg(at),
                       0);
        else if (action == QLatin1String("undefine"))
          emit message(tr("Undefined the item at %1").arg(at), 0);
        else
          emit message(
              tr("Defined %1 at %2").arg(result.value("kind").toString(), at),
              0);
      });
}

void Session::formatOperand(Address address, std::optional<int> operand,
                            const QString &action,
                            std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  // Like a rename, an operand format commits at once over saved comments.
  if (commentsStaged())
    commitComments();
  QJsonObject payload{{"address", hexAddress(address)}, {"action", action}};
  if (operand)
    payload.insert(QStringLiteral("operand"), *operand);
  command(QStringLiteral("operand_format"), payload,
          [this](const QJsonObject &) { refreshHistory(); });
}

void Session::formatOperandStruct(Address address, std::optional<int> operand,
                                  const QString &type, qint64 delta,
                                  const QStringList &others,
                                  std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  // The worker takes 63 other instructions in a step; more go on in steps
  // of their own.
  constexpr int Step = 63;
  QJsonObject payload{{"address", hexAddress(address)},
                      {"action", QStringLiteral("struct")},
                      {"type", type},
                      {"delta", delta}};
  if (operand)
    payload.insert(QStringLiteral("operand"), *operand);
  if (!others.isEmpty())
    payload.insert(QStringLiteral("also"),
                   QJsonArray::fromStringList(others.mid(0, Step)));
  const QStringList rest = others.mid(Step);
  command(QStringLiteral("operand_format"), payload,
          [this, type, delta, rest,
           count = int(others.size()) + 1](const QJsonObject &) {
            refreshHistory();
            emit message(
                tr("Showed %n operands as members of %1", "", count).arg(type),
                0);
            // The rest go on in steps of their own, each with its first
            // instruction leading.
            for (qsizetype at = 0; at < rest.size(); at += Step + 1)
              if (const auto next = addressValue(rest.at(at))) {
                QJsonObject more{{"address", hexAddress(*next)},
                                 {"action", QStringLiteral("struct")},
                                 {"type", type},
                                 {"delta", delta}};
                const QStringList also = rest.mid(at + 1, Step);
                if (!also.isEmpty())
                  more.insert(QStringLiteral("also"),
                              QJsonArray::fromStringList(also));
                command(QStringLiteral("operand_format"), more,
                        [this](const QJsonObject &) { refreshHistory(); });
              }
          });
}

void Session::createFunction(Address address, std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  // Like a rename, a function edit commits at once over saved comments.
  if (commentsStaged())
    commitComments();
  command(QStringLiteral("function_create"), {{"address", hexAddress(address)}},
          [this, address](const QJsonObject &) {
            refreshHistory();
            emit message(
                tr("Created a function at %1").arg(displayAddress(address)), 0);
          });
}

void Session::deleteFunction(Address entry, std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  command(QStringLiteral("function_delete"), {{"address", hexAddress(entry)}},
          [this, entry](const QJsonObject &) {
            refreshHistory();
            emit message(
                tr("Deleted the function at %1").arg(displayAddress(entry)), 0);
          });
}

void Session::editFunction(Address entry, const QJsonObject &attributes,
                           std::optional<quint64> epoch) {
  if (attributes.isEmpty() || !acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  command(QStringLiteral("function_edit"),
          {{"address", hexAddress(entry)}, {"attributes", attributes}},
          [this, entry](const QJsonObject &) {
            refreshHistory();
            emit message(
                tr("Edited the function at %1").arg(displayAddress(entry)), 0);
          });
}

void Session::rename(Address function, const QString &name,
                     std::optional<quint64> epoch, std::function<void()> then) {
  if (name.trimmed().isEmpty() || !acceptsEdit(epoch))
    return;
  // A rename commits at once, and the worker refuses it over staged comments;
  // commit them first so the rename never discards or blocks on them.
  if (commentsStaged())
    commitComments();
  // A rename no command waits ahead of leaves as it is enqueued, and the
  // views hear of it while the worker reads it.
  const bool leaves = !queries_.hasCommands();
  Failure refused;
  if (leaves)
    refused = [this, function, name](const QString &, const QString &) {
      emit renameRefused(function, name.trimmed());
    };
  command(
      QStringLiteral("rename"),
      {{"address", hexAddress(function)}, {"name", name.trimmed()}},
      [this, function, name, then = std::move(then)](const QJsonObject &) {
        refreshHistory();
        emit renamed(function, name.trimmed());
        emit message(tr("Renamed %1 to %2")
                         .arg(displayAddress(function), name.trimmed()),
                     0);
        if (then)
          then();
      },
      std::move(refused), {}, leaves);
  if (leaves)
    emit renaming(function, name.trimmed());
}

void Session::prepareCodeName(const QJsonObject &edit, quint64 epoch) {
  if (!acceptsEdit(epoch) ||
      !capabilities_.contains(QStringLiteral("code_edit_prepare")))
    return;
  read(QStringLiteral("code_edit_prepare"), edit, this, {},
       [](const QString &, const QString &) {});
}

void Session::editCode(const QJsonObject &edit, quint64 epoch) {
  if (!acceptsEdit(epoch))
    return;
  if (commentsStaged())
    commitComments();
  command(QStringLiteral("code_edit"), edit,
          [this](const QJsonObject &) { refreshHistory(); });
}

void Session::setComment(Address address, const QString &text,
                         std::optional<quint64> epoch) {
  if (!acceptsEdit(epoch))
    return;
  // An edit sent before the reply comes commits it first all the same.
  ++pendingComments_;
  command(
      QStringLiteral("annotation_set"),
      {{"address", hexAddress(address)}, {"text", text}},
      [this, address, text](const QJsonObject &) {
        --pendingComments_;
        dirty_ = true;
        refreshHistory();
        emit commented(address, text);
      },
      [this](const QString &, const QString &) { --pendingComments_; });
}

void Session::publishReview(const QJsonObject &review, bool undo, quint64 epoch,
                            const QString &expected, std::function<void()> done,
                            Failure failed) {
  if (!acceptsEdit(epoch) || expected.isEmpty() || expected != revision() ||
      dirty() || commentsStaged() || queries_.hasCommands() ||
      openedFromDatabase())
    return failed("stale_revision", {});
  QJsonObject payload{{"review_id", review["id"]},
                      {"state_revision", review["state"]}};
  if (undo)
    payload["limit"] = 1;
  else {
    payload["address"] = review["address"];
    payload["name"] = review["after"];
    payload["review_hash"] = review["digest"];
  }
  command(
      undo ? "undo" : "rename", payload,
      [this, done, undo, review](const QJsonObject &) {
        refreshHistory();
        if (!undo)
          emit renamed(*addressValue(review["address"]),
                       review["after"].toString());
        done();
      },
      std::move(failed), expected);
}

void Session::undo() {
  if (!canUndo()) {
    // The history of an edit just made is still being read.
    stepWanted_ = historyReads_ > 0 ? Step::Undo : Step::None;
    return;
  }
  stepWanted_ = Step::None;
  // A step past staged comments commits them first, as an edit does.
  command(
      QStringLiteral("undo"), {{"commit_staged", true}, {"limit", 1}},
      [this](const QJsonObject &payload) {
        emit message(
            tr("Undid edit at %1.").arg(payload.value("address").toString()),
            0);
        history_ = payload;
        emit historyChanged();
      });
}

void Session::redo() {
  if (!canRedo()) {
    stepWanted_ = historyReads_ > 0 ? Step::Redo : Step::None;
    return;
  }
  stepWanted_ = Step::None;
  command(
      QStringLiteral("redo"), {{"commit_staged", true}, {"limit", 1}},
      [this](const QJsonObject &payload) {
        emit message(
            tr("Redid edit at %1.").arg(payload.value("address").toString()),
            0);
        history_ = payload;
        emit historyChanged();
      });
}

void Session::loadSignatures(const QString &path, bool tree) {
  if (!loaded_)
    return;
  command(QStringLiteral("signatures_load"),
          {{"path", path}, {"mode", tree ? "auto" : "file"}},
          [this](const QJsonObject &payload) {
            emit message(tr("Signature pack applied: %1 byte matches")
                             .arg(payload.value("byte_matches").toInt()),
                         0);
          });
}

void Session::loadBundledSignatures() {
  if (!loaded_) {
    setError(tr("Open a file before applying bundled signatures"));
    return;
  }
  const auto tree = bundledSignatureTree();
  // A build without the signatures submodule stages no tree, which would
  // load nothing and report no matches.
  if (!QFileInfo(tree).isDir()) {
    setError(tr("No bundled signature folder at %1")
                 .arg(QDir::toNativeSeparators(tree)));
    return;
  }
  emit message(tr("Applying bundled signatures from %1")
                   .arg(QDir::toNativeSeparators(tree)),
               0);
  loadSignatures(tree, true);
}

QString Session::bundledSignatureTree() {
  const QString exeDir = QCoreApplication::applicationDirPath();
  const auto query = neverd::sigs::SignatureTreeQuery::forExecutable(
      neverd::pathFromUTF8(exeDir.toStdString()));
  auto tree = neverd::sigs::resolveSignatureTree(query);
  if (!tree.empty() && QFileInfo(QString::fromStdString(neverd::pathToUTF8(tree))).isDir())
    return QString::fromStdString(neverd::pathToUTF8(tree));
  // Packaged layouts keep the tree beside the programs (bin/signature), one
  // level up, or in the application bundle's Resources.
  const QDir dir(exeDir);
  const QStringList candidates{
      dir.filePath(QStringLiteral("signature")),
      dir.filePath(QStringLiteral("../signature")),
      dir.filePath(QStringLiteral("../bin/signature")),
      dir.filePath(QStringLiteral("../Resources/signature")),
      dir.filePath(QStringLiteral("signatures")),
  };
  for (const auto &candidate : candidates)
    if (QFileInfo(candidate).isDir())
      return QDir::cleanPath(candidate);
  if (tree.empty())
    tree = neverd::sigs::signatureInstallDirectory(query);
  return QString::fromStdString(neverd::pathToUTF8(tree));
}

void Session::declinePdb() {
  if (!loaded_)
    return;
  loadOptions_.pdb = {{"mode", "none"}};
  metadata_.insert(QStringLiteral("pdb"), loadOptions_.pdb);
  metadata_.remove(QStringLiteral("pdb_download"));
  recordDebugChoices(true);
  emit stateChanged();
}

void Session::loadPdb(const QJsonObject &selection) {
  if (!loaded_ || !loadsPdbFiles())
    return;
  command(QStringLiteral("pdb_load"), selection,
          [this](const QJsonObject &result) {
            loadOptions_.pdb = {{"path", result.value("path")},
                                {"mode", result.value("mode")},
                                {"stamp", result.value("stamp")}};
            functionCount_ =
                result.value("function_count").toInteger(functionCount_);
            metadata_.insert(QStringLiteral("debug_info"), result);
            metadata_.insert(QStringLiteral("pdb"), loadOptions_.pdb);
            metadata_.remove(QStringLiteral("pdb_download"));
            recordDebugChoices(true);
            emit functionsChanged();
            emit stateChanged();
            reportPdb(result);
          });
}

void Session::loadMap(const QJsonObject &selection) {
  if (!loaded_ || !loadsMapFiles())
    return;
  command(QStringLiteral("map_load"), selection,
          [this](const QJsonObject &result) {
            loadOptions_.map = {{"path", result.value("path")},
                                {"mode", result.value("mode")},
                                {"stamp", result.value("stamp")}};
            functionCount_ =
                result.value("function_count").toInteger(functionCount_);
            metadata_.insert(QStringLiteral("debug_info"),
                             result.value("debug_info"));
            metadata_.insert(QStringLiteral("map"), loadOptions_.map);
            recordDebugChoices(true);
            emit functionsChanged();
            emit stateChanged();
            reportMaps(result.value("debug_info").toObject());
          });
}

void Session::loadDwarf(const QJsonObject &selection) {
  if (!loaded_ || !loadsDwarfFiles())
    return;
  command(QStringLiteral("dwarf_load"), selection,
          [this](const QJsonObject &result) {
            loadOptions_.dwarf = {{"path", result.value("path")},
                                  {"stamp", result.value("stamp")}};
            functionCount_ =
                result.value("function_count").toInteger(functionCount_);
            metadata_.insert(QStringLiteral("debug_info"),
                             result.value("debug_info"));
            metadata_.insert(QStringLiteral("dwarf"), loadOptions_.dwarf);
            recordDebugChoices(true);
            emit functionsChanged();
            emit stateChanged();
            emit message(tr("DWARF loaded: %1")
                             .arg(QDir::toNativeSeparators(
                                 result.value("path").toString())),
                         0);
          });
}

void Session::reportMaps(const QJsonObject &debug) {
  for (const auto &value : debug.value("files").toArray()) {
    const auto file = value.toObject();
    if (file.value("kind").toString() != QLatin1String("map"))
      continue;
    const QString path =
        QDir::toNativeSeparators(file.value("path").toString());
    const qint64 names = file.value("names").toInteger();
    if (file.value("match").toString() == QLatin1String("mismatch"))
      emit message(
          tr("MAP loaded unchecked: %1 (%2 names added, of another build)")
              .arg(path)
              .arg(names),
          1);
    else
      emit message(tr("MAP loaded: %1 (%2 names added)").arg(path).arg(names),
                   0);
  }
}

void Session::reportPdb(const QJsonObject &result) {
  emit message(
      (result.value("verified").toBool()
           ? tr("PDB loaded: %1 (%2 names, identity verified)")
       : result.value("mode").toString() == QLatin1String("analysis")
           ? tr("PDB loaded for analysis: %1 (%2 names, user confirmed, "
                "identity unverified)")
           : tr("PDB display names imported: %1 (%2 names, unverified)"))
          .arg(QDir::toNativeSeparators(result.value("path").toString()))
          .arg(result.value("name_count").toInteger()),
      result.value("verified").toBool() ? 0 : 1);
}

void Session::declareTypes(const QString &language, const QString &source,
                           Reply done, Failure failed) {
  // Like a rename, a declaration commits at once over saved comments, and
  // undo takes it away again.
  if (commentsStaged())
    commitComments();
  command(
      QStringLiteral("local_types_declare"),
      {{"language", language}, {"source", source}},
      [this, done = std::move(done)](const QJsonObject &payload) {
        refreshHistory();
        if (done)
          done(payload);
      },
      std::move(failed));
}

void Session::forgetTypes(const QStringList &names, Reply done,
                          Failure failed) {
  if (commentsStaged())
    commitComments();
  command(
      QStringLiteral("local_types_forget"),
      {{"names", QJsonArray::fromStringList(names)}},
      [this, done = std::move(done)](const QJsonObject &payload) {
        refreshHistory();
        if (done)
          done(payload);
      },
      std::move(failed));
}

void Session::setTypeLibraries(const QStringList &added,
                               const QStringList &removed, Reply done,
                               Failure failed) {
  command(QStringLiteral("type_libraries_set"),
          {{"added", QJsonArray::fromStringList(added)},
           {"removed", QJsonArray::fromStringList(removed)}},
          std::move(done), std::move(failed));
}

void Session::setStringOptions(const QStringList &encodings,
                               const QString &preferred, int minLength) {
  QSettings settings;
  settings.setValue(StringEncodingsKey, encodings);
  settings.setValue(StringPreferredKey, preferred);
  settings.setValue(StringMinLengthKey, minLength);
  applyStringOptions(true);
}

bool Session::stringOptionsNeedMigration() const {
  const QSettings settings;
  return settings.contains(StringEncodingsKey) &&
         !settings.contains(StringPreferredKey);
}

void Session::migrateStringOptions(const QJsonArray &encodings) {
  QSettings settings;
  const auto saved = settings.value(StringEncodingsKey).toStringList();
  QStringList names;
  QString preferred;
  for (const auto &value : encodings) {
    const auto encoding = value.toObject();
    const auto name = encoding.value("name").toString();
    const bool legacy = encoding.value("legacy").toBool();
    if (legacy && saved.contains(name))
      preferred = name;
    if ((!legacy && saved.contains(name)) || encoding.value("default").toBool())
      names.append(name);
  }
  if (names.isEmpty())
    return;
  settings.setValue(StringEncodingsKey, names);
  settings.setValue(StringPreferredKey, preferred);
}

void Session::applyStringOptions(bool announce) {
  const QSettings settings;
  if (!settings.contains(StringEncodingsKey))
    return;
  const auto encodings = settings.value(StringEncodingsKey).toStringList();
  const auto preferred = settings.value(StringPreferredKey).toString();
  const int minLength = settings.value(StringMinLengthKey).toInt();
  QJsonObject payload{{"encodings", QJsonArray::fromStringList(encodings)}};
  if (!preferred.isEmpty())
    payload.insert("preferred", preferred);
  if (minLength > 0)
    payload.insert("min_length", minLength);
  command(QStringLiteral("string_options"), payload,
          [this, announce](const QJsonObject &options) {
            if (!announce)
              return;
            QStringList names;
            for (const auto &name : options.value("encodings").toArray())
              names.append(name.toString());
            const auto first = options.value("preferred").toString();
            const int columns = options.value("min_length").toInt();
            emit message(first.isEmpty()
                             ? tr("Strings: %1, at least %2 columns")
                                   .arg(names.join(QStringLiteral(", ")))
                                   .arg(columns)
                             : tr("Strings: %1, %2 first, at least %3 columns")
                                   .arg(names.join(QStringLiteral(", ")), first)
                                   .arg(columns),
                         0);
            emit stringOptionsChanged();
          });
}

void Session::analyzeWholeProgram() {
  if (!loaded_)
    return;
  emit message(tr("Whole-program analysis started; views stay available."), 0);
  command(QStringLiteral("analyze"), {}, [this](const QJsonObject &payload) {
    metadata_ = payload;
    emit message(tr("Whole-program analysis finished"), 0);
  });
}

void Session::cancelReads() {
  // Session bookkeeping and external (MCP) callers keep their replies.
  QSet<QObject *> keep{&reads_, &external_};
  analysis_.cancelReads(keep);
  // Retained analysis requests may still need a queued project snapshot.
  // A cancelled replica already removes its own snapshot subscription.
  keep.unite(analysis_.snapshotOwners());
  queries_.cancelReads(keep);
  emit readsCancelled();
  emit message(tr("Queued requests cancelled; a running engine call finishes "
                  "unless the worker is restarted."),
               1);
}

void Session::externalQuery(const QString &id, const QString &operation,
                            const QJsonObject &payload,
                            const QString &revision) {
  if (!connected_ || !loaded_) {
    emit externalResponse(
        id, {{"status", "error"},
             {"error", QJsonObject{{"code", "unavailable"},
                                   {"message", "No active project"}}}});
    return;
  }
  QueryService::QuerySpec spec{operation, payload};
  if (!revision.isEmpty()) {
    spec.policy = QueryService::QuerySpec::Exact;
    spec.expectedRevision = revision;
  }
  auto &service = AnalysisService::handles(operation)
                      ? analysis_.externalQueries()
                      : queries_;
  service.subscribe(std::move(spec), &external_,
                    [this, id](const QJsonObject &response) {
                      emit externalResponse(id, response);
                    });
}

void Session::publishSelection(Address address, std::optional<Address> function,
                               const QString &view) {
  QJsonObject next{{"address", hexAddress(address)},
                   {"view", view},
                   {"project_id", queries_.projectId()},
                   {"revision", queries_.revision()},
                   {"loaded", loaded_}};
  if (function)
    next.insert("function_address", hexAddress(*function));
  if (next == selection_)
    return;
  selection_ = next;
  emit selectionChanged(selection_);
}

void Session::refreshContributions() {
  read(
      QStringLiteral("contributions"), {}, &reads_,
      [this](const QJsonObject &payload) {
        contributions_ = payload.value("items").toArray();
        emit contributionsChanged();
      },
      [](const QString &, const QString &) {});
}

void Session::registerContributions(const QString &manifestPath) {
  command(QStringLiteral("contribution_register"), {{"path", manifestPath}},
          [this](const QJsonObject &payload) {
            contributions_ = payload.value("items").toArray();
            emit contributionsChanged();
          });
}

void Session::unregisterContributions(const QString &nameSpace) {
  command(QStringLiteral("contribution_unregister"), {{"namespace", nameSpace}},
          [this](const QJsonObject &payload) {
            contributions_ = payload.value("items").toArray();
            emit contributionsChanged();
          });
}

void Session::executeContribution(const QString &id,
                                  std::optional<Address> address) {
  QJsonObject payload{{"id", id}};
  if (address)
    payload.insert("address", hexAddress(*address));
  // Contributions are declarative reads; they never mutate the project.
  read(QStringLiteral("contribution_execute"), payload, &reads_,
       [this](const QJsonObject &result) { emit contributionResult(result); });
}

bool Session::hasBytePatch(Address address, Address size) const {
  if (!size)
    return false;
  auto it = std::lower_bound(
      patchRanges_.begin(), patchRanges_.end(), address,
      [](const auto &range, Address at) { return range.first < at; });
  if (it != patchRanges_.end() && it->first - address < size)
    return true;
  if (it == patchRanges_.begin())
    return false;
  --it;
  return address - it->first < it->second;
}
void Session::refreshBytePatches() {
  if (!loaded_ || !keepsBytePatches()) {
    if (!patchRanges_.isEmpty()) {
      patchRanges_.clear();
      emit bytePatchesChanged();
    }
    return;
  }
  const auto before = revision();
  const auto opened = epoch();
  read("patches", {{"ranges_only", true}}, this,
       [this, before, opened](const QJsonObject &rows) {
         if (before != revision() || opened != epoch())
           return;
         decltype(patchRanges_) ranges;
         for (const auto &value : rows.value("items").toArray()) {
           const auto row = value.toObject();
           const auto at = parseAddress(row.value("address").toString());
           const auto size = row.value("size").toInteger();
           if (at && size > 0)
             ranges.append({*at, Address(size)});
         }
         std::sort(ranges.begin(), ranges.end());
         if (ranges == patchRanges_)
           return;
         patchRanges_ = std::move(ranges);
         emit bytePatchesChanged();
       });
}

void Session::addAnalysisSection(const QJsonObject &description, Reply done,
                                 Failure failed, QString expectedRevision) {
  command(QStringLiteral("analysis_section_add"), description, std::move(done),
          std::move(failed), std::move(expectedRevision));
}
void Session::removeAnalysisSection(const QString &name, Reply done,
                                    Failure failed) {
  command(QStringLiteral("analysis_section_remove"), {{"name", name}},
          std::move(done), std::move(failed));
}

} // namespace neverd::gui
