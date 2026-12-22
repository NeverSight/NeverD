//===- BatchPlan.h - Reviewed batch manifest -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H

#include "ExpertCheck.h"

namespace neverd::harness {
struct BatchItem {
  QString Id, Input, Expert;
};

// Paths in a manifest are relative to its project, not to a model-selected
// working directory. Only a direct client may approve these three programs.
struct BatchPlan {
  QString ProjectRoot, File, Name, Task, Seed, Publish, Current;
  ExpertScript Runner, Checker, Updater;
  QList<BatchItem> Items;
  QJsonObject Previous;
  QByteArray ManifestDigest, PointerDigest;
  QString revision() const;
  bool load(const Project &project, const QString &file, QString &error);
  bool unchanged(QString &error) const;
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
} // namespace neverd::harness
#endif // NEVERD_TOOLS_HARNESS_RUNTIME_BATCHPLAN_H
