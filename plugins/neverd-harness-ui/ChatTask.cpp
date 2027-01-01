//===- ChatTask.cpp - Confirm a goal or one-time question -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep explicit goal and advisor actions inside the workbench chat.
//===----------------------------------------------------------------------===//

#include "ChatTask.h"

#include "ComposerBox.h"
#include "Config.h"

#include <QButtonGroup>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSizePolicy>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <utility>

namespace neverd::gui::pluginui {

ChatTask::ChatTask(const AppearanceContext *appearance, Apply apply,
                   std::function<void()> close, QWidget *parent)
    : QWidget(parent), Color(appearance), Send(std::move(apply)) {
  setObjectName("NeverDHarnessTaskPage");
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(2, 0, 6, 0);
  layout->setSpacing(9);
  auto *heading = new QHBoxLayout;
  Mark = new QLabel(this);
  Mark->setFixedSize(16, 16);
  heading->addWidget(Mark);
  Title = new QLabel(this);
  auto font = Title->font();
  font.setWeight(QFont::DemiBold);
  Title->setFont(font);
  Title->setWordWrap(true);
  heading->addWidget(Title, 1);
  ReplyAction = new QToolButton(this);
  ReplyAction->setObjectName("NeverDHarnessAdvisorReply");
  ReplyAction->setAutoRaise(true);
  ReplyAction->setCursor(Qt::PointingHandCursor);
  heading->addWidget(ReplyAction);
  layout->addLayout(heading);

  // Long progress notes scroll with the fields, never with the actions.
  Area = new QScrollArea(this);
  Area->setObjectName("NeverDHarnessTaskArea");
  Area->setFrameShape(QFrame::NoFrame);
  Area->setWidgetResizable(true);
  Area->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Area->viewport()->setAutoFillBackground(false);
  Area->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  layout->addWidget(Area, 1);
  auto *form = new QWidget(Area);
  form->setObjectName("NeverDHarnessTaskForm");
  auto *body = new QVBoxLayout(form);
  body->setContentsMargins(0, 0, 0, 0);
  body->setSpacing(8);
  body->setSizeConstraint(QLayout::SetMinAndMaxSize);
  const auto button = [](QWidget *parent, const char *name) {
    auto *item = new QPushButton(parent);
    item->setObjectName(QLatin1String(name));
    item->setProperty("customButtonFace", true);
    item->setFlat(true);
    item->setAutoDefault(false);
    item->setCursor(Qt::PointingHandCursor);
    return item;
  };
  auto *scope = new QFrame(form);
  scope->setObjectName("NeverDHarnessScope");
  auto *tabs = new QHBoxLayout(scope);
  tabs->setContentsMargins(3, 3, 3, 3);
  tabs->setSpacing(1);
  auto *group = new QButtonGroup(scope);
  Resume = button(scope, "NeverDHarnessResumeGoal");
  New = button(scope, "NeverDHarnessNewGoal");
  for (auto *tab : {Resume, New}) {
    tab->setCheckable(true);
    group->addButton(tab);
    tabs->addWidget(tab, 1);
    connect(tab, &QPushButton::clicked, this,
            [this, tab] { switchGoal(tab == Resume); });
  }
  body->addWidget(scope);
  Models = new QComboBox(form);
  Models->setObjectName("NeverDHarnessAdvisorModels");
  Models->setEditable(true);
  Models->setInsertPolicy(QComboBox::NoInsert);
  Models->setCompleter(nullptr);
  Models->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  Models->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  Models->lineEdit()->setObjectName("NeverDHarnessAdvisorModel");
  body->addWidget(Models);
  const auto label = [](QWidget *parent, const char *name) {
    auto *text = new QLabel(parent);
    text->setObjectName(QLatin1String(name));
    text->setTextFormat(Qt::PlainText);
    text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    text->setWordWrap(true);
    return text;
  };
  Info = label(form, "NeverDHarnessTaskInfo");
  body->addWidget(Info);
  Error = label(form, "NeverDHarnessTaskError");
  Error->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                 Qt::TextSelectableByKeyboard);
  body->addWidget(Error);
  auto *box = new ComposerBox(appearance, form);
  auto *editor = new QVBoxLayout(box);
  editor->setContentsMargins(7, 7, 7, 7);
  Field = new ComposerField(box);
  Field->setObjectName("NeverDHarnessTaskText");
  Field->setMinimumHeight(76);
  Field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  Field->document()->setDocumentMargin(7);
  editor->addWidget(Field);
  body->addWidget(box, 1);

