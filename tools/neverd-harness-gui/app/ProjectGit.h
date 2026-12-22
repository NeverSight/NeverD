//===- ProjectGit.h - Manual Git actions in the editor ---------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One explicitly trusted working tree. Only the user can publish a branch.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_APP_PROJECTGIT_H
#define NEVERD_TOOLS_HARNESS_APP_PROJECTGIT_H

#include <QHash>
#include <QObject>
#include <QPoint>
#include <QStringView>
#include <QVariantList>

namespace neverd::harness {

class ProjectGit : public QObject {
  Q_OBJECT
  Q_PROPERTY(QStringList objects MEMBER Objects)
  Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
  Q_PROPERTY(QString branch READ branch NOTIFY statusChanged)
  Q_PROPERTY(QString directory READ directory NOTIFY statusChanged)
  Q_PROPERTY(bool canInitialize READ canInitialize NOTIFY statusChanged)
  Q_PROPERTY(
      QString parentRepository READ parentRepository NOTIFY statusChanged)
  Q_PROPERTY(QString head READ head NOTIFY statusChanged)
  Q_PROPERTY(QString upstream READ upstream NOTIFY statusChanged)
  Q_PROPERTY(int ahead READ ahead NOTIFY statusChanged)
  Q_PROPERTY(int behind READ behind NOTIFY statusChanged)
  Q_PROPERTY(QVariantList history READ history NOTIFY historyChanged)
  Q_PROPERTY(QString historyPath READ historyPath NOTIFY historyChanged)
  Q_PROPERTY(
      QString comparisonBase READ comparisonBase NOTIFY comparisonBaseChanged)
  Q_PROPERTY(int historyPage READ historyPage NOTIFY statusChanged)
  Q_PROPERTY(bool moreHistory READ moreHistory NOTIFY statusChanged)
  Q_PROPERTY(QString selectedCommit READ selectedCommit NOTIFY statusChanged)
  Q_PROPERTY(QVariantList commitFiles READ commitFiles NOTIFY statusChanged)
  Q_PROPERTY(QString diffBase READ diffBase NOTIFY statusChanged)
  Q_PROPERTY(QString diffCommit READ diffCommit NOTIFY statusChanged)
  Q_PROPERTY(QStringList remotes READ remotes NOTIFY statusChanged)
  Q_PROPERTY(QVariantMap target READ target NOTIFY statusChanged)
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
  Q_PROPERTY(bool canStageHunk READ canStageHunk NOTIFY statusChanged)

public:
  using QObject::QObject;
  bool busy() const;
  QString branch() const;
  QString directory() const;
  bool canInitialize() const;
  QString parentRepository() const;
  QString head() const;
  QString upstream() const;
  int ahead() const;
  int behind() const;
  QVariantList history() const;
  QString historyPath() const;
  QString comparisonBase() const;
  QString diffBase() const;
  int historyPage() const;
  bool moreHistory() const;
  QString selectedCommit() const;
  QVariantList commitFiles() const;
  QString diffCommit() const;
  QStringList remotes() const;
  QVariantMap target() const;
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
  bool canStageHunk() const;

