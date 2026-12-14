//===- EvidenceReview.cpp - Evidence follow-up ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match unresolved findings to pending reads in the same analysis context.
//===----------------------------------------------------------------------===//
#include "EvidenceReview.h"

#include "project/EvidenceStore.h"

#include <algorithm>
#include <iterator>

namespace neverd::harness {
qint64 EvidenceReview::Page::advance(const QJsonObject &page) {
  auto begin = page["offset"].toInteger(-1);
  const auto next = page["next_offset"].toInteger(-1);
  const auto total = page["total_lines"].toInteger(-1);
  auto end = next < 0 ? total : next;
  // Older providers only reported a cursor. Never infer a range from it.
  if (begin < 0 || end <= begin)
    return next;
  auto it = Read.upperBound(begin);
  if (it != Read.begin() && std::prev(it).value() >= begin)
    --it;
  while (it != Read.end() && it.key() <= end) {
    begin = std::min(begin, it.key());
    end = std::max(end, it.value());
    it = Read.erase(it);
  }
  Read.insert(begin, end);
  // The first page may deliberately start after the prelude. A later jump
  // to the end cannot close a gap after the first observed range.
  const auto cursor = Read.first();
  return total >= 0 && cursor >= total ? -1 : cursor;
}

void EvidenceReview::record(const QString &tool, const QJsonObject &result) {
  // Keep pointers only. A saved preview and a later page use different cursors.
  const auto source = result["research_source"];
  if (tool == "read_evidence") {
    const auto id = result["id"].toString();
    const auto cursor = result["nextOffset"].toInteger(-1);
    if (cursor < 0)
      Previews.remove(id);
    else
      Previews[id] = QJsonObject{{"source", source},
                                 {"tool", tool},
                                 {"evidence_id", id},
                                 {"offset", QString::number(cursor)}};
    return;
  }
  if (tool == "inspect_function" || tool == "read_decompilation") {
    Hints.remove("entry");
    Hints.remove("reference");
    const auto refs = result["evidence_refs"].toObject();
    const auto rememberPage = [&](const QJsonObject &page) {
      if (!page.contains("address"))
        return;
      const auto id = (tool == "read_decompilation" ? result : page)
                          .value("evidence_id")
                          .toString();
      if (id.isEmpty())
        return;
      // Keep the same record label as the page presented to the model.
      const auto it = std::find(refs.begin(), refs.end(), QJsonValue(id));
      const auto label = it == refs.end() ? source : QJsonValue(it.key());
      Hints["implementation"] = QJsonObject{
          {"source", label},
          {"address", page["address"]},
          {"check", "Verify uncertain values against their use and source."}};
      if (page["preview_truncated"].toBool() &&
          page["evidence_complete"].toBool())
        Previews[id] = QJsonObject{
            {"source", label}, {"tool", "read_evidence"}, {"evidence_id", id}};
      const QStringList key{
          result["object_id"].toString(), page["address"].toString(),
          page["revision"].toString(), page["representation"].toString()};
      auto &pending = Pages[key];
      pending.EvidenceIds.insert(id);
      const auto cursor = pending.advance(page);
      if (cursor < 0) {
        pending.Lead = {};
        return;
      }
      if (pending.Lead["offset"].toInteger(-1) == cursor)
        return;
      pending.Lead = QJsonObject{{"source", label},
                                 {"tool", "read_decompilation"},
                                 {"evidence_id", id},
                                 {"object_id", result["object_id"]},
                                 {"address", page["address"]},
                                 {"offset", cursor},
                                 {"representation", page["representation"]},
                                 {"expected_revision", page["revision"]}};
      if (page["body_offset"].toInteger(-1) > cursor)
        pending.Lead["body_offset"] = page["body_offset"];
    };
    if (tool == "read_decompilation")
      rememberPage(EvidenceStore::resultMetadata(result));
    else if (result["contexts"].isArray()) {
      for (const auto &entry : result["contexts"].toArray())
        rememberPage(entry.toObject()["pseudocode"].toObject());
    } else
      rememberPage(result["pseudocode"].toObject());
    return;
  }
  if (tool == "find_string_references") {
    const auto page = result.contains("rows")
                          ? result
                          : EvidenceStore::resultMetadata(result);
    if (!page["rows"].toArray().isEmpty())
      Hints["reference"] = QJsonObject{
          {"source", source},
          {"check", "Inspect the relevant function_address and verify the "
                    "referenced data."}};
  }
  if ((tool == "inspect_binary_overview" || tool == "project_metadata") &&
      !Hints.contains("implementation"))
    Hints["entry"] = QJsonObject{
        {"source", source},
        {"check", "Check the relevant entry or function and its data."}};
}

EvidenceReview::Decision EvidenceReview::decide(const QJsonArray &findings,
                                                const QStringList &missing,
                                                bool hasQuestions, bool hasGaps,
                                                bool reviewAllGaps) const {
  if (!hasQuestions && missing.isEmpty() && !hasGaps)
    return {};

  // Only the runtime can mark a cited, unwitnessed null as unresolved.
  // A free-form gap alone cannot account for an unsupported non-null value.
  const QSet<QString> fields(missing.begin(), missing.end());
  QSet<QString> unknown;
  QSet<QString> assigned;
  QMap<QString, QStringList> cited;
  for (const auto &item : findings) {
    const auto finding = item.toObject();
    const auto field = finding["field"].toString();
    for (const auto &id : finding["evidence_ids"].toArray())
      assigned.insert(id.toString());
    if (!fields.isEmpty() && !fields.contains(field))
      continue;
    if (finding["field_status"] == "unresolved")
      unknown.insert(field);
    else if (!field.isEmpty() && fields.isEmpty() && !hasQuestions &&
             !reviewAllGaps)
      // A free-text gap does not identify a covered field for another read.
      continue;
    for (const auto &id : finding["evidence_ids"].toArray()) {
      auto &targets = cited[id.toString()];
      if (!field.isEmpty() && !targets.contains(field))
        targets.append(field);
    }
  }

  Decision decision;
  const auto linked = [](QJsonObject lead, const QStringList &targets) {
    if (!targets.isEmpty())
      lead["fields"] = QJsonArray::fromStringList(targets);
    return lead;
  };
  for (auto it = Previews.cbegin(); it != Previews.cend(); ++it)
    if (cited.contains(it.key())) {
      decision.Leads["preview"] = linked(it.value(), cited.value(it.key()));
      break;
    }
  for (const auto &page : Pages) {
    if (page.Lead.isEmpty())
      continue;
    // The current cursor also serves findings that cited an earlier page.
    QStringList targets;
    bool relevant = false;
    for (const auto &id : page.EvidenceIds) {
      const auto it = cited.constFind(id);
      if (it != cited.cend()) {
        relevant = true;
        targets.append(it.value());
      }
    }
    if (relevant) {
      targets.removeDuplicates();
      targets.sort();
      decision.Leads["page"] = linked(page.Lead, targets);
      break;
    }
  }

  const auto pending =
      std::find_if(Pages.cbegin(), Pages.cend(),
                   [](const Page &p) { return !p.Lead.isEmpty(); });
  if (hasQuestions)
    decision.Reason = "open_questions";
  else if (!missing.isEmpty() && (!hasGaps || unknown != fields))
    decision.Reason = "missing_binding";
  else if (!decision.Leads.isEmpty())
    decision.Reason = "cited_continuation";
  else if ((reviewAllGaps || findings.isEmpty()) &&
           (!missing.isEmpty() || !Previews.isEmpty() ||
            pending != Pages.cend() || Hints.contains("reference") ||
            Hints.contains("entry"))) {
    decision.Reason = reviewAllGaps ? "all_gaps" : "no_findings";
  } else if (!unknown.isEmpty() && pending != Pages.cend()) {
    // A required unknown can have a relevant unread page outside its
    // citations. Offer one unassigned lead only in the cited object and
    // revision. A page already bound to a different field stays there.
    QMap<QStringList, QStringList> scopes;
    for (auto it = Pages.cbegin(); it != Pages.cend(); ++it) {
      const auto &key = it.key();
      if (key[0].isEmpty() || key[2].isEmpty())
        continue;
      for (const auto &id : it->EvidenceIds)
        for (const auto &field : cited.value(id))
          if (unknown.contains(field))
            scopes[{key[0], key[2]}].append(field);
    }
    for (auto it = pending; it != Pages.cend(); ++it) {
      if (it->Lead.isEmpty() || it->EvidenceIds.intersects(assigned))
        continue;
      auto targets = scopes.value({it.key()[0], it.key()[2]});
      if (targets.isEmpty())
        continue;
      targets.removeDuplicates();
      targets.sort();
      decision.Reason = "unresolved_field";
      decision.Leads["page"] = linked(it->Lead, targets);
      break;
    }
    return decision;
  } else
    return {};

  if (decision.Leads.isEmpty()) {
    decision.Leads = Hints;
    if ((reviewAllGaps || findings.isEmpty()) && !Previews.isEmpty())
      decision.Leads["preview"] = Previews.first();
    if ((reviewAllGaps || findings.isEmpty()) && pending != Pages.cend())
      decision.Leads["page"] = pending->Lead;
  }
  return decision;
}
} // namespace neverd::harness
