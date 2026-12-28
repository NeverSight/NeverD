//===- ChatEvidence.cpp - Read one citation in place ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ChatEvidence.h"

#include "ChatFind.h"
#include "ElidedLabel.h"
#include "MarkdownDocument.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextOption>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui::pluginui {
ChatEvidence::ChatEvidence(const AppearanceContext *appearance, QWidget *parent)
    : QFrame(parent), Appearance(appearance) {
  setObjectName("NeverDHarnessEvidence");
  auto *column = new QVBoxLayout(this);
  column->setContentsMargins(12, 5, 6, 8);
  column->setSpacing(3);
  Header = new QHBoxLayout;
  Header->setSpacing(6);
  column->addLayout(Header);
  Title = new ElidedLabel(this);
  Title->setObjectName("NeverDHarnessEvidenceTitle");
  Header->addWidget(Title, 2);
  Hint = new ElidedLabel(this, Qt::ElideRight);
  Hint->setObjectName("NeverDHarnessEvidenceHint");
  Header->addWidget(Hint, 1);

  Search = new QToolButton(this);
  Search->setObjectName("NeverDHarnessFindEvidence");
  Copy = new QToolButton(this);
  Copy->setObjectName("NeverDHarnessCopyEvidence");
  Open = new QToolButton(this);
  Open->setObjectName("NeverDHarnessOpenEvidence");
  Close = new QToolButton(this);
  Close->setObjectName("NeverDHarnessCloseEvidence");
  for (auto *button : {Search, Copy, Open, Close}) {
    button->setAutoRaise(true);
    button->setIconSize({15, 15});
    button->setFocusPolicy(Qt::TabFocus);
    button->setAttribute(Qt::WA_MacShowFocusRect, false);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(26);
    Header->addWidget(button);
  }
  Search->setFixedWidth(26);
  Copy->setFixedWidth(26);
  Close->setFixedWidth(26);
  Feedback.setSingleShot(true);
  connect(&Feedback, &QTimer::timeout, this, &ChatEvidence::updateCopy);
  connect(Search, &QToolButton::clicked, this, [this] {
    // Use the same selected passage as the keyboard shortcut, even if the
    // composer currently owns focus. This does not transfer it to a draft.
    Text->setFocus(Qt::ShortcutFocusReason);
    showFind();
  });
  connect(Copy, &QToolButton::clicked, this, &ChatEvidence::copy);
  connect(Open, &QToolButton::clicked, this, &ChatEvidence::openRequested);
  connect(Close, &QToolButton::clicked, this, [this] {
    if (!closeFind())
      emit dismissed();
  });

  Text = new QPlainTextEdit(this);
  Text->setObjectName("NeverDHarnessEvidenceText");
  Text->setReadOnly(true);
  Text->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  Text->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  Text->setTextInteractionFlags(Qt::TextSelectableByKeyboard |
                                Qt::TextSelectableByMouse);
  Text->setUndoRedoEnabled(false);
  Text->setTabChangesFocus(true);
  Text->setFrameShape(NoFrame);
  Text->setLayoutDirection(Qt::LeftToRight);
  Text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  Text->document()->setDocumentMargin(0);
  Syntax = new harness::syntax::EditorHighlighter(Text->document());
  connect(Text, &QPlainTextEdit::copyAvailable, this, [this] {
    Feedback.stop();
    updateCopy();
  });
  connect(Text->document()->documentLayout(),
          &QAbstractTextDocumentLayout::documentSizeChanged, this,
          &ChatEvidence::fitHeight);
  column->addWidget(Text, 1);
  setTabOrder({Text, Search, Copy, Open, Close});
  hide();
}

QString ChatEvidence::documentRow(bool instructions, qint64 line) {
  return instructions ? tr("VM row %1").arg(line)
                      : QStringLiteral("L%1").arg(line);
}

