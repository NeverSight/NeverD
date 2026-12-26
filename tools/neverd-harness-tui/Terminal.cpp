//===- Terminal.cpp - Interactive Harness terminal front end --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project and session navigation, live conversation, and evidence inspection.

#include "Terminal.h"

#include "client/WorkspaceClient.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cstdio>
#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/component/screen_interactive.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::harness {
namespace {
using namespace ftxui;

enum class Page {
  Chat,
  Picker,
  Field,
  Reader,
  Activity,
  Approval,
  Provider,
  Quit
};
struct Choice {
  QString Label;
  std::function<void()> Select;
};
struct Line {
  std::string Text;
  bool Heading = false;
};

QString field(const QVariantMap &row, const char *key) {
  return row.value(QLatin1String(key)).toString();
}

// Only the renderer writes terminal controls. File names, evidence, tool
// output and saved chat text cross this boundary as display text.
QString plain(QString value, bool multiline = false) {
  value.replace("\r\n", "\n");
  value.replace('\t', "    ");
  for (auto &character : value) {
    if (character == '\n' && multiline)
      continue;
    if (character.category() == QChar::Other_Control)
      character = ' ';
  }
  return value;
}

void appendLines(std::vector<Line> &lines, const QString &value, int width,
                 bool heading = false) {
  for (const auto &paragraph : plain(value, true).split('\n')) {
    auto cells = Utf8ToGlyphs(paragraph.toStdString());
    std::string line;
    int used = 0;
    for (size_t i = 0; i < cells.size(); ++i) {
      if (cells[i].empty())
        continue;
      const int count = (i + 1 < cells.size() && cells[i + 1].empty()) ? 2 : 1;
      if (used && used + count > width) {
        lines.push_back({std::move(line), heading});
        line.clear();
        used = 0;
      }
      line += cells[i];
      used += count;
    }
    lines.push_back({std::move(line), heading});
  }
}

Element label(const QString &value) { return text(plain(value).toStdString()); }

class WorkspaceScreen : public QObject {
public:
  WorkspaceScreen(WorkspaceClient &client, ScreenInteractive &screen)
      : Client(client), Screen(screen) {
    InputOption editor;
    editor.cursor_position = &DraftCursor;
    editor.multiline = true;
    editor.on_change = [this] { SaveDraft.start(); };
    Composer = Input(&Draft, "Write a message", editor);

    InputOption dialog;
    dialog.multiline = false;
    dialog.cursor_position = &FieldCursor;
    Entry = Input(&FieldValue, "", dialog);

    Components providerFields;
    for (size_t i = 0; i < ProviderValues.size(); ++i) {
      InputOption option;
      option.multiline = false;
      option.password = i == 3;
      ProviderInputs[i] = Input(&ProviderValues[i], "", option);
      providerFields.push_back(ProviderInputs[i]);
    }
    ProviderForm = Container::Vertical(std::move(providerFields));

    // Collapse a pasted block into a single draft edit. Commands that depend
    // on the draft flush it before sending or switching sessions.
    SaveDraft.setSingleShot(true);
    SaveDraft.setInterval(120);
    connect(&SaveDraft, &QTimer::timeout, this, [this] { saveDraft(); });
    FinishClose.setInterval(250);
    connect(&FinishClose, &QTimer::timeout, this, [this] {
      if (!Client.connected() || Client.prepareClose())
        Screen.Exit();
    });
    auto repaint = [this] {
      if (Current == Page::Activity)
        activity();
      Screen.PostEvent(Event::Custom);
    };
    connect(&client, &WorkspaceClient::messagesChanged, this, [this, repaint] {
      Messages = Client.messages();
      TranscriptDirty = true;
      repaint();
    });
    connect(&client, &WorkspaceClient::workspaceChanged, this, [this, repaint] {
      syncSession();
      repaint();
    });
    connect(&client, &WorkspaceClient::conversationChanged, this,
            [this, repaint] {
              if (!Ticket && !SaveDraft.isActive() && Client.connected())
                restoreDraft();
              repaint();
            });
    for (auto signal :
         {&WorkspaceClient::runChanged, &WorkspaceClient::objectChanged,
          &WorkspaceClient::settingsChanged,
          &WorkspaceClient::sessionModelChanged,
          &WorkspaceClient::analysisObjectApprovalsChanged,
          &WorkspaceClient::credentialChanged})
      connect(&client, signal, this, repaint);
    connect(&client, &WorkspaceClient::inputSettled, this,
            [this, repaint](qint64 ticket, bool accepted) {
              if (Ticket != ticket)
                return;
              Ticket = 0;
              if (accepted || Client.connected())
                restoreDraft();
              else
                Feedback =
                    "Connection lost. The unsent draft is still visible.";
              repaint();
            });
    auto message = [this, repaint](const QString &value) {
      Feedback = value;
      repaint();
    };
    connect(&client, &WorkspaceClient::operationError, this,
            [this, message](const QString &error) {
              FinishClose.stop();
              message(error);
            });
    connect(&client, &WorkspaceClient::notice, this, message);
    connect(&client, &WorkspaceClient::modelSettingsSaved, this,
            [message] { message("Model settings saved."); });
    syncSession();
    Messages = Client.messages();
    restoreDraft();
    if (Client.activeId().isEmpty())
      workspace();
  }

