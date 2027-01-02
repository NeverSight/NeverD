//===- TerminalScreen.h - Harness terminal workspace view ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share the active conversation and navigation between terminal views.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALSCREEN_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALSCREEN_H

#include "../neverd-harness-gui/app/PathDirectory.h"
#include "../neverd-harness-gui/app/ProjectGit.h"
#include "Terminal.h"
#include "TerminalDocument.h"
#include "TerminalMarkdown.h"
#include "TerminalSyntax.h"
#include "TerminalText.h"
#include "client/ProjectText.h"
#include "client/WorkspaceClient.h"

#include <QCoreApplication>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QVariantMap>
#include <algorithm>
#include <array>
#include <deque>
#include <ftxui/component/app.hpp>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/dom/elements.hpp>
#include <ftxui/screen/box.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::harness::terminal {
using ftxui::App;
using ftxui::Component;
using ftxui::Element;
using ftxui::Event;

QString field(const QVariantMap &row, const char *key);
QString plain(QString value, bool multiline = false);
QString localStamp(const QString &utc, bool compact = false);
QString speakerLabel(const QString &role);
int columns(const QString &value);
QString statusLabel(const QString &status);
QString reportText(const QVariantMap &report, const QVariantMap &profile = {});
QString effortName(const QString &level);
QString accessLabel(const QString &mode);
int imageCount(const QVariantList &context);
QString imageSummary(int count);
QString inputSummary(const QVariantMap &row);
struct ImagePreview;

// Reuse the desktop catalog already loaded by installTranslations(). The
// catalog check resolves these keys against all desktop translations.
inline QString guiText(const char *context, const char *source) {
  return QCoreApplication::translate(context, source);
}

enum class Page {
  Home,
  Chat,
  Workspace,
  Sessions,
  Picker,
  Queue,
  Commands,
  Options,
  File,
  Image,
  Confirm,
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
  QString Command, Aliases;
  std::function<void()> Details = {};
  QString Summary = {};
  QString FullTitle = {}, Trailing = {};
  qsizetype ChatTitleEnd =
      0; // End of the name in Label, before project and status.
};
enum class PathKind { None, File, Directory, Save };
struct Option {
  QString Key, Label;
  QStringList Values = {}, Names = {};
  bool Multiline = false;
  PathKind Path = PathKind::None;
  QString VisibleIf = {}; // Boolean field in the same form.
};

struct Options {
  QString Title;
  QVariantMap Data;
  QList<Option> Rows;
  QString ApplyLabel;
  std::function<void(const QVariantMap &)> Apply;
  std::function<void()> Back = {};
};

struct SearchHit {
  qsizetype Message;
  qsizetype Position; // UTF-16 offset into the display text.
  bool operator==(const SearchHit &) const = default;
};

struct EvidencePosition {
  // UTF-8 offsets in the two independent views. Table rows can change
  // length when columns are fitted to a new width.
  qsizetype Raw = 0, Formatted = 0;
  size_t Row = 0;
  int Choice = -1;
  // Reopening a page or switching its presentation keeps the originating row.
  std::function<void()> DraftBack;
};

struct LocatedPassage {
  qsizetype Message;
  QString Id, Run;
  qsizetype Begin, End; // Byte offsets, as used by wrapped transcript lines.
  bool Jump;
};

struct Line {
  std::string Text;
  LineKind Kind = LineKind::Text;
  qsizetype SourceOffset = -1;
  TextRanges Colors = {};
  int Number = 0;
  bool isBody() const {
    return Kind != LineKind::UserHeading && Kind != LineKind::ReplyHeading;
  }
};

