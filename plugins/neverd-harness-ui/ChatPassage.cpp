//===- ChatPassage.cpp - Quoted text and inline follow-ups ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep the small chat and its follow-ups on the same workbench surface.
//===----------------------------------------------------------------------===//

#include "ChatPassage.h"

#include "ComposerBox.h"
#include "MessageText.h"

#include <QCoreApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QPixmap>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextDocument>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui::pluginui {
namespace {
QToolButton *tool(QWidget *parent, const char *name) {
  auto *button = new QToolButton(parent);
  button->setObjectName(name);
  button->setAutoRaise(true);
  button->setFocusPolicy(Qt::TabFocus);
  button->setAttribute(Qt::WA_MacShowFocusRect, false);
  button->setCursor(Qt::PointingHandCursor);
  button->setIconSize({15, 15});
  button->setFixedSize(26, 26);
  return button;
}

void label(QToolButton *button, const QIcon &icon, const QString &name) {
  button->setIcon(icon);
  button->setAccessibleName(name);
  button->setToolTip(Qt::convertFromPlainText(name));
}
} // namespace

ChatQuotes::ChatQuotes(const AppearanceContext *appearance, bool editable,
                       QWidget *parent)
    : QWidget(parent), Color(appearance) {
  setObjectName("NeverDHarnessQuotes");
  setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  auto *row = new QHBoxLayout(this);
  row->setContentsMargins(0, 0, 0, 0);
  row->setSpacing(2);
  Earlier = tool(this, "NeverDHarnessEarlierQuote");
  Link = tool(this, "NeverDHarnessJumpQuote");
  Link->setMinimumWidth(0);
  Link->setMaximumWidth(QWIDGETSIZE_MAX);
  Link->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  Link->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  Later = tool(this, "NeverDHarnessLaterQuote");
  row->addWidget(Earlier);
  row->addWidget(Link, 1);
  row->addWidget(Later);
  connect(Earlier, &QToolButton::clicked, this, [this] {
    --Current;
    refresh();
  });
  connect(Later, &QToolButton::clicked, this, [this] {
    ++Current;
    refresh();
  });
  connect(Link, &QToolButton::clicked, this,
          [this] { emit jump(Quotes.at(Current).toObject()); });
  if (editable) {
    Remove = tool(this, "NeverDHarnessRemoveQuote");
    row->addWidget(Remove);
    connect(Remove, &QToolButton::clicked, this, [this] {
      Quotes.removeAt(Current);
      Current = std::max<qsizetype>(0, std::min(Current, Quotes.size() - 1));
      refresh();
    });
  }
  hide();
}

void ChatQuotes::append(const QJsonObject &anchor) {
  Current = std::find(Quotes.cbegin(), Quotes.cend(), anchor) - Quotes.cbegin();
  if (Current == Quotes.size())
    Quotes.append(anchor);
  refresh();
}

void ChatQuotes::setQuotes(const QJsonArray &quotes) {
  if (Quotes == quotes)
    return;
  Quotes = quotes;
  Current = 0;
  refresh();
}

void ChatQuotes::resizeEvent(QResizeEvent *event) {
  QWidget::resizeEvent(event);
  fit();
}

void ChatQuotes::fit() {
  if (Quotes.isEmpty())
    return;
  auto text = Quotes.at(Current).toObject()["text"].toString().simplified();
  if (Quotes.size() > 1)
    text.prepend(
        QStringLiteral("%1/%2 · ").arg(Current + 1).arg(Quotes.size()));
  Link->setText(
      Link->fontMetrics()
          .elidedText(text, Qt::ElideMiddle, std::max(0, Link->width() - 42))
          .replace('&', "&&"));
}

void ChatQuotes::refresh() {
  setVisible(!Quotes.isEmpty());
  if (Quotes.isEmpty())
    return;
  const auto ink = Color.secondary();
  Earlier->setVisible(Quotes.size() > 1);
  Later->setVisible(Quotes.size() > 1);
  Earlier->setEnabled(Current > 0);
  Later->setEnabled(Current + 1 < Quotes.size());
  label(Earlier, chatIcon(isRightToLeft() ? "forward" : "back", ink),
        tr("Previous quote"));
  label(Later, chatIcon(isRightToLeft() ? "back" : "forward", ink),
        tr("Next quote"));
  if (Remove)
    label(Remove, chatIcon("close_small", ink), tr("Remove quote"));
  label(Link, chatIcon("jump", Color("IconNavigation")),
        tr("Show original passage") + "\n" +
            Quotes.at(Current).toObject()["text"].toString());
  layout()->activate();
  fit();
}

