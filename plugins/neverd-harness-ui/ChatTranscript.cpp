//===- ChatTranscript.cpp - Floating Harness messages
//-----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ChatTranscript.h"

#include "ChatExecution.h"
#include "ChatPassage.h"
#include "ChatPicker.h"
#include "ChatUsage.h"
#include "MessageText.h"

#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QHBoxLayout>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QScrollBar>
#include <QStyle>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextFragment>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtMath>
#include <algorithm>
#include <utility>

namespace neverd::gui::pluginui {
namespace {
constexpr int BubblePadding = 14;
constexpr int UserWidthPercent = 82;
const auto AssistantName = QStringLiteral("NeverD");
} // namespace

class ChatTranscript::Bubble final : public QFrame {
public:
  Bubble(bool user, ChatTranscript &owner)
      : QFrame(owner.widget()), User(user), Owner(owner) {
    setObjectName(User ? "NeverDHarnessUserMessage" : "NeverDHarnessReply");
    setAttribute(Qt::WA_StyledBackground);
    // Never taller than its text: a message that unwraps gives back the
    // height its wrapped lines took.
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(BubblePadding, 11, BubblePadding, 12);
    layout->setSpacing(6);
    Speaker =
        new QLabel(User ? ChatTranscript::tr("You") : AssistantName, this);
    Speaker->setObjectName("NeverDHarnessSpeaker");
    Header = new QHBoxLayout;
    Header->setSpacing(2);
    Speaker->setMinimumWidth(0);
    Speaker->setTextFormat(Qt::PlainText);
    Header->addWidget(Speaker);
    if (!User) {
      Timing = new QToolButton(this);
      Timing->setObjectName("NeverDHarnessTurnDetails");
      Timing->setAttribute(Qt::WA_MacShowFocusRect, false);
      Timing->setFocusPolicy(Qt::TabFocus);
      Timing->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
      Timing->setIconSize({12, 12});
      Timing->hide();
      Header->addWidget(Timing);
      connect(Timing, &QToolButton::clicked, this, [this] {
        if (!Stats) {
          Stats = new QLabel(this);
          Stats->setObjectName("NeverDHarnessTurnStats");
          Stats->setTextFormat(Qt::PlainText);
          Stats->setTextInteractionFlags(Qt::TextSelectableByMouse);
          Stats->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
          Stats->setWordWrap(true);
          Stats->hide();
          static_cast<QVBoxLayout *>(this->layout())->insertWidget(1, Stats);
        }
        Stats->setVisible(Stats->isHidden());
        updateTiming();
      });
    }
    Header->addStretch();
    const auto add = [this, &owner](Tool action) {
      auto *button = owner.Button(action, this);
      connect(button, &QToolButton::clicked, this, [this, &owner, action] {
        if (action == Tool::Quote && Owner.PassageControls &&
            Body->hasFocus() && Body->textCursor().hasSelection()) {
          const auto anchor = selection();
          if (!anchor.isEmpty())
            Owner.QuotePassage(anchor);
          return;
        }
        // Only the bubble opens the editor. History and Ctrl+Up still
        // insert a paragraph into the current draft.
        const bool resend =
            CanResend && (action == Tool::Edit || action == Tool::Reuse);
        owner.Trigger(resend ? Tool::SendFromHere : action, EditKey, Source);
      });
      Header->addWidget(button);
      return button;
    };
    Copy = add(Tool::Copy);
    Edit = add(Tool::Edit);
    Use = add(User ? Tool::Reuse : Tool::Quote);
    layout->addLayout(Header);
    Body = new MessageText(owner.Appearance, this);
    Body->QuoteEnabled = Owner.Quote->isEnabled();
    Body->QuoteSelection = [this](const QString &text) {
      const auto anchor = selection();
      if (!anchor.isEmpty())
        Owner.QuotePassage(anchor);
      else
        Owner.Trigger(Tool::Quote, {}, text);
    };
    connect(Body, &QTextBrowser::selectionChanged, this, [this] {
      if (Owner.PassageControls && !PassageId.isEmpty() && !Source.isEmpty() &&
          Body->hasFocus())
        Owner.selectionChanged(Body);
    });
    Body->ExtendMenu = [this](QMenu &menu) {
      const auto anchor = selection();
      if (!anchor.isEmpty()) {
        auto *ask = menu.addAction(
            chatIcon("comment", Colors(Owner.Appearance)("IconNavigation")),
            ChatTranscript::tr("Ask separately"), this,
            [this, anchor] { Owner.AskPassage(anchor); });
        ask->setObjectName("NeverDHarnessAskSelectionMenu");
      }
      if (!Owner.ThreadControls || !Owner.CommandsEnabled || !Branchable)
        return;
      menu.addSeparator();
      const auto label = User ? QCoreApplication::translate(
                                    "ChatComposer", "Rewind to a question")
                              : QCoreApplication::translate(
                                    "ChatTranscript", "Fork into a new chat");
      auto *item = menu.addAction(
          chatIcon(User ? "undo" : "source_control_flow",
                   Colors(Owner.Appearance)("SecondaryText")),
          label, this, [this, key = EditKey, text = threadText()] {
            Owner.Trigger(User ? Tool::Rewind : Tool::Fork, key, text);
          });
      item->setObjectName("NeverDHarnessBranch");
    };
    layout->addWidget(Body);
    connect(Body, &QTextBrowser::anchorClicked, this,
            [this](const QUrl &url) { Owner.Navigate(url, Body); });
  }

  bool User;

  bool canBranch(Tool action) const {
    return Branchable && action == (User ? Tool::Rewind : Tool::Fork);
  }
  const QString &key() const { return EditKey; }

  void setPictures(ChatPictures pictures) {
    if (!Images && pictures.isEmpty())
      return;
    if (!Images) {
      Images = new ChatImages(this);
      Images->Read = Owner.ReadPicture;
      Images->Attach = Owner.AttachPicture;
      static_cast<QVBoxLayout *>(layout())->insertWidget(1, Images);
    }
    Images->setPictures(std::move(pictures));
  }

  QJsonObject selection() const {
    const auto cursor = Body->textCursor();
    if (!Owner.PassageControls || PassageId.isEmpty() ||
        !cursor.hasSelection() || Source.isEmpty())
      return {};
    const auto text =
        cursor.selectedText().replace(QChar::ParagraphSeparator, '\n');
    return QJsonObject::fromVariantMap(Body->renderer().selectPassage(
        PassageId, CurrentVersion, cursor.selectionStart(), text));
  }

  bool matches(const QJsonObject &anchor) const {
    return !PassageId.isEmpty() && anchor["messageId"] == PassageId &&
           anchor["version"].toInt(1) == CurrentVersion;
  }

  QJsonObject identity() const {
    return {{"messageId", PassageId}, {"version", CurrentVersion}};
  }

  QString followUpTitle() const { return FollowUpTitle; }
  QJsonArray quotes() const { return Quotes ? Quotes->quotes() : QJsonArray{}; }
  void setPassages(const QJsonObject &entry) {
    PassageId = entry["passageId"].toString();
    const auto quotes = entry["quotedPassages"].toArray();
    if (!quotes.isEmpty() && !Quotes) {
      Quotes = new ChatQuotes(Owner.Appearance, false, this);
      static_cast<QVBoxLayout *>(layout())->insertWidget(1, Quotes);
      connect(Quotes, &ChatQuotes::jump, this,
              [this](const QJsonObject &anchor) { Owner.ShowQuote(anchor); });
    }
    if (Quotes)
      Quotes->setQuotes(quotes);
    FollowUpTitle = entry["followUpTitle"].toString();
    FollowUpCount = entry["followUpCount"].toInt(-1);
    Draft = entry["hasFollowUpDraft"].toBool();
    if (FollowUpCount >= 0 && !Resume) {
      Resume = new QToolButton(this);
      Resume->setObjectName("NeverDHarnessResumePassage");
      Resume->setFocusPolicy(Qt::TabFocus);
      Resume->setCursor(Qt::PointingHandCursor);
      Resume->setAutoRaise(true);
      Resume->setIconSize({15, 15});
      Resume->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
      Header->insertWidget(Header->indexOf(Copy), Resume);
      connect(Resume, &QToolButton::clicked, this,
              [this] { Owner.AskPassage(identity()); });
    }
  }

