//===- TerminalGit.cpp - Source control ----------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share the desktop Git model. Review saved files and require explicit trust
/// per folder.

#include "TerminalScreen.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <memory>
#include <utility>

namespace neverd::harness::terminal {
namespace {
QString changedFile(const QVariantMap &row) {
  return field(row, "status") + "   " + field(row, "path") +
         (row.value("available").toBool()
              ? QString{}
              : "   ·   " +
                    guiText("GitPanel", "Protected or unsupported file"));
}

QString gitSummary(ProjectGit &git) {
  QStringList parts{git.branch(), git.head().left(10), git.upstream()};
  if (!git.upstream().isEmpty())
    parts << guiText("GitPanel", "%1 ahead, %2 behind")
                 .arg(git.ahead())
                 .arg(git.behind());
  parts.removeAll({});
  return parts.join("   ·   ");
}
} // namespace

void WorkspaceScreen::gitWait(Action next) {
  reader(guiText("EditorWorkspace", "Source control"),
         guiText("PathDialog", "Loading…"));
  GitReady = [this, next = std::move(next), project = ProjectId] {
    if (project != ProjectId || GitRoot != Git.directory()) {
      chat();
      return;
    }
    if (!Git.problem().isEmpty()) {
      const auto error = Git.problem();
      if (Git.canInitialize()) {
        gitMenu();
        Feedback = error;
      } else
        reader(guiText("EditorWorkspace", "Source control"), error);
    } else
      next();
    Screen.PostEvent(Event::Custom);
  };
  if (!Git.busy()) {
    auto ready = std::exchange(GitReady, {});
    ready();
  }
}

void WorkspaceScreen::git() {
  if (Git.busy()) {
    Feedback = guiText("PathDialog", "Loading…");
    return;
  }
  const auto dir = field(Client.activeProject(), "directory");
  const auto root = QFileInfo(dir).canonicalFilePath();
  if (root.isEmpty()) {
    Feedback = guiText("Main", "Operation not completed");
    return;
  }
  Git.setProperty("objects", objectPaths());
  if (root == GitRoot && Git.directory() == root) {
    Git.refresh();
    gitWait([this] { gitMenu(); });
    return;
  }
  const auto title = guiText("GitSetup", "Trust and open Git");
  confirm(
      title,
      root + "\n\n" +
          guiText("GitSetup",
                  "Open Git to review changes or initialize a repository. Only "
                  "trust folders you know. Local filters and hooks can run."),
      [this, root] {
        if (QFileInfo(field(Client.activeProject(), "directory"))
                .canonicalFilePath() != root) {
          chat();
          return;
        }
        GitRoot = root;
        Git.trust(root);
        gitWait([this] { gitMenu(); });
      });
}

void WorkspaceScreen::gitMenu() {
  picker(guiText("EditorWorkspace", "Source control") + "   ·   " +
         gitSummary(Git));
  if (Git.canInitialize()) {
    choose(guiText("GitSetup", "Initialize repository"), [this] {
      ask(guiText("GitSetup", "Initial branch"), "main",
          [this](const QString &branch) {
            auto parent = Git.parentRepository();
            auto info =
                GitRoot + "  ·  " + branch + "\n\n" +
                guiText("GitSetup", "Creates a local repository without "
                                    "staging, committing or pushing files.");
            if (!parent.isEmpty())
              info +=
                  "\n\n" + guiText("GitSetup", "Parent repository") + "  ·  " +
                  parent + "\n" +
                  guiText("GitSetup", "To use the parent repository instead, "
                                      "open its root as a project.");
            confirm(
                parent.isEmpty()
                    ? guiText("GitSetup", "Initialize repository")
                    : guiText("GitSetup", "Create an independent repository?"),
                info,
                [this, branch, parent] {
                  Git.initialize(branch, parent);
                  gitWait([this] { gitMenu(); });
                },
                [this] { gitMenu(); });
            return false;
          });
      Back = [this] { gitMenu(); };
    });
  } else {
    for (bool staged : {false, true}) {
      const auto files = staged ? Git.staged() : Git.changes();
      auto label = staged ? guiText("GitPanel", "Staged")
                          : guiText("GitPanel", "Changes");
      choose(label + "   ·   " + QString::number(files.size()),
             [this, staged] { gitChanges(staged); });
    }
    if (Git.changes().empty() && Git.staged().empty())
      Feedback = guiText("GitPanel", "Working tree clean");
    if (!Git.staged().empty()) {
      if (Git.canCommit())
        choose(guiText("GitPanel", "Commit staged"), [this] { gitCommit(); });
      else
        Feedback =
            guiText("GitPanel",
                    "Protected files are staged. Review them outside Harness.");
    }
    choose(guiText("GitHistoryDialog", "Commit history"),
           [this] { gitHistory(); });
    choose(guiText("GitHistoryDialog", "File history"), [this] {
      ask(guiText("GitHistoryDialog", "File history"), {},
          [this](const QString &path) {
            if (!path.isEmpty())
              gitHistory(0, path);
            return false;
          });
      Back = [this] { gitMenu(); };
    });
    choose(guiText("GitPanel", "Fetch or push…"), [this] { gitRemote({}); });
  }
  choose(guiText("ReviewView", "Refresh"), [this] { git(); });
  choose(guiText("Main", "Project files"), [this] { files(); });
  if (dirtyFiles())
    Feedback = guiText("GitPanel", "Git shows saved files only.");
}

void WorkspaceScreen::gitChanges(bool staged) {
  const auto files = staged ? Git.staged() : Git.changes();
  picker(staged ? guiText("GitPanel", "Staged")
                : guiText("GitPanel", "Changes"));
  Back = [this] { gitMenu(); };
  for (const auto &item : files) {
    const auto row = item.toMap();
    const auto path = field(row, "path");
    choose(changedFile(row), [this, row, path, staged] {
      if (!row.value("available").toBool()) {
        Feedback = guiText("GitPanel", "Protected or unsupported file");
        return;
      }
      Git.showDiff(path, staged);
      gitWait([this] { gitDiff(); });
    });
  }
  if (files.isEmpty())
    choose(guiText("GitPanel", "No text changes."), [this] { gitMenu(); });
  if (staged && Git.canCommit())
    choose(guiText("GitPanel", "Commit staged"), [this] { gitCommit(); });
}

void WorkspaceScreen::gitDiff() {
  const auto path = Git.diffPath();
  const bool history = !Git.diffCommit().isEmpty(), staged = Git.diffStaged();
  const auto base = Git.diffBase();
  const auto revision = (base.isEmpty() ? QString{} : base.left(8) + " → ") +
                        Git.diffCommit().left(8);
  const auto heading = (history ? revision + "   " : QString{}) + path +
                       "   +" + QString::number(Git.additions()) + "  −" +
                       QString::number(Git.deletions());
  const auto patch = Git.diff().isEmpty()
                         ? guiText("GitPanel", "No text changes.")
                         : Git.diff();
  details(heading, patch, guiText("GitPanel", "View diff"),
          [this, path, heading, history, staged, patch] {
            picker(heading);
            Back = [this] { gitDiff(); };
            const auto file = QDir(Git.directory()).absoluteFilePath(path);
            const bool dirty = gitFileModified();
            const bool allowed = !history && (staged || !dirty);
            if (allowed) {
              const auto button = staged ? guiText("GitPanel", "Unstage file")
                                         : guiText("GitPanel", "Stage file");
              choose(button, [this, button, path, staged, patch] {
                confirm(
                    button + "   ·   " + path, patch,
                    [this, path, staged] {
                      Git.stage(path, !staged);
                      gitWait([this] { gitMenu(); });
                    },
                    [this] { gitDiff(); });
              });
            } else if (dirty)
              Feedback = guiText("GitPanel", "Git shows saved files only.");
            if (Git.hunkCount() > 0) {
              choose(guiText("CodeEditor", "Search changes in this file"),
                     [this] { gitHunks(); });
              choose(guiText("CodeEditor", "Compare side by side"),
                     [this] { gitCompare(); });
              if (allowed && Git.canStageHunk())
                choose(staged ? guiText("CodeEditor", "Unstage selected lines")
                              : guiText("CodeEditor", "Stage selected lines"),
                       [this] { gitSelection(); });
            }
            if (QFileInfo(file).isFile())
              choose(guiText("EditorWorkspace", "Edit file"),
                     [this, path] { editFile(path, false); });
            choose(guiText("GitHistoryDialog", "File history"),
                   [this, path] { gitHistory(0, path); });
            choose(guiText("EditorWorkspace", "Source control"),
                   [this] { gitMenu(); });
          });
  gitKeys(0, [this] { gitDiff(); });
  Back = [this, history, staged] {
    if (history)
      gitLog();
    else
      gitChanges(staged);
  };
}

void WorkspaceScreen::gitHunks() {
  const auto title = guiText("CodeEditor", "Search changes in this file");
  picker(title);
  Back = [this] { gitDiff(); };
  for (const auto &item : Git.changeOutline({})) {
    auto row = item.toMap();
    const int block = row.value("block").toInt(),
              start = row.value("row").toInt();
    const auto caption =
        guiText("EditorWorkspace", "Line %1").arg(field(row, "line")) + "  +" +
        field(row, "added") + "  −" + field(row, "removed") + "   " +
        field(row, "title");
    choose(caption, [this, start] { gitBlock(start, [this] { gitHunks(); }); });
    Choices.back().Aliases = Git.hunkText(block);
  }
}

bool WorkspaceScreen::gitFileModified() const {
  // Buffer keys keep the path the user opened. Git resolves directory
  // aliases (including /var on macOS). Use the root captured at open time.
  const auto root = Git.directory();
  const auto path = Git.diffPath();
  return std::any_of(Buffers.cbegin(), Buffers.cend(), [&](const auto &file) {
    return file.Document.canonicalRoot() == root &&
           file.Document.relativePath() == path && file.modified();
  });
}

bool WorkspaceScreen::gitCanEdit() const {
  return Git.canStageHunk() && Git.diffCommit().isEmpty() &&
         (Git.diffStaged() || !gitFileModified());
}

// Only project a working-tree patch onto the saved file it describes.
// An open tab can predate the patch. Check its context and additions once
// on entry, without running Git or reading the disk during a repaint.
bool WorkspaceScreen::matchesPatch(const OpenFile &file) const {
  if (Git.busy() || !Git.hunkCount() || Git.diffStaged() ||
      !Git.diffCommit().isEmpty() || file.Document.newFile() ||
      file.Document.conflict() ||
      file.Document.relativePath() != Git.diffPath() ||
      file.Document.canonicalRoot() != Git.directory())
    return false;

  const auto saved = QString::fromStdString(file.Saved);
  const auto patch = Git.diff();
  int row = 0, number = 1;
  qsizetype start = 0;
  for (auto part : QStringView(patch).tokenize(u'\n')) {
    const int target = Git.lineNumbers(++row).y();
    if (!target)
      continue;
    while (number < target) {
      const auto end = saved.indexOf(u'\n', start);
      if (end < 0)
        return false;
      start = end + 1;
      ++number;
    }
    part = part.sliced(1);
    if (target == 1 && part.startsWith(QChar::ByteOrderMark))
      part = part.sliced(1);
    if (part.endsWith(u'\r'))
      part.chop(1);
    const auto tail = QStringView(saved).sliced(start);
    if (!tail.startsWith(part) ||
        (tail.size() > part.size() && tail[part.size()] != u'\n'))
      return false;
  }
  return true;
}

bool WorkspaceScreen::reviewingFile() const {
  if (!FileMatchesPatch || Git.busy())
    return false;
  const auto file = Buffers.constFind(BufferPath);
  return file != Buffers.cend() && !file->Document.conflict() &&
         file->Saved == FileText;
}

void WorkspaceScreen::previewFileChange(bool previous) {
  const int line = static_cast<int>(std::count(
                       FileText.begin(), FileText.begin() + FileCursor, '\n')) +
                   1;
  const int row = Git.workingHunk(line, previous);
  if (row)
    gitBlock(row, [this] { openBuffer(BufferPath); });
}

void WorkspaceScreen::fileGitActions() {
  const auto &file = Buffers[BufferPath];
  if (Git.busy() || GitRoot.isEmpty() || GitRoot != Git.directory() ||
      file.Document.canonicalRoot() != GitRoot || Git.canInitialize())
    return;
  if (reviewingFile()) {
    choose("F7  " + guiText("CodeEditor", "Next change"),
           [this] { previewFileChange(false); });
    choose("F8  " + guiText("CodeEditor", "Previous change"),
           [this] { previewFileChange(true); });
    choose(guiText("CodeEditor", "Search changes in this file"),
           [this] { gitHunks(); });
  }
  const auto path = file.Document.relativePath();
  for (const bool staged : {false, true}) {
    const auto entries = staged ? Git.staged() : Git.changes();
    for (const auto &entry : entries) {
      const auto item = entry.toMap();
      if (field(item, "path") != path || !item.value("available").toBool())
        continue;
      const auto title = staged ? guiText("GitPanel", "Staged")
                                : guiText("GitPanel", "Changes");
      choose(title + "   ·   " + path, [this, path, staged] {
        Git.showDiff(path, staged);
        gitWait([this] { gitDiff(); });
      });
      break;
    }
  }
  if (!file.Document.newFile())
    choose(guiText("GitHistoryDialog", "File history"),
           [this, path] { gitHistory(0, path); });
}

void WorkspaceScreen::gitFileKeys() {
  const bool history = !Git.diffCommit().isEmpty();
  // A pinned comparison has no adjacent revisions. Opening the commit
  // list again can also select a different group from the one on screen.
  if (history &&
      (!Git.diffBase().isEmpty() || Git.selectedCommit() != Git.diffCommit()))
    return;
  const bool staged = Git.diffStaged();
  const auto files =
      history ? Git.commitFiles() : (staged ? Git.staged() : Git.changes());
  QStringList paths;
  for (const auto &item : files) {
    const auto row = item.toMap();
    if (row.value("available").toBool())
      paths.append(field(row, "path"));
  }
  const auto at = paths.indexOf(Git.diffPath());
  if (at < 0 || paths.size() < 2)
    return;

  const auto visit = [this, history, staged,
                      split = bool(ReaderLayout)](const QString &path) {
    if (Git.busy())
      return;
    if (history)
      Git.showCommitFile(path);
    else
      Git.showDiff(path, staged);
    gitWait([this, split] {
      if (split && Git.hunkCount())
        gitCompare();
      else
        gitDiff();
    });
  };
  const auto next = paths[(at + 1) % paths.size()];
  const auto previous = paths[(at + paths.size() - 1) % paths.size()];
  ReaderKeys.push_back({Event::n,
                        "N " + guiText("GitDiffNavigator", "Next changed file"),
                        [visit, next] { visit(next); }});
  ReaderKeys.push_back(
      {Event::p, "P " + guiText("GitDiffNavigator", "Previous changed file"),
       [visit, previous] { visit(previous); }});
}

void WorkspaceScreen::gitKeys(int row, Action back) {
  if (!row)
    gitFileKeys();
  if (!ReaderLayout)
    ReaderLanguage = "diff";
  if (!Git.hunkCount())
    return;
  ReaderKeys.push_back(
      {Event::F7, "F7 " + guiText("CodeEditor", "Next change"),
       [this, row, back] { gitBlock(Git.nextHunk(row, false), back); }});
  ReaderKeys.push_back(
      {Event::F8, "F8 " + guiText("CodeEditor", "Previous change"),
       [this, row, back] { gitBlock(Git.nextHunk(row, true), back); }});
  const auto target = Git.workingLine(row);
  if (target && gitCanEdit()) {
    ReaderKeys.push_back(
        {Event::CtrlO,
         "Ctrl-O " + guiText("EditorWorkspace", "Line %1").arg(target),
         [this, target, row, back] {
           openLocation(Git.diffPath(), false, QString::number(target));
           if (Current == Page::File)
             Back = [this, row, back] { gitBlock(row, back); };
         }});
  }
}

void WorkspaceScreen::gitBlock(int row, Action back) {
  // Read the live editor before deciding whether staging is available.
  // Esc, a gutter click or undo followed by F7 can all arrive here.
  snapshotFile();
  const auto ordinal = Git.hunkAt(row);
  if (!ordinal)
    return;
  const auto caption =
      QString("%1/%2   ").arg(ordinal).arg(Git.hunkCount()) + Git.diffPath();
  const auto patch = Git.hunkText(ordinal);
  if (gitCanEdit()) {
    const auto title = Git.diffStaged() ? guiText("CodeEditor", "Unstage block")
                                        : guiText("CodeEditor", "Stage block");
    details(caption, patch, title, [this, row, patch, title, back] {
      confirm(
          title, patch,
          [this, row] {
            Git.stageHunk(row);
            gitWait([this] { gitMenu(); });
          },
          [this, row, back] { gitBlock(row, back); });
    });
  } else
    reader(caption, patch);
  gitKeys(row, back);
  Back = std::move(back);
}

// A comparison owns one projection. Keep the paired rows stable when
// scrolling horizontally, reflowing or selecting a range to (un)stage.
struct WorkspaceScreen::GitComparison {
  QStringList Left;
  QStringList Right;
  int Longest = 0;
  int Column = 0;
  int LastColumn = 0;
  int Step = 1;
};

void WorkspaceScreen::gitCompare() {
  details(guiText("CodeEditor", "Compare side by side"), {},
          guiText("CodeEditor", "Unified diff"), [this] { gitDiff(); });
  const auto sides = Git.splitText();
  if (sides.size() != 2) {
    Body = guiText("GitPanel", "No text changes.");
    Back = [this] { gitDiff(); };
    return;
  }
  auto view = std::make_shared<GitComparison>();
  view->Left = sides[0].split('\n');
  view->Right = sides[1].split('\n');
  for (const auto &side : {&view->Left, &view->Right})
    for (const auto &line : std::as_const(*side))
      view->Longest = std::max(view->Longest, columns(plain(line)));
  ReaderLayout = [this, view](int width) { return splitPatch(width, *view); };
  const auto shift = [this, view](int direction) {
    const int next =
        std::clamp(view->Column + direction * view->Step, 0, view->LastColumn);
    if (next != view->Column) {
      view->Column = next;
      LayoutWidth = 0;
    }
  };
  if (gitCanEdit()) {
    const auto label = Git.diffStaged()
                           ? guiText("CodeEditor", "Unstage selected lines")
                           : guiText("CodeEditor", "Stage selected lines");
    ReaderKeys.push_back({Event::s, "S " + label, [this] { gitRange(true); }});
  }
  const auto canPan = [view] { return view->LastColumn > 0; };
  ReaderKeys.push_back({Event::ArrowLeft, "←", [shift] { shift(-1); }, canPan});
  ReaderKeys.push_back({Event::ArrowRight, "→", [shift] { shift(1); }, canPan});
  gitKeys(0, [this] { gitCompare(); });
  Back = [this] { gitDiff(); };
}

StyledText WorkspaceScreen::splitPatch(int available, GitComparison &view) {
  StyledText result;
  const auto &left = view.Left, &right = view.Right;
  // Retain the projection row even on small screens. It is the index used
  // for selection. The two source line numbers are additional context.
  const int digits = QString::number(left.size()).size();
  const int side = (available - digits - 4) / 2;
  const int sourceDigits = QString::number(Git.lastLine()).size();
  const int gutter = side > sourceDigits + 12 ? sourceDigits + 1 : 0;
  const int width = std::max(3, side - gutter - 1);
  view.Step = std::max(1, width / 2);
  view.LastColumn = view.Longest > width ? view.Longest - width + 1 : 0;
  view.Column = std::min(view.Column, view.LastColumn);
  const int prefix = view.Column > 0;
  const int limit = view.Column + width - prefix;
  Title = guiText("CodeEditor", "Compare side by side");
  if (view.LastColumn)
    Title += QString("   %1–%2 / %3")
                 .arg(view.Column + 1)
                 .arg(limit - (limit < view.Longest))
                 .arg(view.Longest);
  Title += "   " + Git.diffPath();
  auto appendSide = [&](int row, const QString &text, QChar sign,
                        const QString &role) {
    const auto cells = ftxui::Utf8ToGlyphs(plain(text).toStdString());
    const bool trimmed = cells.size() > static_cast<size_t>(limit);
    int used = prefix;
    QString lead(sign);
    std::string hidden;
    if (prefix) {
      lead += text.isEmpty() ? u' ' : u'…';
      // A wide glyph can straddle the left edge. Pad its remaining
      // cell so both sides still show the same source columns.
      for (int i = 0; i < view.Column && i < int(cells.size()); ++i)
        hidden += cells[i];
      if (view.Column < int(cells.size()) && cells[view.Column].empty()) {
        lead += u' ';
        ++used;
      }
    }
    std::string display;
    for (size_t i = view.Column; i < cells.size(); ++i) {
      if (cells[i].empty())
        continue;
      const int span = i + 1 < cells.size() && cells[i + 1].empty() ? 2 : 1;
      if (used + span > width - trimmed)
        break;
      used += span;
      display += cells[i];
    }
    const auto shown = QString::fromStdString(display);
    const auto tail = (trimmed ? QStringLiteral("…") : QString{}) +
                      QString(width - used - trimmed, ' ');
    // The desktop Git model supplies grapheme-safe UTF-16 boundaries.
    // Account for expanded tabs without highlighting ellipses or padding.
    const auto change = Git.splitSpan(row);
    if (change.isNull()) {
      result.append(lead + shown + tail, role);
      return;
    }
    const auto skipped = QString::fromStdString(hidden).size();
    const auto boundary = [&](int offset) {
      return std::clamp<qsizetype>(plain(text.first(offset)).size() - skipped,
                                   0, shown.size());
    };
    const auto start = boundary(change.x());
    const auto end = boundary(change.y());
    result.append(lead + shown.first(start), role);
    result.append(shown.sliced(start, end - start), role, Face::Change);
    result.append(shown.mid(end) + tail, role);
  };
  auto number = [gutter](int line) {
    if (!gutter || !line)
      return QString(gutter, ' ');
    return QString::number(line).rightJustified(gutter - 1, ' ') + " ";
  };
  for (qsizetype i = 0; i < left.size(); ++i) {
    const auto pair = Git.splitRows(i + 1);
    const bool changed = pair.x() != pair.y();
    if (i)
      result.append("\n");
    result.append(QString::number(i + 1).rightJustified(digits, ' ') + " " +
                      number(Git.lineNumbers(pair.x()).x()),
                  "comment");
    const auto common = !changed && left[i].startsWith("@@") ? "keyword" : "";
    const bool removed = changed && pair.x();
    const bool added = changed && pair.y();
    appendSide(pair.x(), left[i], removed ? u'-' : u' ',
               removed ? "removed" : common);
    result.append(" │ " + number(Git.lineNumbers(pair.y()).y()), "comment");
    appendSide(pair.y(), right.value(i), added ? u'+' : u' ',
               added ? "added" : common);
  }
  return result;
}

void WorkspaceScreen::gitSelection() {
  auto rows = Git.displayPatch().split('\n');
  for (int i = 0; i < rows.size(); ++i)
    rows[i] = QString::number(i + 1) + "   " + rows[i];
  const auto title = Git.diffStaged()
                         ? guiText("CodeEditor", "Unstage selected lines")
                         : guiText("CodeEditor", "Stage selected lines");
  details(title, rows.join('\n'), title, [this] { gitRange(false); });
  Back = [this] { gitDiff(); };
}

void WorkspaceScreen::gitRange(bool split) {
  const auto title = Git.diffStaged()
                         ? guiText("CodeEditor", "Unstage selected lines")
                         : guiText("CodeEditor", "Stage selected lines");
  const auto restore = [this, split] {
    if (split)
      gitCompare();
    else
      gitSelection();
  };
  ask(title + "  ·  12-18", {},
      [this, title, split, restore](const QString &range) {
        static const QRegularExpression pattern(R"(^(\d+)(?:-(\d+))?$)");
        const auto match = pattern.match(range);
        const int first = match.captured(1).toInt(),
                  last =
                      match.hasCaptured(2) ? match.captured(2).toInt() : first;
        const auto rows = Git.displayPatch().split('\n');
        if (first <= 0 || last < first || last > rows.size() ||
            (split && Git.splitRows(last).isNull())) {
          Feedback = guiText("CodeEditor", "No such line or column");
          return false;
        }
        const auto change = Git.selectionCounts(first, last, split);
        if (change.isNull()) {
          Feedback = guiText("CodeEditor", "No changes selected");
          return false;
        }
        // Confirm the full untruncated old and new lines, regardless of the
        // column width or which projection the user selected them in.
        QStringList body{
            Git.diffPath(),
            guiText("CodeEditor", "Both sides of a replacement are included.")};
        for (int i = 0; i < rows.size(); ++i)
          if (Git.inSelection(i + 1, first, last, split))
            body << rows[i];
        confirm(
            title + "  +" + QString::number(change.x()) + "  −" +
                QString::number(change.y()),
            body.join('\n'),
            [this, first, last, split] {
              Git.stageSelection(first, last, split);
              gitWait([this] { gitMenu(); });
            },
            restore);
        return false;
      });
  Back = restore;
}

void WorkspaceScreen::gitCommit() {
  if (!Git.canCommit())
    return;
  edit(guiText("GitPanel", "Commit message"), {},
       [this](const QString &message) {
         if (message.trimmed().isEmpty())
           return false;
         QStringList lines{gitSummary(Git), message,
                           guiText("GitPanel",
                                   "Only staged changes will be committed. "
                                   "Nothing will be pushed.")};
         for (const auto &item : Git.staged())
           lines << changedFile(item.toMap());
         confirm(
             guiText("GitPanel", "Commit to %1").arg(Git.branch()),
             lines.join("\n\n"),
             [this, message] {
               Git.commit(message);
               gitWait([this] {
                 gitMenu();
                 Feedback = guiText("GitPanel", "Committed locally.");
               });
             },
             [this] { gitMenu(); });
         return false;
       });
  Back = [this] { gitMenu(); };
}

void WorkspaceScreen::gitHistory(int page, QString path, QString query,
                                 bool author) {
  GitQuery = query;
  GitByAuthor = author;
  Git.logPage(page, path, query, author);
  gitWait([this] { gitLog(); });
}

void WorkspaceScreen::gitLog() {
  const auto path = Git.historyPath();
  const int page = Git.historyPage();
  const auto title =
      path.isEmpty()
          ? guiText("GitHistoryDialog", "Commit history")
          : guiText("GitHistoryDialog", "File history") + "   ·   " + path;
  picker(title + "   ·   " + QString::number(page + 1));
  Back = [this] { gitMenu(); };
  const auto base = Git.comparisonBase();
  if (!base.isEmpty())
    Feedback =
        guiText("GitHistoryDialog", "Compare from %1 · Select another revision")
            .arg(base.left(10));
  for (const auto &item : Git.history()) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    auto label = id.left(10) + "  ·  " + field(row, "subject") + "  ·  " +
                 field(row, "author");
    choose((base == id ? "• " : "  ") + label, [this, id, label, path, base] {
      picker(label);
      Back = [this] { gitLog(); };
      if (id != base)
        choose(guiText("GitPanel", "View diff"), [this, id, path] {
          Git.inspectCommit(id);
          gitWait([this, path] {
            if (!path.isEmpty()) {
              gitDiff();
              return;
            }
            picker(guiText("GitHistoryDialog", "Changed files") + "  ·  " +
                   Git.selectedCommit().left(10));
            Back = [this] { gitLog(); };
            for (const auto &item : Git.commitFiles()) {
              const auto row = item.toMap();
              choose(changedFile(row), [this, row] {
                if (!row.value("available").toBool()) {
                  Feedback =
                      guiText("GitPanel", "Protected or unsupported file");
                  return;
                }
                Git.showCommitFile(field(row, "path"));
                gitWait([this] { gitDiff(); });
              });
            }
          });
        });
      choose(guiText("GitHistoryDialog", "Copy commit ID"),
             [this, id] { copyText(id); });
      if (!path.isEmpty())
        choose(id == base
                   ? guiText("GitHistoryDialog", "Clear comparison base")
                   : guiText("GitHistoryDialog", "Set as comparison base"),
               [this, id, base] {
                 Git.pinRevision(id == base ? QString{} : id);
                 gitLog();
               });
    });
  }
  if (Git.history().empty())
    Feedback = guiText("GitHistoryDialog", "No matching commits.");
  for (bool author : {false, true}) {
    auto text = author ? guiText("GitHistoryDialog", "Search authors")
                       : guiText("GitHistoryDialog", "Search commit messages");
    choose(text, [this, text, path, author] {
      ask(text, GitQuery, [this, path, author](const QString &query) {
        gitHistory(0, path, query, author);
        return false;
      });
      Back = [this] { gitLog(); };
    });
  }
  if (page > 0)
    choose(guiText("GitHistoryDialog", "Newer commits"), [this, page, path] {
      gitHistory(page - 1, path, GitQuery, GitByAuthor);
    });
  if (Git.moreHistory())
    choose(guiText("GitHistoryDialog", "Older commits"), [this, page, path] {
      gitHistory(page + 1, path, GitQuery, GitByAuthor);
    });
}