ChatPassage::ChatPassage(const AppearanceContext *appearance, QWidget *parent)
    : QFrame(parent), Appearance(appearance) {
  setObjectName("NeverDHarnessPassage");
  auto *column = new QVBoxLayout(this);
  column->setContentsMargins(8, 6, 8, 8);
  column->setSpacing(6);
  auto *header = new QHBoxLayout;
  header->setSpacing(4);
  Source = new ChatQuotes(appearance, false, this);
  Share = tool(this, "NeverDHarnessSharePassage");
  Replace = tool(this, "NeverDHarnessUseSelection");
  Replace->setMinimumWidth(0);
  Replace->setMaximumWidth(QWIDGETSIZE_MAX);
  Replace->setToolButtonStyle(Qt::ToolButtonTextOnly);
  connect(Replace, &QToolButton::clicked, this, [this] {
    // Keep the old draft attached to its original quote until the user
    // explicitly opts to ask the same question about their new selection.
    Save.stop();
    Anchor = Incoming;
    Incoming = {};
    render();
    issue("save");
    focusEditor();
  });
  Close = tool(this, "NeverDHarnessClosePassage");
  header->addWidget(Source, 1);
  header->addWidget(Replace);
  header->addWidget(Share);
  header->addWidget(Close, 0, Qt::AlignTrailing);
  column->addLayout(header);
  connect(Source, &ChatQuotes::jump, this, &ChatPassage::jump);
  connect(Close, &QToolButton::clicked, this, &ChatPassage::dismiss);
  connect(Share, &QToolButton::clicked, this, [this] {
    const auto history = Thread["history"].toArray();
    if (!history.isEmpty())
      emit quote(history.last().toObject()["answer"].toString());
  });

  Scroll = new QScrollArea(this);
  Scroll->setObjectName("NeverDHarnessPassageHistory");
  Scroll->setFrameShape(NoFrame);
  Scroll->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  Scroll->setMinimumHeight(fontMetrics().lineSpacing() + 4);
  Scroll->setWidgetResizable(true);
  Scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *contents = new QWidget;
  contents->setObjectName("NeverDHarnessPassageTurns");
  Answers = new QVBoxLayout(contents);
  Answers->setContentsMargins(5, 0, 5, 0);
  Answers->setSpacing(5);
  Answers->setAlignment(Qt::AlignTop);
  Answers->setSizeConstraint(QLayout::SetMinAndMaxSize);
  Notice = new QLabel(contents);
  Notice->setObjectName("NeverDHarnessPassageHint");
  Notice->setAlignment(Qt::AlignTop | Qt::AlignLeading);
  Notice->setWordWrap(true);
  Notice->setTextFormat(Qt::PlainText);
  Notice->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                  Qt::TextSelectableByKeyboard);
  // Measure wrapped text at its actual width. Minimum reserves the taller
  // natural size even when a translated hint fits on one or two lines.
  Notice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  Answers->addWidget(Notice);
  Scroll->setWidget(contents);
  contents->setAutoFillBackground(false);
  Scroll->viewport()->setAutoFillBackground(false);
  column->addWidget(Scroll, 1);
  auto *bar = Scroll->verticalScrollBar();
  connect(bar, &QScrollBar::valueChanged, this,
          [this, bar](int value) { Following = value == bar->maximum(); });
  connect(bar, &QScrollBar::rangeChanged, this, [this, bar](int, int maximum) {
    if (Following && !Turns.isEmpty())
      bar->setValue(maximum);
  });

  auto *input = new ComposerBox(appearance, this);
  auto *row = new QHBoxLayout(input);
  row->setContentsMargins(10, 4, 5, 4);
  row->setSpacing(4);
  Field = new ComposerField(input);
  Field->setObjectName("NeverDHarnessPassagePrompt");
  Field->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
  Field->document()->setDocumentMargin(2);
  row->addWidget(Field, 1);
  Send = tool(input, "NeverDHarnessPassageSend");
  row->addWidget(Send);
  column->addWidget(input);
  connect(Send, &QToolButton::clicked, this, [this] {
    if (!Thread["busy"].toBool())
      return submit();
    Pending = true;
    updateActions();
    issue("cancel");
  });
  Save.setSingleShot(true);
  connect(&Save, &QTimer::timeout, this, [this] { issue("save"); });
  connect(Field, &QPlainTextEdit::textChanged, this, [this] {
    updateActions();
    Save.start(400);
  });
  setTabOrder({Field, Send, Replace, Share, Close});
  hide();
}

