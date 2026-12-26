//===- TerminalFiles.cpp - Project text editor ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Manual edits use the same project boundary and disk conflict checks as the
/// GUI.

#include "Config.h"
#include "TerminalScreen.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <algorithm>

namespace neverd::harness::terminal {
namespace {
QString rootPath(WorkspaceClient &client) {
  return field(client.activeProject(), "directory");
}

bool safeForInput(const QString &value) {
  return std::none_of(value.begin(), value.end(), [](QChar c) {
    return c != '\n' && c != '\t' && c.category() == QChar::Other_Control;
  });
}

int fileOffset(const QString &text, int line, int column) {
  if (line <= 0 || column <= 0)
    return -1;
  qsizetype start = 0;
  for (int i = 1; i < line; ++i) {
    auto end = text.indexOf('\n', start);
    if (end < 0)
      return -1;
    start = end + 1;
  }
  qsizetype pos = start;
  for (int i = 1; i < column; ++i) {
    if (pos == text.size() || text[pos] == '\n')
      return -1;
    pos += text[pos].isHighSurrogate() ? 2 : 1;
  }
  return static_cast<int>(QStringView(text).first(pos).toUtf8().size());
}

// The terminal selection is an inclusive line range, just like Go to line.
// Return QString offsets and leave the delimiter after the last line intact.
std::optional<std::pair<qsizetype, qsizetype>>
selectionBounds(const QString &text, const QString &range) {
  static const QRegularExpression lines(
      R"(^([1-9][0-9]*)(?:-([1-9][0-9]*))?$)");
  const auto match = lines.match(range);
  const auto first = match.captured(1).toInt();
  const auto last = match.hasCaptured(2) ? match.captured(2).toInt() : first;
  if (first <= 0 || last < first)
    return {};
  qsizetype start = 0;
  for (int i = 1; i < first; ++i) {
    const auto next = text.indexOf('\n', start);
    if (next < 0)
      return {};
    start = next + 1;
  }
  auto end = text.indexOf('\n', start);
  for (int i = first; i < last; ++i) {
    if (end < 0)
      return {};
    end = text.indexOf('\n', end + 1);
  }
  return std::pair{start, end < 0 ? text.size() : end};
}
} // namespace

void WorkspaceScreen::files(QString query) {
  Client.refreshFiles();
  picker(guiText("Main", "Project files"));
  const auto root = rootPath(Client);
  for (const auto &entry : Client.files()) {
    const auto item = entry.toMap();
    const auto path = field(item, "path");
    const auto depth = std::clamp(item.value("depth").toInt(), 0, 12);
    const bool directory = item.value("directory").toBool();
    const auto prefix =
        directory ? (item.value("expanded").toBool() ? "▾  " : "▸  ") : "   ";
    const auto name = field(item, "name");
    choose(QString(depth * 2, ' ') + prefix + name, [this, path, directory] {
      if (directory) {
        const int index = Selected;
        Client.toggleDirectory(path);
        files();
        Selected = index;
      } else
        filePage(path);
    });
    Choices.back().Aliases = QDir(root).relativeFilePath(path);
  }
  choose(guiText("EditorWorkspace", "Open file"),
         [this] { editFile({}, false); });
  choose(guiText("EditorWorkspace", "New file"),
         [this] { editFile({}, true); });
  choose(guiText("EditorWorkspace", "Code editor"), [this] { fileTabs(); });
  choose(guiText("ReviewView", "Refresh"), [this] { files(); });
  Filter = std::move(query);
}

QString codeModeName(const QString &language) {
  if (language == "plain")
    return guiText("FilePreview", "Plain text");
  static const auto names = [] {
    QMap<QString, QString> names;
    for (const auto &item : syntax::languages()) {
      const auto mode = item.toMap();
      names.insert(field(mode, "id"), field(mode, "name"));
    }
    return names;
  }();
  const auto name = names.value(language);
  return name.isEmpty() ? guiText("FilePreview", "Generic code") : name;
}

void WorkspaceScreen::codeModes(const QString &detected,
                                const QString &selected,
                                std::function<void(QString)> apply,
                                Action back) {
  picker(guiText("Conversation", "Search languages or extensions"));
  Back = std::move(back);
  const auto add = [&](const QString &id, const QString &name,
                       const QString &aliases) {
    if (id == selected)
      Selected = static_cast<int>(Choices.size());
    choose((id == selected ? "✓  " : "   ") + name, [apply, id] { apply(id); });
    Choices.back().Aliases = aliases;
  };
  add({},
      guiText("ModelSettings", "Automatic") + "  ·  " + codeModeName(detected),
      "auto");
  add("plain", codeModeName("plain"), "plain text txt");
  add("generic", codeModeName("generic"), "generic");
  for (const auto &item : syntax::languages()) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    add(id, field(row, "name") + "  ·  " + field(row, "detail"),
        id + " " + field(row, "aliases"));
  }
}

