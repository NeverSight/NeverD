//===- Terminal.cpp - Interactive Harness terminal front end --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Project and session navigation, live conversation, and evidence inspection.

#include "Terminal.h"

#include "TerminalLine.h"
#include "TerminalText.h"
#include "client/WorkspaceClient.h"
#include "models/ModelProfile.h"
#include "platform/Translation.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTextBoundaryFinder>
#include <QTimer>
#include <QTranslator>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <cstdio>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/component_options.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/string.hpp>
#include <ftxui/screen/terminal.hpp>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::harness {
namespace {
using namespace ftxui;

enum class Page {
  Home,
  Chat,
  Workspace,
  Picker,
  Search,
  ProviderModels,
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
struct SearchHit {
  qsizetype Message;
  qsizetype Position; // UTF-16 offset into the display text.
  bool operator==(const SearchHit &) const = default;
};

struct LocatedPassage {
  qsizetype Message;
  QString Id, Run;
  qsizetype Begin, End; // Byte offsets, as used by wrapped transcript lines.
  bool Jump;
};

enum class LineKind { Text, Question, UserHeading, ReplyHeading };

struct Line {
  std::string Text;
  LineKind Kind = LineKind::Text;
  qsizetype SourceOffset = -1;
  bool isBody() const {
    return Kind == LineKind::Text || Kind == LineKind::Question;
  }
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
                 LineKind kind = LineKind::Text) {
  qsizetype offset = 0;
  for (const auto &paragraph : plain(value, true).split('\n')) {
    auto cells = Utf8ToGlyphs(paragraph.toStdString());
    std::string line;
    int used = 0;
    auto start = offset;
    for (size_t i = 0; i < cells.size(); ++i) {
      if (cells[i].empty())
        continue;
      const int count = (i + 1 < cells.size() && cells[i + 1].empty()) ? 2 : 1;
      if (used && used + count > width) {
        lines.push_back({std::move(line), kind, start});
        start = offset;
        line.clear();
        used = 0;
      }
      offset += static_cast<qsizetype>(cells[i].size());
      line += cells[i];
      used += count;
    }
    lines.push_back({std::move(line), kind, start});
    ++offset; // Paragraph break.
  }
}

Element label(const QString &value) {
  return terminalLine(plain(value).toStdString());
}

int columns(const QString &value) { return string_width(value.toStdString()); }

// Follow the graphite reading palette in Harness GUI's Theme.qml. Keep
// separate gray steps when FTXUI rounds them to the xterm 256-color ramp.
const Color Background = Color::RGB(24, 24, 24);
const Color Question = Color::RGB(41, 41, 41);
const Color Panel = Color::RGB(48, 48, 48);
const Color Selection = Color::RGB(58, 58, 58);
const Color Rule = Color::RGB(68, 68, 68);
const Color Muted = Color::RGB(171, 171, 171);
const Color Ink = Color::RGB(233, 233, 233);
const Color Accent = Color::RGB(222, 186, 137);
const Color Gold = Terminal::ColorSupport() == Terminal::Color::Palette16
                       ? Color(Color::YellowLight)
                       : Color::RGB(236, 182, 85);
const Color Ready = Color::RGB(154, 197, 156);

constexpr int WordmarkWidth = 60;
constexpr int WordmarkHeight = 7;

Element wordmark(bool full) {
  if (!full)
    return hbox(
        {text("NeverD") | bold | color(Accent), text(" Harness") | bold});

  auto moon = vbox({
      text("    ⠠⠤⠤⣦⣤⣤⣀") | color(Muted),
      text("        ⠉⠻⣿⣷⣄") | color(Color::RGB(208, 208, 208)),
      text("          ⢹⣿⣿⡆"),
      text("          ⢸⣿⣿⡇"),
      hbox({text(" ⢀     "), text("⡄ ") | color(Gold), text("⢀⣾⣿⣿⠃")}),
      hbox({text("  ⠳⣦⣄⣀⣠"), text("⣜⢶⣝⡻") | color(Gold), text("⠿⠃")}),
      hbox({text("    ⠉⠙⠛⠛⠓"), text("⠉⠛⠓⠒") | color(Gold)}),
  });
  auto name = vbox({
      text("██▄  ██"),
      text("███▄ ██ ▄█▀▀█▄ ██   ██ ▄█▀▀█▄ ██▄██"),
      text("██ █▄██ ██▄▄██ ██   ██ ██▄▄██ ██▀"),
      text("██  ███ ██      ██ ██  ██     ██"),
      text("██   ██ ▀█▄▄█▀   ███   ▀█▄▄█▀ ██"),
  });
  auto suffix = vbox({text("█████▄"), text("██   ██"), text("██   ██"),
                      text("██   ██"), text("█████▀")}) |
                color(Accent);
  return hbox({moon, text("   "),
               vbox({hbox({name, text(" "), suffix}), text(""),
                     text("H A R N E S S") | color(Muted)})});
}

Element editStyle(InputState state) { return state.element; }

// FTXUI posts on_change after other keys from the same read. Apply edits
// synchronously so a following F5 can validate or submit the current value.
// A typed character may also overwrite one of the same byte length.
bool editInput(const Component &input, const std::string &value, Event event) {
  const auto length = value.size();
  const bool typed = event.is_character();
  input->OnEvent(std::move(event));
  return typed || length != value.size();
}

Element inputView(const Component &input, const std::string &value,
                  const QString &placeholder = {}) {
  if (!value.empty())
    return input->Render();
  auto hint = label(placeholder) | color(Muted);
  if (!input->Focused())
    return hint;
  // Anchor IME popups to the first cell. The narrow mark stays visible
  // even when a light terminal supplies a dark cursor. It is never input.
  return hbox({text("▎") | color(Accent) | focusCursorBarBlinking, hint});
}

Element menuRow(const QString &value, bool selected) {
  if (selected)
    return hbox({text(" › ") | bold | color(Accent), label(value) | bold}) |
           bgcolor(Selection);
  return hbox({text("   "), label(value)});
}

Element shortcuts(const QString &hint, int width) {
  // The translations separate actions with two or more spaces. Keep keys
  // with their actions when a narrower window cannot fit the entire row.
  Elements keys;
  int used = 0;
  for (const auto &part : hint.split("  ", Qt::SkipEmptyParts)) {
    const auto entry = part.trimmed();
    const int gap = keys.empty() ? 0 : 2 + part.startsWith(' ');
    used += gap + columns(entry);
    if (used > width && !keys.empty())
      break;
    const auto split = entry.indexOf(' ');
    keys.push_back(text(std::string(gap, ' ')));
    keys.push_back(label(entry.left(split)) | bold);
    if (split >= 0)
      keys.push_back(label(entry.mid(split)) | color(Muted));
  }
  return hbox(std::move(keys));
}

QString speakerLabel(const QString &role) {
  if (role == "user")
    return TerminalText::tr("You");
  return role == "assistant" ? QStringLiteral("NeverD") : role;
}

QString statusLabel(const QString &status) {
  if (status == "running")
    return TerminalText::tr("running");
  if (status == "failed")
    return TerminalText::tr("failed");
  if (status == "cancelled")
    return TerminalText::tr("cancelled");
  if (status == "partial")
    return TerminalText::tr("partial");
  if (status == "interrupted")
    return TerminalText::tr("interrupted");
  return status;
}

QString accessLabel(const QString &mode) {
  if (mode == "chat-only")
    return TerminalText::tr("chat-only");
  if (mode == "read-only")
    return TerminalText::tr("read-only");
  if (mode == "full")
    return TerminalText::tr("full");
  return mode;
}

class WorkspaceScreen : public QObject {
public:
  WorkspaceScreen(WorkspaceClient &client, App &screen, TerminalState &state)
      : Client(client), Screen(screen), State(state) {
    InputOption editor;
    editor.transform = editStyle;
    editor.cursor_position = &DraftCursor;
    editor.multiline = true;
    editor.on_change = {};
    Composer = Input(&Draft, "", editor);

    InputOption dialog;
    dialog.transform = editStyle;
    dialog.multiline = false;
    dialog.cursor_position = &FieldCursor;
    Entry = Input(&FieldValue, "", dialog);

    Components providerFields;
    for (size_t i = 0; i < ProviderValues.size(); ++i) {
      InputOption option;
      option.multiline = false;
      option.password = i == 3;
      option.cursor_position = &ProviderCursors[i];
      option.transform = editStyle;
      option.on_change = {};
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
      if (Current == Page::Search)
        SearchDirty = true;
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
                Feedback = TerminalText::tr(
                    "Connection lost before the receipt. Review the saved "
                    "conversation after reconnecting.");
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
            [message] { message(TerminalText::tr("Model settings saved.")); });
    connect(&client, &WorkspaceClient::modelListResolved, this,
            [this, repaint](int id, const QVariantList &models,
                            const QString &error) {
              if (Current != Page::ProviderModels || id != ModelListRequest)
                return;
              FetchingModels = false;
              if (!error.isEmpty()) {
                Current = Page::Provider;
                Feedback = error;
              } else {
                for (const auto &item : models) {
                  const auto row = item.toMap();
                  const auto model = field(row, "id");
                  const auto name = field(row, "displayName");
                  choose(name.isEmpty() || name == model
                             ? model
                             : model + "  ·  " + name,
                         [this, row, model] {
                           setProviderValue(2, model);
                           PickedModel = row;
                           returnToProvider();
                         });
                }
              }
              repaint();
            });
    syncSession();
    Messages = Client.messages();
    restoreDraft();
    if (Client.activeId().isEmpty())
      workspace();
  }

