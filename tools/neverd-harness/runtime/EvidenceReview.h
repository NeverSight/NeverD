//===- EvidenceReview.h - Evidence follow-up -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Track available reads within one user direction. Decisions consume only
/// normalized findings after the submission's evidence checks have succeeded.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_EVIDENCEREVIEW_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_EVIDENCEREVIEW_H

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

namespace neverd::harness {
class EvidenceReview {
public:
  struct Decision {
    QString Reason;
    QJsonObject Leads;
  };

  void record(const QString &tool, const QJsonObject &result);
  Decision decide(const QJsonArray &findings, const QStringList &missing,
                  bool hasQuestions, bool hasGaps, bool reviewAllGaps) const;

private:
  struct Page {
    QSet<QString> EvidenceIds;
    QJsonObject Lead;
    // Disjoint half-open ranges in the original line numbering.
    QMap<qint64, qint64> Read;
    qint64 advance(const QJsonObject &page);
  };
  QMap<QString, QJsonObject> Previews;
  QMap<QStringList, Page> Pages;
  QJsonObject Hints;
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_EVIDENCEREVIEW_H
