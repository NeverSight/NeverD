//===- TerminalSettings.cpp - Workspace preferences ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Only save deliberate changes. Inherited values and unrelated GUI fields
/// survive.

#include "TerminalScreen.h"
#include "platform/AppearanceSettings.h"
#include "platform/Translation.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace neverd::harness::terminal {
namespace {
// Both the General and Appearance forms share the desktop preferences.
QString savePreferences(const QString &path, const QJsonObject &original,
                        const QJsonObject &changed) {
  // Do not erase a malformed file or a newer desktop layout.
  QFile source(path);
  if (source.exists()) {
    if (!source.open(QIODevice::ReadOnly))
      return source.errorString();
    const auto saved = QJsonDocument::fromJson(source.readAll());
    auto prefs = original.toVariantMap();
    prefs.insert(saved.object().toVariantMap());
    if (!saved.isObject() || QJsonObject::fromVariantMap(prefs) != original ||
        QJsonObject::fromVariantMap(appearance::read(path)) != original)
      return guiText("neverd::harness::ProjectDocument",
                     "The file changed on disk. Reload or copy your "
                     "edits before continuing.");
    source.close();
  }
  QSaveFile out(path);
  const auto bytes = QJsonDocument(changed).toJson();
  if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() ||
      !out.commit())
    return out.errorString();
  return {};
}
} // namespace

void WorkspaceScreen::toolAccess() {
  picker(TerminalText::tr("Tool access · All chats"));
  const std::array modes{
      std::pair{"chat-only",
                TerminalText::tr("Chat only · conversation and attachments")},
      std::pair{"read-only",
                TerminalText::tr("Read only · built-in project reads")},
      std::pair{"full",
                TerminalText::tr("Full access · commands, files and network")}};
  for (const auto &[key, detail] : modes)
    choose(QString(Client.toolAccess() == key ? "• " : "  ") + detail,
           [this, key] {
             if (Client.updateToolAccess(key))
               chat();
           });
}

void WorkspaceScreen::settingsCommands() {
  command(
      "tools", guiText("ToolCenter", "Tool Center"), [this] { tools(); },
      "mcp plugin");
  command("backups", guiText("ToolCenter", "Backup overview"),
          [this] { backupMenu(); });
  command("updates", guiText("WorkspaceSettings", "Updates"),
          [this] { updates(); });
  command(
      "settings", guiText("WorkspaceSettings", "Workspace settings"),
      [this] { workspaceSettings(); }, "config");
  command(
      "prompt", guiText("WorkspaceSettings", "System prompt"),
      [this] { promptLayers(Client.promptSettings()); }, "instructions");
  command(
      "appearance", guiText("WorkspaceSettings", "Appearance"),
      [this] { guiPreferences(); }, "language theme font");
}

void WorkspaceScreen::workspaceSettings() {
  picker(guiText("WorkspaceSettings", "Workspace settings"));
  choose(guiText("ToolCenter", "Tool Center"), [this] { tools(); });
  choose(guiText("WorkspaceSettings", "Updates"), [this] { updates(); });
  choose(guiText("WorkspaceSettings", "Model and analysis settings…"),
         [this] { provider(); });
  if (!ProjectId.isEmpty())
    choose(guiText("SessionModelDialog", "Model for this chat"),
           [this] { chatModel(); });
  choose(guiText("AdvisorDialog", "Advisor"), [this] { advisor(); });
  choose(guiText("WorkspaceSettings", "System prompt"),
         [this] { promptLayers(Client.promptSettings()); });
  choose(guiText("WorkspaceSettings", "General"),
         [this] { workspaceAccess(); });
  choose(TerminalText::tr("Tool access for all chats…"),
         [this] { toolAccess(); });
  choose(guiText("WorkspaceSettings", "Archived conversations"),
         [this] { archive(); });
  choose(guiText("WorkspaceSettings", "Appearance"),
         [this] { guiPreferences(); });
  choose(guiText("WorkspaceSettings", "Global data directory") + "  ·  " +
             Client.dataDirectory(),
         [this] {
           reader(guiText("WorkspaceSettings", "Global data directory"),
                  Client.dataDirectory());
           Back = [this] { workspaceSettings(); };
         });
}

