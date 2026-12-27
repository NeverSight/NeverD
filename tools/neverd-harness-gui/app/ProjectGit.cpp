//===- ProjectGit.cpp - Manual Git actions in the editor ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ProjectGit.h"

#include "Config.h"
#include "client/ProjectText.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QStringTokenizer>
#include <QTextBoundaryFinder>
#include <QUrl>
#include <QtConcurrentRun>
#include <algorithm>
#include <iterator>
#include <utility>

namespace neverd::harness {
namespace {

// Highlight the smallest continuous change in a paired line. UTF-16
// offsets are shared with TextEdit; do not split a combined glyph.
QPoint changedSpan(QStringView text, qsizetype prefix, qsizetype suffix) {
  if (prefix + suffix >= text.size() || (!prefix && !suffix))
    return {};
  auto first = prefix;
  auto end = text.size() - suffix;
  QTextBoundaryFinder glyphs(QTextBoundaryFinder::Grapheme, text);
  glyphs.setPosition(first);
  if (!glyphs.isAtBoundary())
    first = glyphs.toPreviousBoundary();
  glyphs.setPosition(end);
  if (!glyphs.isAtBoundary())
    end = glyphs.toNextBoundary();
  return {int(first), int(end)};
}

struct Result {
  QString Branch;
  QString Head;
  QString Upstream;
  int Ahead = 0;
  int Behind = 0;
  bool Missing = false;
  QString ParentRepository;
  QVariantList History;
  bool MoreHistory = false;
  QVariantList Files;
  QStringList Remotes;
  QVariantMap Target;
  bool Pushed = false;
  bool Fetched = false;
  QVariantList Changes;
  QVariantList Staged;
  QByteArray Snapshot;
  bool Initial = false;
  bool CanCommit = false;
  bool Committed = false;
  bool Preview = false;
  bool CanStageHunk = false;
  QString Problem;
  QString Diff;
};

const QRegularExpression &hunkHeader() {
  static const QRegularExpression header(
      R"(^@@ -(\d+)(?:,\d+)? \+(\d+)(?:,\d+)? @@)");
  return header;
}

class WorkingTree {
public:
  WorkingTree(QString root, QStringList objects)
      : Root(std::move(root)), Objects(std::move(objects)) {}

