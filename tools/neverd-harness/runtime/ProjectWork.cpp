//===- ProjectWork.cpp - Scoped collaboration and operation receipts ------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project only explicitly shared work. Never enumerate conversation files.
//===----------------------------------------------------------------------===//

#include "ProjectWork.h"

#include "Config.h"
#include "project/ProjectStore.h"

#include <QByteArrayView>
#include <QChar>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QList>
#include <algorithm>
#include <tuple>
#include <utility>

namespace neverd::harness {

void ProjectWork::touch(Member &member) {
  member.Revision = ++Revision;
  emit changed();
}

bool ProjectWork::configure(const QString &session, const QString &mode,
                            const QString &topic) {
  if (mode == "off" && topic.isEmpty()) {
    leave(session);
    return true;
  }
  if ((mode != "collaborate" && mode != "verify") ||
      topic.size() > kWorkTopicCharacters || !topic.isValidUtf16())
    return false;
  for (const auto ch : topic.toUcs4())
    if (!QChar::isPrint(ch))
      return false;
  auto &entry = Members[session];
  if (entry.Mode == mode && entry.Topic == topic.trimmed())
    return true;
  // Changing scope must not republish an old result under a new label.
  entry = Member{};
  entry.Peer = "P" + QString::number(Revision + 1);
  entry.Mode = mode;
  entry.Topic = topic.trimmed();
  entry.Phase = "idle";
  touch(entry);
  return true;
}

void ProjectWork::leave(const QString &session) {
  if (Members.remove(session))
    emit changed();
}

void ProjectWork::begin(const QString &session, const QString &run,
                        const AnalysisObject *object) {
  auto &entry = Members.find(session).value();
  entry.Run = run;
  entry.Attempt = "R" + QString::number(Revision + 1);
  entry.Phase = "running";
  const auto nextObject = object ? object->Id : QString{};
  const auto nextHash = object ? object->Sha256 : QString{};
  if (entry.Object != nextObject || entry.Hash != nextHash) {
    entry.Report = {};
    entry.ReportRun.clear();
  }
  entry.Object = nextObject;
  entry.Hash = nextHash;
  entry.Target.clear();
  entry.Intent.clear();
  entry.Evidence.clear();
  entry.File.clear();
  entry.NewMatch = false;
  entry.Page.reset();
  entry.Seen = 0;
  touch(entry);
}

const ProjectWork::Member *ProjectWork::active(const QString &run) const {
  for (const auto &member : Members)
    if (member.Run == run && member.Phase == "running")
      return &member;
  return nullptr;
}

ProjectWork::Member *ProjectWork::active(const QString &run) {
  for (auto &member : Members)
    if (member.Run == run && member.Phase == "running")
      return &member;
  return nullptr;
}

void ProjectWork::finish(const QString &run, const QString &status) {
  if (auto *entry = active(run)) {
    entry->Action.clear();
    entry->Phase = status;
    touch(*entry);
  }
}

bool ProjectWork::Member::visibleTo(const Member &other) const {
  return this != &other && (!Run.isEmpty() || !BatchId.isEmpty());
}

bool ProjectWork::Member::related(const Member &other) const {
  return (!File.isEmpty() && File == other.File) ||
         (!Topic.isEmpty() && Topic == other.Topic) ||
         (!Object.isEmpty() && Object == other.Object && Hash == other.Hash);
}

QJsonObject ProjectWork::Member::card(const Member &viewer) const {
  QJsonObject result{{"peer", Peer},
                     {"run", Attempt},
                     {"revision", Revision},
                     {"mode", Mode},
                     {"phase", Phase}};
  if (!Topic.isEmpty())
    result["topic"] = Topic;
  if (!Action.isEmpty())
    result["activity"] = Action;
  if (!Object.isEmpty()) {
    result["objectId"] = Object;
    result["sha256"] = Hash;
  }
  if (!File.isEmpty() && File == viewer.File)
    result["sameFile"] = true;
  if (!Target.isEmpty() && Target == viewer.Attempt) {
    result["signal"] = Intent;
    if (!Evidence.isEmpty())
      result["evidence_id"] = Evidence;
  }
  if (!Report.isEmpty())
    result["report"] =
        ProjectStore::reportPath(ReportRun, Report["id"].toString());
  if (!BatchId.isEmpty())
    result["batch"] = QJsonObject{{"id", BatchId}, {"status", BatchStatus}};
  return result;
}

QVariantMap ProjectWork::view(const QString &session) const {
  const auto self = Members.constFind(session);
  QVariantList peers;
  QVariantMap view{{"mode", "off"}, {"topicLimit", kWorkTopicCharacters}};
  if (self != Members.cend()) {
    view["mode"] = self->Mode;
    view["topic"] = self->Topic;
    view["peer"] = self->Peer;
    for (auto it = Members.cbegin(); it != Members.cend(); ++it) {
      if (!it->visibleTo(*self))
        continue;
      auto row = it->card(*self).toVariantMap();
      row["sessionId"] = it.key(); // Desktop navigation only.
      row["related"] = it->related(*self);
      peers.append(row);
    }
  }
  view["peers"] = peers;
  return view;
}

QJsonObject ProjectWork::snapshot(const QString &run) {
  auto *self = active(run);
  if (!self)
    return {};
  // A page is a one-request projection, not an acknowledgement of changes
  // outside that page. Return to automatic matching on the next step.
  if (auto cursor = std::exchange(self->Page, std::nullopt)) {
    QJsonArray cards;
    bool found = cursor->isEmpty();
    for (const auto &entry : std::as_const(Members)) {
      if (!entry.visibleTo(*self))
        continue;
      if (!found) {
        found = entry.Peer == *cursor;
        continue;
      }
      if (cards.size() == kWorkCardLimit)
        return {{"mode", self->Mode},
                {"peers", cards},
                {"next", cards.last().toObject()["peer"]}};
      cards.append(entry.card(*self));
    }
    if (!found)
      return {{"error", "Peer changed. List again without a cursor."}};
    return {{"mode", self->Mode}, {"peers", cards}};
  }
  self->Seen = Revision;
  self->NewMatch = false;
  QList<const Member *> relevant;
  int count = 0;
  for (const auto &entry : std::as_const(Members)) {
    if (!entry.visibleTo(*self))
      continue;
    ++count;
    if (self->related(entry) || entry.Target == self->Attempt)
      relevant.append(&entry);
  }
  if (!count && self->Mode != "verify")
    return {};
  std::sort(relevant.begin(), relevant.end(),
            [self](const auto *a, const auto *b) {
              const auto rank = [self](const auto *m) {
                return std::tuple(m->Target == self->Attempt,
                                  m->Phase == "running", m->Revision);
              };
              return rank(a) > rank(b);
            });
  QJsonArray cards;
  for (const auto *entry :
       relevant.first(qMin(relevant.size(), kWorkCardLimit)))
    cards.append(entry->card(*self));
  return {{"mode", self->Mode}, {"total", count}, {"related", cards}};
}

QJsonObject ProjectWork::requestPage(const QString &run, const QString &after) {
  auto *self = active(run);
  if (!self)
    return {{"error", "This turn is no longer sharing work."}};
  self->Page = after;
  return {{"refreshed", true}};
}

void ProjectWork::observeFile(const QString &run, const QString &path,
                              const QByteArray &bytes) {
  auto *self = active(run);
  if (!self)
    return;
  // Compare only successful project-relative reads. Neither the pathname,
  // text nor its digest crosses into another chat.
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(path.toUtf8());
  hash.addData(QByteArrayView("\0", 1));
  hash.addData(bytes);
  const auto file = hash.result();
  if (file == self->File)
    return;
  self->File = file;
  for (const auto &entry : std::as_const(Members))
    if (&entry != self && entry.File == file)
      self->NewMatch = true;
  touch(*self);
}

QJsonObject ProjectWork::signalPeer(const QString &run, const QString &peer,
                                    const QString &attempt,
                                    const QString &intent,
                                    const QJsonObject &evidence) {
  auto *self = active(run);
  if (!self || attempt.isEmpty() ||
      (intent != "request_update" && intent != "verifying" &&
       intent != "reuse" && intent != "offer_evidence"))
    return {
        {"error", "Expected an active turn and a known coordination signal."}};
  for (const auto &entry : std::as_const(Members)) {
    if (&entry != self && entry.Peer == peer && entry.Attempt == attempt) {
      if (intent == "offer_evidence" &&
          (self->Object.isEmpty() || self->Object != entry.Object ||
           self->Hash != entry.Hash || evidence["runId"] != run ||
           evidence["objectId"] != entry.Object ||
           evidence["sha256"] != entry.Hash))
        return {{"error", "Share a complete read from this turn with a peer on "
                          "the same selected object."}};
      const auto id =
          intent == "offer_evidence" ? evidence["id"].toString() : QString{};
      if (self->Target != attempt || self->Intent != intent ||
          self->Evidence != id) {
        self->Evidence = id;
        self->Target = attempt;
        self->Intent = intent;
        touch(*self);
      }
      return {{"posted", true}, {"acknowledged", false}};
    }
  }
  return {{"error", "Peer or run changed. Check current work first."}};
}

bool ProjectWork::needsReview(const QString &run) const {
  const auto *self = active(run);
  if (!self || self->NewMatch)
    return true;
  for (const auto &entry : Members)
    if (entry.visibleTo(*self) && entry.Revision > self->Seen &&
        (self->related(entry) || entry.Target == self->Attempt))
      return true;
  return false;
}

bool ProjectWork::prepareAction(const QString &run, const QString &tool) {
  if (tool != "run_command" && tool != "write_report" &&
      tool != "propose_change" && tool != "add_analysis_object")
    return true;
  if (needsReview(run))
    return false;
  auto &entry = *active(run);
  entry.Action = tool; // Only a built-in category, never its arguments.
  touch(entry);
  return true;
}

void ProjectWork::settleAction(const QString &run, const QString &tool) {
  if (auto *entry = active(run); entry && entry->Action == tool) {
    entry->Action.clear();
    touch(*entry);
  }
}

void ProjectWork::publishReport(const QString &run,
                                const QJsonObject &receipt) {
  if (auto *entry = active(run)) {
    entry->ReportRun = run;
    entry->Report = receipt;
    touch(*entry);
  }
}

QString ProjectWork::Member::verify(const QString &directory) const {
  QString path, issue;
  return ProjectStore::verifyReport(directory, ReportRun, Report, path, issue)
             ? path
             : QString{};
}

QString ProjectWork::verifiedReport(const QString &session, const QString &peer,
                                    const QString &report,
                                    const QString &directory) const {
  const auto self = Members.constFind(session);
  if (self == Members.cend() || self->Peer == peer)
    return {};
  for (const auto &entry : Members)
    if (entry.Peer == peer && !entry.Report.isEmpty() &&
        entry.verify(directory) == report)
      return report;
  return {};
}

QString ProjectWork::matchingReport(const QString &run,
                                    const QString &directory,
                                    const QJsonObject &receipt) const {
  const auto *self = active(run);
  // Two unrelated tasks may both produce a generic result such as "OK".
  // Empty labels and absent objects are not evidence of a shared task.
  if (!self || (self->Topic.isEmpty() && self->Object.isEmpty()))
    return {};
  for (const auto &entry : Members) {
    if (&entry == self || entry.Report.isEmpty() ||
        entry.Topic != self->Topic || entry.Object != self->Object ||
        entry.Hash != self->Hash ||
        entry.Report["sha256"] != receipt["sha256"] ||
        entry.Report["bytes"] != receipt["bytes"])
      continue;
    const auto path = entry.verify(directory);
    if (!path.isEmpty())
      return path;
  }
  return {};
}

QJsonObject ProjectWork::reserveBatch(const QString &session, const QString &id,
                                      const QJsonObject &job) {
  const auto key = QCryptographicHash::hash(
      QJsonDocument(job).toJson(QJsonDocument::Compact),
      QCryptographicHash::Sha256);
  for (const auto &entry : std::as_const(Members))
    if (entry.BatchKey == key)
      return {{"peer", entry.Peer}, {"id", entry.BatchId}};
  auto &owner = Members.find(session).value();
  owner.BatchKey = key;
  owner.BatchId = id;
  owner.BatchStatus = "running";
  touch(owner);
  return {};
}

void ProjectWork::finishBatch(const QString &session, const QString &id,
                              const QString &status) {
  auto owner = Members.find(session);
  if (owner == Members.end() || owner->BatchKey.isEmpty() ||
      owner->BatchId != id)
    return;
  owner->BatchStatus = status;
  owner->BatchKey.clear();
  touch(*owner);
}
} // namespace neverd::harness
