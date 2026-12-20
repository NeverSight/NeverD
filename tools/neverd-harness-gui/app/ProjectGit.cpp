//===- ProjectGit.cpp - Manual Git actions in the editor ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProjectGit.h"

#include "Config.h"
#include "ProjectDocument.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringTokenizer>
#include <QtConcurrentRun>
#include <algorithm>
#include <iterator>
#include <utility>

namespace neverd::harness {
namespace {

struct Result {
  QString Branch;
  QVariantList Changes;
  QVariantList Staged;
  QByteArray Snapshot;
  bool Initial = false;
  bool CanCommit = false;
  bool Committed = false;
  QString Problem;
  QString Diff;
};

class WorkingTree {
public:
  WorkingTree(QString root, QStringList objects)
      : Root(std::move(root)), Objects(std::move(objects)) {}

  bool read(Result &result) {
    if (Root.isEmpty() || QFileInfo(Root).canonicalFilePath() != Root ||
        !QFileInfo::exists(QDir(Root).filePath(".git")))
      return fail(
          ProjectGit::tr("Open a Git working tree at the project root."));
    QStringList paths;
    for (const auto &path : qEnvironmentVariable("PATH").split(
             QDir::listSeparator(), Qt::SkipEmptyParts)) {
      if (QDir::isAbsolutePath(path) && !isRemotePath(path))
        paths.append(path);
    }
    if (!paths.isEmpty())
      Program = QStandardPaths::findExecutable("git", paths);
    const auto executable = QFileInfo(Program).canonicalFilePath();
    if (Program.isEmpty() || executable.isEmpty() ||
        isContainedRelativePath(QDir(Root).relativeFilePath(executable)))
      return fail(
          ProjectGit::tr("Install Git on your PATH outside this project."));
    if (!invoke({"rev-parse", "--show-toplevel", "--absolute-git-dir"}))
      return false;
    const auto directories = Output.split('\n');
    if (directories.size() != 3 || !directories.last().isEmpty() ||
        QFileInfo(QString::fromUtf8(directories[0])).canonicalFilePath() !=
            Root)
      return fail(
          ProjectGit::tr("Open a Git working tree at the project root."));
    const QDir git(QString::fromUtf8(directories[1]));
    for (const auto *marker :
         {"MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "rebase-apply",
          "rebase-merge", "sequencer", "BISECT_START"})
      if (git.exists(marker))
        return fail(ProjectGit::tr(
            "Finish the pending Git operation or resolve conflicts first."));

    if (!invoke({"status", "--porcelain=v2", "-z", "--branch", "--no-renames",
                 "--no-ahead-behind", "--untracked-files=all",
                 "--ignore-submodules=none"}))
      return false;

    // -z gives literal paths (spaces, quotes, tabs and newlines included).
    // Restrict parsing to explicit v2 records. Don't hide an unrecognized
    // index entry and offer to commit a list that doesn't describe it.
    const auto malformed =
        ProjectGit::tr("Git returned an unsupported status or file name.");
    bool blocked = false;
    bool hasHead = false;
    result.Snapshot = git.absolutePath().toUtf8() + '\0';
    for (const auto &line : Output.split('\0')) {
      if (line.isEmpty())
        continue;
      if (!line.isValidUtf8())
        return fail(malformed);
      if (line.startsWith("# ")) {
        if (line.startsWith("# branch.oid ")) {
          hasHead = true;
          result.Initial = line.endsWith("(initial)");
          result.Snapshot += line + '\0';
        } else if (line.startsWith("# branch.head ")) {
          result.Branch = QString::fromUtf8(line.sliced(14));
          result.Snapshot += line + '\0';
        }
        continue;
      }
      if (line.startsWith("u "))
        return fail(ProjectGit::tr(
            "Finish the pending Git operation or resolve conflicts first."));
      const bool untracked = line.startsWith("? ");
      qsizetype start = 2;
      if (!untracked) {
        if (!line.startsWith("1 ") || line.size() < 6 || line[4] != ' ')
          return fail(malformed);
        // Skip XY, submodule, three modes and the two object names.
        for (int i = 0; i < 7; ++i) {
          start = line.indexOf(' ', start) + 1;
          if (!start)
            return fail(malformed);
        }
      }
      const auto path = QString::fromUtf8(line.sliced(start));
      if (path.isEmpty() || path.toUtf8() != line.sliced(start))
        return fail(malformed);
      if (untracked && isHarnessStatePath(path))
        continue;
      const auto x = untracked ? '.' : line[2];
      const auto y = untracked ? '?' : line[3];
      const bool available =
          (untracked || line[5] == 'N') &&
          isProjectFile(Root, path, Objects, x == 'D' || y == 'D');
      const auto entry = [&](char change) {
        return QVariantMap{{"path", path},
                           {"status", QString(QChar::fromLatin1(change))},
                           {"available", available}};
      };
      if (x != '.') {
        result.Staged.append(entry(x));
        blocked |= !available;
        // Includes mode and index object ID, not just filenames/counts.
        result.Snapshot += line + '\0';
      }
      if (y != '.')
        result.Changes.append(entry(y));
    }
    if (!hasHead || result.Branch.isEmpty())
      return fail(malformed);
    result.CanCommit = !result.Staged.isEmpty() && !blocked;
    return true;
  }