  Component component() {
    // Forward events only to the input visible on the current page. This
    // keeps project paths and credentials out of the chat draft.
    auto view = Renderer([this] { return render(); });
    return CatchEvent(view, [this](Event event) { return handle(event); });
  }

private:
  WorkspaceClient &Client;
  ScreenInteractive &Screen;
  Page Current = Page::Chat;
  Component Composer, Entry, ProviderForm;
  std::array<Component, 4> ProviderInputs;
  std::array<std::string, 4> ProviderValues;
  std::string Draft, FieldValue;
  int DraftCursor = 0, FieldCursor = 0;
  QString ProjectId, SessionId, Feedback, Title, Body, ApprovalId, EvidenceId;
  QTimer SaveDraft, FinishClose;
  qint64 Ticket = 0;
  bool Pasting = false, BracketedPasteConfirmed = false;
  QVariantList Messages, WrappedMessages;
  std::vector<size_t> MessageOffsets;
  QString Filter;
  std::vector<Line> Transcript;
  int TranscriptWidth = 0, Top = 0, ReaderTop = 0, Selected = 0, PageRows = 1;
  bool TranscriptDirty = true, Follow = true;
  std::vector<Choice> Choices;
  std::function<bool(QString)> AcceptField;

  void restoreDraft() {
    const auto saved = Client.draft().toStdString();
    if (Draft != saved) {
      Draft = saved;
      DraftCursor = static_cast<int>(Draft.size());
    }
  }
  void saveDraft() {
    SaveDraft.stop();
    if (Client.connected() && !Ticket && !Client.activeId().isEmpty())
      Client.setDraft(QString::fromStdString(Draft));
  }
  void syncSession() {
    const auto id = field(Client.activeProject(), "sessionId");
    if (ProjectId == Client.activeId() && SessionId == id)
      return;
    ProjectId = Client.activeId();
    SessionId = id;
    SaveDraft.stop();
    Follow = true;
    restoreDraft();
    Messages = Client.messages();
    TranscriptDirty = true;
  }
  void chat() {
    syncSession();
    Current = Page::Chat;
    ProviderValues[3].clear();
    EvidenceId.clear();
  }
  void picker(QString title) {
    Title = std::move(title);
    Current = Page::Picker;
    Selected = 0;
    Filter.clear();
    Choices.clear();
  }
  void choose(QString caption, std::function<void()> action) {
    Choices.push_back({std::move(caption), std::move(action)});
  }
  void ask(QString title, QString initial,
           std::function<bool(QString)> action) {
    Current = Page::Field;
    Title = std::move(title);
    FieldValue = initial.toStdString();
    FieldCursor = static_cast<int>(FieldValue.size());
    AcceptField = std::move(action);
  }
  void reader(QString title, QString body) {
    Current = Page::Reader;
    Title = std::move(title);
    Body = std::move(body);
    ReaderTop = 0;
  }