class WorkspaceScreen : public QObject {
public:
  WorkspaceScreen(WorkspaceClient &client, App &screen, TerminalState &state);
  Component component();

private:
  using Action = std::function<void()>;
  WorkspaceClient &Client;
  App &Screen;
  TerminalState &State;
  Page Current = Page::Chat;
  Component Composer, Entry, ProviderForm;
  std::string Draft, FieldValue;
  int DraftCursor = 0, FieldCursor = 0;
  int DraftWidth = 0, FieldWidth = 0;
  QString ProjectId, SessionId, SideId, Feedback, Title, Body, ApprovalId,
      EvidenceId, EvidenceHistoryId;
  QTimer SaveDraft, FinishClose;
  qint64 Ticket = 0;
  QString StoppingRun;
  Action ResumeAfterStop;
  bool Pasting = false, BracketedPasteConfirmed = false, PasteAfterCR = false;
  QPointer<SideChatClient> ObservedSide;

  // Mouse input is opt-in. The DOM keeps references to the rendered boxes.
  struct ClickTarget {
    ftxui::Box Bounds;
    QString Id;
    Action Run;
  };
  struct Click {
    Page View;
    int X, Y;
    QString Id;
  };
  std::deque<ClickTarget> ClickTargets;
  std::optional<Click> Press;
  Element clickable(Element content, QString id, Action run);
  Element listItem(Element row, int index, const QString &caption);
  Element shortcut(Element content, const QString &key);
  Element commandLink(Element content, const QString &command);
  Element shortcuts(const QString &hint, int width);
  void handleMouse(const ftxui::Mouse &mouse);
  void scrollTranscript(int lines);

  // Conversation and search.
  QList<QJsonObject> Messages, WrappedMessages;
  QString LastOutputRate;
  bool OutputRateDirty = true;
  struct TranscriptLayout {
    std::vector<std::vector<Line>> Blocks;
    std::vector<size_t> Offsets;
    size_t Rows = 0;

    size_t size() const { return Rows; }
    size_t messageAt(size_t row) const;
    const Line &operator[](size_t row) const;
  } Transcript;
  int TranscriptWidth = 0, Top = 0, ReaderTop = 0, Selected = 0, PageRows = 1;
  bool TranscriptDirty = true, Follow = true;
  qsizetype ExpandedMessage = -1;
  QString Filter, SearchedFor;
  QStringList SearchBodies;
  std::vector<SearchHit> SearchHits;
  std::optional<LocatedPassage> Located;
  bool SearchDirty = false;
  int SearchMode = 0;
  bool MatchCase = false;
  bool Revisiting = false;
  QList<std::tuple<QString, QString, QString>> PreviousChats, NextChats;
  QMap<std::tuple<QString, QString, QString>, qint64> Alerts;

  // Picker, forms and actions for the current page.
  struct PickerSection {
    QString Label;
    std::vector<size_t> Items;
  };
  std::vector<Choice> Choices;
  struct ConversationIndex {
    struct Position {
      qsizetype Message, Offset;
      int Row;
    };
    QString Language;
    QVariantMap Plan;
    bool Showing = false;
    std::vector<Choice> Entries;
    std::vector<Position> Positions;
    std::optional<QString> Query;
    std::vector<size_t> Results;
    int LastPrompt = 0;
  };
  std::optional<ConversationIndex> MapIndex;
  QString EmptyChoices;
  // Freeze the listed file names until the user expands a directory. A
  // filter (including a pasted location) must never crawl the project.
  std::optional<QHash<QString, size_t>> ListedFiles;
  std::vector<PickerSection> Sections;
  size_t Section = 0;
  std::function<bool(QString)> AcceptField;
  PathKind FieldPath = PathKind::None;
  PathDirectory Directory;
  bool Browsing = false, Hidden = false, BySize = false, Descending = false;
  PathKind BrowseKind = PathKind::None;
  QString SaveName, FieldBase;
  std::function<void(QString)> RestorePath;
  Action Back, Accept, More;
  QString MoreLabel;
  Options Sheet;
  bool Multiline = false;
  bool SecretField = false;
  // Only document filters preserve outer spaces in a single-line field.
  // Buffer a paste until we know it contains exactly one line.
  std::optional<std::string> FilterPaste;
  bool Slash = false;
  QString Argument;