void WorkspaceScreen::filePage(const QString &path, QString mode, int top) {
  const auto root = rootPath(Client);
  const auto relative = QDir(root).relativeFilePath(path);
  if (!isProjectFile(root, relative, objectPaths())) {
    Feedback = guiText("neverd::harness::ProjectDocument",
                       "Choose a project text file, not a link, private data "
                       "or an analysis object.");
    return;
  }
  Client.closePreview();
  Client.previewFile(path);
  if (Client.previewPath() != QFileInfo(path).absoluteFilePath())
    return;
  const auto detected = syntax::detect(relative, Client.previewText());
  const auto language = mode.isEmpty() ? detected : mode;
  const auto changeMode = guiText("Conversation", "Select language mode: %1")
                              .arg(codeModeName(language));
  details(
      relative, Client.previewText(), guiText("Main", "Project files"),
      [this, path, relative, mode, detected, changeMode] {
        const auto top = ReaderTop;
        picker(relative);
        Back = [this, path, mode, top] { filePage(path, mode, top); };
        choose(guiText("EvidenceView", "Attach as reference"), [this] {
          Client.attachPreview(isSide());
          chat();
        });
        choose(guiText("EditorWorkspace", "Edit file"),
               [this, path] { editFile(path, false); });
        choose(changeMode, [this, detected, mode, path, top] {
          codeModes(
              detected, mode,
              [this, path, top](QString next) { filePage(path, next, top); },
              [this, path, mode, top] { filePage(path, mode, top); });
        });
        choose(guiText("EditorWorkspace", "Copy relative path"),
               [this, relative] { copyText(relative); });
        choose(guiText("Main", "Project files"), [this] { files(); });
      });
  ReaderLanguage = language;
  ReaderTop = top;
  Back = [this] { files(); };
}

void WorkspaceScreen::editFile(QString path, bool create) {
  if (!path.isEmpty()) {
    openLocation(path, create);
    return;
  }
  ask(create ? guiText("EditorWorkspace", "New file")
             : guiText("Main", "Search files or paste path:line:column"),
      {}, [this, create](const QString &value) {
        if (!value.isEmpty())
          openLocation(value, create);
        return false;
      });
  Back = [this] { fileTabs(); };
}

void WorkspaceScreen::openLocation(const QString &input, bool create,
                                   int targetLine) {
  const auto root = rootPath(Client);
  // Reject UNC and device paths before even testing existence. File links
  // may come from a reply or a pasted path.
  if (isRemotePath(input) || isRemotePath(root)) {
    Feedback = guiText("neverd::harness::HarnessController",
                       "File links must point to an existing text file in the "
                       "current project.");
    return;
  }
  QString name = QDir::fromNativeSeparators(input);
  static const QRegularExpression pattern(R"(:(\d+)(?::(\d+))?$)");
  const auto match = pattern.match(name);
  const bool location = !create && !targetLine && match.hasMatch() &&
                        !QFileInfo::exists(QDir(root).absoluteFilePath(name));
  if (location)
    name.truncate(match.capturedStart());
  const auto path = QDir::cleanPath(QDir(root).absoluteFilePath(name));
  if (!Buffers.contains(path) || create) {
    OpenFile file;
    QString content;
    file.Objects = objectPaths();
    if (!file.Document.open(root, path, file.Objects, create, content)) {
      Feedback = file.Document.problem();
      return;
    }
    // Never give FTXUI escape sequences. Refuse rather than change the
    // original file invisibly when the user saves it.
    if (!safeForInput(content)) {
      Feedback =
          TerminalText::tr("This text contains terminal control characters.");
      return;
    }
    if (Buffers.contains(path)) {
      Feedback = guiText("neverd::harness::ProjectDocument",
                         "A file already exists at this path.");
      return;
    }
    file.Text = file.Saved = content.toStdString();
    file.DetectedMode = syntax::detect(path, content);
    Buffers.insert(path, std::move(file));
  }
  auto &file = Buffers[path];
  int cursor = file.Cursor;
  if (location || targetLine) {
    cursor = fileOffset(
        QString::fromStdString(file.Text),
        targetLine ? targetLine : match.captured(1).toInt(),
        location && match.hasCaptured(2) ? match.captured(2).toInt() : 1);
    if (cursor < 0) {
      Feedback = guiText("CodeEditor", "No such line or column");
      return;
    }
  }
  selectFile(path, cursor);
}

