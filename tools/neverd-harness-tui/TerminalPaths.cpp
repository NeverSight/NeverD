//===- TerminalPaths.cpp - Local file and folder picker -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reuse the desktop's asynchronous directory model. A selection fills the
/// original field, leaving its validation and confirmation to the caller.

#include "TerminalScreen.h"
#include "platform/AppPaths.h"

#include <QDir>
#include <QFileInfo>
#include <utility>

namespace neverd::harness::terminal {

void WorkspaceScreen::askPath(PathKind kind, QString title, QString initial,
                              std::function<bool(QString)> action,
                              QString base) {
  ask(std::move(title), std::move(initial), std::move(action));
  FieldPath = kind;
  FieldBase = std::move(base);
}

void WorkspaceScreen::browsePath() {
  const auto initial = QString::fromStdString(FieldValue);
  auto path = QDir::fromNativeSeparators(initial);
  if (path == "~" || path.startsWith("~/"))
    path = QDir::homePath() + path.mid(1);
  if (isRemotePath(path) || path != plain(path, false)) {
    Feedback = guiText("PathDialog", "Check the path and file type.");
    return;
  }

  QString folder;
  SaveName.clear();
  auto base = FieldBase.isEmpty() ? field(Client.activeProject(), "directory")
                                  : FieldBase;
  if (base.isEmpty() || isRemotePath(base) || !QDir(base).exists())
    base = QDir::currentPath();
  if (path.isEmpty()) {
    folder = base;
  } else {
    // Relative Markdown exports are resolved against the named project.
    const QFileInfo file(
        FieldPath == PathKind::Save ? QDir(base).absoluteFilePath(path) : path);
    folder = file.isDir() ? file.absoluteFilePath() : file.absolutePath();
    if (FieldPath == PathKind::Save && !file.isDir())
      SaveName = file.fileName();
  }
  BrowseKind = FieldPath;
  RestorePath = [this, initial, title = Title, cursor = FieldCursor,
                 apply = AcceptField, back = Back,
                 base = FieldBase](QString selection) {
    askPath(BrowseKind, title, selection.isEmpty() ? initial : selection, apply,
            base);
    if (selection.isEmpty())
      FieldCursor = cursor;
    Back = back;
  };
  enterDirectory(folder);
}

void WorkspaceScreen::finishPath(const QString &path) {
  if (path != plain(path, false) || path != path.trimmed() ||
      isRemotePath(path)) {
    Feedback = guiText("PathDialog", "Check the path and file type.");
    return;
  }
  if (auto restore = std::exchange(RestorePath, {})) {
    Feedback.clear();
    restore(QDir::toNativeSeparators(path));
  }
}

void WorkspaceScreen::enterDirectory(const QString &folder) {
  if (isRemotePath(folder) || folder != plain(folder, false) ||
      !Directory.enter(folder, BrowseKind != PathKind::File, Hidden)) {
    if (Current == Page::Field && FieldPath != PathKind::None)
      finishPath();
    else
      showDirectory();
    Feedback = guiText("PathDialog", "Cannot read this folder.");
    return;
  }
  Feedback.clear();
  Filter.clear();
  showDirectory();
}

void WorkspaceScreen::showDirectory() {
  // Keep any filter typed while the listing was in flight. The model
  // discards results for older requests and resetActions disarms the callback.
  const auto query = Browsing ? Filter : QString{};
  const auto location = Directory.location();
  picker(Directory.loading()
             ? guiText("PathDialog", "Loading…") + "  " + location
             : location);
  Browsing = true;
  Back = [this] { finishPath(); };
  Filter = query;
  if (Directory.loading())
    return;

  const QDir current(location);
  if (BrowseKind != PathKind::File)
    choose(guiText("PathDialog", "Select folder") + "   ·   " +
               current.dirName(),
           [this, current] {
             auto path = current.absolutePath();
             if (BrowseKind == PathKind::Save) {
               if (!path.endsWith('/'))
                 path += '/';
               path += SaveName;
             }
             finishPath(path);
           });
  if (!current.isRoot())
    choose("..   " + guiText("PathDialog", "Parent folder"),
           [this] { enterDirectory(".."); });
  const auto sizeRole = Directory.roleNames().key("entrySize");
  for (int row = 0; row < Directory.rowCount(); ++row) {
    const auto name = Directory.nameAt(row);
    const bool folder = Directory.folderAt(row);
    const auto caption = folder ? name + "/" : name;
    choose(caption, [this, row] {
      const auto path =
          QDir(Directory.location()).absoluteFilePath(Directory.nameAt(row));
      if (Directory.folderAt(row))
        enterDirectory(path);
      else
        finishPath(path);
    });
    Choices.back().FullTitle = caption;
    if (!folder)
      Choices.back().Trailing =
          Directory.data(Directory.index(row), sizeRole).toString();
  }
}

void WorkspaceScreen::directoryActions() {
  picker(guiText("PathDialog", "Locations"));
  Back = [this] { showDirectory(); };
  const auto location = Directory.location();
  choose(guiText("PathDialog", "Refresh"),
         [this, location] { enterDirectory(location); });
  choose(guiText("PathDialog", "Show hidden files") +
             (Hidden ? "  [✓]" : "  [ ]"),
         [this, location] {
           Hidden = !Hidden;
           enterDirectory(location);
         });
  for (const bool size : {false, true}) {
    const auto label =
        size ? guiText("PathDialog", "Size") : guiText("PathDialog", "Name");
    choose(label + (size == BySize ? (Descending ? " ↓" : " ↑") : ""),
           [this, size] {
             Descending = size == BySize && !Descending;
             BySize = size;
             Directory.order(BySize, Descending);
             showDirectory();
           });
  }
  if (BrowseKind != PathKind::File) {
    const auto title = guiText("PathDialog", "New folder");
    choose(title, [this, title, location] {
      ask(title, {}, [this, title, location](const QString &name) {
        if (name.isEmpty() || isRemotePath(name) ||
            name != plain(name, false) || name == "." || name == ".." ||
            QFileInfo(name).fileName() != name) {
          Feedback = guiText("PathDialog", "Cannot create this folder.");
          return false;
        }
        const auto path = QDir(location).absoluteFilePath(name);
        confirm(
            title, QDir::toNativeSeparators(path),
            [this, name, path, location] {
              if (Directory.location() == location &&
                  Directory.createFolder(name))
                enterDirectory(path);
              else {
                showDirectory();
                Feedback = guiText("PathDialog", "Cannot create this folder.");
              }
            },
            [this] { showDirectory(); });
        return false;
      });
      Back = [this] { showDirectory(); };
    });
  }
  for (const auto &place : Directory.places()) {
    const auto item = place.toMap();
    const auto path = field(item, "path");
    choose(field(item, "title") + "   ·   " + path,
           [this, path] { enterDirectory(path); });
  }
}

} // namespace neverd::harness::terminal
