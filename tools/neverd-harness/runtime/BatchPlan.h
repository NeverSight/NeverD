//===- BatchPlan.h - Reviewed batch manifest -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Manifest validation, release identity and local file tree fingerprints.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H

#include "ExpertCheck.h"
#include "project/ProjectStore.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

namespace neverd::harness {
struct BatchItem {
  QString Id, Input, Expert;
  // Optional exact coverage counts from the trusted checker, not the runner.
  QJsonObject Checks, ReplayChecks;
  // Reviewed, item-local data exposed only through read_candidate.
  QJsonObject ProposalGuide;
  QString Batch;
  QString output() const { return Batch.isEmpty() ? Id : Batch + "/" + Id; }
};

// A release covers the entire prefix through End, not just the latest inputs.
struct BatchStep {
  QString Id;
  qsizetype End;
};

// Paths in a manifest are relative to its project, not to a model-selected
// working directory. Only a direct client may approve these three programs.
struct BatchPlan {
  QString ProjectRoot, File, Name, Task, Seed, Publish, Current;
  ExpertScript Runner, Checker, Updater;
  QList<BatchItem> Items;
  QList<BatchStep> Batches;
  QJsonObject Previous;
  QByteArray ManifestDigest, PointerDigest;
  QString revision() const;
  QString base() const;
  QJsonArray updateCommand(const QString &chain, const QString &fixes,
                           const QString &next) const;
  bool load(const Project &project, const QString &file, QString &error);
  bool unchanged(QString &error) const;
  bool advance(const QJsonObject &published, QString &error);
  // Roll back exactly one generation after verifying the target on disk.
  QJsonObject rollback(const QString &expected, QString &error) const;
  QJsonObject preview() const;
};

// The data bytes never travel over the workspace or model protocol. Tree
// fingerprints include relative names and content, including binary files.
struct BatchTree {
  QString Digest, Error;
  qsizetype Files = 0;
};
BatchTree batchTree(const QString &path, const QString &copy = {});
bool createBatchDirectory(const QString &path, QString &error);
bool createFreshBatchDirectory(const QString &path, QString &error);
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H