void WorkspaceScreen::selectFile(const QString &path, int cursor) {
  snapshotFile();
  if (Buffers.contains(BufferPath) &&
      Buffers[BufferPath].Document.root() == rootPath(Client)) {
    PreviousFiles.append({BufferPath, FileCursor});
    if (PreviousFiles.size() > kEditorNavigationLocations)
      PreviousFiles.removeFirst();
    NextFiles.clear();
  }
  openBuffer(path);
  if (Current == Page::File)
    FileCursor = cursor;
}

void WorkspaceScreen::openBuffer(const QString &path) {
  if (!Buffers.contains(path) ||
      Buffers[path].Document.root() != rootPath(Client)) {
    chat();
    return;
  }
  resetActions();
  BufferPath = path;
  const auto &file = Buffers[path];
  Current = Page::File;
  FileText = file.Text;
  FileCursor = file.Cursor;
  FileMatchesPatch = matchesPatch(file);
  Feedback.clear();
}

void WorkspaceScreen::snapshotFile() {
  if (Current != Page::File || !Buffers.contains(BufferPath))
    return;
  auto &file = Buffers[BufferPath];
  file.Text = FileText;
  file.Cursor = FileCursor;
}

bool WorkspaceScreen::dirtyFiles() const {
  return std::any_of(Buffers.cbegin(), Buffers.cend(),
                     [](const OpenFile &file) { return file.modified(); });
}

bool WorkspaceScreen::saveBuffer() {
  snapshotFile();
  if (!Buffers.contains(BufferPath))
    return false;
  auto &file = Buffers[BufferPath];
  if (file.Document.root() != rootPath(Client))
    return false;
  file.Objects.append(objectPaths());
  file.Objects.removeDuplicates();
  if (!file.Document.save(file.Objects, QString::fromStdString(file.Text))) {
    Feedback = file.Document.problem();
    return false;
  }
  if (file.Saved != file.Text)
    FileMatchesPatch = false;
  file.Saved = file.Text;
  Feedback = TerminalText::tr("Saved %1").arg(file.Document.relativePath());
  return true;
}

void WorkspaceScreen::fileTabs() {
  picker(guiText("EditorWorkspace", "Code editor"));
  const auto root = rootPath(Client);
  for (auto it = Buffers.cbegin(); it != Buffers.cend(); ++it) {
    if (it->Document.root() != root)
      continue;
    choose((it->modified() ? "*  " : "   ") + it->Document.relativePath(),
           [this, path = it.key()] { selectFile(path, Buffers[path].Cursor); });
  }
  choose(guiText("Main", "Project files"), [this] { files(); });
  choose(guiText("EditorWorkspace", "Open file"),
         [this] { editFile({}, false); });
  choose(guiText("EditorWorkspace", "New file"),
         [this] { editFile({}, true); });
  if (!LastClosed.isEmpty())
    choose(guiText("EditorWorkspace", "Reopen closed file"),
           [this] { openLocation(LastClosed, false); });
  if (dirtyFiles())
    choose(guiText("EditorWorkspace", "Save all"), [this, root] {
      auto current = BufferPath;
      for (auto it = Buffers.cbegin(); it != Buffers.cend(); ++it) {
        if (it->Document.root() != root || !it->modified())
          continue;
        BufferPath = it.key();
        if (!saveBuffer()) {
          const auto message = Feedback;
          openBuffer(BufferPath);
          Feedback = message;
          return;
        }
      }
      BufferPath = current;
      fileTabs();
    });
  choose(guiText("EditorWorkspace", "Close other saved files"), [this, root] {
    Buffers.removeIf([&](auto it) {
      return it.key() != BufferPath && it->Document.root() == root &&
             !it->modified();
    });
    fileTabs();
  });
  if (Buffers.contains(BufferPath) &&
      Buffers[BufferPath].Document.root() == root)
    Back = [this] { openBuffer(BufferPath); };
}

