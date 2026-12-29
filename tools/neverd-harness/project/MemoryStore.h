//===- MemoryStore.h - Scoped durable Harness memories ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project/object memory, portable provenance, consolidation and task recall.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PROJECT_MEMORYSTORE_H
#define NEVERD_TOOLS_HARNESS_PROJECT_MEMORYSTORE_H

#include "ProjectStore.h"

namespace neverd::harness {
class MemoryStore {
public:
  // Empty objectId addresses the project's memory, never another project.
  // If supplied, filter shared object candidates in place against this
  // notebook's identity, local records and exclusions.
  static bool read(const Project &project, const QString &objectId,
                   QJsonArray &records, QString &error,
                   bool includeInactive = false, QJsonArray *shared = nullptr);
  static bool append(const Project &project, const QString &objectId,
                     const QString &text, QString &error);
  static bool edit(const Project &project, const QString &objectId,
                   const QString &id, const QString &text, QString &error);
  static bool forget(const Project &project, const QString &objectId,
                     const QString &id, QString &error);
  static bool exportFile(const Project &project, const QString &objectId,
                         const QString &path, QString &error);
  static bool importFile(const Project &project, const QString &objectId,
                         const QString &path, QString &error);

  // Validate the whole model result before changing any accepted memory.
  // An exact source quote supports attribution, not semantic verification.
  static bool consolidate(const Project &project, const QJsonObject &source,
                          const QJsonArray &candidates, int &added,
                          QString &error);
  static bool sourceApplied(const Project &project, const QJsonObject &source,
                            bool &applied, QString &error);
  // An exact read is a relevance signal, not evidence. Track the revision
  // opened per notebook and ID, once per completed run.
  static void noteRead(QJsonObject &reads, const QJsonObject &record);
  static bool commitReads(const Project &project, const QJsonObject &reads,
                          QString &error);
  static bool collect(const Project &project, const QString &objectId,
                      const QJsonArray &shared, QJsonArray &records,
                      QString &error);
  // Search full active notes; return a bounded index, not source packets.
  static QJsonArray search(const QJsonArray &records, const QString &query,
                           qsizetype byteBudget);
  static QString recall(const QJsonArray &records, const QString &query,
                        qsizetype byteBudget);
  static QString redact(QString text, const QString &credential = {});
  static QString sourceDirectory(const Project &project);
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_PROJECT_MEMORYSTORE_H