void WorkspaceScreen::workspaceAccess() {
  const auto prefsPath = appearance::filePath(Client.dataDirectory());
  const auto prefs = QJsonObject::fromVariantMap(appearance::read(prefsPath));
  const auto project = Client.activeProject();
  const auto id = field(project, "id");
  const auto original = field(project, "objectApprovalMode");
  const QStringList modes{"inherit", "ask", "allow", "deny"};
  const QStringList names{
      guiText("WorkspaceSettings", "Use workspace default"),
      guiText("WorkspaceSettings", "Require approval each time"),
      guiText("WorkspaceSettings", "Allow automatically"),
      guiText("WorkspaceSettings", "Decline automatically")};
  const auto label = guiText("WorkspaceSettings", "This project: %1")
                         .arg(field(project, "name"));
  const bool supported = !id.isEmpty() && modes.contains(original);
  auto workspace = guiText("WorkspaceSettings", "Analysis objects added by AI");
  if (supported)
    workspace =
        guiText("WorkspaceSettings", "Workspace default") + "  ·  " + workspace;
  options(
      {guiText("WorkspaceSettings", "General"),
       {{"sharing", Client.sharing()},
        {"objects", Client.autoAddAnalysisObjects() ? "allow" : "ask"},
        {"projectMode", original},
        {"hasProjectMode", supported},
        {"path", Client.guiPath()},
        {"use", Client.useMemory()},
        {"generate", Client.generateMemory()},
        {"followUp", prefs["followUp"].toString()}},
       {{"sharing", guiText("WorkspaceSettings",
                            "Share analysis object memory across projects")},
        {"use",
         guiText("WorkspaceSettings", "Recall saved memory during analysis")},
        {"generate",
         guiText("WorkspaceSettings",
                 "Organize long-term memory automatically when idle")},
        {"objects", workspace, {"ask", "allow"}, names.mid(1, 2)},
        {"projectMode", label, modes, names, false, PathKind::None,
         "hasProjectMode"},
        {"followUp",
         guiText("WorkspaceSettings", "Enter while a task is running"),
         {"queue", "steer"},
         {guiText("Conversation", "Queue for the next round"),
          guiText("Conversation", "Add to the current task")}},
        {"path",
         guiText("WorkspaceSettings", "NeverD workbench executable"),
         {},
         {},
         false,
         PathKind::File}},
       guiText("WorkspaceSettings", "Save settings"),
       [this, prefsPath, prefs, project, id, original, label, workspace, modes,
        names](const QVariantMap &data) {
         const auto sharing = data.value("sharing").toBool(),
                    objects = field(data, "objects") == "allow";
         const auto use = data.value("use").toBool(),
                    generate = data.value("generate").toBool();
         const auto path = field(data, "path");
         const auto followUp = field(data, "followUp");
         const auto mode = field(data, "projectMode");
         const bool projectChange = mode != original;
         auto apply = [this, sharing, objects, use, generate, path, prefsPath,
                       prefs, followUp, mode, id, projectChange] {
           // The runtime persists the default and override atomically, and
           // rejects a form bound to a project that is no longer active.
           if (projectChange) {
             if (!Client.updateProjectWorkspaceSettings(
                     sharing, Client.lightTheme(), path, objects, id, mode))
               return;
           } else if ((sharing != Client.sharing() ||
                       objects != Client.autoAddAnalysisObjects() ||
                       path != Client.guiPath()) &&
                      !Client.updateWorkspaceSettings(
                          sharing, Client.lightTheme(), path, objects))
             return;
           if ((use != Client.useMemory() ||
                generate != Client.generateMemory()) &&
               !Client.updateMemorySettings(use, generate))
             return;
           if (followUp != prefs["followUp"].toString()) {
             auto changed = prefs;
             changed["followUp"] = followUp;
             Feedback = savePreferences(prefsPath, prefs, changed);
             if (!Feedback.isEmpty())
               return;
           }
           State.steerOnEnter = followUp == "steer";
           chat();
         };
         QStringList changes;
         if (projectChange)
           changes << label + "\n" + field(project, "directory") + "\n" +
                          guiText("WorkspaceSettings",
                                  "Analysis objects added by AI") +
                          "  ·  " + names.value(modes.indexOf(mode));
         if (objects != Client.autoAddAnalysisObjects())
           changes << workspace + "\n" + names.at(objects ? 2 : 1);
         if (sharing && !Client.sharing())
           changes << guiText("WorkspaceSettings",
                              "Share analysis object memory across projects");
         if (changes.empty())
           apply();
         else
           confirm(guiText("WorkspaceSettings", "Save settings"),
                   changes.join("\n\n"), apply, [this] { showOptions(); });
       },
       [this] { workspaceSettings(); }});
}