  auto *limits = new QWidget(form);
  auto *grid = new QGridLayout(limits);
  grid->setContentsMargins(0, 0, 0, 0);
  grid->setVerticalSpacing(4);
  BudgetLabel = label(limits, "NeverDHarnessBudgetLabel");
  RoundsLabel = label(limits, "NeverDHarnessRoundsLabel");
  Tokens = new QLineEdit(limits);
  Tokens->setObjectName("NeverDHarnessGoalTokens");
  Rounds = new QLineEdit(limits);
  Rounds->setObjectName("NeverDHarnessGoalRounds");
  for (auto *field : {Tokens, Rounds}) {
    const int column = field == Tokens ? 0 : 1;
    auto *caption = field == Tokens ? BudgetLabel : RoundsLabel;
    caption->setBuddy(field);
    field->setInputMethodHints(Qt::ImhDigitsOnly);
    field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    grid->setColumnStretch(column, 1);
    grid->addWidget(caption, 0, column, Qt::AlignBottom);
    grid->addWidget(field, 1, column);
  }
  body->addWidget(limits);
  Note = label(form, "NeverDHarnessTaskNote");
  body->addWidget(Note);
  Progress = label(form, "NeverDHarnessGoalProgress");
  Progress->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                    Qt::TextSelectableByKeyboard);
  body->addWidget(Progress);
  Area->setWidget(form);
  form->setAutoFillBackground(false);

  auto *actions = new QHBoxLayout;
  actions->addStretch();
  Close = button(this, "NeverDHarnessTaskClose");
  Pause = button(this, "NeverDHarnessPauseGoal");
  Submit = button(this, "NeverDHarnessTaskSubmit");
  actions->addWidget(Close);
  actions->addWidget(Pause);
  actions->addWidget(Submit);
  layout->addLayout(actions);
  connect(Close, &QPushButton::clicked, this, std::move(close));
  connect(Pause, &QPushButton::clicked, this, [this] {
    setBusy(true);
    Send("pauseGoal", {});
  });
  connect(Submit, &QPushButton::clicked, this, &ChatTask::submit);
  const auto edited = [this] {
    Failure.clear();
    updateActions();
  };
  connect(Field, &QPlainTextEdit::textChanged, this, edited);
  connect(Models, &QComboBox::editTextChanged, this, edited);
  connect(Tokens, &QLineEdit::textChanged, this, edited);
  connect(Rounds, &QLineEdit::textChanged, this, edited);
  Feedback.setSingleShot(true);
  connect(&Feedback, &QTimer::timeout, this, &ChatTask::refreshIcons);
  connect(ReplyAction, &QToolButton::clicked, this, [this] {
    if (Answer.isEmpty()) {
      // Insert only on demand, as a single undoable edit. Never send it.
      Field->moveCursor(QTextCursor::End);
      Field->insertPlainText((Field->document()->isEmpty() ? "" : "\n\n") +
                             Latest);
      Field->setFocus(Qt::ShortcutFocusReason);
      return;
    }
    if (Field->textCursor().hasSelection())
      Field->copy();
    else
      QGuiApplication::clipboard()->setText(Answer);
    Feedback.start(1000);
    refreshIcons();
  });
  hide();
}

