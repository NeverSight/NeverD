//===- TerminalProjects.cpp - Project and evidence views -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep inspection and review in the workspace, with explicit workbench
/// handoff.

#include "TerminalDocument.h"
#include "TerminalScreen.h"

#include <QDir>
#include <QFileInfo>
#include <QUrl>
#include <algorithm>

namespace neverd::harness::terminal {
namespace {
QString changeTitle(const QVariantMap &row) {
  const QMap<QString, QString> kinds{
      {"rename", guiText("ReviewView", "Rename")},
      {"comment", guiText("ReviewView", "Comment")},
      {"function_type", guiText("ReviewView", "Function type")},
      {"types", guiText("ReviewView", "Type declarations")}};
  const QMap<QString, QString> state{
      {"pending", guiText("ReviewView", "Pending review")},
      {"applied", guiText("ReviewView", "Applied")},
      {"undone", guiText("ReviewView", "Undone")},
      {"dismissed", guiText("ReviewView", "Dismissed")},
      {"conflict", guiText("ReviewView", "Current value changed")},
      {"failed", guiText("ReviewView", "Failed")},
      {"uncertain", guiText("ReviewView", "Write result unconfirmed")},
      {"applied_unverified",
       guiText("ReviewView", "Saved; receipt not confirmed")},
      {"no_change", guiText("ReviewView", "No new changes")}};
  auto status = field(row, "status"), kind = field(row, "kind");
  return QStringList{
      kinds.value(kind, kind), field(row, "objectName"),
      row.value("address", guiText("ReviewView", "Local types")).toString(),
      state.value(status, status)}
      .join("  ·  ");
}
} // namespace
void WorkspaceScreen::projectCommands() {
  command("git", guiText("EditorWorkspace", "Source control"),
          [this] { git(); });
  command("project", guiText("ProjectSidebar", "Project menu"),
          [this] { projectMenu(); });
  command(
      "files", guiText("Main", "Project files"), [this] { files(Argument); },
      "tree preview");
  command(
      "objects", guiText("ProjectSidebar", "Analysis objects"),
      [this] { objectMenu(); }, TerminalText::tr("Add multiple files…"));
  command("inspect", guiText("Main", "Function evidence"),
          [this] { inspect(); });
  command("review", guiText("Main", "Change review"), [this] { review(); });
  command("open", guiText("EditorWorkspace", "Open file"),
          [this] { editFile(Argument, false); });
  command("create", guiText("EditorWorkspace", "New file"),
          [this] { editFile(Argument, true); });
  command(
      "tabs", guiText("EditorWorkspace", "Code editor"), [this] { fileTabs(); },
      "buffers");
}

void WorkspaceScreen::projectMenu() {
  const auto project = Client.activeProject();
  picker(guiText("ProjectSidebar", "Project menu") + "  ·  " +
         field(project, "name"));
  choose(guiText("Main", "Project files"), [this] { files(); });
  choose(guiText("EditorWorkspace", "Source control"), [this] { git(); });
  choose(guiText("ProjectSidebar", "Analysis objects"),
         [this] { objectMenu(); });
  const auto directory = field(project, "directory");
  const auto folder = guiText("Main", "Project folder");
  choose(folder + "  ·  " + directory,
         [this, directory] { openDesktop(QUrl::fromLocalFile(directory)); });
  choose(guiText("ChatTranscript", "Copy") + "  ·  " + folder,
         [this, directory] { copyText(directory, [this] { projectMenu(); }); });
  choose(guiText("ProjectSidebar", "Conversations"), [this] { sessions(); });
  choose(guiText("Main", "Change review"), [this] { review(); });
  choose(guiText("Main", "Remove project…"), [this] {
    picker(guiText("Main", "Remove project…"));
    Back = [this] { projectMenu(); };
    for (const auto &entry : Client.projects()) {
      const auto data = entry.toMap();
      const auto name = field(data, "name"), path = field(data, "directory");
      choose(name + "  ·  " + path, [this, name, path] {
        auto remove = [this, name, path](bool records) {
          auto message = path;
          if (records)
            message += "\n\n" +
                       guiText("Main", "Also delete the Harness's records of "
                                       "this project (the .nd-harness folder)");
          confirm(records ? guiText("Main", "Remove and delete")
                          : guiText("Main", "Remove %1?").arg(name),
                  message, [this, path, records] {
                    if (Client.removeProject(path, records))
                      chat();
                  });
        };
        picker(guiText("Main", "Remove %1?").arg(name));
        choose(guiText("Main", "Remove project"), [remove] { remove(false); });
        choose(guiText("Main", "Also delete the Harness's records of this "
                               "project (the .nd-harness folder)"),
               [remove] { remove(true); });
      });
    }
  });
}

QStringList WorkspaceScreen::objectPaths() const {
  QStringList paths;
  for (const auto &entry : Client.activeProject().value("objects").toList()) {
    const auto path = field(entry.toMap(), "path");
    if (!path.isEmpty())
      paths << path;
  }
  return paths;
}

void WorkspaceScreen::objectMenu() {
  picker(guiText("ProjectSidebar", "Analysis objects"));
  for (const auto &entry : Client.activeProject().value("objects").toList()) {
    const auto row = entry.toMap();
    choose(field(row, "name") + "  ·  " + field(row, "path"),
           [this, row] { objectOperations(row); });
  }
  choose(guiText("Main", "Add analysis object…"), [this] {
    askPath(PathKind::File, TerminalText::tr("Enter a file path."), {},
            [this](const QString &path) {
              if (path.isEmpty())
                return false;
              Client.addObject(QFileInfo(path).absoluteFilePath());
              return true;
            });
    Back = [this] { objectMenu(); };
  });
  choose(TerminalText::tr("Add multiple files…"),
         [this] { addObjectPaths(Client.activeId()); });
}

void WorkspaceScreen::addObjectPaths(const QString &project,
                                     const QString &initial) {
  edit(TerminalText::tr("One absolute file path per line"), initial,
       [this, project](const QString &text) {
         QList<QUrl> urls;
         for (const auto &line : text.split('\n')) {
           auto path = line.trimmed();
           if (path.isEmpty())
             continue;
           // Accept quoted paths copied by a file manager. Never interpret
           // a pasted shell command or split a path at spaces.
           if (path.size() >= 2 &&
               (path.front() == '"' || path.front() == '\'') &&
               path.back() == path.front())
             path = path.sliced(1, path.size() - 2);
           urls.append(
               path.startsWith("file:", Qt::CaseInsensitive)
                   ? QUrl(path, QUrl::StrictMode)
                   : QUrl::fromLocalFile(QDir::fromNativeSeparators(path)));
         }
         if (!Directory.canDropFiles(urls)) {
           Feedback = guiText("PathDialog", "Check the path and file type.");
           return false;
         }
         QStringList paths;
         for (const auto &url : urls) {
           const auto path = url.toLocalFile();
           if (path != plain(path)) {
             Feedback = guiText("PathDialog", "Check the path and file type.");
             return false;
           }
           paths << path;
         }
         paths.removeDuplicates();
         if (project.isEmpty() || project != Client.activeId())
           return false;
         QStringList summary{guiText("PromptSettings", "Project") + "  ·  " +
                                 field(Client.activeProject(), "name"),
                             guiText("SidePanel", "Files") + "  ·  " +
                                 QString::number(paths.size()),
                             {}};
         for (qsizetype i = 0; i < paths.size(); ++i)
           summary << QString::number(i + 1) + ".  " + paths[i];
         confirm(
             TerminalText::tr("Add multiple files…"), summary.join('\n'),
             [this, project, paths] {
               if (project == Client.activeId()) {
                 for (const auto &path : paths)
                   Client.addObject(path);
               }
               chat();
             },
             [this, project, text] { addObjectPaths(project, text); });
         return false;
       });
  Back = [this] { objectMenu(); };
}

void WorkspaceScreen::objectOperations(QVariantMap row) {
  const auto id = field(row, "id");
  picker(field(row, "name"));
  Back = [this] { objectMenu(); };
  choose(guiText("ContextPicker", "Add object or function reference"), [this,
                                                                        id] {
    ask(guiText("ContextPicker",
                "Function name or address (leave empty for the whole object)"),
        {}, [this, id](const QString &query) {
          Client.attachObjectReference(id, query, isSide());
          return true;
        });
  });
  choose(guiText("Main", "Function evidence"), [this, id] {
    Client.selectObject(id);
    inspect();
  });
  choose(guiText("Main", "View object memory"), [this, id] {
    Client.selectObject(id);
    Client.refreshMemory();
    memoryEntries(id, Client.memory(), false);
  });
  choose(guiText("Main", "Open in the NeverD workbench"), [this, id] {
    Client.openInGui(id);
    chat();
  });
  choose(guiText("Main", "Relocate file…"), [this, id] {
    askPath(
        PathKind::File,
        guiText("Main",
                "Select the analysis object's file · SHA-256 will be verified"),
        {}, [this, id](const QString &path) {
          if (path.isEmpty())
            return false;
          Client.relocateObject(
              ProjectId, id,
              QUrl::fromLocalFile(QFileInfo(path).absoluteFilePath())
                  .toString());
          return true;
        });
  });
  choose(guiText("Main", "ARM/Thumb function modes…"), [this, id] {
    Client.readFunctionModes(ProjectId, id);
    showModes();
  });
}

void WorkspaceScreen::showModes() {
  auto modes = Client.functionModes();
  auto title = guiText("FunctionModesEditor", "Function modes") + "  ·  " +
               field(modes, "name");
  auto id = field(modes, "objectId"), state = field(modes, "state");
  if (field(modes, "projectId") != ProjectId || id.isEmpty()) {
    chat();
    return;
  }
  if (state == "reading" || state == "saving") {
    reader(title, state == "reading"
                      ? guiText("FunctionModesEditor",
                                "Reading how NeverD loads the object…")
                      : guiText("FunctionModesEditor", "Saving…"));
    PendingModes = id;
    return;
  }
  if (!modes.contains("text")) {
    reader(title, field(modes, "error"));
    return;
  }
  auto description = field(modes, "error");
  for (const auto &entry : modes.value("decoded").toList()) {
    const auto row = entry.toMap();
    description += "\n" + field(row, "address") + "  " + field(row, "mode") +
                   "  " + field(row, "code") + field(row, "issue");
  }
  details(title, description + "\n\n" + field(modes, "text"),
          guiText("Main", "ARM/Thumb function modes…"),
          [this, id, modes, title] {
            edit(title, field(modes, "text"),
                 [this, id, title](const QString &text) {
                   confirm(
                       title, text,
                       [this, id, text] {
                         Client.applyFunctionModes(ProjectId, id, text);
                         showModes();
                       },
                       [this] { showModes(); });
                   return false;
                 });
            Back = [this] { showModes(); };
          });
}

void WorkspaceScreen::inspectQuery(const QString &id, const QString &query,
                                   const QString &mode, const QString &label,
                                   const DocumentOrigin &parent) {
  if (Client.evidenceBusy() || Client.reviewBusy())
    return;
  reader(label, guiText("EvidenceView", "Reading and saving evidence…"));
  PendingInspection = id;
  PendingParent = parent;
  const auto previous = field(Client.evidence(), "id");
  Client.inspectObject(id, query, mode);
  if (Client.evidenceBusy() || PendingInspection.isEmpty())
    return;
  // A fast reader can finish in the same pipe read as the request reply.
  // The cache already has its new record, but evidenceOpened is queued.
  // Reopening the picker here would dismiss that navigation event.
  const auto result = Client.evidence();
  if (field(result, "objectId") == id && field(result, "id") != previous)
    return;
  // A rejected request may not produce a navigation event.
  const auto saved = Feedback;
  inspect();
  Feedback = saved;
}

void WorkspaceScreen::inspect() {
  const auto title = guiText("Main", "Function evidence");
  picker(title);
  if (Client.evidenceBusy()) {
    Feedback = guiText("EvidenceView", "Reading and saving evidence…");
    return;
  }
  const auto selected = field(Client.selectedObject(), "id");
  for (const auto &entry : Client.activeProject().value("objects").toList()) {
    const auto row = entry.toMap();
    const auto id = field(row, "id");
    const DocumentTarget document{id, field(row, "scriptLanguage")};
    const auto name = (selected == id ? "• " : "  ") + field(row, "name");
    if (document.supported()) {
      choose(name + "  ·  " + document.Language,
             [this, document] { documentMenu(document); });
      continue;
    }
    choose(name, [this, id, title] {
      ask(guiText("EvidenceView", "Function name or address, e.g. 0x140001000"),
          {}, [this, id, title](const QString &query) {
            if (query.isEmpty())
              return false;
            picker(title + "  ·  " + query);
            const QList<QPair<QString, QString>> views{
                {"c", guiText("EvidenceView", "Pseudocode")},
                {"disasm", guiText("EvidenceView", "Disassembly")},
                {"xrefs", guiText("EvidenceView", "Cross references")},
                {"cfg", guiText("EvidenceView", "Control flow")}};
            for (const auto &[mode, label] : views)
              choose(label, [this, id, query, mode, label] {
                inspectQuery(id, query, mode, label);
              });
            Back = [this] { inspect(); };
            return false;
          });
      Back = [this] { inspect(); };
    });
  }
  if (Choices.empty()) {
    Feedback = guiText("ProjectSidebar", "No analysis objects yet");
    choose(guiText("Main", "Add analysis object…"), [this] { objectMenu(); });
  }
}

void WorkspaceScreen::review() {
  picker(guiText("Main", "Change review"));
  PendingReview = true;
  for (const auto &entry : Client.changes()) {
    const auto row = entry.toMap();
    choose(changeTitle(row), [this, row] { showReview(row); });
  }
  if (Client.reviewBusy())
    Feedback = guiText("ReviewView", "Verifying and saving NeverD changes…");
  if (Choices.empty() && !Client.reviewBusy())
    Feedback = guiText("ReviewView",
                       "No change proposals yet.\nDuring analysis, you can ask "
                       "for renames, comments or refined types.");
  choose(guiText("ReviewView", "Refresh"), [this] {
    Client.refreshResearch();
    review();
  });
}

void WorkspaceScreen::showReview(QVariantMap row) {
  QStringList lines{
      field(row, "rationale"),     guiText("ReviewView", "Before"),
      field(row, "beforeDisplay"), guiText("ReviewView", "After"),
      field(row, "after"),         field(row, "error")};
  lines.removeAll({});
  const auto text = lines.join("\n\n");
  const auto title = changeTitle(row);
  details(
      title, text, guiText("Main", "Change review"), [this, row, title, text] {
        const auto id = field(row, "id");
        picker(title);
        Back = [this, row] { showReview(row); };
        for (const auto &key : row.value("evidenceIds").toStringList())
          choose(guiText("ReviewView", "View evidence · %1").arg(key),
                 [this, key] { readEvidence(key); });
        for (bool undo : {false, true}) {
          if (!row.value(undo ? "canUndo" : "canApply").toBool())
            continue;
          const auto label = undo ? guiText("ReviewView", "Undo this change")
                                  : guiText("ReviewView", "Apply change");
          choose(label, [this, id, text, label, undo] {
            confirm(
                label, text,
                [this, id, undo] {
                  if (!Client.reviewBusy() && Client.applyChange(id, undo))
                    review();
                },
                [this] { review(); });
          });
        }
        if (row.value("canDismiss").toBool())
          choose(guiText("ReviewView", "Dismiss"), [this, id, title] {
            confirm(
                guiText("ReviewView", "Dismiss"), title,
                [this, id] {
                  Client.dismissChange(id);
                  review();
                },
                [this] { review(); });
          });
        const auto live = field(row, "liveAction");
        if (!live.isEmpty())
          choose(live == "receipt" ? guiText("ReviewView", "Check receipt")
                 : live == "undo"
                     ? guiText("ReviewView", "Undo in workbench")
                     : guiText("ReviewView", "Review in workbench"),
                 [this, id] {
                   if (Client.reviewInGui(id))
                     chat();
                 });
        choose(guiText("ReviewView", "Refresh"), [this] {
          Client.refreshResearch();
          review();
        });
      });
  Back = [this] { review(); };
}
} // namespace neverd::harness::terminal