  // Reader, evidence and inspection.
  QList<qint64> EvidenceOffsets;
  qint64 EvidenceNext = -1;
  qsizetype EvidenceHeaderLines = 0;
  int EvidenceRevisionWidth = 0;
  // The translated metadata follows the terminal's text direction. Keep
  // evidence and file contents in source order, including during selection.
  bool readerSourceOrder(const Line &line) const {
    return Preview ||
           (!EvidenceId.isEmpty() && line.Number > EvidenceHeaderLines);
  }
  QString DocumentHeader;
  DocumentOrigin PendingParent;
  QList<DocumentOrigin> DocumentHistory;
  QString WrappedReaderBody, ReaderLanguage;
  std::vector<Line> ReaderLines;
  int ReaderWidth = 0;
  bool ReaderFinding = false;
  // Source byte to align on the next wrap (file jump or table reflow).
  std::optional<qsizetype> ReaderAnchor;
  std::optional<std::pair<qsizetype, qsizetype>> ReaderSelection;
  // Only readers with an explicit source offer passage actions. An ordinary
  // status panel or confirmation must not be transferred as a quotation.
  struct PassageSource {
    QString Title;
    Action Reopen;
    QVariantMap Message = {};
    qsizetype Offset = 0;
  };
  using Cell = std::pair<qsizetype, qsizetype>;
  struct PassageMark {
    Cell Anchor, Cursor;
    QString Body;
    int Column = -1;
    bool Dragging = false;
    bool Moved = false;
    Cell range() const {
      return {std::min(Anchor.first, Cursor.first),
              std::max(Anchor.second, Cursor.second)};
    }
  };
  std::optional<PassageSource> Passage;
  std::optional<PassageMark> Mark;
  std::deque<ftxui::Box> ReaderBoxes;
  void passageAction(const Event &event);
  bool handlePassage(const Event &event);
  bool dragPassage(const ftxui::Mouse &mouse);
  void askInSideChat(const QString &text, Action back = {});
  void showMessageText(const QVariantMap &row, const QString &title,
                       const QString &text, const QString &language,
                       qsizetype offset = 0);
  // Files can be read without opening a writable buffer. Keep horizontal
  // movement independent of wrapping and scroll state in the editor.
  struct PreviewPane {
    QString Path, Location;
    int Digits;
    int Left = 0, Longest = 0;
    std::optional<qsizetype> Reveal = {};
  };
  std::optional<PreviewPane> Preview;
  bool WrapPreview = true;
  QString previewLocation() const;
  void togglePreviewWrap();
  void positionPreview(int width);
  int ReaderStart = 0;
  // Half-open UTF-8 byte ranges in the displayed reader body.
  QList<std::pair<qsizetype, qsizetype>> ReaderHits;
  QString ReaderQuery;
  qint64 ReaderMatch = -1;
  // Keys belong to one details page, and never fire while typing a filter.
  struct ReaderKey {
    Event Key;
    QString Hint;
    Action Run;
    std::function<bool()> Available = {};

    bool enabled() const { return !Available || Available(); }
  };
  std::vector<ReaderKey> ReaderKeys;
  std::function<StyledText(int)> ReaderLayout;
  int LayoutWidth = 0;
  QString PendingModes, PendingInspection;
  bool PendingReview = false;

  // Editor and Git.
  QMap<QString, OpenFile> &Buffers = State.files;
  QString ReplaceText, LastClosed;
  QList<std::pair<QString, int>> PreviousFiles, NextFiles;
  QString BufferPath, FindText;
  int FileCursor = 0;
  std::string FileText;
  EditorSyntax FileSyntax;
  Component FileInput;
  bool FileMatchCase = false, FileWholeWord = false;
  bool FileMatchesPatch = false;
  ProjectGit Git;
  QString GitRoot, GitQuery;
  bool GitByAuthor = false;
  Action GitReady;