  void setMessage(const QJsonObject &entry, const OpenLink &openLink,
                  const RequestExecution &request) {
    Running = entry.value("status") == "running";
    Source = entry.value("text").toString();
    Sending = entry.value("status") == "sending";
    if (User && !Sending) {
      ChatPictures pictures;
      for (const auto &item : entry["images"].toArray()) {
        const auto image = item.toObject();
        pictures.append(
            {image["title"].toString(), {}, image["key"].toString()});
      }
      setPictures(std::move(pictures));
    }
    setPassages(entry);
    Applied = entry.value("status") == "saved";
    Update = entry.value("inputKind") == "steer";
    // Older transcripts may carry a separate model's reply. Keep that
    // text readable, but don't allocate an empty label for new updates.
    const auto brief = entry.value("steerReply").toString();
    if (Update && !brief.isEmpty()) {
      if (!Brief) {
        Brief = new QLabel(this);
        Brief->setObjectName("NeverDHarnessBrief");
        Brief->setTextFormat(Qt::PlainText);
        Brief->setTextInteractionFlags(Qt::TextSelectableByMouse);
        Brief->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
        Brief->setWordWrap(true);
        static_cast<QVBoxLayout *>(layout())->addWidget(Brief);
      }
      Brief->setText(brief);
      Brief->setAccessibleName(AssistantName);
    }
    if (Brief)
      Brief->setVisible(Update && !brief.isEmpty());
    EditKey = entry.value("editKey").toString();
    CanResend = User && Owner.ReplyControls && !EditKey.isEmpty() &&
                entry["canResend"].toBool();
    if (!User)
      setVersions(entry);
    Branchable = !Update && !EditKey.isEmpty() && !Source.trimmed().isEmpty() &&
                 entry.value("status") == (User ? "saved" : "succeeded");
    Edited = entry.value("edited").toBool();
    Copy->setEnabled(!Source.isEmpty());
    Edit->setVisible(!EditKey.isEmpty() &&
                     (!User || !Source.isEmpty() || CanResend));
    const auto id = entry.value("runId").toString();
    const auto usage = entry.value("turnUsage").toObject();
    if (RunId != id || Usage != usage) {
      if (Stats)
        Stats->hide();
      Usage = usage;
      if (RunId != id || usage.value("hasExecution") == false) {
        delete Log;
        Log = nullptr;
      }
      RunId = id;
      if (!Log && !User && !RunId.isEmpty() &&
          usage.value("hasExecution") != false) {
        Log =
            new ChatExecution(RunId, openLink, request, Owner.Appearance, this);
        static_cast<QVBoxLayout *>(layout())->addWidget(Log);
      }
    }
    if (Running) {
      const auto date = QDateTime::fromString(
          entry.value("createdAt").toString(), Qt::ISODateWithMs);
      Started = date.isValid() ? date.toMSecsSinceEpoch() : 0;
    } else {
      Started = 0;
      Phase.clear();
    }
    if (Log)
      Log->setState(Running, Usage);
    updateLabels();
    refreshBody();
  }

  const QString &runId() const { return RunId; }
  bool live() const { return Running; }
  bool isUpdate() const { return Update; }
  bool applied() const { return Applied; }
  bool hasBrief() const { return Brief && !Brief->isHidden(); }
  void setPhase(const QString &text) {
    if (Phase != text) {
      Phase = text;
      refreshBody();
    }
  }

  QString tick() {
    if (!Timing || !Running || !Started)
      return {};
    const auto elapsed = QDateTime::currentMSecsSinceEpoch() - Started;
    const auto label =
        elapsed < 1000 ? QStringLiteral("<1s") : chatDuration(elapsed);
    if (Timing->text() != label)
      Timing->setText(label);
    return label;
  }

  void updateTiming() {
    if (!Timing)
      return;
    const auto elapsed = Usage.value("elapsedMs").toInteger(-1);
    if (Running) {
      Timing->setEnabled(false);
      Timing->setIcon({});
      Timing->setToolTip({});
      Timing->setAccessibleName({});
      Timing->setVisible(Started > 0);
      tick();
      return;
    }
    Timing->setVisible(elapsed >= 0);
    if (elapsed < 0)
      return;
    Timing->setEnabled(true);
    Timing->setCursor(Qt::PointingHandCursor);
    const bool shown = Stats && !Stats->isHidden();
    if (shown)
      Stats->setText(turnUsageText(Usage));
    const auto chevron = shown             ? "chevron_down-dark"
                         : isRightToLeft() ? "chevron_left-dark"
                                           : "chevron_right-dark";
    Timing->setIcon(
        chatIcon(chevron, Colors(Owner.Appearance)("SecondaryText")));
    Timing->setText(chatDuration(elapsed));
    const auto title =
        shown
            ? QCoreApplication::translate("ChatTranscript", "Hide token usage")
            : QCoreApplication::translate("ChatTranscript", "Show token usage");
    Timing->setAccessibleName(title + " · " + Timing->text());
    Timing->setToolTip(title);
  }
  ChatExecution *execution() const { return Log; }

  void setCommandsEnabled(bool enabled) {
    Edit->setEnabled(enabled);
    Use->setEnabled(enabled && (!Source.isEmpty() || CanResend));
    // The editor sits outside the transcript. Keep its source identifiable
    // even when the question and update have exactly the same text.
    const bool source =
        User && !EditKey.isEmpty() && EditKey == Owner.EditingKey;
    if (std::exchange(EditingSource, source) != source) {
      setProperty("editingSource", source);
      style()->unpolish(this);
      style()->polish(this);
      update();
    }
    if (Version) {
      const bool idle = enabled && !EditKey.isEmpty() && !Running;
      Previous->setEnabled(idle && CurrentVersion > 1);
      Next->setEnabled(idle && CurrentVersion < VersionCount);
    }
  }
  MessageText *body() const { return Body; }
  const QString &source() const { return Source; }
  // Rewind restores the exact question as a draft; the fork only needs a
  // plain excerpt for confirmation. The runtime owns the original text.
  QString threadText() const { return User ? Source : Body->toPlainText(); }
  bool isAnswer() const { return !User && !Running && !Source.isEmpty(); }
  void redisplay() {
    Displayed.clear();
    refreshBody();
  }
  QString markdown() const {
    auto message = QStringLiteral("## ") + Speaker->text() + "\n\n" + Source;
    if (hasBrief())
      message += "\n\n" + AssistantName + ": " + Brief->text();
    return message;
  }
  void updateLabels() {
    auto name = User ? ChatTranscript::tr("You") : AssistantName;
    if (Sending)
      name += " · " + QCoreApplication::translate("ChatTranscript", "Sending…");
    else if (Update)
      name += " · " + ChatTranscript::tr("Update");
    if (Edited)
      name += " · " + ChatTranscript::tr("Edited");
    Speaker->setText(name);
    updateTiming();
    const auto label = [](QToolButton *button, const QString &text) {
      button->setToolTip(text);
      button->setAccessibleName(text);
    };
    if (Quotes)
      Quotes->refresh();
    if (Resume) {
      Resume->setVisible(Owner.PassageControls && FollowUpCount >= 0 &&
                         !PassageId.isEmpty());
      Resume->setText(QString::number(FollowUpCount));
      Resume->setIcon(chatIcon(
          Draft ? "file_produce" : "comment",
          Colors(Owner.Appearance)(Draft ? "IconEdit" : "IconNavigation")));
      const auto title =
          Draft ? ChatTranscript::tr("Resume follow-up draft")
                : ChatTranscript::tr("Follow-ups: %1").arg(FollowUpCount);
      Resume->setAccessibleName(title + " · " + FollowUpTitle);
      Resume->setToolTip(Qt::convertFromPlainText(Resume->accessibleName()));
    }
    label(Copy, ChatTranscript::tr("Copy message"));
    label(Edit, ChatTranscript::tr("Edit message"));
    label(Use, CanResend ? ChatTranscript::tr("Send from here")
               : User    ? ChatTranscript::tr("Use as draft")
                         : ChatTranscript::tr("Quote in reply"));
    if (Version) {
      label(Previous, ChatTranscript::tr("Previous answer"));
      label(Next, ChatTranscript::tr("Next answer"));
    }
  }
  void retranslate() {
    updateLabels();
    if (Log)
      Log->retranslate();
    Displayed.clear();
    refreshBody();
  }

