//===- EvidenceStore.h - Durable object-bound evidence ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_PROJECT_EVIDENCESTORE_H
#define NEVERD_TOOLS_HARNESS_PROJECT_EVIDENCESTORE_H
#include "ProjectStore.h"

namespace neverd::harness {
class EvidenceStore {
public:
  // Accept the exact link spelling emitted by ND. Callers must still check
  // identity, ownership and visibility in the active task.
  static QString idFromReference(const QString &reference);
  static QJsonObject resultMetadata(const QJsonObject &result);
  static QString resultText(const QJsonObject &result);
  static QJsonObject descriptor(const Project &project,
                                const AnalysisObject &object,
                                const QString &runId, const QString &tool,
                                const QJsonObject &arguments,
                                const QJsonObject &result);
  static bool save(const Project &project, QJsonObject evidence,
                   const QString &text, QString &error);
  // The evidence reader pages a document as header + code. Runtime and
  // export offsets always refer to the original bytes saved on disk.
  // Descriptor validates the saved identity and object binding without
  // loading a page. It is not proof of the integrity of the content.
  enum class View { Stored, Reader, Descriptor };
  static bool read(const Project &project, const QString &reference,
                   QJsonObject &evidence, QString &error, qint64 offset = 0,
                   View view = View::Stored);
  static QJsonObject reference(const QJsonObject &evidence);
  static bool validateReference(const QJsonObject &value, QString &error);
  static bool validateBindings(const Project &project,
                               const QJsonArray &references, QString &error);
};
} // namespace neverd::harness
#endif