  // Provider requests, tool management and updates.
  enum class ProviderHint { None, Draft, Browse, Both, Url, Model };
  ProviderHint SetupHint = ProviderHint::None;
  std::array<Component, 4> ProviderInputs;
  std::array<std::string, 4> ProviderValues;
  std::array<int, 4> ProviderCursors{};
  QVariantMap PickedModel;
  int ModelListRequest = 0;
  bool FetchingModels = false, ReplaceDefaultUrl = false;
  QVariantMap ProviderConfig;
  QVariantMap ProviderPassage;
  QString ProviderMcp, AdvisorAnswer;
  bool CheckingConnection = false, CheckingContext = false,
       CheckingSubscription = false, SelectingAdvisor = false;
  bool ClearKey = false;
  int ContextId = 0;
  QString AdvisorRequest;
  bool SelectingModel = false;
  QStringList ToolImport;
  bool GatewayTest = false;
  int ToolRequest = 0;
  QVariantMap ToolProfile;
  QProcess UpdateCheck;
  QTimer UpdateTimeout;
  QString UpdateReport, UpdateOffer, UpdateChannel;
  bool OnUpdates = false, UpdateCancelled = false;

  // Terminal session, painting and keyboard dispatch.
  Element fileView(int width, int height);
  bool isSide() const { return side() != nullptr; }
  auto chatKey() const { return std::make_tuple(ProjectId, SessionId, SideId); }
  void restoreDraft();
  void editDraft(Event event);
  void saveDraft();
  void syncSession();
  void chat();
  void picker(QString title);
  void choose(QString caption, std::function<void()> action);
  void setProviderValue(size_t index, const QString &value);
  void ask(QString title, QString initial, std::function<bool(QString)> action);
  void askPath(PathKind kind, QString title, QString initial,
               std::function<bool(QString)> action, QString base = {});
  void browsePath();
  void enterDirectory(const QString &folder);
  void showDirectory();
  void directoryActions();
  void finishPath(const QString &path = {});
  QStringList localPaths(const QString &text);
  void reader(QString title, QString body);
  void reconnect();
  bool listPage() const {
    return Current == Page::Home || Current == Page::Workspace ||
           Current == Page::Sessions || Current == Page::Picker ||
           Current == Page::Queue || Current == Page::Commands ||
           Current == Page::Options || Current == Page::ProviderModels ||
           Current == Page::Search;
  }
  void search();
  void updateSearch();
  QString searchLabel(int index, int width) const;
  void locate(int index);
  void stepMatch(int direction);
  Element transcript(int width, int rows);
  Element home(int width, int height);
  Element conversation(int width, int height, bool setup);
  Element pickerView(int width, int height, bool &hasDetails);
  Element readerView(int width, int height);
  Element providerView(int width, int height);
  Element setupHint(int width) const;
  bool needsSetup() const;
  void workspace();
  void activity();
  void evidence(const QString &run = {});
  void evidenceTurns();
  void readEvidence(const QString &id, qint64 offset = 0,
                    Action draftBack = {});
  void showEvidencePage(bool raw = false, EvidencePosition position = {});
  void wrapReader(int width);
  void approvals();
  void approval(QVariantMap request);
  void actions();
  Element sectionTabs(int width);
  void languages();
  void provider(QVariantMap settings = {});
  void configureDraftModel();
  void closeProvider();
  QString providerNotice(int width) const;
  void editProvider(Event event);
  void browseModels();
  void stopModelList();
  void returnToProvider();
  void saveProvider();
  // Help is read-only. Opening it must not close an active form or
  // clear an in-progress selection, search, provider test or file edit.
  struct GuidePage {
    std::vector<std::pair<QString, QStringList>> Groups;
    QString Filter;
    int Top = 0;
    int Rows = 1;
    int Last = 0;
    bool Paste = false;
  };
  std::optional<GuidePage> Guide;
  void help();
  bool handleGuide(const Event &event);
  Element guideView(int width, int height);
  void send(bool steer);
  QString steeringIssue(const QVariantMap &run) const;
  void quit();
  Element render();
  bool handle(Event event);
  bool handleList(Event event);