void ChatEvidence::present(const QJsonObject &page, const QString &number) {
  closeFind();
  Number = number;
  const auto tool = page["tool"].toString();
  Language = tool == "read_disassembly"     ? "asm"
             : tool == "read_decompilation" ? "c"
                                            : "plain";
  Address = page["address"].toString();
  List = page["documentPart"].toString();
  Range = page["documentRange"].toString();
  if (List == "matches")
    List = page["documentView"].toString();
  DocumentTitle.clear();
  const auto position = page["documentLocation"].toObject();
  // Older servers provide display details only through a live location.
  // The saved label, line and syntax never make the Open action available.
  const auto document =
      page["documentLanguage"].toString(position["document"].toString());
  if (!document.isEmpty()) {
    const auto view =
        page["documentView"].toString(position["view"].toString());
    const auto row = page["documentRow"].toInt(position["offset"].toInt() + 1);
    const auto line = page["originalLine"].toInt(row);
    const auto label = page["documentLabel"].toString(document.toUpper());
    DocumentTitle = label + QStringLiteral(" · ") +
                    documentRow(view == "instructions", line);
    Language = harness::MarkdownDocument::documentLanguage(
        document, page["documentDialect"].toString(), view,
        page["documentFunction"].toInt(position["function"].toInt()));
  }
  HasMore = page["hasMore"].toBool();
  Hint->setAccessibleName(page["hint"].toString());
  const bool canOpen = !Address.isEmpty() || !position.isEmpty();
  Open->setVisible(canOpen);
  Feedback.stop();
  Preview = page["text"].toString();
  Text->setPlainText(Preview);
  Copy->setVisible(!Preview.isEmpty());
  refresh();
  show();
}

void ChatEvidence::showFind() {
  // Reuse the header row: opening Find must not resize the transcript.
  if (!Find) {
    Find = new QLineEdit(this);
    Find->setObjectName("NeverDHarnessEvidenceFind");
    Find->setProperty("neverdSearchField", true);
    Find->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    Find->setFixedHeight(Close->height());
    Header->insertWidget(0, Find, 1);
    Count = new QLabel(this);
    Count->setObjectName("NeverDHarnessEvidenceFindCount");
    Count->setTextFormat(Qt::PlainText);
    Header->insertWidget(1, Count);
    setTabOrder(Text, Find);
    connect(Find, &QLineEdit::textChanged, this, [this] { findMatch(0); });
    connect(Find, &QLineEdit::returnPressed, this, [this] {
      findMatch(QGuiApplication::keyboardModifiers().testFlag(Qt::ShiftModifier)
                    ? -1
                    : 1);
    });
  }
  Find->show();
  if (Text->hasFocus()) {
    const auto selected = Text->textCursor().selectedText();
    if (!selected.contains(QChar::ParagraphSeparator) &&
        !selected.contains(QChar::LineSeparator) &&
        !selected.trimmed().isEmpty() && selected.size() <= Find->maxLength()) {
      if (selected == Find->text())
        findMatch(0);
      else
        Find->setText(selected);
    }
  }
  fitHeader();
  Find->setFocus(Qt::ShortcutFocusReason);
  Find->selectAll();
}

bool ChatEvidence::stepFind(int step) {
  if (!Find || !Find->isVisible() || !isAncestorOf(QApplication::focusWidget()))
    return false;
  findMatch(step);
  return true;
}

void ChatEvidence::findMatch(int step) {
  auto cursor = Text->textCursor();
  const auto query = Find->text();
  if (!step) {
    Hits.clear();
    if (!query.isEmpty()) {
      // Keep document positions after CRLF normalization, but don't turn
      // literal nonbreaking spaces into ordinary spaces as toPlainText does.
      const auto text = Text->document()->toRawText();
      qsizetype start = 0;
      while ((start = text.indexOf(query, start, Qt::CaseInsensitive)) >= 0) {
        Hits.append(int(start));
        start += query.size();
      }
    }
    Current =
        Hits.isEmpty()
            ? -1
            : std::max<qsizetype>(0, Hits.indexOf(cursor.selectionStart()));
  } else if (!Hits.isEmpty()) {
    Current = (Current + step + Hits.size()) % Hits.size();
  }
  if (Current >= 0) {
    cursor.setPosition(Hits.at(Current));
    cursor.setPosition(cursor.position() + int(query.size()),
                       QTextCursor::KeepAnchor);
  } else {
    cursor.clearSelection();
  }
  Text->setTextCursor(cursor);
  ChatFind::display(Find, Count, Current + 1, Hits.size());
}

