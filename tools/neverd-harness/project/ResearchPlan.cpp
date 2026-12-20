//===- ResearchPlan.cpp - Conversation research steps ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "ResearchPlan.h"

#include "EvidenceStore.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QList>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <utility>

namespace neverd::harness {
namespace {
QStringList sourceEvidence(const QJsonObject &source) {
  QStringList ids;
  const auto primary = source["evidence_id"].toString();
  if (!primary.isEmpty())
    ids.append(primary);
  for (const auto &id : source["evidence_ids"].toArray())
    if (!id.toString().isEmpty())
      ids.append(id.toString());
  ids.removeDuplicates();
  return ids;
}

bool validate(const Project &project, const QJsonObject &plan, QString &error) {
  if (!plan["steps"].isArray() || !plan["questions"].isArray()) {
    error = "Research plan requires steps and questions arrays.";
    return false;
  }
  QSet<QString> ids;
  for (const auto &value : plan["steps"].toArray()) {
    const auto step = value.toObject();
    const auto id = step["id"].toString();
    if (id.isEmpty() || ids.contains(id) ||
        step["title"].toString().trimmed().isEmpty() ||
        !QStringList{"pending", "in_progress", "completed", "blocked"}.contains(
            step["status"].toString()) ||
        !step["summary"].isString() || !step["evidence_ids"].isArray() ||
        (step["status"] == "completed" &&
         step["summary"].toString().trimmed().isEmpty())) {
      error = "Each research step needs a unique ID, title, status, summary "
              "and evidence_ids; completed steps need an outcome.";
      return false;
    }
    ids.insert(id);
    for (const auto &evidenceId : step["evidence_ids"].toArray()) {
      QJsonObject evidence;
      if (!EvidenceStore::read(project, evidenceId.toString(), evidence, error))
        return false;
    }
  }
  for (const auto &question : plan["questions"].toArray())
    if (!question.isString() || question.toString().trimmed().isEmpty()) {
      error = "Open questions must be nonempty strings.";
      return false;
    }
  return true;
}
QString path(const Project &project, const QString &session) {
  const auto directory = ProjectStore::sessionDirectory(project, session);
  return directory.isEmpty() ? QString{}
                             : QDir(directory).filePath("research-plan.json");
}
} // namespace
QString InvestigationNotes::addSource(const QString &callId,
                                      const QString &tool,
                                      const QString &evidenceId,
                                      const QJsonArray &evidenceIds) {
  const QString ref = "R" + QString::number(Sources.size() + 1);
  QJsonObject source{{"call_id", callId}, {"tool", tool}};
  if (!evidenceId.isEmpty())
    source["evidence_id"] = evidenceId;
  if (!evidenceIds.isEmpty())
    source["evidence_ids"] = evidenceIds;
  // Number distinct records in receipt order. Neither hash iteration nor
  // the order of keys in a serialized JSON object determines the indices.
  const auto ids = sourceEvidence(source);
  if (ids.size() > 1) {
    QJsonObject refs;
    for (qsizetype i = 0; i < ids.size(); ++i)
      refs[ref + '.' + QString::number(i + 1)] = ids[i];
    source["evidence_refs"] = refs;
  }
  Sources[ref] = source;
  return ref;
}

QJsonObject InvestigationNotes::evidenceRefs(const QString &source) const {
  return Sources[source].toObject().value("evidence_refs").toObject();
}

QString InvestigationNotes::singleEvidenceId(const QString &source) const {
  const auto dot = source.indexOf('.');
  if (dot >= 0)
    return evidenceRefs(source.left(dot)).value(source).toString();
  const auto ids = sourceEvidence(Sources[source].toObject());
  return ids.size() == 1 ? ids.first() : QString{};
}

QList<std::pair<QString, QString>> InvestigationNotes::records() const {
  QList<std::pair<QString, QString>> records;
  for (auto number = Sources.size(); number > 0; --number) {
    const QString ref = "R" + QString::number(number);
    const auto ids = sourceEvidence(Sources[ref].toObject());
    for (qsizetype i = 0; i < ids.size(); ++i)
      records.append(
          {ids.size() == 1 ? ref : ref + '.' + QString::number(i + 1), ids[i]});
  }
  return records;
}

QJsonObject InvestigationNotes::inputSchema() {
  const QJsonObject text{{"type", "string"}, {"minLength", 1}};
  const QJsonObject list{{"type", "array"}, {"items", text}};
  auto destinations = list;
  destinations["minItems"] = 1;
  auto sources = destinations;
  sources["description"] = "Current research_source labels, e.g. R1 or R2.1";
  destinations["description"] = "Questions or fields addressed";
  const QJsonObject finding{
      {"type", "object"},
      {"properties", QJsonObject{{"id", text},
                                 {"claim", text},
                                 {"answers", destinations},
                                 {"sources", sources}}},
      {"required", QJsonArray{"id", "claim", "answers", "sources"}}};
  const QJsonObject notes{
      {"type", "object"},
      {"properties", QJsonObject{{"findings", QJsonObject{{"type", "array"},
                                                          {"items", finding}}},
                                 {"questions", list},
                                 {"withdraw", list}}},
      {"required", QJsonArray{"findings", "questions"}}};
  return {{"type", "object"},
          {"properties", QJsonObject{{"notes", notes}}},
          {"required", QJsonArray{"notes"}},
          {"additionalProperties", false}};
}

bool InvestigationNotes::update(const QJsonObject &changes, QString &error) {
  const auto textList = [](const QJsonValue &v) {
    if (!v.isArray())
      return false;
    for (const auto &item : v.toArray())
      if (item.toString().trimmed().isEmpty())
        return false;
    return true;
  };
  if (!changes["findings"].isArray() || !textList(changes["questions"]) ||
      (changes.contains("withdraw") && !textList(changes["withdraw"]))) {
    error =
        "Expected findings and questions arrays and an optional withdraw list.";
    return false;
  }
  QHash<QString, QJsonObject> replacements;
  QSet<QString> removed;
  for (const auto &v : changes["withdraw"].toArray())
    removed.insert(v.toString());
  for (const auto &v : changes["findings"].toArray()) {
    const auto f = v.toObject();
    const auto id = f["id"].toString();
    if (id.trimmed().isEmpty() || replacements.contains(id) ||
        removed.contains(id) || f["claim"].toString().trimmed().isEmpty() ||
        !textList(f["answers"]) || f["answers"].toArray().isEmpty() ||
        !textList(f["sources"]) || f["sources"].toArray().isEmpty()) {
      error = "Each finding needs a unique id, claim, answer destinations and "
              "sources.";
      return false;
    }
    for (const auto &ref : f["sources"].toArray())
      if (!Sources.contains(ref.toString()) &&
          singleEvidenceId(ref.toString()).isEmpty()) {
        error = "Unknown research_source: " + ref.toString();
        return false;
      }
    replacements.insert(id, f);
  }
  QJsonArray merged;
  for (const auto &v : Findings) {
    const auto id = v.toObject()["id"].toString();
    if (removed.contains(id))
      continue;
    merged.append(replacements.contains(id) ? replacements.take(id)
                                            : v.toObject());
  }
  for (const auto &v : changes["findings"].toArray()) {
    const auto id = v.toObject()["id"].toString();
    if (replacements.contains(id))
      merged.append(replacements.take(id));
  }
  Findings = merged;
  Questions = changes["questions"].toArray();
  Recorded = true;
  return true;
}

QJsonObject InvestigationNotes::snapshot() const {
  return {
      {"findings", Findings}, {"questions", Questions}, {"sources", Sources}};
}

bool InvestigationNotes::restore(const QJsonObject &state, QString &error) {
  InvestigationNotes restored;
  // Rebuild labels in receipt order, including the per-record aliases. Do
  // not import these records into the new run's observed evidence.
  const auto sources = state["sources"].toObject();
  for (qsizetype i = 1; i <= sources.size(); ++i) {
    const auto source = sources["R" + QString::number(i)].toObject();
    restored.addSource(source["call_id"].toString(), source["tool"].toString(),
                       source["evidence_id"].toString(),
                       source["evidence_ids"].toArray());
  }
  if (!restored.update(state, error))
    return false;
  if (restored.snapshot() != state) {
    error = QCoreApplication::translate("neverd::harness::ProjectStore",
                                        "Invalid saved investigation notes.");
    return false;
  }
  *this = std::move(restored);
  return true;
}

InvestigationNotes::Submission
InvestigationNotes::linkSubmission(QJsonArray findings) const {
  // A working note can support several destinations. Only record an inferred
  // link when its evidence and every declared destination agree.
  struct Note {
    QString Claim;
    QSet<QString> Evidence, Fields, Matched;
    QList<qsizetype> Rows;
    bool Explicit = false;
  };
  QHash<QString, Note> notes;
  for (const auto &entry : Findings) {
    const auto item = entry.toObject();
    auto &note = notes[item["id"].toString()];
    note.Claim = item["claim"].toString().trimmed();
    for (const auto &answer : item["answers"].toArray()) {
      auto field = answer.toString().trimmed();
      if (!field.startsWith('/'))
        field = '/' + field.replace("~", "~0").replace("/", "~1");
      note.Fields.insert(field);
    }
    for (const auto &ref : item["sources"].toArray()) {
      const auto name = ref.toString();
      if (Sources.contains(name)) {
        for (const auto &evidence : sourceEvidence(Sources[name].toObject()))
          note.Evidence.insert(evidence);
      } else {
        note.Evidence.insert(singleEvidenceId(name));
      }
    }
  }

  QStringList issues;
  for (qsizetype i = 0; i < findings.size(); ++i) {
    const auto finding = findings.at(i).toObject();
    const auto declared = finding["note_ids"];
    const bool explicitIds =
        !declared.isUndefined() &&
        (!declared.isArray() || !declared.toArray().isEmpty());
    if (finding["status"] == "not_observed") {
      if (explicitIds)
        issues.append(
            "Only an observed finding can carry investigation note IDs.");
      continue;
    }
    if (notes.isEmpty() && !explicitIds)
      continue;
    QSet<QString> ids;
    for (const auto &id : finding["evidence_ids"].toArray())
      ids.insert(id.toString());
    // Older clients can still declare links. Never silently repair an
    // unknown, withdrawn or unsupported explicit reference.
    if (explicitIds) {
      if (!declared.isArray()) {
        issues.append("note_ids must be an array of recorded finding IDs.");
        continue;
      }
      for (const auto &item : declared.toArray()) {
        const auto id = item.toString();
        auto it = notes.find(id);
        if (it == notes.end())
          issues.append("Unknown investigation finding: " + id);
        else if (!it->Evidence.intersects(ids))
          issues.append(
              "Cite at least one supporting evidence ID for finding: " + id);
        else
          it->Explicit = true;
      }
      continue;
    }
    if (ids.isEmpty())
      continue;

    const auto claim = finding["claim"].toString().trimmed();
    const auto field = finding["field"].toString();
    QList<Note *> exact, byField;
    for (auto &note : notes) {
      if (note.Claim == claim && note.Evidence.intersects(ids))
        exact.append(&note);
      if (!field.isEmpty() && note.Evidence.contains(ids) &&
          std::any_of(note.Fields.cbegin(), note.Fields.cend(),
                      [&](const auto &path) {
                        return field == path || field.startsWith(path + '/');
                      }))
        byField.append(&note);
    }
    const auto &matches = exact.isEmpty() ? byField : exact;
    if (matches.size() != 1)
      continue;
    auto &note = *matches.first();
    note.Rows.append(i);
    if (!exact.isEmpty())
      note.Matched = note.Fields;
    else
      for (const auto &path : note.Fields)
        if (field == path || field.startsWith(path + '/'))
          note.Matched.insert(path);
  }

  // Preserve unlinked observations in the audit record only. They cannot
  // supply a missing binding, create a claim or close an open question.
  QJsonArray unlinked;
  for (const auto &entry : Findings) {
    const auto id = entry.toObject()["id"].toString();
    const auto &note = notes[id];
    if (note.Explicit)
      continue;
    if (note.Matched != note.Fields) {
      unlinked.append(id);
      continue;
    }
    for (const auto i : note.Rows) {
      auto finding = findings.at(i).toObject();
      finding["note_ids"] = QJsonArray{id};
      findings[i] = finding;
    }
  }
  issues.removeDuplicates();
  return {std::move(findings), unlinked, issues.join('\n')};
}

bool ResearchPlan::read(const Project &project, const QString &session,
                        QJsonObject &plan, QString &error) {
  const auto file = path(project, session);
  if (file.isEmpty()) {
    error = QCoreApplication::translate("neverd::harness::ProjectStore",
                                        "Invalid conversation identity.");
    return false;
  }
  const QFileInfo info(file);
  if (info.isSymLink() || info.isJunction() ||
      (info.exists() && !info.isFile())) {
    error = QCoreApplication::translate(
        "neverd::harness::ProjectStore",
        "Expected a regular conversation research plan.");
    return false;
  }
  if (!info.exists()) {
    plan = {{"steps", QJsonArray{}}, {"questions", QJsonArray{}}};
    return true;
  }
  return ProjectStore::readJson(file, plan, error) &&
         validate(project, plan, error);
}
bool ResearchPlan::save(const Project &project, const QString &session,
                        QJsonObject plan, const QString &runId, QString &error,
                        const BeforeWrite &beforeWrite) {
  const auto file = path(project, session);
  if (file.isEmpty()) {
    error = QCoreApplication::translate("neverd::harness::ProjectStore",
                                        "Invalid conversation identity.");
    return false;
  }
  if (!validate(project, plan, error))
    return false;
  plan["version"] = 1;
  plan["runId"] = runId;
  plan["updatedAt"] =
      QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
  if (beforeWrite && !beforeWrite(plan))
    return false;
  return ProjectStore::writeJson(file, plan, error);
}
} // namespace neverd::harness