  bool read(Result &result) {
    if (!QFileInfo(Root).isDir() || QFileInfo(Root).canonicalFilePath() != Root)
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
    const QFileInfo metadata(QDir(Root), ".git");
    if (!metadata.exists() && !metadata.isSymLink()) {
      // Trust stops at Root. Detect the nearest enclosing checkout for
      // confirmation, without opening it or running Git in it. A bare repo
      // or an administrative directory is not a new working tree.
      QDir dir(Root);
      for (;;) {
        if (!dir.dirName().compare(".git", Qt::CaseInsensitive) ||
            (dir.exists("HEAD") && dir.exists("objects") && dir.exists("refs")))
          return fail(
              ProjectGit::tr("Open a Git working tree at the project root."));
        if (!dir.cdUp())
          break;
        const QFileInfo entry(dir, ".git");
        if (entry.isSymLink() || entry.isJunction())
          return fail(
              ProjectGit::tr("Open a Git working tree at the project root."));
        if (entry.exists()) {
          result.ParentRepository = dir.absolutePath();
          break;
        }
      }
      result.Missing = true;
      return true;
    }
    // Ask Git whether our working directory is the worktree root. Windows
    // may give Git and Qt different short and long names for that directory.
    // A subdirectory has a prefix. A separate worktree may have no prefix
    // even though the current directory is outside it.
    if (!invoke({"rev-parse", "--is-inside-work-tree", "--show-prefix",
                 "--absolute-git-dir"}))
      return false;
#ifdef Q_OS_WIN
    Output.replace("\r\n", "\n");
#endif
    const auto fields = Output.split('\n');
    if (fields.size() != 4 || fields[0] != "true" || !fields[1].isEmpty() ||
        !QDir::isAbsolutePath(QString::fromUtf8(fields[2])) ||
        !fields.last().isEmpty())
      return fail(
          ProjectGit::tr("Open a Git working tree at the project root."));
    const QDir git(QString::fromUtf8(fields[2]));
    for (const auto *marker :
         {"MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "rebase-apply",
          "rebase-merge", "sequencer", "BISECT_START"})
      if (git.exists(marker))
        return fail(ProjectGit::tr(
            "Finish the pending Git operation or resolve conflicts first."));

    if (!invoke({"status", "--porcelain=v2", "-z", "--branch", "--no-renames",
                 "--ahead-behind", "--untracked-files=all",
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
          if (!result.Initial)
            result.Head = QString::fromLatin1(line.sliced(13));
          result.Snapshot += line + '\0';
        } else if (line.startsWith("# branch.head ")) {
          result.Branch = QString::fromUtf8(line.sliced(14));
          result.Snapshot += line + '\0';
        } else if (line.startsWith("# branch.upstream ")) {
          result.Upstream = QString::fromUtf8(line.sliced(18));
        } else if (line.startsWith("# branch.ab ")) {
          const auto counts = line.sliced(12).split(' ');
          if (counts.size() != 2)
            return fail(malformed);
          result.Ahead = counts[0].toInt();
          result.Behind = -counts[1].toInt();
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
                           {"available", available},
                           {"canOpen", available && x != 'D' && y != 'D'}};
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

  bool initialize(const QString &branch) {
    if (branch.isEmpty() || branch.contains(QChar::Null) ||
        !invoke({"check-ref-format", "--branch", branch}))
      return fail(ProjectGit::tr("Enter a valid branch name."));
    return invoke({"init", "--initial-branch=" + branch});
  }

  bool history(Result &status, int page, const QString &path,
               const QString &filter) {
    // Git treats embedded newlines as separate patterns.
    if (filter.contains(QChar::Null) || filter.contains('\n') ||
        filter.contains('\r'))
      return fail(ProjectGit::tr("Enter a single line of text."));
    if (!path.isEmpty() && !isProjectFile(Root, path, Objects, true))
      return fail(ProjectGit::tr(
          "The change is unavailable. Refresh and review it again."));
    if (status.Initial)
      return true;
    // Use the resolved revision, not a moving branch, and one extra row
    // for pagination. Subjects and author names are plain text.
    QStringList args{"log",
                     "--no-follow",
                     "--no-color",
                     "--no-show-signature",
                     "--no-notes",
                     "--no-decorate",
                     "--encoding=UTF-8",
                     "-z",
                     "--format=%H%x00%an%x00%at%x00%s",
                     "--skip=" +
                         QString::number(qint64(page) * kGitHistoryPageSize),
                     "--max-count=" + QString::number(kGitHistoryPageSize + 1)};
    if (!filter.isEmpty())
      args << "--fixed-strings" << "--regexp-ignore-case" << filter;
    args << status.Head << "--";
    // Filter before paging. Even with log.follow=true, every row must
    // refer to this literal path: the patch reader never remaps a name.
    if (!path.isEmpty())
      args << path;
    if (!invoke(args))
      return false;
    const auto fields = Output.split('\0');
    if (fields.size() % 4 != 1 || !fields.last().isEmpty())
      return fail(
          ProjectGit::tr("Git returned an unsupported status or file name."));
    for (qsizetype i = 0; i + 3 < fields.size(); i += 4) {
      if (status.History.size() == kGitHistoryPageSize) {
        status.MoreHistory = true;
        break;
      }
      status.History.append(
          QVariantMap{{"id", QString::fromLatin1(fields[i])},
                      {"author", QString::fromUtf8(fields[i + 1])},
                      {"time", fields[i + 2].toLongLong()},
                      {"subject", QString::fromUtf8(fields[i + 3])}});
    }
    return true;
  }

  bool inspect(Result &status, const QString &commit, const QString &path,
               const QString &base = {}) {
    // --first-parent here means "what this merge introduced", not a
    // combined diff. The same rule is used for the file list and patch.
    QStringList args;
    if (base.isEmpty())
      args << "show" << "--format=" << "--no-notes" << "--no-show-signature"
           << "--diff-merges=first-parent";
    else
      args << "diff";
    args << "--no-ext-diff" << "--no-textconv" << "--no-color"
         << "--no-renames";
    if (!path.isEmpty()) {
      if (!isProjectFile(Root, path, Objects, true))
        return fail(ProjectGit::tr(
            "The change is unavailable. Refresh and review it again."));
      args << "--src-prefix=a/" << "--dst-prefix=b/" << "--unified=3";
      if (!base.isEmpty())
        args << base;
      args << commit << "--" << path;
      if (!invoke(args, false, kMaxPreviewBytes))
        return false;
      if (!Output.isValidUtf8() || Output.contains('\0'))
        return fail(ProjectGit::tr("Only UTF-8 text diffs can be displayed."));
      status.Diff = QString::fromUtf8(Output);
      status.Preview = true;
      return true;
    }
    args << "--name-status" << "-z" << commit << "--";
    if (!invoke(args))
      return false;
    const auto entries = Output.split('\0');
    if (!Output.isValidUtf8() || entries.size() % 2 != 1 ||
        !entries.last().isEmpty())
      return fail(
          ProjectGit::tr("Git returned an unsupported status or file name."));
    for (qsizetype i = 0; i + 1 < entries.size(); i += 2) {
      const auto name = QString::fromUtf8(entries[i + 1]);
      status.Files.append(
          QVariantMap{{"path", name},
                      {"status", QString::fromLatin1(entries[i])},
                      {"available", isProjectFile(Root, name, Objects, true)}});
    }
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
    QStringList args{
        "diff",         "--no-ext-diff",   "--no-textconv",   "--no-color",
        "--no-renames", "--src-prefix=a/", "--dst-prefix=b/", "--unified=3"};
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
    status.Preview = true;
    // An add, deletion, type or mode change is a whole-file action. Never
    // let a text-only button silently stage unrelated metadata as well.
    status.CanStageHunk =
        selected.value("status") == "M" && !Output.contains("\nold mode ");
    return true;
  }

  bool applyHunk(const Result &status, const QString &path, bool staged,
                 const QByteArray &snapshot, const QString &expected,
                 const QByteArray &patch) {
    // Re-read before writing: Git may apply an old patch at a nearby
    // offset, even when the file is no longer the one the user reviewed.
    Result fresh = status;
    if (status.Snapshot != snapshot || !diff(fresh, path, staged) ||
        !fresh.CanStageHunk || fresh.Diff != expected)
      return fail(
          ProjectGit::tr("The diff changed. Refresh and review it again."));
    if (patch.isEmpty())
      return fail(ProjectGit::tr(
          "Include the change to the final newline in your selection."));
    QStringList args{"apply", "--cached", "--whitespace=nowarn"};
    if (staged)
      args << "--reverse";
    args << "-";
    return invoke(args, false, kMaxEditorBytes, patch);
  }

  void remaining(Result &status, const QString &path, bool staged) {
    if (item(status, path, staged).value("available").toBool())
      diff(status, path, staged);
  }

  bool commit(const Result &status, const QByteArray &reviewed,
              const QString &message) {
    if (!status.CanCommit || status.Snapshot != reviewed)
      return fail(ProjectGit::tr("The branch or staged changes changed. Review "
                                 "them again before committing."));
    if (message.trimmed().isEmpty() || message.contains(QChar::Null))
      return fail(ProjectGit::tr("Enter a commit message."));
    // No pathspec, --all, automatic staging, push or automatic retry.
    // Stream the reviewed subject and optional body as UTF-8; neither a
    // multiline message nor a long description belongs in the command line.
    return invoke({"commit", "--file=-"}, false, kMaxEditorBytes,
                  message.toUtf8());
  }

  bool addRemote(const QString &name, const QString &url) {
    if (!validRemote(name))
      return fail(ProjectGit::tr(
          "Could not add the remote. Check its name and address."));
    if (!validAddress(url))
      return fail(addressHint());
    if (!invoke({"remote", "add", "--", name, url}))
      return fail(ProjectGit::tr(
          "Could not add the remote. Check its name and address."));
    return true;
  }

  bool review(Result &status, QString name) {
    // A remote may have a separate push URL. Show the address Git
    // resolves (including insteadOf), never a guessed origin URL.
    if (!invoke({"remote"}))
      return false;
    status.Remotes = QString::fromUtf8(Output).split('\n', Qt::SkipEmptyParts);
    if (status.Remotes.isEmpty() && name.isEmpty())
      return true;
    if (name.isEmpty()) {
      const auto upstream = status.Upstream.section('/', 0, 0);
      name = status.Remotes.contains(upstream)   ? upstream
             : status.Remotes.contains("origin") ? QStringLiteral("origin")
                                                 : status.Remotes.front();
    }
    if (!status.Remotes.contains(name) || !validRemote(name))
      return fail(ProjectGit::tr("Select a configured remote."));
    QString fetchUrl, pushUrl;
    for (const bool push : {false, true}) {
      QStringList args{"remote", "get-url", "--all"};
      if (push)
        args << "--push";
      if (!invoke(args << "--" << name) || !Output.endsWith('\n') ||
          !Output.isValidUtf8())
        return fail(addressHint());
      auto url = QString::fromUtf8(Output.chopped(1));
      // Multiple push URLs could publish the branch more than once.
      if (!validAddress(url))
        return fail(addressHint());
      (push ? pushUrl : fetchUrl) = url;
    }
    if (status.Branch == "(detached)")
      return fail(ProjectGit::tr("Check out a branch before publishing."));
    QString branch = status.Branch;
    // An existing upstream need not have the local branch's name.
    if (status.Upstream.startsWith(name + '/'))
      branch = status.Upstream.sliced(name.size() + 1);
    if (!invoke({"check-ref-format", "refs/heads/" + branch}))
      return fail(ProjectGit::tr("Enter a valid branch name."));
    status.Target = {{"name", name},
                     {"url", pushUrl},
                     {"fetchUrl", fetchUrl},
                     {"local", status.Branch},
                     {"branch", branch},
                     {"id", status.Head},
                     {"upstream", status.Upstream}};
    return true;
  }

  bool transfer(Result &status, const QVariantMap &reviewed, bool push) {
    const QString name = reviewed.value("name").toString();
    if (name.isEmpty() || !review(status, name) || status.Target != reviewed) {
      status.Target.clear();
      return fail(
          ProjectGit::tr("The branch or remote changed. Review it again."));
    }
    const QString branch = reviewed.value("branch").toString();
    const QString ref = "refs/heads/" + branch;
    const QString tracking = "refs/remotes/" + name + "/" + branch;
    if (!push) {
      // Update one remote-tracking ref only; never merge or touch buffers.
      if (!invoke({"fetch", "--no-tags", "--no-prune",
                   "--no-recurse-submodules", "--no-write-fetch-head",
                   "--no-auto-maintenance", "--refmap=", "--", name,
                   ref + ":" + tracking}))
        return fail(ProjectGit::tr(
            "Fetch failed. Check the remote, branch and Git authentication."));
      status.Fetched = true;
      return true;
    }
    if (status.Initial)
      return fail(ProjectGit::tr("Create a commit before publishing."));
    if (!reviewPaths(status.Head))
      return false;

    // A single, fully qualified, non-forcing refspec pins the reviewed
    // commit even if another client advances the branch during the push.
    if (!invoke({"push", "--porcelain", "--no-follow-tags",
                 "--recurse-submodules=no", "--", name,
                 status.Head + ":" + ref},
                false, kMaxEditorBytes, {}, name)) {
      if (Output.contains("(non-fast-forward)") ||
          Output.contains("(fetch first)"))
        return fail(ProjectGit::tr(
            "Push rejected. Fetch and integrate the remote changes first."));
      // A hook or transport may include a credential in stderr. Never
      // forward that text to QML, or automatically replay a lost reply.
      return fail(ProjectGit::tr("Push not confirmed. Check the remote and Git "
                                 "authentication before retrying."));
    }
    status.Pushed = true;
    // A raw commit ID cannot be passed to push -u as a local branch.
    // Keep an existing tracking choice if the user selected a second remote.
    if (status.Upstream.isEmpty() &&
        (!invoke({"rev-parse", "--verify", tracking}) ||
         Output.trimmed() != status.Head.toLatin1() ||
         !invoke(
             {"branch", "--set-upstream-to=" + tracking, "--", status.Branch})))
      return fail(ProjectGit::tr(
          "Pushed, but the upstream was not set. Check the tracking branch."));
    return true;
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

  static QString addressHint() {
    return ProjectGit::tr("Use one HTTPS, SSH or local address without a "
                          "password, token or query.");
  }

  static bool validRemote(const QString &name) {
    static const QRegularExpression pattern(
        R"(\A[A-Za-z0-9_][A-Za-z0-9_.-]*\z)");
    return pattern.match(name).hasMatch() && !name.contains("..");
  }

  static bool validAddress(const QString &location) {
    static const QRegularExpression invalid(R"([\p{Cc}\p{Cf}])");
    if (location.isEmpty() || invalid.match(location).hasMatch() ||
        location.trimmed() != location)
      return false;
    if (QDir::isAbsolutePath(location))
      return !isRemotePath(location) && QFileInfo(location).isDir();
    static const QRegularExpression scp(
        R"(\A(?:[\w.-]+@)?[\w][\w.-]*:(?![:/]{2})[^?#\s]+\z)");
    if (scp.match(location).hasMatch() && !location.contains("::"))
      return true;
    const QUrl url(location, QUrl::StrictMode);
    if (!url.isValid() || url.hasQuery() || url.hasFragment() ||
        url.path().isEmpty() || !url.password().isEmpty())
      return false;
    if (url.isLocalFile())
      return url.host().isEmpty() && QDir::isAbsolutePath(url.toLocalFile()) &&
             QFileInfo(url.toLocalFile()).isDir();
    return !url.host().isEmpty() &&
           (url.scheme() == "ssh" ||
            (url.scheme() == "https" && url.userInfo().isEmpty()));
  }

  bool reviewPaths(const QString &head) {
    // Also check older commits: an externally staged investigation file
    // might have been deleted again by the time we publish the branch.
    QStringList args{"rev-list", "--max-count=1", "--full-history", head, "--"};
    for (const auto *name : {".nd-harness", ".nd-agent", "*.neverd"}) {
      const QString path =
          QStringLiteral(":(glob,icase)**/") + QLatin1String(name);
      args << path << path + "/**";
    }
    for (const auto &object : Objects) {
      if (object.isEmpty())
        continue;
      const auto relative = QDir(Root).relativeFilePath(object);
      if (isContainedRelativePath(relative))
        args << ":(literal)" + relative;
    }
    if (!invoke(args))
      return false;
    if (!Output.isEmpty())
      return fail(ProjectGit::tr("Protected project files occur in this "
                                 "history. Review them outside Harness."));
    return true;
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
              qint64 limit = kMaxEditorBytes, const QByteArray &input = {},
              const QString &pushRemote = {}) {
    QProcess process;
    process.setWorkingDirectory(Root);
    auto environment = QProcessEnvironment::systemEnvironment();
    for (const auto &key : environment.keys())
      if (key.startsWith("GIT_", Qt::CaseInsensitive))
        environment.remove(key);
    // A missing or broken .git must never make discovery fall back to a
    // repository outside the trusted folder.
    environment.insert("GIT_CEILING_DIRECTORIES",
                       QFileInfo(Root).absolutePath());
    environment.insert("GIT_TERMINAL_PROMPT", "0");
    environment.insert("GIT_NO_LAZY_FETCH", "1");
    environment.insert("GIT_NO_REPLACE_OBJECTS", "1");
    environment.insert("GIT_EDITOR", "false");
    if (!pushRemote.isEmpty())
      environment.insert("LC_ALL", "C");
    process.setProcessEnvironment(environment);
    if (input.isEmpty())
      process.setStandardInputFile(QProcess::nullDevice());
    QStringList options{"--no-pager",           "--no-optional-locks",
                        "--literal-pathspecs",  "-c",
                        "core.quotePath=false", "-c",
                        "color.ui=false"};
    // The internal history scan owns all of its pathspecs. File names
    // everywhere else are literal, including a leading dash or colon.
    if (args.first() == "rev-list")
      options.removeOne("--literal-pathspecs");
    if (!pushRemote.isEmpty())
      options << "-c" << "remote." + pushRemote + ".mirror=false";
    process.start(Program, options + args);
    if (!process.waitForStarted())
      return fail(process.errorString());
    if (!input.isEmpty()) {
      process.write(input);
      process.closeWriteChannel();
    }
    Output.clear();
    QByteArray diagnostics;
    // Status and diff output must be complete to be usable. Stage and
    // commit need only the exit code: don't interrupt a write because
    // a local hook prints a long log.
    const bool writing = args.first() == "add" || args.first() == "rm" ||
                         args.first() == "restore" || args.first() == "apply" ||
                         args.first() == "commit" || args.first() == "init" ||
                         args.first() == "push" || args.first() == "fetch" ||
                         args.first() == "branch";
    QElapsedTimer timer;
    timer.start();
    do {
      if (process.state() != QProcess::NotRunning)
        process.waitForReadyRead(100);
      Output.append(process.readAllStandardOutput());
      diagnostics.append(process.readAllStandardError());
      if (writing) {
        // Keep only the bounded porcelain status of a push. Discard logs
        // from other writes and never send transport output into the UI.
        if (pushRemote.isEmpty())
          Output.clear();
        else if (Output.size() > kMaxExecutionResultBytes)
          Output.remove(0, Output.size() - kMaxExecutionResultBytes);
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
QString ProjectGit::directory() const { return Directory; }
bool ProjectGit::canInitialize() const { return CanInitialize; }
QString ProjectGit::parentRepository() const { return ParentRepository; }
QString ProjectGit::head() const { return Head; }
QString ProjectGit::upstream() const { return Upstream; }
int ProjectGit::ahead() const { return Ahead; }
int ProjectGit::behind() const { return Behind; }
QVariantList ProjectGit::history() const { return History; }
QString ProjectGit::historyPath() const { return HistoryPath; }
QString ProjectGit::comparisonBase() const { return ComparisonBase; }
QString ProjectGit::diffBase() const { return DiffBase; }
int ProjectGit::historyPage() const { return HistoryPage; }
bool ProjectGit::moreHistory() const { return MoreHistory; }
QString ProjectGit::selectedCommit() const { return SelectedCommit; }
QVariantList ProjectGit::commitFiles() const { return CommitFiles; }
QString ProjectGit::diffCommit() const { return DiffCommit; }
QStringList ProjectGit::remotes() const { return Remotes; }
QVariantMap ProjectGit::target() const { return Target; }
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

QPoint ProjectGit::splitRows(int line) const {
  return line > 0 ? SplitRows.value(line - 1) : QPoint{};
}

int ProjectGit::splitLine(int row) const {
  return row > 0 ? SplitLines.value(row - 1) : 0;
}

QPoint ProjectGit::splitSpan(int row) const { return SplitSpans.value(row); }

int ProjectGit::workingLine(int row) const {
  const int block = hunkAt(row);
  if (DiffStaged || !DiffCommit.isEmpty() || !block)
    return 0;
  if (const auto line = lineNumbers(row).y())
    return line;
  // F7 lands on the hunk header, not the first edit. Skip its context.
  const int header = Hunks[block - 1].Row;
  const int end =
      block < Hunks.size() ? Hunks[block].Row : int(Lines.size()) + 1;
  if (row == header) {
    ++row;
    while (row < end && lineNumbers(row).x() && lineNumbers(row).y())
      ++row;
  }
  // A deletion has no destination line. Prefer the following replacement
  // or surviving line; for deletions at EOF use the last surviving line.
  for (int i = row; i < end; ++i)
    if (const auto line = lineNumbers(i).y())
      return line;
  for (int i = row - 1; i > header; --i)
    if (const auto line = lineNumbers(i).y())
      return line;
  return 0;
}

// Reuse the same aligned rows for split rendering and partial staging.
// A selection in unified view needs the mapping but not two more documents.
void ProjectGit::indexPairs(const QList<QStringView> &lines) {
  if (!SplitRows.isEmpty() || Hunks.isEmpty())
    return;
  SplitLines.resize(Lines.size());
  const auto append = [&](int left, int right) {
    const auto number = int(SplitRows.size()) + 1;
    SplitRows.append({left, right});
    if (left)
      SplitLines[left - 1] = number;
    if (right)
      SplitLines[right - 1] = number;
  };
  // The file header stays available in unified view. Split starts at the
  // first @@ header; align only adjacent edit runs, never across context.
  int row = Hunks.first().Row;
  const auto last = int(lines.size()) - int(lines.back().isEmpty());
  const auto marker = [&] {
    return row <= last && lines[row - 1].startsWith(u"\\ ") ? row++ : 0;
  };
  while (row <= last) {
    const auto pair = lineNumbers(row);
    if (pair.isNull() || (pair.x() && pair.y())) {
      append(row, row);
      ++row;
      continue;
    }
    const int removed = row;
    while (row <= last && lineNumbers(row).x() && !lineNumbers(row).y())
      ++row;
    const auto leftCount = row - removed;
    const int leftMarker = leftCount ? marker() : 0;
    const int added = row;
    while (row <= last && lineNumbers(row).y() && !lineNumbers(row).x())
      ++row;
    const auto rightCount = row - added;
    const int rightMarker = rightCount ? marker() : 0;
    for (int i = 0; i < std::max(leftCount, rightCount); ++i)
      append(i < leftCount ? removed + i : 0, i < rightCount ? added + i : 0);
    if (leftMarker || rightMarker)
      append(leftMarker, rightMarker);
  }
}

QStringList ProjectGit::splitText() {
  if (Hunks.isEmpty())
    return {};
  const auto display = displayPatch();
  const auto lines = QStringView(display).split(u'\n');
  indexPairs(lines);
  QStringList columns{QString{}, QString{}};
  for (int number = 1; number <= SplitRows.size(); ++number) {
    const auto pair = splitRows(number);
    const auto left = pair.x(), right = pair.y();
    const auto side = [&](QString &column, int row) -> QStringView {
      if (number != 1)
        column += u'\n';
      if (!row)
        return {};
      auto text = lines[row - 1];
      if (!Lines[row - 1].isNull())
        text = text.sliced(1); // unified context, deletion or addition
      column += text;
      return text;
    };
    const auto oldText = side(columns[0], left);
    const auto newText = side(columns[1], right);
    if (!left || !right || left == right || oldText == newText)
      continue;
    const auto length = std::min(oldText.size(), newText.size());
    qsizetype first = 0, suffix = 0;
    while (first < length && oldText[first] == newText[first])
      ++first;
    while (suffix < length - first && oldText[oldText.size() - suffix - 1] ==
                                          newText[newText.size() - suffix - 1])
      ++suffix;
    if (auto span = changedSpan(oldText, first, suffix); !span.isNull())
      SplitSpans.insert(left, span);
    if (auto span = changedSpan(newText, first, suffix); !span.isNull())
      SplitSpans.insert(right, span);
  }
  return columns;
}

bool ProjectGit::canStageHunk() const {
  return CanStageHunk && !Hunks.isEmpty();
}

int ProjectGit::hunkAt(int row) const {
  if (row < 1 || row > Lines.size())
    return 0;
  return std::ranges::upper_bound(Hunks, row, {}, &Hunk::Row) - Hunks.begin();
}

QVariantList ProjectGit::changeOutline(const QString &query) const {
  // Only the open picker needs snippets. Reuse the reviewed line map:
  // headers, context and Git's final-newline markers are not edits.
  QVariantList results;
  for (int i = 0; i < Hunks.size(); ++i) {
    const auto &hunk = Hunks[i];
    const auto patch = displayPatch(i + 1);
    int row = hunk.Row - 1, added = 0, removed = 0;
    struct Sample {
      int Row = 0;
      QStringView Text;
    };
    Sample before, after;
    for (auto line : QStringView(patch).tokenize(u'\n')) {
      const auto numbers = lineNumbers(++row);
      if (numbers.isNull() || (numbers.x() && numbers.y()))
        continue;
      const bool insertion = numbers.y() != 0;
      if (insertion)
        ++added;
      else
        ++removed;
      auto &sample = insertion ? after : before;
      if (sample.Row)
        continue;
      line = line.sliced(1).trimmed();
      if (!line.isEmpty() && line.contains(query, Qt::CaseInsensitive))
        sample = {row, line};
    }
    // Prefer the new version, but a search for deleted text must land on
    // the actual deletion. Unfiltered navigation works like F7, even for
    // a block containing only whitespace.
    const auto hit = after.Row ? after : before;
    if (!query.isEmpty() && !hit.Row)
      continue;
    const auto numbers = lineNumbers(hit.Row);
    const int line =
        query.isEmpty() ? hunk.FirstChange : std::max(numbers.x(), numbers.y());
    results.append(QVariantMap{{"block", i + 1},
                               {"row", query.isEmpty() ? hunk.Row : hit.Row},
                               {"line", line},
                               {"title", hit.Text.toString()},
                               {"added", added},
                               {"removed", removed}});
  }
  return results;
}

QPoint ProjectGit::changeAt(int line) const { return Markers.value(line); }

int ProjectGit::nextHunk(int row, bool backward) const {
  if (Hunks.isEmpty())
    return 0;
  if (backward) {
    const auto it = std::ranges::lower_bound(Hunks, row, {}, &Hunk::Row);
    return it == Hunks.begin() ? Hunks.last().Row : std::prev(it)->Row;
  }
  const auto it = std::ranges::upper_bound(Hunks, row, {}, &Hunk::Row);
  return it == Hunks.end() ? Hunks.first().Row : it->Row;
}

int ProjectGit::workingHunk(int line, bool backward) const {
  if (line < 1 || Markers.isEmpty())
    return 0;
  if (const auto row = changeAt(line).x())
    return Hunks[hunkAt(row) - 1].Row;
  const auto it = std::ranges::lower_bound(Hunks, line, {}, &Hunk::FirstChange);
  if (backward)
    return it == Hunks.begin() ? Hunks.last().Row : std::prev(it)->Row;
  return it == Hunks.end() ? Hunks.first().Row : it->Row;
}

QString ProjectGit::hunkText(int hunk) const {
  if (hunk < 1 || hunk > Hunks.size())
    return {};
  const auto start = Hunks[hunk - 1].Offset;
  const auto end = hunk < Hunks.size() ? Hunks[hunk].Offset : Diff.size();
  return Diff.sliced(start, end - start);
}

QString ProjectGit::displayPatch(int hunk) const {
  // Git counts only LF. TextEdit would turn an embedded CR or paragraph
  // separator into an extra row and aim a selection at the wrong change.
  // Show those controls without modifying the patch sent back to Git.
  auto text = hunk ? hunkText(hunk) : Diff;
  text.replace("\r\n", "\n");
  text.replace(u'\r', u'␍');
  text.replace(u'\u2028', u'↵');
  text.replace(u'\u2029', u'¶');
  return text;
}

QByteArray ProjectGit::selectedPatch(int hunk) const {
  auto body = hunkText(hunk);
  if (hunk > 1) {
    // Without the preceding hunks the destination no longer includes
    // their line delta. Start the search at the exact reviewed position,
    // including in files with several copies of the same context.
    const auto header = hunkHeader().match(body);
    const int target = DiffStaged ? 1 : 2;
    const auto origin = header.captured(3 - target);
    body.replace(header.capturedStart(target), header.capturedLength(target),
                 origin);
  }
  return (Diff.first(Hunks.first().Offset) + body).toUtf8();
}

QPoint ProjectGit::selectionCounts(int first, int last, bool split) {
  if (!canStageHunk() || first < 1 || first > last || last > Lines.size())
    return {};
  if (SplitRows.isEmpty())
    indexPairs(QStringView(Diff).split(u'\n'));
  if (split && last > SplitRows.size())
    return {};

  // Walk only the highlighted range during a drag. In a unified diff the
  // minus row precedes its partner and may already have counted the pair.
  QPoint counts;
  for (int n = first; n <= last; ++n) {
    const auto pair = splitRows(split ? n : splitLine(n));
    if (pair.x() == pair.y() ||
        lineNumbers(pair.x() ? pair.x() : pair.y()).isNull())
      continue;
    if (!split && n == pair.y() && pair.x() >= first)
      continue;
    counts.rx() += pair.y() != 0;
    counts.ry() += pair.x() != 0;
  }
  return counts;
}

bool ProjectGit::inSelection(int row, int first, int last, bool split) const {
  const auto line = splitLine(row);
  const auto pair = splitRows(line);
  if (pair.x() == pair.y() || lineNumbers(row).isNull())
    return false;
  const auto picked = [&](int n) { return first <= n && n <= last; };
  return split ? picked(line) : picked(pair.x()) || picked(pair.y());
}

// Git reads the original patch direction even for --reverse. Keep untouched
// lines from the index as context; never patch the rendered column text.
// Rebuilding in aligned order also keeps a single selected replacement in
// place within a run of consecutive removals followed by additions.
QByteArray ProjectGit::linePatch(int first, int last, bool split) const {
  const auto lines = QStringView(Diff).split(u'\n');
  QString patch = Diff.first(Hunks.first().Offset);
  int shift = 0;
  for (int i = 0; i < Hunks.size(); ++i) {
    const auto header = Hunks[i].Row;
    const int begin = splitLine(header) + 1;
    const int end = i + 1 < Hunks.size() ? splitLine(Hunks[i + 1].Row)
                                         : int(SplitRows.size()) + 1;
    if ((split ? begin : header + 1) > last)
      break;
    if (split ? end <= first
              : (i + 1 < Hunks.size() && Hunks[i + 1].Row <= first))
      continue;
    QString body;
    const auto unterminated = [&](int row) {
      return row < lines.size() && lines[row].startsWith(u"\\ ");
    };
    const auto append = [&](int row, QChar prefix) {
      body += prefix;
      body += lines[row - 1].sliced(1);
      body += u'\n';
      if (unterminated(row)) {
        body += lines[row];
        body += u'\n';
      }
    };
    int source = 0, target = 0;
    bool changed = false, ended = false;
    for (int n = begin; n < end; ++n) {
      const auto pair = splitRows(n);
      const int left = pair.x(), right = pair.y();
      const int row = left ? left : right;
      if (lineNumbers(row).isNull())
        continue; // Each EOF marker travels with its original line.
      const int origin = DiffStaged ? right : left;
      const bool selected = inSelection(row, first, last, split);
      const int result = selected ? (DiffStaged ? left : right) : origin;
      if (origin)
        ++source;
      if (result) {
        if (ended)
          return {}; // Don't join an addition to an unterminated line.
        ended = unterminated(result);
        ++target;
      }
      if (selected) {
        changed = true;
        if (left)
          append(left, u'-');
        if (right)
          append(right, u'+');
      } else if (origin) {
        append(origin, u' ');
      }
    }
    if (!changed)
      continue;
    // Anchor each side on the reviewed index. Only earlier selected
    // changes affect the target; an empty range points between lines.
    const int start = hunkHeader()
                          .matchView(lines[header - 1])
                          .capturedView(DiffStaged ? 2 : 1)
                          .toInt();
    const int offset = start - (source ? 1 : 0);
    const auto range = [](int before, int count) {
      return QString::number(before + (count ? 1 : 0)) + u',' +
             QString::number(count);
    };
    const auto from = range(offset, source);
    const auto to = range(offset + shift, target);
    patch += "@@ -" + (DiffStaged ? to : from) + " +" +
             (DiffStaged ? from : to) + " @@\n";
    patch += body;
    shift += target - source;
  }
  return patch.toUtf8();
}

void ProjectGit::indexDiff() {
  // One file, unified patch. Leave metadata and "no newline" markers
  // unnumbered. A deletion occupies no line on the right (and vice versa).
  Lines.clear();
  SplitRows.clear();
  SplitLines.clear();
  SplitSpans.clear();
  Hunks.clear();
  Markers.clear();
  Added = Removed = LastLine = 0;
  if (Diff.isEmpty())
    return;
  int before = 0, after = 0, removed = 0;
  for (const auto line : QStringView(Diff).tokenize(u'\n')) {
    QPoint numbers;
    const auto row = int(Lines.size()) + 1;
    if (line.startsWith(u"@@ ")) {
      const auto match = hunkHeader().matchView(line);
      if (match.hasMatch()) {
        before = match.capturedView(1).toInt();
        after = match.capturedView(2).toInt();
        Hunks.append(Hunk{row, line.data() - Diff.constData()});
        removed = 0;
      }
    } else if (!Hunks.isEmpty()) {
      if (!Hunks.last().FirstChange &&
          (line.startsWith(u'+') || line.startsWith(u'-')))
        Hunks.last().FirstChange = std::max(1, after);
      if (line.startsWith(u'+')) {
        if (!DiffStaged && DiffCommit.isEmpty())
          Markers.insert(after, QPoint(row, removed ? 0 : 1));
        if (removed)
          --removed;
        numbers.setY(after++);
        ++Added;
      } else if (line.startsWith(u'-')) {
        if (!DiffStaged && DiffCommit.isEmpty() && !removed)
          Markers.insert(std::max(1, after), QPoint(row, -1));
        ++removed;
        numbers.setX(before++);
        ++Removed;
      } else if (line.startsWith(u' ')) {
        removed = 0;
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

struct ProjectGit::Request {
  enum Kind {
    Refresh,
    Init,
    Diff,
    Stage,
    Unstage,
    Hunk,
    Commit,
    Log,
    Inspect,
    Historical,
    ReviewRemote,
    AddRemote,
    Push,
    Fetch
  } Action;
  QString Path{};
  QString Id{};
  QString Base{};
  QString Message{};
  QString Filter{};
  QString Remote{};
  QString Url{};
  QByteArray Patch{};
  int Number = 0;
  bool Staged = false;
};

void ProjectGit::refresh() { run({Request::Refresh}); }

void ProjectGit::initialize(const QString &branch,
                            const QString &reviewedParent) {
  if (CanInitialize && ParentRepository == reviewedParent)
    run({.Action = Request::Init, .Path = reviewedParent, .Id = branch});
}

void ProjectGit::logPage(int page, const QString &path, const QString &query,
                         bool byAuthor) {
  // One argv entry, including a possible leading dash in the user's text.
  QString filter;
  if (!query.isEmpty())
    filter = (byAuthor ? "--author=" : "--grep=") + query;
  if (page == 0 ||
      (page > 0 && path == HistoryPath && filter == HistoryFilter &&
       (page == HistoryPage - 1 || (MoreHistory && page == HistoryPage + 1))))
    run({.Action = Request::Log,
         .Path = path,
         .Filter = filter,
         .Number = page});
}

bool ProjectGit::onHistoryPage(const QString &id) const {
  for (const auto &commit : History)
    if (commit.toMap().value("id").toString() == id)
      return true;
  return false;
}

void ProjectGit::pinRevision(const QString &id) {
  if (Busy || id == ComparisonBase ||
      (!id.isEmpty() && (HistoryPath.isEmpty() || !onHistoryPage(id))))
    return;
  ComparisonBase = id;
  emit comparisonBaseChanged();
}

void ProjectGit::inspectCommit(const QString &id) {
  if (!onHistoryPage(id))
    return;
  if (HistoryPath.isEmpty())
    run({.Action = Request::Inspect, .Id = id});
  else if (id != ComparisonBase)
    run({.Action = Request::Historical,
         .Path = HistoryPath,
         .Id = id,
         .Base = ComparisonBase});
}

void ProjectGit::showCommitFile(const QString &path) {
  for (const auto &file : std::as_const(CommitFiles)) {
    const auto entry = file.toMap();
    if (entry.value("path") == path && entry.value("available").toBool()) {
      run({.Action = Request::Historical, .Path = path, .Id = SelectedCommit});
      return;
    }
  }
}

void ProjectGit::prepareRemote(const QString &name) {
  run({.Action = Request::ReviewRemote, .Remote = name});
}

void ProjectGit::addRemote(const QString &name, const QString &url) {
  run({.Action = Request::AddRemote, .Remote = name, .Url = url});
}

void ProjectGit::push() {
  if (!Target.isEmpty())
    run({Request::Push});
}

void ProjectGit::fetch() {
  if (!Target.isEmpty())
    run({Request::Fetch});
}

void ProjectGit::showDiff(const QString &relative, bool staged) {
  run({.Action = Request::Diff, .Path = relative, .Staged = staged});
}

void ProjectGit::stage(const QString &relative, bool stage) {
  run({.Action = stage ? Request::Stage : Request::Unstage, .Path = relative});
}

void ProjectGit::stageHunk(int row) {
  const int number = hunkAt(row);
  if (canStageHunk() && number)
    run({.Action = Request::Hunk,
         .Path = DiffPath,
         .Patch = selectedPatch(number),
         .Staged = DiffStaged});
}

void ProjectGit::stageSelection(int first, int last, bool split) {
  if (!Busy && !selectionCounts(first, last, split).isNull())
    run({.Action = Request::Hunk,
         .Path = DiffPath,
         .Patch = linePatch(first, last, split),
         .Staged = DiffStaged});
}

void ProjectGit::commit(const QString &message) {
  run({.Action = Request::Commit, .Message = message});
}

void ProjectGit::run(Request request) {
  if (Busy || Directory.isEmpty())
    return;
  Busy = true;
  emit busyChanged();
  auto *watcher = new QFutureWatcher<Result>(this);
  connect(
      watcher, &QFutureWatcherBase::finished, this, [this, watcher, request] {
        const auto result = watcher->result();
        watcher->deleteLater();
        const auto op = request.Action;
        const bool reading = op == Request::Log || op == Request::Inspect ||
                             op == Request::ReviewRemote ||
                             op == Request::AddRemote || op == Request::Push ||
                             op == Request::Fetch;
        // Don't reset the history list's viewport while inspecting a file.
        const bool resetHistory =
            Head != result.Head || op == Request::Log || op == Request::Refresh;
        const bool clearBase =
            resetHistory && !ComparisonBase.isEmpty() &&
            (Head != result.Head || op != Request::Log ||
             request.Path != HistoryPath || !result.Problem.isEmpty());
        if (clearBase)
          ComparisonBase.clear();
        if (resetHistory) {
          HistoryPath = op == Request::Log ? request.Path : QString{};
          HistoryFilter = request.Filter;
          History = result.History;
          HistoryPage = op == Request::Log ? request.Number : 0;
          MoreHistory = result.MoreHistory;
          SelectedCommit.clear();
          CommitFiles.clear();
        }
        if ((op == Request::Inspect && !resetHistory) ||
            (op == Request::Log && HistoryPath.isEmpty() &&
             !History.isEmpty())) {
          SelectedCommit = op == Request::Inspect
                               ? request.Id
                               : History.front().toMap().value("id").toString();
          CommitFiles = result.Files;
        }
        CanInitialize = result.Missing;
        ParentRepository = result.ParentRepository;
        Branch = result.Branch;
        Head = result.Head;
        Upstream = result.Upstream;
        Ahead = result.Ahead;
        Behind = result.Behind;
        Remotes = result.Remotes;
        Target = result.Target;
        Changes = result.Changes;
        Staged = result.Staged;
        CanCommit = result.CanCommit;
        Problem = result.Problem;
        const bool preview = result.Preview && Problem.isEmpty();
        if (!reading || Snapshot != result.Snapshot) {
          DiffPath = preview ? request.Path : QString{};
          DiffCommit =
              preview && op == Request::Historical ? request.Id : QString{};
          DiffBase = preview ? request.Base : QString{};
          DiffStaged = preview && request.Staged;
          CanStageHunk = preview && result.CanStageHunk;
          Diff = result.Diff;
          indexDiff();
        }
        Snapshot = result.Snapshot;
        Busy = false;
        if (clearBase)
          emit comparisonBaseChanged();
        if (resetHistory)
          emit historyChanged();
        emit statusChanged();
        emit busyChanged();
        if (preview)
          emit diffReady();
        if (result.Committed)
          emit committed();
        if (result.Pushed)
          emit pushed();
        if (result.Fetched)
          emit fetched();
      });
  const bool hunk = request.Action == Request::Hunk;
  watcher->setFuture(QtConcurrent::run(
      [root = Directory, objects = Objects, reviewed = Snapshot, head = Head,
       request, target = Target, expected = hunk ? Diff : QString{}] {
        WorkingTree git(root, objects);
        Result status;
        if (!git.read(status)) {
          Result failed;
          failed.Problem = git.Problem;
          return failed;
        }
        const auto op = request.Action;
        bool reload = false;
        if (op == Request::Init) {
          if (!status.Missing || status.ParentRepository != request.Path)
            git.Problem = ProjectGit::tr(
                "The change is unavailable. Refresh and review it again.");
          else
            reload = git.initialize(request.Id);
        } else if (status.Missing) {
          if (op != Request::Refresh)
            git.Problem =
                ProjectGit::tr("Open a Git working tree at the project root.");
        } else if (op == Request::Log || op == Request::Inspect ||
                   op == Request::Historical) {
          if (status.Head != head &&
              (op != Request::Log || request.Number != 0))
            git.Problem = ProjectGit::tr(
                "The change is unavailable. Refresh and review it again.");
          else if (op == Request::Log) {
            const auto &filter = request.Filter;
            if (git.history(status, request.Number, request.Path, filter) &&
                request.Path.isEmpty() && !status.History.isEmpty())
              git.inspect(status,
                          status.History.front().toMap().value("id").toString(),
                          {});
          } else
            git.inspect(status, request.Id, request.Path, request.Base);
        } else if (op == Request::ReviewRemote || op == Request::AddRemote) {
          if (op == Request::ReviewRemote ||
              git.addRemote(request.Remote, request.Url))
            git.review(status, request.Remote);
        } else if (op == Request::Push || op == Request::Fetch) {
          reload = git.transfer(status, target, op == Request::Push);
        } else if (op == Request::Diff) {
          git.diff(status, request.Path, request.Staged);
        } else if (op == Request::Commit) {
          reload = git.commit(status, reviewed, request.Message);
        } else if (op == Request::Hunk) {
          reload = git.applyHunk(status, request.Path, request.Staged, reviewed,
                                 expected, request.Patch);
        } else if (op == Request::Stage || op == Request::Unstage) {
          reload = git.change(status, request.Path, op == Request::Stage);
        }
        if (reload) {
          status = {};
          if (!git.read(status))
            status = {};
          else if (op == Request::Hunk)
            git.remaining(status, request.Path, request.Staged);
          else if (op == Request::Fetch)
            git.review(status, target.value("name").toString());
          status.Committed = op == Request::Commit;
          status.Pushed = op == Request::Push;
          status.Fetched = op == Request::Fetch;
        }
        status.Problem = git.Problem;
        return status;
      }));
}

} // namespace neverd::harness