bool ChatEvidence::closeFind() {
  if (!Find || Find->isHidden())
    return false;
  if (isAncestorOf(QApplication::focusWidget()))
    Text->setFocus(Qt::ShortcutFocusReason);
  Find->hide();
  // Keep the chosen passage selected for reading or copying.
  const QSignalBlocker block(Find);
  Find->setText({});
  Hits.clear();
  Current = -1;
  Count->hide();
  fitHeader();
  return true;
}

void ChatEvidence::copyShortcut() {
  if (Find && Find->hasFocus())
    Find->copy();
  else
    copy();
}

void ChatEvidence::copy() {
  if (Preview.isEmpty())
    return;
  // The plain editor normalizes line endings and nonbreaking spaces in
  // toPlainText(). Keep the saved text intact when copying the whole page.
  const auto cursor = Text->textCursor();
  const bool whole =
      !cursor.hasSelection() ||
      (cursor.selectionStart() == 0 &&
       cursor.selectionEnd() == Text->document()->characterCount() - 1);
  const auto text =
      whole ? Preview
            : cursor.selectedText().replace(QChar::ParagraphSeparator, u'\n');
  QGuiApplication::clipboard()->setText(text);
  Feedback.start(1000);
  updateCopy();
}

void ChatEvidence::updateCopy() {
  const Colors color(Appearance);
  const bool copied = Feedback.isActive();
  Copy->setIcon(chatIcon(copied ? "check" : "copy",
                         copied ? color("IconEdit") : color.secondary()));
  const auto action = Text->textCursor().hasSelection() ? tr("Copy selection")
                                                        : tr("Copy preview");
  Copy->setAccessibleName(action);
  Copy->setToolTip(copied
                       ? QCoreApplication::translate("ChatTranscript", "Copied")
                       : action + " (" +
                             QKeySequence(QKeySequence::Copy)
                                 .toString(QKeySequence::NativeText) +
                             ')');
}

void ChatEvidence::unavailable(const QString &reason) {
  Address.clear();
  Open->hide();
  Hint->setAccessibleName(reason);
  fitHeader();
}

void ChatEvidence::refresh() {
  const Colors color(Appearance);
  const auto name = QCoreApplication::translate("SidePanel", "Evidence");
  Text->setAccessibleName(name);
  Text->setPlaceholderText(tr("No text was saved for this evidence."));
  Text->setFont(Appearance
                    ? Appearance->codeFont()
                    : QFontDatabase::systemFont(QFontDatabase::FixedFont));
  Text->setMinimumHeight(Text->fontMetrics().height());
  Text->setTabStopDistance(4 * Text->fontMetrics().horizontalAdvance(u' '));
  Syntax->setStyle(Language, color.readingPalette());
  updateCopy();
  Search->setIcon(chatIcon("search_text", color("RowIconSearch")));
  Search->setAccessibleName(tr("Find in preview"));
  Search->setToolTip(
      Search->accessibleName() + " (" +
      QKeySequence(QKeySequence::Find).toString(QKeySequence::NativeText) +
      ')');
  Open->setIcon(chatIcon("float", color("IconNavigation")));
  Open->setText(tr("Open in workbench"));
  Open->setAccessibleName(Open->text());
  Open->setToolTip(Open->text());
  Close->setIcon(chatIcon("chrome_close", color.secondary()));
  fitHeight();
  fitHeader();
}