void WorkspaceScreen::closeBuffer() {
  snapshotFile();
  auto close = [this] {
    if (!Buffers[BufferPath].Document.newFile())
      LastClosed = BufferPath;
    Buffers.remove(BufferPath);
    BufferPath.clear();
    FileText.clear();
    fileTabs();
  };
  if (!Buffers[BufferPath].modified()) {
    close();
    return;
  }
  picker(guiText("EditorWorkspace", "Save changes before closing?") + "  ·  " +
         Buffers[BufferPath].Document.relativePath());
  choose(guiText("FunctionModesEditor", "Save"), [this, close] {
    if (saveBuffer())
      close();
  });
  choose(guiText("EditorWorkspace", "Discard"), close);
  Back = [this] { openBuffer(BufferPath); };
}

void WorkspaceScreen::reloadBuffer() {
  auto reload = [this] {
    const auto path = BufferPath;
    auto original = Buffers.take(path);
    openLocation(path, false);
    if (!Buffers.contains(path))
      Buffers.insert(path, std::move(original));
  };
  if (Buffers[BufferPath].modified())
    confirm(guiText("EditorWorkspace", "Discard edits and reload?"), BufferPath,
            reload, [this] { openBuffer(BufferPath); });
  else
    reload();
}

void WorkspaceScreen::rememberFile() {
  if (!Buffers.contains(BufferPath))
    return;
  auto &file = Buffers[BufferPath];
  if (!file.Undo.empty() && file.Undo.last().first == FileText)
    return;
  file.Undo.append({FileText, FileCursor});
  file.Redo.clear();
  const auto limit =
      std::clamp<size_t>(8 * 1024 * 1024 / (1 + FileText.size()), 2, 128);
  while (static_cast<size_t>(file.Undo.size()) > limit)
    file.Undo.removeFirst();
}

void WorkspaceScreen::fileUndo(bool redo) {
  if (Current != Page::File)
    openBuffer(BufferPath);
  auto &file = Buffers[BufferPath];
  auto &from = redo ? file.Redo : file.Undo;
  auto &to = redo ? file.Undo : file.Redo;
  if (from.isEmpty())
    return;
  to.append({std::move(FileText), FileCursor});
  std::tie(FileText, FileCursor) = from.takeLast();
  Feedback.clear();
}

void WorkspaceScreen::fileHistory(bool next) {
  auto &from = next ? NextFiles : PreviousFiles;
  auto &to = next ? PreviousFiles : NextFiles;
  while (!from.empty()) {
    const auto [path, cursor] = from.takeLast();
    if (!Buffers.contains(path) ||
        Buffers[path].Document.root() != rootPath(Client))
      continue;
    to.append({BufferPath, FileCursor});
    openBuffer(path);
    FileCursor = std::min(static_cast<int>(FileText.size()), cursor);
    while (FileCursor > 0 &&
           static_cast<size_t>(FileCursor) < FileText.size() &&
           (FileText[FileCursor] & 0xc0) == 0x80)
      --FileCursor;
    return;
  }
}

void WorkspaceScreen::fileLine() {
  ask(guiText("SourceBar",
              "Line, line:column or range, e.g. 12, 12:4 or 12-18"),
      {}, [this](const QString &text) {
        bool single = !text.contains('-');
        auto line = text.section('-', 0, 0);
        int pos = fileOffset(
            QString::fromStdString(FileText), line.section(':', 0, 0).toInt(),
            line.contains(':') ? line.section(':', 1, 1).toInt() : 1);
        if (pos < 0) {
          Feedback = guiText("CodeEditor", "No such line or column");
          return false;
        }
        selectFile(BufferPath, pos);
        if (!single)
          fileSelection(text);
        return false;
      });
  Back = [this] { openBuffer(BufferPath); };
}

