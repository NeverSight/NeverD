//===- ExpertCheck.h - Explicit, single-delivery file check -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A local user's one-shot checkout of a text target and a trusted checker.
/// Neither model arguments nor saved job receipts can construct this grant.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H

#include "BuiltinTools.h"
#include "project/ProjectStore.h"

#include <QByteArray>
#include <QJsonObject>
#include <memory>

namespace neverd::harness {
class ExpertCheck {
public:
  static std::shared_ptr<ExpertCheck>
  approve(const Project &project, const QJsonObject &settings, QString &error);
  const QString &id() const { return Id; }
  const QString &target() const { return Target; }
  int attempts() const { return Attempts; }
  qint64 tokenBudget() const { return TokenBudget; }
  QJsonObject description() const;
  QJsonObject readCandidate() const;
  QJsonObject writeCandidate(const QString &text);
  builtin::Cancel run(QObject *owner, const QString &runId, builtin::Done done);
  // Recheck the exact bytes and original target after the asynchronous script.
  // The caller records an intent before the atomic replace.
  bool publish(QString &error);

private:
  bool unchanged(QString &error) const;
  QString Id, Directory, Target, Script, Stage;
  QJsonArray Command;
  QByteArray ScriptHash, Original, Candidate;
  int Attempts = 0, TimeoutMs = 0;
  qint64 TokenBudget = 0;
  bool Existed = false, Submitted = false;
};
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_EXPERTCHECK_H