QWidget *ChatPassage::editor() const { return Field; }

void ChatPassage::focusEditor() {
  (Archived ? static_cast<QWidget *>(Scroll) : editor())
      ->setFocus(Qt::ShortcutFocusReason);
}

void ChatPassage::reset() {
  Save.stop();
  hide();
  Thread = {};
  Anchor = {};
  Incoming = {};
}

void ChatPassage::setQuoteEnabled(bool enabled) {
  if (CanQuote == enabled)
    return;
  CanQuote = enabled;
  Share->setEnabled(enabled);
  for (const auto &turn : Turns)
    turn.Answer->QuoteEnabled = enabled;
}

void ChatPassage::open(const QJsonObject &anchor) {
  Incoming = {};
  Thread = {};
  Anchor = anchor;
  Archived = false;
  Following = true;
  Pending = true;
  {
    QSignalBlocker block(Field);
    Field->clear();
  }
  refresh();
  show();
  focusEditor();
  issue("open");
}

void ChatPassage::archive(const QJsonObject &anchor) {
  Incoming = {};
  Anchor = anchor;
  Archived = true;
  Following = false;
  Pending = false;
  Thread = {};
  refresh();
  show();
  Scroll->verticalScrollBar()->setValue(0);
  focusEditor();
}

void ChatPassage::issue(const QString &action) {
  QJsonObject values{{"action", action}, {"anchor", Anchor}};
  if (!id().isEmpty())
    values["id"] = id();
  if (action == "save" || action == "send")
    values["draft"] = Field->toPlainText();
  emit request(values);
}

void ChatPassage::flush() {
  if (Save.isActive()) {
    Save.stop();
    issue("save");
  }
}

void ChatPassage::submit() {
  // Return in the editor never acts as Stop.
  if (!Send->isEnabled() || Field->isReadOnly() || Field->composing())
    return;
  Save.stop();
  Pending = true;
  Following = true;
  updateActions();
  issue("send");
}

void ChatPassage::receive(const QJsonObject &thread, const QString &error) {
  Pending = false;
  if (thread.contains("id")) {
    if (id().isEmpty() && !thread["busy"].toBool() && Anchor.contains("text") &&
        !thread["draft"].toString().isEmpty() &&
        Anchor != thread["anchor"].toObject())
      Incoming = Anchor;
    if (thread["busy"].toBool())
      Incoming = {};
    Thread = thread;
    Anchor = thread["anchor"].toObject();
    // A background update may arrive after editing has already resumed.
    const auto draft = thread["draft"].toString();
    if (!Save.isActive() && Field->toPlainText() != draft) {
      QSignalBlocker block(Field);
      Field->setPlainText(draft);
      Field->moveCursor(QTextCursor::End);
    }
  }
  if (!error.isEmpty())
    Thread["error"] = error;
  render();
}

void ChatPassage::updateActions() {
  const bool busy = Thread["busy"].toBool();
  const auto ink = Colors(Appearance);
  Field->setReadOnly(Pending || busy || id().isEmpty());
  Replace->setVisible(!Incoming.isEmpty() && !Pending && !busy);
  Send->setEnabled(
      !Pending &&
      (busy || (!id().isEmpty() && !Field->toPlainText().trimmed().isEmpty())));
  if (busy) {
    QPixmap stop(10, 10);
    stop.fill(ink("IconError"));
    label(Send, QIcon(stop), tr("Stop follow-up"));
  } else {
    label(Send, chatIcon("up", ink("IconNavigation")), tr("Send follow-up"));
  }
}

