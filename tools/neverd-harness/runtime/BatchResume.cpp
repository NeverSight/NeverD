//===- BatchResume.cpp - Resume between a scan and its repairs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A series may yield after all requests have settled. The caller keeps the
/// digest, not a script, key or grant. A new invocation approves the same plan
/// and consumes that exact checkpoint before admitting a single worker.
//===----------------------------------------------------------------------===//
#include "ExpertBatch.h"
#include "ResearchRuntime.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <utility>

namespace neverd::harness {
QJsonObject ExpertBatch::resumeBinding() const {
  return {{"version", 1},
          {"project", ProjectValue.Id},
          {"session", Owner.SessionId},
          {"profile", Profile.identity()},
          {"context", Profile.ContextTokens},
          {"output", Profile.OutputTokens},
          {"compaction", Profile.compactionThreshold()},
          {"revision", Plan.revision()},
          {"attempts", Limits.Attempts},
          {"tokens", Limits.TokenBudget},
          {"reserve", RepairReserve},
          {"timeout", Limits.TimeoutMs}};
}

// Hash the native transcript itself, including the checkpoint, ordered
// messages, assistant calls and tool results. Do not make a second, lossy
// conversation out of the expert inbox or persist another copy of its data.
bool ExpertBatch::pinContexts(QJsonObject &hashes, QString &error) const {
  for (const auto &spec : Plan.Items) {
    const auto it = Repairs.constFind(spec.Id);
    const bool checking = RecoveredJob["task_name"] == spec.Expert ||
                          (!Pending.isEmpty() &&
                           Plan.Items[Pending.first()].Expert == spec.Expert);
    if ((!checking && (it == Repairs.cend() || !it->Attempts)) ||
        hashes.contains(spec.Expert))
      continue;
    ResearchRuntime::Task task;
    task.Name = spec.Expert;
    task.Resume = true;
    QJsonObject context;
    QByteArray digest;
    if (!Owner.memberStorage(task, false).isEmpty() ||
        !ProjectStore::readJson(task.Path, context, error, false, &digest)) {
      error = "Missing or invalid series transcript: " + spec.Expert;
      return false;
    }
    const auto who = context["subagent"].toObject();
    if (context["profile"] != Profile.identity() ||
        who["projectId"] != ProjectValue.Id ||
        who["sessionId"] != Owner.SessionId || who["name"] != spec.Expert ||
        who["batchScope"] != Plan.Name + "/" + spec.Id) {
      error = "The original expert or model profile changed: " + spec.Expert;
      return false;
    }
    const auto prior = ResumedContexts.constFind(spec.Expert);
    if (prior != ResumedContexts.cend() && *prior != digest) {
      error = "A checkpointed expert changed before admission: " + spec.Expert;
      return false;
    }
    hashes[spec.Expert] = QString::fromLatin1(digest.toHex());
  }
  return true;
}

QJsonObject ExpertBatch::checkpoint(QString &error) const {
  QJsonObject contexts, fixes;
  if (!current(error) || !pinContexts(contexts, error))
    return {};
  for (auto it = Repairs.cbegin(); it != Repairs.cend(); ++it) {
    const auto &fix = it.value();
    fixes[it.key()] =
        QJsonObject{{"job", fix.JobId},
                    {"staged_run", fix.StagedRun},
                    {"staged_hash", fix.StagedHash},
                    {"previous", fix.Previous},
                    {"proposal", QString::fromLatin1(fix.Proposal.toBase64())}};
  }
  const QSet<qsizetype> queued(Backlog.cbegin(), Backlog.cend());
  auto state = report();
  auto rows = state.take("items").toArray();
  for (qsizetype i = 0; i < Items.size(); ++i) {
    auto row = rows.at(i).toObject();
    row["require_replay"] = Items[i].RequireReplay;
    if (Channel) {
      const auto fix = Repairs.constFind(Plan.Items[i].Id);
      row["selected"] = fix != Repairs.cend() && fix->Selected == i;
      row["queued"] = queued.contains(i);
    }
    rows[i] = row;
  }
  return {{"binding", resumeBinding()},
          {"state", state},
          {"items", rows},
          {"chain", ChainHash},
          {"inputs", QJsonArray::fromStringList(Inputs)},
          {"repairs", fixes},
          {"contexts", contexts},
          {"elapsed_ms", PriorElapsed + Clock.elapsed()}};
}

void ExpertBatch::pause() {
  QString error;
  const auto saved = checkpoint(error);
  if (saved.isEmpty())
    return stop("blocked", error);
  QByteArray digest;
  if (!ProjectStore::writeJson(RoundDir + "/resume.json", saved, error,
                               &digest))
    return stop("blocked", error);
  Owner.LastBatch["resume_sha256"] = QString::fromLatin1(digest.toHex());
  finish("paused");
}

bool ExpertBatch::resume(const QString &expected, QString &error) {
  const auto fail = [&error](const QString &why) {
    error = why;
    return false;
  };
  const auto &last = Owner.LastBatch;
  Id = last["batch_id"].toString();
  Round = last["round"].toInt();
  if (!ProjectStore::validHash(expected) || last["status"] != "paused" ||
      last["resume_sha256"] != expected || Round < 1 ||
      QUuid(Id).toString(QUuid::WithoutBraces) != Id)
    return fail("No matching paused series in this conversation.");
  Root = QDir(ProjectStore::stateDirectory(Plan.ProjectRoot))
             .filePath("runs/" + Id);
  RoundDir = Root + "/round-" + QString::number(Round);
  const auto path = RoundDir + "/resume.json";
  const QFileInfo file(path);
  QJsonObject saved;
  QByteArray digest;
  if (!file.isFile() || file.canonicalFilePath() != file.absoluteFilePath() ||
      !ProjectStore::readJson(path, saved, error, false, &digest) ||
      digest.toHex() != expected.toLatin1())
    return fail("Missing or changed series checkpoint.");
  return restore(saved, path, error);
}

bool ExpertBatch::restore(const QJsonObject &saved, const QString &path,
                          QString &error) {
  const auto fail = [&error](const QString &why) {
    error = why;
    return false;
  };
  if (saved["binding"] != resumeBinding())
    return fail("The reviewed batch, release, conversation, model profile or "
                "limits changed.");

  // Bind the in-memory scheduler to the approved plan, not saved paths.
  auto state = saved["state"].toObject();
  const auto rows = saved["items"].toArray();
  const auto inputs = saved["inputs"].toArray();
  const auto operation = saved["operation"].toString();
  const auto active = saved["index"].toInteger(-1);
  Cursor = Channel ? state["checked"].toInteger(-1) : rows.size();
  if (Cursor < 0 || Cursor > rows.size())
    return fail("Invalid scan cursor.");
  const int index = state["batch_index"].toInt();
  if (index < 1 || index > Plan.Batches.size())
    return fail("Invalid paused batch index.");
  Step = index - 1;
  SeriesId = state["series_id"].toString();
  Revision = state["revision"].toString();
  Releases = state["releases"].toArray();
  if (state["batch_id"] != Id || state["round"] != Round ||
      Releases.size() != Step || state["batch_name"] != Plan.Batches[Step].Id ||
      rows.size() != Plan.Batches[Step].End ||
      inputs.size() != Plan.Items.size() || QUuid(SeriesId).isNull() ||
      !ProjectStore::validHash(Revision))
    return fail("Invalid paused series state.");

  BaseHash = state["base_sha256"].toString();
  ChainHash = saved["chain"].toString();
  if (BaseHash.isEmpty() || ChainHash.isEmpty() ||
      batchTree(Plan.base()).Digest != BaseHash ||
      batchTree(chain()).Digest != ChainHash)
    return fail("The active or staged toolchain changed while paused.");
  for (qsizetype i = 0; i < inputs.size(); ++i) {
    const auto hash = batchTree(Plan.Items[i].Input);
    if (!hash.Error.isEmpty() || inputs.at(i) != hash.Digest)
      return fail("An input changed while paused: " + Plan.Items[i].Id);
    Inputs.append(hash.Digest);
  }

  const auto fixes = saved["repairs"].toObject();
  Items.resize(rows.size());
  for (qsizetype i = 0; i < Items.size(); ++i) {
    auto &item = Items[i];
    const auto &spec = Plan.Items[i];
    const auto row = rows.at(i).toObject();
    if (row["id"] != spec.Id || row["expert"] != spec.Expert ||
        row["batch"] != spec.Batch || row["input_sha256"] != Inputs[i] ||
        row["checked"] != (i < Cursor) || !row["passed"].isBool())
      return fail("Invalid paused item: " + spec.Id);
    item.InputHash = Inputs[i];
    item.OutputHash = row["files_sha256"].toString();
    item.JobId = row["job_id"].toString();
    item.Failure = row["last_failure"].toObject();
    item.PreviousRepair = row["previous_repair"].toObject();
    item.OutputCutoffs = row["output_cutoffs"].toInt();
    item.UsageIncomplete = row["usage_incomplete"].toBool();
    item.RequireReplay = row["require_replay"].toBool();
    item.ReserveReleased = row["reserve_released"].toBool();
    item.ReserveUsed = row["reserve_used"].toInteger();
    item.Attempts = row["attempts"].toInt(-1);
    item.Tokens = row["tokens"].toInteger(-1);
    item.BudgetUsed = row["budget_used"].toInteger(item.Tokens);
    auto &fix = Repairs[spec.Id];
    if (item.Attempts < 0 || item.Attempts > Limits.Attempts - fix.Attempts ||
        item.Tokens < 0 || item.BudgetUsed < 0 ||
        item.BudgetUsed > Limits.TokenBudget - fix.BudgetUsed)
      return fail("Invalid paused repair ledger: " + spec.Id);
    Attempts += item.Attempts;
    Tokens += item.Tokens;
    fix.Attempts += item.Attempts;
    fix.BudgetUsed += item.BudgetUsed;
    item.Passed = row["passed"].toBool();
    if (item.Passed) {
      if (i >= Cursor ||
          (Channel &&
           batchTree(RoundDir + "/outputs/" + spec.output()).Digest !=
               item.OutputHash))
        return fail("A completed scan output changed.");
      ++Passed;
    } else if (i < Cursor &&
               (Channel ? row["selected"].toBool() : fix.Selected < 0)) {
      fix.Selected = i;
      if (!Channel || row["queued"].toBool())
        Backlog.enqueue(i);
    }
  }
  if ((!Channel && Backlog.isEmpty()) || state["attempts"] != Attempts ||
      state["tokens"] != Tokens || state["passed"] != Passed)
    return fail("Inconsistent paused series counts.");
  for (auto it = Repairs.begin(); it != Repairs.end(); ++it) {
    const bool checking = operation == "candidate" && it->Selected == active;
    if (!it->Attempts && !checking)
      continue;
    const auto entry = fixes[it.key()].toObject();
    it->Previous = entry["previous"].toObject();
    it->JobId = entry["job"].toString();
    it->StagedRun = entry["staged_run"].toString();
    it->StagedHash = entry["staged_hash"].toString();
    it->Proposal =
        QByteArray::fromBase64(entry["proposal"].toString().toLatin1());
    if (it->Proposal.isEmpty() ||
        (!checking && it->Previous.isEmpty() && it->StagedRun.isEmpty()))
      return fail("Missing paused repair: " + it.key());
  }

  if (operation == "candidate") {
    if (active < 0 || active >= Items.size() ||
        Repairs[Plan.Items[active].Id].Selected != active)
      return fail("Invalid interrupted repair.");
    RecoveredJob = saved["checking"].toObject();
    auto expected = RecoveredJob;
    expected["active"] = false;
    expected["status"] = "interrupted";
    if (RecoveredJob["status"] != "checking" ||
        RecoveredJob["job_id"] != Items[active].JobId ||
        RecoveredJob["batch_id"] != Id ||
        RecoveredJob["task_name"] != Plan.Items[active].Expert ||
        QUuid(RecoveredJob["run_id"].toString()).isNull() ||
        Owner.expertRecord(Plan.Items[active].Expert) != expected)
      return fail("Interrupted expert receipt changed.");
    const auto audit =
        batchTree(QDir(ProjectStore::stateDirectory(Plan.ProjectRoot))
                      .filePath("runs/" + RecoveredJob["run_id"].toString() +
                                "/events.jsonl"));
    if (!audit.Error.isEmpty() || saved["audit_sha256"] != audit.Digest)
      return fail("Interrupted expert audit changed.");
    Backlog.prepend(active);
  }

  QJsonObject contexts;
  if (!pinContexts(contexts, error) || !current(error))
    return false;
  if (contexts != saved["contexts"])
    return fail("An expert transcript changed while paused.");
  for (auto it = contexts.begin(); it != contexts.end(); ++it)
    ResumedContexts.insert(
        it.key(), QByteArray::fromHex(it.value().toString().toLatin1()));

  // A lost response cannot authorize a second attempt. The terminal's
  // caller must retain the original digest across process restarts.
  PriorElapsed = saved["elapsed_ms"].toInteger();
  if (Channel) {
    Recoveries = state["crash_recoveries"].toInt() + 1;
    state["crash_recoveries"] = Recoveries;
    if ((operation == "scan" && (active != Cursor || Cursor >= Items.size())) ||
        (operation != "scan" && operation != "candidate" &&
         operation != "update"))
      return fail("Unknown supervised operation.");
  } else {
    if (!QFile::rename(path, RoundDir + "/resume.consumed.json"))
      return fail("Could not claim this series checkpoint.");
    Resumptions = state["resumptions"].toInt() + 1;
    state["resumptions"] = Resumptions;
    state["status"] = "repairing";
  }
  if (!save(state, error))
    return false;
  activate(state);
  QTimer::singleShot(0, this, [this, operation] {
    if (Settled)
      return;
    if (operation == "scan")
      scan();
    else if (operation == "update")
      updated(exchange("update"));
    else
      repair();
  });
  return true;
}
namespace {
QString operationHash(const QJsonObject &saved) {
  return QString::fromLatin1(
      QCryptographicHash::hash(
          QJsonDocument(saved).toJson(QJsonDocument::Compact),
          QCryptographicHash::Sha256)
          .toHex());
}
} // namespace

bool ExpertBatch::supervisedStart(QString &error) {
  const auto reply = Channel->exchange({{"op", "open"}});
  if (reply["fresh"] == true)
    return prepare(error);
  const auto saved = reply["saved"].toObject();
  RecoveredResult = reply["result"].toObject();
  const auto &last = Owner.LastBatch;
  Id = last["batch_id"].toString();
  Round = last["round"].toInt();
  if (saved.isEmpty() || RecoveredResult.isEmpty() ||
      last["status"] != "interrupted" ||
      last["operation_sha256"] != operationHash(saved) || Round < 1 ||
      QUuid(Id).toString(QUuid::WithoutBraces) != Id) {
    error = "The interrupted operation cannot be matched to this series.";
    return false;
  }
  Root = QDir(ProjectStore::stateDirectory(Plan.ProjectRoot))
             .filePath("runs/" + Id);
  RoundDir = Root + "/round-" + QString::number(Round);
  return restore(saved, {}, error);
}

QJsonObject ExpertBatch::exchange(const QString &operation, qsizetype index) {
  QString error;
  auto result = std::exchange(RecoveredResult, {});
  if (result.isEmpty()) {
    auto saved = checkpoint(error);
    if (saved.isEmpty())
      return {{"error", error}};
    saved["operation"] = operation;
    saved["index"] = index;
    if (operation == "update") {
      const auto fixes =
          batchTree(Root + "/fixes-" + QString::number(Round) + ".json");
      if (!fixes.Error.isEmpty())
        return {{"error", fixes.Error}};
      saved["fixes_sha256"] = fixes.Digest;
    } else if (operation == "candidate") {
      const auto job = Owner.expertRecord(Plan.Items[index].Expert);
      if (job["status"] != "checking" || job["job_id"] != Items[index].JobId)
        return {{"error", "No settled expert turn for this trial."}};
      const auto audit = batchTree(
          QDir(ProjectStore::stateDirectory(Plan.ProjectRoot))
              .filePath("runs/" + job["run_id"].toString() + "/events.jsonl"));
      if (!audit.Error.isEmpty())
        return {{"error", audit.Error}};
      saved["audit_sha256"] = audit.Digest;
      saved["checking"] = job;
    }
    // Only a commitment goes into the project. The actual continuation
    // and its verdict exist only on the original caller's private pipe.
    auto lease = Owner.LastBatch;
    lease["operation_sha256"] = operationHash(saved);
    if (!save(lease, error))
      return {{"error", error}};
    result = Channel->exchange({{"op", "execute"}, {"saved", saved}})["result"]
                 .toObject();
  }
  // Retire the lease before a new provider request, write or publication.
  // In particular a lost acknowledgement must never replay an effect.
  if (result.isEmpty() ||
      Channel->exchange({{"op", "consume"}})["retired"] != true)
    return {{"error", "Lost the series supervisor. No action was retried."}};
  if (!current(error))
    return {{"error", error}};
  return result;
}
} // namespace neverd::harness
