//===- RecordDetails.cpp - Plain text with supporting details -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A single selectable document for a selected record and its metadata.
//===----------------------------------------------------------------------===//

#include "RecordDetails.h"

#include "Theme.h"

#include <QFont>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFormat>

namespace neverd::gui {

RecordDetails::RecordDetails(QWidget *Parent) : QPlainTextEdit(Parent) {
  setReadOnly(true);
  setProperty("readPanel", true);
  document()->setDocumentMargin(0);
  connect(&Theme::instance(), &Theme::changed, this,
          [this] { styleMetadata(extraSelections()); });
}

void RecordDetails::clearRecord() {
  setExtraSelections({});
  clear();
}

void RecordDetails::setRecord(const QString &Title, const QString &Lead,
                              const QString &Body, const QString &Footer) {
  clearRecord();
  QTextCursor Cursor(document());
  QTextCharFormat Heading;
  Heading.setFontWeight(QFont::DemiBold);
  Heading.setProperty(QTextFormat::FontSizeAdjustment, 1);
  Cursor.insertText(Title, Heading);
  const int Start = Cursor.position();
  // An ID-only record has no lead. Reset the type here rather than
  // relying on an insertion that may be empty to end the heading.
  Cursor.setCharFormat(QTextCharFormat{});
  Cursor.insertText(Lead);
  const int End = Cursor.position();
  Cursor.insertText(Body);
  const int Tail = Cursor.position();
  Cursor.insertText(Footer);

  const auto Span = [&](int From, int To) {
    QTextEdit::ExtraSelection Selection;
    Selection.cursor = Cursor;
    Selection.cursor.setPosition(From);
    Selection.cursor.setPosition(To, QTextCursor::KeepAnchor);
    return Selection;
  };
  QList<QTextEdit::ExtraSelection> Spans{Span(Start, End)};
  if (Cursor.position() > Tail)
    Spans.append(Span(Tail, Cursor.position()));
  styleMetadata(Spans);
  moveCursor(QTextCursor::Start);
}

// Recolor only the secondary runs. Switching themes must not disturb
// a selection or scroll a long record back to the top.
void RecordDetails::styleMetadata(QList<QTextEdit::ExtraSelection> Spans) {
  const auto Ink = Theme::instance().chrome("SecondaryText");
  for (auto &Span : Spans)
    Span.format.setForeground(Ink);
  setExtraSelections(Spans);
}

} // namespace neverd::gui
