//===- TerminalFiles.cpp - Project text editor ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Manual edits use the same project boundary and disk conflict checks as the
/// GUI.

#include "Config.h"
#include "TerminalEditor.h"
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

qsizetype filePosition(const QString &text, int line, int column) {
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
  return pos;
}

int fileOffset(const QString &text, int line, int column) {
  const auto pos = filePosition(text, line, column);
  return pos < 0
             ? -1
             : static_cast<int>(QStringView(text).first(pos).toUtf8().size());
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
// Match the desktop file picker: colons are legal file-name characters on
// Unix. Prefer the longest literal path over a location suffix.
template <typename Exists>
std::pair<QString, QString> splitLocation(const QString &name, Exists exists) {
  static const QRegularExpression suffix(R"(:(\d+(?:[-:]\d+)?)$)");
  const auto match = suffix.match(name);
  if (!match.hasMatch() || exists(name))
    return {name, {}};
  auto separator = match.capturedStart();
  if (match.capturedView(1).contains(':')) {
    const auto last = name.lastIndexOf(':');
    if (exists(name.left(last)))
      separator = last;
  }
  return {name.left(separator), name.mid(separator + 1)};
}

// Return UTF-16 offsets for the selected lines, or one Unicode character
// for a line:column jump. Convert to UTF-8 only at the terminal boundary.
std::optional<std::pair<qsizetype, qsizetype>>
locationBounds(const QString &text, const QString &location) {
  if (!location.contains(':'))
    return selectionBounds(text, location);
  const int line = location.section(':', 0, 0).toInt();
  const int column = location.section(':', 1, 1).toInt();
  const auto pos = filePosition(text, line, column);
  if (pos < 0)
    return {};
  auto end = pos;
  if (pos < text.size() && text[pos] != '\n')
    end += text[pos].isHighSurrogate() ? 2 : 1;
  return std::pair{pos, end};
}
} // namespace

std::pair<QString, QString> WorkspaceScreen::fileQuery() const {
  if (!ListedFiles)
    return {Filter, {}};
  auto name = QDir::fromNativeSeparators(Filter.trimmed());
  if (QDir::isAbsolutePath(name) && !isRemotePath(name))
    name = QDir(rootPath(Client)).relativeFilePath(name);
  return splitLocation(name, [this](const QString &path) {
    return ListedFiles->contains(path);
  });
}