void ChatEvidence::fitHeight() {
  // A short citation needn't displace half a conversation. A long page
  // scrolls here independently. Count wrapped lines in a narrow window.
  const int lines = std::clamp(Text->document()->lineCount(), 3, 10);
  setMaximumHeight(layout()->contentsMargins().top() + Close->height() +
                   layout()->spacing() +
                   lines * Text->fontMetrics().lineSpacing() +
                   layout()->contentsMargins().bottom() + 2 * frameWidth());
}

void ChatEvidence::resizeEvent(QResizeEvent *event) {
  QFrame::resizeEvent(event);
  fitHeader();
}

void ChatEvidence::fitHeader() {
  const bool searching = Find && !Find->isHidden();
  Close->setAccessibleName(searching ? tr("Close search")
                                     : tr("Close preview"));
  Close->setToolTip(Close->accessibleName() + " (Esc)");
  Title->setVisible(!searching);
  Search->setVisible(!searching && !Preview.isEmpty());
  // Give saved list titles the whole row. Keep their explanation available
  // on hover; a stale location or a read failure must remain visible.
  Hint->setVisible(!searching && Open->isHidden() && List.isEmpty());
  if (searching) {
    Open->setToolButtonStyle(Qt::ToolButtonIconOnly);
    Find->setPlaceholderText(tr("Find in preview"));
    Find->setAccessibleName(Find->placeholderText());
    ChatFind::display(Find, Count, Current + 1, Hits.size());
    return;
  }
  auto title = Text->accessibleName();
  if (!Number.isEmpty())
    title += QLatin1Char(' ') + Number;
  const auto separator = QStringLiteral(" · ");
  const auto prefix = title.size() + separator.size();
  const auto &detail = Address.isEmpty() ? DocumentTitle : Address;
  if (!detail.isEmpty())
    title += QStringLiteral(" · \u2066%1\u2069").arg(detail);
  else if (!List.isEmpty()) {
    const auto kind = List == "components"     ? tr("Components")
                      : List == "functions"    ? tr("Functions")
                      : List == "instructions" ? tr("Instruction matches")
                                               : tr("Source matches");
    title += separator + kind;
    if (!Range.isEmpty())
      title += separator + Range;
  }
  if (HasMore)
    title += separator + tr("First page");
  const auto margins = layout()->contentsMargins();
  const auto gap = Header->spacing();
  int space = contentsRect().width() - margins.left() - margins.right();
  for (const auto *button : {Search, Copy, Close})
    if (!button->isHidden())
      space -= button->width() + gap;
  // Cap the title at its natural width, never at the hidden shelf's
  // provisional width. The layout shares the row 2:1; each label elides
  // against its actual contents rect as the layout and font change.
  Title->ensurePolished();
  const int label = Title->fontMetrics().horizontalAdvance(title);
  Title->setMaximumWidth(Hint->isHidden() ? QWIDGETSIZE_MAX : label + 2);
  // On a narrow shelf keep the scope and range together instead of
  // clipping the only word that distinguishes source from instructions.
  const bool shortList = !List.isEmpty() && label > space;
  Title->setFullText(shortList ? title.mid(prefix) : title);
  if (shortList)
    Title->setAccessibleName(title);
  Title->setAccessibleDescription(List.isEmpty() ? QString()
                                                 : Hint->accessibleName());
  if (!Title->accessibleDescription().isEmpty())
    title += u'\n' + Title->accessibleDescription();
  Title->setToolTip(Qt::convertFromPlainText(title));
  Hint->setFullText(Hint->accessibleName());
  Hint->setToolTip(Qt::convertFromPlainText(Hint->accessibleName()));
  if (!Open->isHidden()) {
    space -= gap;
    const int button = Open->fontMetrics().horizontalAdvance(Open->text()) + 44;
    Open->setToolButtonStyle(label + button <= space
                                 ? Qt::ToolButtonTextBesideIcon
                                 : Qt::ToolButtonIconOnly);
  }
}
} // namespace neverd::gui::pluginui
