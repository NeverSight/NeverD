//===- TerminalProjects.cpp - Project and evidence views -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep inspection and review in the workspace, with explicit workbench
/// handoff.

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
  command("objects", guiText("ProjectSidebar", "Analysis objects"),
          [this] { objectMenu(); });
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
  choose(guiText("Main", "Project folder") + "  ·  " +
             field(project, "directory"),
         [this] {
           openDesktop(
               QUrl::fromLocalFile(field(Client.activeProject(), "directory")));
         });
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
    ask(TerminalText::tr("Enter a file path."), {},
        [this](const QString &path) {
          if (path.isEmpty())
            return false;
          Client.addObject(QFileInfo(path).absoluteFilePath());
          return true;
        });
    Back = [this] { objectMenu(); };
  });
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
    ask(guiText("Main",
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
    choose((selected == id ? "• " : "  ") + field(row, "name"), [this, id,
                                                                 title] {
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
                if (Client.evidenceBusy() || Client.reviewBusy())
                  return;
                reader(label,
                       guiText("EvidenceView", "Reading and saving evidence…"));
                PendingInspection = id;
                Client.inspectObject(id, query, mode);
                if (!Client.evidenceBusy() && !PendingInspection.isEmpty()) {
                  // A rejected request may not produce a navigation event.
                  // Leave the user on the picker so they can correct it.
                  const auto saved = Feedback;
                  inspect();
                  Feedback = saved;
                }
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

void WorkspaceScreen::evidenceOptions() {
  const auto record = Client.evidence();
  const auto id = field(record, "id");
  const auto offset = record.value("offset").toLongLong();
  if (id.isEmpty() || id != EvidenceId)
    return;
  picker(guiText("Main", "Function evidence") + "  ·  " + id);
  Back = [this, id, offset, top = ReaderTop] {
    readEvidence(id, offset);
    if (EvidenceId == id)
      ReaderTop = top;
  };
  choose(guiText("EvidenceView", "Attach as reference"), [this, id] {
    Client.attachEvidence(id, isSide());
    chat();
  });
  if (record.value("hasWorkbenchLocation").toBool()) {
    auto open = [this, id](int choice) {
      Client.openEvidenceInGui(id, choice);
      const auto options =
          Client.evidence().value("workbenches").toStringList();
      if (options.isEmpty() || choice >= 0) {
        chat();
        return;
      }
      picker(guiText("EvidenceView",
                     "Choose the workbench project for this build. The saved "
                     "evidence stays in its original project."));
      for (int i = 0; i < options.size(); ++i)
        choose(options.at(i), [this, id, i] {
          Client.openEvidenceInGui(id, i);
          chat();
        });
      Back = [this, id] { readEvidence(id); };
    };
    choose(guiText("EvidenceView", "Open in the NeverD workbench"),
           [open] { open(-1); });
    choose(guiText("EvidenceView", "Propose rename"), [this, id] {
      ask(guiText("EvidenceView", "New function name"), {},
          [this, id](const QString &name) {
            if (name.isEmpty())
              return false;
            Client.proposeRename(id, name);
            review();
            return false;
          });
    });
  }
  choose(guiText("Main", "Function evidence"), [this] { inspect(); });
  choose(guiText("Main", "Change review"), [this] { review(); });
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