  std::vector<size_t> matches() const;
  Element transcript(int width, int rows);
  void workspace();
  void activity();
  void evidence();
  void readEvidence(const QString &id, qint64 offset = 0);
  void approvals();
  void actions();
  void provider();
  void saveProvider();
  void help();
  void send(bool steer);
  void quit();
  Element render();
  bool handle(Event event);
};

void WorkspaceScreen::workspace() {
  if (Ticket)
    return;
  saveDraft();
  picker("Workspace");
  const auto project = Client.activeProject();
  const auto active = Client.activeId();
  const auto projects = Client.projects();
  QVariantList sessions;
  for (const auto &item : projects) {
    const auto itemProject = item.toMap();
    if (field(itemProject, "id") == active) {
      sessions = itemProject.value("sessions").toList();
      break;
    }
  }
  for (const auto &item : sessions) {
    const auto session = item.toMap();
    const auto id = field(session, "id");
    QString name = field(session, "title");
    if (name.isEmpty())
      name = "Conversation " + field(session, "number");
    choose((id == SessionId ? "• " : "  ") + name, [this, active, id] {
      if (Client.selectSession(active, id))
        chat();
    });
  }
  if (!active.isEmpty())
    choose("+ New conversation", [this, active] {
      if (Client.createSession(active))
        chat();
    });
  if (!active.isEmpty())
    choose("Object   Whole project", [this] {
      Client.selectObject({});
      chat();
    });
  for (const auto &item : project.value("objects").toList()) {
    const auto object = item.toMap();
    const auto id = field(object, "id");
    choose("Object   " + field(object, "name"), [this, id] {
      Client.selectObject(id);
      chat();
    });
  }
  if (!active.isEmpty())
    choose("+ Add analysis object…", [this] {
      ask("Analysis object path", {}, [this](const QString &path) {
        if (path.isEmpty()) {
          Feedback = "Enter a file path.";
          return false;
        }
        Client.addObject(QFileInfo(path).absoluteFilePath());
        return true;
      });
    });
  for (const auto &item : projects) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    choose("Project  " + field(row, "name"), [this, id] {
      if (Client.selectProject(id))
        chat();
    });
  }
  choose("Open project directory…", [this] {
    ask("Existing project directory", {}, [this](const QString &path) {
      if (path.isEmpty()) {
        Feedback = "Enter a project directory.";
        return false;
      }
      return Client.openProject(QFileInfo(path).absoluteFilePath());
    });
  });
  choose("Create project in directory…", [this] {
    ask("Directory for new project", {}, [this](const QString &path) {
      if (path.isEmpty()) {
        Feedback = "Enter a project directory.";
        return false;
      }
      const QFileInfo info(QDir::cleanPath(path));
      return Client.createProject(info.fileName(), info.absoluteFilePath());
    });
  });
  choose("Configure model provider…", [this] { provider(); });
  if (!active.isEmpty() && Client.modelConfigured())
    choose("Change model for this conversation…", [this] {
      const auto state = Client.sessionModel();
      ask("Conversation model ID (empty inherits provider default)",
          field(state, "model"), [this, state](const QString &model) {
            auto overrides = state.value("overrides").toMap();
            if (model.isEmpty())
              overrides.remove("model");
            else
              overrides["model"] = model;
            return Client.updateSessionModel(
                {{"projectId", state.value("projectId")},
                 {"sessionId", state.value("sessionId")},
                 {"side", false},
                 {"overrides", overrides}});
          });
    });
}

void WorkspaceScreen::provider() {
  Current = Page::Provider;
  const auto settings = Client.modelSettings();
  ProviderValues = {field(settings, "protocol").toStdString(),
                    field(settings, "url").toStdString(),
                    field(settings, "model").toStdString(), ""};
  ProviderInputs[0]->TakeFocus();
}

void WorkspaceScreen::saveProvider() {
  // Keep advanced settings and route the key through the existing keyring path.
  auto settings = Client.modelSettings();
  const auto protocol = QString::fromStdString(ProviderValues[0]).trimmed();
  const auto endpoint = QString::fromStdString(ProviderValues[1]).trimmed();
  const auto model = QString::fromStdString(ProviderValues[2]).trimmed();
  if (field(settings, "protocol") != protocol ||
      field(settings, "url") != endpoint || field(settings, "model") != model)
    settings.remove("capabilities");
  settings["protocol"] = protocol;
  settings["url"] = endpoint;
  settings["model"] = model;
  if (Client.updateModelSettings(settings,
                                 QString::fromStdString(ProviderValues[3]),
                                 false, Client.mcpPath())) {
    chat();
    Feedback = Client.credentialBusy() ? "Saving credential…"
                                       : "Model settings saved.";
  }
}

void WorkspaceScreen::activity() {
  QStringList rows;
  const auto run = Client.contextUsage().value("run").toMap();
  if (!field(run, "id").isEmpty()) {
    rows << QString("Run %1   %2 steps   %3 tokens")
                .arg(field(run, "id"), field(run, "steps"),
                     field(run, "tokens"));
    if (!field(run, "tool").isEmpty())
      rows << QString("Tool  %1   %2 active   %3 finished   %4 failed")
                  .arg(field(run, "tool"), field(run, "activeTools"),
                       field(run, "finishedTools"), field(run, "failedTools"));
  }
  for (const auto &item : Client.progress()) {
    const auto row = item.toMap();
    rows << field(row, "label") + "  " + field(row, "state") + "\n" +
                field(row, "activity");
  }
  for (const auto &item : Client.pendingInputs()) {
    const auto row = item.toMap();
    rows << "Queued\n" + field(row, "text");
  }
  if (Current != Page::Activity)
    ReaderTop = 0;
  Current = Page::Activity;
  Title = "Activity";
  Body = rows.isEmpty() ? "No active tasks or queued messages."
                        : rows.join("\n\n");
}