  void updateExecution(qsizetype first, const QJsonArray &records) {
    if (Log) {
      Log->applyRows(first, records);
      refreshBody();
    }
  }

  void refreshBody() {
    if (Log)
      Log->setInputPhase(Running && Source.isEmpty() ? Phase : QString{});
    const auto text =
        Source.isEmpty() && Running && !(Log && Log->hasRecords())
            ? (Phase.isEmpty() ? ChatTranscript::tr("Working…") : Phase)
            : Source;
    Body->setVisible(!text.isEmpty());
    if (Displayed == text)
      return;
    Body->render(text, Owner.Zoom, !Displayed.isEmpty());
    Displayed = text;
  }

  void fitWidth(int width) {
    int bubbleWidth = width;
    if (User) {
      // The widest line as the message's own layout sets it, unwrapped, and
      // the cursor's pixel: summed font advances round below what the text
      // layout needs, which wrapped short messages that had room.
      QTextDocument probe;
      probe.setDocumentMargin(0);
      probe.setDefaultFont(Body->document()->defaultFont());
      probe.setPlainText(Body->toPlainText() +
                         (hasBrief() ? "\n" + Brief->text() : QString{}));
      constexpr int padding = 2 * (BubblePadding + BubbleBorderWidth);
      const int content =
          std::max(qCeil(probe.idealWidth()) + 1,
                   Images && Images->widget() ? Images->widget()->width() : 0);
      // The nested row may still have its pre-edit size hint. Measure
      // the new caption on one line before allowing it to wrap, otherwise
      // even a wide card can split the translated status in two.
      if (Speaker->wordWrap())
        Speaker->setWordWrap(false);
      Header->invalidate();
      const int header = Header->sizeHint().width() + padding;
      if (header > width)
        Speaker->setWordWrap(true);
      const int body =
          Quotes && !Quotes->quotes().isEmpty()
              ? width * UserWidthPercent / 100
              : std::min(content + padding, width * UserWidthPercent / 100);
      bubbleWidth = std::min(width, std::max(body, header));
    }
    setFixedWidth(std::max(1, bubbleWidth));
  }

private:
  void setVersions(const QJsonObject &entry) {
    CurrentVersion = entry["replyVersion"].toInt(1);
    VersionCount = Owner.ReplyControls ? entry["replyVersionCount"].toInt() : 0;
    if (!Version && VersionCount > 1) {
      const auto step = [this](Tool action) {
        auto *button = Owner.Button(action, this);
        connect(button, &QToolButton::clicked, this, [this, action] {
          // An older version can restore many later turns. Don't follow
          // that tail away from the answer the reader just switched.
          Owner.FollowingTail = false;
          const int offset = action == Tool::PreviousAnswer ? -1 : 1;
          Owner.SelectReplyVersion(EditKey, CurrentVersion - 1 + offset);
        });
        return button;
      };
      Previous = step(Tool::PreviousAnswer);
      Version = new QLabel(this);
      Version->setObjectName("NeverDHarnessAnswerVersion");
      Version->setTextFormat(Qt::PlainText);
      Next = step(Tool::NextAnswer);
      const auto at = Header->indexOf(Timing) + 1;
      Header->insertWidget(at, Previous);
      Header->insertWidget(at + 1, Version);
      Header->insertWidget(at + 2, Next);
    }
    if (!Version)
      return;
    Version->setText(
        QStringLiteral("%1 / %2").arg(CurrentVersion).arg(VersionCount));
    Previous->setVisible(VersionCount > 1);
    Version->setVisible(VersionCount > 1);
    Next->setVisible(VersionCount > 1);
  }