  // Command palette, forms and page transitions.
  void options(Options sheet);
  void showOptions(int focus = 0);
  void editOption(int index);
  void applyOptions();
  SideChatClient *side() const;
  bool running() const;
  QVariantMap usage() const;
  QString outputRate(const QVariantMap &run);
  QVariantMap sessionModel() const;
  QVariantList attachments() const;
  QVariantList pending() const;
  bool paused() const;
  bool stopping() const;
  void chooseResume(QString label);
  int stashed() const;
  void stop();
  void watchSide();
  void refreshMessages();
  void switchChat(bool useSide);
  void resetActions();
  void confirm(QString title, QString detail, Action action, Action back = {});
  void edit(QString title, QString initial,
            std::function<bool(QString)> action);
  void details(QString title, QString body, QString button, Action more);
  void command(QString token, QString label, Action action,
               QString aliases = {});
  void addCommands();
  void slashInput(QString input);
  void executeChoice(size_t index);
  bool handleCommand(Event event);
  void restoreSlashDraft();
  std::vector<size_t> matches();
  void buildSections();

  // Conversation picker, side chats, drafts and queued messages.
  void sessionCommands();
  void sessions(QString filter = {});
  void sessionActions(QVariantMap project, QVariantMap row);
  void renameChat(QString name = {});
  void archive();
  void deleteSession(QVariantMap project, QVariantMap session);
  void openSession(const QString &project, const QString &id);
  void relatedChats(QString query);
  void conversationMap(QString query);
  void buildConversationMap();
  void mapReply(qsizetype row, const QString &turn,
                const QHash<QString, QStringList> &steps);
  void togglePin();
  void exportChat(QString fileName = {});
  void sideChats();
  void queue(QString selected = {});
  Action promoteQueued(const QVariantMap &row, const QVariantMap &run);
  void queueItem(QVariantMap row);
  void swapDraft();
  void prompts(QString filter = {});
  void insertPrompt(const QString &text);

  // Local peer coordination and the optional, separate channel inbox.
  void sharingCommands();
  void coordination();
  void configureSharing(QVariantMap work);
  void peerActions(QVariantMap peer);
  void refreshSharing();
  void watchSharing(Action refresh);
  Action RefreshSharing;
  QVariantMap SharedSnapshot;
  bool InSharing = false;
  bool ChannelFromPeers = false;
  QString CollaborationConnection;
  QVariantMap CollaborationDefaults;
  struct ChannelRef {
    QString Project, Session, Connection, Grant;
  };
  struct ReviewedPost {
    QString Connection;
    qint64 Sent;
    QString Preview;
    Action Restore;
  };
  std::optional<ReviewedPost> Outgoing;
  void projectChannel(QString profile = {});
  void connectChannel(QVariantMap settings, QVariantMap defaults = {});
  bool channelRequest(const ChannelRef &target, const QString &action,
                      QVariantMap fields = {});
  void channelMessage(ChannelRef target, QVariantMap row);
  void composePost(ChannelRef target, QVariantMap parent, QString kind,
                   QString draft = {});
  void channelAgent();
  void enableAgent(ChannelRef target, QVariantMap settings);
  void divideWork(ChannelRef target, bool direct, QString objective = {});

  // Message actions, history, reply navigation and copy.
  void messagePicker(QString mode = {}, QString query = {});
  void messageDetails(const QVariantMap &row);
  void messageActions(QVariantMap message);
  void replyActions(const QVariantMap &message);
  qsizetype replyAfter(qsizetype input) const;
  QString messageRun(qsizetype index) const;
  struct ReplyInputs {
    QVariantList Kept;
    bool HasLaterUpdates = false;
  };
  void editQuestion(QVariantMap origin, ReplyInputs inputs, QString text);
  void reviewReply(QVariantMap origin, ReplyInputs inputs,
                   std::optional<QString> replacement = std::nullopt);
  void branch(QVariantMap message, QString mode);
  void outline(QVariantMap message);
  void jumpTo(const QVariantMap &message, qsizetype position = 0,
              qsizetype length = 0);
  void jumpToRow(qsizetype row, qsizetype position, qsizetype length);
  void editMessage(QVariantMap message);
  void copyText(const QString &text, Action back = {});
  void copyReply(QString index);
  void quoteSelection(QVariantMap message);
  void attachQuote(const QVariantMap &message, const QString &title,
                   const QString &text, qsizetype start);
  void locateQuote(QVariantMap anchor, const QString &title, Action back);
  void quoteMatches(QVariantMap message, QString quote, qsizetype from = 0);