  bool change(const Result &status, const QString &path, bool stage) {
    if (!item(status, path, !stage).value("available").toBool())
      return fail(ProjectGit::tr(
          "The change is unavailable. Refresh and review it again."));
    if (stage)
      return invoke({"add", "--", path});
    // There is no HEAD to restore from before the first commit.
    if (status.Initial)
      return invoke({"rm", "--cached", "--", path});
    return invoke({"restore", "--staged", "--", path});
  }

  bool diff(Result &status, const QString &path, bool staged) {
    const auto selected = item(status, path, staged);
    if (!selected.value("available").toBool())
      return fail(ProjectGit::tr(
          "The change is unavailable. Refresh and review it again."));
    const bool untracked = selected.value("status") == "?";
    QStringList args{"diff", "--no-ext-diff", "--no-textconv", "--no-color",
                     "--no-renames"};
    if (staged)
      args << "--cached";
    if (untracked)
      args << "--no-index" << "--" << "/dev/null" << path;
    else
      args << "--" << path;
    if (!invoke(args, untracked, kMaxPreviewBytes))
      return false;
    if (!Output.isValidUtf8() || Output.contains('\0'))
      return fail(ProjectGit::tr("Only UTF-8 text diffs can be displayed."));
    status.Diff = QString::fromUtf8(Output);
    return true;
  }

  bool commit(const Result &status, const QByteArray &reviewed,
              const QString &message) {
    if (!status.CanCommit || status.Snapshot != reviewed)
      return fail(ProjectGit::tr("The branch or staged changes changed. Review "
                                 "them again before committing."));
    if (message.trimmed().isEmpty() || message.contains(QChar::Null))
      return fail(ProjectGit::tr("Enter a commit message."));
    // No pathspec, --all, automatic staging, push or automatic retry.
    return invoke({"commit", "-m", message});
  }

  QString Problem;

private:
  const QString Root;
  const QStringList Objects;
  QString Program;
  QByteArray Output;

  bool fail(const QString &problem) {
    Problem = problem;
    return false;
  }

  static QVariantMap item(const Result &result, const QString &path,
                          bool staged) {
    const auto &list = staged ? result.Staged : result.Changes;
    for (const auto &value : list)
      if (value.toMap().value("path") == path)
        return value.toMap();
    return {};
  }

  bool invoke(const QStringList &args, bool noIndex = false,
              qint64 limit = kMaxEditorBytes) {
    QProcess process;
    process.setWorkingDirectory(Root);
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const auto &key : environment.keys())
      if (key.startsWith("GIT_", Qt::CaseInsensitive))
        environment.remove(key);
    environment.insert("GIT_TERMINAL_PROMPT", "0");
    environment.insert("GIT_NO_LAZY_FETCH", "1");
    environment.insert("GIT_EDITOR", "false");
    process.setProcessEnvironment(environment);
    process.setStandardInputFile(QProcess::nullDevice());
    QStringList options{"--no-pager",           "--no-optional-locks",
                        "--literal-pathspecs",  "-c",
                        "core.quotePath=false", "-c",
                        "color.ui=false"};
    process.start(Program, options + args);
    if (!process.waitForStarted())
      return fail(process.errorString());
    Output.clear();
    QByteArray diagnostics;
    // Status and diff output must be complete to be usable. Stage and
    // commit need only the exit code: don't interrupt a write because
    // a local hook prints a long log.
    const bool writing = args.first() == "add" || args.first() == "rm" ||
                         args.first() == "restore" || args.first() == "commit";
    QElapsedTimer timer;
    timer.start();
    do {
      if (process.state() != QProcess::NotRunning)
        process.waitForReadyRead(100);
      Output.append(process.readAllStandardOutput());
      diagnostics.append(process.readAllStandardError());
      if (writing) {
        Output.clear();
        if (diagnostics.size() > kMaxExecutionResultBytes)
          diagnostics.remove(0, diagnostics.size() - kMaxExecutionResultBytes);
      }
      const bool tooLarge = Output.size() > limit || diagnostics.size() > limit;
      if (tooLarge || timer.elapsed() > kGitCommandTimeoutMs) {
        process.kill();
        process.waitForFinished();
        return fail(
            tooLarge
                ? ProjectGit::tr("Git output exceeds %1 KiB. Narrow the change "
                                 "or use Git directly.")
                      .arg(limit / 1024)
                : ProjectGit::tr(
                      "Git timed out. Check the repository before retrying."));
      }
    } while (process.state() != QProcess::NotRunning);
    if (process.exitStatus() == QProcess::NormalExit &&
        (process.exitCode() == 0 || (noIndex && process.exitCode() == 1)))
      return true;
    const auto reason = QString::fromUtf8(diagnostics).trimmed();
    return fail(reason.isEmpty() ? process.errorString() : reason);
  }
};

} // namespace

