//===- ChangeReview.cpp - Reviewable ND project commands ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ChangeReview.h"

#include "Config.h"
#include "WorkbenchLink.h"
#include "project/EvidenceStore.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
struct Text {
  Q_DECLARE_TR_FUNCTIONS(neverd::harness::ChangeReview)
};
QString path(const Project &project, const QString &id) {
  return QDir(ProjectStore::stateDirectory(project))
      .filePath("changes/" + id + ".json");
}
QString display(const QJsonValue &value) {
  if (value.isNull())
    return Text::tr("(inferred by NeverD analysis)");
  if (value.isString())
    return value.toString();
  return QString::fromUtf8(
      QJsonDocument(value.toObject()).toJson(QJsonDocument::Indented));
}
const AnalysisObject *target(const Project &project,
                             const QJsonObject &proposal) {
  for (const auto &object : project.Objects)
    if (object.Id == proposal["objectId"] &&
        object.Sha256 == proposal["sha256"])
      return &object;
  return nullptr;
}
bool read(const Project &project, const QString &id, QJsonObject &proposal,
          QString &error) {
  if (QUuid(id).isNull() || QUuid(id).toString(QUuid::WithoutBraces) != id) {
    error = Text::tr("Invalid change identity.");
    return false;
  }
  if (!ProjectStore::readJson(path(project, id), proposal, error))
    return false;
  if (proposal["version"].toInt() != 1 || proposal["id"] != id ||
      proposal["projectId"] != project.Id || !target(project, proposal) ||
      !QStringList{"rename", "comment", "function_type", "types"}.contains(
          proposal["kind"].toString()) ||
      !proposal["address"].isString() || !proposal.contains("before") ||
      !proposal["after"].isString() || !proposal["rationale"].isString() ||
      !proposal["evidenceIds"].isArray() ||
      !QStringList{"pending", "applied", "undone", "dismissed", "conflict",
                   "failed", "uncertain", "applied_unverified", "no_change"}
           .contains(proposal["status"].toString())) {
    error = Text::tr("Invalid saved change or mismatched analysis object.");
    return false;
  }
  return true;
}
// Compute the available actions for both the UI and command dispatch. The
// dispatcher still re-reads the proposal and verifies evidence before use.
bool canApply(const QJsonObject &proposal, bool undo) {
  if (proposal["liveWriter"].toBool())
    return false;
  if (undo)
    return proposal["status"] == "applied" && proposal["receipt"].isObject();
  return proposal["status"] == "pending" || proposal["status"] == "failed";
}
bool canDismiss(const QJsonObject &proposal) {
  return proposal["status"] == "pending" || proposal["status"] == "failed" ||
         proposal["status"] == "conflict";
}
QString liveAction(const QJsonObject &proposal) {
  if (proposal["kind"] != "rename" ||
      proposal["reviewDigest"].toString().size() != 64)
    return {};
  if (!proposal["liveWriter"].toBool())
    return proposal["status"] == "pending" ? QStringLiteral("rename")
                                           : QString{};
  if (proposal["status"] == "uncertain")
    return "receipt";
  if (proposal["status"] == "applied")
    return "undo";
  return {};
}
// Bind the exact displayed report and immutable proposal, not a model's
// temporary tool URI or a worker's process-local revision counter.
QJsonObject report(const Project &project, const QJsonObject &proposal,
                   QString &error) {
  QStringList citations;
  for (const auto &id : proposal["evidenceIds"].toArray()) {
    QJsonObject evidence;
    if (!EvidenceStore::read(project, id.toString(), evidence, error) ||
        evidence["objectId"] != proposal["objectId"] ||
        evidence["sha256"] != proposal["sha256"] ||
        !workbench::verifiedLocation(evidence) ||
        evidence["location"].toObject()["state"] != proposal["baseState"] ||
        evidence["analysisProject"] != proposal["analysisProject"])
      return {};
    citations.append(
        evidence["tool"].toString() + " · " + evidence["address"].toString() +
        " · " + id.toString() + "\n" +
        evidence["text"].toString().left(kFunctionContextPreviewCharacters));
  }
  if (citations.isEmpty())
    return {};
  QJsonObject result{{"project", proposal["analysisProject"]},
                     {"evidence", citations.join("\n\n")}};
  for (auto key : {"id", "projectId", "objectId", "sha256", "baseState",
                   "address", "before", "after", "rationale"})
    result[key] = proposal[key];
  result["digest"] =
      QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(result).toJson(
                                                       QJsonDocument::Compact),
                                                   QCryptographicHash::Sha256)
                              .toHex());
  return result;
}
class ReviewJob final : public QObject {
public:
  Project ProjectValue;
  AnalysisObject Object;
  QJsonObject Proposal;
  WorkerSession Session;
  WorkerSession::Done Done;
  QJsonObject BeforeHead;
  bool NativeEvidence = false;
  bool Proposing = false, Undo = false, Committed = false, Finished = false;

