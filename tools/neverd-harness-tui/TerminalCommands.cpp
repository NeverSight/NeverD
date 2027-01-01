//===- TerminalCommands.cpp - Terminal commands and navigation ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Route keys to the active conversation and keep local commands out of
/// prompts.

#include "TerminalScreen.h"

#include <QRegularExpression>
#include <QStringMatcher>
#include <QTextBoundaryFinder>
#include <algorithm>
#include <ftxui/screen/string.hpp>
#include <numeric>
#include <optional>
#include <utility>

namespace neverd::harness::terminal {

SideChatClient *WorkspaceScreen::side() const {
  auto *current = Client.sideChat();
  return current && !SideId.isEmpty() && current->id() == SideId ? current
                                                                 : nullptr;
}

bool WorkspaceScreen::running() const {
  return isSide() ? side()->running() : Client.running();
}
QVariantMap WorkspaceScreen::usage() const {
  return isSide() ? side()->contextUsage() : Client.contextUsage();
}
QVariantMap WorkspaceScreen::sessionModel() const {
  return isSide() ? Client.sideSessionModel() : Client.sessionModel();
}
QVariantList WorkspaceScreen::attachments() const {
  return isSide() ? side()->draftContext() : Client.draftContext();
}
QVariantList WorkspaceScreen::pending() const {
  return isSide() ? side()->pendingInputs() : Client.pendingInputs();
}
bool WorkspaceScreen::paused() const {
  return isSide() ? side()->queuePaused() : Client.queuePaused();
}
bool WorkspaceScreen::stopping() const {
  return !StoppingRun.isEmpty() && running() &&
         field(usage().value("run").toMap(), "id") == StoppingRun;
}

void WorkspaceScreen::chooseResume(QString label) {
  choose(std::move(label), [this, key = chatKey(), inputs = pending()] {
    chat();
    auto resume = [this, key, inputs] {
      if (!Client.connected() || key != chatKey() || !paused() ||
          inputs.isEmpty() || inputs != pending())
        return;
      if (auto *target = side())
        target->resumeQueue();
      else
        Client.resumeInputQueue();
    };
    // F7 pauses the queue before the model finishes cancelling. Its final
    // snapshot pauses it again. Honor an explicit Resume only after that
    // snapshot, without forwarding it to another chat or a changed queue.
    if (stopping())
      ResumeAfterStop = std::move(resume);
    else
      resume();
  });
}
int WorkspaceScreen::stashed() const {
  return isSide() ? side()->stashedCursor() : Client.stashedCursor();
}
void WorkspaceScreen::stop() {
  ResumeAfterStop = {};
  StoppingRun = field(usage().value("run").toMap(), "id");
  if (auto *target = side())
    target->cancel();
  else
    Client.cancelRun();
}

void WorkspaceScreen::refreshMessages() {
  // Map destinations and follow-up counts belong to this message snapshot.
  MapIndex.reset();
  // Keep the shared JSON rows. A streaming update usually changes only
  // the last reply, so converting the whole history to maps would redo
  // work for every unchanged message on each frame.
  const auto rows = isSide() ? side()->messageRows() : Client.messageRows();
  Messages.clear();
  Messages.reserve(rows.size());
  for (const auto &entry : rows) {
    const auto row = entry.toObject();
    const auto i = Messages.size();
    Messages.append(row);
    // Storage appends updates after their reply. Show them above it in
    // delivery order, as in the desktop transcript.
    if (i && row.value(QLatin1String("inputKind")) == "steer" &&
        Messages.at(i - 1)["role"] == "assistant")
      Messages.swapItemsAt(i - 1, i);
  }
  TranscriptDirty = true;
  OutputRateDirty = true;
  if (Current == Page::Search)
    SearchDirty = true;
}

void WorkspaceScreen::watchSide() {
  auto *current = Client.sideChat();
  if (ObservedSide == current)
    return;
  if (ObservedSide)
    disconnect(ObservedSide, nullptr, this, nullptr);
  ObservedSide = current;
  if (!current)
    return;
  const auto repaint = [this] {
    if (!isSide())
      return;
    if (Current == Page::Activity)
      activity();
    Screen.PostEvent(Event::Custom);
  };
  connect(current, &SideChatClient::messagesChanged, this, [this, repaint] {
    if (isSide()) {
      refreshMessages();
      repaint();
    }
  });
  connect(current, &SideChatClient::draftChanged, this, [this, repaint] {
    if (isSide() && !Ticket && !SaveDraft.isActive() && Client.connected())
      restoreDraft();
    repaint();
  });
  connect(current, &SideChatClient::runChanged, this, repaint);
  connect(current, &SideChatClient::runChanged, this, [this] {
    if (isSide())
      usageAlert();
  });
  connect(current, &SideChatClient::titleChanged, this, repaint);
}

void WorkspaceScreen::switchChat(bool useSide) {
  SaveDraft.stop();
  syncSession();
  watchSide();
  const auto id =
      useSide && Client.sideChat() ? Client.sideChat()->id() : QString{};
  if (SideId != id)
    LastOutputRate.clear();
  SideId = id;
  Located.reset();
  Follow = true;
  Feedback.clear();
  restoreDraft();
  refreshMessages();
  chat();
  auto it = State.interruptedDrafts.find(chatKey());
  if (it != State.interruptedDrafts.end()) {
    it.value().removeAll(QString::fromStdString(Draft));
    if (it.value().isEmpty())
      State.interruptedDrafts.erase(it);
    else
      Feedback = TerminalText::tr("Reconnected. Review the conversation and "
                                  "recover interrupted input in Ctrl-P.");
  }
}

void WorkspaceScreen::resetActions() {
  SaveFollowUp.stop();
  FollowUp.clear();
  FollowUpSections.clear();
  EmptyChoices.clear();
  RefreshSharing = {};
  SharedSnapshot.clear();
  if (std::exchange(SecretField, false)) {
    FieldValue.clear();
    FieldCursor = 0;
  }
  ResumeAfterStop = {};
  snapshotFile();
  PendingModes.clear();
  if (!PendingInspection.isEmpty())
    Client.dismissPendingViews();
  PendingInspection.clear();
  PendingParent = {};
  EvidenceId.clear();
  PendingReview = false;
  if (ToolRequest && GatewayTest && Client.connected())
    Client.manageTools({"cancel-test"});
  ToolRequest = 0;
  ToolProfile.clear();
  ToolImport.clear();
  OnUpdates = false;
  ReaderKeys.clear();
  ReaderLayout = {};
  ReaderLanguage.clear();
  ReaderWidth = 0;
  LayoutWidth = 0;
  ReaderFinding = false;
  ReaderSelection.reset();
  Passage.reset();
  Preview.reset();
  Picture.reset();
  PasteImage = {};
  Mark.reset();
  ReaderBoxes.clear();
  ReaderAnchor.reset();
  ReaderHits.clear();
  ReaderMatch = -1;
  ReaderQuery.clear();
  GitReady = {};
  if (CheckingContext && Client.connected())
    Client.cancelModelContext();
  CheckingContext = false;
  if (CheckingConnection && Client.connected() && Client.testingConnection())
    Client.cancelConnectionTest();
  CheckingConnection = false;
  if (std::exchange(CheckingSubscription, false) && Client.connected())
    Client.cancelSubscriptionLogin();
  if (!AdvisorRequest.isEmpty()) {
    const auto id = std::exchange(AdvisorRequest, {});
    if (Client.connected())
      Client.cancelAdvisor(id);
  }
  Back = {};
  Accept = {};
  More = {};
  MoreLabel.clear();
  Slash = false;
  AcceptField = {};
  FilterPaste.reset();
  FieldPath = PathKind::None;
  FieldBase.clear();
  Browsing = false;
  ListedFiles.reset();
  // Keep a single copy of the map's labels and callbacks. While the map
  // is on screen the picker owns them, including during a filter change.
  if (MapIndex && std::exchange(MapIndex->Showing, false))
    MapIndex->Entries = std::move(Choices);
  Choices.clear();
  Sections.clear();
  Section = 0;
}

void WorkspaceScreen::confirm(QString title, QString detail, Action action,
                              Action back) {
  reader(std::move(title), std::move(detail));
  Current = Page::Confirm;
  // The end of a question can name the consumer, target or new grant.
  // When it no longer fits the heading, put it in the scrollable text.
  ReaderLayout = [this, question = Title, body = Body](int width) {
    StyledText content;
    if (ftxui::string_width(plain(question).toStdString()) > width) {
      Title = guiText("ExecutionView", "Details");
      content.append(plain(question), "keyword", Face::Strong);
      content.append("\n\n");
    } else {
      Title = question;
    }
    content.append(body);
    return content;
  };
  Accept = std::move(action);
  Back = std::move(back);
}

void WorkspaceScreen::edit(QString title, QString initial,
                           std::function<bool(QString)> action) {
  ask(std::move(title), std::move(initial), std::move(action));
  Multiline = true;
}

void WorkspaceScreen::details(QString title, QString body, QString button,
                              Action more) {
  reader(std::move(title), std::move(body));
  MoreLabel = std::move(button);
  More = std::move(more);
}

void WorkspaceScreen::command(QString token, QString label, Action action,
                              QString aliases) {
  Choices.push_back({std::move(label), std::move(action), std::move(token),
                     std::move(aliases)});
}

void WorkspaceScreen::addCommands() {
  settingsCommands();
  modelCommands();
  if (!ProjectId.isEmpty()) {
    sessionCommands();
    sharingCommands();
    contextCommands();
    projectCommands();
    researchCommands();
  }
}

// Build tabs against the current set of actions. A side chat, a pending
// approval and a workspace with no project all expose different commands.
void WorkspaceScreen::buildSections() {
  const auto section = [this](QString name, QStringList order,
                              bool quick = false) {
    PickerSection tab{std::move(name), {}};
    if (quick) {
      // Recovery actions always precede the first named command.
      for (size_t i = 0; i < Choices.size() && Choices[i].Command.isEmpty();
           ++i)
        tab.Items.push_back(i);
    }
    for (const auto &token : order)
      for (size_t i = 0; i < Choices.size(); ++i)
        if (Choices[i].Command == token)
          tab.Items.push_back(i);
    if (!tab.Items.empty())
      Sections.push_back(std::move(tab));
  };
  QStringList common{
      "resume", "new",  "find",  "messages", "evidence",  "context",  "preview",
      "side",   "main", "files", "progress", "chatmodel", "settings", "help"};
  if (needsSetup())
    common.prepend("model");
  if (!Client.analysisObjectApprovals().isEmpty())
    common.prepend("approvals");
  section(TerminalText::tr("Quick access"), common, true);
  section(guiText("SidePanel", "Chat"),
          {"resume",  "new",    "next",     "previous",     "back",
           "forward", "find",   "messages", "map",          "outline",
           "links",   "copy",   "edit",     "rewind",       "branch",
           "fork",    "side",   "main",     "inherited",    "history",
           "prompts", "stash",  "progress", "queue",        "",
           "stop",    "pin",    "rename",   "export",       "archived",
           "archive", "delete", "related",  "coordination", "collab"});
  section(guiText("ContextMeter", "Context"),
          {"evidence", "context", "image", "attachments", "detach", "preview",
           "compact", "transfer", "usage", "execution"});
  section(guiText("PromptSettings", "Project"),
          {"workspace", "project", "files", "tabs", "open", "create", "git",
           "objects", "inspect", "review", "approvals"});
  section(guiText("SidePanel", "Research"),
          {"research", "goal", "memory", "experts", "batch"});
  section(guiText("ProjectSidebar", "Settings"),
          {"settings", "language", "appearance", "model", "chatmodel", "effort",
           "advanced", "connection", "advisor", "prompt", "tools", "access",
           "backups", "updates", "help", "quit"});
  PickerSection all{guiText("ConversationPicker", "All"), {}};
  for (size_t i = 0; i < Choices.size(); ++i)
    all.Items.push_back(i);
  Sections.push_back(std::move(all));
}

namespace {
bool commandAlias(const Choice &choice, const QString &token) {
  return !token.isEmpty() && !choice.Aliases.isEmpty() &&
         choice.Aliases.split(' ', Qt::SkipEmptyParts)
             .contains(token, Qt::CaseInsensitive);
}
bool matchesToken(const Choice &choice, const QString &token) {
  return !choice.Command.isEmpty() &&
         (choice.Command.compare(token, Qt::CaseInsensitive) == 0 ||
          commandAlias(choice, token));
}

// Build each word's skip table once for the whole conversation. Keep the
// surviving rows in transcript order until we rank the matching titles.
std::vector<size_t> mapMatches(const std::vector<Choice> &choices,
                               const QStringList &words) {
  std::vector<size_t> rows(choices.size());
  std::iota(rows.begin(), rows.end(), size_t{0});
  for (const auto &word : words) {
    if (rows.empty())
      break;
    // QString has a fast single-character path. Its case-insensitive
    // search also handles supplementary letters across surrogate pairs.
    std::optional<QStringMatcher> matcher;
    if (word.size() > 1 &&
        std::none_of(word.cbegin(), word.cend(),
                     [](QChar c) { return c.isSurrogate(); }))
      matcher.emplace(word, Qt::CaseInsensitive);
    const auto contains = [&](const QString &value) {
      return matcher ? matcher->indexIn(value) >= 0
                     : value.contains(word, Qt::CaseInsensitive);
    };
    std::erase_if(rows, [&](size_t i) {
      const auto &entry = choices[i];
      return !contains(entry.Label) &&
             (entry.Aliases.isEmpty() || !contains(entry.Aliases));
    });
  }
  return rows;
}
} // namespace

std::vector<size_t> WorkspaceScreen::matches() {
  std::vector<size_t> matching;
  if (Current != Page::Commands) {
    // The map is immutable between refreshes. Arrow keys, Enter and
    // repaints can use the result already displayed for this query.
    const bool map = MapIndex && MapIndex->Showing;
    if (map && MapIndex->Query == Filter)
      return MapIndex->Results;
    const auto [filter, location] = fileQuery();
    if (ListedFiles && (!location.isEmpty() || filter.contains(':'))) {
      const auto exact = ListedFiles->constFind(filter);
      if (exact != ListedFiles->cend())
        return {*exact};
    }
    const auto words = filter.simplified().split(' ', Qt::SkipEmptyParts);
    const auto match = [&](size_t i) {
      if (!location.isEmpty() && !ListedFiles->contains(Choices[i].Aliases))
        return false;
      return std::all_of(
          words.cbegin(), words.cend(), [&](const QString &word) {
            return Choices[i].Label.contains(word, Qt::CaseInsensitive) ||
                   Choices[i].Aliases.contains(word, Qt::CaseInsensitive);
          });
    };
    if (map) {
      matching = mapMatches(Choices, words);
    } else if (Current == Page::Sessions && Section < Sections.size()) {
      for (auto index : Sections[Section].Items)
        if (match(index))
          matching.push_back(index);
    } else {
      for (size_t i = 0; i < Choices.size(); ++i)
        if (match(i))
          matching.push_back(i);
    }
    // A literal title should beat a loose multi-word match. For example,
    // "Code 2" must not select the first code block just because it has
    // a 2 in its contents. Preserve the original order within each group.
    if (!words.empty() && matching.size() > 1) {
      const auto query = words.join(' ');
      auto first = matching.begin();
      auto prefer = [&](auto test) {
        first = std::stable_partition(first, matching.end(), [&](size_t n) {
          return test(Choices[n].Label);
        });
      };
      prefer([&](const QString &label) {
        return label.compare(query, Qt::CaseInsensitive) == 0;
      });
      prefer([&](const QString &label) {
        return label.startsWith(query, Qt::CaseInsensitive);
      });
      if (words.size() > 1)
        prefer([&](const QString &label) {
          return label.contains(query, Qt::CaseInsensitive);
        });
    }
    if (map) {
      MapIndex->Query = Filter;
      MapIndex->Results = matching;
    }
    return matching;
  }
  const bool local = Slash || Filter.startsWith('/');
  const auto query = Filter.startsWith('/') ? Filter.mid(1) : Filter;
  if (query.isEmpty() && Section < Sections.size()) {
    for (auto index : Sections[Section].Items)
      if (!local || !Choices[index].Command.isEmpty())
        matching.push_back(index);
    return matching;
  }
  const auto token = query.section(' ', 0, 0);
  std::vector<size_t> aliases, prefix, rest;
  for (size_t i = 0; i < Choices.size(); ++i) {
    const auto &item = Choices[i];
    if (local && item.Command.isEmpty())
      continue;
    if ((local || token == query) && !token.isEmpty() &&
        !item.Command.compare(token, Qt::CaseInsensitive))
      matching.push_back(i);
    else if ((local || token == query) && commandAlias(item, token))
      aliases.push_back(i);
    else if (!query.isEmpty() &&
             item.Command.startsWith(query, Qt::CaseInsensitive))
      prefix.push_back(i);
    else if (item.Label.contains(query, Qt::CaseInsensitive) ||
             item.Aliases.contains(query, Qt::CaseInsensitive) ||
             item.Command.contains(query, Qt::CaseInsensitive))
      rest.push_back(i);
  }
  matching.insert(matching.end(), aliases.begin(), aliases.end());
  matching.insert(matching.end(), prefix.begin(), prefix.end());
  matching.insert(matching.end(), rest.begin(), rest.end());
  return matching;
}

// A slash entered in an empty editor opens a local picker. Fall back to
// ordinary editing for paths and prose. Only an explicit selection runs a
// command. Paste events never invoke commands.
void WorkspaceScreen::slashInput(QString input) {
  actions();
  Slash = true;
  Filter = std::move(input);
}

void WorkspaceScreen::restoreSlashDraft() {
  const auto text = "/" + Filter;
  chat();
  Draft = text.toStdString();
  DraftCursor = static_cast<int>(Draft.size());
  SaveDraft.start();
}

void WorkspaceScreen::help() {
  const auto enter =
      BracketedPasteConfirmed
          ? TerminalText::tr(
                "Enter    Send (during a task: %1); select in lists\n")
                .arg(State.steerOnEnter ? guiText("InputQueue", "Add now")
                                        : guiText("InputQueue", "Queue"))
          : TerminalText::tr("Enter    New line in chat; select in lists\n");
  ClickTargets.clear();
  GuidePage guide;
  const auto conversation =
      "F1       " + guiText("ShortcutGuide", "Keyboard shortcuts") + "\n" +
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
      TerminalText::tr("Ctrl-N   New line in chat\n"
                       "PgUp / PgDn   Scroll the transcript or detail view\n"
                       "Ctrl-P   Commands, including resume paused queue\n"
                       "Esc      Go back") +
      "\n\n" + "Ctrl-K   " +
      guiText("Main", "Search projects and conversations") + "\n" +
      "Ctrl-R   " + guiText("PromptHistory", "Search prompts in this chat") +
      "\n" + "Ctrl-B   " + guiText("Main", "Side chat") + "\n" + "Ctrl-S   " +
      guiText("ShortcutGuide", "Stash or restore draft") + "\n" + "/        " +
      guiText("ChatComposer", "Search commands") + "\n" + "F9 → F6  " +
      guiText("ModelSettings", "Advanced run settings") + "\n" + "Ctrl-O   " +
      guiText("EditorWorkspace", "Code editor") + "\n\n" + "/files   " +
      guiText("Main", "Project files") + "\n" + "@ /context " +
      guiText("ContextPicker", "Add analysis context") + "\n" +
      (Client.activeProject().contains("imageRoot")
           ? "/image   " + guiText("AttachmentButton", "Add images…") + "\n"
           : QString{}) +
      "/preview " + guiText("ContextMeter", "Next message context") + "\n" +
      "Ctrl-T   /map  " + guiText("ChatTranscript", "Conversation map") + "\n" +
      (Client.supportsRelatedChats() && !isSide()
           ? "/related " + guiText("ChatTranscript", "Related chats") + "\n"
           : QString{}) +
      "/links   " + TerminalText::tr("Links and file locations") + "\n" +
      "/git     " + guiText("EditorWorkspace", "Source control") + "\n" +
      "/settings " + guiText("WorkspaceSettings", "Workspace settings") +
      " · " + guiText("WorkspaceSettings", "Enter while a task is running") +
      "\n/queue   " + guiText("InputQueue", "Queue") + " · F6 " +
      guiText("InputQueue", "Steer");
  guide.Groups.emplace_back(guiText("ShortcutGuide", "Workspace"),
                            conversation.split('\n', Qt::SkipEmptyParts));
  guide.Groups.emplace_back(
      guiText("ExecutionView", "Evidence"),
      QStringList{TerminalText::tr("Ctrl-F Find"), TerminalText::tr("A Attach"),
                  TerminalText::tr("N Next"), TerminalText::tr("P Previous"),
                  TerminalText::tr("R First"),
                  "R   " + guiText("EvidenceView", "Show raw data"),
                  "Ctrl-Y   " + guiText("ChatTranscript", "Copy"),
                  "F   " + guiText("ChatFindBar", "Find in file") + " · " +
                      guiText("EvidenceView", "Source"),
                  TerminalText::tr("Esc Chat")});
  guide.Groups.emplace_back(
      guiText("EditorWorkspace", "Code editor"),
      QStringList{"Ctrl-O   " + guiText("EditorWorkspace", "Code editor"),
                  "Ctrl-P   " + guiText("Main", "Search listed files"),
                  "F6   " + guiText("Main", "Project files") + " · " +
                      guiText("ExecutionView", "Details"),
                  "Ctrl-T   " + guiText("Main", "Project files"),
                  "Ctrl-N   " + guiText("EditorWorkspace", "New file"),
                  "Ctrl-W   " + guiText("SidebarTabs", "Close tab"),
                  "Ctrl-S / F5   " + guiText("PathDialog", "Save"),
                  "Ctrl-G / Ctrl-L   " + guiText("SourceBar", "Go to line"),
                  "Ctrl-F   " + guiText("CodeEditor", "Find"),
                  "Ctrl-R   " + guiText("PathDialog", "Replace"),
                  "F3   " + guiText("CodeEditor", "Next match"),
                  "F4   " + guiText("CodeEditor", "Previous match"),
                  "Alt-Z   " + guiText("SourceBar", "Word wrap"),
                  "Ctrl-Z   " + guiText("EditMenu", "Undo"),
                  "Ctrl-Y   " + guiText("EditMenu", "Redo")});
  guide.Groups.emplace_back(
      "Git",
      QStringList{"/git   " + guiText("EditorWorkspace", "Source control"),
                  "F7   " + guiText("CodeEditor", "Next change"),
                  "F8   " + guiText("CodeEditor", "Previous change"),
                  "Ctrl-O   " + guiText("EditorWorkspace", "Edit file"),
                  "N   " + guiText("GitDiffNavigator", "Next changed file"),
                  "P   " + guiText("GitDiffNavigator", "Previous changed file"),
                  "← / →   " + guiText("CodeEditor", "Compare side by side"),
                  "S   " + guiText("CodeEditor", "Stage selected lines") +
                      " / " + guiText("CodeEditor", "Unstage selected lines")});
  const bool diff = Current == Page::Reader && EvidenceId.isEmpty() &&
                    (ReaderLayout || ReaderLanguage == "diff");
  const int first = Current == Page::File   ? 2
                    : !EvidenceId.isEmpty() ? 1
                    : diff                  ? 3
                                            : 0;
  std::rotate(guide.Groups.begin(), guide.Groups.begin() + first,
              guide.Groups.end());
  if (Preview) {
    guide.Groups.insert(
        guide.Groups.begin(),
        {guiText("Main", "Project files"),
         {"Ctrl-G / Ctrl-L   " + guiText("SourceBar", "Go to line"),
          "Alt-Z   " + guiText("SourceBar", "Word wrap"),
          "Ctrl-Y   " + guiText("SourceBar", "Copy file location"),
          "Ctrl-O   " + guiText("EditorWorkspace", "Edit file")}});
  }
  if (Passage) {
    QStringList keys{"F6   " + TerminalText::tr("Select text"),
                     "← → ↑ ↓   " + TerminalText::tr("Extend selection"),
                     "Space   " + TerminalText::tr("Set start"),
                     "Enter   " + guiText("SelectionActions", "Quote")};
    if (canAskSeparately(Passage->Message))
      keys << "F5   " + guiText("SelectionActions", "Ask separately");
    if (!isSide())
      keys << "Ctrl-B   " + guiText("SelectionActions", "Ask in side chat");
    keys << "Ctrl-Y   " + guiText("MarkdownView", "Copy selected text");
    guide.Groups.insert(guide.Groups.begin(),
                        {TerminalText::tr("Select text"), keys});
  }
  if (!FollowUp.isEmpty()) {
    QStringList keys;
    if (Current == Page::Field) {
      keys = followUpEditorKeys();
    } else {
      if (More)
        keys << "Enter   " + MoreLabel;
      for (const auto &key : ReaderKeys)
        keys << key.Hint;
      keys << TerminalText::tr("Ctrl-F Find") << TerminalText::tr("Esc Chat");
    }
    guide.Groups.insert(guide.Groups.begin(),
                        {guiText("ChatTranscript", "Follow-ups"), keys});
  }
  Guide = std::move(guide);
}

void WorkspaceScreen::executeChoice(size_t index) {
  // The selected callback can rebuild this very list or start a new dialog.
  auto action = Choices[index].Select;
  if (Current == Page::Commands) {
    if (Ticket) {
      Feedback = TerminalText::tr(
          "Waiting for the submitted input to be acknowledged.");
      return;
    }
    saveDraft();
    Feedback.clear();
    const auto input = Filter.startsWith('/') ? Filter.mid(1) : Filter;
    const auto split = input.indexOf(' ');
    Argument = split >= 0 && matchesToken(Choices[index], input.left(split))
                   ? input.mid(split + 1).trimmed()
                   : QString{};
  }
  action();
  Argument.clear();
}

bool WorkspaceScreen::handleCommand(Event event) {
  if ((event == Event::ArrowLeft || event == Event::ArrowRight) &&
      (Current == Page::Sessions || Filter.isEmpty() || Filter == "/") &&
      !Sections.empty()) {
    Section =
        (Section + (event == Event::ArrowRight ? 1 : Sections.size() - 1)) %
        Sections.size();
    Selected = 0;
    return true;
  }
  if (Current == Page::Sessions) {
    if (event == Event::F6 || event == Event::CtrlO) {
      auto matching = matches();
      if (!Ticket && static_cast<size_t>(Selected) < matching.size()) {
        auto show = Choices[matching[Selected]].Details;
        if (show)
          show();
      }
      return true;
    }
    return false;
  }
  if (Slash && event == Event::Backspace && Filter.isEmpty()) {
    chat();
    return true;
  }
  if (Slash && event.is_character()) {
    const auto part = QString::fromStdString(event.character());
    if (part == " " && !Filter.contains(' ') &&
        std::none_of(Choices.begin(), Choices.end(),
                     [this](const Choice &choice) {
                       return matchesToken(choice, Filter);
                     })) {
      Filter += part;
      restoreSlashDraft();
      return true;
    }
    if (!Filter.contains(' ') && (part == "/" || part == "／" || part == "\\" ||
                                  part == "." || part == ":")) {
      Filter += part;
      restoreSlashDraft();
      return true;
    }
  }
  if (event == Event::Tab || (Slash && event == Event::F5)) {
    const auto matching = matches();
    if (static_cast<size_t>(Selected) >= matching.size())
      return true;
    const auto index = matching[Selected];
    auto token = Choices[index].Command;
    if (event == Event::Tab) {
      if (!token.isEmpty()) {
        const auto input = Filter.startsWith('/') ? Filter.mid(1) : Filter;
        const auto split = input.indexOf(' ');
        const auto suffix =
            split >= 0 && matchesToken(Choices[index], input.left(split))
                ? input.mid(split)
                : QString{};
        Filter = (Filter.startsWith('/') ? "/" : "") + token + suffix;
        Selected = 0;
      }
    } else if (matchesToken(Choices[index], Filter.section(' ', 0, 0)))
      executeChoice(index);
    return true;
  }
  return false;
}

void WorkspaceScreen::options(Options sheet) {
  Sheet = std::move(sheet);
  showOptions();
}

void WorkspaceScreen::showOptions(int focus) {
  picker(Sheet.Title);
  Current = Page::Options;
  Back = Sheet.Back;
  for (int i = 0; i < Sheet.Rows.size(); ++i) {
    const auto &row = Sheet.Rows[i];
    if (!row.VisibleIf.isEmpty() && !Sheet.Data.value(row.VisibleIf).toBool())
      continue;
    if (i == focus)
      Selected = static_cast<int>(Choices.size());
    auto value = Sheet.Data.value(row.Key);
    QString text = value.toString();
    if (value.typeId() == QMetaType::Bool)
      text = value.toBool() ? "[✓]" : "[ ]";
    else if (const auto index = row.Values.indexOf(text); index >= 0)
      text = row.Names.value(index, text);
    // Keep switches and choices lined up. Searching still accepts the value,
    // even if the terminal is too narrow for both columns.
    const auto display =
        text.isEmpty() ? QStringLiteral("—") : text.simplified();
    const bool choice =
        value.typeId() == QMetaType::Bool || !row.Values.isEmpty();
    choose(choice ? row.Label : row.Label + "   ·   " + display,
           [this, i] { editOption(i); });
    if (choice) {
      Choices.back().Trailing = display;
      Choices.back().Aliases = display;
    } else if (row.Path == PathKind::File)
      Choices.back().FullTitle = text.simplified();
  }
  choose("F5   " + Sheet.ApplyLabel, [this] { applyOptions(); });
}

void WorkspaceScreen::applyOptions() {
  // A successful action can immediately open another form.
  auto apply = Sheet.Apply;
  const auto data = Sheet.Data;
  apply(data);
}

void WorkspaceScreen::editOption(int index) {
  const auto row = Sheet.Rows.at(index);
  const auto value = Sheet.Data.value(row.Key);
  if (value.typeId() == QMetaType::Bool) {
    Sheet.Data[row.Key] = !value.toBool();
    Feedback.clear();
    showOptions(index);
    return;
  }
  if (!row.Values.empty()) {
    picker(row.Label);
    for (qsizetype i = 0; i < row.Values.size(); ++i) {
      const auto option = row.Values[i];
      const bool selected = option == value.toString();
      if (selected)
        Selected = static_cast<int>(i);
      choose((selected ? "• " : "  ") + row.Names.value(i, option),
             [this, index, key = row.Key, option] {
               Sheet.Data[key] = option;
               showOptions(index);
             });
    }
  } else {
    ask(row.Label, value.toString(),
        [this, row, index, value](const QString &input) {
          QVariant updated = input;
          if (value.typeId() == QMetaType::Int ||
              value.typeId() == QMetaType::LongLong) {
            bool ok = false;
            auto number = input.toLongLong(&ok);
            if (!ok || number < 0) {
              Feedback = TerminalText::tr("Enter a non-negative whole number.");
              return false;
            }
            updated = number;
          }
          Sheet.Data[row.Key] = updated;
          Feedback.clear();
          showOptions(index);
          return false;
        });
    Multiline = row.Multiline;
    FieldPath = row.Path;
  }
  Back = [this, index] { showOptions(index); };
}
} // namespace neverd::harness::terminal