bool ProjectGit::busy() const { return Busy; }
QString ProjectGit::branch() const { return Branch; }
QVariantList ProjectGit::changes() const { return Changes; }
QVariantList ProjectGit::staged() const { return Staged; }
bool ProjectGit::canCommit() const { return CanCommit; }
QString ProjectGit::problem() const { return Problem; }
QString ProjectGit::diff() const { return Diff; }
QString ProjectGit::diffPath() const { return DiffPath; }
bool ProjectGit::diffStaged() const { return DiffStaged; }

int ProjectGit::additions() const { return Added; }
int ProjectGit::deletions() const { return Removed; }
int ProjectGit::lastLine() const { return LastLine; }
int ProjectGit::hunkCount() const { return Hunks.size(); }

QPoint ProjectGit::lineNumbers(int row) const {
  return row > 0 ? Lines.value(row - 1) : QPoint{};
}

int ProjectGit::nextHunk(int row, bool backward) const {
  if (Hunks.isEmpty())
    return 0;
  if (backward) {
    const auto it = std::lower_bound(Hunks.begin(), Hunks.end(), row);
    return it == Hunks.begin() ? Hunks.last() : *std::prev(it);
  }
  const auto it = std::upper_bound(Hunks.begin(), Hunks.end(), row);
  return it == Hunks.end() ? Hunks.first() : *it;
}

void ProjectGit::indexDiff() {
  // One file, unified patch. Leave metadata and "no newline" markers
  // unnumbered. A deletion occupies no line on the right (and vice versa).
  Lines.clear();
  Hunks.clear();
  Added = Removed = LastLine = 0;
  if (Diff.isEmpty())
    return;
  static const QRegularExpression header(
      R"(^@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@)");
  int before = 0, after = 0;
  for (const auto line : QStringView(Diff).tokenize(u'\n')) {
    QPoint numbers;
    if (line.startsWith(u"@@ ")) {
      const auto match = header.matchView(line);
      if (match.hasMatch()) {
        before = match.capturedView(1).toInt();
        after = match.capturedView(2).toInt();
        Hunks.append(Lines.size() + 1);
      }
    } else if (!Hunks.isEmpty()) {
      if (line.startsWith(u'+')) {
        numbers.setY(after++);
        ++Added;
      } else if (line.startsWith(u'-')) {
        numbers.setX(before++);
        ++Removed;
      } else if (line.startsWith(u' ')) {
        numbers = QPoint(before++, after++);
      }
      LastLine = std::max({LastLine, numbers.x(), numbers.y()});
    }
    Lines.append(numbers);
  }
}

void ProjectGit::trust(const QString &directory) {
  if (Busy || directory.isEmpty() || isRemotePath(directory))
    return;
  Directory = QFileInfo(directory).canonicalFilePath();
  Snapshot.clear();
  refresh();
}

void ProjectGit::refresh() { run(Operation::Refresh); }

void ProjectGit::showDiff(const QString &relative, bool staged) {
  run(Operation::Diff, relative, staged);
}

void ProjectGit::stage(const QString &relative, bool stage) {
  run(stage ? Operation::Stage : Operation::Unstage, relative);
}

void ProjectGit::commit(const QString &message) {
  run(Operation::Commit, {}, false, message);
}

void ProjectGit::run(Operation operation, const QString &file, bool staged,
                     const QString &message) {
  if (Busy || Directory.isEmpty())
    return;
  Busy = true;
  emit busyChanged();
  auto *watcher = new QFutureWatcher<Result>(this);
  connect(watcher, &QFutureWatcherBase::finished, this,
          [this, watcher, file, staged, operation] {
            const auto result = watcher->result();
            watcher->deleteLater();
            Branch = result.Branch;
            Changes = result.Changes;
            Staged = result.Staged;
            Snapshot = result.Snapshot;
            CanCommit = result.CanCommit;
            Problem = result.Problem;
            Diff = result.Diff;
            indexDiff();
            const bool preview =
                operation == Operation::Diff && Problem.isEmpty();
            DiffPath = preview ? file : QString{};
            DiffStaged = preview && staged;
            Busy = false;
            emit statusChanged();
            emit busyChanged();
            if (preview)
              emit diffReady();
            if (result.Committed)
              emit committed();
          });
  watcher->setFuture(QtConcurrent::run([root = Directory, objects = Objects,
                                        reviewed = Snapshot, operation, file,
                                        staged, message] {
    WorkingTree git(root, objects);
    Result status;
    if (!git.read(status)) {
      Result failed;
      failed.Problem = git.Problem;
      return failed;
    }
    if (operation == Operation::Diff)
      git.diff(status, file, staged);
    else if (operation != Operation::Refresh) {
      const bool committing = operation == Operation::Commit;
      const bool success =
          committing ? git.commit(status, reviewed, message)
                     : git.change(status, file, operation == Operation::Stage);
      if (success) {
        status = {};
        if (!git.read(status))
          status = {};
        status.Committed = committing;
      }
    }
    status.Problem = git.Problem;
    return status;
  }));
}

} // namespace neverd::harness