void WorkspaceScreen::guiPreferences() {
  const auto path = appearance::filePath(Client.dataDirectory());
  QStringList codes{"workbench", "system"},
      names{guiText("AppearanceSettings", "Follow NeverD"),
            guiText("AppearanceSettings", "Follow system")};
#define NEVERD_LANGUAGE(Code, SelfName)                                        \
  codes << QStringLiteral(Code);                                               \
  names << QStringLiteral(SelfName);
#include "Languages.def"
  auto values = appearance::read(path);
  const auto original = QJsonObject::fromVariantMap(values);
  const auto title =
      guiText("WorkspaceSettings", "Appearance") + "  ·  Harness GUI / TUI";
  const auto gui = QStringLiteral("GUI  ·  ");
  options(
      {title,
       values,
       {{"language", guiText("AppearanceSettings", "Language"), codes, names},
        {"theme",
         gui + guiText("AppearanceSettings", "Theme"),
         {"workbench", "system", "dark", "light", "hc-dark", "hc-light"},
         {names[0], names[1], guiText("AppearanceSettings", "Dark"),
          guiText("AppearanceSettings", "Light"),
          guiText("AppearanceSettings", "High contrast dark"),
          guiText("AppearanceSettings", "High contrast light")}},
        {"interfacePx",
         gui + guiText("AppearanceSettings", "Interface font size")},
        {"conversationPx",
         gui + guiText("AppearanceSettings", "Conversation font size")},
        {"codePx", gui + guiText("AppearanceSettings", "Code font size")}},
       guiText("WorkspaceSettings", "Save settings"),
       [this, path, original](const QVariantMap &data) {
         auto changed = QJsonObject::fromVariantMap(data);
         if (!appearance::valid(changed)) {
           Feedback = guiText("AppearanceSettings", "%1 px")
                          .arg(QString("0 / %1–%2")
                                   .arg(appearance::FirstPixelSize)
                                   .arg(appearance::LastPixelSize));
           return;
         }
         Feedback = savePreferences(path, original, changed);
         if (!Feedback.isEmpty())
           return;
         State.steerOnEnter = field(data, "followUp") == "steer";
         TerminalText::installLanguage(appearance::language(data));
         Client.setLanguage(interfaceLanguage());
         TranscriptWidth = 0;
         chat();
         Feedback = TerminalText::tr("Saved %1").arg("appearance.json");
       },
       [this] { workspaceSettings(); }});
}

void WorkspaceScreen::selectTargetPrompt() {
  picker(guiText("PromptSettings", "Search conversations"));
  for (const auto &entry : Client.projects()) {
    const auto project = entry.toMap();
    for (const auto &item : project.value("sessions").toList()) {
      const auto session = item.toMap();
      const QVariantMap target{{"projectId", project.value("id")},
                               {"sessionId", session.value("id")}};
      auto name = field(session, "title");
      if (name.isEmpty())
        name = TerminalText::tr("Conversation ") + field(session, "number");
      choose(field(project, "name") + "  ·  " + name, [this, target] {
        auto state = Client.promptSettingsFor(target);
        if (!field(state, "projectId").isEmpty())
          promptLayers(state);
      });
    }
  }
  Back = [this] { promptLayers(Client.promptSettings()); };
}

