#include "AnalysisService.h"

#include "../ResourceLimits.h"
#include "CodeView.h"

#include <QJsonArray>
#include <QTimer>
#include <utility>

namespace neverd::gui {
namespace {
/// What the analysis reads ask of the owner serves a view someone waits for:
/// it goes ahead of the owner's ordinary reads, as a listing's own page does.
QueryService::QuerySpec visible(QString operation, QJsonObject payload) {
  return {std::move(operation),
          std::move(payload),
          QueryService::QuerySpec::Latest,
          {},
          QueryService::QuerySpec::Visible};
}
} // namespace

AnalysisService::AnalysisService(QueryService &owner, QString workerPath,
                                 QObject *parent)
    : QObject(parent), owner_(owner),
      queries_([this](const QString &op, const QJsonObject &payload,
                      const QString &) { return send(op, payload); }),
      workerPath_(std::move(workerPath)) {
  connect(&owner_, &QueryService::contextChanged, this,
          &AnalysisService::reset);
  connect(&owner_, &QueryService::followed, this, &AnalysisService::take);
  connect(&queries_, &QueryService::givenRead, this,
          &AnalysisService::tookGiven);
  // Once the edit has its own answer, a read that took its page is no read
  // on its way any more (tookGiven).
  connect(&owner_, &QueryService::pendingChanged, this, [this] {
    if (tookSince_ && !owner_.answeringCommand())
      tookSince_ = false;
  });
  connect(&client_, &EngineClient::message, this, &AnalysisService::receive);
  connect(&client_, &EngineClient::diagnostic, this,
          &AnalysisService::diagnostic);
  connect(&client_, &EngineClient::failure, this, [this](const QString &text) {
    // Rendering ahead visits every function, and one the worker cannot survive
    // would end every replica of this project the same way.
    renderCrashProject_ = queries_.projectId();
    fail(QStringLiteral("analysis_failed"), text);
  });
  connect(&client_, &EngineClient::stopped, this, [this] {
    ready_ = false;
    refreshingNames_ = false;
    abandoned_.clear();
    renderAheadState_.clear();
    if (!active_.isEmpty())
      fail(QStringLiteral("analysis_failed"), tr("Analysis worker stopped."));
  });
  queries_.resetReadContext(owner_.projectId(), owner_.revision());
}

AnalysisService::~AnalysisService() {
  disconnect(&client_, nullptr, this, nullptr);
  owner_.unsubscribeOwner(this);
}

bool AnalysisService::handles(const QString &operation) {
  return operation == QLatin1String("prepare_views") ||
         operation == QLatin1String("instruction_ir") ||
         operation == QLatin1String("decompile") ||
         operation == QLatin1String("cfg") ||
         operation == QLatin1String("cfg_summary") ||
         operation == QLatin1String("cfg_viewport") ||
         operation == QLatin1String("computed_strings") ||
         operation == QLatin1String("computed_strings_step");
}

void AnalysisService::stopWorker() {
  ++serial_;
  forgetKeptRequests();
  if (snapshotRequest_)
    owner_.unsubscribe(std::exchange(snapshotRequest_, 0));
  wire_.clear();
  abandoned_.clear();
  restore_.clear();
  warmTypeLibraries_ = false;
  fastPrepared_ = false;
  fastPreparing_.clear();
  ready_ = false;
  startingReplica_ = false;
  refreshingNames_ = false;
  summariesReady_ = false;
  snapshot_ = {};
  client_.stop();
}

void AnalysisService::reset() {
  // The replica takes a change of names or comments in place, and refuses any
  // other (receive), which restores a fresh one.
  const bool retain = (ready_ || refreshingNames_) && updatesNames_ &&
                      queries_.projectId() == owner_.projectId();
  active_.clear();
  publishedVirtualCalls_.clear();
  tookSince_ = false;
  // The fast text names the functions: the state a change of them leaves is
  // read again, once the replica has done with any read for the one before.
  fastPrepared_ = false;
  preparedRead_.reset();
  preparedDeclaration_.clear();
  forgetKeptRequests();
  if (retain) {
    ++serial_;
    ready_ = false;
    refreshingNames_ = true;
    // What it is still answering belongs to the state before this change, and
    // the next update replaces any it is taking.
    if (snapshotRequest_)
      owner_.unsubscribe(std::exchange(snapshotRequest_, 0));
    startingReplica_ = false;
    restore_.clear();
    abandonRunningRead();
    snapshot_ = {};
  } else
    stopWorker();
  // Another project's owner gave none of the pages its views will keep, and
  // its store holds none of this one's renders.
  if (queries_.projectId() != owner_.projectId()) {
    ownerPages_.clear();
    keptBefore_ = KeptState::Unknown;
  }
  queries_.resetReadContext(owner_.projectId(), owner_.revision());
  // The pages the owner read with the edit that made this change (take): the
  // views that show them ask for them now.
  for (const auto &page : std::exchange(carried_, {}))
    give(page);
}

void AnalysisService::abandonRunningRead() {
  if (wire_.isEmpty())
    return;
  abandoned_ = std::exchange(wire_, {});
  restartAfterAbandonedRead(abandoned_);
}

void AnalysisService::restartAfterAbandonedRead(const QString &read) {
  namespace limits = ::neverd::limits::gui;
  const auto grace = std::max<qint64>(
      limits::kAnalysisAbandonedReadMinimumMilliseconds,
      limits::kAnalysisAbandonedReadRestores * restoreMilliseconds_);
  QTimer::singleShot(grace, this, [this, read] {
    if (abandoned_ != read)
      return;
    // The fast text is read only while no read runs, so this one waits
    // behind that read still, which starting over would only lose.
    if (!fastPreparing_.isEmpty()) {
      restartAfterAbandonedRead(read);
      return;
    }
    // Starting over costs less than this read still may.
    const QString waiting = std::exchange(active_, {});
    stopWorker();
    active_ = waiting;
    requestSnapshot();
  });
}

QString AnalysisService::send(const QString &operation,
                              const QJsonObject &payload) {
  const QString id = QString::number(++next_);
  if (operation == QLatin1String("cancel")) {
    if (payload.value("request_id").toString() == active_) {
      // Filtering/scrolling retires a cheap table read, not its accumulated
      // catalogue. Its terminal reply still releases the dispatch barrier;
      // QueryService already detached the old page's subscribers.
      if (operation_ == QLatin1String("computed_strings") && ready_)
        return id;
      const QString cancelled = std::exchange(active_, {});
      const QString op = operation_;
      abandonRunningRead();
      QTimer::singleShot(0, this, [this, cancelled, op] {
        queries_.receive({{"type", "response"},
                          {"request_id", cancelled},
                          {"operation", op},
                          {"status", "cancelled"}});
      });
    }
    return id;
  }
  active_ = id;
  operation_ = operation;
  payload_ = payload;
  const auto serial = serial_;
  // Sender replies must be asynchronous, including validation failures.
  QTimer::singleShot(0, this, [this, serial, id] {
    if (serial != serial_ || id != active_)
      return;
    if (!handles(operation_)) {
      fail(QStringLiteral("unsupported"),
           tr("Only analysis reads are allowed."));
      return;
    }
    const bool useKept = ownerReadsKept_ && !payload_.value("refresh").toBool();
    if (ready_) {
      // A page the owner gave names the document the owner kept, which the
      // replica would read whole: the owner answers for it while it keeps
      // it.  A graph stays with the replica.
      if (useKept && operation_ == QLatin1String("decompile") &&
          (keptState_ == KeptState::Whole ||
           ownerPages_.contains(payload_.value("if_none_match").toString()))) {
        askOwner();
        return;
      }
      dispatch();
      return;
    }
    if (useKept && (operation_ == QLatin1String("decompile") ||
                    operation_ == QLatin1String("cfg_summary") ||
                    operation_ == QLatin1String("cfg_viewport"))) {
      readKept();
      return;
    }
    requestSnapshot();
  });
  return id;
}

void AnalysisService::readKept() {
  // A page the owner gave is the owner's to answer for: it keeps it.
  const auto named = payload_.value("if_none_match").toString();
  const bool ownerPage = !named.isEmpty() && ownerPages_.contains(named);
  // Otherwise part of the renders leaves a job to go on with, whatever this
  // read finds, as the owner said last while it is asked again.
  const bool part =
      !ownerPage &&
      (keptState_ == KeptState::Part ||
       ((keptState_ == KeptState::Unknown || keptState_ == KeptState::Asked) &&
        keptBefore_ == KeptState::Part));
  if (part)
    requestSnapshot();
  // A page a replica gave is the replica's to read again: the owner would give
  // a document of its own whole, or none.
  if (!part || snapshotBlocked_ || operation_ != QLatin1String("decompile") ||
      named.isEmpty())
    askOwner();
  // What the store holds says only whether a replica starts beside the owner's
  // answer, so the owner, which answers one request at a time, answers the read
  // first.
  askKeptState();
}

bool AnalysisService::canRenderAhead() const {
  return rendersAhead_ && owner_.projectId() != renderCrashProject_ &&
         SourceDefaults::options(QStringLiteral("source")).isEmpty();
}

void AnalysisService::startIdleRenders(const QJsonObject &openingSnapshot) {
  if (!ownerReadsKept_ || snapshotBlocked_ || replicaStarted() ||
      !canRenderAhead())
    return;
  if (keptState_ == KeptState::Unknown && !openingSnapshot.isEmpty()) {
    // Only a complete render store with an expensive warm page supplies this
    // snapshot. It belongs to this open reply and is never used after an edit.
    keptBefore_ = keptState_ = KeptState::Whole;
    startingReplica_ = true;
    restoreSnapshot(openingSnapshot);
    return;
  }
  askKeptState(/*forIdlePreparation=*/true);
}

void AnalysisService::askKeptState(bool forIdlePreparation) {
  if (keptState_ != KeptState::Unknown)
    return;
  keptState_ = KeptState::Asked;
  const auto serial = serial_;
  keptStateRequest_ = owner_.subscribe(
      visible(QStringLiteral("kept_renders"), {}), this,
      [this, serial, forIdlePreparation](const QJsonObject &response) {
        if (serial != serial_)
          return;
        keptStateRequest_ = 0;
        if (forIdlePreparation &&
            response.value("status") != QLatin1String("ok")) {
          keptState_ = KeptState::Unknown;
          return;
        }
        keptState_ =
            response.value("payload").toObject().value("complete").toBool()
                ? KeptState::Whole
                : KeptState::Part;
        keptBefore_ = keptState_;
        // A completed store serves the first read in the owner. An expensive
        // preparation from an earlier run can overlap browsing in the replica.
        const bool warm =
            forIdlePreparation &&
            response.value("payload").toObject().value("warm_page").toBool();
        if (keptState_ == KeptState::Part || (warm && canRenderAhead()))
          startReplica();
      });
}

void AnalysisService::askOwner() {
  ++ownerReads_;
  auto payload = payload_;
  // The owner's queries name the pages they keep themselves (QueryService's
  // pump): the page this lane names would make each read a new one there,
  // which the owner then asks for whole.
  payload.remove(QStringLiteral("if_none_match"));
  payload.remove(QStringLiteral("page_delta"));
  payload["kept_only"] = true;
  const auto serial = serial_;
  if (keptRead_)
    owner_.unsubscribe(std::exchange(keptRead_, 0));
  keptRead_ = owner_.subscribe(
      visible(operation_, payload), this,
      [this, serial, read = active_](const QJsonObject &response) {
        if (serial != serial_)
          return;
        keptRead_ = 0;
        if (read != active_)
          return;
        if (response.value("status") == QLatin1String("ok")) {
          // The page the view keeps from here on is the owner's to answer
          // for.
          if (operation_ == QLatin1String("decompile"))
            ownerGave(response);
          // The owner's dispatcher says what the answer weighs.
          finish(response, owner_.deliveredBytes());
          return;
        }
        // A graph the owner has let go of is the query's to ask for again.
        if (response.value("error").toObject().value("code") ==
            QLatin1String("stale_layout")) {
          finish(response);
          return;
        }
        if (ready_)
          dispatch();
        else
          requestSnapshot();
      });
}

void AnalysisService::ownerGave(const QJsonObject &response) {
  const auto name =
      response.value("payload").toObject().value("etag").toString();
  if (name.isEmpty())
    return;
  if (ownerPages_.size() >= ::neverd::limits::gui::kAnalysisOwnerPageNames)
    ownerPages_.clear();
  ownerPages_.insert(name);
}

void AnalysisService::take(const QString &operation, const QJsonObject &payload,
                           const QString &was, const QJsonObject &response,
                           qint64 bytes) {
  // The owner reads for this dispatcher what it keeps (askOwner), under the
  // read's own payload and that word: only a page it gave so is one of these.
  if (!ownerReadsKept_ || operation != QLatin1String("decompile") ||
      was.isEmpty() || !ownerPages_.contains(was) ||
      !payload.value("kept_only").toBool())
    return;
  Carried page{operation, payload, ofTheOwner(response), response, bytes};
  page.read.remove(QStringLiteral("kept_only"));
  page.answer["operation"] = operation;
  if (give(page))
    return;
  // The owner says the page ahead of the change it came with: this
  // dispatcher's reads are those of the state before it until that is said
  // (reset), which gives the page then.
  if (response.value("revision").toString() == owner_.revision() &&
      response.value("project_id").toString() == owner_.projectId())
    carried_.append(std::move(page));
}

bool AnalysisService::give(const Carried &page) {
  if (!queries_.give({page.operation, page.read}, page.answer, page.bytes))
    return false;
  ownerGave(page.response);
  return true;
}

void AnalysisService::tookGiven() {
  ++pagesTaken_;
  // What a view's read leaves behind it where it goes to the owner.  One
  // made while the edit is still to be given its own answer was on its way
  // when the session, taking that answer's state in, said snapshots may be
  // taken, and a replica started or took the change then
  // (setSnapshotBlocked): so it does for this one.  And the owner is asked
  // what the store holds now (readKept), behind the reads the views make at
  // the change: nobody waits for that answer.
  if (owner_.answeringCommand())
    tookSince_ = true;
  const auto serial = serial_;
  QTimer::singleShot(0, this, [this, serial] {
    if (serial == serial_)
      askKeptState();
  });
}

void AnalysisService::forgetKeptRequests() {
  if (keptStateRequest_)
    owner_.unsubscribe(std::exchange(keptStateRequest_, 0));
  if (keptRead_)
    owner_.unsubscribe(std::exchange(keptRead_, 0));
  keptState_ = KeptState::Unknown;
}

void AnalysisService::setSnapshotBlocked(bool blocked,
                                         const QJsonObject &opening) {
  const bool wasBlocked = std::exchange(snapshotBlocked_, blocked);
  if (blocked)
    return;
  if (!opening.isEmpty() && !replicaStarted()) {
    startingReplica_ = true;
    restoreSnapshot(opening);
  }
  // A discovery-complete heartbeat can arrive while the owner is still
  // answering a kept read. Only a real unblock resumes a waiting read.
  if (wasBlocked)
    requestSnapshot();
  if (fastViews_ && !owner_.projectId().isEmpty())
    startReplica();
  // A view's read that took the page its edit's reply carried is no read on
  // its way, and leaves the same behind it.
  if (std::exchange(tookSince_, false))
    startReplica();
}

void AnalysisService::prepareRead(quint64 address, const QString &declaration) {
  preparedRead_ = address;
  preparedDeclaration_ = declaration;
  if (ready_)
    sendPreparedRead();
  else
    startReplica();
}

void AnalysisService::sendPreparedRead() {
  // One read the worker runs for nobody at a time: a declaration the dialog
  // reads while the last one renders waits for it, and a later one takes its
  // place, so the view after the edit waits for one render at most.
  if (!preparedRead_ || !abandoned_.isEmpty())
    return;
  const auto address = *std::exchange(preparedRead_, std::nullopt);
  const auto declaration = std::exchange(preparedDeclaration_, {});
  const auto at = QStringLiteral("0x") + QString::number(address, 16);
  // A worker that prepares no function renders no declaration ahead either.
  if (!declaration.isEmpty() && !preparesFunctions_)
    return;
  QJsonObject prepare{{"address", at}};
  if (!declaration.isEmpty())
    prepare.insert(QStringLiteral("declaration"), declaration);
  // It runs to its end as a read let go of does: a read sent meanwhile does not
  // ask for the revision it leaves.  A view would answer from what is kept, and
  // prepare nothing.
  abandoned_ =
      preparesFunctions_
          ? client_.request(QStringLiteral("prepare_function"), prepare)
          : client_.request(QStringLiteral("decompile"),
                            {{"address", at},
                             {"representation", QStringLiteral("source")},
                             {"source_options", QJsonObject{}},
                             {"offset", 0},
                             {"limit", 1}});
}

void AnalysisService::setFastViews(bool fast) {
  fastViews_ = fast;
  if (!fast)
    return;
  if (ready_)
    prepareFastView();
  else if (!owner_.projectId().isEmpty())
    startReplica();
}

void AnalysisService::prepareFastView() {
  // Once for each state the replica holds, and only while it answers no
  // read, which would otherwise wait the whole read for its page.
  if (!fastViews_ || !preparesFastView_ || !ready_ || fastPrepared_ ||
      !fastPreparing_.isEmpty() || !active_.isEmpty() || !wire_.isEmpty() ||
      !abandoned_.isEmpty() || !restore_.isEmpty())
    return;
  fastPrepared_ = true;
  fastPreparing_ = client_.request(QStringLiteral("prepare_fast_view"), {});
}

void AnalysisService::requestSnapshot() {
  if (active_.isEmpty() || !handles(operation_))
    return;
  startReplica();
}

void AnalysisService::startReplica() {
  if (snapshotBlocked_ || startingReplica_ || ready_)
    return;
  startingReplica_ = true;
  const auto serial = serial_;
  // A replica that takes the change in place needs no write to have reached the
  // disk: the owner's state comes with the snapshot (in_memory).
  snapshotRequest_ = owner_.subscribe(
      visible(QStringLiteral("analysis_snapshot"),
              refreshingNames_ ? QJsonObject{{"in_memory", true}}
                               : QJsonObject{}),
      this, [this, serial](const QJsonObject &response) {
        if (serial != serial_)
          return;
        snapshotRequest_ = 0;
        if (response.value("status") != QLatin1String("ok")) {
          startingReplica_ = false;
          finish(response);
          return;
        }
        restoreSnapshot(response.value("payload").toObject());
      });
}

void AnalysisService::restoreSnapshot(QJsonObject snapshot) {
  snapshot_ = std::move(snapshot);
  // An update it is still taking moves the revision: the snapshot itself
  // says what this one applies to.
  if (refreshingNames_)
    restore_ =
        client_.request(QStringLiteral("analysis_update_names"), snapshot_);
  else {
    restoring_.start();
    client_.start(workerPath_);
  }
}

void AnalysisService::receive(const QJsonObject &message, qint64 bytes) {
  // The replica solves the image's call summaries while no read waits.
  if (message.value("type") == QLatin1String("heartbeat")) {
    renderAheadState_ = message.value("background")
                            .toObject()
                            .value("render_ahead")
                            .toObject()
                            .value("state")
                            .toString();
    if (solvesSummaries_ && !summariesReady_ &&
        message.value("background")
                .toObject()
                .value("call_summaries")
                .toObject()
                .value("state")
                .toString() == QLatin1String("ready")) {
      summariesReady_ = true;
      queries_.listingChanged();
      emit sourceRefined();
    }
    return;
  }
  if (message.value("type") == QLatin1String("hello")) {
    updatesNames_ = message.value("capabilities")
                        .toArray()
                        .contains(QStringLiteral("analysis_update_names"));
    solvesSummaries_ = message.value("capabilities")
                           .toArray()
                           .contains(QStringLiteral("prepare_call_summaries"));
    preparesFunctions_ = message.value("capabilities")
                             .toArray()
                             .contains(QStringLiteral("prepare_function"));
    preparesFastView_ = message.value("capabilities")
                            .toArray()
                            .contains(QStringLiteral("prepare_fast_view"));
    queries_.setPageDeltas(message.value("capabilities")
                               .toArray()
                               .contains(QStringLiteral("page_delta")));
    if (!message.value("capabilities")
             .toArray()
             .contains(QStringLiteral("analysis_restore"))) {
      fail(QStringLiteral("unsupported"),
           tr("The worker cannot restore analysis state."));
      return;
    }
    auto restore = snapshot_;
    if (solvesSummaries_)
      restore["call_summaries"] = true;
    // The job renders what a view reads under no options; one that opens its
    // functions under others would read none of it.
    if (solvesSummaries_ && canRenderAhead() &&
        message.value("capabilities")
            .toArray()
            .contains(QStringLiteral("render_ahead")))
      restore["render_ahead"] = true;
    // Any replica reads what earlier sessions rendered; the one that renders
    // adds to it.
    if (message.value("capabilities")
            .toArray()
            .contains(QStringLiteral("render_store")))
      restore["render_store"] = restore.contains(QStringLiteral("render_ahead"))
                                    ? QStringLiteral("write")
                                    : QStringLiteral("read");
    const bool idlePreparation =
        solvesSummaries_ && canRenderAhead() && active_.isEmpty();
    if ((prepareViews_ || idlePreparation) &&
        message.value("capabilities")
            .toArray()
            .contains(QStringLiteral("prepare_analysis_views"))) {
      restore["prepare_views"] = true;
      if (!prepareViews_ &&
          message.value("capabilities")
              .toArray()
              .contains(QStringLiteral("defer_view_preparation")))
        restore["defer_view_preparation"] = true;
    }
    // Source preparation already loads the session's type libraries. Sending
    // another idle request here would preempt the function being prepared.
    warmTypeLibraries_ = !restore.value("prepare_views").toBool() &&
                         restore.value("render_ahead").toBool() &&
                         message.value("capabilities")
                             .toArray()
                             .contains(QStringLiteral("type_libraries"));
    restore_ = client_.request(QStringLiteral("analysis_restore"), restore);
    return;
  }
  if (message.value("type") != QLatin1String("response"))
    return;
  const auto id = message.value("request_id").toString();
  if (message.value("status") == QLatin1String("progress")) {
    if (id == restore_) {
      const auto progress = message.value("payload").toObject();
      emit loadProgress(progress);
      if (progress.value("phase") == QLatin1String("prepare_views"))
        emit diagnostic(progress.value("detail").toString());
    }
    return;
  }
  if (!restore_.isEmpty() && id == restore_) {
    restore_.clear();
    startingReplica_ = false;
    if (message.value("status") != QLatin1String("ok")) {
      if (refreshingNames_) {
        // A semantic or external change raced the display-name commit. Keep
        // the existing full-restore contract and its input/sidecar checks.
        refreshingNames_ = false;
        startingReplica_ = true;
        restoring_.start();
        client_.start(workerPath_);
        return;
      }
      finish(message);
      client_.stop();
      return;
    }
    // Once the image and its overrides are restored, an idle source replica
    // can load the same type libraries its first decompilation will use.
    if (std::exchange(warmTypeLibraries_, false) && !refreshingNames_ &&
        active_.isEmpty() && !preparedRead_ && abandoned_.isEmpty())
      abandoned_ = client_.request(QStringLiteral("type_libraries"), {});
    snapshot_ = {};
    if (!refreshingNames_ && restoring_.isValid())
      restoreMilliseconds_ = restoring_.elapsed();
    refreshingNames_ = false;
    workerRevision_ = message.value("revision").toString();
    ready_ = true;
    // A complete source page already requested from the owner can finish
    // there. On a miss askOwner dispatches to this restored replica.
    if (!keptRead_ || keptState_ != KeptState::Whole ||
        operation_ != QLatin1String("decompile") ||
        payload_.value("refresh").toBool()) {
      if (keptRead_)
        owner_.unsubscribe(std::exchange(keptRead_, 0));
      dispatch();
    }
    sendPreparedRead();
    prepareFastView();
  } else if (!wire_.isEmpty() && id == wire_) {
    workerRevision_ = message.value("revision").toString();
    finish(message, bytes);
  } else if (!abandoned_.isEmpty() && id == abandoned_) {
    abandoned_.clear();
    workerRevision_ = message.value("revision").toString();
    // A prepared read waited for this one.
    if (ready_)
      sendPreparedRead();
    prepareFastView();
  } else if (!fastPreparing_.isEmpty() && id == fastPreparing_) {
    // Whether or not the engine read it, its state is not asked again; a
    // state a change has left since is.
    fastPreparing_.clear();
    prepareFastView();
  }
}

void AnalysisService::dispatch() {
  if (operation_ == QLatin1String("prepare_views")) {
    finish({{"status", "ok"}});
    return;
  }
  if (active_.isEmpty())
    return;
  // A read that still runs can move the worker's revision before this reaches
  // it.
  wire_ = client_.request(operation_, payload_,
                          abandoned_.isEmpty() ? workerRevision_ : QString());
}

void AnalysisService::finish(QJsonObject response, qint64 bytes) {
  if (active_.isEmpty())
    return;
  const auto page = response.value("payload").toObject();
  if (!wire_.isEmpty() && operation_ == QLatin1String("decompile") &&
      response.value("status") == QLatin1String("ok") &&
      page.value("virtual_calls").isArray()) {
    const auto address = page.value("address").toString();
    const auto calls = page.value("virtual_calls").toArray();
    const auto previous = publishedVirtualCalls_.constFind(address);
    if ((previous == publishedVirtualCalls_.cend() && !calls.isEmpty()) ||
        (previous != publishedVirtualCalls_.cend() && *previous != calls)) {
      // Xrefs/listing are read by the owner, while the source came from a
      // replica. Publish before delivering the page. Exact revision policy
      // prevents a delayed result being applied to a newer project state.
      wire_.clear();
      const auto serial = serial_;
      const auto active = active_;
      owner_.subscribe({QStringLiteral("analysis_virtual_calls"),
                        {{"address", address}, {"virtual_calls", calls}},
                        QueryService::QuerySpec::Exact,
                        owner_.revision(),
                        QueryService::QuerySpec::Visible},
                       this,
                       [this, serial, active, address, calls,
                        response = std::move(response),
                        bytes](const QJsonObject &published) mutable {
                         if (serial != serial_ || active != active_)
                           return;
                         if (published.value("status") != QLatin1String("ok")) {
                           finish(published);
                           return;
                         }
                         publishedVirtualCalls_.insert(address, calls);
                         finish(std::move(response), bytes);
                       });
      return;
    }
  }
  response = ofTheOwner(std::move(response));
  response["request_id"] = std::exchange(active_, {});
  response["operation"] = operation_;
  wire_.clear();
  queries_.receive(response, bytes);
  // Unless the answer brought the next read.
  prepareFastView();
}

QJsonObject AnalysisService::ofTheOwner(QJsonObject response) const {
  response["type"] = "response";
  response["project_id"] = owner_.projectId();
  response["revision"] = owner_.revision();
  // A replica's local pipeline/revision never advances the project owner's
  // analysis state, revision or function discovery.
  response.remove("analysis_state");
  auto payload = response.value("payload").toObject();
  if (payload.contains("project_id"))
    payload["project_id"] = owner_.projectId();
  if (payload.contains("revision"))
    payload["revision"] = owner_.revision();
  response["payload"] = payload;
  return response;
}

void AnalysisService::fail(const QString &code, const QString &message) {
  startingReplica_ = false;
  finish({{"status", "error"},
          {"error", QJsonObject{{"code", code}, {"message", message}}}});
}

AnalysisPool::AnalysisPool(QueryService &owner, const QString &workerPath,
                           QObject *parent)
    : QObject(parent) {
  for (auto &lane : lanes_) {
    lane.service = std::make_unique<AnalysisService>(owner, workerPath, this);
    // Keep the pool's total response-cache allowance at the single-replica
    // default. Processes start lazily and each keeps its own C API session.
    lane.service->queries().setCacheBudgetMiB(
        QueryService::Limits{}.cacheBytes / (1024 * 1024 * lanes_.size()));
    connect(lane.service.get(), &AnalysisService::diagnostic, this,
            &AnalysisPool::diagnostic);
    connect(lane.service.get(), &AnalysisService::loadProgress, this,
            &AnalysisPool::loadProgress);
    connect(lane.service.get(), &AnalysisService::sourceRefined, this,
            &AnalysisPool::sourceRefined);
  }
  connect(&owner, &QueryService::contextChanged, this, [this, &owner] {
    ++preparationSerial_;
    preparing_ = false;
    // A function stays with the replica that holds its analysis, which takes
    // a change to the same project in place where it can.
    if (std::exchange(boundProject_, owner.projectId()) == owner.projectId())
      return;
    for (auto &lane : lanes_)
      lane.function.reset();
    functionLanes_.clear();
    for (const auto &binding : std::as_const(bindings_))
      disconnect(binding.destroyed);
    bindings_.clear();
  });
}

void AnalysisPool::prefetchSource(quint64 address, bool listedOnly) {
  auto &lane = lanes_.front();
  if (preparing_ || lane.service->queries().pendingReadCount() != 0)
    return;
  if (listedOnly && (!lane.service->replicaStarted() ||
                     functionLanes_.value(address, 0) != 0))
    return;
  lane.function = address;
  if (!listedOnly)
    functionLanes_.insert(address, 0);
  // Only an initial restore should make other functions wait for this lane.
  preparing_ = !listedOnly;
  const auto serial = ++preparationSerial_;
  const auto representation = CodeView::pseudocodeRepresentation();
  QJsonObject payload{
      {"address", QStringLiteral("0x") + QString::number(address, 16)},
      {"representation", representation},
      {"source_options",
       listedOnly ? SourceDefaults::options(representation) : QJsonObject{}},
      {"offset", 0},
      {"limit", 1}};
  if (listedOnly) {
    payload.insert(QStringLiteral("listed_entry_only"), true);
    // Prepare the page the source view opens when navigation establishes an
    // entry.
    payload["limit"] = ::neverd::limits::gui::kCodeViewPageLines;
    if (CodeView::isSource(representation))
      payload["whole_document_limit"] =
          ::neverd::limits::gui::kCodeViewWholeSourceLines;
  }
  lane.service->queries().subscribe({QStringLiteral("decompile"), payload},
                                    &preparationOwner_,
                                    [this, serial](const QJsonObject &) {
                                      if (serial == preparationSerial_)
                                        preparing_ = false;
                                    });
}

void AnalysisPool::prepareViews(QObject *owner,
                                QueryService::Completion complete) {
  lanes_.front().service->queries().subscribe(
      {QStringLiteral("prepare_views"), {}}, owner, std::move(complete));
}

void AnalysisPool::setSnapshotBlocked(bool blocked,
                                      const QJsonObject &opening) {
  for (auto &lane : lanes_)
    lane.service->setSnapshotBlocked(
        blocked, &lane == &lanes_.front() ? opening : QJsonObject{});
}

void AnalysisPool::setSingleReplica(bool single) {
  singleReplica_ = single;
  for (auto &lane : lanes_)
    lane.service->setPrepareViews(single);
}

QueryService &AnalysisPool::queries(const QJsonObject &payload,
                                    QObject *owner) {
  bool valid = false;
  const quint64 function =
      payload.value("address").toString().toULongLong(&valid, 16);
  if (!valid)
    return lanes_.front().service->queries();
  // Every fast page comes from the whole program's fast text, which the
  // first replica reads (setFastViews) and another would read again. It
  // holds no function's analysis, so no function is bound to it for this.
  if (payload.value("representation").toString() ==
      CodeView::fastRepresentation())
    return lanes_.front().service->queries();
  if (const auto binding = bindings_.constFind(owner);
      binding != bindings_.cend() && binding->function == function)
    return lanes_[binding->lane].service->queries();
  const auto bind = [&](size_t index) -> QueryService & {
    auto &lane = lanes_[index];
    lane.function = function;
    functionLanes_.insert(function, index);
    if (owner) {
      auto it = bindings_.find(owner);
      if (it != bindings_.end()) {
        it->function = function;
        it->lane = index;
      } else {
        const auto destroyed =
            connect(owner, &QObject::destroyed, this,
                    [this, owner] { bindings_.remove(owner); });
        bindings_.insert(owner, {function, index, destroyed});
      }
    }
    return lane.service->queries();
  };
  if (singleReplica_)
    return bind(0);
  if (const auto known = functionLanes_.constFind(function);
      known != functionLanes_.cend())
    return bind(*known);
  for (size_t i = 0; i < lanes_.size(); ++i)
    if (lanes_[i].function == function)
      return bind(i);
  // Reuse the in-flight image preparation instead of loading the same large
  // image into another process. A second independent foreground read can
  // still use the other lane once the first has queued behind preparation.
  if (preparing_ && lanes_.front().service->queries().pendingReadCount() == 1)
    return bind(0);
  // Reuse a loaded idle replica before starting another process. Only
  // independent work that overlaps needs the second worker and its memory.
  for (const bool ready : {true, false})
    for (size_t i = 0; i < lanes_.size(); ++i)
      if (lanes_[i].service->queries().pendingReadCount() == 0 &&
          lanes_[i].service->ready() == ready)
        return bind(i);
  // Both workers are busy. Their existing dispatchers retain bounded queues,
  // request deduplication and atomic summary/viewport graph transactions.
  size_t selected = 0;
  for (size_t i = 1; i < lanes_.size(); ++i)
    if (lanes_[i].service->queries().pendingReadCount() <
        lanes_[selected].service->queries().pendingReadCount())
      selected = i;
  return bind(selected);
}

QSet<QObject *> AnalysisPool::snapshotOwners() const {
  QSet<QObject *> owners;
  for (const auto &lane : lanes_)
    owners.insert(lane.service.get());
  return owners;
}

void AnalysisPool::unsubscribeOwner(QObject *owner,
                                    QueryService::DetachPolicy policy) {
  if (const auto binding = bindings_.find(owner); binding != bindings_.end()) {
    disconnect(binding->destroyed);
    bindings_.erase(binding);
  }
  for (auto &lane : lanes_)
    lane.service->queries().unsubscribeOwner(owner, policy);
}

void AnalysisPool::cancelReads(const QSet<QObject *> &keep) {
  // A detached prefetch never completes. Stop treating the first lane's
  // next read as preparation, or independent views would queue behind it.
  if (!keep.contains(&preparationOwner_)) {
    ++preparationSerial_;
    preparing_ = false;
  }
  for (auto &lane : lanes_)
    lane.service->queries().cancelReads(keep);
}
} // namespace neverd::gui