void WorkspaceScreen::files(QString query, bool edit, int selected) {
  Client.refreshFiles();
  picker(guiText("Main", "Project files"));
  ListedFiles.emplace();
  const auto root = rootPath(Client);
  if (edit)
    Back = [this] { openBuffer(BufferPath); };

  // Do not invoke Git on opening a picker. Use the last status snapshot
  // only after the user explicitly trusted this same project.
  struct Status {
    QString Mark = "··";
    bool Working = false, Staged = false;
  };
  QHash<QString, Status> changes;
  if (!GitRoot.isEmpty() && !Git.busy() && GitRoot == Git.directory() &&
      QFileInfo(root).canonicalFilePath() == GitRoot) {
    for (const bool staged : {true, false}) {
      const auto rows = staged ? Git.staged() : Git.changes();
      for (const auto &entry : rows) {
        const auto row = entry.toMap();
        if (!row.value("available").toBool())
          continue;
        auto &status = changes[field(row, "path")];
        (staged ? status.Staged : status.Working) = true;
        status.Mark.replace(staged ? 0 : 1, 1, field(row, "status"));
      }
    }
  }

  auto resume = [this, edit] {
    return [this, edit, query = Filter, index = Selected] {
      files(query, edit, index);
    };
  };
  auto add = [&](const QString &path, const QString &label) {
    const auto relative = QDir(root).relativeFilePath(path);
    if (ListedFiles->contains(relative))
      return;
    ListedFiles->insert(relative, Choices.size());
    choose(label, [this, edit, path, resume] {
      const auto location = fileQuery().second;
      if (edit)
        openLocation(path, false, location);
      else
        filePage(path, location, resume());
    });
    auto &choice = Choices.back();
    choice.Aliases = choice.Summary = relative;
    const auto status = changes.value(relative);
    if (status.Working || status.Staged)
      choice.Trailing = status.Mark;
    choice.Details = [this, path, relative, status, resume] {
      const auto location = fileQuery().second;
      const auto back = resume();
      picker(location.isEmpty() ? relative : relative + ":" + location);
      Back = back;
      choose(guiText("EditorWorkspace", "Edit file"), [this, path, location] {
        openLocation(path, false, location.section('-', 0, 0));
      });
      for (const bool staged : {false, true}) {
        if (!(staged ? status.Staged : status.Working))
          continue;
        choose(staged ? guiText("GitPanel", "Staged")
                      : guiText("GitPanel", "Changes"),
               [this, relative, staged] {
                 Git.showDiff(relative, staged);
                 gitWait([this] { gitDiff(); });
               });
      }
      choose(guiText("EditorWorkspace", "Copy relative path"),
             [this, relative, back] { copyText(relative, back); });
    };
  };
  for (const auto &entry : Client.files()) {
    const auto item = entry.toMap();
    const auto path = field(item, "path");
    const auto depth = std::clamp(item.value("depth").toInt(), 0, 12);
    const auto indent = QString(depth * 2, ' ');
    const auto name = field(item, "name");
    if (!item.value("directory").toBool()) {
      add(path, indent + "   " + name);
      continue;
    }
    const auto prefix = item.value("expanded").toBool() ? "▾  " : "▸  ";
    choose(indent + prefix + name, [this, path, resume] {
      auto back = resume();
      Client.toggleDirectory(path);
      back();
    });
    Choices.back().Aliases = QDir(root).relativeFilePath(path);
  }
  if (edit)
    for (auto it = Buffers.cbegin(); it != Buffers.cend(); ++it)
      if (it->Document.root() == root)
        add(it.key(), "   " + QFileInfo(it.key()).fileName());
  choose(guiText("EditorWorkspace", "Open file"),
         [this] { editFile({}, false); });
  choose(guiText("EditorWorkspace", "New file"),
         [this] { editFile({}, true); });
  choose(guiText("EditorWorkspace", "Code editor"), [this] { fileTabs(); });
  choose(guiText("ReviewView", "Refresh"),
         [this, edit] { files(Filter, edit, Selected); });
  Filter = std::move(query);
  Selected = selected;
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

void WorkspaceScreen::filePage(const QString &path, const QString &location,
                               Action back, QString mode, int top) {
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
  auto preview = Client.previewText();
  preview.replace("\r\n", "\n");
  const auto bounds = locationBounds(preview, location);
  if (!location.isEmpty() && !bounds) {
    Feedback = guiText("CodeEditor", "No such line or column");
    return;
  }
  const auto title = location.isEmpty() ? relative : relative + ":" + location;
  const auto detected = syntax::detect(relative, preview);
  const auto language = mode.isEmpty() ? detected : mode;
  const auto changeMode = guiText("Conversation", "Select language mode: %1")
                              .arg(codeModeName(language));
  // Column jumps highlight a character. Quote the containing source line
  // so the reference has useful context without attaching the entire file.
  const auto excerpt =
      location.contains(':')
          ? selectionBounds(preview, location.section(':', 0, 0))
          : bounds;
  auto attach = [this, preview, excerpt, title] {
    if (excerpt)
      Client.attachSelection(
          preview.sliced(excerpt->first, excerpt->second - excerpt->first),
          title, isSide());
    else
      Client.attachPreview(isSide());
    chat();
  };
  auto edit = [this, path, location] {
    openLocation(path, false, location.section('-', 0, 0));
  };
  auto go = [this, path, location, back, mode] {
    const auto top = ReaderTop;
    ask(guiText("SourceBar",
                "Line, line:column or range, e.g. 12, 12:4 or 12-18"),
        {}, [this, path, back, mode](const QString &input) {
          filePage(path, input, back, mode);
          return false;
        });
    Back = [this, path, location, back, mode, top] {
      filePage(path, location, back, mode, top);
    };
  };
  details(title, preview, guiText("Main", "Project files"),
          [this, path, title, relative, location, back, mode, detected, preview,
           changeMode, attach, edit, go] {
            const auto top = ReaderTop;
            const auto here = previewLocation();
            auto reopen = [this, path, location, back, top,
                           left = Preview->Left](QString language) {
              filePage(path, location, back, language, top);
              if (Preview)
                Preview->Left = left;
            };
            picker(title);
            Back = [reopen, mode] { reopen(mode); };
            choose(guiText("EvidenceView", "Attach as reference") + "   ·   " +
                       title,
                   attach);
            choose(guiText("EditorWorkspace", "Edit file"), edit);
            choose(guiText("SourceBar", "Go to line"), go);
            choose(guiText("SourceBar", "Copy file location"),
                   [this, here, reopen, mode] {
                     copyText(here, [reopen, mode] { reopen(mode); });
                   });
            if (!preview.isEmpty())
              choose(guiText("MarkdownView", "Copy original text"),
                     [this, preview, reopen, mode] {
                       copyText(preview, [reopen, mode] { reopen(mode); });
                     });
            choose("Alt-Z  " + guiText("SourceBar", "Word wrap") +
                       (WrapPreview ? "  [✓]" : "  [ ]"),
                   [this, reopen, mode] {
                     reopen(mode);
                     if (Preview)
                       togglePreviewWrap();
                   });
            choose(changeMode, [this, detected, mode, reopen] {
              codeModes(detected, mode, reopen,
                        [reopen, mode] { reopen(mode); });
            });
            choose(guiText("EditorWorkspace", "Copy relative path"),
                   [this, relative, reopen, mode] {
                     copyText(relative, [reopen, mode] { reopen(mode); });
                   });
            choose(guiText("Main", "Project files"), back);
          });
  ReaderKeys.push_back({Event::a, TerminalText::tr("A Attach"), attach});
  ReaderKeys.push_back(
      {Event::CtrlG, "Ctrl-G " + guiText("SourceBar", "Go to line"), go});
  ReaderKeys.push_back({Event::CtrlO,
                        "Ctrl-O " + guiText("EditorWorkspace", "Edit file"),
                        edit});
  Preview = PreviewPane{
      relative, location,
      static_cast<int>(QString::number(preview.count('\n') + 1).size())};
  ReaderLanguage = language;
  if (!preview.isEmpty())
    Passage = PassageSource{relative, [this, path, location, back, mode] {
                              filePage(path, location, back, mode);
                            }};
  if (bounds) {
    const auto [start, end] = *bounds;
    // appendLines expands tabs for display. Keep the actual excerpt
    // intact when attaching it to a draft.
    const auto first = plain(preview.left(start), true).toUtf8().size();
    const auto size =
        plain(preview.sliced(start, end - start), true).toUtf8().size();
    ReaderSelection.emplace(first, first + size);
    if (top < 0) {
      ReaderAnchor = first;
      Preview->Reveal = first;
    }
  }
  ReaderTop = std::max(0, top);
  Back = std::move(back);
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
                                   QString location) {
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
  if (!create && location.isEmpty())
    std::tie(name, location) =
        splitLocation(name, [&](const QString &candidate) {
          const auto path = QDir(root).absoluteFilePath(candidate);
          return Buffers.contains(path) || QFileInfo::exists(path);
        });
  const auto path = QDir::cleanPath(QDir(root).absoluteFilePath(name));
  const bool opened = Buffers.contains(path);
  if (!opened || create) {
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
  if (!location.isEmpty()) {
    const auto text = QString::fromStdString(file.Text);
    const auto bounds = locationBounds(text, location);
    if (!bounds) {
      if (!opened)
        Buffers.remove(path);
      Feedback = guiText("CodeEditor", "No such line or column");
      return;
    }
    cursor = static_cast<int>(
        QStringView(text).first(bounds->first).toUtf8().size());
  }
  selectFile(path, cursor);
  if (Current == Page::File && location.contains('-'))
    fileSelection(location);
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
  const auto relative = Buffers[BufferPath].Document.relativePath();
  auto resume = [this, path = BufferPath] { openBuffer(path); };
  choose(guiText("EditorWorkspace", "Copy relative path"),
         [this, relative, resume] { copyText(relative, resume); });
  choose(guiText("SourceBar", "Copy file location"), [this, relative, resume] {
    const auto at = editorPosition(FileText, FileCursor);
    copyText(relative + ":" + QString::number(at.Line) + ":" +
                 QString::number(at.Column),
             resume);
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
  else if (event == Event::CtrlP)
    files({}, true);
  else if (event == Event::CtrlN) {
    editFile({}, true);
    Back = [this] { openBuffer(BufferPath); };
  } else if (event == Event::CtrlW)
    closeBuffer();
  else if (event == Event::AltZ)
    Buffers[BufferPath].Wrap = !Buffers[BufferPath].Wrap;
  else if (event == Event::CtrlO)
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