void WorkspaceScreen::evidence() {
  picker("Evidence");
  QSet<QString> existing;
  auto add = [this, &existing](const QString &id, const QString &name = {}) {
    if (id.isEmpty() || existing.contains(id))
      return;
    existing.insert(id);
    choose(name.isEmpty() ? id : name + "  " + id,
           [this, id] { readEvidence(id); });
  };
  static const QRegularExpression reference("nd-evidence://([A-Za-z0-9_-]+)");
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto row = it->toMap();
    auto links = reference.globalMatch(field(row, "text"));
    while (links.hasNext())
      add(links.next().captured(1));
    for (const auto &item : row.value("context").toList())
      add(field(item.toMap(), "evidenceId"), field(item.toMap(), "title"));
  }
  const auto current = Client.evidence();
  add(field(current, "id"), field(current, "objectName"));
  // Include evidence produced by the latest run even before it is cited.
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto run = field(it->toMap(), "runId");
    if (run.isEmpty())
      continue;
    for (const auto &item : Client.execution(run)) {
      const auto record = item.toMap();
      add(field(record, "evidenceId"), field(record, "tool"));
    }
    break;
  }
  choose("Open evidence by ID…", [this] {
    ask("Evidence ID or nd-evidence URL", {}, [this](const QString &id) {
      readEvidence(id);
      return false;
    });
  });
}

void WorkspaceScreen::readEvidence(const QString &id, qint64 offset) {
  if (!Client.openEvidence(id, offset))
    return;
  const auto record = Client.evidence();
  EvidenceId = field(record, "id");
  QStringList metadata{EvidenceId, field(record, "objectName"),
                       field(record, "address"), field(record, "revision"),
                       field(record, "issue")};
  metadata.removeAll({});
  reader("Evidence", metadata.join("  ") + "\n\n" + field(record, "text"));
}

void WorkspaceScreen::approvals() {
  picker("Analysis object approvals");
  for (const auto &item : Client.analysisObjectApprovals()) {
    const auto row = item.toMap();
    choose(field(row, "path"), [this, row] {
      Current = Page::Approval;
      ApprovalId = field(row, "id");
      Title = "Allow adding this analysis object?";
      Body = field(row, "path") + "\n\nProject  " + field(row, "project") +
             "\nFrom     " + field(row, "source") + "\n\n" +
             field(row, "reason");
      ReaderTop = 0;
    });
  }
}

void WorkspaceScreen::actions() {
  picker("Commands");
  choose("F2   Workspace", [this] { workspace(); });
  choose("F3   Activity and queue", [this] { activity(); });
  choose("F4   Evidence", [this] { evidence(); });
  choose("F5   Send or queue message", [this] {
    chat();
    send(false);
  });
  choose("F6   Steer current run", [this] {
    chat();
    send(true);
  });
  choose("F7   Stop current run", [this] {
    Client.cancelRun();
    chat();
  });
  if (Client.queuePaused() && !Client.pendingInputs().isEmpty())
    choose("Resume paused queue", [this] {
      Client.resumeInputQueue();
      chat();
    });
  if (!Client.draftContext().isEmpty())
    choose("View draft attachments", [this] {
      QStringList entries;
      for (const auto &item : Client.draftContext()) {
        const auto row = item.toMap();
        QStringList lines{field(row, "kind") + "  " + field(row, "title"),
                          field(row, "path"), field(row, "evidenceId"),
                          field(row, "text")};
        lines.removeAll({});
        entries << lines.join("\n");
      }
      reader("Draft attachments", entries.join("\n\n"));
    });
  choose("F8   Analysis object approvals", [this] { approvals(); });
  choose("Configure model provider…", [this] { provider(); });
  choose("Tool access for all chats…", [this] {
    picker("Tool access · All chats");
    const std::array modes{
        std::pair{"chat-only", "Chat only · conversation and attachments"},
        std::pair{"read-only", "Read only · built-in project reads"},
        std::pair{"full", "Full access · commands, files and network"}};
    for (const auto &[key, detail] : modes)
      choose(QString(Client.toolAccess() == key ? "• " : "  ") + detail,
             [this, key] {
               if (Client.updateToolAccess(key))
                 chat();
             });
  });
  choose("F1   Keyboard help", [this] { help(); });
  choose("F10  Quit", [this] { quit(); });
}

