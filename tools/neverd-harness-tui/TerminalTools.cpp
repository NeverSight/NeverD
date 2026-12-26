//===- TerminalTools.cpp - Tool Center -----------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Use typed workspace actions and the exact revision returned by each preview.

#include "TerminalScreen.h"

#include <algorithm>
#include <utility>

namespace neverd::harness::terminal {
namespace {
QString registration(const QString &state) {
  if (state == "connected")
    return guiText("ToolCenter", "Registered");
  if (state == "missing")
    return guiText("ToolCenter", "Not registered");
  if (state == "modified")
    return guiText("ToolCenter", "Customized entry · protected");
  if (state == "disabled")
    return guiText("ToolCenter", "Disabled entry · protected");
  if (state == "unmanaged")
    return guiText("ToolCenter", "Registered · not managed");
  if (state == "conflict")
    return guiText("ToolCenter", "Name conflict: neverd");
  return guiText("ToolCenter", "Cannot verify configuration");
}
} // namespace

void WorkspaceScreen::toolSignals() {
  connect(&Client, &WorkspaceClient::gatewayTested, this,
          [this](int id, const QVariantMap &report) {
            if (!id || !GatewayTest || id != ToolRequest)
              return;
            ToolRequest = 0;
            toolResult(guiText("ToolCenter", "Test connection"), report,
                       std::exchange(ToolProfile, {}));
            Screen.PostEvent(Event::Custom);
          });
  connect(&Client, &WorkspaceClient::backupEncryptionFinished, this,
          [this](int id, const QVariantMap &report) {
            if (!id || GatewayTest || id != ToolRequest)
              return;
            ToolRequest = 0;
            toolResult(guiText("ToolCenter", "Backup overview"), report);
            Screen.PostEvent(Event::Custom);
          });
}

void WorkspaceScreen::toolResult(const QString &title,
                                 const QVariantMap &report,
                                 QVariantMap profile) {
  if (field(report, "registration") == "import-preview" &&
      report.value("available").toInt() > 0 && ToolImport.size() == 2) {
    const auto paths = std::exchange(ToolImport, {});
    const auto revision = field(report, "revision");
    confirm(
        guiText("BackupKeys", "Import"), reportText(report),
        [this, paths, revision] {
          applyTool({"import-backups", paths[0], paths[1], revision});
        },
        [this] { backupMenu(); });
    return;
  }
  if (report.contains("providers") && !report.contains("error")) {
    tools();
    return;
  }
  const auto result = reportText(report, profile);
  const bool clients = !profile.isEmpty() || report.contains("scope");
  const bool backups = report.contains("registration");
  reader(title, result);
  Back = [this, clients, backups] {
    if (clients)
      clientMenu();
    else if (backups)
      backupMenu();
    else
      tools();
  };
}

void WorkspaceScreen::applyTool(const QStringList &args, QVariantMap profile) {
  // No free-form command line. Every caller supplies a Tool Center operation
  // and the client/backup identity obtained from this workspace.
  const auto report = Client.manageTools(args);
  const auto id = report.value("requestId").toInt();
  const bool test = args.constFirst() == "test";
  const auto title = test ? guiText("ToolCenter", "Test connection")
                          : guiText("ToolCenter", "Tool Center");
  if (id) {
    reader(title, test ? guiText("ToolCenter", "Testing connection…")
                       : guiText("PathDialog", "Loading…"));
    GatewayTest = test;
    ToolProfile = std::move(profile);
    ToolRequest = id;
    if (args[0] == "preview-import")
      ToolImport = args.mid(1);
    Back = [this, test] {
      if (test)
        clientMenu();
      else
        backupMenu();
    };
    return;
  }
  if (args[0] == "preview-import")
    ToolImport = args.mid(1);
  toolResult(title, report, std::move(profile));
}

void WorkspaceScreen::tools() {
  auto info = Client.manageTools({"list"});
  auto title = guiText("ToolCenter", "Tool Center");
  if (!info.contains("providers")) {
    reader(title, field(info, "error"));
    return;
  }
  picker(title);
  choose(guiText("ToolCenter", "Add MCP server…"),
         [this] { sourceMenu(false); });
  choose(guiText("ToolCenter", "Add process plugin…"),
         [this] { sourceMenu(true); });
  choose(guiText("ToolCenter", "Connect external clients…"),
         [this] { clientMenu(); });
  choose(guiText("ToolCenter", "MCP configuration"),
         [this, text = field(info, "gateway")] {
           details(guiText("ToolCenter", "MCP configuration"), text,
                   guiText("ToolCenter", "Copy configuration"),
                   [this, text] { copyText(text); });
           Back = [this] { tools(); };
         });
  choose(guiText("ToolCenter", "Backup overview"), [this] { backupMenu(); });
  for (const auto &item : info.value("providers").toList()) {
    const auto provider = item.toMap();
    const auto id = field(provider, "id");
    auto title = (provider.value("enabled").toBool() ? "●  " : "○  ") + id +
                 "   ·   " +
                 (field(provider, "type") == "mcp"
                      ? guiText("ToolCenter", "MCP server")
                      : guiText("ToolCenter", "Process plugin"));
    choose(title, [this, provider] { toolSource(provider); });
  }
  choose(guiText("ToolCenter", "Refresh"), [this] { tools(); });
  if (info.value("providers").toList().isEmpty())
    Feedback = guiText("ToolCenter", "No tool sources yet. Add a server or "
                                     "plugin, then choose who can use it.");
}

void WorkspaceScreen::toolSource(const QVariantMap &provider) {
  const auto id = field(provider, "id");
  const auto program =
      field(provider, "type") == "mcp"
          ? field(provider, "command")
          : field(provider, "manifest") + "\n" + field(provider, "catalog");
  picker(id);
  Back = [this] { tools(); };
  auto review = [this, provider, program](QString question, QStringList args) {
    confirm(
        std::move(question), program, [this, args] { applyTool(args); },
        [this, provider, filter = Filter, selected = Selected] {
          toolSource(provider);
          Filter = filter;
          Selected = selected;
        });
  };
  for (const auto &[key, label] : QList<QPair<QString, QString>>{
           {"enabled", guiText("ToolCenter", "Enabled")},
           {"agent", guiText("ToolCenter", "NeverD Harness")},
           {"external", guiText("ToolCenter", "External clients")}}) {
    const bool on = provider.value(key).toBool();
    const auto caption = (on ? "[✓] " : "[ ] ") + label;
    const auto question =
        id + "   ·   " + label + "   →   " + (on ? "[ ]" : "[✓]");
    const QStringList args =
        key == "enabled" ? QStringList{on ? "disable" : "enable", id}
                         : QStringList{on ? "revoke" : "grant", id, key};
    choose(caption, [review, question, args] { review(question, args); });
  }
  choose(guiText("ToolCenter", "Remove…"), [review, id] {
    review(guiText("ToolCenter",
                   "Remove %1 from the list? Its files will be kept.")
               .arg(id),
           {"remove", id});
  });
}

void WorkspaceScreen::sourceMenu(bool plugin) {
  auto title = plugin ? guiText("ToolCenter", "Add process plugin")
                      : guiText("ToolCenter", "Add MCP server");
  QList<Option> rows{
      {"id", guiText("ToolCenter", "Source ID")},
      {"path",
       plugin ? guiText("ToolCenter", "Plugin manifest (plugin.json)")
              : guiText("ToolCenter", "Server executable"),
       {},
       {},
       false,
       PathKind::File}};
  if (plugin)
    rows.append(Option{"catalog",
                       guiText("ToolCenter", "Tool catalog (tools.json)"),
                       {},
                       {},
                       false,
                       PathKind::File});
  else
    rows.append(
        Option{"args", guiText("ToolCenter", "Add argument"), {}, {}, true});
  options({title,
           {},
           rows,
           guiText("ToolCenter", "Add"),
           [this, title, plugin](const QVariantMap &data) {
             const auto name = field(data, "id"), path = field(data, "path");
             if (path.isEmpty()) {
               Feedback = guiText("ToolCenter", "Absolute local path");
               return;
             }
             QStringList args;
             if (plugin) {
               args = {"add-plugin", path, "--catalog", field(data, "catalog")};
               if (!name.isEmpty())
                 args << "--id" << name;
             } else {
               args = {"add-mcp", name, "--", path};
               if (!field(data, "args").isEmpty())
                 args.append(field(data, "args").split('\n'));
             }
             confirm(
                 title,
                 guiText("ToolCenter", "Adding a source does not grant access. "
                                       "Choose who can use it in the list.") +
                     "\n\n" + args.join('\n'),
                 [this, args] { applyTool(args); }, [this] { showOptions(); });
           },
           [this] { tools(); }});
  Feedback =
      plugin ? guiText("ToolCenter", "Leave empty to use the plugin ID")
             : TerminalText::tr("One argument per line. Do not enter secrets.");
}

void WorkspaceScreen::clientMenu() {
  auto report = Client.manageTools({"clients"});
  picker(guiText("ToolCenter", "Connect external clients"));
  Back = [this] { tools(); };
  for (const auto &item : report.value("clients").toList()) {
    auto row = item.toMap();
    choose(field(row, "title") + "   ·   " +
               registration(field(row, "registration")),
           [this, row] { manageClient(row); });
  }
  if (report.contains("error"))
    Feedback = field(report, "error");
  choose(guiText("ToolCenter", "Refresh"), [this] { clientMenu(); });
}

void WorkspaceScreen::manageClient(QVariantMap client) {
  const auto id = field(client, "id"), path = field(client, "path");
  const auto status = field(client, "registration"),
             name = field(client, "title");
  picker(name + "   ·   " + registration(status));
  Back = [this] { clientMenu(); };
  if (client.value("testable").toBool()) {
    auto title = guiText("ToolCenter", "Test connection");
    choose(title, [this, id, path, title, name, client] {
      auto note =
          id == "vscode"
              ? guiText("ToolCenter", "Opens a temporary VS Code window "
                                      "without your profile or extensions.")
              : guiText("ToolCenter",
                        "Discovery only. No tool was called. Project settings "
                        "and client approvals still apply.");
      confirm(
          title + "  ·  " + name, path + "\n\n" + note,
          [this, id, path, client] { applyTool({"test", id, path}, client); },
          [this] { clientMenu(); });
    });
  }
  if (status == "connected" || status == "missing") {
    auto title = (status == "connected" ? guiText("ToolCenter", "Disconnect %1")
                                        : guiText("ToolCenter", "Connect %1"))
                     .arg(name);
    choose(title, [this, title, id, path, status, client] {
      confirm(
          title, path,
          [this, id, path, status, client] {
            applyTool(
                {status == "connected" ? "disconnect" : "connect", id, path},
                client);
          },
          [this] { clientMenu(); });
    });
  }
  if (client.value("hasHistory").toBool())
    choose(guiText("ToolCenter", "Backup history"),
           [this, client] { clientHistory(client); });
  choose(path, [this, path, name] {
    reader(name, path);
    Back = [this] { clientMenu(); };
  });
}

void WorkspaceScreen::clientHistory(QVariantMap client) {
  auto id = field(client, "id"), path = field(client, "path");
  auto info = Client.manageTools({"history", id, path});
  auto versions = info.value("versions").toList();
  auto revision = field(info, "revision");
  picker(guiText("ToolCenter", "Backup history") + "  ·  " +
         field(client, "title"));
  Back = [this, client] { manageClient(client); };
  if (revision.isEmpty()) {
    Feedback = field(info, "error");
    return;
  }
  for (const auto &item : versions) {
    auto entry = item.toMap();
    auto version = field(entry, "id");
    auto label = localStamp(field(entry, "created")) + "   ·   " +
                 (entry.value("restore").toBool()
                      ? guiText("ToolCenter", "Before restore")
                  : field(entry, "action") == "connect"
                      ? guiText("ToolCenter", "Before connecting")
                      : guiText("ToolCenter", "Before disconnecting"));
    choose(label, [this, label, id, path, version, revision, client] {
      picker(label);
      Back = [this, client] { clientHistory(client); };
      choose(guiText("ToolCenter", "Preview restore…"), [this, id, path,
                                                         version, client] {
        auto result = Client.manageTools({"preview", id, path, version});
        const auto revision = field(result, "revision");
        if (field(result, "registration") == "preview" && !revision.isEmpty()) {
          confirm(
              guiText("ToolCenter", "Preview restore…"),
              path + "\n" + reportText(result),
              [this, id, path, version, revision, client] {
                applyTool({"restore", id, path, version, revision}, client);
              },
              [this, client] { clientHistory(client); });
        } else
          toolResult(guiText("ToolCenter", "Backup history"), result, client);
      });
      choose(guiText("ToolCenter", "Delete"), [this, id, path, version,
                                               revision, label, client] {
        confirm(
            guiText("ToolCenter", "Permanently delete the selected backup?"),
            label + "\n" + path,
            [this, id, path, version, revision] {
              applyTool({"delete-backup", id, path, version, revision});
            },
            [this, client] { clientHistory(client); });
      });
    });
  }
  if (versions.size() > 1) {
    auto clear = guiText("ToolCenter",
                         "Keep only the newest backup? Backups to delete: %1.")
                     .arg(versions.size() - 1);
    choose(clear, [this, id, path, versions, revision, clear, client] {
      confirm(
          clear, path,
          [this, id, path, versions, revision] {
            applyTool({"clear-old", id, path,
                       field(versions.first().toMap(), "id"), revision});
          },
          [this, client] { clientHistory(client); });
    });
  }
  const auto label = guiText("ToolCenter", "Backups to keep (1–%1)")
                         .arg(field(info, "maxRetention"));
  choose(label, [this, label, info, id, path, revision, client] {
    ask(label, field(info, "retention"),
        [this, info, label, id, path, revision, client](const QString &value) {
          const auto limit = value.toInt();
          if (limit <= 0 || limit > info.value("maxRetention").toInt()) {
            Feedback = label;
            return false;
          }
          const auto count = std::max<qsizetype>(
              0, info.value("versions").toList().size() - limit);
          confirm(
              guiText("ToolCenter",
                      "Set the limit to %1? Older backups to delete: %2.")
                  .arg(limit)
                  .arg(count),
              path,
              [this, id, path, limit, revision] {
                applyTool({"set-retention", id, path, QString::number(limit),
                           revision});
              },
              [this, client] { clientHistory(client); });
          return false;
        });
    Back = [this, client] { clientHistory(client); };
  });
}

void WorkspaceScreen::backupMenu() {
  auto report = Client.manageTools({"backup-overview"});
  auto title = guiText("ToolCenter", "Backup overview");
  if (!report.contains("clients")) {
    reader(title, field(report, "error"));
    return;
  }
  picker(title + "  ·  " + field(report, "count") + "  ·  " +
         field(report, "bytes") + " B");
  Back = [this] { tools(); };
  const auto locked = report.value("locked").toBool(),
             rotating = report.value("rotating").toBool();
  const bool encrypted = report.value("encrypted").toBool(),
             recovery = report.value("recovery").toBool();
  auto key = [this, report](const QString &mode, const QString &label) {
    choose(label, [this, mode, report] { backupKey(mode, report); });
  };
  if (locked) {
    Feedback = guiText(
        "BackupOverview",
        "Backups locked. Unlock the system credential store and refresh.");
    if (recovery)
      key("recover-backups", guiText("BackupKeys", "Recover access"));
    else
      Feedback = guiText("BackupKeys",
                         "No recovery key was set up before access was lost.");
  } else if (rotating) {
    key("resume-rotation", guiText("BackupKeys", "Resume rotation"));
  } else {
    const auto clients = report.value("clients").toList();
    for (const auto &item : clients) {
      const auto row = item.toMap();
      if (!row.value("available").toBool())
        continue;
      choose(field(row, "title") + "  ·  " + field(row, "count") + "  ·  " +
                 field(row, "path"),
             [this, row] { clientHistory(row); });
    }
    choose(guiText("BackupOverview", "Set limit…"),
           [this, report] { backupSelection(report, {}); });
    if (!report.value("historyUnavailable").toBool()) {
      choose(guiText("ToolCenter", "Preview restore…"),
             [this, report] { backupSelection(report, "restore"); });
      if (!report.value("batches").toList().isEmpty())
        choose(guiText("ToolCenter", "Restore history"), [this, report] {
          picker(guiText("ToolCenter", "Restore history"));
          for (const auto &item : report.value("batches").toList()) {
            const auto batch = item.toMap();
            choose(localStamp(field(batch, "created")) + "  ·  " +
                       field(batch, "id"),
                   [this, batch] {
                     details(guiText("ToolCenter", "Restore history"),
                             reportText(batch),
                             guiText("ToolCenter", "Preview undo…"),
                             [this, batch] { backupSelection(batch, "undo"); });
                     Back = [this] { backupMenu(); };
                   });
          }
          Back = [this] { backupMenu(); };
        });
    }
    key("encrypt-backups", encrypted
                               ? guiText("BackupOverview", "Verify encryption…")
                               : guiText("BackupOverview", "Encrypt backups…"));
    if (encrypted) {
      key("create-backup-key", guiText("BackupKeys", "Create recovery key"));
      key("rotate-backups", guiText("BackupKeys", "Rotate encryption key"));
      if (recovery)
        key("export-backups",
            guiText("BackupKeys", "Export encrypted backups"));
      key("preview-import",
          guiText("BackupKeys", "Import from another device"));
    }
  }
  choose(guiText("ToolCenter", "Refresh"), [this] { backupMenu(); });
}

void WorkspaceScreen::backupSelection(QVariantMap report, QString mode) {
  const auto rows = report.value("clients").toList();
  auto title = mode == "restore" ? guiText("ToolCenter", "Preview restore…")
               : mode == "undo"  ? guiText("ToolCenter", "Preview undo…")
                                 : guiText("BackupOverview", "Set limit…");
  QVariantMap initial;
  QList<Option> fields;
  if (mode.isEmpty()) {
    initial["limit"] = report.value("defaultRetention").toInt();
    fields.append(
        Option{"limit", guiText("ToolCenter", "Backups to keep (1–%1)")
                            .arg(field(report, "maxRetention"))});
  }
  for (const auto &item : rows) {
    const auto row = item.toMap();
    if (mode == "undo") {
      if (field(row, "registration") != "restored" ||
          !field(row, "undone").isEmpty())
        continue;
    } else if (!row.value("available").toBool())
      continue;
    auto id = field(row, "id"), label = field(row, "title");
    if (mode == "restore") {
      const auto versions = row.value("versions").toList();
      if (versions.empty())
        continue;
      QStringList values{""}, names{"—"};
      for (const auto &record : versions) {
        values << field(record.toMap(), "id");
        names << field(record.toMap(), "created");
      }
      fields.append(Option{id, label, values, names});
    } else {
      fields.append(Option{id, label});
      initial[id] = false;
    }
  }
  if (fields.size() <= int(mode.isEmpty())) {
    Feedback = TerminalText::tr("No pending items.");
    return;
  }
  options(
      {title, initial, fields, guiText("ToolCenter", "Review backup changes"),
       [this, mode, report, rows](const QVariantMap &selected) {
         const auto choice = mode.isEmpty() ? field(selected, "limit") : mode;
         QStringList args;
         if (mode == "undo")
           args << field(report, "id");
         for (const auto &item : rows) {
           const auto row = item.toMap();
           const auto id = field(row, "id");
           if (mode == "restore") {
             if (!selected.value(id).toString().isEmpty())
               args << id << field(row, "path")
                    << selected.value(id).toString();
           } else if (selected.value(id).toBool()) {
             args << id;
             if (mode.isEmpty())
               args << field(row, "revision");
           }
         }
         if (args.size() <= int(mode == "undo")) {
           Feedback = TerminalText::tr("No pending items.");
           return;
         }
         const auto preview =
             Client.manageTools(QStringList{"preview-backups", choice} + args);
         if (field(preview, "registration") != "batch-preview" ||
             field(preview, "revision").isEmpty()) {
           toolResult(guiText("ToolCenter", "Review backup changes"), preview);
           return;
         }
         QStringList request{"apply-backups", choice};
         if (preview.value("undo").toBool())
           request << field(report, "id");
         request << field(preview, "revision");
         request.append(preview.value("restore").toBool()
                            ? preview.value("decisions").toStringList()
                            : args);
         confirm(
             guiText("ToolCenter", "Apply changes"), reportText(preview),
             [this, request] { applyTool(request); },
             [this] { showOptions(); });
       },
       [this] { backupMenu(); }});
}

void WorkspaceScreen::backupKey(QString mode, QVariantMap report) {
  const auto title = guiText("BackupKeys", "Keys and transfer");
  auto confirmAction = [this, title, mode, report](const QVariantMap &data) {
    QStringList args{mode}, body{guiText("ToolCenter", "Backup overview") +
                                 "  ·  " + field(report, "count")};
    if (mode == "rotate-backups")
      body << guiText("BackupKeys", "Re-encrypt all backup histories. The old "
                                    "recovery key will no longer unlock them.");
    if (mode == "create-backup-key")
      body << guiText("BackupKeys",
                      "Create or replace the recovery key for this device.");
    if (mode == "resume-rotation")
      body << guiText("BackupKeys",
                      "Finish the interrupted rotation using the new key. "
                      "Already converted backups are kept.");
    if (mode == "recover-backups")
      body << guiText("BackupKeys",
                      "Use the matching recovery file to save a fresh system "
                      "credential. Client settings will not change.");
    if (mode == "preview-import" || mode == "export-backups") {
      if (field(data, "directory").isEmpty()) {
        Feedback = TerminalText::tr("Enter a project directory.");
        return;
      }
      args << field(data, "directory");
    }
    if (mode == "preview-import" || mode == "recover-backups" ||
        mode == "rotate-backups" || mode == "create-backup-key") {
      if (field(data, "keyPath").isEmpty()) {
        Feedback = TerminalText::tr("Enter a file path.");
        return;
      }
      args << field(data, "keyPath");
    }
    if (mode == "encrypt-backups")
      body << guiText("ToolCenter", "Encrypt backups");
    body.append(args.mid(1));
    confirm(
        title, body.join("\n\n"), [this, args] { applyTool(args); },
        [this] { backupMenu(); });
  };
  if (mode == "resume-rotation" || mode == "encrypt-backups") {
    confirmAction({});
    return;
  }
  QList<Option> choices;
  if (mode == "preview-import" || mode == "export-backups")
    choices.append(Option{"directory",
                          mode == "export-backups"
                              ? guiText("BackupKeys", "Destination folder")
                              : guiText("BackupKeys", "Choose folder…"),
                          {},
                          {},
                          false,
                          PathKind::Directory});
  if (mode != "export-backups")
    choices.append(Option{"keyPath",
                          guiText("BackupKeys", "Recovery key file"),
                          {},
                          {},
                          false,
                          PathKind::File});
  options({title,
           {},
           choices,
           mode == "preview-import"
               ? guiText("BackupKeys", "Preview import")
               : guiText("ToolCenter", "Review backup changes"),
           confirmAction,
           [this] { backupMenu(); }});
}
} // namespace neverd::harness::terminal