void ChatTask::open(bool goal, const QString &prefill, const QJsonObject &state,
                    const QString &latestReply) {
  Feedback.stop();
  Goal = goal;
  State = state;
  Question.clear();
  Answer.clear();
  Latest = latestReply;
  const auto status = State["status"].toString();
  Active = Goal && status == "active";
  Editing = Goal && status != "none" && status != "completed" &&
            !State["reviewLimitReached"].toBool();
  Resume->parentWidget()->setVisible(Editing && !Active);
  (Editing ? Resume : New)->setChecked(true);
  Tokens->parentWidget()->setVisible(Goal);
  Models->setVisible(!Goal);
  Models->clear();
  if (Goal) {
    const auto draft = [&](bool current) {
      const auto budget =
          state[current ? "tokenBudget" : "defaultTokenBudget"].toInteger();
      const auto rounds =
          state[current ? "roundLimit" : "defaultRoundLimit"].toInt();
      return Draft{prefill, budget ? QString::number(budget) : QString{},
                   QString::number(rounds)};
    };
    auto initial = draft(Editing);
    if (Active || prefill.isEmpty())
      initial.Text = state["objective"].toString();
    Alternate = draft(false);
    load(initial);
  } else {
    Alternate = {};
    for (const auto &model : state["models"].toArray())
      Models->addItem(model.toString());
    // An offered model is a choice, not consent to use the first one.
    const auto model = state["advisorModel"].toString();
    Models->setCurrentIndex(Models->findText(model));
    Models->setEditText(model);
    Field->setPlainText(prefill);
    Field->moveCursor(QTextCursor::End);
  }
  Failure = state["error"].toString();
  setBusy(false);
  show();
  focusField();
  Area->verticalScrollBar()->setValue(0);
}

void ChatTask::load(const Draft &draft) {
  Field->setPlainText(draft.Text);
  Tokens->setText(draft.Tokens);
  Rounds->setText(draft.Rounds);
}

void ChatTask::switchGoal(bool resume) {
  if (Editing == resume)
    return;
  Editing = resume;
  // Switching to a fresh budget is a preview, not a reset of either draft.
  load(std::exchange(
      Alternate, Draft{Field->toPlainText(), Tokens->text(), Rounds->text()}));
  Failure = Editing ? State["error"].toString() : QString{};
  retranslate();
  focusField();
}

void ChatTask::focusField() {
  if (!Goal && Answer.isEmpty() && Models->currentText().trimmed().isEmpty())
    Models->setFocus(Qt::ShortcutFocusReason);
  else
    Field->setFocus(Qt::ShortcutFocusReason);
}

void ChatTask::setBusy(bool busy) {
  Busy = busy;
  Resume->parentWidget()->setEnabled(!Busy);
  Tokens->setClearButtonEnabled(!Active && !Busy);
  Tokens->setReadOnly(Active || Busy);
  Rounds->setReadOnly(Active || Busy);
  Models->setEnabled(!Busy && Answer.isEmpty());
  Field->setReadOnly(Active || Busy || !Answer.isEmpty());
  Close->setEnabled(!Busy || !Goal);
  Pause->setVisible(Active);
  Pause->setEnabled(Active && !Busy);
  Submit->setVisible(!Active);
  ReplyAction->setVisible(!Goal && (!Latest.isEmpty() || !Answer.isEmpty()));
  ReplyAction->setEnabled(!Busy);
  retranslate();
  if (Busy && !Goal)
    Close->setFocus(Qt::ShortcutFocusReason);
}

void ChatTask::submit() {
  if (!Answer.isEmpty()) {
    Feedback.stop();
    Answer.clear();
    Field->setPlainText(Question);
    Field->moveCursor(QTextCursor::End);
    setBusy(false);
    focusField();
    return;
  }
  Failure.clear();
  setBusy(true);
  if (Goal) {
    Send(Editing ? "updateGoal" : "startGoal",
         {{"objective", Field->toPlainText().trimmed()},
          {"tokenBudget", Tokens->text().toLongLong()},
          {"roundLimit", Rounds->text().toInt()}});
  } else {
    Question = Field->toPlainText();
    Send("askAdvisor",
         {{"model", Models->currentText().trimmed()}, {"text", Question}});
  }
}

