//===- ExpertTeam.cpp - Conversation-local asynchronous workers -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A dispatch is a receipt, not a suspended model call. Each named worker
/// keeps its own run, transcript and turn budget. Its parent can end, start
/// another turn or change the foreground object while it is still working.
//===----------------------------------------------------------------------===//
#include "Config.h"
#include "ResearchRuntime.h"
#include "project/ProjectStore.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QTimer>
#include <QUuid>

namespace neverd::harness {
namespace {
QString inboxPath(const QString &directory) {
  return QDir(directory).filePath("router/experts.json");
}

void note(QJsonObject &entry, const QString &key, const QString &text) {
  if (text.isEmpty())
    return;
  entry[key] = text.left(kExpertNoteCharacters);
  if (text.size() > kExpertNoteCharacters)
    entry["truncated"] = true;
}
} // namespace

bool ResearchRuntime::openConversation(const Project &project,
                                       const QString &session, QString &error) {
  const auto directory = ProjectStore::sessionDirectory(project, session);
  if (directory.isEmpty() || (hasExperts() && directory != ContextDirectory)) {
    error = tr("Invalid analysis conversation identity.");
    return false;
  }
  if (directory == ContextDirectory)
    return true;
  const QFileInfo file(inboxPath(directory));
  QJsonArray inbox;
  if (file.exists()) {
    QJsonObject saved;
    if (!file.isFile() || file.isSymLink() || file.isJunction() ||
        !ProjectStore::readJson(file.filePath(), saved, error) ||
        saved["version"] != 1 || saved["project_id"] != project.Id ||
        saved["session_id"] != session || !saved["items"].isArray()) {
      if (error.isEmpty())
        error = "Invalid expert inbox.";
      return false;
    }
    QSet<QString> names;
    for (const auto &value : saved["items"].toArray()) {
      auto item = value.toObject();
      const auto name = item["task_name"].toString();
      if (!ProjectStore::validSubagentName(name) || names.contains(name) ||
          QUuid(item["job_id"].toString()).isNull() ||
          !item["active"].isBool() || !item["status"].isString()) {
        error = "Invalid expert receipt.";
        return false;
      }
      names.insert(name);
      // No saved record is authority to spend tokens or execute a script.
      // Only a new, explicit follow-up may start another turn.
      if (item["active"].toBool()) {
        item["active"] = false;
        item["status"] = "interrupted";
      }
      inbox.append(item);
    }
  }
  ExpertInbox = inbox;
  ContextDirectory = directory;
  SessionId = session;
  SessionTotals.open(directory);
  PreviewTotals = savedPreviewTotals(directory);
  return true;
}

bool ResearchRuntime::recordExpert(const QJsonObject &entry, QString &error) {
  QJsonArray updated{entry};
  for (const auto &item : std::as_const(ExpertInbox))
    if (item.toObject()["task_name"] != entry["task_name"])
      updated.append(item);
  if (!ProjectStore::writeJson(inboxPath(ContextDirectory),
                               {{"version", 1},
                                {"project_id", ProjectValue.Id},
                                {"session_id", SessionId},
                                {"items", updated}},
                               error))
    return false;
  ExpertInbox = updated;
  return true;
}

QVariantList ResearchRuntime::expertTeam() const {
  QVariantList result;
  // Keep all live controls reachable, but don't send the entire history to
  // the desktop on every change. The model can page names and read by name.
  int recent = 0;
  for (const auto &item : ExpertInbox) {
    const auto entry = item.toObject();
    if (entry["active"].toBool() || recent++ < kSubagentListPage)
      result.append(entry.toVariantMap());
  }
  return result;
}

QJsonObject ResearchRuntime::expertRecord(const QString &name) const {
  for (const auto &item : ExpertInbox) {
    const auto entry = item.toObject();
    if (entry["task_name"] != name)
      continue;
    const auto id = entry["object_id"].toString();
    if (!objectInScope({}, id))
      return {};
    if (!id.isEmpty()) {
      QString issue;
      const auto *object = objectForTool({}, id, issue);
      if (!object || object->Id != id || object->Sha256 != entry["sha256"])
        return {};
    }
    return entry;
  }
  return {};
}

class ResearchRuntime::ExpertJob final : public QObject {
public:
  ExpertJob(ResearchRuntime &owner, Task task)
      : QObject(&owner), Owner(owner), Work(std::move(task)) {
    // Capture at admission, not when a slot becomes free. In particular
    // never pick up a different key, project, scope or tool grant later.
    Worker.ProjectValue = owner.ProjectValue;
    Worker.Profile = owner.Profile;
    Worker.Key = owner.Key;
    Worker.McpPath = owner.McpPath;
    Worker.WorkerPath = owner.WorkerPath;
    Worker.SelectedId = owner.SelectedId;
    Worker.DependencyObjects = owner.DependencyObjects;
    Worker.ContextDirectory = owner.ContextDirectory;
    Worker.SessionId = owner.SessionId;
    Worker.SideConversation = owner.SideConversation;
    Worker.SharedMemory = owner.SharedMemory;
    Worker.UseMemory = owner.UseMemory;
    Worker.UseAnalysisRole = owner.UseAnalysisRole;
    Worker.EagerTools = owner.EagerTools;
    Worker.ReviewAllGaps = owner.ReviewAllGaps;
    Worker.Budget = std::make_shared<RunBudget>();
    connect(&Worker, &ResearchRuntime::artifactsChanged, &owner,
            &ResearchRuntime::artifactsChanged);
    Entry = {{"task_name", Work.Name},
             {"job_id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
             {"parent_run_id", owner.RunId},
             {"background", true},
             {"active", true},
             {"attempt", 0},
             {"status", "queued"}};
    setScope();
  }

  void setScope() {
    if (Work.Object) {
      Entry["object_id"] = Work.Object->Id;
      Entry["sha256"] = Work.Object->Sha256;
    }
  }

  void start() {
    QString error;
    if (!Worker.prepareSubtask(Work, error) || !Worker.openRun(error))
      return finish("failed", error);
    setScope();
    Entry["run_id"] = Worker.RunId;
    Entry["attempt"] = Entry["attempt"].toInt() + 1;
    Entry["status"] = "working";
    if (!Owner.recordExpert(Entry, error))
      return finish("failed", error);
    Worker.Running = true;
    auto *loop = Worker.node(Work, &Owner.SessionTotals);
    Work.Seed = {};
    connect(loop, &HarnessLoop::finished, this,
            [this, loop](const QString &text, const QString &issue,
                         bool cancelled) {
              Worker.Running = false;
              if (Stopped || cancelled)
                return finish("cancelled");
              if (!issue.isEmpty() || loop->status() != "succeeded")
                return finish("failed",
                              issue.isEmpty() ? loop->reviewError() : issue);
              note(Entry, "answer", text);
              finish("succeeded");
            });
    emit Owner.expertChanged();
  }

  void cancel() {
    if (Stopped)
      return;
    Stopped = true;
    if (Owner.WaitingExperts.removeOne(this))
      finish("cancelled");
    else
      Worker.cancel();
  }

  ResearchRuntime &Owner;
  ResearchRuntime Worker;
  Task Work;
  QJsonObject Entry;
  bool Stopped = false;

private:
  void finish(const QString &state, const QString &issue = {}) {
    Entry["active"] = false;
    Entry["status"] = state;
    note(Entry, "issue", issue);
    Worker.AuditFile.close();
    QString error;
    if (!Owner.recordExpert(Entry, error)) {
      // A failed durable write must not leave a "working" row for a job
      // that no longer exists, nor promise delivery.
      Entry["status"] = "failed";
      note(Entry, "issue", error);
      for (auto item : Owner.ExpertInbox)
        if (item.toObject()["job_id"] == Entry["job_id"])
          item = Entry;
      emit Owner.previewStorageError(error);
    }
    Owner.Experts.remove(Work.Name);
    emit Owner.expertFinished(Entry);
    deleteLater();
    QTimer::singleShot(0, &Owner, &ResearchRuntime::drainSubtasks);
    emit Owner.expertChanged();
  }
};

void ResearchRuntime::dispatchExpert(Task task, Call call) {
  auto *job = new ExpertJob(*this, std::move(task));
  QString error;
  if (!recordExpert(job->Entry, error)) {
    delete job;
    return reply(call, {{"error", error}});
  }
  Experts.insert(job->Work.Name, job);
  WaitingExperts.append(job);
  // Do not attach the call's cancellation handler to this job. The foreground
  // model may close its tools immediately after reading this receipt.
  reply(call, job->Entry);
  emit expertChanged();
  QTimer::singleShot(0, this, &ResearchRuntime::drainSubtasks);
}

int ResearchRuntime::occupiedSlots() const {
  // One slot stays available for the foreground even between input turns.
  const int foreground = Running ? qMax(1, Budget->Active + StartingNodes) : 1;
  return foreground + int(Experts.size() - WaitingExperts.size());
}

void ResearchRuntime::drainExperts() {
  while (!WaitingExperts.isEmpty() &&
         occupiedSlots() < WaitingExperts.first()->Worker.Profile.MaxAgents) {
    auto *next = WaitingExperts.takeFirst();
    next->start();
  }
}

bool ResearchRuntime::cancelExpert(const QString &name, const QString &job) {
  auto *expert = Experts.value(name);
  if (!expert || expert->Entry["job_id"] != job)
    return false;
  expert->cancel();
  return true;
}

void ResearchRuntime::stopExperts() {
  for (auto *job : Experts.values())
    job->cancel();
}
} // namespace neverd::harness