  // An independent question belongs to one message version. The workspace
  // runtime owns its draft and history, separately from the main composer.
  QVariantMap FollowUp;
  struct FollowUpSection {
    LineKind Kind;
    QString Text;
  };
  std::vector<FollowUpSection> FollowUpSections;
  QTimer SaveFollowUp;
  bool canAskSeparately(const QVariantMap &message) const;
  void askSeparately(const QVariantMap &message, qsizetype start,
                     const QString &text);
  void openFollowUp(const QVariantMap &anchor);
  void showFollowUp(QVariantMap thread);
  void updateFollowUp(const QVariantMap &thread);
  void followUpActions();
  static QStringList followUpEditorKeys();
  void editFollowUp(QVariantMap thread);
  bool saveFollowUp();
  void rememberFollowUp();
  void recoverFollowUps();
  static QString followUpLabel(const QJsonObject &message);
  void followUpEntry(const QJsonObject &message, const QString &prefix = {});

  // Tool execution and turn usage.
  void execution(const QString &run, bool failedOnly = false);
  void callDetails(QVariantMap row, Action back);
  void usageView(const QVariantMap &entry);

  // Reader search, links and project navigation.
  void readerSearch();
  bool handleReaderSearch(Event event);
  void messageLinks(QString text, Action back = {});
  void openLink(const QString &href);
  void openDesktop(const QUrl &url);
  QStringList searchScopes() const;
  void saveLocation();
  void revisitChat(bool next);
  void inactiveProject(QVariantMap project);
  void messageSource(QVariantMap message);
  void findAgain(int step);
  void searchOptions();
  void nextChat(int delta);

  // Attachments, compaction, context transfer and costs.
  void reviewProtection(QVariantMap snapshot, QVariantMap source);
  void nextContext(bool selectAttachments = false);
  void compact();
  void compactionSources(QVariantMap snapshot, QVariantMap changes);
  void publicDraft(QVariantMap preview, QStringList ids = {}, int selected = 0);
  void costReport(QVariantMap tariff = {});
  void usageAlert();
  void contextMenu();
  void draftAttachments(Action back, const QVariantMap &selected = {});
  void reference(QVariantMap row, bool draft, Action back);
  void referenceDetails(QString title, QVariantList items, bool draft,
                        Action back);
  void addImages(const QString &initial, Action back, bool preview = false);
  void viewImage(const QVariantMap &row, bool draft, Action back,
                 bool queued = false);
  void selectImage(int index);
  Element imageView(int width, int height);
  QString imageHint(int width) const;
  bool dragImage(const ftxui::Mouse &mouse);
  void handleImage(const Event &event);
  std::shared_ptr<ImagePreview> Picture;
  Action PasteImage;
  void attachObject();
  void attachText();
  void previewReport(QVariantMap snapshot);
  void contextCommands();

  // Projects, objects and pending review.
  QStringList objectPaths() const;
  void objectOperations(QVariantMap object);
  void projectMenu();
  void review();
  void objectMenu();
  void addObjectPaths(const QString &project, const QString &initial = {});
  void inspect();
  void inspectQuery(const QString &id, const QString &query,
                    const QString &mode, const QString &label,
                    const DocumentOrigin &parent = {});
  void documentMenu(DocumentTarget target);
  void documentSearch(DocumentTarget target, QString scope, QString filter,
                      Action back);
  void requestDocument(const DocumentTarget &target, const QString &view,
                       int offset = 0, const QString &filter = {});
  void documentActions(const DocumentPage &page, int choice);
  void evidenceOptions(bool raw, EvidencePosition position, QString preview);
  void showModes();
  void showReview(QVariantMap entry);
  void projectCommands();