void WorkspaceScreen::promptLayers(QVariantMap settings) {
  const auto project = field(settings, "projectId"),
             session = field(settings, "sessionId");
  const auto title = guiText("WorkspaceSettings", "System prompt");
  picker(title);
  Back = [this] { workspaceSettings(); };
  const QList<QPair<QString, QString>> levels{
      {"global", guiText("PromptSettings", "Global")},
      {"project", guiText("PromptSettings", "Project")},
      {"session", guiText("PromptSettings", "Conversation")}};
  QStringList summary;
  for (const auto &[scope, name] : levels) {
    if (scope != "global" && project.isEmpty())
      continue;
    const auto initial = settings.value(scope).toMap();
    const auto target =
        scope == "global"
            ? guiText("PromptSettings", "All projects")
            : field(settings,
                    scope == "project" ? "projectName" : "sessionTitle");
    auto label = name + "  ·  " + target;
    if (initial.value("replace").toBool())
      summary.clear();
    const auto text = field(initial, "text");
    if (!text.isEmpty())
      summary << label + "\n" + text;
    choose(label + "  ·  " + text.simplified().left(52), [this, scope, label,
                                                          initial, project,
                                                          session, settings] {
      options(
          {label,
           initial,
           {{"text",
             guiText("PromptSettings", "Additional instructions"),
             {},
             {},
             true},
            {"replace",
             scope == "global"
                 ? guiText("PromptSettings", "Replace built-in prompt")
                 : guiText("PromptSettings", "Replace inherited prompt")}},
           guiText("WorkspaceSettings", "Save settings"),
           [this, scope, label, project, session](const QVariantMap &data) {
             auto value = data;
             const auto text = field(value, "text").trimmed();
             value["text"] = text;
             if (value.value("replace").toBool() && text.isEmpty()) {
               Feedback =
                   guiText("PromptSettings",
                           "Enter a replacement prompt or restore defaults.");
               return;
             }
             QVariantMap patch;
             if (scope == "global")
               patch["global"] = value;
             else {
               QVariantMap group;
               if (scope == "project")
                 group["project"] = value;
               else
                 group["sessions"] = QVariantMap{{session, value}};
               patch["targets"] = QVariantMap{{project, group}};
             }
             QStringList explanation{guiText(
                 "PromptSettings", "The model receives this text. Do not "
                                   "include passwords or API keys.")};
             if (value.value("replace").toBool())
               explanation << guiText(
                   "PromptSettings",
                   "Replaces the built-in prompt and any inherited "
                   "instructions. Tool permissions stay the same.");
             else if (scope == "session")
               explanation << guiText(
                   "PromptSettings",
                   "Added after the project instructions for this conversation "
                   "only. Side chats use the project settings.");
             else if (scope == "project")
               explanation << guiText(
                   "PromptSettings", "Added after the global instructions for "
                                     "this project, including its side chats.");
             explanation << (text.isEmpty()
                                 ? guiText("PromptSettings", "Restore defaults")
                                 : text);
             confirm(
                 label, explanation.join("\n\n"),
                 [this, patch] {
                   if (Client.updatePromptSettings(patch))
                     chat();
                 },
                 [this] { showOptions(); });
           },
           [this, settings] { promptLayers(settings); }});
    });
  }
  choose(guiText("PromptSettings", "Preview"), [this, settings, summary,
                                                title] {
    reader(
        title,
        summary.empty()
            ? guiText(
                  "PromptSettings",
                  "Using the built-in prompt without additional instructions.")
            : summary.join("\n\n"));
    Back = [this, settings] { promptLayers(settings); };
  });
  if (!Client.projects().isEmpty())
    choose(guiText("PromptSettings", "Search conversations"),
           [this] { selectTargetPrompt(); });
}
} // namespace neverd::harness::terminal