void ChatTask::showAnswer(const QString &answer, const QString &error) {
  if (!Goal && !answer.isEmpty()) {
    Answer = answer;
    Field->setPlainText(Answer);
    Field->moveCursor(QTextCursor::Start);
  }
  Failure = error;
  setBusy(false);
  focusField();
  Area->verticalScrollBar()->setValue(0);
}

void ChatTask::refreshIcons() {
  Mark->setPixmap(chatIcon(Goal ? "bookmark" : "comment",
                           Color(Goal ? "RowIconTransform" : "RowIconEdit"))
                      .pixmap(16, 16));
  const bool copied = Feedback.isActive();
  const bool append = Answer.isEmpty();
  ReplyAction->setToolButtonStyle(append ? Qt::ToolButtonTextOnly
                                         : Qt::ToolButtonIconOnly);
  ReplyAction->setText(
      append ? QCoreApplication::translate("AdvisorDialog", "Latest reply")
             : QCoreApplication::translate("ChatTranscript", "Copy"));
  ReplyAction->setIcon(
      append ? QIcon{}
             : chatIcon(copied ? "check" : "copy",
                        copied ? Color("IconEdit") : Color.secondary()));
  ReplyAction->setAccessibleName(ReplyAction->text());
  ReplyAction->setToolTip(
      copied ? QCoreApplication::translate("ChatTranscript", "Copied")
             : ReplyAction->text());
}

void ChatTask::retranslate() {
  refreshIcons();
  Title->setText(
      Goal ? QCoreApplication::translate("GoalEditor", "Persistent goal")
           : QCoreApplication::translate("AdvisorDialog", "Advisor"));
  setAccessibleName(Title->text());
  Resume->setText(QCoreApplication::translate("GoalStrip", "Resume"));
  New->setText(QCoreApplication::translate("GoalEditor", "Start new goal"));
  Close->setText(
      Busy && !Goal
          ? QCoreApplication::translate("ChatComposer", "Cancel request")
          : QCoreApplication::translate("GoalEditor", "Close"));
  Pause->setText(QCoreApplication::translate("GoalEditor", "Pause goal"));
  if (Goal) {
    const auto status = State["status"].toString();
    const bool reviewLimit = State["reviewLimitReached"].toBool();
    const bool previous = Editing || reviewLimit || status == "completed";
    Submit->setText(
        Editing ? QCoreApplication::translate("GoalEditor", "Save and resume")
        : status == "none"
            ? QCoreApplication::translate("GoalEditor", "Start goal")
            : New->text());
    Field->setAccessibleName(Title->text());
    Field->setHint(QCoreApplication::translate(
        "GoalEditor",
        "Describe the expected outcome and when it is complete…"));
    BudgetLabel->setText(
        QCoreApplication::translate("GoalEditor", "Total token budget"));
    RoundsLabel->setText(
        QCoreApplication::translate("GoalEditor", "Maximum rounds"));
    Tokens->setAccessibleName(BudgetLabel->text());
    Rounds->setAccessibleName(RoundsLabel->text());
    Tokens->setPlaceholderText(
        QCoreApplication::translate("GoalEditor", "Unlimited"));
    const auto used = QLocale().toString(State["usedTokens"].toInteger());
    const auto usage =
        QCoreApplication::translate("GoalEditor",
                                    "Usage so far: %1 tokens · Rounds: %2")
            .arg(State["estimated"].toBool() ? "≈ " + used : used)
            .arg(State["rounds"].toInt());
    if (reviewLimit)
      Info->setText(QCoreApplication::translate(
          "neverd::harness::HarnessController",
          "Review limit reached. Start a new goal to continue."));
    else if (Active)
      Info->setText(QCoreApplication::translate("GoalStrip", "In progress") +
                    " · " + usage);
    else if (status == "completed")
      Info->setText(QCoreApplication::translate("GoalStrip", "Completed") +
                    " · " + usage);
    else
      Info->setText(usage);
    Info->setVisible(previous);
    const auto summary = State["summary"].toString();
    Progress->setVisible(previous && !summary.isEmpty());
    Progress->setText(
        QCoreApplication::translate("GoalEditor", "Current progress") + "\n" +
        summary);
  } else {
    Models->setAccessibleName(
        QCoreApplication::translate("ModelSettings", "Model name"));
    Models->lineEdit()->setAccessibleName(Models->accessibleName());
    Models->lineEdit()->setPlaceholderText(
        QCoreApplication::translate("ModelSettings", "Choose a model"));
    Info->setText(
        Busy ? QCoreApplication::translate("neverd::harness::HarnessController",
                                           "Contacting the model.")
        : !Answer.isEmpty()
            ? QCoreApplication::translate("TurnUsageLabel", "Answer")
            : QCoreApplication::translate("AdvisorDialog",
                                          "One-time question"));
    Info->setVisible(Busy || !Answer.isEmpty());
    Field->setAccessibleName(Info->text());
    Field->setHint(
        QCoreApplication::translate("AdvisorDialog", "One-time question"));
    Progress->hide();
    Submit->setText(
        Answer.isEmpty()
            ? QCoreApplication::translate("AdvisorDialog", "Ask once")
            : QCoreApplication::translate("ToolCenter", "Back"));
  }
  updateActions();
}