  explicit ReviewJob(QObject *owner) : QObject(owner), Session(this) {}
  void start(const QString &program, int seconds) {
    Session.start(
        program, Object, Proposing, seconds, [this](const auto &result) {
          // The worker refused the open, before a write was dispatched.
          // Never promote a failed write or an uncertain receipt to pending.
          const auto error = result["error"].toObject();
          if (!Proposing && !Undo && liveAction(Proposal) == "rename" &&
              !Proposal.value("writeAttempted").toBool() &&
              result["status"] == "error" &&
              error["code"] == "project_locked") {
            finish("pending",
                   error["message"].toString(Text::tr("ND command failed.")));
            return;
          }
          if (!accept(result))
            return;
          if (Undo) {
            history([this](QJsonObject head) {
              if (head != Proposal["receipt"].toObject()) {
                finish("applied",
                       Text::tr("ND history changed. This action will not undo "
                                "a later or unrelated command."));
                return;
              }
              if (!recordWrite("uncertain"))
                return;
              Session.request("undo", {}, true, [this](const auto &reply) {
                if (!accept(reply))
                  return;
                Committed = reply["payload"].toObject()["saved"].toBool();
                saveAndFinish();
              });
            });
          } else {
            before([this](QJsonValue value) {
              // A name or comment equal to the current one leaves nothing to
              // review. Report it before a review item exists.
              if (Proposing && value.isString() &&
                  value.toString() == Proposal["after"].toString() &&
                  (Proposal["kind"] == "rename" ||
                   Proposal["kind"] == "comment")) {
                finish("failed",
                       Text::tr("The proposed value equals the current one. "
                                "Supply the new value in after."));
                return;
              }
              if (Proposing) {
                Proposal["before"] = value;
                if (!Proposal.contains("beforeDisplay"))
                  Proposal["beforeDisplay"] = display(value);
                if (Proposal["kind"] == "rename" && NativeEvidence) {
                  Session.request(
                      "history", {{"limit", 1}, {"review", true}}, false,
                      [this](const QJsonObject &response) {
                        const auto state = response["payload"]
                                               .toObject()["state_revision"]
                                               .toString();
                        if (response["status"] == "ok" && state.size() == 64) {
                          Proposal["baseState"] = state;
                          Proposal["analysisProject"] =
                              QFileInfo(Object.Path).canonicalFilePath();
                          QString error;
                          const auto review =
                              report(ProjectValue, Proposal, error);
                          if (!review.isEmpty())
                            Proposal["reviewDigest"] = review["digest"];
                          else {
                            finish("conflict",
                                   Text::tr("The cited evidence is not from "
                                            "this saved project revision."));
                            return;
                          }
                        }
                        finish("pending");
                      });
                  return;
                }
                finish("pending");
              } else if (value != Proposal["before"]) {
                Proposal["current"] = value;
                finish(
                    "conflict",
                    Text::tr("The current ND value differs from the reviewed "
                             "before-value. Generate a fresh proposal."));
              } else {
                history([this](QJsonObject head) {
                  BeforeHead = head;
                  write();
                });
              }
            });
          }
        });
  }
  bool accept(const QJsonObject &result) {
    if (result["status"] == "ok")
      return true;
    const bool saved =
        result["payload"].toObject()["saved"].toBool() || Committed;
    QString state = saved                          ? "applied_unverified"
                    : result["uncertain"].toBool() ? "uncertain"
                                                   : "failed";
    if (Undo && (saved || result["uncertain"].toBool()))
      state = "uncertain";
    else if (Undo)
      state = "applied";
    finish(state, result["error"].toObject()["message"].toString(
                      Text::tr("ND command failed.")));
    return false;
  }
  void before(std::function<void(QJsonValue)> done) {
    const auto kind = Proposal["kind"].toString();
    if (kind == "types") {
      Session.request("local_types_source", {{"language", "c"}}, false,
                      [this, done](const auto &result) {
                        if (!accept(result))
                          return;
                        const auto source =
                            result["payload"].toObject()["source"].toString();
                        const QJsonObject baseline{
                            {"librarySha256",
                             QString::fromLatin1(QCryptographicHash::hash(
                                                     source.toUtf8(),
                                                     QCryptographicHash::Sha256)
                                                     .toHex())}};
                        if (!Proposing) {
                          done(baseline);
                          return;
                        }
                        Proposal["beforeDisplay"] = "";
                        typeDisplay(0, [done, baseline] { done(baseline); });
                      });
      return;
    }
    Session.request(
        "resolve", {{"query", Proposal["address"]}}, false,
        [this, kind, done](const auto &result) {
          if (!accept(result))
            return;
          const auto payload = result["payload"].toObject();
          const auto address = payload["address"].toString();
          if (address.isEmpty()) {
            finish("failed",
                   Text::tr("ND did not resolve the target address."));
            return;
          }
          Proposal["address"] = address;
          if (kind == "rename")
            done(payload["name"].toString());
          else if (kind == "comment")
            done(payload["comment"].toString());
          else
            Session.request(
                "function_attributes", {{"address", address}}, false,
                [this, done](const auto &attributes) {
                  if (accept(attributes))
                    done(attributes["payload"].toObject().contains("type")
                             ? attributes["payload"].toObject()["type"]
                             : QJsonValue(QJsonValue::Null));
                });
        });
  }
  void typeDisplay(qsizetype index, std::function<void()> done) {
    const auto names = Proposal["typeNames"].toArray();
    if (index == names.size()) {
      done();
      return;
    }
    const auto name = names[index].toString();
    Session.request(
        "local_types", {{"filter", name}}, false,
        [this, name, index, done](const auto &result) {
          if (!accept(result))
            return;
          bool exists = false;
          for (const auto &entry :
               result["payload"].toObject()["types"].toArray())
            if (entry.toObject()["name"] == name)
              exists = true;
          if (!exists) {
            Proposal["beforeDisplay"] =
                Proposal["beforeDisplay"].toString() +
                Text::tr("%1: not defined yet").arg(name) + '\n';
            typeDisplay(index + 1, done);
            return;
          }
          Session.request(
              "local_types_source",
              {{"language", "c"},
               {"types", QJsonArray{name}},
               {"dependencies", false},
               {"prototypes", false}},
              false, [this, index, done](const auto &rendered) {
                if (!accept(rendered))
                  return;
                Proposal["beforeDisplay"] =
                    Proposal["beforeDisplay"].toString() +
                    rendered["payload"].toObject()["source"].toString() + '\n';
                typeDisplay(index + 1, done);
              });
        });
  }
  void history(std::function<void(QJsonObject)> done) {
    Session.request(
        "history", {{"offset", 0}, {"limit", 1}}, false,
        [this, done](const auto &result) {
          if (!accept(result))
            return;
          const auto header = result["payload"].toObject();
          if (!header["available"].toBool(true) ||
              header["source_sha256"] != Object.Sha256 ||
              !header["cursor"].isDouble() || !header["total"].isDouble()) {
            finish(
                "failed",
                Text::tr(
                    "ND history is unavailable or belongs to another binary."));
            return;
          }
          QJsonObject receipt{{"source_sha256", header["source_sha256"]},
                              {"cursor", header["cursor"]},
                              {"total", header["total"]}};
          const auto cursor = header["cursor"].toInteger(-1);
          if (cursor < 0 || cursor > header["total"].toInteger(-1)) {
            finish("failed", Text::tr("Invalid ND history cursor."));
            return;
          }
          if (cursor == 0) {
            receipt["head"] = QJsonValue::Null;
            done(receipt);
            return;
          }
          Session.request(
              "history", {{"offset", cursor - 1}, {"limit", 1}}, false,
              [this, receipt, done](const auto &last) mutable {
                if (!accept(last))
                  return;
                const auto rows = last["payload"].toObject()["items"].toArray();
                if (rows.size() != 1 ||
                    !rows[0].toObject()["applied"].toBool()) {
                  finish("failed", Text::tr("ND did not return the latest "
                                            "applied history entry."));
                  return;
                }
                receipt["head"] = rows[0];
                done(receipt);
              });
        });
  }
  void write() {
    const auto kind = Proposal["kind"].toString();
    QString operation;
    QJsonObject payload{{"address", Proposal["address"]}};
    if (kind == "rename") {
      operation = "rename";
      payload["name"] = Proposal["after"];
    } else if (kind == "comment") {
      operation = "annotation_set";
      payload["text"] = Proposal["after"];
    } else if (kind == "function_type") {
      operation = "function_edit";
      payload["attributes"] =
          QJsonObject{{"type", Proposal["after"].toString().trimmed().isEmpty()
                                   ? QJsonValue(QJsonValue::Null)
                                   : Proposal["after"]}};
    } else {
      operation = "local_types_declare";
      payload = {{"source", Proposal["after"]}, {"language", "c"}};
    }
    if (!Session.supports(operation)) {
      finish("failed",
             Text::tr("The configured ND worker lacks %1.").arg(operation));
      return;
    }
    if (!recordWrite("uncertain"))
      return;
    Session.request(operation, payload, true, [this](const auto &result) {
      if (!accept(result))
        return;
      const auto payload = result["payload"].toObject();
      if (payload["saved"].toBool() && !recordCommit())
        return;
      if (!payload["problems"].toArray().isEmpty()) {
        finish(
            "failed",
            Text::tr("ND rejected the declaration:\n%1").arg(display(payload)));
        return;
      }
      saveAndFinish();
    });
  }
  bool recordWrite(const QString &status) {
    Proposal["writeAttempted"] = true;
    QString error;
    auto intent = Proposal;
    intent["status"] = status;
    intent.remove("error");
    if (!ProjectStore::writeJson(path(ProjectValue, Proposal["id"].toString()),
                                 intent, error)) {
      finish("failed", error);
      return false;
    }
    return true;
  }
  bool recordCommit() {
    // A durable acknowledgement rules out a fresh apply, even if the
    // subsequent history lookup never returns or has an invalid payload.
    if (Committed)
      return true;
    Committed = true;
    return recordWrite("applied_unverified");
  }
  void saveAndFinish() {
    // Comments and their undo are staged; all commands need a durable receipt.
    Session.request("save", {}, true, [this](const auto &saved) {
      if (!accept(saved))
        return;
      if (!saved["payload"].toObject()["saved"].toBool()) {
        finish("uncertain", Text::tr("ND did not acknowledge a durable save."));
        return;
      }
      if (Undo) {
        Committed = true;
        finish("undone");
        return;
      }
      if (!recordCommit())
        return;
      history([this](QJsonObject head) {
        if (head == BeforeHead) {
          finish("no_change");
          return;
        }
        Proposal["receipt"] = head;
        finish("applied");
      });
    });
  }
  void finish(QString status, const QString &issue = {}) {
    if (Finished)
      return;
    Finished = true;
    // "failed" is retryable. A failed verification must not reopen an
    // acknowledged write, nor turn a rejected undo into a fresh apply.
    if (status == "failed" && Undo)
      status = Committed ? "uncertain" : "applied";
    else if (!Undo && Committed &&
             (status == "failed" || status == "uncertain"))
      status = "applied_unverified";
    Proposal["status"] = status;
    Proposal["error"] = issue;
    Proposal["updatedAt"] =
        QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    // Seal the receipt before asynchronous worker teardown. The UI still
    // waits for the writer to release its lock before reporting completion.
    QString storageError;
    QJsonObject result;
    if (!Proposal.contains("before")) {
      result["error"] = issue;
    } else if (!ProjectStore::writeJson(
                   path(ProjectValue, Proposal["id"].toString()), Proposal,
                   storageError)) {
      result = {
          {"error",
           Text::tr("Cannot persist the change receipt: %1").arg(storageError)},
          {"status", Committed
                         ? QJsonValue(Undo ? "uncertain" : "applied_unverified")
                         : Proposal["status"]},
          {"proposal", Proposal}};
    } else {
      result = {{"proposal", Proposal}, {"status", Proposal["status"]}};
      if (!issue.isEmpty())
        result["error"] = issue;
    }
    Session.stop([this, result] {
      auto done = std::exchange(Done, nullptr);
      done(result);
      deleteLater();
    });
  }
};
} // namespace
void ChangeReview::propose(const Project &project,
                           const QJsonObject &parameters, const QString &worker,
                           int timeoutSeconds, QObject *owner,
                           WorkerSession::Done done) {
  const AnalysisObject *object = nullptr;
  for (const auto &candidate : project.Objects)
    if (candidate.Id == parameters["object_id"])
      object = &candidate;
  const auto kind = parameters["kind"].toString();
  const auto typeNames = parameters["type_names"].toArray();
  if (kind == "types" &&
      (typeNames.isEmpty() ||
       std::any_of(typeNames.begin(), typeNames.end(), [](const auto &name) {
         return !name.isString() || name.toString().trimmed().isEmpty();
       }))) {
    done({{"error", "Type declarations require type_names listing the affected "
                    "type names for before/after review."}});
    return;
  }
  if (!object ||
      !QStringList{"rename", "comment", "function_type", "types"}.contains(
          kind) ||
      !parameters["after"].isString() || !parameters["rationale"].isString() ||
      !parameters["evidence_ids"].isArray() ||
      (kind != "types" &&
       parameters["address"].toString().trimmed().isEmpty()) ||
      ((kind == "rename" || kind == "types") &&
       parameters["after"].toString().trimmed().isEmpty())) {
    done({{"error", "A change needs a registered object, supported kind, "
                    "target/value, rationale and evidence_ids array."}});
    return;
  }
  QString error;
  bool native = !parameters["evidence_ids"].toArray().isEmpty();
  for (const auto &id : parameters["evidence_ids"].toArray()) {
    QJsonObject evidence;
    if (!EvidenceStore::read(project, id.toString(), evidence, error) ||
        evidence["objectId"] != object->Id) {
      done({{"error", error.isEmpty()
                          ? "Change evidence belongs to a different object."
                          : error}});
      return;
    }
    // A malformed native citation must not downgrade to an offline rename.
    if (kind == "rename" && evidence.contains("location") &&
        !workbench::verifiedLocation(evidence))
      return done(
          {{"error",
            Text::tr("A verified rename with current evidence is required.")}});
    native &= evidence["location"].isObject();
  }
  auto *job = new ReviewJob(owner);
  job->NativeEvidence = native;
  job->ProjectValue = project;
  job->Object = *object;
  job->Done = std::move(done);
  job->Proposing = true;
  job->Proposal = {{"version", 1},
                   {"id", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                   {"projectId", project.Id},
                   {"objectId", object->Id},
                   {"objectName", object->Name},
                   {"sha256", object->Sha256},
                   {"typeNames", typeNames},
                   {"kind", kind},
                   {"address", parameters["address"].toString()},
                   {"after", parameters["after"]},
                   {"rationale", parameters["rationale"]},
                   {"evidenceIds", parameters["evidence_ids"]},
                   {"createdAt", QDateTime::currentDateTimeUtc().toString(
                                     Qt::ISODateWithMs)}};
  job->start(worker, timeoutSeconds);
}
void ChangeReview::apply(const Project &project, const QString &id, bool undo,
                         const QString &worker, int timeoutSeconds,
                         QObject *owner, WorkerSession::Done done) {
  QJsonObject proposal;
  QString error;
  if (!read(project, id, proposal, error)) {
    done({{"error", error}});
    return;
  }
  if (!canApply(proposal, undo)) {
    done({{"error",
           Text::tr("This change is not in an applicable review state.")}});
    return;
  }
  auto *job = new ReviewJob(owner);
  job->ProjectValue = project;
  job->Object = *target(project, proposal);
  job->Proposal = proposal;
  job->Undo = undo;
  job->Done = std::move(done);
  job->start(worker, timeoutSeconds);
}
void ChangeReview::reviewLive(const Project &project, const QString &id,
                              int timeoutSeconds, QObject *owner,
                              WorkerSession::Done done) {
  QJsonObject proposal;
  QString error;
  const auto kind =
      read(project, id, proposal, error) ? liveAction(proposal) : QString{};
  if (kind.isEmpty())
    return done(
        {{"error",
          Text::tr("A verified rename with current evidence is required.")}});
  const auto object = *target(project, proposal);
  auto review = report(project, proposal, error);
  const bool check = kind == "receipt";
  const bool undo = check ? proposal["checkingUndo"].toBool() : kind == "undo";
  if (review["digest"] != proposal["reviewDigest"] ||
      review["project"] != QFileInfo(object.Path).canonicalFilePath())
    return done({{"error", Text::tr("The project, proposal or evidence "
                                    "changed. Refresh the review.")}});
  review["state"] =
      undo ? proposal["receipt"].toObject()["state"] : proposal["baseState"];
  review["undo"] = undo;
  workbench::find(
      owner, object, kind, {}, timeoutSeconds,
      [proposal, review, kind, check, undo, timeoutSeconds, owner, project, id,
       done](const QJsonArray &peers, const QString &) {
        QJsonObject writer;
        for (const auto &value : peers) {
          const auto peer = value.toObject();
          if (QFileInfo(peer["project"].toString()).canonicalFilePath() ==
              review["project"]) {
            if (!writer.isEmpty())
              return done(
                  {{"error",
                    Text::tr("More than one writer matches this project.")}});
            writer = peer;
          }
        }
        if (writer.isEmpty())
          return done(
              {{"error",
                Text::tr(
                    "Open this analysis project in a matching workbench.")}});
        QString error;
        const auto file = path(project, id);
        auto intent = proposal;
        intent["status"] = "uncertain";
        intent["liveWriter"] = true;
        intent["checkingUndo"] = undo;
        intent["writeAttempted"] = true;
        if (!check && !ProjectStore::writeJson(file, intent, error))
          return done({{"error", error}});
        workbench::send(
            owner, writer,
            {{"kind", kind}, {"review", review}, {"state", review["state"]}},
            timeoutSeconds,
            [file, proposal, intent, review, undo, check,
             done](const QJsonObject &response) {
              auto outcome = intent;
              auto issue = response["message"].toString();
              const auto receipt = response["receipt"].toObject();
              const auto status = response["status"].toString();
              if (status == (undo ? "undone" : "applied") &&
                  receipt["id"] == review["id"] &&
                  receipt["digest"] == review["digest"] &&
                  receipt["source_sha256"] == proposal["sha256"] &&
                  receipt["address"] == proposal["address"] &&
                  receipt["name"] == review[undo ? "before" : "after"] &&
                  receipt["state"].toString().size() == 64) {
                outcome["status"] = status;
                outcome[undo ? "undoReceipt" : "receipt"] = receipt;
                outcome.remove("checkingUndo");
              } else if (!check &&
                         (status == "cancelled" || status == "rejected")) {
                outcome = proposal;
              } else if (issue.isEmpty())
                issue = Text::tr("No confirmed receipt. Check the workbench "
                                 "history; do not retry the write.");
              outcome["updatedAt"] =
                  QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
              outcome["error"] = issue;
              QString error;
              if (!ProjectStore::writeJson(file, outcome, error))
                return done({{"status", "uncertain"}, {"error", error}});
              QJsonObject result{{"proposal", outcome},
                                 {"status", outcome["status"]}};
              if (!issue.isEmpty())
                result["error"] = issue;
              else if (status == "cancelled")
                result["status"] = "cancelled";
              done(result);
            });
      });
}

QVariantList ChangeReview::list(const Project &project, QString &error) {
  QVariantList result;
  QDir root(QDir(ProjectStore::stateDirectory(project)).filePath("changes"));
  const auto files = root.entryInfoList({"*.json"}, QDir::Files, QDir::Time);
  for (const auto &file : files) {
    QJsonObject proposal;
    if (!read(project, file.completeBaseName(), proposal, error))
      return {};
    auto item = proposal.toVariantMap();
    item["canApply"] = canApply(proposal, false);
    item["canUndo"] = canApply(proposal, true);
    item["canDismiss"] = canDismiss(proposal);
    item["liveAction"] = liveAction(proposal);
    result.append(item);
  }
  return result;
}
bool ChangeReview::dismiss(const Project &project, const QString &id,
                           QString &error) {
  QJsonObject proposal;
  if (!read(project, id, proposal, error))
    return false;
  if (!canDismiss(proposal)) {
    error = Text::tr("Only unapplied changes can be dismissed.");
    return false;
  }
  proposal["status"] = "dismissed";
  return ProjectStore::writeJson(path(project, id), proposal, error);
}
} // namespace neverd::harness
