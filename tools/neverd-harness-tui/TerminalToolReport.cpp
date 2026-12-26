//===- TerminalToolReport.cpp - Tool Center results ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Show the outcome and the proposed changes. Never dump a configuration.

#include "TerminalScreen.h"
#include "platform/Translation.h"

#include <QLocale>

namespace neverd::harness::terminal {
namespace {
QString discovery(const QString &scope, const QVariantMap &profile) {
  if (scope == "client")
    return guiText("ToolCenter",
                   "The client confirmed these tools in an isolated profile.");
  if (scope == "module")
    return guiText("ToolCenter", "The client’s MCP module confirmed these "
                                 "tools in an isolated profile.");
  if (scope == "omp-missing")
    return guiText("ToolCenter", "Gateway only. OMP needs Bun and the "
                                 "@oh-my-pi/pi-coding-agent package.");
  if (scope == "health")
    return field(profile, "id") == "gemini"
               ? guiText("ToolCenter",
                         "Gemini CLI connected. Names are from the gateway. To "
                         "list tools in the client, install "
                         "@google/gemini-cli-core alongside Gemini CLI.")
               : guiText(
                     "ToolCenter",
                     "The client connected. Tool names are from the gateway.");
  if (scope == "observed")
    return guiText("ToolCenter",
                   "An active connection using this registration requested "
                   "this list. The client may filter it.");
  if (scope == "gateway")
    return field(profile, "registration") == "connected"
               ? guiText("ToolCenter", "Gateway only. Refresh “neverd” in %1, "
                                       "keep it connected and test again.")
                     .arg(field(profile, "title"))
               : guiText("ToolCenter", "Gateway only. Tool Center does not "
                                       "manage this registration.");
  if (scope == "not-installed")
    return guiText("ToolCenter",
                   "Client not found on PATH. Showing gateway tools only.");
  if (scope == "client-failed")
    return guiText("ToolCenter",
                   "Client verification failed. Showing gateway tools only.");
  if (scope == "changed")
    return guiText("ToolCenter",
                   "Settings or tools changed. Refresh and test again.");
  if (scope == "timeout")
    return guiText("ToolCenter", "Connection test timed out.");
  return guiText("ToolCenter", "Gateway discovery failed. Check the enabled "
                               "sources and their permissions.");
}

QString connection(const QVariantMap &report, const QVariantMap &profile) {
  const auto scope = field(report, "scope");
  auto status = discovery(scope, profile);
  if (scope == "changed" || scope == "timeout" || scope == "failed" ||
      !report.contains("tools"))
    return status;
  const auto tools = report.value("tools").toList();
  if (tools.isEmpty())
    return status + "\n\n" +
           guiText("ToolCenter",
                   "No tools listed. Check external access in Tool Center.");
  QStringList lines{
      status, {}, guiText("ToolCenter", "Tools listed: %1").arg(tools.size())};
  for (const auto &value : tools) {
    const auto tool = value.toMap();
    const auto type = field(tool, "type") == "mcp"
                          ? guiText("ToolCenter", "MCP server")
                          : guiText("ToolCenter", "Process plugin");
    lines << field(tool, "name") + "  ·  " + type;
  }
  return lines.join('\n');
}

QString operation(const QString &action) {
  if (action == "delete")
    return guiText("ToolCenter",
                   "Remove the unchanged file created by Tool Center.");
  if (action == "create")
    return guiText("ToolCenter", "Recreate the file with only the gateway.");
  if (action == "add")
    return guiText("ToolCenter", "Add the gateway. Keep all other settings.");
  return guiText("ToolCenter", "Remove the gateway. Keep all other settings.");
}

QString clientStatus(const QString &status, const QString &title) {
  if (status == "restored")
    return guiText("ToolCenter",
                   "%1: selected gateway setting restored. Restart the client.")
        .arg(title);
  if (status == "history-retained")
    return guiText("ToolCenter", "%1: settings changed, but the oldest backup "
                                 "could not be deleted. Restart the client.")
        .arg(title);
  if (status == "restore-blocked")
    return guiText("ToolCenter",
                   "%1: the backup or gateway has changed. Nothing was "
                   "restored. Refresh and check the settings.")
        .arg(title);
  if (status == "backup-failed")
    return guiText("ToolCenter",
                   "%1: backup failed. Check client-backups in the Harness "
                   "data directory. No client settings changed.")
        .arg(title);
  if (status == "backup-locked")
    return guiText(
        "BackupOverview",
        "Backups locked. Unlock the system credential store and refresh.");
  if (status == "added")
    return guiText("ToolCenter",
                   "%1: gateway registered. Restart the client to load it.")
        .arg(title);
  if (status == "removed")
    return guiText(
               "ToolCenter",
               "%1: gateway removed. Restart the client to apply the change.")
        .arg(title);
  if (status == "existing")
    return guiText("ToolCenter", "%1: already registered. No settings changed.")
        .arg(title);
  if (status == "conflict")
    return guiText("ToolCenter", "%1 already has a different “neverd” server. "
                                 "Nothing was replaced.")
        .arg(title);
  if (status == "missing" || status == "unmanaged" || status == "modified" ||
      status == "disabled")
    return guiText("ToolCenter",
                   "The %1 settings changed. Nothing was removed.")
        .arg(title);
  if (status == "invalid")
    return guiText("ToolCenter",
                   "Cannot safely edit the %1 configuration. Check the file or "
                   "copy the configuration below.")
        .arg(title);
  return guiText("ToolCenter", "Could not save the %1 configuration. Check "
                               "file permissions and try again.")
      .arg(title);
}

QString sizeText(qint64 bytes) {
  return QLocale(interfaceLanguage()).formattedDataSize(bytes, 1);
}

QString restoreRow(const QVariantMap &row) {
  const auto status = field(row, "registration");
  if (status == "preview")
    return operation(field(row, "operation"));
  if (status == "restored" && !row.value("undone").toBool())
    return guiText("BackupOverview", "Restored");
  if (status == "undone" || row.value("undone").toBool())
    return guiText("BackupOverview", "Undone");
  if (status == "not-run")
    return guiText("BackupOverview", "Not run");
  if (status == "uncertain")
    return guiText("BackupOverview", "Unconfirmed · check current settings");
  if (status == "superseded")
    return guiText("BackupOverview", "Skipped: backup missing or superseded.");
  if (status == "unchanged")
    return guiText("BackupOverview", "No changes");
  if (status == "history-retained")
    return clientStatus(status, field(row, "title"));
  if (status == "failed" || status == "unavailable" ||
      status == "backup-failed")
    return guiText("BackupOverview",
                   "Restore failed. Check permissions and backups.");
  return guiText("BackupOverview", "Skipped: conflict or changed file.");
}

QString cleanupRow(const QVariantMap &row) {
  if (!row.value("available").toBool())
    return guiText("BackupOverview", "Unavailable · excluded from totals");
  if (!row.value("changed").toBool())
    return guiText("BackupOverview", "No changes");
  const int keep = row.value("remaining").toInt();
  return guiText("BackupOverview", "Keep: %1 · Delete: %2 · Limit: %3 → %4")
      .arg(keep)
      .arg(row.value("count").toInt() - keep)
      .arg(field(row, "retention"), field(row, "newRetention"));
}

QString batch(const QVariantMap &report) {
  const auto action = field(report, "registration");
  const bool preview = action == "batch-preview";
  const bool history = action.isEmpty();
  const bool restore = history || report.value("restore").toBool();
  if (action == "batch-applied" && !restore)
    return guiText("BackupOverview", "Clients updated: %1.")
        .arg(field(report, "updated"));
  QStringList lines;
  if (preview && restore)
    lines << guiText("BackupOverview",
                     "Ready: %1 · Unchanged: %2 · Skipped: %3")
                 .arg(field(report, "changes"), field(report, "unchanged"),
                      field(report, "skipped"));
  else if (preview)
    lines << guiText("BackupOverview",
                     "Backups to delete: %1 · Estimated space freed: %2")
                 .arg(field(report, "deleted"),
                      sizeText(report.value("freedBytes").toLongLong()));
  else {
    const auto counts =
        report.value("undo").toBool()
            ? guiText("BackupOverview",
                      "Undone: %1 · Unchanged: %2 · Skipped: %3 · Failed: %4")
            : guiText(
                  "BackupOverview",
                  "Restored: %1 · Unchanged: %2 · Skipped: %3 · Failed: %4");
    lines << counts.arg(field(report, "updated"), field(report, "unchanged"),
                        field(report, "skipped"), field(report, "failed"));
    if (!history && report.value("updated").toInt())
      lines << guiText("BackupOverview", "Restart the affected clients.");
    if (report.value("historyUnavailable").toBool())
      lines << guiText(
          "BackupOverview",
          "Could not save restore history. Check individual backups.");
  }
  for (const auto &value : report.value("clients").toList()) {
    const auto row = value.toMap();
    lines << ""
          << field(row, "title") + "  ·  " +
                 (restore ? restoreRow(row) : cleanupRow(row));
    if (!field(row, "path").isEmpty())
      lines << field(row, "path");
    if (preview && !field(row, "diff").isEmpty())
      lines << field(row, "diff");
  }
  return lines.join('\n');
}

QString importPreview(const QVariantMap &report) {
  QStringList lines;
  if (!report.value("available").toInt())
    lines << guiText("BackupKeys", "No new histories to import.");
  for (const auto &value : report.value("rows").toList()) {
    const auto row = value.toMap();
    const auto info =
        row.value("available").toBool()
            ? guiText("BackupKeys", "Versions to import: %1")
                  .arg(field(row, "count"))
            : guiText("BackupKeys",
                      "Skipped: local history or unavailable profile");
    lines << field(row, "title") + "  ·  " + info;
  }
  return lines.join('\n');
}
} // namespace

// Only show the selected operation's public metadata. Other fields can
// include configuration, arguments, environment values and revision tokens.
QString reportText(const QVariantMap &report, const QVariantMap &profile) {
  if (report.isEmpty())
    return guiText("neverd::harness::WorkspaceClient",
                   "NeverD Harness CLI did not answer the request.");
  if (report.contains("error"))
    return field(report, "error");
  if (report.contains("scope"))
    return connection(report, profile);
  const auto status = field(report, "registration");
  if (status == "preview")
    return operation(field(report, "operation")) + "\n\n" +
           field(report, "diff");
  if (status == "unchanged")
    return guiText(
        "ToolCenter",
        "The gateway already matches this version. Nothing to restore.");
  if (status == "history-updated")
    return guiText("BackupOverview", "Clients updated: %1.").arg(1);
  if (status == "cleanup-incomplete")
    return guiText(
        "ToolCenter",
        "History updated, but some backup files could not be deleted.");
  if (status == "batch-preview" || status == "batch-applied" ||
      (report.contains("created") && report.contains("clients")))
    return batch(report);
  if (status == "batch-incomplete")
    return guiText(
               "BackupOverview",
               "Stopped after %1 updates. Check the remaining backup files.")
        .arg(field(report, "updated"));
  if (status == "import-preview")
    return importPreview(report);
  if (status == "imported")
    return guiText(
               "BackupOverview",
               "Histories imported: %1. Preview a restore to change a gateway.")
        .arg(field(report, "updated"));
  if (status == "import-incomplete")
    return guiText("BackupOverview", "Imported %1 histories before stopping. "
                                     "Preview again to continue.")
        .arg(field(report, "updated"));
  if (status == "exported")
    return guiText(
        "BackupOverview",
        "Encrypted backups exported. Transfer the recovery key separately.");
  if (status == "rotated" || status == "key-created" ||
      status == "key-recovered")
    return guiText("BackupOverview",
                   "Backup key updated. Keep your recovery file safe.");
  if (status == "key-blocked" || status == "import-blocked")
    return guiText("BackupOverview",
                   "Operation blocked. Check the key, backup folder and "
                   "permissions. Use a new destination when saving.");
  if (status == "encrypted")
    return guiText("BackupOverview",
                   "Current profiles’ backups are encrypted.");
  if (status == "encryption-blocked")
    return guiText("BackupOverview",
                   "Encryption incomplete. Check the system credential store "
                   "and backup files, then retry.");
  if (!profile.isEmpty() || status == "backup-locked")
    return clientStatus(status, field(profile, "title"));
  return guiText("ToolCenter", "Could not update backup history. Review the "
                               "refreshed list and check the backup files.");
}

} // namespace neverd::harness::terminal