  QLabel *Speaker = nullptr;
  QLabel *Brief = nullptr;
  QLabel *Stats = nullptr;
  ChatQuotes *Quotes = nullptr;
  QString PassageId, FollowUpTitle;
  int FollowUpCount = -1;
  bool Draft = false;
  QToolButton *Resume = nullptr;
  QToolButton *Timing = nullptr;
  QToolButton *Previous = nullptr;
  QToolButton *Next = nullptr;
  QLabel *Version = nullptr;
  int CurrentVersion = 1;
  int VersionCount = 0;
  bool CanResend = false;
  bool Update = false;
  bool Sending = false;
  bool Applied = false;
  qint64 Started = 0;
  QJsonObject Usage;
  QString Phase;
  QHBoxLayout *Header = nullptr;
  QToolButton *Copy = nullptr;
  QToolButton *Edit = nullptr;
  QToolButton *Use = nullptr;
  QString EditKey;
  bool EditingSource = false;
  bool Edited = false;
  bool Branchable = false;
  ChatImages *Images = nullptr;
  MessageText *Body = nullptr;
  ChatExecution *Log = nullptr;
  ChatTranscript &Owner;
  QString Source, Displayed, RunId;
  bool Running = false;
};

ChatTranscript::ChatTranscript(OpenLink openLink, RequestExecution request,
                               const AppearanceContext *appearance,
                               MakeButton makeButton, Activate activate,
                               QWidget *parent)
    : QScrollArea(parent), Navigate(std::move(openLink)),
      RequestLog(std::move(request)), Appearance(appearance),
      Button(std::move(makeButton)), Trigger(std::move(activate)) {
  setObjectName("NeverDHarnessTranscript");
  setAccessibleName(tr("Conversation"));
  setFrameShape(NoFrame);
  viewport()->setAutoFillBackground(false);
  setWidgetResizable(true);
  setFocusPolicy(Qt::StrongFocus);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

  auto *content = new QWidget;
  content->setObjectName("NeverDHarnessMessages");
  Messages = new QVBoxLayout(content);
  Messages->setContentsMargins(0, 3, 0, 3);
  Messages->setSpacing(12);
  Messages->setSizeConstraint(QLayout::SetMinAndMaxSize);
  Messages->addStretch();
  setWidget(content);
  content->setAutoFillBackground(false);

  Clock = new QTimer(this);
  Clock->setInterval(1000);
  connect(Clock, &QTimer::timeout, this, &ChatTranscript::updateTime);
  Back = new QToolButton(viewport());
  Back->setObjectName("NeverDHarnessBackToReading");
  Latest = new QToolButton(viewport());
  Latest->setObjectName("NeverDHarnessLatest");
  for (auto *button : {Back, Latest}) {
    button->setFocusPolicy(Qt::TabFocus);
    button->setAttribute(Qt::WA_MacShowFocusRect, false);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize({16, 16});
    button->hide();
  }
  SelectionBar = new QFrame(viewport());
  SelectionBar->setObjectName("NeverDHarnessSelectionBar");
  auto *row = new QHBoxLayout(SelectionBar);
  row->setContentsMargins(4, 2, 4, 2);
  row->setSpacing(2);
  Quote = new QToolButton(SelectionBar);
  Quote->setObjectName("NeverDHarnessQuoteSelection");
  Ask = new QToolButton(SelectionBar);
  Ask->setObjectName("NeverDHarnessAskSelection");
  for (auto *button : {Quote, Ask}) {
    button->setFocusPolicy(Qt::TabFocus);
    button->setAutoRaise(true);
    button->setCursor(Qt::PointingHandCursor);
    button->setIconSize({15, 15});
    row->addWidget(button);
  }
  SelectionBar->hide();
  connect(Ask, &QToolButton::clicked, this, [this] { useSelection(true); });
  connect(Quote, &QToolButton::clicked, this, [this] { useSelection(false); });
  connect(qApp, &QApplication::focusChanged, this,
          [this](QWidget *, QWidget *after) {
            if (Selecting && after != Selecting &&
                !SelectionBar->isAncestorOf(after))
              selectionChanged(nullptr);
          });
  labelNavigation();
  connect(Back, &QToolButton::clicked, this, &ChatTranscript::returnToReading);
  connect(Latest, &QToolButton::clicked, this, [this] { scrollToTail(true); });
  auto *scroll = verticalScrollBar();
  connect(scroll, &QScrollBar::valueChanged, this, [this, scroll](int value) {
    FollowingTail = value == scroll->maximum();
    updateLatest();
    if (Selecting)
      layoutNavigation();
  });
  // A hidden panel can get its final scroll range only when reopened.
  connect(scroll, &QScrollBar::rangeChanged, this,
          [this, scroll](int, int maximum) {
            if (FollowingTail)
              scroll->setValue(maximum);
            updateLatest();
          });
}

void ChatTranscript::setProgress(const QJsonObject &state) {
  Progress = state.value("running").toBool() ? state : QJsonObject{};
  updateProgress();
}

void ChatTranscript::updateProgress() {
  if (!Clock)
    return;
  auto *last = Bubbles.isEmpty() ? nullptr : Bubbles.last();
  const bool live = last && last->live() && !last->runId().isEmpty() &&
                    last->runId() == Progress.value("runId");
  if (live) {
    const auto *prior =
        Bubbles.size() > 1 ? Bubbles.at(Bubbles.size() - 2) : nullptr;
    QString phase;
    if (!Progress.value("busyTools").toBool() && prior && prior->isUpdate()) {
      if (prior->applied() && Progress.value("receiving").toBool())
        phase = QCoreApplication::translate("ChatTranscript",
                                            "Model responding to update…");
      else
        phase =
            QCoreApplication::translate("ChatTranscript", "Update received");
    }
    last->setPhase(phase);
  }
  if (live && isVisible()) {
    if (!Clock->isActive())
      Clock->start();
  } else
    Clock->stop();
  updateTime();
}

void ChatTranscript::updateTime() {
  if (!Latest)
    return;
  QString label;
  if (Clock->isActive() && !Bubbles.isEmpty()) {
    label = Bubbles.last()->tick();
    if (const auto steps = Progress.value("steps").toInteger(); steps > 0) {
      const auto progress =
          QCoreApplication::translate("ExecutionView", "Steps: %1").arg(steps);
      label = label.isEmpty() ? progress : label + " · " + progress;
    }
  }
  if (Latest->text() != label) {
    Latest->setText(label);
    Latest->setToolTip(label.isEmpty() ? tr("Jump to latest")
                                       : tr("Jump to latest") + " · " + label);
    layoutNavigation();
  }
}

void ChatTranscript::setPassageControls(bool available) {
  PassageControls = available;
  if (!available)
    selectionChanged(nullptr);
  for (auto *bubble : Bubbles)
    bubble->updateLabels();
}

void ChatTranscript::selectionChanged(QTextBrowser *body) {
  auto *selected = body && body->textCursor().hasSelection() ? body : nullptr;
  if (selected && selected != Selecting)
    setTabOrder({selected, Quote, Ask});
  Selecting = selected;
  SelectionBar->setVisible(Selecting);
  updateLatest();
  layoutNavigation();
}

void ChatTranscript::useSelection(bool ask) {
  for (const auto *bubble : std::as_const(Bubbles)) {
    if (bubble->body() != Selecting)
      continue;
    const auto anchor = bubble->selection();
    selectionChanged(nullptr);
    if (!anchor.isEmpty())
      (ask ? AskPassage : QuotePassage)(anchor);
    return;
  }
}

void ChatTranscript::labelNavigation() {
  Quote->setText(tr("Quote"));
  Ask->setText(tr("Ask separately"));
  Quote->setIcon(chatIcon("link", Colors(Appearance)("SecondaryText")));
  Ask->setIcon(chatIcon("comment", Colors(Appearance)("IconNavigation")));
  for (auto *button : {Quote, Ask}) {
    button->setAccessibleName(button->text());
    button->setToolTip(button->text());
  }
  const auto ink = Colors(Appearance)("Text");
  Back->setIcon(chatIcon(isRightToLeft() ? "forward" : "back", ink));
  Back->setText(
      QCoreApplication::translate("ChatTranscript", "Back to reading"));
  Back->setAccessibleName(Back->text());
  Back->setToolTip(Back->text());
  Latest->setIcon(chatIcon("down", ink));
  Latest->setAccessibleName(tr("Jump to latest"));
  Latest->setToolTip(Latest->text().isEmpty()
                         ? tr("Jump to latest")
                         : tr("Jump to latest") + " · " + Latest->text());
  layoutNavigation();
}

void ChatTranscript::layoutNavigation() {
  // One centered pair. Keep both targets available before making room for
  // their captions; a narrow window can show just the two arrows.
  constexpr int side = 30, spacing = 5;
  const int width = viewport()->width();
  if (Selecting) {
    for (auto *button : {Ask, Quote})
      button->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    if (SelectionBar->sizeHint().width() + 12 > width)
      for (auto *button : {Ask, Quote})
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    const auto size = SelectionBar->sizeHint();
    // Keep the tools beside the selection rather than parked across a
    // remote paragraph. Both cursor rectangles are in the text viewport;
    // use their actual screen order for a backwards or RTL selection.
    const auto cursor = Selecting->textCursor();
    const auto origin = Selecting->viewport()->mapTo(viewport(), QPoint{});
    const auto caret = Selecting->cursorRect(cursor).translated(origin);
    auto other = cursor;
    other.setPosition(cursor.anchor());
    const auto range =
        caret.united(Selecting->cursorRect(other).translated(origin));
    const int center = range.height() == caret.height() ? range.center().x()
                                                        : caret.center().x();
    const int x = std::clamp(center - size.width() / 2, spacing,
                             std::max(spacing, width - size.width() - spacing));
    const int bottom =
        std::max(0, viewport()->height() - size.height() - spacing);
    const int above = range.top() - spacing - size.height();
    const int below = range.bottom() + spacing;
    // If a selection spans the entire viewport, leave its moving end free.
    const int y = above >= spacing  ? std::min(above, bottom)
                  : below <= bottom ? std::max(spacing, below)
                  : caret.center().y() < viewport()->height() / 2 ? bottom
                                                                  : spacing;
    SelectionBar->setGeometry(QRect(QPoint(x, y), size));
    SelectionBar->raise();
  }
  int room = width - 12;
  const int gap = !Back->isHidden() && !Latest->isHidden() ? spacing : 0;
  room -= gap;
  const auto measure = [](QToolButton *button) {
    return button->fontMetrics().horizontalAdvance(button->text()) + 40;
  };
  int back = Back->isHidden() ? 0 : side;
  int latest = Latest->isHidden() ? 0 : side;
  if (latest && !Latest->text().isEmpty() && measure(Latest) + back <= room)
    latest = measure(Latest);
  if (back && width >= 400 && measure(Back) + latest <= room)
    back = measure(Back);
  // While comparing a citation, keep a lone arrow off the middle of
  // the line directly above the excerpt.
  int x = Citation && !back ? std::max(0, width - latest - 6)
                            : (width - latest - gap - back) / 2;
  for (auto *button : {Back, Latest}) {
    const int size = button == Back ? back : latest;
    if (!size)
      continue;
    button->setToolButtonStyle(size == side ? Qt::ToolButtonIconOnly
                                            : Qt::ToolButtonTextBesideIcon);
    const QRect logical(x, viewport()->height() - side - 5, size, side);
    button->setGeometry(
        QStyle::visualRect(layoutDirection(), viewport()->rect(), logical));
    button->raise();
    x += size + gap;
  }
}

void ChatTranscript::updateLatest() {
  const auto *scroll = verticalScrollBar();
  const bool latest =
      !Selecting && LastQuery.isEmpty() &&
      scroll->maximum() - scroll->value() > viewport()->height() / 3;
  const bool back = !Selecting && LastQuery.isEmpty() && canReturn();
  if (Latest->isHidden() == latest || Back->isHidden() == back) {
    Latest->setVisible(latest);
    Back->setVisible(back);
    layoutNavigation();
  }
}

int ChatTranscript::messageWidth() const {
  const auto margins = Messages->contentsMargins();
  return viewport()->width() - margins.left() - margins.right();
}

void ChatTranscript::changeEvent(QEvent *event) {
  QScrollArea::changeEvent(event);
  if (event->type() == QEvent::LanguageChange ||
      event->type() == QEvent::LayoutDirectionChange)
    refreshAppearance();
}

void ChatTranscript::refreshAppearance() {
  setAccessibleName(tr("Conversation"));
  if (Latest)
    labelNavigation();
  if (Outgoing) {
    Outgoing->retranslate();
    Outgoing->fitWidth(messageWidth());
  }
  for (auto *bubble : Bubbles) {
    bubble->retranslate();
    bubble->fitWidth(messageWidth());
  }
  if (MarkedPassage)
    applyPassageMark(MarkAnchor);
}

bool ChatTranscript::viewportEvent(QEvent *event) {
  const bool handled = QScrollArea::viewportEvent(event);
  if (event->type() == QEvent::Show || event->type() == QEvent::Hide)
    updateProgress();
  if (event->type() == QEvent::Resize && Messages) {
    updateTime();
    if (Outgoing)
      Outgoing->fitWidth(messageWidth());
    for (auto *bubble : Bubbles)
      bubble->fitWidth(messageWidth());
    if (Latest) {
      updateLatest();
      layoutNavigation();
    }
  }
  return handled;
}

void ChatTranscript::stageInput(const QString &text, bool steering,
                                const ChatPictures &pictures,
                                const QJsonArray &quotes) {
  Q_ASSERT(!Outgoing);
  Outgoing = new Bubble(true, *this);
  const bool beforeReply =
      steering && !Bubbles.isEmpty() && Bubbles.last()->live();
  Messages->insertWidget(int(Bubbles.size()) - int(beforeReply), Outgoing, 0,
                         Qt::AlignRight);
  Outgoing->setMessage({{"status", "sending"},
                        {"text", text},
                        {"quotedPassages", quotes},
                        {"inputKind", steering ? "steer" : ""}},
                       Navigate, RequestLog);
  Outgoing->setPictures(pictures);
  Outgoing->setCommandsEnabled(false);
  Outgoing->fitWidth(messageWidth());
  Outgoing->show();
}

bool ChatTranscript::retractInput() {
  if (!Outgoing)
    return false;
  delete std::exchange(Outgoing, nullptr);
  return true;
}

void ChatTranscript::replaceTail(qsizetype first, const QJsonArray &entries,
                                 bool posted) {
  if (first < 0 || first > Bubbles.size())
    return;
  const auto end = first + entries.size();
  if (Selecting || MarkedPassage)
    for (auto i = first; i < Bubbles.size(); ++i) {
      const auto *bubble = Bubbles[i];
      if (Selecting != bubble->body() && MarkedPassage != bubble->body())
        continue;
      if (i < end) {
        const auto entry = entries.at(i - first).toObject();
        if (bubble->identity()["messageId"] == entry["passageId"] &&
            bubble->identity()["version"].toInt() ==
                entry["replyVersion"].toInt(1) &&
            bubble->source() == entry["text"])
          continue;
      }
      if (Selecting == bubble->body())
        selectionChanged(nullptr);
      if (MarkedPassage == bubble->body())
        clearPassage();
    }
  while (Bubbles.size() > end)
    delete Bubbles.takeLast();
  bool realign = false;
  for (qsizetype index = first; index < end; ++index) {
    const auto entry = entries.at(index - first).toObject();
    const bool user = entry.value("role") == "user";
    auto *bubble = Bubbles.value(index);
    // Insert updates above the active reply. Keeping its actual widget
    // preserves a running trace, an expanded disclosure and scroll position.
    if (bubble && !bubble->User && entry["inputKind"] == "steer" &&
        end > Bubbles.size() &&
        bubble->runId() == entries.last().toObject()["runId"]) {
      Bubbles.insert(index, nullptr);
      bubble = nullptr;
    }
    if (bubble && bubble->User != user) {
      delete bubble;
      bubble = nullptr;
    }
    if (!bubble) {
      // The first replay can contain an identical old question. Only
      // adopt the preview after its request has actually been posted.
      const bool adopt =
          posted && user && Outgoing && index == Messages->indexOf(Outgoing) &&
          Outgoing->isUpdate() == (entry["inputKind"] == "steer") &&
          Outgoing->source() == entry["text"].toString();
      bubble =
          adopt ? std::exchange(Outgoing, nullptr) : new Bubble(user, *this);
      if (index == Bubbles.size())
        Bubbles.append(bubble);
      else
        Bubbles[index] = bubble;
      if (!adopt)
        Messages->insertWidget(int(index), bubble, 0,
                               user ? Qt::AlignRight : Qt::AlignLeft);
    }
    if (Departure.Body == bubble->body() &&
        (bubble->runId() != entry.value("runId").toString() ||
         (!bubble->live() &&
          bubble->source() != entry.value("text").toString())))
      Departure = {};
    const int previousWidth = bubble->width();
    bubble->setMessage(entry, Navigate, RequestLog);
    bubble->setCommandsEnabled(CommandsEnabled);
    bubble->fitWidth(messageWidth());
    if (user && previousWidth != bubble->width() && bubble->isVisible())
      realign = true;
  }
  // setFixedWidth takes effect before the layout moves the bubble.
  // Align the new edge in the same frame, not on the next event.
  if (realign)
    Messages->activate();
  updateProgress();
  updateLatest();
}

void ChatTranscript::setQuoteEnabled(bool enabled) {
  if (enabled == Quote->isEnabled())
    return;
  Quote->setEnabled(enabled);
  for (auto *bubble : Bubbles)
    bubble->body()->QuoteEnabled = enabled;
}

void ChatTranscript::setCommandState(bool enabled, const QString &editingKey) {
  if (CommandsEnabled == enabled && EditingKey == editingKey)
    return;
  CommandsEnabled = enabled;
  EditingKey = editingKey;
  for (auto *bubble : Bubbles)
    bubble->setCommandsEnabled(enabled);
}

QString ChatTranscript::markdown() const {
  QStringList messages;
  for (const auto *bubble : Bubbles)
    messages.append(bubble->markdown());
  return messages.join("\n\n");
}

QList<ChatTranscript::Passage> ChatTranscript::questions() const {
  QList<Passage> entries;
  for (int i = int(Bubbles.size()) - 1; i >= 0; --i) {
    const auto *bubble = Bubbles.at(i);
    if (bubble->User && !bubble->source().isEmpty())
      entries.append({bubble->source(), {}, i, 0});
  }
  return entries;
}

QString ChatTranscript::latestReply() const {
  for (auto it = Bubbles.crbegin(); it != Bubbles.crend(); ++it)
    if ((*it)->isAnswer())
      return (*it)->source();
  return {};
}

QList<ChatTranscript::Passage> ChatTranscript::answerParts(int number) const {
  QList<Passage> entries;
  for (int i = int(Bubbles.size()) - 1; i >= 0; --i) {
    const auto *bubble = Bubbles.at(i);
    if (!bubble->isAnswer() || --number)
      continue;
    entries.append({bubble->source(), tr("Full reply"), i, 0});
    const auto parts = bubble->body()->renderer().copyParts();
    for (const auto &part : parts) {
      const auto fields = part.toMap();
      const auto language = fields.value("language").toString();
      const auto label = fields.value("kind") == "quote" ? tr("Quote")
                         : language.isEmpty()            ? tr("Code block")
                                                         : language;
      entries.append({fields.value("text").toString(), label, i, 0});
    }
    break;
  }
  return entries;
}

void ChatTranscript::goTo(const Passage &passage) {
  auto *bubble = Bubbles.value(passage.Row);
  if (!bubble)
    return;
  auto *body = bubble->body();
  if (passage.Position >= body->document()->characterCount())
    return;
  rememberReading();
  positionLine({body, passage.Position, 10});
}

bool ChatTranscript::readPage(int key, bool pressed) {
  auto *bar = verticalScrollBar();
  if (bar->maximum() <= bar->minimum())
    return false;
  int y = bar->value();
  const int halfPage = viewport()->height() / 2;
  switch (key) {
  case Qt::Key_Home:
    y = bar->minimum();
    break;
  case Qt::Key_End:
    y = bar->maximum();
    break;
  case Qt::Key_PageDown:
    y += halfPage;
    break;
  case Qt::Key_PageUp:
    y -= halfPage;
    break;
  default:
    return false;
  }
  if (pressed)
    bar->setValue(y);
  return true;
}

void ChatTranscript::restoreLastQuestion() {
  for (auto i = Bubbles.crbegin(); i != Bubbles.crend(); ++i) {
    const auto *row = *i;
    if (row->User && !row->source().isEmpty()) {
      Trigger(Tool::Reuse, {}, row->source());
      return;
    }
  }
}

bool ChatTranscript::hasRuns() const {
  return std::any_of(Bubbles.crbegin(), Bubbles.crend(), [](const Bubble *row) {
    return row->execution() != nullptr;
  });
}

void ChatTranscript::showRun(const QString &id) {
  for (auto i = Bubbles.crbegin(); i != Bubbles.crend(); ++i) {
    auto *log = (*i)->execution();
    if (!log || (!id.isEmpty() && (*i)->runId() != id))
      continue;
    rememberReading();
    log->reveal();
    // Wait for the disclosure to receive its geometry. The log owns the
    // callback so a replaced tail cannot scroll a different conversation.
    QTimer::singleShot(0, log, [this, log] {
      verticalScrollBar()->setValue(log->mapTo(widget(), QPoint{}).y() - 8);
    });
    return;
  }
}

void ChatTranscript::browseRuns(ChatPicker &picker, const QString &query) {
  ChatPicker::Options rows;
  QString question;
  for (const auto *bubble : std::as_const(Bubbles)) {
    if (bubble->User)
      question = bubble->body()->toPlainText().simplified();
    if (!bubble->execution())
      continue;
    rows.prepend(
        {question.isEmpty() ? tr("Execution") : question,
         "view_details",
         "RowIconList",
         [this, id = bubble->runId()](const QString &) { showRun(id); },
         {},
         {},
         bubble->body()->toPlainText().simplified()});
  }
  picker.browse(std::move(rows), tr("Tool execution records"), query);
}

void ChatTranscript::clearPassage() {
  if (MarkedPassage)
    MarkedPassage->setExtraSelections({});
  MarkedPassage.clear();
  MarkAnchor = {};
  AfterPassage = -1;
}

void ChatTranscript::closePassagePreview() {
  if (AfterPassage < 0)
    return;
  // Only undo the shelf's own adjustment. A user-initiated jump or scroll
  // is a new reading position, not something to roll back on Escape.
  if (verticalScrollBar()->value() == AfterPassage)
    verticalScrollBar()->setValue(BeforePassage);
  clearPassage();
}

int ChatTranscript::applyPassageMark(const QJsonObject &anchor) {
  for (const auto *bubble : std::as_const(Bubbles)) {
    if (!bubble->matches(anchor))
      continue;
    auto *body = bubble->body();
    const auto match = body->renderer().locatePassage(anchor.toVariantMap());
    if (match.isEmpty())
      break;
    const int start = match["start"].toInt();
    QTextEdit::ExtraSelection mark;
    mark.cursor = QTextCursor(body->document());
    mark.cursor.setPosition(start);
    mark.cursor.setPosition(match["end"].toInt(), QTextCursor::KeepAnchor);
    auto palette = body->palette();
    mark.format.setBackground(palette.highlight());
    mark.format.setForeground(palette.highlightedText());
    mark.format.setFontUnderline(true);
    body->setExtraSelections({mark});
    MarkedPassage = body;
    MarkAnchor = anchor;
    return start;
  }
  clearPassage();
  return -1;
}

bool ChatTranscript::jumpToPassage(const QJsonObject &anchor, bool preview) {
  clearPassage();
  const int start = applyPassageMark(anchor);
  if (start < 0)
    return false;
  auto *body = MarkedPassage.data();
  if (preview) {
    BeforePassage = verticalScrollBar()->value();
    QTextCursor first(body->document());
    first.setPosition(start);
    const auto line = body->cursorRect(first);
    const int y = body->viewport()->mapTo(widget(), line.center()).y();
    ensureVisible(0, y, 0,
                  std::min(viewport()->height() / 2, 2 * line.height()));
    AfterPassage = verticalScrollBar()->value();
  } else {
    rememberReading();
    positionLine({body, start, std::max(8, viewport()->height() / 4)});
  }
  return true;
}

void ChatTranscript::clearCitation() {
  auto *bar = verticalScrollBar();
  const bool restore = Citation && bar->value() == AfterPreview;
  AfterPreview = -1;
  if (!Citation)
    return;
  Citation->setExtraSelections({});
  Citation.clear();
  // Undo only our automatic adjustment. If the reader scrolled to a
  // different paragraph in the meantime, leave them there.
  if (restore)
    bar->setValue(BeforePreview);
  layoutNavigation();
}

void ChatTranscript::markCitation(QTextBrowser *body, const QUrl &url) {
  clearPassage();
  // Switching between nearby citations must not rewind the transcript.
  AfterPreview = -1;
  clearCitation();
  if (!body)
    return;
  // Mark just the anchor that was activated, not every occurrence of the
  // evidence ID. Extra selections do not replace the user's text selection.
  const auto cursor = body->textCursor();
  const auto block = cursor.block();
  for (auto it = block.begin(); !it.atEnd(); ++it) {
    const auto part = it.fragment();
    const int end = part.position() + part.length();
    if (cursor.position() < part.position() || cursor.position() > end ||
        QUrl(part.charFormat().anchorHref()) != url)
      continue;
    QTextEdit::ExtraSelection mark;
    mark.cursor = cursor;
    mark.cursor.setPosition(part.position());
    mark.cursor.setPosition(end, QTextCursor::KeepAnchor);
    const Colors color(Appearance);
    if (!color.highContrast())
      mark.format.setBackground(mix(color.paper(), color("Link"), 0.15f));
    mark.format.setFontUnderline(true);
    body->setExtraSelections({mark});
    Citation = body;
    BeforePreview = verticalScrollBar()->value();
    return;
  }
}

void ChatTranscript::revealCitation() {
  if (!Citation)
    return;
  // The shelf occupies the bottom of the old viewport. Move the text
  // only as far as needed to keep the clicked line above the controls.
  layoutNavigation();
  const auto cursor = Citation->extraSelections().value(0).cursor;
  if (!cursor.hasSelection())
    return;
  const auto line = Citation->cursorRect(cursor);
  const auto y = Citation->viewport()->mapTo(widget(), line.center()).y();
  int margin = line.height();
  for (const auto *button : {Back, Latest})
    if (!button->isHidden())
      margin =
          std::max(margin, viewport()->height() - button->y() + line.height());
  ensureVisible(0, y, 0, std::min(margin, viewport()->height() / 2));
  AfterPreview = verticalScrollBar()->value();
}

QString ChatTranscript::citationNumber() const {
  if (!Citation)
    return {};
  const auto text = Citation->extraSelections().value(0).cursor.selectedText();
  if (std::all_of(text.cbegin(), text.cend(),
                  [](QChar ch) { return ch.isDigit(); }))
    return text;
  return {};
}

void ChatTranscript::browseEvidence(ChatPicker &picker, const QString &query) {
  // Use the rendered links, not a second Markdown parser or a scan for
  // address-like text. Selecting one uses the same verification as a click.
  ChatPicker::Options rows;
  // One entry per record, with its latest excerpt and a count of links
  // across the visible transcript. The outline retains every occurrence.
  QHash<QString, qsizetype> seen;
  QList<int> mentions;
  for (auto i = Bubbles.crbegin(); i != Bubbles.crend(); ++i) {
    const auto *bubble = *i;
    if (!bubble->isAnswer())
      continue;
    const auto links = bubble->body()->renderer().evidenceLinks();
    for (const auto &link : links) {
      const auto entry = link.toMap();
      const QUrl url(entry["link"].toString());
      if (auto it = seen.constFind(url.host()); it != seen.cend()) {
        ++mentions[*it];
        continue;
      }
      seen.insert(url.host(), rows.size());
      mentions.append(1);
      const auto title = entry["title"].toString().simplified();
      const auto text = entry["context"].toString();
      rows.append({title,
                   "link",
                   "RowIconLibrary",
                   [this, url](const QString &) { Navigate(url, nullptr); },
                   {},
                   {},
                   title == text ? QString{} : text});
    }
  }
  for (qsizetype i = 0; i < rows.size(); ++i)
    if (mentions.at(i) > 1)
      rows[i].Title += QStringLiteral("  ×%1").arg(mentions.at(i));
  picker.browse(std::move(rows),
                QCoreApplication::translate("SidePanel", "Evidence"), query);
}

void ChatTranscript::jumpToQuestion(const QString &handle) {
  for (int i = 0; i < Bubbles.size(); ++i) {
    const auto *bubble = Bubbles.at(i);
    if (bubble->User && bubble->identity()["messageId"] == handle) {
      // Returning from a short chat can leave the old range at 0..0.
      // Jumping to its minimum then emits no valueChanged; the next
      // rangeChanged must not scroll the restored answer to its end.
      FollowingTail = false;
      Messages->activate();
      goTo({bubble->source(), {}, i, 0});
      return;
    }
  }
}

void ChatTranscript::browseQuestions(ChatPicker &picker, const QString &query,
                                     bool jump) {
  ChatPicker::Options rows;
  for (const auto &question : questions())
    rows.append({question.Text.simplified(), jump ? "jump" : "comment",
                 "SecondaryText", [this, jump, question](const QString &) {
                   if (jump)
                     goTo(question);
                   else
                     Trigger(Tool::Reuse, {}, question.Text);
                 }});
  picker.browse(
      std::move(rows),
      jump ? QCoreApplication::translate("PromptHistory", "Jump to question")
           : QCoreApplication::translate("PromptHistory",
                                         "Search prompts in this chat"),
      query);
}

bool ChatTranscript::canBranch(Tool action) const {
  return ThreadControls && std::any_of(Bubbles.cbegin(), Bubbles.cend(),
                                       [action](const Bubble *row) {
                                         return row->canBranch(action);
                                       });
}

void ChatTranscript::browseThreads(ChatPicker &picker, Tool action,
                                   const QString &query) {
  if (!CommandsEnabled || !ThreadControls)
    return;
  ChatPicker::Options rows;
  const bool rewind = action == Tool::Rewind;
  for (auto i = Bubbles.crbegin(); i != Bubbles.crend(); ++i) {
    const auto *bubble = *i;
    if (!bubble->canBranch(action))
      continue;
    const auto text = bubble->threadText();
    rows.append({text.simplified(), rewind ? "undo" : "source_control_flow",
                 "SecondaryText",
                 [this, action, key = bubble->key(), text](const QString &) {
                   Trigger(action, key, text);
                 }});
  }
  picker.browse(std::move(rows),
                rewind ? QCoreApplication::translate("ChatComposer",
                                                     "Rewind to a question")
                       : QCoreApplication::translate("ChatTranscript",
                                                     "Fork into a new chat"),
                query);
}

void ChatTranscript::browseOutline(ChatPicker &picker, const QString &query) {
  // Newest question first, but preserve reading order within each turn.
  // Resolve a picker target against its original displayed row. A streamed
  // update can insert another bubble while the picker is still open.
  ChatPicker::Options rows;
  int end = int(Bubbles.size());
  while (end) {
    int first = end - 1;
    while (first && (!Bubbles[first]->User || Bubbles[first]->isUpdate()))
      --first;
    const auto question =
        Bubbles[first]->User
            ? Bubbles[first]->body()->toPlainText().simplified()
            : QString{};
    for (int i = first; i < end; ++i) {
      auto *bubble = Bubbles[i];
      auto *body = bubble->body();
      const auto identity = bubble->identity();
      const auto add = [&](const QString &title, const QString &icon,
                           int position, const QString &detail) {
        rows.append(
            {title,
             icon,
             "RowIconList",
             [this, source = QPointer<QTextBrowser>(body), identity,
              position](const QString &) {
               if (!source || position >= source->document()->characterCount())
                 return;
               for (const auto *row : std::as_const(Bubbles))
                 if (row->body() == source && row->identity() == identity) {
                   rememberReading();
                   positionLine({source, position, 10});
                   return;
                 }
             },
             {},
             {},
             detail});
      };
      if (bubble->User)
        add(body->toPlainText().simplified(),
            bubble->isUpdate() ? "rename" : "comment", 0,
            bubble->isUpdate() ? tr("Update") + " · " + question : tr("You"));
      for (const auto &value : bubble->quotes()) {
        const auto anchor = value.toObject();
        rows.append({anchor["text"].toString().simplified(),
                     "jump",
                     "RowIconNavigation",
                     [this, anchor](const QString &) { ShowQuote(anchor); },
                     {},
                     {},
                     tr("Quote") + " · " + question});
      }
      if (!bubble->followUpTitle().isEmpty() && PassageControls)
        rows.append(
            {bubble->followUpTitle(),
             "comment",
             "RowIconNavigation",
             [this, identity](const QString &) { AskPassage(identity); },
             {},
             {},
             tr("Follow-ups") + " · " + question});
      if (!bubble->isAnswer())
        continue;
      add(tr("Start of reply"), "view_list", 0, question);
      // Merge the two ordered sets of rendered positions. Keep all
      // occurrences here; the Evidence picker groups them by record.
      const auto links = body->renderer().evidenceLinks();
      auto next = links.cbegin();
      const auto addLinksBefore = [&](int end) {
        while (next != links.cend()) {
          const auto entry = next->toMap();
          const int pos = entry["start"].toInt();
          if (pos >= end)
            break;
          ++next;
          const QUrl url(entry["link"].toString());
          rows.append({entry["context"].toString(),
                       "link",
                       "RowIconLibrary",
                       [this, source = QPointer<QTextBrowser>(body), url,
                        pos](const QString &) {
                         if (!source ||
                             pos + 1 >= source->document()->characterCount())
                           return;
                         QTextCursor cursor(source->document());
                         cursor.setPosition(pos + 1);
                         if (QUrl(cursor.charFormat().anchorHref()) != url)
                           return;
                         rememberReading();
                         source->setTextCursor(cursor);
                         Navigate(url, source);
                       },
                       {},
                       {},
                       QCoreApplication::translate("SidePanel", "Evidence") +
                           " · " + question});
        }
      };
      const auto sections = body->renderer().outline();
      for (const auto &section : sections) {
        const auto data = section.toMap();
        const int pos = data.value("position").toInt();
        addLinksBefore(pos);
        const bool fence = data.contains("language");
        const auto detail =
            fence ? data["language"].toString() + " · " + question : question;
        add(fence ? body->document()->findBlock(pos).text()
                  : data["text"].toString(),
            fence ? "text_view" : "view_list", pos, detail);
      }
      addLinksBefore(body->document()->characterCount());
      add(tr("End of reply"), "view_list",
          body->document()->characterCount() - 1, question);
    }
    end = first;
  }
  picker.browse(std::move(rows), tr("Reply outline"), query);
}

void ChatTranscript::copyReply(ChatPicker &picker, const QString &number,
                               bool immediately) {
  const auto parts = answerParts(number.isEmpty() ? 1 : number.toInt());
  if (!parts.isEmpty() && (immediately || parts.size() == 1)) {
    Trigger(Tool::Copy, {}, parts.first().Text);
    return;
  }
  ChatPicker::Options rows;
  for (const auto &part : parts)
    rows.append({part.Kind,
                 "copy",
                 "SecondaryText",
                 [this, text = part.Text](const QString &) {
                   Trigger(Tool::Copy, {}, text);
                 },
                 {},
                 {},
                 part.Text.simplified()});
  picker.browse(
      std::move(rows),
      QCoreApplication::translate("ChatComposer", "Copy reply or block · [N]"));
}

void ChatTranscript::zoom(int delta) {
  const int size = delta ? std::clamp(Zoom + delta, -3, 8) : 0;
  if (std::exchange(Zoom, size) == size)
    return;
  for (auto *bubble : Bubbles) {
    bubble->redisplay();
    bubble->fitWidth(messageWidth());
  }
  if (MarkedPassage)
    applyPassageMark(MarkAnchor);
}

ChatTranscript::ReadingPoint ChatTranscript::visibleLine() const {
  const int y = verticalScrollBar()->value() + fontMetrics().lineSpacing();
  for (auto *bubble : Bubbles) {
    if (bubble->geometry().bottom() < y)
      continue;
    auto *body = bubble->body();
    auto *page = body->viewport();
    const int at = page->mapFrom(widget(), QPoint(0, y)).y();
    const auto cursor = body->cursorForPosition(QPoint(page->width() / 2, at));
    return {body, cursor.position(),
            page->mapTo(viewport(), body->cursorRect(cursor).topLeft()).y()};
  }
  return {};
}

bool ChatTranscript::canReturn() const { return !Departure.Body.isNull(); }

void ChatTranscript::rememberReading() {
  // A series of jumps still returns to the original line, even if the
  // answer grew, the window changed width or the user zoomed in between.
  if (canReturn() || !verticalScrollBar()->maximum())
    return;
  Departure = visibleLine();
  updateLatest();
}

void ChatTranscript::positionLine(const ReadingPoint &point) {
  auto *body = point.Body.data();
  if (!body || point.Position >= body->document()->characterCount())
    return;
  QTextCursor cursor(body->document());
  cursor.setPosition(point.Position);
  const auto top =
      body->viewport()->mapTo(widget(), body->cursorRect(cursor).topLeft()).y();
  verticalScrollBar()->setValue(top - point.Top);
}

void ChatTranscript::returnToReading() {
  clearPassage();
  positionLine(std::exchange(Departure, {}));
  updateLatest();
}

void ChatTranscript::scrollToTail(bool visitLive) {
  clearPassage();
  if (visitLive && Clock->isActive())
    rememberReading();
  else
    Departure = {};
  FollowingTail = true;
  verticalScrollBar()->setValue(verticalScrollBar()->maximum());
  updateLatest();
}

QString ChatTranscript::selectedLine() const {
  for (const auto *bubble : Bubbles) {
    const auto *body = bubble->body();
    if (!body->hasFocus())
      continue;
    const auto selected = body->textCursor().selection().toPlainText();
    if (!selected.contains('\n') && !selected.trimmed().isEmpty())
      return selected;
    break;
  }
  return {};
}

ChatTranscript::Results ChatTranscript::findText(const Query &query, int step,
                                                 qsizetype changedFrom) {
  const auto old = Hits.value(Current);
  const bool updating = changedFrom >= 0;
  // A streamed tail only invalidates matches in that tail. Keep positions,
  // not cursors or pointers into documents that may be replaced.
  const bool keep = LastQuery == query.Text;
  Hit selection;
  if (!step) {
    const auto first = updating ? changedFrom : 0;
    while (!Hits.isEmpty() && Hits.last().Row >= first)
      Hits.removeLast();
    if (!query.Text.isEmpty()) {
      for (auto i = first; i < Bubbles.size(); ++i) {
        const auto *bubble = Bubbles.at(i);
        if ((query.Speaker == Role::Questions && !bubble->User) ||
            (query.Speaker == Role::Replies && bubble->User))
          continue;
        // Match literal, rendered text, not link destinations or tool data.
        if (!updating && bubble->body()->hasFocus()) {
          const auto cursor = bubble->body()->textCursor();
          if (cursor.hasSelection())
            selection = {i, cursor.selectionStart()};
        }
        const auto text = bubble->body()->toPlainText();
        qsizetype start = 0;
        while ((start = text.indexOf(query.Text, start, query.Casing)) >= 0) {
          Hits.append(Hit{i, int(start)});
          start += query.Text.size();
        }
      }
    }
    LastQuery = query.Text;
    updateLatest();
    // Keep the selection while a new answer is arriving below the reader.
    if (updating && old.Row >= 0 && old.Row < first)
      return {Current + 1, Hits.size()};
  }
  if (const auto *bubble = Bubbles.value(old.Row)) {
    auto *body = bubble->body();
    auto cursor = body->textCursor();
    if (cursor.selectionStart() == old.Position) {
      cursor.clearSelection();
      body->setTextCursor(cursor);
    }
  }
  if (Hits.isEmpty()) {
    Current = -1;
    return {0, 0};
  }
  if (step)
    Current = (Current + step + Hits.size()) % Hits.size();
  else if (selection.Row >= 0)
    Current = std::max<qsizetype>(0, Hits.indexOf(selection));
  else if (keep && old.Row >= 0)
    Current = std::max<qsizetype>(0, Hits.indexOf(old));
  else
    Current = 0;
  const auto hit = Hits.at(Current);
  auto *body = Bubbles.at(hit.Row)->body();
  QTextCursor cursor(body->document());
  cursor.setPosition(hit.Position);
  cursor.setPosition(hit.Position + int(query.Text.size()),
                     QTextCursor::KeepAnchor);
  body->setTextCursor(cursor);
  if (!updating) {
    const auto point =
        body->viewport()->mapTo(widget(), body->cursorRect().center());
    ensureVisible(point.x(), point.y());
  }
  return {Current + 1, Hits.size()};
}

void ChatTranscript::updateExecution(const QString &runId, qsizetype first,
                                     const QJsonArray &records) {
  if (runId.isEmpty())
    return;
  for (auto *bubble : Bubbles)
    if (bubble->execution() && bubble->runId() == runId) {
      bubble->updateExecution(first, records);
      return;
    }
}
} // namespace neverd::gui::pluginui