void ChatPassage::refresh() {
  const auto ink = Colors(Appearance).secondary();
  label(Close, chatIcon("close_small", ink), tr("Close (Esc)"));
  Replace->setText(tr("Use this selection"));
  Replace->setAccessibleName(Replace->text());
  label(Share, chatIcon("string_references", Colors(Appearance)("RowIconList")),
        tr("Quote latest answer in main chat"));
  Field->setHint(tr("Ask about this passage…"));
  Field->setToolTip(QCoreApplication::translate(
      "neverd::gui::pluginui::FloatingChat",
      "Enter to send · Shift+Enter for a new line"));
  Field->setAccessibleName(Field->placeholderText());
  Field->setFixedHeight(std::max(26, Field->fontMetrics().lineSpacing() + 8));
  Source->refresh();
  render(true);
}

void ChatPassage::render(bool restyle) {
  Source->setQuotes(Anchor["text"].toString().isEmpty() ? QJsonArray{}
                                                        : QJsonArray{Anchor});
  Source->setVisible(!Archived && !Source->quotes().isEmpty());
  auto history = Thread["history"].toArray();
  Share->setVisible(!history.isEmpty());
  if (Thread["busy"].toBool())
    history.append(QJsonObject{{"question", Thread["question"]},
                               {"answer", Thread["partial"]}});
  while (Turns.size() > history.size()) {
    const auto turn = Turns.takeLast();
    delete turn.Question;
    delete turn.Answer;
    delete turn.Source;
  }
  for (qsizetype i = 0; i < history.size(); ++i) {
    const auto item = history.at(i).toObject();
    if (i == Turns.size()) {
      auto *contents = Scroll->widget();
      auto *source = new ChatQuotes(Appearance, false, contents);
      connect(source, &ChatQuotes::jump, this, &ChatPassage::jump);
      auto *question = new QLabel(contents);
      question->setObjectName("NeverDHarnessPassageQuestion");
      question->setTextFormat(Qt::PlainText);
      question->setAlignment(Qt::AlignTop | Qt::AlignLeading);
      question->setWordWrap(true);
      question->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                        Qt::TextSelectableByKeyboard);
      question->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
      auto *answer = new MessageText(Appearance, contents);
      answer->setObjectName("NeverDHarnessPassageAnswer");
      answer->QuoteEnabled = CanQuote;
      answer->QuoteSelection = [this](const QString &text) {
        emit quote(text);
      };
      for (auto *widget : QList<QWidget *>{source, question, answer})
        Answers->insertWidget(Answers->count() - 1, widget);
      Turns.append({question, answer, source, {}});
    }
    auto &turn = Turns[i];
    const auto anchor = item["anchor"].toObject();
    turn.Source->setQuotes(anchor.isEmpty() || anchor == Anchor
                               ? QJsonArray{}
                               : QJsonArray{anchor});
    if (restyle)
      turn.Source->refresh();
    turn.Question->setText(item["question"].toString());
    const auto text = item["answer"].toString();
    if (restyle || turn.Text != text) {
      turn.Answer->render(text, 0, !restyle && !turn.Text.isEmpty());
      turn.Text = text;
    }
    turn.Answer->setVisible(!text.isEmpty());
  }
  Field->parentWidget()->setVisible(!Archived);
  auto notice = Thread["error"].toString();
  if (Archived)
    notice = tr("Original unavailable · Saved quote") + "\n" +
             Anchor["text"].toString();
  else if (notice.isEmpty()) {
    if (Thread["busy"].toBool() || Pending)
      notice = tr("Working…");
    else if (Turns.isEmpty())
      notice = tr("Only this quote and your follow-ups are sent. The main chat "
                  "stays separate.");
  }
  Notice->setText(notice);
  Notice->setVisible(!notice.isEmpty());
  updateActions();
  // Reserve two lines for the explanation, including during the initial
  // read. Once a turn starts, keep the same split throughout streaming.
  const bool intro =
      Turns.isEmpty() && !Archived && Thread["error"].toString().isEmpty();
  setMaximumHeight(intro ? minimumSizeHint().height() +
                               Notice->fontMetrics().lineSpacing()
                         : QWIDGETSIZE_MAX);
}
} // namespace neverd::gui::pluginui
