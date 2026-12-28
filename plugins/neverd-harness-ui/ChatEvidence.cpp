//===- ChatEvidence.cpp - Read one citation in place ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ChatEvidence.h"

#include "MarkdownDocument.h"

#include <QCoreApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QPlainTextEdit>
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
  auto *row = new QHBoxLayout;
  row->setSpacing(6);
  column->addLayout(row);
  Title = new QLabel(this);
  Title->setObjectName("NeverDHarnessEvidenceTitle");
  Title->setTextFormat(Qt::PlainText);
  Title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  row->addWidget(Title, 1);
  Hint = new QLabel(this);
  Hint->setObjectName("NeverDHarnessEvidenceHint");
  Hint->setTextFormat(Qt::PlainText);
  Hint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
  row->addWidget(Hint, 3);

  Open = new QToolButton(this);
  Open->setObjectName("NeverDHarnessOpenEvidence");
  Close = new QToolButton(this);
  Close->setObjectName("NeverDHarnessCloseEvidence");
  for (auto *button : {Open, Close}) {
    button->setAutoRaise(true);
    button->setIconSize({15, 15});
    button->setFocusPolicy(Qt::TabFocus);
    button->setAttribute(Qt::WA_MacShowFocusRect, false);
    button->setCursor(Qt::PointingHandCursor);
    button->setFixedHeight(26);
    row->addWidget(button);
  }
  Close->setFixedWidth(26);
  connect(Open, &QToolButton::clicked, this, &ChatEvidence::openRequested);
  connect(Close, &QToolButton::clicked, this, &ChatEvidence::dismissed);

  Text = new QPlainTextEdit(this);
  Text->setObjectName("NeverDHarnessEvidenceText");
  Text->setReadOnly(true);
  Text->setUndoRedoEnabled(false);
  Text->setTabChangesFocus(true);
  Text->setFrameShape(NoFrame);
  Text->setLayoutDirection(Qt::LeftToRight);
  Text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
  Text->document()->setDocumentMargin(0);
  Syntax = new harness::syntax::EditorHighlighter(Text->document());
  column->addWidget(Text, 1);
  hide();
}

void ChatEvidence::present(const QJsonObject &page, const QString &number) {
  Number = number;
  const auto tool = page["tool"].toString();
  Language = tool == "read_disassembly"     ? "asm"
             : tool == "read_decompilation" ? "c"
                                            : "plain";
  Address = page["address"].toString();
  const auto position = page["documentLocation"].toObject();
  if (!position.isEmpty()) {
    const auto line =
        page["originalLine"].toInt(position["offset"].toInt() + 1);
    const bool instructions = position["view"] == "instructions";
    const auto label = page["documentLabel"].toString(
        position["document"].toString().toUpper());
    Address = label +
              (instructions ? QStringLiteral(" · #") : QStringLiteral(" · L")) +
              QString::number(line);
    Language = harness::MarkdownDocument::documentLanguage(
        position["document"].toString(), page["documentDialect"].toString(),
        position["view"].toString(), position["function"].toInt());
  }
  HasMore = page["hasMore"].toBool();
  Hint->setAccessibleName(page["hint"].toString());
  Hint->setVisible(Address.isEmpty());
  Open->setVisible(!Address.isEmpty());
  Text->setPlainText(page["text"].toString());
  refresh();
  show();
}

void ChatEvidence::unavailable(const QString &reason) {
  Address.clear();
  Open->hide();
  Hint->setAccessibleName(reason);
  Hint->show();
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
  Syntax->setStyle(Language, color.readingPalette());
  Open->setIcon(chatIcon("float", color("IconNavigation")));
  Open->setText(tr("Open in workbench"));
  Open->setAccessibleName(Open->text());
  Open->setToolTip(Open->text());
  Close->setIcon(chatIcon("chrome_close", color.secondary()));
  Close->setAccessibleName(tr("Close preview"));
  Close->setToolTip(Close->accessibleName() + " (Esc)");
  // A short citation needn't displace half a conversation. A long page
  // scrolls here independently and never increases the floating window.
  const int lines = std::clamp(Text->blockCount(), 3, 10);
  setMaximumHeight(layout()->contentsMargins().top() + Close->height() +
                   layout()->spacing() +
                   lines * Text->fontMetrics().lineSpacing() +
                   layout()->contentsMargins().bottom() + 2 * frameWidth());
  fitHeader();
}

void ChatEvidence::resizeEvent(QResizeEvent *event) {
  QFrame::resizeEvent(event);
  fitHeader();
}

void ChatEvidence::fitHeader() {
  auto title = Text->accessibleName();
  if (!Number.isEmpty())
    title += QLatin1Char(' ') + Number;
  if (!Address.isEmpty())
    title += QStringLiteral(" · \u2066%1\u2069").arg(Address);
  if (HasMore)
    title += QStringLiteral(" · ") + tr("First page");
  Title->setAccessibleName(title);
  const int space = width() - Close->width() - 36;
  const int label = Title->fontMetrics().horizontalAdvance(title);
  const int button = Open->fontMetrics().horizontalAdvance(Open->text()) + 44;
  Open->setToolButtonStyle(label + button <= space
                               ? Qt::ToolButtonTextBesideIcon
                               : Qt::ToolButtonIconOnly);
  const int titleWidth =
      std::max(0, space - (Open->isHidden() ? 0 : Open->sizeHint().width()));
  Title->setMaximumWidth(Hint->isHidden() ? QWIDGETSIZE_MAX : label + 2);
  for (auto *field : {Title, Hint}) {
    const auto full = field->accessibleName();
    const int room =
        field == Title ? titleWidth : std::max(0, space - label - 2);
    field->setText(field->fontMetrics().elidedText(full, Qt::ElideRight, room));
    field->setToolTip(field->text() == full ? QString{}
                                            : Qt::convertFromPlainText(full));
  }
}
} // namespace neverd::gui::pluginui