  Component component() {
    // Forward events only to the input visible on the current page. This
    // keeps project paths and credentials out of the chat draft.
    auto view = Renderer(
        [this] { return render() | color(Ink) | bgcolor(Background); });
    return CatchEvent(view, [this](Event event) { return handle(event); });
  }

private:
  WorkspaceClient &Client;
  App &Screen;
  TerminalState &State;
  Page Current = Page::Chat;
  Component Composer, Entry, ProviderForm;
  std::array<Component, 4> ProviderInputs;
  std::array<std::string, 4> ProviderValues;
  std::array<int, 4> ProviderCursors{};
  QVariantMap PickedModel;
  int ModelListRequest = 0;
  bool FetchingModels = false, ReplaceDefaultUrl = false;
  std::string Draft, FieldValue;
  int DraftCursor = 0, FieldCursor = 0;
  QString ProjectId, SessionId, Feedback, Title, Body, ApprovalId, EvidenceId;
  QList<qint64> EvidenceOffsets;
  qint64 EvidenceNext = -1;
  QString WrappedReaderBody;
  std::vector<Line> ReaderLines;
  int ReaderWidth = 0;
  QTimer SaveDraft, FinishClose;
  qint64 Ticket = 0;
  bool Pasting = false, BracketedPasteConfirmed = false, PasteAfterCR = false;
  QVariantList Messages, WrappedMessages;
  std::vector<size_t> MessageOffsets;
  QString Filter, SearchedFor;
  QStringList SearchBodies;
  std::vector<SearchHit> SearchHits;
  std::optional<LocatedPassage> Located;
  bool SearchDirty = false;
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
  void editDraft(Event event) {
    if (editInput(Composer, Draft, std::move(event)))
      SaveDraft.start();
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
    Located.reset();
    SaveDraft.stop();
    Follow = true;
    restoreDraft();
    Feedback.clear();
    const auto key = qMakePair(ProjectId, SessionId);
    auto drafts = State.interruptedDrafts.find(key);
    if (drafts != State.interruptedDrafts.end()) {
      drafts.value().removeAll(QString::fromStdString(Draft));
      if (drafts.value().isEmpty())
        State.interruptedDrafts.erase(drafts);
      else
        Feedback = TerminalText::tr("Reconnected. Review the conversation and "
                                    "recover interrupted input in Ctrl-P.");
    }
    Messages = Client.messages();
    TranscriptDirty = true;
  }
  void chat() {
    stopModelList();
    syncSession();
    if (Current == Page::Search) {
      SearchBodies.clear();
      SearchHits.clear();
    }
    Current = Page::Chat;
    setProviderValue(3, {});
    EvidenceId.clear();
    if (ProjectId.isEmpty() && Client.connected())
      workspace();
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
  void setProviderValue(size_t index, const QString &value) {
    ProviderValues[index] = value.toStdString();
    // FTXUI edits by UTF-8 byte offset. An offset valid for the previous
    // value can fall inside a multibyte character in the replacement.
    ProviderCursors[index] = static_cast<int>(ProviderValues[index].size());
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

  bool listPage() const {
    return Current == Page::Home || Current == Page::Workspace ||
           Current == Page::Picker || Current == Page::ProviderModels ||
           Current == Page::Search;
  }
  std::vector<size_t> matches() const;
  void search();
  void updateSearch();
  QString searchLabel(int index, int width) const;
  void locate(int index);
  Element transcript(int width, int rows);
  Element home(int width, int height);
  Element conversation(int width, int height, bool setup);
  Element pickerView(int width, int height);
  Element readerView(int width, int height);
  Element providerView(int width, int height);
  Element setupHint(int width) const;
  bool needsSetup() const;
  void workspace();
  void activity();
  void evidence(const QString &run = {});
  void evidenceTurns();
  void readEvidence(const QString &id, qint64 offset = 0);
  void wrapReader(int width);
  void approvals();
  void actions();
  void languages();
  void reconnect() {
    State.directory = field(Client.activeProject(), "directory");
    State.project = ProjectId;
    State.session = SessionId;
    State.reconnect = true;
    const auto input = QString::fromStdString(Draft);
    if (!input.isEmpty()) {
      auto &drafts = State.interruptedDrafts[{ProjectId, SessionId}];
      if (!drafts.contains(input))
        drafts.append(input);
    }
    Screen.Exit();
  }
  void provider();
  void editProvider(Event event);
  void browseModels();
  void stopModelList();
  void returnToProvider();
  void saveProvider();
  void help();
  void send(bool steer);
  void quit();
  Element render();
  bool handle(Event event);
  bool handleList(Event event);
};

void WorkspaceScreen::workspace() {
  saveDraft();
  picker(TerminalText::tr("Workspace"));
  const auto project = Client.activeProject();
  const auto active = Client.activeId();
  Current = active.isEmpty() ? Page::Home : Page::Workspace;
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
      name = TerminalText::tr("Conversation ") + field(session, "number");
    choose((id == SessionId ? "• " : "  ") + name, [this, active, id] {
      if (Client.selectSession(active, id))
        chat();
    });
  }
  if (!active.isEmpty())
    choose(TerminalText::tr("+ New conversation"), [this, active] {
      if (Client.createSession(active))
        chat();
    });
  if (!active.isEmpty())
    choose(TerminalText::tr("Object   Whole project"), [this] {
      Client.selectObject({});
      chat();
    });
  for (const auto &item : project.value("objects").toList()) {
    const auto object = item.toMap();
    const auto id = field(object, "id");
    choose(TerminalText::tr("Object   ") + field(object, "name"), [this, id] {
      Client.selectObject(id);
      chat();
    });
  }
  if (!active.isEmpty())
    choose(TerminalText::tr("+ Add analysis object…"), [this] {
      ask(TerminalText::tr("Analysis object path"), {},
          [this](const QString &path) {
            if (path.isEmpty()) {
              Feedback = TerminalText::tr("Enter a file path.");
              return false;
            }
            Client.addObject(QFileInfo(path).absoluteFilePath());
            return true;
          });
    });
  for (const auto &item : projects) {
    const auto row = item.toMap();
    const auto id = field(row, "id");
    choose(TerminalText::tr("Project  ") + field(row, "name"), [this, id] {
      if (Client.selectProject(id))
        chat();
    });
  }
  choose(TerminalText::tr("Open project directory…"), [this] {
    ask(TerminalText::tr("Existing project directory"), {},
        [this](const QString &path) {
          if (path.isEmpty()) {
            Feedback = TerminalText::tr("Enter a project directory.");
            return false;
          }
          return Client.openProject(QFileInfo(path).absoluteFilePath());
        });
  });
  choose(TerminalText::tr("Create project in directory…"), [this] {
    ask(TerminalText::tr("Directory for new project"), {},
        [this](const QString &path) {
          if (path.isEmpty()) {
            Feedback = TerminalText::tr("Enter a project directory.");
            return false;
          }
          const QFileInfo info(QDir::cleanPath(path));
          return Client.createProject(info.fileName(), info.absoluteFilePath());
        });
  });
  choose(TerminalText::tr("Configure model provider…"), [this] { provider(); });
  choose(TerminalText::tr("Interface language…") + "  ·  Ctrl-L",
         [this] { languages(); });
  if (!active.isEmpty() && Client.modelConfigured())
    choose(TerminalText::tr("Change model for this conversation…"), [this] {
      const auto state = Client.sessionModel();
      ask(TerminalText::tr(
              "Conversation model ID (empty inherits provider default)"),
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

bool WorkspaceScreen::needsSetup() const {
  const auto settings = Client.modelSettings();
  return field(settings, "url").trimmed().isEmpty() ||
         field(settings, "model").trimmed().isEmpty();
}

void WorkspaceScreen::provider() {
  Current = Page::Provider;
  Feedback.clear();
  PickedModel.clear();
  const auto settings = Client.modelSettings();
  setProviderValue(0, field(settings, "protocol"));
  setProviderValue(1, field(settings, "url"));
  setProviderValue(2, field(settings, "model"));
  setProviderValue(3, {});
  // A fresh store includes a suggested URL. Typing or pasting an endpoint
  // replaces that selection. Tab accepts it without changing the profile.
  ReplaceDefaultUrl = !Client.modelConfigured() &&
                      !settings.value("hasKey").toBool() &&
                      field(settings, "url") == ModelProfile{}.BaseUrl;
  const auto first = ReplaceDefaultUrl || ProviderValues[1].empty() ? 1
                     : ProviderValues[2].empty()                    ? 2
                                                                    : 0;
  ProviderInputs[first]->TakeFocus();
}

void WorkspaceScreen::editProvider(Event event) {
  if (event == Event::ArrowUp)
    event = Event::TabReverse;
  else if (event == Event::Return || event == Event::ArrowDown)
    event = Event::Tab;
  if (event == Event::Tab || event == Event::TabReverse) {
    ProviderForm->OnEvent(event);
    return;
  }
  const auto index = static_cast<size_t>(ProviderForm->ActiveChild()->Index());
  const bool replace = index == 1 && std::exchange(ReplaceDefaultUrl, false);
  if (event == Event::CtrlU ||
      (replace && (event.is_character() || event == Event::Backspace ||
                   event == Event::Delete))) {
    setProviderValue(index, {});
    if (event.is_character())
      ProviderForm->OnEvent(event);
  } else if (index == 0 &&
             (event == Event::ArrowLeft || event == Event::ArrowRight)) {
    static const QStringList protocols{"responses", "chat-completions",
                                       "messages"};
    const auto current =
        protocols.indexOf(QString::fromStdString(ProviderValues[0]));
    const auto step = event == Event::ArrowRight ? 1 : -1;
    setProviderValue(
        0, protocols[(current + step + protocols.size()) % protocols.size()]);
  } else if (!editInput(ProviderForm, ProviderValues[index],
                        std::move(event))) {
    return;
  }
  if (index != 3)
    PickedModel.clear();
  Feedback.clear();
}

void WorkspaceScreen::browseModels() {
  if (QString::fromStdString(ProviderValues[1]).trimmed().isEmpty()) {
    Feedback = TerminalText::tr("Enter the API URL before browsing models.");
    ProviderInputs[1]->TakeFocus();
    return;
  }
  picker(TerminalText::tr("Provider models"));
  Current = Page::ProviderModels;
  Feedback.clear();
  FetchingModels = true;
  const QVariantMap server{
      {"protocol", QString::fromStdString(ProviderValues[0]).trimmed()},
      {"url", QString::fromStdString(ProviderValues[1]).trimmed()},
      {"anthropicVersion", Client.modelSettings().value("anthropicVersion")}};
  Client.requestModelList(++ModelListRequest, server,
                          QString::fromStdString(ProviderValues[3]), false);
}

void WorkspaceScreen::stopModelList() {
  if (FetchingModels && Client.connected())
    Client.cancelModelList();
  FetchingModels = false;
}

void WorkspaceScreen::returnToProvider() {
  stopModelList();
  Current = Page::Provider;
  ProviderInputs[2]->TakeFocus();
}

void WorkspaceScreen::saveProvider() {
  // Keep advanced settings and route the key through the existing keyring path.
  auto settings = Client.modelSettings();
  const auto protocol = QString::fromStdString(ProviderValues[0]).trimmed();
  const auto endpoint = QString::fromStdString(ProviderValues[1]).trimmed();
  const auto model = QString::fromStdString(ProviderValues[2]).trimmed();
  if (endpoint.isEmpty() || model.isEmpty()) {
    Feedback =
        endpoint.isEmpty() && model.isEmpty()
            ? TerminalText::tr("Enter the API URL and model ID.")
        : endpoint.isEmpty()
            ? TerminalText::tr("Enter the API URL.")
            : TerminalText::tr("Enter a model ID or press F3 to choose one.");
    ProviderInputs[endpoint.isEmpty() ? 1 : 2]->TakeFocus();
    return;
  }
  const bool changed = field(settings, "protocol") != protocol ||
                       field(settings, "url") != endpoint ||
                       field(settings, "model") != model;
  if (changed)
    settings.remove("capabilities");
  const auto capabilities = PickedModel.value("capabilities").toMap();
  if (!PickedModel.isEmpty())
    settings["capabilities"] = capabilities;
  const int advertised = PickedModel.value("contextTokens").toInt();
  if (settings.value("useModelDefaults").toBool() &&
      (changed || !PickedModel.isEmpty())) {
    const auto defaults =
        Client.modelDefaults(model, QUrl(endpoint), advertised,
                             capabilities.value("max_output_tokens").toInt());
    settings["useModelDefaults"] = defaults.value("known");
    settings["contextTokens"] = defaults.value("contextTokens");
    settings["outputTokens"] = defaults.value("outputTokens");
  } else if (settings.value("followModelContext").toBool() && advertised > 0) {
    settings["contextTokens"] = advertised;
  }
  settings["protocol"] = protocol;
  settings["url"] = endpoint;
  settings["model"] = model;
  if (Client.updateModelSettings(settings,
                                 QString::fromStdString(ProviderValues[3]),
                                 false, Client.mcpPath())) {
    chat();
    Feedback = Client.credentialBusy()
                   ? TerminalText::tr("Saving credential…")
                   : TerminalText::tr("Model settings saved.");
  }
}

void WorkspaceScreen::activity() {
  QStringList rows;
  const auto run = Client.contextUsage().value("run").toMap();
  if (!field(run, "id").isEmpty()) {
    rows << TerminalText::tr("Run %1   %2 steps   %3 tokens")
                .arg(field(run, "id"), field(run, "steps"),
                     field(run, "tokens"));
    if (!field(run, "tool").isEmpty())
      rows << TerminalText::tr("Tool  %1   %2 active   %3 finished   %4 failed")
                  .arg(field(run, "tool"), field(run, "activeTools"),
                       field(run, "finishedTools"), field(run, "failedTools"));
  }
  for (const auto &item : Client.progress()) {
    const auto row = item.toMap();
    rows << field(row, "label") + "  " + statusLabel(field(row, "state")) +
                "\n" + field(row, "activity");
  }
  for (const auto &item : Client.pendingInputs()) {
    const auto row = item.toMap();
    rows << TerminalText::tr("Queued\n") + field(row, "text");
  }
  if (Current != Page::Activity)
    ReaderTop = 0;
  Current = Page::Activity;
  Title = TerminalText::tr("Activity");
  Body = rows.isEmpty()
             ? TerminalText::tr("No active tasks or queued messages.")
             : rows.join("\n\n");
}

void WorkspaceScreen::evidenceTurns() {
  picker(TerminalText::tr("Choose an earlier reply"));
  QString question;
  QSet<QString> seen;
  int turn = 0;
  for (const auto &item : Messages) {
    const auto row = item.toMap();
    if (field(row, "role") == "user") {
      question = field(row, "text").simplified();
      ++turn;
    }
    const auto run = field(row, "runId");
    if (field(row, "role") != "assistant" || run.isEmpty() ||
        seen.contains(run))
      continue;
    seen.insert(run);
    const auto excerpt =
        question.isEmpty() ? field(row, "text").simplified() : question;
    choose(TerminalText::tr("Turn %1  ·  %2")
               .arg(turn)
               .arg(excerpt.isEmpty() ? run : excerpt),
           [this, run] { evidence(run); });
  }
  std::reverse(Choices.begin(), Choices.end());
}

void WorkspaceScreen::evidence(const QString &run) {
  picker(run.isEmpty() ? TerminalText::tr("Evidence")
                       : TerminalText::tr("Evidence from this reply"));
  QStringList order;
  QHash<QString, QStringList> descriptions;
  // Preserve citation order and enrich the same row when the runtime has
  // a tool name or attached object for an ID already cited in prose.
  auto add = [&](const QString &id, const QString &description = {}) {
    if (id.isEmpty())
      return;
    if (!descriptions.contains(id))
      order.append(id);
    auto &names = descriptions[id];
    if (!description.isEmpty() && !names.contains(description))
      names.append(description);
  };
  QString latest;
  QSet<QString> runs;
  static const QRegularExpression reference(
      R"((?:\[([^\]\r\n]+)\]\()?nd-evidence://([A-Za-z0-9_-]+))");
  // User attachments belong to the immediately following reply. Some saved
  // user messages have no run ID of their own.
  QString nextReply;
  for (auto it = Messages.crbegin(); it != Messages.crend(); ++it) {
    const auto row = it->toMap();
    const auto role = field(row, "role");
    const auto id = field(row, "runId");
    if (role == "assistant") {
      nextReply = id;
      if (!id.isEmpty()) {
        runs.insert(id);
        if (latest.isEmpty())
          latest = id;
      }
    }
    const bool belongs = id == run || (role == "user" && nextReply == run);
    if (role == "user")
      nextReply.clear();
    if (!run.isEmpty() && !belongs)
      continue;
    auto links = reference.globalMatch(field(row, "text"));
    while (links.hasNext()) {
      const auto match = links.next();
      const auto citation = match.captured(1);
      add(match.captured(2),
          citation.isEmpty() ? QString{} : "[" + citation + "]");
    }
    for (const auto &item : row.value("context").toList())
      add(field(item.toMap(), "evidenceId"), field(item.toMap(), "title"));
  }
  if (run.isEmpty()) {
    const auto current = Client.evidence();
    add(field(current, "id"), field(current, "objectName"));
  }
  const QString target = run.isEmpty() ? latest : run;
  if (!target.isEmpty())
    for (const auto &item : Client.execution(target)) {
      const auto record = item.toMap();
      add(field(record, "evidenceId"), field(record, "name"));
    }
  for (const auto &id : order) {
    const auto names = descriptions.value(id);
    choose(names.isEmpty() ? id : names.join(" · ") + "  " + id,
           [this, id] { readEvidence(id); });
  }
  if (!run.isEmpty()) {
    if (order.isEmpty())
      Feedback = TerminalText::tr("This reply has no saved evidence.");
    choose(TerminalText::tr("Choose another reply…"), [this] {
      Feedback.clear();
      evidenceTurns();
    });
    return;
  }
  if (runs.size() > 1)
    choose(TerminalText::tr("Evidence from an earlier reply…"),
           [this] { evidenceTurns(); });
  choose(TerminalText::tr("Open evidence by ID…"), [this] {
    ask(TerminalText::tr("Evidence ID or nd-evidence URL"), {},
        [this](const QString &id) {
          readEvidence(id);
          return false;
        });
  });
}

void WorkspaceScreen::readEvidence(const QString &id, qint64 offset) {
  if (!Client.openEvidence(id, offset))
    return;
  const auto record = Client.evidence();
  const QString opened = field(record, "id");
  const auto start = record.value("offset").toLongLong();
  EvidenceNext = record.value("nextOffset").toLongLong();
  // The runtime may extend a page past the nominal size to complete UTF-8.
  // Only its returned cursors identify a previous page's start.
  if (opened != EvidenceId || start == 0)
    EvidenceOffsets.clear();
  while (!EvidenceOffsets.isEmpty() && EvidenceOffsets.last() >= start)
    EvidenceOffsets.removeLast();
  EvidenceOffsets.append(start);
  EvidenceId = opened;
  QStringList source{field(record, "objectName"), field(record, "address")};
  const auto revision = field(record, "revision");
  if (!revision.isEmpty())
    source << TerminalText::tr("Revision %1").arg(revision);
  source.removeAll({});
  QStringList metadata{source.join("  ·  "), "ID  " + EvidenceId,
                       field(record, "issue")};
  metadata.removeAll({});
  const QString page = field(record, "text");
  const auto end =
      EvidenceNext >= 0 ? EvidenceNext : start + page.toUtf8().size();
  QString range = page.isEmpty()
                      ? TerminalText::tr("Empty record")
                      : TerminalText::tr("Bytes %1–%2").arg(start + 1).arg(end);
  if (EvidenceNext < 0)
    range = TerminalText::tr("Last page") + " · " + range;
  reader(TerminalText::tr("Evidence") + " · " + range,
         metadata.join('\n') + "\n\n" + page);
}

void WorkspaceScreen::wrapReader(int width) {
  const bool sameBody = WrappedReaderBody == Body;
  if (width == ReaderWidth && sameBody)
    return;
  qsizetype anchor = -1;
  if (sameBody && ReaderTop >= 0 &&
      static_cast<size_t>(ReaderTop) < ReaderLines.size())
    anchor = ReaderLines[ReaderTop].SourceOffset;
  ReaderLines.clear();
  appendLines(ReaderLines, Body, width);
  WrappedReaderBody = Body;
  ReaderWidth = width;
  if (anchor >= 0) {
    const auto end =
        std::upper_bound(ReaderLines.begin(), ReaderLines.end(), anchor,
                         [](qsizetype offset, const Line &line) {
                           return offset < line.SourceOffset;
                         });
    ReaderTop = static_cast<int>(end - ReaderLines.begin()) - 1;
  }
}

void WorkspaceScreen::approvals() {
  picker(TerminalText::tr("Analysis object approvals"));
  for (const auto &item : Client.analysisObjectApprovals()) {
    const auto row = item.toMap();
    choose(field(row, "path"), [this, row] {
      Current = Page::Approval;
      ApprovalId = field(row, "id");
      Title = TerminalText::tr("Allow adding this analysis object?");
      Body = field(row, "path") + TerminalText::tr("\n\nProject  ") +
             field(row, "project") + TerminalText::tr("\nFrom     ") +
             field(row, "source") + "\n\n" + field(row, "reason");
      ReaderTop = 0;
    });
  }
}

void WorkspaceScreen::languages() {
  picker(TerminalText::tr("Language for this session"));
  const auto current = interfaceLanguage();
  const auto add = [this, &current](const QString &code, const QString &name) {
    if (code == current)
      Selected = static_cast<int>(Choices.size());
    const auto caption =
        (code == current ? "• " : "  ") + name + "  ·  " + code;
    choose(caption, [this, code] {
      TerminalText::installLanguage(code);
      Client.setLanguage(interfaceLanguage());
      TranscriptWidth = 0; // Rewrap the translated speaker and status labels.
      Feedback.clear();
      chat();
    });
  };
#define NEVERD_LANGUAGE(Code, SelfName)                                        \
  add(QStringLiteral(Code), QStringLiteral(SelfName));
#include "Languages.def"
}

void WorkspaceScreen::actions() {
  picker(TerminalText::tr("Commands"));
  const auto key = qMakePair(ProjectId, SessionId);
  const auto interrupted = State.interruptedDrafts.value(key);
  for (const auto &input : interrupted) {
    const QString excerpt = interrupted.size() > 1
                                ? "  ·  " + input.simplified().left(64)
                                : QString{};
    choose(TerminalText::tr("View interrupted input") + excerpt, [this, input] {
      reader(TerminalText::tr("Interrupted input"), input);
    });
    if (Draft.empty() && !Ticket)
      choose(TerminalText::tr("Restore interrupted input to empty draft") +
                 excerpt,
             [this, key, input] {
               if (key != qMakePair(ProjectId, SessionId) || !Draft.empty() ||
                   Ticket)
                 return;
               Draft = input.toStdString();
               DraftCursor = static_cast<int>(Draft.size());
               auto &drafts = State.interruptedDrafts[key];
               drafts.removeAll(input);
               if (drafts.isEmpty())
                 State.interruptedDrafts.remove(key);
               saveDraft();
               Feedback.clear();
               chat();
             });
  }
  choose(TerminalText::tr("Ctrl-F   Find in conversation"),
         [this] { search(); });
  choose(TerminalText::tr("F2   Workspace"), [this] { workspace(); });
  choose(TerminalText::tr("F3   Activity and queue"), [this] { activity(); });
  choose(TerminalText::tr("F4   Evidence"), [this] { evidence(); });
  choose(TerminalText::tr("F5   Send or queue message"), [this] {
    chat();
    send(false);
  });
  choose(TerminalText::tr("F6   Steer current run"), [this] {
    chat();
    send(true);
  });
  choose(TerminalText::tr("F7   Stop current run"), [this] {
    Client.cancelRun();
    chat();
  });
  if (Client.queuePaused() && !Client.pendingInputs().isEmpty())
    choose(TerminalText::tr("Resume paused queue"), [this] {
      Client.resumeInputQueue();
      chat();
    });
  if (!Client.draftContext().isEmpty()) {
    choose(TerminalText::tr("View draft attachments"), [this] {
      QStringList entries;
      for (const auto &item : Client.draftContext()) {
        const auto row = item.toMap();
        QStringList lines{field(row, "kind") + "  " + field(row, "title"),
                          field(row, "path"), field(row, "evidenceId"),
                          field(row, "text")};
        lines.removeAll({});
        entries << lines.join("\n");
      }
      reader(TerminalText::tr("Draft attachments"), entries.join("\n\n"));
    });
    choose(TerminalText::tr("Remove a draft attachment…"), [this] {
      picker(TerminalText::tr("Choose the attachment to remove"));
      for (const auto &item : Client.draftContext()) {
        const auto row = item.toMap();
        const QString name =
            field(row, "title") + "  " + field(row, "evidenceId");
        choose(name.trimmed().isEmpty() ? field(row, "kind") : name,
               [this, item] {
                 const auto index = Client.draftContext().indexOf(item);
                 if (index >= 0)
                   Client.removeContext(static_cast<int>(index), false);
                 chat();
               });
      }
    });
  }
  choose(TerminalText::tr("F8   Analysis object approvals"),
         [this] { approvals(); });
  choose(TerminalText::tr("F9   Configure model provider…"),
         [this] { provider(); });
  choose(TerminalText::tr("Tool access for all chats…"), [this] {
    picker(TerminalText::tr("Tool access · All chats"));
    const std::array modes{
        std::pair{"chat-only",
                  TerminalText::tr("Chat only · conversation and attachments")},
        std::pair{"read-only",
                  TerminalText::tr("Read only · built-in project reads")},
        std::pair{"full", TerminalText::tr(
                              "Full access · commands, files and network")}};
    for (const auto &[key, detail] : modes)
      choose(QString(Client.toolAccess() == key ? "• " : "  ") + detail,
             [this, key] {
               if (Client.updateToolAccess(key))
                 chat();
             });
  });
  choose("Ctrl-L  " + TerminalText::tr("Interface language…"),
         [this] { languages(); });
  choose(TerminalText::tr("F1   Keyboard help"), [this] { help(); });
  choose(TerminalText::tr("F10  Quit"), [this] { quit(); });
}

void WorkspaceScreen::help() {
  const auto enter =
      BracketedPasteConfirmed
          ? TerminalText::tr(
                "Enter    Send or queue in chat; select in lists\n")
          : TerminalText::tr("Enter    New line in chat; select in lists\n");
  reader(TerminalText::tr("Keyboard"),
         TerminalText::tr(
             "F2       Projects, conversations, objects and model settings\n"
             "F3       Live activity and queued messages\n"
             "F4       Read saved evidence\n"
             "F5       Send (or queue during a run)\n"
             "F6       Add the current draft to the running turn\n"
             "F7       Stop the current run\n"
             "F8       Resolve object approvals\n"
             "F9       Set the API URL, model and key\n"
             "F10      Quit\n\n") +
             enter + TerminalText::tr("Ctrl-F   Find in conversation\n") +
             "Ctrl-L   " + TerminalText::tr("Interface language…") + "\n" +
             TerminalText::tr(
                 "Ctrl-N   New line in chat\n"
                 "PgUp / PgDn   Scroll the transcript or detail view\n"
                 "Ctrl-P   Commands, including resume paused queue\n"
                 "Esc      Go back"));
}

void WorkspaceScreen::send(bool steer) {
  if (Ticket || QString::fromStdString(Draft).trimmed().isEmpty())
    return;
  if (!Client.connected() || Client.activeId().isEmpty()) {
    Feedback =
        TerminalText::tr("Open a project in Workspace to send a message.");
    return;
  }
  if (needsSetup()) {
    saveDraft();
    provider();
    Feedback = TerminalText::tr(
        "Draft kept. Save your settings, then send when ready.");
    return;
  }
  const auto run = Client.contextUsage().value("run").toMap();
  const auto target = steer ? field(run, "id") : QString{};
  if (steer && (!Client.running() || target.isEmpty() ||
                !run.value("canSteer").toBool())) {
    Feedback = TerminalText::tr(
        "This turn cannot accept steering now. F5 queues the draft.");
    return;
  }
  if (steer && field(run, "objectId") != Client.selectedObjectId()) {
    Feedback = TerminalText::tr(
        "The current run uses another object scope. F5 queues the draft.");
    return;
  }
  saveDraft();
  Ticket = Client.postInput(Client.selectedObjectId(), target, false);
  if (Ticket) {
    Feedback.clear();
    Located.reset();
    Follow = true;
  }
}

void WorkspaceScreen::quit() {
  if (Ticket) {
    Feedback =
        TerminalText::tr("Waiting for the submitted input to be acknowledged.");
    return;
  }
  saveDraft();
  bool busy = Client.running();
  const auto projects = Client.projects();
  for (const auto &project : projects)
    for (const auto &session : project.toMap().value("sessions").toList())
      busy = busy || session.toMap().value("running").toBool();
  const bool unrecovered = !State.interruptedDrafts.isEmpty() ||
                           (!Client.connected() && !Draft.empty());
  if (Current != Page::Quit && (busy || unrecovered)) {
    Title = busy ? TerminalText::tr("Quit and stop active work?")
                 : TerminalText::tr("Quit the workspace?");
    Body = unrecovered
               ? TerminalText::tr("Interrupted input will be discarded.")
               : QString{};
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

void WorkspaceScreen::search() {
  picker(TerminalText::tr("Find in conversation"));
  Current = Page::Search;
  SearchDirty = true;
  SearchedFor.clear();
}

void WorkspaceScreen::updateSearch() {
  if (!SearchDirty && SearchedFor == Filter)
    return;
  std::optional<SearchHit> keep;
  if (Filter == SearchedFor && Selected >= 0 &&
      static_cast<size_t>(Selected) < SearchHits.size())
    keep = SearchHits[Selected];
  if (SearchDirty) {
    SearchBodies.clear();
    SearchBodies.reserve(Messages.size());
    for (const auto &item : Messages)
      SearchBodies.append(plain(field(item.toMap(), "text"), true));
    SearchDirty = false;
  }
  SearchedFor = Filter;
  SearchHits.clear();
  Selected = 0;
  if (Filter.isEmpty())
    return;
  // Newer messages first, occurrences in reading order within each message.
  for (qsizetype message = SearchBodies.size(); message-- > 0;) {
    const auto &body = SearchBodies[message];
    qsizetype from = 0;
    for (;;) {
      const auto position = body.indexOf(Filter, from, Qt::CaseInsensitive);
      if (position < 0)
        break;
      const SearchHit hit{message, position};
      if (keep && hit == *keep)
        Selected = static_cast<int>(SearchHits.size());
      SearchHits.push_back(hit);
      from = position + Filter.size();
    }
  }
}

QString WorkspaceScreen::searchLabel(int index, int width) const {
  const auto hit = SearchHits[index];
  const auto &body = SearchBodies[hit.Message];
  // Leave room for the match in narrow terminals, including double-width text.
  qsizetype begin = hit.Position;
  for (int i = 0; i < 8 && begin > 0 && body[begin - 1] != '\n'; ++i) {
    --begin;
    if (body[begin].isLowSurrogate() && begin > 0)
      --begin;
  }
  const auto role = field(Messages[hit.Message].toMap(), "role");
  return speakerLabel(role) + "  " +
         (begin && body[begin - 1] != '\n' ? QStringLiteral("…") : QString{}) +
         body.mid(begin, 8 + Filter.size() + width).simplified();
}

void WorkspaceScreen::locate(int index) {
  const auto hit = SearchHits[index];
  const auto row = Messages[hit.Message].toMap();
  auto run = field(row, "runId");
  if (run.isEmpty() && field(row, "role") == "user") {
    for (auto i = hit.Message + 1; i < Messages.size(); ++i) {
      const auto next = Messages[i].toMap();
      if (field(next, "role") == "user")
        break;
      if (field(next, "role") == "assistant") {
        run = field(next, "runId");
        break;
      }
    }
  }
  const QStringView body(SearchBodies[hit.Message]);
  const auto begin = body.left(hit.Position).toUtf8().size();
  const auto end =
      begin + body.mid(hit.Position, Filter.size()).toUtf8().size();
  Located =
      LocatedPassage{hit.Message, field(row, "id"), run, begin, end, true};
  Follow = false;
  chat();
}

std::vector<size_t> WorkspaceScreen::matches() const {
  std::vector<size_t> matching;
  for (size_t i = 0; i < Choices.size(); ++i)
    if (Choices[i].Label.contains(Filter, Qt::CaseInsensitive))
      matching.push_back(i);
  return matching;
}

Element WorkspaceScreen::transcript(int width, int rows) {
  const int margin = width >= 60 ? 2 : 0;
  width -= 2 * margin;
  if (TranscriptDirty || TranscriptWidth != width) {
    // Preserve the first visible passage when resizing or opening split
    // evidence.
    int anchorMessage = -1;
    qsizetype anchorOffset = -1;
    LineKind anchorKind = LineKind::Text;
    if (!Follow && TranscriptWidth != width && Top >= 0 &&
        static_cast<size_t>(Top) < Transcript.size() &&
        !MessageOffsets.empty()) {
      anchorMessage =
          static_cast<int>(std::upper_bound(MessageOffsets.begin(),
                                            MessageOffsets.end(),
                                            static_cast<size_t>(Top)) -
                           MessageOffsets.begin()) -
          1;
      anchorOffset = Transcript[Top].SourceOffset;
      anchorKind = Transcript[Top].Kind;
    }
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
      auto by = speakerLabel(role);
      if (!state.isEmpty())
        by += "  ·  " + statusLabel(state);
      const bool user = role == "user";
      appendLines(Transcript, by, width,
                  user ? LineKind::UserHeading : LineKind::ReplyHeading);
      appendLines(Transcript, field(row, "text"), width,
                  user ? LineKind::Question : LineKind::Text);
      Transcript.push_back({});
    }
    if (anchorMessage >= 0 && anchorMessage < Messages.size() &&
        Messages[anchorMessage] == WrappedMessages[anchorMessage]) {
      const auto begin = MessageOffsets[anchorMessage];
      const auto end =
          static_cast<size_t>(anchorMessage + 1) < MessageOffsets.size()
              ? MessageOffsets[anchorMessage + 1]
              : Transcript.size();
      Top = static_cast<int>(anchorOffset < 0 ? end - 1 : begin);
      for (auto i = begin; anchorOffset >= 0 && i < end; ++i) {
        const auto &line = Transcript[i];
        if (line.Kind == anchorKind && line.SourceOffset >= 0 &&
            line.SourceOffset <= anchorOffset)
          Top = static_cast<int>(i);
      }
    }
    WrappedMessages = Messages;
    TranscriptDirty = false;
    TranscriptWidth = width;
  }
  size_t locatedBegin = 0, locatedEnd = 0;
  if (Located) {
    const auto index = Located->Message;
    if (index >= Messages.size() ||
        field(Messages[index].toMap(), "id") != Located->Id) {
      Located.reset();
    } else {
      locatedBegin = MessageOffsets[index];
      locatedEnd = index + 1 < Messages.size() ? MessageOffsets[index + 1]
                                               : Transcript.size();
      if (Located->Jump) {
        Located->Jump = false;
        for (auto i = locatedBegin; i < locatedEnd; ++i) {
          const auto &line = Transcript[i];
          if (line.isBody() && line.SourceOffset >= 0 &&
              line.SourceOffset <= Located->Begin)
            Top = static_cast<int>(i);
        }
      }
    }
  }
  int end = std::max(0, static_cast<int>(Transcript.size()) - rows);
  Top = Follow ? end : std::clamp(Top, 0, end);
  Elements body;
  for (int i = Top; i < static_cast<int>(Transcript.size()) && i < Top + rows;
       ++i) {
    const auto &line = Transcript[i];
    qsizetype begin = 0, end = 0;
    if (Located && static_cast<size_t>(i) >= locatedBegin &&
        static_cast<size_t>(i) < locatedEnd && line.isBody() &&
        line.SourceOffset >= 0) {
      const auto length = static_cast<qsizetype>(line.Text.size());
      begin =
          std::clamp(Located->Begin - line.SourceOffset, qsizetype{0}, length);
      end = std::clamp(Located->End - line.SourceOffset, qsizetype{0}, length);
    }
    auto row = terminalLine(line.Text, begin, end);
    if (line.Kind == LineKind::ReplyHeading)
      row |= bold | color(Accent);
    else if (line.Kind == LineKind::UserHeading)
      row |= bold | color(Muted);
    if (margin)
      row = hbox({text("  "), row | xflex, text("  ")});
    if (line.Kind == LineKind::UserHeading || line.Kind == LineKind::Question)
      row |= bgcolor(Question);
    body.push_back(std::move(row));
  }
  return vbox(std::move(body)) | flex;
}

Element WorkspaceScreen::setupHint(int width) const {
  const auto settings = Client.modelSettings();
  QString hint;
  if (field(settings, "model").trimmed().isEmpty()) {
    if (field(settings, "url").trimmed().isEmpty())
      hint = TerminalText::tr("Enter the API URL and model ID.");
    else
      hint = TerminalText::tr("Check the API URL and choose a model");
    if (width < 44 || columns(hint) + 3 > width)
      hint = TerminalText::tr("Set API URL and model");
  } else {
    hint = TerminalText::tr("Enter the API URL.");
  }
  return hbox({text("F9 ") | bold | color(Gold), label(hint)});
}

Element WorkspaceScreen::home(int width, int height) {
  const int column = std::clamp(width - 4, 1, 68);
  const auto matching = matches();
  const int count = static_cast<int>(matching.size());
  const bool large = column >= WordmarkWidth && height >= 19;
  Elements items;
  if (height >= 9) {
    items.push_back(wordmark(large) | hcenter);
    if (height >= 11)
      items.push_back(text(""));
    if (large)
      items.push_back(text(""));
  }
  auto filter = Filter.isEmpty() ? TerminalText::tr("Type to filter")
                                 : TerminalText::tr("Filter  ") + Filter;
  if (Filter.isEmpty() && columns(Title) + 2 + columns(filter) > column)
    filter = TerminalText::tr("Filter  ").trimmed();
  items.push_back(hbox({label(Title) | bold, text("  "),
                        label(filter) | color(Muted) | align_right | xflex}));
  if (height >= 9)
    items.push_back(separator() | color(Rule));
  const int above =
      static_cast<int>(items.size()) + (large ? WordmarkHeight - 1 : 0);
  const int below = 2 + (height >= 11) + !Feedback.isEmpty();
  PageRows = std::max(1, height - above - below);
  if (matching.empty())
    items.push_back(label(TerminalText::tr("No matches.")) | color(Muted));
  const int start = std::max(0, Selected - PageRows + 1);
  for (int i = start; i < count && i < start + PageRows; ++i)
    items.push_back(menuRow(Choices[matching[i]].Label, i == Selected));
  if (height >= 11)
    items.push_back(text(""));
  if (needsSetup())
    items.push_back(setupHint(column));
  else
    items.push_back(hbox({text("F9 ") | color(Accent) | bold,
                          label(field(Client.modelSettings(), "model"))}));
  if (!Feedback.isEmpty())
    items.push_back(label(Feedback) | color(Gold));
  auto keys = TerminalText::tr("↑↓ Choose   Enter Select   F1 Help   F10 Quit");
  if (columns(keys) > width)
    keys = TerminalText::tr("↑↓ Choose  Enter Select  F10 Quit");
  return vbox(
      {vbox(std::move(items)) | size(WIDTH, EQUAL, column) | center | flex,
       shortcuts(keys, width) | hcenter});
}

Element WorkspaceScreen::providerView(int width, int height) {
  const int column = std::clamp(width - 4, 1, 66);
  const bool spacious = height >= 10;
  const std::array names{
      TerminalText::tr("Protocol"), TerminalText::tr("API URL"),
      TerminalText::tr("Model ID"), TerminalText::tr("API key")};
  // The compact layout shares a column across translated field names.
  // Leave room for the focus marker, one space and at least "https://".
  int captionWidth = 0;
  if (!spacious) {
    for (const auto &name : names)
      captionWidth = std::max(captionWidth, columns(name) + 4);
    captionWidth = std::min(captionWidth, std::max(1, column - 8));
  }
  // Let a long field name push the suggested URL onto its own line.
  // Keep this decision stable while the user edits the address.
  static const int suggestedWidth = columns(ModelProfile{}.BaseUrl);
  const bool stackUrl =
      !spacious && height >= 6 && column - captionWidth < suggestedWidth;
  const bool savedKey = Client.modelSettings().value("hasKey").toBool();
  std::array hints{
      TerminalText::tr("← → Switch"), QString("https://…/v1"),
      TerminalText::tr("Type an ID or press F3 to browse"),
      savedKey ? TerminalText::tr("Leave blank to keep the saved key")
               : TerminalText::tr("Only if your provider requires one")};
  const int hintWidth = column - (spacious ? 3 : captionWidth) - 1;
  if (columns(hints[2]) > hintWidth)
    hints[2] = TerminalText::tr("ID or F3");
  if (columns(hints[3]) > hintWidth)
    hints[3] = savedKey ? TerminalText::tr("Blank keeps key")
                        : TerminalText::tr("If required");
  const auto editHint = ReplaceDefaultUrl && ProviderInputs[1]->Active()
                            ? TerminalText::tr("Type to replace")
                            : TerminalText::tr("Ctrl-U Clear");
  Elements form{label(TerminalText::tr("Model provider")) | bold};
  if (height >= 6 + stackUrl)
    form.push_back(separator() | color(Rule));
  for (size_t i = 0; i < names.size(); ++i) {
    const bool active = ProviderInputs[i]->Active();
    auto caption = hbox({text(active ? " › " : "   "), label(names[i])});
    if (active)
      caption |= color(Accent) | bold;
    auto input =
        i == 1 && active && ReplaceDefaultUrl
            ? hbox({text(ProviderValues[i]) | bgcolor(Color::RGB(88, 88, 88)) |
                        bold,
                    filler()})
            : inputView(ProviderInputs[i], ProviderValues[i], hints[i]);
    input |= xflex;
    if (active)
      input |= bgcolor(Panel);
    if (spacious || (i == 1 && stackUrl)) {
      if (height >= 14)
        form.push_back(text(""));
      auto detail = i == 0   ? TerminalText::tr("← → Switch")
                    : active ? editHint
                             : QString{};
      if (columns(names[i]) + columns(detail) + 4 > column)
        detail.clear();
      form.push_back(hbox({caption, filler(), label(detail) | color(Muted)}));
      form.push_back(hbox({text("   "), input}));
    } else {
      form.push_back(hbox({caption | size(WIDTH, EQUAL, captionWidth), input}));
    }
  }
  if (!spacious && height >= 7 + stackUrl &&
      !(stackUrl && ProviderInputs[1]->Active()))
    form.push_back(label(ProviderInputs[0]->Active()
                             ? TerminalText::tr("← → Switch")
                             : editHint) |
                   color(Muted));
  return vbox(std::move(form)) | size(WIDTH, EQUAL, column) | yframe | center |
         flex;
}

Element WorkspaceScreen::conversation(int width, int height, bool setup) {
  const auto attachments = Client.draftContext();
  const auto access = Client.toolAccess();
  const bool needsReadAccess =
      access == "chat-only" &&
      std::any_of(attachments.begin(), attachments.end(),
                  [](const QVariant &item) {
                    return field(item.toMap(), "kind") == "evidence";
                  });
  const int editorRows = std::clamp(
      static_cast<int>(std::count(Draft.begin(), Draft.end(), '\n')) + 1, 1,
      height < 11 ? 2 : 4);
  const bool welcome = Messages.empty() && Client.connected() &&
                       !Client.running() && !Ticket &&
                       height >= editorRows + 4 + setup + needsReadAccess;
  const int column = welcome ? std::clamp(width - 4, 1, 72) : width;
  const auto placeholder = Messages.empty()
                               ? TerminalText::tr("Ask about this project…")
                               : TerminalText::tr("Ask a follow-up…");
  auto editor = hbox({text(" › ") | color(Accent) | bold,
                      inputView(Composer, Draft, placeholder) | xflex}) |
                size(HEIGHT, EQUAL, editorRows);

  // Keep attachment counts and tool access visible even with a long model ID.
  QStringList scope{field(Client.sessionModel(), "model"),
                    field(Client.selectedObject(), "name")};
  scope.removeAll(QString{});
  QStringList badges;
  if (!attachments.isEmpty())
    badges << TerminalText::tr("%1 attached").arg(attachments.size());
  const auto queued = Client.pendingInputs().size();
  if (queued)
    badges << TerminalText::tr("%1 queued").arg(queued);
  if (Client.queuePaused())
    badges << TerminalText::tr("queue paused");
  const auto inset = !welcome && width >= 60 ? "  " : "";
  auto status =
      hbox({text(inset), label(scope.join("  ·  ")) | color(Muted) | xflex,
            label(badges.isEmpty() ? QString{} : "  " + badges.join("  ·  ")) |
                color(Accent),
            label("  " + accessLabel(access)) | color(Muted), text(inset)});

  Elements view;
  if (welcome) {
    if (column >= WordmarkWidth &&
        height >= WordmarkHeight + editorRows + 6 + setup + needsReadAccess) {
      view.push_back(wordmark(true) | hcenter);
      view.push_back(text(""));
    }
  } else {
    const int padding = height >= 15 ? 2 : 0;
    PageRows = std::max(1, height - editorRows - padding - 1 - setup -
                               needsReadAccess);
    view.push_back(transcript(width, PageRows));
  }
  if (welcome || height >= 15)
    editor |= borderEmpty;
  view.push_back(editor | bgcolor(Panel));
  if (setup)
    view.push_back(hbox({text(inset), setupHint(column)}));
  if (needsReadAccess) {
    auto hint = TerminalText::tr(
        "Read-only access lets the model read attached evidence");
    if (columns(hint) + 7 + string_width(inset) > column)
      hint = TerminalText::tr("Read-only access for evidence");
    view.push_back(
        hbox({text(inset), text("Ctrl-P ") | bold | color(Gold), label(hint)}));
  }
  view.push_back(status);
  auto panel = vbox(std::move(view));
  if (welcome)
    panel |= size(WIDTH, EQUAL, column) | center;
  return panel | flex;
}

Element WorkspaceScreen::pickerView(int width, int height) {
  const bool finding = Current == Page::Search;
  if (finding)
    updateSearch();
  QString prompt;
  if (finding) {
    if (Filter.isEmpty())
      prompt = TerminalText::tr("Type a word or phrase");
    else if (SearchHits.size() == 1)
      prompt = TerminalText::tr("1 match  ·  %1").arg(Filter);
    else
      prompt = TerminalText::tr("%1 matches  ·  %2")
                   .arg(SearchHits.size())
                   .arg(Filter);
  } else {
    prompt = Filter.isEmpty() ? TerminalText::tr("Type to filter")
                              : TerminalText::tr("Filter  ") + Filter;
  }
  // Keep workspace controls near the center. Long evidence IDs and search
  // excerpts can use the entire terminal.
  const bool compact =
      Current == Page::Workspace || Current == Page::ProviderModels;
  const int available = width >= 60 ? width - 4 : width;
  const int column = compact ? std::min(available, 88) : available;
  Elements rows;
  const auto title = label(Title) | bold | color(Accent);
  auto filter = label(prompt) | color(Muted);
  if (string_width((Title + "  " + prompt).toStdString()) <= column) {
    rows.push_back(hbox({title, filler(), filter}));
    rows.push_back(separator() | color(Rule));
  } else {
    rows.push_back(title);
    rows.push_back(filter);
  }
  PageRows = std::max(1, height - 2);
  const auto matching = finding ? std::vector<size_t>{} : matches();
  const int count =
      static_cast<int>(finding ? SearchHits.size() : matching.size());
  if (count == 0 && (!finding || !Filter.isEmpty()))
    rows.push_back(
        label(FetchingModels ? TerminalText::tr("Fetching models…")
              : finding || Current == Page::ProviderModels || !Choices.empty()
                  ? TerminalText::tr("No matches.")
                  : TerminalText::tr("No pending items.")) |
        color(Muted));
  const int start = std::max(0, Selected - PageRows + 1);
  for (int i = start; i < count && i < start + PageRows; ++i) {
    rows.push_back(
        menuRow(finding ? searchLabel(i, width) : Choices[matching[i]].Label,
                Selected == i));
  }
  auto list = vbox(std::move(rows)) | size(WIDTH, EQUAL, column);
  return compact ? list | center | flex : list | hcenter | flex;
}

Element WorkspaceScreen::readerView(int width, int height) {
  const bool evidence = Current == Page::Reader && !EvidenceId.isEmpty();
  const bool split = evidence && width >= 100;
  const int margin = width >= 60 ? 2 : 0;
  const int bodyWidth = (split ? width - width / 2 - 1 : width) - 2 * margin;
  PageRows = std::max(1, height - 2);
  wrapReader(bodyWidth);
  ReaderTop =
      std::clamp(ReaderTop, 0,
                 std::max(0, static_cast<int>(ReaderLines.size()) - PageRows));
  Elements rows{label(Title) | bold | color(Accent), text("")};
  for (int i = ReaderTop;
       i < static_cast<int>(ReaderLines.size()) && i < ReaderTop + PageRows;
       ++i) {
    auto row = evidence ? text(ReaderLines[i].Text)
                        : terminalLine(ReaderLines[i].Text);
    if (evidence && i == 0)
      row |= bold;
    rows.push_back(std::move(row));
  }
  const std::string gutter(margin, ' ');
  auto pane =
      hbox({text(gutter), vbox(std::move(rows)) | flex, text(gutter)}) | flex;
  if (!split)
    return pane;
  auto heading = label(TerminalText::tr("Conversation")) | bold | color(Accent);
  auto history = vbox({hbox({text(gutter), heading}), text(""),
                       transcript(width / 2, PageRows)});
  return hbox({history | size(WIDTH, EQUAL, width / 2),
               separator() | color(Rule), pane}) |
         flex;
}

Element WorkspaceScreen::render() {
  const auto dims = ftxui::Terminal::Size();
  const int width = std::max(1, dims.dimx);
  if (Current == Page::Home && Client.connected())
    return home(width, dims.dimy);
  const auto project = Client.activeProject();
  QString heading = field(project, "name");
  if (!field(project, "sessionTitle").isEmpty())
    heading += "  /  " + field(project, "sessionTitle");
  const bool setup = Client.connected() && needsSetup();
  QString state = !Client.connected() ? TerminalText::tr("DISCONNECTED")
                  : Client.running()  ? TerminalText::tr("RUNNING")
                  : setup             ? TerminalText::tr("SETUP")
                                      : TerminalText::tr("READY");
  if (Ticket)
    state = TerminalText::tr("SENDING");
  if (!Client.analysisObjectApprovals().isEmpty())
    state += TerminalText::tr("  F8 APPROVAL");
  const auto statusColor = setup || !Client.connected() ? Gold
                           : Client.running() || Ticket ? Accent
                                                        : Ready;
  Elements view{hbox({text(width < 54 ? " ND  " : "  NeverD Harness  ") | bold,
                      label(heading) | xflex, text(" ● ") | color(statusColor),
                      label(state) | bold, text(" ")}),
                separator() | color(Rule)};
  const int height = dims.dimy - 4 - !Feedback.isEmpty();
  if (Current == Page::Chat) {
    view.push_back(conversation(width, height, setup));
  } else if (Current == Page::Provider) {
    view.push_back(providerView(width, height));
  } else if (Current == Page::Field) {
    const int column = std::clamp(width - 4, 1, 72);
    auto input = hbox({text(" › ") | color(Accent) | bold,
                       inputView(Entry, FieldValue) | xflex});
    if (dims.dimy >= 10)
      input |= borderEmpty;
    input |= bgcolor(Panel);
    view.push_back(vbox({label(Title) | bold, input}) |
                   size(WIDTH, EQUAL, column) | center | flex);
  } else if (Current == Page::Quit) {
    view.push_back(label(Title) | bold);
    if (!Body.isEmpty())
      view.push_back(label(Body));
    view.push_back(filler());
  } else if (listPage()) {
    view.push_back(pickerView(width, height));
  } else {
    view.push_back(readerView(width, height));
  }
  if (!Feedback.isEmpty())
    view.push_back(
        hbox({text(width >= 60 ? "  " : ""), label(Feedback) | color(Gold)}));
  view.push_back(separator() | color(Rule));
  QString hint = TerminalText::tr("Esc Back   PgUp/PgDn Scroll");
  switch (Current) {
  case Page::Home:
    break;
  case Page::Chat: {
    if (Located) {
      hint = Located->Run.isEmpty()
                 ? TerminalText::tr("Ctrl-F Find   Esc Latest")
                 : TerminalText::tr(
                       "F4 Evidence for this turn   Ctrl-F Find   Esc Latest");
      break;
    }
    QStringList keys;
    keys << (BracketedPasteConfirmed ? TerminalText::tr("Enter Send/Queue")
                                     : TerminalText::tr("F5 Send/Queue"));
    if (Client.running())
      keys << TerminalText::tr("F7 Stop");
    keys << TerminalText::tr("F4 Evidence");
    if (BracketedPasteConfirmed)
      keys << TerminalText::tr("Ctrl-N New line");
    keys << TerminalText::tr("Ctrl-P Commands")
         << TerminalText::tr("F2 Workspace") << TerminalText::tr("Ctrl-F Find")
         << TerminalText::tr("F3 Activity");
    hint = keys.join("  ");
    break;
  }
  case Page::Search:
    hint = width < 64
               ? TerminalText::tr("↑↓ Choose  Enter Jump  Esc Back")
               : TerminalText::tr("↑↓ Choose   Enter Go to match   Esc Chat");
    break;
  case Page::Workspace:
  case Page::Picker:
    hint = TerminalText::tr("↑↓ Choose   Enter Select   Esc Back");
    break;
  case Page::ProviderModels:
    hint = TerminalText::tr("↑↓ Choose   Enter Select   Esc Model settings");
    break;
  case Page::Field:
    hint = TerminalText::tr("Enter Apply   Esc Cancel");
    break;
  case Page::Approval:
    hint =
        TerminalText::tr("Y Allow   N Decline   PgUp/PgDn Scroll   Esc Chat");
    break;
  case Page::Quit:
    hint = Client.connected()
               ? TerminalText::tr("Y Quit   Esc Back")
               : TerminalText::tr("Ctrl-R Reconnect   Y Quit   Esc Back");
    break;
  case Page::Provider:
    hint = TerminalText::tr(
        "Tab Next field   F3 Browse models   F5 Save   Esc Cancel");
    if (columns(hint) > width)
      hint = TerminalText::tr("F3 Models  F5 Save  Tab Next  Esc Back");
    if (columns(hint) > width)
      hint = TerminalText::tr("F3 Models  F5 Save  Esc Back");
    break;
  case Page::Activity:
    break;
  case Page::Reader:
    if (!EvidenceId.isEmpty()) {
      QStringList keys;
      if (EvidenceOffsets.size() > 1)
        keys << (width < 64 ? TerminalText::tr("P Prev")
                            : TerminalText::tr("P Previous"))
             << TerminalText::tr("R First");
      if (EvidenceNext >= 0)
        keys << TerminalText::tr("N Next");
      keys << TerminalText::tr("A Attach") << TerminalText::tr("Esc Chat");
      if (width >= 80)
        keys << TerminalText::tr("PgUp/PgDn Scroll");
      hint = keys.join(width < 64 ? " " : "   ");
    }
    break;
  }
  view.push_back(shortcuts(hint, width) | hcenter);
  if (Current == Page::Workspace && Ticket)
    view.back() = label(TerminalText::tr(
                      "Waiting for the submitted input to be acknowledged.")) |
                  color(Muted) | hcenter;
  if (!Client.connected() && Current != Page::Quit && Current != Page::Search)
    view.back() = label(TerminalText::tr(
                      "Ctrl-R Reconnect   PgUp/PgDn History   F10 Exit")) |
                  bold;
  return vbox(std::move(view));
}

bool WorkspaceScreen::handleList(Event event) {
  if (event.is_character()) {
    Filter += QString::fromStdString(event.character());
    Selected = 0;
    return true;
  }
  if (event == Event::Backspace) {
    QTextBoundaryFinder grapheme(QTextBoundaryFinder::Grapheme, Filter);
    grapheme.toEnd();
    const auto previous = grapheme.toPreviousBoundary();
    if (previous >= 0)
      Filter.truncate(previous);
    Selected = 0;
    return true;
  }
  const bool finding = Current == Page::Search;
  if (finding)
    updateSearch();
  const auto matching = finding ? std::vector<size_t>{} : matches();
  const int count =
      static_cast<int>(finding ? SearchHits.size() : matching.size());
  if (count == 0)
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
    Selected = count - 1;
  else if (event == Event::Return) {
    // A queue update can reach the screen before its receipt. Let F2 open
    // and filter immediately, but settle the draft in its original chat.
    if (Current == Page::Workspace && Ticket)
      return true;
    if (finding)
      locate(Selected);
    else {
      auto action = Choices[matching[Selected]].Select;
      action();
    }
    return true;
  }
  Selected = std::clamp(Selected, 0, count - 1);
  return true;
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
    PasteAfterCR = false;
    return true;
  }
  if (event.input() == "\x1b[201~") {
    Pasting = false;
    return true;
  }
  if (Pasting) {
    const bool carriageReturn = event.input() == "\r";
    if (std::exchange(PasteAfterCR, carriageReturn) && event == Event::Return)
      return true; // CR already inserted the newline of this CRLF pair.
    if (listPage() && event.is_character()) {
      Filter += QString::fromStdString(event.character());
      Selected = 0;
      return true;
    }
    if (!Client.connected())
      return true;
    if (Current == Page::Provider && event.is_character()) {
      editProvider(event);
    } else if (Current == Page::Field && event.is_character()) {
      Entry->OnEvent(event);
    } else if (Current == Page::Chat && !Ticket && !ProjectId.isEmpty()) {
      if (event.is_character())
        editDraft(std::move(event));
      else if (carriageReturn || event == Event::Return)
        editDraft(Event::Return);
      else if (event == Event::Tab)
        editDraft(Event::Character("\t"));
    }
    return true;
  }
  if (!Client.connected() && event == Event::CtrlR) {
    reconnect();
    return true;
  }
  if (event == Event::F10 || event == Event::CtrlQ || event == Event::CtrlC) {
    if (Current != Page::Quit)
      quit();
    return true;
  }
  if (event == Event::Escape) {
    if (Current == Page::ProviderModels) {
      returnToProvider();
      return true;
    }
    if (Current == Page::Chat && Located) {
      Located.reset();
      Follow = true;
    }
    if (Current == Page::Provider || Current == Page::Field)
      Feedback.clear();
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
    if (!Client.connected())
      return true;
    chat();
    actions();
    return true;
  }
  if (event == Event::CtrlF && Current == Page::Chat) {
    search();
    return true;
  }
  if (!Client.connected()) {
    if (Current == Page::Search)
      return handleList(event);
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
  if (event == Event::CtrlL && Current != Page::Provider &&
      Current != Page::ProviderModels && Current != Page::Field) {
    chat();
    languages();
    return true;
  }
  if (event == Event::F9 && Current != Page::Provider &&
      Current != Page::ProviderModels) {
    if (!Ticket) {
      chat();
      saveDraft();
      provider();
    }
    return true;
  }
  if (event == Event::F3) {
    if (Current == Page::Provider) {
      browseModels();
      return true;
    }
    chat();
    activity();
    return true;
  }
  if (event == Event::F4) {
    const QString run =
        Current == Page::Chat && Located ? Located->Run : QString{};
    chat();
    evidence(run);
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
    else if (!EvidenceId.isEmpty() && EvidenceNext >= 0 &&
             (event == Event::n || event == Event::N))
      readEvidence(EvidenceId, EvidenceNext);
    else if (!EvidenceId.isEmpty() && EvidenceOffsets.size() > 1 &&
             (event == Event::p || event == Event::P))
      readEvidence(EvidenceId, EvidenceOffsets.at(EvidenceOffsets.size() - 2));
    else if (!EvidenceId.isEmpty() && EvidenceOffsets.size() > 1 &&
             (event == Event::r || event == Event::R))
      readEvidence(EvidenceId);
    else if (!EvidenceId.isEmpty() &&
             (event == Event::a || event == Event::A)) {
      Client.attachEvidence(EvidenceId);
      chat();
    }
    return true;
  }
  if (listPage())
    return handleList(event);
  if (Current == Page::Provider) {
    if (event == Event::F5)
      saveProvider();
    else
      editProvider(event);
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
    Located.reset();
    Follow = false;
    Top += event == Event::PageUp ? -PageRows : PageRows;
    Follow = Top >= static_cast<int>(Transcript.size()) - PageRows;
  } else if (event == Event::F5 || event == Event::F6 ||
             (BracketedPasteConfirmed && event == Event::Return)) {
    send(event == Event::F6);
  } else if (!Ticket && !ProjectId.isEmpty()) {
    editDraft(event == Event::CtrlN ? Event::Return : event);
  }
  return true;
}

} // namespace

void TerminalText::installLanguage(const QString &code) {
  static QTranslator translator;
  QCoreApplication::removeTranslator(&translator);
  auto language = installTranslations(code);
  if (language != "en" && translator.load(":/i18n/neverd-harness-tui_" +
                                          language.replace('-', '_') + ".qm"))
    QCoreApplication::installTranslator(&translator);
}

int runTerminal(WorkspaceClient &client, TerminalState &state) {
  auto screen = ftxui::App::FullscreenAlternateScreen();
  screen.TrackMouse(false);
  screen.ForceHandleCtrlC(false);
  WorkspaceScreen workspace(client, screen, state);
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