void WorkspaceScreen::help() {
  const auto enter = BracketedPasteConfirmed
                         ? "Enter    Send or queue in chat; select in lists\n"
                         : "Enter    New line in chat; select in lists\n";
  reader(
      "Keyboard",
      QString("F2       Projects, conversations, objects and model settings\n"
              "F3       Live activity and queued messages\n"
              "F4       Read saved evidence\n"
              "F5       Send (or queue during a run)\n"
              "F6       Add the current draft to the running turn\n"
              "F7       Stop the current run\n"
              "F8       Resolve object approvals\n"
              "F10      Quit\n\n") +
          enter +
          "Ctrl-N   New line in chat\n"
          "PgUp / PgDn   Scroll the transcript or detail view\n"
          "Ctrl-P   Commands, including resume paused queue\n"
          "Esc      Return to chat");
}

void WorkspaceScreen::send(bool steer) {
  if (Ticket || QString::fromStdString(Draft).trimmed().isEmpty())
    return;
  if (!Client.connected() || Client.activeId().isEmpty()) {
    Feedback = "Open a project in Workspace to send a message.";
    return;
  }
  const auto run = Client.contextUsage().value("run").toMap();
  const auto target = steer ? field(run, "id") : QString{};
  if (steer && (!Client.running() || target.isEmpty() ||
                !run.value("canSteer").toBool())) {
    Feedback = "This turn cannot accept steering now. F5 queues the draft.";
    return;
  }
  if (steer && field(run, "objectId") != Client.selectedObjectId()) {
    Feedback =
        "The current run uses another object scope. F5 queues the draft.";
    return;
  }
  saveDraft();
  Ticket = Client.postInput(Client.selectedObjectId(), target, false);
  if (Ticket) {
    Feedback.clear();
    Follow = true;
  }
}

void WorkspaceScreen::quit() {
  if (Ticket) {
    Feedback = "Waiting for the submitted input to be acknowledged.";
    return;
  }
  saveDraft();
  bool busy = Client.running();
  const auto projects = Client.projects();
  for (const auto &project : projects)
    for (const auto &session : project.toMap().value("sessions").toList())
      busy = busy || session.toMap().value("running").toBool();
  if (Current != Page::Quit && busy) {
    Current = Page::Quit;
    return;
  }
  if (!Client.connected() || Client.prepareClose()) {
    Screen.Exit();
    return;
  }
  // The runtime cancels active jobs first and retains the writer lock until
  // their final records and pending credential writes have been saved.
  FinishClose.start();
}

std::vector<size_t> WorkspaceScreen::matches() const {
  std::vector<size_t> matching;
  for (size_t i = 0; i < Choices.size(); ++i)
    if (Choices[i].Label.contains(Filter, Qt::CaseInsensitive))
      matching.push_back(i);
  return matching;
}

Element WorkspaceScreen::transcript(int width, int rows) {
  if (TranscriptDirty || TranscriptWidth != width) {
    qsizetype first = 0;
    if (TranscriptWidth == width) {
      while (first < Messages.size() && first < WrappedMessages.size() &&
             Messages[first] == WrappedMessages[first])
        ++first;
    }
    if (static_cast<size_t>(first) < MessageOffsets.size())
      Transcript.resize(MessageOffsets[first]);
    MessageOffsets.resize(static_cast<size_t>(first));
    for (auto i = first; i < Messages.size(); ++i) {
      const auto &entry = Messages[i];
      MessageOffsets.push_back(Transcript.size());
      const auto row = entry.toMap();
      const auto role = field(row, "role");
      auto state = field(row, "status");
      if (state == "saved" || state == "succeeded")
        state.clear();
      QString by = role == "user"        ? "You"
                   : role == "assistant" ? "Harness"
                                         : role;
      if (!state.isEmpty())
        by += "  ·  " + state;
      appendLines(Transcript, by, width, true);
      appendLines(Transcript, field(row, "text"), width);
      Transcript.push_back({});
    }
    WrappedMessages = Messages;
    TranscriptDirty = false;
    TranscriptWidth = width;
  }
  int end = std::max(0, static_cast<int>(Transcript.size()) - rows);
  Top = Follow ? end : std::clamp(Top, 0, end);
  Elements body;
  for (int i = Top; i < static_cast<int>(Transcript.size()) && i < Top + rows;
       ++i) {
    const auto &line = Transcript[i];
    auto row = text(line.Text);
    body.push_back(line.Heading ? row | bold | color(Color::CyanLight) : row);
  }
  if (body.empty())
    body.push_back(text(ProjectId.isEmpty() ? "F2  Open or create a project"
                        : !Client.modelConfigured()
                            ? "F2  Configure a model provider"
                            : "Start a conversation") |
                   dim);
  return vbox(std::move(body)) | flex;
}