void WorkspaceScreen::fileSelection(QString range) {
  auto select = [this](const QString &input) {
    const auto text = QString::fromStdString(FileText);
    const auto bounds = selectionBounds(text, input);
    if (!bounds) {
      Feedback = guiText("CodeEditor", "No such line or column");
      return false;
    }
    const auto excerpt =
        text.sliced(bounds->first, bounds->second - bounds->first);
    const auto title =
        Buffers[BufferPath].Document.relativePath() + ":" + input;
    details(title, excerpt, guiText("EvidenceView", "Attach as reference"),
            [this, excerpt, title] {
              Client.attachSelection(excerpt, title, isSide());
              chat();
            });
    Back = [this] { openBuffer(BufferPath); };
    return false;
  };
  if (range.isEmpty()) {
    ask(guiText("SourceBar",
                "Line, line:column or range, e.g. 12, 12:4 or 12-18"),
        {}, select);
    Back = [this] { openBuffer(BufferPath); };
  } else
    select(range);
}

void WorkspaceScreen::fileFind(bool replace) {
  QList<Option> rows{{"query", guiText("CodeEditor", "Find")}};
  if (replace)
    rows.append(
        Option{"replacement", guiText("PathDialog", "Replace"), {}, {}, true});
  rows.append(Option{"case", guiText("CodeEditor", "Match case")});
  rows.append(Option{"word", guiText("CodeEditor", "Match whole word")});
  if (replace)
    rows.append(Option{"all", guiText("CodeEditor", "Replace all")});
  rows.append(Option{"lines", guiText("CodeEditor", "Find in selection") +
                                  "   ·   2-5"});
  options({replace ? guiText("PathDialog", "Replace")
                   : guiText("CodeEditor", "Find"),
           {{"query", FindText},
            {"replacement", ReplaceText},
            {"case", FileMatchCase},
            {"word", FileWholeWord},
            {"lines", Buffers[BufferPath].FindLines},
            {"all", false}},
           rows,
           replace ? guiText("PathDialog", "Replace")
                   : guiText("CodeEditor", "Next match"),
           [this, replace](const QVariantMap &data) {
             Buffers[BufferPath].FindLines = field(data, "lines");
             FindText = field(data, "query");
             ReplaceText = field(data, "replacement");
             FileMatchCase = data.value("case").toBool();
             FileWholeWord = data.value("word").toBool();
             fileMatch(0, replace, data.value("all").toBool());
           },
           [this] { openBuffer(BufferPath); }});
}

void WorkspaceScreen::fileMatch(int direction, bool replace, bool all) {
  snapshotFile();
  if (FindText.isEmpty()) {
    fileFind(replace);
    return;
  }
  auto pattern = QRegularExpression::escape(FindText);
  if (FileWholeWord)
    pattern = "(?<!\\w)" + pattern + "(?!\\w)";
  QRegularExpression expression(pattern,
                                QRegularExpression::UseUnicodePropertiesOption);
  if (!FileMatchCase)
    expression.setPatternOptions(expression.patternOptions() |
                                 QRegularExpression::CaseInsensitiveOption);
  auto text = QString::fromStdString(FileText);
  const auto from = QString::fromUtf8(FileText.data(), FileCursor).size();
  qsizetype start = -1, end = 0, first = -1, firstEnd = 0, count = 0;
  QString changed;
  const auto lines = Buffers[BufferPath].FindLines;
  qsizetype begin = 0, limit = text.size();
  if (!lines.isEmpty()) {
    auto bounds = selectionBounds(text, lines);
    if (!bounds) {
      Feedback = guiText("CodeEditor", "No such line or column");
      return;
    }
    std::tie(begin, limit) = *bounds;
  }
  auto matches = expression.globalMatchView(
      QStringView(text).sliced(begin, limit - begin));
  while (matches.hasNext()) {
    const auto match = matches.next();
    const auto beginMatch = begin + match.capturedStart();
    const auto endMatch = begin + match.capturedEnd();
    ++count;
    if (all) {
      if (start < 0)
        start = beginMatch;
      changed += QStringView(text).sliced(end, beginMatch - end);
      if (changed.size() + ReplaceText.size() > kMaxEditorBytes) {
        Feedback =
            guiText("CodeEditor", "Replacement exceeds the file size limit.");
        return;
      }
      changed += ReplaceText;
      end = endMatch;
      continue;
    }
    if (first < 0 || direction < 0) {
      first = beginMatch;
      firstEnd = endMatch;
    }
    const bool choose = direction < 0 ? beginMatch < from
                                      : beginMatch >= from + (direction > 0);
    if (choose) {
      start = beginMatch;
      end = endMatch;
      if (direction >= 0)
        break;
    }
  }
  if (start < 0) {
    start = first;
    end = firstEnd;
  }
  if (start < 0) {
    Feedback = guiText("CodeEditor", "No matches");
    return;
  }
  const auto offset =
      static_cast<int>(QStringView(text).first(start).toUtf8().size());
  selectFile(BufferPath, offset);
  if (!replace) {
    Feedback =
        guiText("CodeEditor", "Find") + "  ·  " + FindText + "  ·  F3 / F4";
    return;
  }
  if (all) {
    changed += QStringView(text).sliced(end);
  } else {
    changed = text.replace(start, end - start, ReplaceText);
    count = 1;
  }
  const auto bytes = changed.toStdString();
  if (bytes.size() > kMaxEditorBytes) {
    Feedback =
        guiText("CodeEditor", "Replacement exceeds the file size limit.");
    return;
  }
  rememberFile();
  FileText = bytes;
  FileCursor += static_cast<int>(ReplaceText.toUtf8().size());
  Feedback = guiText("CodeEditor", "Replaced: %1").arg(count);
}