void WorkspaceScreen::gitRemote(QString name) {
  Git.prepareRemote(name);
  gitWait([this] {
    auto remote = Git.target();
    const auto id = field(remote, "id");
    const auto branch = field(remote, "branch");
    const auto name = field(remote, "name");
    picker(guiText("GitRemoteDialog", "Remote") + "   ·   " + name);
    Back = [this] { gitMenu(); };
    if (!name.isEmpty()) {
      const auto fetch = guiText("GitRemoteDialog", "Fetch");
      choose(
          fetch + "   ·   " + field(remote, "fetchUrl"), [this, remote, fetch] {
            confirm(
                fetch, field(remote, "fetchUrl"),
                [this] {
                  Git.fetch();
                  gitWait([this] {
                    gitMenu();
                    Feedback = guiText("GitRemoteDialog",
                                       "Fetched. Local files are unchanged.");
                  });
                },
                [this] { gitMenu(); });
          });
      auto upstream = field(remote, "upstream");
      bool publishing = upstream.isEmpty();
      bool behind = upstream == name + "/" + branch &&
                    field(remote, "url") == field(remote, "fetchUrl") &&
                    Git.behind() > 0;
      if (behind)
        Feedback = guiText("GitRemoteDialog",
                           "This branch is behind. Integrate upstream changes "
                           "outside Harness, then fetch again.");
      else if (!id.isEmpty()) {
        auto button = publishing ? guiText("GitRemoteDialog", "Publish branch")
                                 : guiText("GitRemoteDialog", "Push branch");
        choose(button + "   ·   " + name + "/" + branch, [this, remote, button,
                                                          publishing] {
          const QStringList review{
              field(remote, "url"),
              field(remote, "local") + "  →  " + field(remote, "name") + "/" +
                  field(remote, "branch"),
              field(remote, "id"),
              publishing ? guiText("GitRemoteDialog",
                                   "Publish this branch and set its upstream. "
                                   "Only committed history will be sent.")
                         : guiText("GitRemoteDialog",
                                   "Only committed history will be sent. Your "
                                   "working files will not change.")};
          confirm(
              button, review.join("\n\n"),
              [this] {
                Git.push();
                gitWait([this] {
                  gitMenu();
                  Feedback = guiText("GitPanel", "Pushed to remote.");
                });
              },
              [this] { gitMenu(); });
        });
      }
    }
    for (const auto &other : Git.remotes())
      if (other != name)
        choose(guiText("GitRemoteDialog", "Remote") + "   ·   " + other,
               [this, other] { gitRemote(other); });
    choose(guiText("GitRemoteDialog", "Add remote"), [this] {
      options({guiText("GitRemoteDialog", "Add remote"),
               {{"name", "origin"}},
               {{"name", guiText("GitRemoteDialog", "Remote name")},
                {"url", guiText("GitRemoteDialog", "Repository URL")}},
               guiText("GitRemoteDialog", "Add remote"),
               [this](const QVariantMap &settings) {
                 const auto name = field(settings, "name"),
                            url = field(settings, "url");
                 if (name.isEmpty() || url.isEmpty())
                   return;
                 confirm(
                     guiText("GitRemoteDialog", "Add remote"),
                     name + "\n" + url,
                     [this, name, url] {
                       Git.addRemote(name, url);
                       gitWait([this] { gitMenu(); });
                     },
                     [this] { showOptions(); });
               },
               [this] { gitMenu(); }});
      Feedback = guiText("GitRemoteDialog",
                         "Use an existing repository. Git handles "
                         "authentication. Do not paste a password or token.");
    });
  });
}
} // namespace neverd::harness::terminal