Element WorkspaceScreen::render() {
  const auto dims = ftxui::Terminal::Size();
  const int width = std::max(1, dims.dimx);
  const auto project = Client.activeProject();
  const auto model = field(Client.sessionModel(), "model");
  const auto object = field(Client.selectedObject(), "name");
  QString heading = field(project, "name");
  if (!field(project, "sessionTitle").isEmpty())
    heading += "  /  " + field(project, "sessionTitle");
  QString state = Client.connected() ? Client.running() ? "RUNNING" : "READY"
                                     : "DISCONNECTED";
  if (Ticket)
    state = "SENDING";
  if (!Client.analysisObjectApprovals().isEmpty())
    state += "  F8 APPROVAL";
  Elements view{hbox({text(" NeverD Harness ") | bold | color(Color::CyanLight),
                      label(heading) | flex, label(state + " ") | bold}),
                separator()};
  if (Current == Page::Chat) {
    const int editorRows = std::clamp(
        static_cast<int>(std::count(Draft.begin(), Draft.end(), '\n')) + 1, 1,
        dims.dimy < 15 ? 2 : 4);
    PageRows = std::max(1, dims.dimy - editorRows - 6 - (!Feedback.isEmpty()));
    view.push_back(transcript(width, PageRows));
    view.push_back(separator());
    QString context = model.isEmpty() ? "No model" : model;
    if (!object.isEmpty())
      context += "  ·  " + object;
    const auto attachments = Client.draftContext();
    if (!attachments.isEmpty())
      context += QString("  ·  %1 attached").arg(attachments.size());
    if (!Client.pendingInputs().isEmpty())
      context += QString("  ·  %1 queued").arg(Client.pendingInputs().size());
    if (Client.queuePaused())
      context += "  ·  queue paused";
    if (!Client.toolAccess().isEmpty())
      context += "  ·  " + Client.toolAccess();
    view.push_back(label(context) | dim);
    view.push_back(Composer->Render() | size(HEIGHT, EQUAL, editorRows));
  } else if (Current == Page::Provider) {
    view.push_back(text("Model provider") | bold);
    constexpr std::array names{
        "Protocol (responses / messages / chat-completions)", "API URL",
        "Model ID", "API key (empty keeps saved key)"};
    Elements form;
    for (size_t i = 0; i < names.size(); ++i) {
      auto name = text(names[i]);
      form.push_back(ProviderInputs[i]->Active()
                         ? name | color(Color::CyanLight) | bold
                         : name);
      form.push_back(ProviderInputs[i]->Render());
    }
    view.push_back(vbox(std::move(form)) | yframe | flex);
  } else if (Current == Page::Quit) {
    view.push_back(text("Quit and stop active work?") | bold);
    view.push_back(filler());
  } else {
    view.push_back(label(Title) | bold | color(Color::CyanLight));
    PageRows = std::max(1, dims.dimy - 6 - (!Feedback.isEmpty()));
    Elements rows;
    if (Current == Page::Picker) {
      view.push_back(
          label(Filter.isEmpty() ? "Type to filter" : "Filter  " + Filter) |
          dim);
      PageRows = std::max(1, PageRows - 1);
      const auto matching = matches();
      if (matching.empty())
        rows.push_back(
            text(Choices.empty() ? "No pending items." : "No matches.") | dim);
      const int start = std::max(0, Selected - PageRows + 1);
      for (int i = start;
           i < static_cast<int>(matching.size()) && i < start + PageRows; ++i) {
        auto row =
            label((Selected == i ? "› " : "  ") + Choices[matching[i]].Label);
        rows.push_back(Selected == i ? row | inverted : row);
      }
    } else if (Current == Page::Field) {
      rows.push_back(Entry->Render());
    } else {
      std::vector<Line> lines;
      const bool split =
          Current == Page::Reader && !EvidenceId.isEmpty() && width >= 100;
      const int bodyWidth = split ? width - width / 2 - 1 : width;
      appendLines(lines, Body, bodyWidth);
      ReaderTop = std::clamp(
          ReaderTop, 0, std::max(0, static_cast<int>(lines.size()) - PageRows));
      for (int i = ReaderTop;
           i < static_cast<int>(lines.size()) && i < ReaderTop + PageRows; ++i)
        rows.push_back(text(lines[i].Text));
      if (split) {
        auto evidencePane = vbox(std::move(rows));
        rows = {hbox({transcript(width / 2, PageRows) |
                          size(WIDTH, EQUAL, width / 2),
                      separator(), evidencePane | flex}) |
                flex};
      }
    }
    view.push_back(vbox(std::move(rows)) | flex);
  }
  if (!Feedback.isEmpty())
    view.push_back(label(Feedback) | color(Color::YellowLight));
  view.push_back(separator());
  const char *hint = "Esc Chat   PgUp/PgDn Scroll";
  switch (Current) {
  case Page::Chat:
    hint = width >= 80 ? "F2 Workspace  F3 Activity  F4 Evidence  F5 "
                         "Send/Queue  F7 Stop  Ctrl-P Commands"
                       : "F5 Send/Queue  Ctrl-P Commands  F1 Help";
    if (BracketedPasteConfirmed)
      hint = width >= 80 ? "Enter Send/Queue  Ctrl-N New line  F2 Workspace  "
                           "F4 Evidence  Ctrl-P Commands"
                         : "Enter Send  Ctrl-N New line  Ctrl-P Commands";
    break;
  case Page::Picker:
    hint = "↑↓ Choose   Enter Select   Esc Chat";
    break;
  case Page::Field:
    hint = "Enter Apply   Esc Cancel";
    break;
  case Page::Approval:
    hint = "Y Allow   N Decline   PgUp/PgDn Scroll   Esc Chat";
    break;
  case Page::Quit:
    hint = "Y Quit and stop   Esc Back";
    break;
  case Page::Provider:
    hint = "Tab Next field   F5 Save   Esc Cancel";
    break;
  case Page::Activity:
    break;
  case Page::Reader:
    if (!EvidenceId.isEmpty())
      hint =
          "PgUp/PgDn Scroll   N Next   R First   A Attach to draft   Esc Chat";
    break;
  }
  view.push_back(text(hint) | dim);
  return vbox(std::move(view));
}