void WorkspaceScreen::changeLine(int direction, bool duplicate) {
  openBuffer(BufferPath);
  auto lines = QString::fromStdString(FileText).split('\n');
  int index = static_cast<int>(
      std::count(FileText.begin(), FileText.begin() + FileCursor, '\n'));
  rememberFile();
  if (duplicate) {
    auto line = direction == 0 ? lines.at(index) : QString{};
    if (direction >= 0)
      ++index;
    lines.insert(index, line);
  } else if (direction == 0) {
    lines.removeAt(index);
    if (lines.isEmpty())
      lines.append(QString{});
    index = std::min(index, static_cast<int>(lines.size()) - 1);
  } else if (index + direction >= 0 && index + direction < lines.size()) {
    lines.swapItemsAt(index, index + direction);
    index += direction;
  }
  auto text = lines.join('\n');
  FileText = text.toStdString();
  FileCursor = fileOffset(text, index + 1, 1);
}

void WorkspaceScreen::fileActions() {
  picker(guiText("EditorWorkspace", "Code editor") + "  ·  " +
         Buffers[BufferPath].Document.relativePath());
  Back = [this] { openBuffer(BufferPath); };
  choose("Ctrl-S  " + guiText("FunctionModesEditor", "Save"), [this] {
    openBuffer(BufferPath);
    saveBuffer();
  });
  choose("Ctrl-T  " + guiText("Main", "Project files"), [this] { fileTabs(); });
  choose("Alt-Z  " + guiText("SourceBar", "Word wrap") +
             (Buffers[BufferPath].Wrap ? "  [✓]" : "  [ ]"),
         [this] {
           auto &file = Buffers[BufferPath];
           file.Wrap = !file.Wrap;
           openBuffer(BufferPath);
         });
  choose(guiText("Conversation", "Select language mode: %1")
             .arg(codeModeName(Buffers[BufferPath].codeMode())),
         [this] {
           const auto &file = Buffers[BufferPath];
           codeModes(
               file.DetectedMode, file.SelectedMode,
               [this](QString mode) {
                 Buffers[BufferPath].SelectedMode = std::move(mode);
                 openBuffer(BufferPath);
               },
               [this] { fileActions(); });
         });
  choose("Ctrl-G  " + guiText("SourceBar", "Go to line"),
         [this] { fileLine(); });
  choose("Ctrl-F  " + guiText("CodeEditor", "Find"), [this] { fileFind(); });
  choose("Ctrl-R  " + guiText("PathDialog", "Replace"),
         [this] { fileFind(true); });
  choose("F3  " + guiText("CodeEditor", "Next match"),
         [this] { fileMatch(1, false, false); });
  choose("F4  " + guiText("CodeEditor", "Previous match"),
         [this] { fileMatch(-1, false, false); });
  choose("Ctrl-Z  " + guiText("EditMenu", "Undo"), [this] { fileUndo(false); });
  choose("Ctrl-Y  " + guiText("EditMenu", "Redo"), [this] { fileUndo(true); });
  choose(guiText("EvidenceView", "Attach as reference"),
         [this] { fileSelection(); });
  choose(guiText("EditorWorkspace", "Copy relative path"),
         [this] { copyText(Buffers[BufferPath].Document.relativePath()); });
  choose(guiText("SourceBar", "Copy file location"), [this] {
    auto line =
        std::count(FileText.begin(), FileText.begin() + FileCursor, '\n') + 1;
    copyText(BufferPath + ":" + QString::number(line));
  });
  choose(guiText("ShortcutGuide", "Duplicate line"),
         [this] { changeLine(0, true); });
  choose(guiText("CodeEditor", "Insert line above"),
         [this] { changeLine(-1, true); });
  choose(guiText("CodeEditor", "Insert line below"),
         [this] { changeLine(1, true); });
  choose(guiText("CodeEditor", "Delete line"),
         [this] { changeLine(0, false); });
  choose("↑  " + guiText("ShortcutGuide", "Move line"),
         [this] { changeLine(-1, false); });
  choose("↓  " + guiText("ShortcutGuide", "Move line"),
         [this] { changeLine(1, false); });
  if (!PreviousFiles.empty())
    choose(guiText("EditorWorkspace", "Previous location"),
           [this] { fileHistory(false); });
  if (!NextFiles.empty())
    choose(guiText("EditorWorkspace", "Next location"),
           [this] { fileHistory(true); });
  if (!Buffers[BufferPath].Document.newFile())
    choose(guiText("EditorWorkspace", "Reload from disk"),
           [this] { reloadBuffer(); });
  choose(guiText("CodeEditor", "Close"), [this] { closeBuffer(); });
  fileGitActions();
  choose(guiText("EditorWorkspace", "Source control"), [this] { git(); });
  choose(guiText("EditorWorkspace", "Back to conversation"),
         [this] { chat(); });
}