  // Project files and editor buffers.
  void rememberFile();
  void fileUndo(bool redo);
  void fileMatch(int direction, bool replace, bool all);
  void openLocation(const QString &input, bool create, QString location = {});
  void fileHistory(bool next);
  void selectFile(const QString &path, int cursor);
  void fileSelection(QString range = {});
  bool dirtyFiles() const;
  void openBuffer(const QString &path);
  void snapshotFile();
  bool saveBuffer();
  void fileTabs();
  void fileActions();
  void codeModes(const QString &detected, const QString &selected,
                 std::function<void(QString)> apply, Action back);
  void fileFind(bool replace = false);
  void fileLine();
  void closeBuffer();
  void reloadBuffer();
  bool handleFile(Event event);
  void changeLine(int direction, bool duplicate);
  std::pair<QString, QString> fileQuery() const;
  void files(QString query = {}, bool edit = false, int selected = 0);
  void editFile(QString path, bool create);
  void filePage(const QString &path, const QString &location, Action back,
                QString mode = {}, int top = -1);

  // Git change review and history.
  void gitSelection();
  void gitRange(bool split);
  bool gitFileModified() const;
  bool gitCanEdit() const;
  bool matchesPatch(const OpenFile &file) const;
  bool reviewingFile() const;
  void previewFileChange(bool previous);
  void fileGitActions();
  void gitBlock(int row, Action back);
  void gitFileKeys();
  void gitKeys(int row, Action back);
  struct GitComparison;
  StyledText splitPatch(int width, GitComparison &view);
  void gitMenu();
  void gitWait(Action next);
  void gitChanges(bool staged);
  void gitDiff();
  void gitHunks();
  void gitHistory(int page = 0, QString path = {}, QString query = {},
                  bool author = false);
  void gitLog();
  void gitCommit();
  void gitRemote(QString name);
  void gitCompare();
  void git();

  // Research, goals, memory and experts.
  void showMemoryEntry(QVariantMap entry, const QString &object, bool shared);
  void expertOptions(QString name, bool check);
  void expertQuestion(const QVariantMap &previous = {});
  QString expertStatus() const;
  void batchOptions();
  void objectTransfer(QString object, bool importing);
  void memory();
  void memoryEntries(QString object, QVariantList entries, bool shared);
  void research();
  void goal(QString objective = {});
  void experts();
  void researchCommands();

  // Providers, per-chat overrides and advisor.
  void auxiliarySignals();
  void showSubscription();
  void chooseChatModel();
  void configureAdvisor(QString model = {});
  void checkModelContext();
  void receiveContext(int id, int tokens, const QString &error,
                      const QVariantMap &capabilities);
  void setChatOverride(QString key, QVariant value);
  void advancedProvider();
  QVariantMap providerValues() const;
  void chatModel();
  void effort(QString requested = {});
  void advisor(QString query = {});
  void providerOptions();
  void connection();
  void modelCommands();

  // Workspace preferences and prompt layers.
  void selectTargetPrompt();
  void workspaceAccess();
  void guiPreferences();
  void toolAccess();
  void promptLayers(QVariantMap settings);
  void workspaceSettings();
  void settingsCommands();

  // Tool Center, integration clients and backups.
  void clientMenu();
  void toolSignals();
  void clientHistory(QVariantMap client);
  void backupSelection(QVariantMap report, QString mode);
  void sourceMenu(bool plugin);
  void backupMenu();
  void manageClient(QVariantMap client);
  void backupKey(QString mode, QVariantMap report);
  void toolResult(const QString &title, const QVariantMap &report,
                  QVariantMap profile = {});
  void applyTool(const QStringList &args, QVariantMap profile = {});
  void tools();
  void toolSource(const QVariantMap &provider);

  // Release checks and installation handoff.
  void updates();
  void checkUpdates(bool manual);
  void updateSignals();
};
} // namespace neverd::harness::terminal

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALSCREEN_H
