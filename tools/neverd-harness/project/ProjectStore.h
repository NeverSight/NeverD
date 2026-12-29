//===- ProjectStore.h - Harness project persistence ---------------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project-local objects, conversations and portable object memory records.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_PROJECT_PROJECTSTORE_H
#define NEVERD_TOOLS_HARNESS_PROJECT_PROJECTSTORE_H

#include <QByteArray>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

namespace neverd::harness {
struct AnalysisObject {
  QString Id;
  QString Name;
  QString Path;
  QString Sha256;
  // Unpersisted routing hint. Never grants access to a file or a reader.
  QString ScriptLanguage = {};
};

struct Project {
  QString Id;
  QString Name;
  QString Directory;
  QList<AnalysisObject> Objects;
};

/// The empty ID is the original conversation, stored in place under router/.
struct SessionIndex {
  QStringList Ids{QString{}};
  QString Active;
  QSet<QString> Archived;
  // A display preference, never a change to creation order or active ID.
  QSet<QString> Pinned;
  bool visible(const QString &id) const {
    return Ids.contains(id) && !Archived.contains(id);
  }
  bool saveAfterDeletion(const Project &project, const QStringList &targets,
                         QString &error) const;
  bool save(const Project &project, QString &error) const;
  static bool load(const Project &project, SessionIndex &index, QString &error);
};

struct FingerprintResult {
  QString Path;
  QString Sha256;
  QString Error;
  QString ScriptLanguage = {};
};

class ProjectStore {
public:
  static QString stateDirectory(const QString &directory);
  static QString stateDirectory(const Project &project);
  /// Delete the state kept in \p directory, and nothing else there. False
  /// when something of it remains.
  static bool deleteState(const QString &directory);
  static QString sessionDirectory(const Project &project,
                                  const QString &sessionId);
  // Named workers belong to one conversation, never to the shared object.
  static bool validSubagentName(const QString &name);
  static QString subagentPath(const QString &sessionDirectory,
                              const QString &name);
  static QStringList subagentNames(const QString &sessionDirectory);
  static QString objectDirectory(const Project &project,
                                 const AnalysisObject &object);
  static std::optional<Project> create(const QString &directory,
                                       const QString &name, QString &error);
  static std::optional<Project> open(const QString &directory, QString &error);
  static bool save(const Project &project, QString &error);
  static bool validHash(const QJsonValue &value);
  static FingerprintResult fingerprint(const QString &path,
                                       bool withDisplayHint = false);
  /// Read only the short probe when reopening registered objects.
  static QString scriptLanguageHint(const QString &path);
  static bool
  addObject(Project &project, const FingerprintResult &input, QString &error,
            const std::function<bool(const AnalysisObject &, QString &)>
                &beforeWrite = {});
  static bool relocateObject(Project &project, const QString &objectId,
                             const FingerprintResult &input, QString &error);
  /// Brings the shared files of the NeverD project beside \p from (what a
  /// repository holds of it: load options and asserted function modes,
  /// names, comments, types) to the project folder beside \p to, so that a
  /// relocated file keeps them. Each user's own files (undo history, the
  /// writer lock) stay. Nothing is brought when \p to has a project folder
  /// already, which is then that file's own. \p carried lists the files
  /// brought; false with \p error when one could not be written.
  static bool carryNeverDProject(const QString &from, const QString &to,
                                 QStringList &carried, QString &error);
  // A caller binding an interrupted chat to its saved context can take
  // the digest of the bytes already being read or committed.
  static bool readJson(const QString &path, QJsonObject &value, QString &error,
                       bool optional = false, QByteArray *digest = nullptr);
  static bool writeJson(const QString &path, const QJsonObject &value,
                        QString &error, QByteArray *digest = nullptr);
  static QString reportPath(const QString &runId, const QString &reportId);
  static QJsonObject reportReceipt(const QString &id, const QByteArray &bytes);
  /// Reconcile an interrupted creation. A missing file is not a receipt.
  static bool verifyReport(const QString &directory, const QString &runId,
                           const QJsonObject &pending, QString &verifiedPath,
                           QString &error);
  static bool readConversation(const Project &project, QJsonObject &value,
                               QString &error, const QString &sessionId = {});
  static bool saveConversation(const Project &project, const QJsonObject &value,
                               QString &error, const QString &sessionId = {});
  static bool readMemory(const Project &project, const AnalysisObject &object,
                         QJsonArray &records, QString &error);
  static bool appendMemory(const Project &project, const AnalysisObject &object,
                           const QString &text, QString &error);
  static bool exportMemory(const Project &project, const AnalysisObject &object,
                           const QString &destination, QString &error);
  static bool importMemory(const Project &project, const AnalysisObject &object,
                           const QString &source, QString &error);
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_PROJECT_PROJECTSTORE_H
