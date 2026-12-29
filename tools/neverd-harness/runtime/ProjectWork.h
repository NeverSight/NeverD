//===- ProjectWork.h - Opt-in coordination between main chats --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Live, workspace-local observations, not conversation history or permissions.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_RUNTIME_PROJECTWORK_H
#define NEVERD_TOOLS_HARNESS_RUNTIME_PROJECTWORK_H

#include <QByteArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QString>
#include <QVariantMap>
#include <optional>

namespace neverd::harness {
struct AnalysisObject;

/// One instance per locked standalone project, on the controller's thread.
/// The empty session is the original chat. A run ID is never a session ID.
class ProjectWork final : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  bool configure(const QString &session, const QString &mode,
                 const QString &topic);
  void leave(const QString &session);
  void clear() { Members.clear(); }
  bool joined(const QString &session) const {
    return Members.contains(session);
  }
  QVariantMap view(const QString &session) const;

  void begin(const QString &session, const QString &run,
             const AnalysisObject *object);
  void finish(const QString &run, const QString &status);
  QJsonObject snapshot(const QString &run);
  QJsonObject requestPage(const QString &run, const QString &after);
  void observeFile(const QString &run, const QString &path,
                   const QByteArray &bytes);
  QJsonObject signalPeer(const QString &run, const QString &peer,
                         const QString &attempt, const QString &intent,
                         const QJsonObject &evidence = {});
  bool needsReview(const QString &run) const;
  bool prepareAction(const QString &run, const QString &tool);
  void settleAction(const QString &run, const QString &tool);

  void publishReport(const QString &run, const QJsonObject &receipt);
  QString verifiedReport(const QString &session, const QString &peer,
                         const QString &report, const QString &directory) const;
  QString matchingReport(const QString &run, const QString &directory,
                         const QJsonObject &receipt) const;

  // A user-approved batch can outlive a foreground turn. Only the exact
  // reviewed job is exclusive; never lock an object, a topic or a shell
  // command.
  QJsonObject reserveBatch(const QString &session, const QString &id,
                           const QJsonObject &job);
  void finishBatch(const QString &session, const QString &id,
                   const QString &status);

signals:
  void changed();

private:
  struct Member {
    QString Peer, Mode, Topic;
    QString Run, Attempt, Phase, Object, Hash;
    QString Target, Intent, Evidence, Action;
    QByteArray File;
    bool NewMatch = false;
    std::optional<QString> Page;
    bool visibleTo(const Member &other) const;
    qint64 Revision = 0, Seen = 0;
    QJsonObject Report;
    QString ReportRun;
    QString verify(const QString &directory) const;
    QByteArray BatchKey;
    QString BatchId, BatchStatus;
    bool related(const Member &other) const;
    QJsonObject card(const Member &viewer) const;
  };

  // Only joined chats exist here. An old completion cannot publish to a
  // subsequent run, even when the user has rejoined the same chat.
  QMap<QString, Member> Members;
  qint64 Revision = 0;
  const Member *active(const QString &run) const;
  Member *active(const QString &run);
  void touch(Member &member);
};
} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_RUNTIME_PROJECTWORK_H
