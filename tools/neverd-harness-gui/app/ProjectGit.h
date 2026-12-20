//===- ProjectGit.h - Manual Git actions in the editor ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One explicitly trusted working tree. No session, model or remote API.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_PROJECTGIT_H
#define NEVERD_TOOLS_HARNESS_APP_PROJECTGIT_H

#include <QObject>
#include <QPoint>
#include <QVariantList>

namespace neverd::harness {

class ProjectGit : public QObject {
  Q_OBJECT
  Q_PROPERTY(QStringList objects MEMBER Objects)
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  Q_PROPERTY(QString branch READ branch NOTIFY statusChanged)
  Q_PROPERTY(QVariantList changes READ changes NOTIFY statusChanged)
  Q_PROPERTY(QVariantList staged READ staged NOTIFY statusChanged)
  Q_PROPERTY(bool canCommit READ canCommit NOTIFY statusChanged)
  Q_PROPERTY(QString problem READ problem NOTIFY statusChanged)
  Q_PROPERTY(QString diff READ diff NOTIFY statusChanged)
  Q_PROPERTY(QString diffPath READ diffPath NOTIFY statusChanged)
  Q_PROPERTY(bool diffStaged READ diffStaged NOTIFY statusChanged)
  Q_PROPERTY(int additions READ additions NOTIFY statusChanged)
  Q_PROPERTY(int deletions READ deletions NOTIFY statusChanged)
  Q_PROPERTY(int lastLine READ lastLine NOTIFY statusChanged)
  Q_PROPERTY(int hunkCount READ hunkCount NOTIFY statusChanged)

public:
  using QObject::QObject;
  bool busy() const;
  QString branch() const;
  QVariantList changes() const;
  QVariantList staged() const;
  bool canCommit() const;
  QString problem() const;
  QString diff() const;
  QString diffPath() const;
  bool diffStaged() const;
  int additions() const;
  int deletions() const;
  int lastLine() const;
  int hunkCount() const;

  /// One-based patch rows. Zero on either side means there is no line.
  Q_INVOKABLE QPoint lineNumbers(int row) const;
  Q_INVOKABLE int nextHunk(int row, bool backward) const;

  Q_INVOKABLE void trust(const QString &directory);
  Q_INVOKABLE void refresh();
  Q_INVOKABLE void showDiff(const QString &relative, bool staged);
  Q_INVOKABLE void stage(const QString &relative, bool stage);
  Q_INVOKABLE void commit(const QString &message);

signals:
  void busyChanged();
  void statusChanged();
  void committed();
  void diffReady();

private:
  enum class Operation { Refresh, Diff, Stage, Unstage, Commit };
  void run(Operation operation, const QString &file = {}, bool staged = false,
           const QString &message = {});

  void indexDiff();

  bool Busy = false;
  bool CanCommit = false;
  bool DiffStaged = false;
  QString Directory;
  QStringList Objects;
  QString Branch;
  QString Problem;
  QString Diff;
  QList<QPoint> Lines;
  QList<int> Hunks;
  int Added = 0;
  int Removed = 0;
  int LastLine = 0;
  QString DiffPath;
  QVariantList Changes;
  QVariantList Staged;
  QByteArray Snapshot;
};

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_APP_PROJECTGIT_H