bool WorkspaceScreen::handleFile(Event event) {
  if (event == Event::CtrlS || event == Event::F5)
    saveBuffer();
  else if (event == Event::CtrlT)
    fileTabs();
  else if (event == Event::CtrlP) {
    files();
    Back = [this] { openBuffer(BufferPath); };
  } else if (event == Event::CtrlN) {
    editFile({}, true);
    Back = [this] { openBuffer(BufferPath); };
  } else if (event == Event::CtrlW)
    closeBuffer();
  else if (event == Event::AltZ)
    Buffers[BufferPath].Wrap = !Buffers[BufferPath].Wrap;
  else if (event == Event::CtrlO || event == Event::F1)
    fileActions();
  else if (event == Event::CtrlF)
    fileFind();
  else if (event == Event::CtrlR)
    fileFind(true);
  else if (event == Event::CtrlG || event == Event::CtrlL)
    fileLine();
  else if (event == Event::F3)
    fileMatch(1, false, false);
  else if ((event == Event::F7 || event == Event::F8) && reviewingFile())
    previewFileChange(event == Event::F8);
  else if (event == Event::F4)
    fileMatch(-1, false, false);
  else if (event == Event::CtrlZ)
    fileUndo(false);
  else if (event == Event::CtrlY)
    fileUndo(true);
  else if (event == Event::PageUp || event == Event::PageDown) {
    for (int i = 0; i < PageRows; ++i)
      FileInput->OnEvent(event == Event::PageUp ? Event::ArrowUp
                                                : Event::ArrowDown);
  } else {
    const bool edit = event.is_character() || event == Event::Backspace ||
                      event == Event::Delete || event == Event::Return ||
                      event == Event::Tab || event == Event::BackspaceAlt ||
                      event == Event::AltBackspace || event == Event::AltD ||
                      event == Event::CtrlU || event == Event::DeleteCtrl ||
                      event == Event::DeleteAlt;
    if (edit) {
      if (!Pasting)
        rememberFile();
      Feedback.clear();
    }
    if (event == Event::Tab)
      event = Event::Character("\t");
    FileInput->OnEvent(event);
  }
  return true;
}
} // namespace neverd::harness::terminal