  /// One-based patch rows. Zero on either side means there is no line.
  Q_INVOKABLE QPoint lineNumbers(int row) const;
  /// Build the read-only column projection on demand. Each display line
  /// retains the exact patch row for each side (zero for a blank spacer).
  Q_INVOKABLE QStringList splitText();
  Q_INVOKABLE QPoint splitRows(int line) const;
  Q_INVOKABLE int splitLine(int row) const;
  /// UTF-16 [start, end) in one side of a paired edit, without +/-.
  Q_INVOKABLE QPoint splitSpan(int row) const;
  /// File line for a working-tree diff row, including an @@ header.
  Q_INVOKABLE int workingLine(int row) const;
  Q_INVOKABLE int nextHunk(int row, bool backward) const;
  Q_INVOKABLE int hunkAt(int row) const;
  /// One result per matching block of the reviewed patch. Ignore context.
  Q_INVOKABLE QVariantList changeOutline(const QString &query) const;
  /// Exact reviewed hunk, including its @@ header. One-based ordinal.
  Q_INVOKABLE QString hunkText(int hunk) const;
  /// TextEdit projection; zero selects the full patch, not a hunk.
  Q_INVOKABLE QString displayPatch(int hunk = 0) const;
  /// Patch header for the mark at a working line or the next one in
  /// the given direction. Staged and historical patches have no marks.
  Q_INVOKABLE int workingHunk(int line, bool backward) const;
  /// (patch row, -1 deletion / 0 modification / 1 insertion) for a
  /// working-file line. A zero row means there is no marker.
  Q_INVOKABLE QPoint changeAt(int line) const;
  Q_INVOKABLE void stageHunk(int row);
  /// Inclusive display rows in the current projection. Report +/- together:
  /// a replacement keeps its paired old and new lines in both views.
  Q_INVOKABLE QPoint selectionCounts(int first, int last, bool split);
  Q_INVOKABLE bool inSelection(int row, int first, int last, bool split) const;
  Q_INVOKABLE void stageSelection(int first, int last, bool split);

  Q_INVOKABLE void trust(const QString &directory);
  Q_INVOKABLE void refresh();
  /// A nested repository needs the enclosing folder shown at confirmation.
  /// It is never a working directory for a Git command.
  Q_INVOKABLE void initialize(const QString &branch,
                              const QString &reviewedParent = {});
  /// An empty path lists the branch. A literal file path opens a read-only
  /// timeline. Only a commit on the current page can be pinned or opened.
  /// A literal query filters the entire timeline before it is paged.
  Q_INVOKABLE void logPage(int page, const QString &path = {},
                           const QString &query = {}, bool byAuthor = false);
  Q_INVOKABLE void pinRevision(const QString &id);
  Q_INVOKABLE void inspectCommit(const QString &id);
  Q_INVOKABLE void showCommitFile(const QString &path);
  /// Read local configuration only. Neither trust nor review contacts a remote.
  Q_INVOKABLE void prepareRemote(const QString &name);
  Q_INVOKABLE void addRemote(const QString &name, const QString &url);
  Q_INVOKABLE void push();
  Q_INVOKABLE void fetch();
  Q_INVOKABLE void showDiff(const QString &relative, bool staged);
  Q_INVOKABLE void stage(const QString &relative, bool stage);
  Q_INVOKABLE void commit(const QString &message);

signals:
  void busyChanged();
  void statusChanged();
  void historyChanged();
  void comparisonBaseChanged();
  void committed();
  void pushed();
  void fetched();
  void diffReady();

private:
  struct Request;
  void run(Request request);

  bool onHistoryPage(const QString &id) const;
  void indexDiff();
  void indexPairs(const QList<QStringView> &lines);
  QByteArray linePatch(int first, int last, bool split) const;
  QByteArray selectedPatch(int hunk) const;

  bool Busy = false;
  bool CanCommit = false;
  bool DiffStaged = false;
  QString Directory;
  QStringList Objects;
  QString Branch;
  bool CanInitialize = false;
  QString ParentRepository;
  QString Head;
  QString Upstream;
  int Ahead = 0;
  int Behind = 0;
  QVariantList History;
  QString HistoryPath;
  QString HistoryFilter;
  QString ComparisonBase;
  QString DiffBase;
  int HistoryPage = 0;
  bool MoreHistory = false;
  QString SelectedCommit;
  QVariantList CommitFiles;
  QString DiffCommit;
  QStringList Remotes;
  QVariantMap Target;
  QString Problem;
  QString Diff;
  QList<QPoint> Lines;
  QList<QPoint> SplitRows;
  QList<int> SplitLines;
  QHash<int, QPoint> SplitSpans;
  struct Hunk {
    int Row;
    qsizetype Offset;
    int FirstChange = 0;
  };
  QList<Hunk> Hunks;
  QHash<int, QPoint> Markers;
  bool CanStageHunk = false;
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