bool WorkspaceScreen::handle(Event event) {
  if (event == Event::Custom)
    return true;
  if (!Pasting && (event.input() == "\x1b[?2004;1$y" ||
                   event.input() == "\x1b[?2004;3$y")) {
    BracketedPasteConfirmed = true;
    return true;
  }
  if (event.input() == "\x1b[200~") {
    Pasting = true;
    return true;
  }
  if (event.input() == "\x1b[201~") {
    Pasting = false;
    return true;
  }
  if (Pasting) {
    if (Current == Page::Picker && event.is_character()) {
      Filter += QString::fromStdString(event.character());
      Selected = 0;
      return true;
    }
    Component target = Current == Page::Chat && !Ticket ? Composer
                       : Current == Page::Field         ? Entry
                       : Current == Page::Provider      ? ProviderForm
                                                        : nullptr;
    if (target && event.is_character())
      target->OnEvent(event);
    else if (target == Composer &&
             (event == Event::Return || event == Event::CtrlJ))
      Composer->OnEvent(Event::Return);
    else if (target == Composer && event == Event::Tab)
      Composer->OnEvent(Event::Character("    "));
    return true;
  }
  if (event == Event::F10 || event == Event::CtrlQ || event == Event::CtrlC) {
    quit();
    return true;
  }
  if (event == Event::Escape) {
    FinishClose.stop();
    chat();
    return true;
  }
  if (Current == Page::Quit) {
    if (event == Event::y || event == Event::Y)
      quit();
    return true;
  }
  if (event == Event::F1) {
    chat();
    help();
    return true;
  }
  if (event == Event::CtrlP) {
    chat();
    actions();
    return true;
  }
  if (!Client.connected()) {
    if (Current == Page::Chat && event == Event::PageUp) {
      Follow = false;
      Top = std::max(0, Top - PageRows);
    } else if (Current == Page::Chat && event == Event::PageDown) {
      Top += PageRows;
    }
    return true;
  }
  if (event == Event::F2) {
    chat();
    workspace();
    return true;
  }
  if (event == Event::F3) {
    chat();
    activity();
    return true;
  }
  if (event == Event::F4) {
    chat();
    evidence();
    return true;
  }
  if (event == Event::F8) {
    chat();
    approvals();
    return true;
  }
  if (event == Event::F7 && Client.running()) {
    Client.cancelRun();
    return true;
  }
  if (Current == Page::Approval && (event == Event::y || event == Event::Y ||
                                    event == Event::n || event == Event::N)) {
    if (Client.resolveAnalysisObjectApproval(ApprovalId, event == Event::y ||
                                                             event == Event::Y))
      approvals();
    return true;
  }
  if (Current == Page::Reader || Current == Page::Activity ||
      Current == Page::Approval) {
    if (event == Event::ArrowUp)
      --ReaderTop;
    else if (event == Event::ArrowDown)
      ++ReaderTop;
    else if (event == Event::PageUp)
      ReaderTop -= PageRows;
    else if (event == Event::PageDown)
      ReaderTop += PageRows;
    else if (!EvidenceId.isEmpty() && event == Event::n) {
      const auto offset =
          Client.evidence().value("nextOffset", -1).toLongLong();
      if (offset >= 0)
        readEvidence(EvidenceId, offset);
    } else if (!EvidenceId.isEmpty() && event == Event::r)
      readEvidence(EvidenceId);
    else if (!EvidenceId.isEmpty() && event == Event::a) {
      Client.attachEvidence(EvidenceId);
      chat();
    }
    return true;
  }
  if (Current == Page::Picker) {
    if (event.is_character()) {
      Filter += QString::fromStdString(event.character());
      Selected = 0;
      return true;
    }
    if (event == Event::Backspace) {
      Filter.chop(Filter.size() > 1 && Filter.back().isLowSurrogate() ? 2 : 1);
      Selected = 0;
      return true;
    }
    const auto matching = matches();
    if (matching.empty())
      return true;
    if (event == Event::ArrowUp)
      --Selected;
    else if (event == Event::ArrowDown)
      ++Selected;
    else if (event == Event::PageUp)
      Selected -= PageRows;
    else if (event == Event::PageDown)
      Selected += PageRows;
    else if (event == Event::Home)
      Selected = 0;
    else if (event == Event::End)
      Selected = static_cast<int>(matching.size()) - 1;
    else if (event == Event::Return) {
      auto action = Choices[matching[Selected]].Select;
      action();
      return true;
    }
    Selected = std::clamp(Selected, 0, static_cast<int>(matching.size()) - 1);
    return true;
  }
  if (Current == Page::Provider) {
    if (event == Event::F5)
      saveProvider();
    else if (event == Event::Return)
      ProviderForm->OnEvent(Event::Tab);
    else
      ProviderForm->OnEvent(event);
    return true;
  }
  if (Current == Page::Field) {
    if (event == Event::Return) {
      if (AcceptField(QString::fromStdString(FieldValue).trimmed()))
        chat();
    } else
      Entry->OnEvent(event);
    return true;
  }
  if (event == Event::PageUp || event == Event::PageDown) {
    Follow = false;
    Top += event == Event::PageUp ? -PageRows : PageRows;
    Follow = Top >= static_cast<int>(Transcript.size()) - PageRows;
  } else if (event == Event::F5 || event == Event::F6 ||
             (BracketedPasteConfirmed && event == Event::Return)) {
    send(event == Event::F6);
  } else if (!Ticket && !ProjectId.isEmpty()) {
    Composer->OnEvent(event == Event::CtrlN ? Event::Return : event);
  }
  return true;
}

} // namespace

int runTerminal(WorkspaceClient &client) {
  auto screen = ftxui::ScreenInteractive::FullscreenAlternateScreen();
  screen.TrackMouse(false);
  screen.ForceHandleCtrlC(false);
  WorkspaceScreen workspace(client, screen);
  ftxui::Loop loop(&screen, workspace.component());
  // Treat Return as submit only when the terminal confirms bracketed paste.
  // Unmarked multi-line pastes on older terminals remain edits to the draft.
  std::fputs("\x1b[?2004h\x1b[?2004$p", stdout);
  std::fflush(stdout);
  QTimer input;
  QObject::connect(&input, &QTimer::timeout, &workspace, [&] {
    loop.RunOnce();
    if (loop.HasQuitted())
      QCoreApplication::quit();
  });
  input.start(16);
  const int result = QCoreApplication::exec();
  std::fputs("\x1b[?2004l", stdout);
  std::fflush(stdout);
  return client.connected() ? result : 1;
}
} // namespace neverd::harness