void ChatTask::updateActions() {
  auto error = Failure;
  bool ready = !Field->toPlainText().trimmed().isEmpty();
  if (Goal) {
    const auto tokens = Tokens->text().toLongLong();
    const auto rounds = Rounds->text().toInt();
    // Only clearing the budget removes its cap. A bad paste, a typed zero
    // or an overflowing integer must not silently enable unlimited spend.
    const bool unlimited = Tokens->text().isEmpty();
    const bool valid =
        (unlimited || (tokens > 0 && tokens <= harness::kMaxGoalCounter &&
                       QString::number(tokens) == Tokens->text())) &&
        rounds > 0 && QString::number(rounds) == Rounds->text();
    const bool spent =
        Editing && (rounds <= State["rounds"].toInt() ||
                    (tokens > 0 && tokens <= State["usedTokens"].toInteger()));
    ready = ready && !Active && valid && !spent;
    if (!Active && !valid)
      error = QCoreApplication::translate(
          "neverd::harness::HarnessController",
          "The goal, token budget or round limit is invalid.");
    else if (!Active && spent)
      error = QCoreApplication::translate(
          "neverd::harness::HarnessController",
          "The goal has reached its budget or round limit. Adjust the goal "
          "settings first.");
    Note->setText(
        unlimited
            ? QCoreApplication::translate(
                  "GoalEditor", "Leave the budget blank for unlimited tokens. "
                                "One round can make several requests. Provider "
                                "limits and charges still apply.")
            : QCoreApplication::translate(
                  "GoalEditor",
                  "The budget covers input, output, subtasks and context "
                  "compaction. Each request reserves an estimate first; the "
                  "server's metering is authoritative. Resuming a goal keeps "
                  "the budget already used."));
    Note->setVisible(!Active);
  } else {
    ready = !Answer.isEmpty() ||
            (ready && !Models->currentText().trimmed().isEmpty());
    Note->setText(QCoreApplication::translate(
        "AdvisorDialog",
        "Only this text will be sent. Your chat stays unchanged."));
    Note->setVisible(!Busy && Answer.isEmpty());
  }
  Error->setText(error);
  Error->setVisible(!error.isEmpty());
  Submit->setEnabled(!Busy && ready);
}

} // namespace neverd::gui::pluginui
