//===- FilePathEdit.cpp - File input with a chooser ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Reserve the trailing edge for Browse, including in mirrored forms.
//===----------------------------------------------------------------------===//

#include "FilePathEdit.h"

#include "Icons.h"

#include <QEvent>
#include <QKeyEvent>
#include <QStyle>
#include <QToolButton>

namespace neverd::gui {

FilePathEdit::FilePathEdit(const QString &Text, const QString &Purpose,
                           QWidget *Parent)
    : QLineEdit(Parent), Browse(new QToolButton(this)) {
  Browse->setText(Text);
  Browse->setIcon(icon("open"));
  Browse->setToolTip(Purpose);
  Browse->setAccessibleName(Purpose);
  Browse->setCursor(Qt::ArrowCursor);
  // Cocoa can skip a TabFocus-only button when cycling through the form.
  Browse->setFocusPolicy(Qt::StrongFocus);
  const int Size =
      style()->pixelMetric(QStyle::PM_SmallIconSize, nullptr, this);
  Browse->setIconSize(QSize(Size, Size));
  Browse->installEventFilter(this);
}

void FilePathEdit::resizeEvent(QResizeEvent *Event) {
  QLineEdit::resizeEvent(Event);
  placeButton();
}

void FilePathEdit::changeEvent(QEvent *Event) {
  QLineEdit::changeEvent(Event);
  if (Event->type() == QEvent::LayoutDirectionChange)
    placeButton();
}

void FilePathEdit::placeButton() {
  const int Edge =
      style()->pixelMetric(QStyle::PM_DefaultFrameWidth, nullptr, this);
  const int Side = height() - 2 * Edge;
  const QRect Box(width() - Side - Edge, Edge, Side, Side);
  Browse->setGeometry(QStyle::visualRect(layoutDirection(), rect(), Box));
  const int Room = Side + Edge;
  setTextMargins(isRightToLeft() ? Room : 0, 0, isRightToLeft() ? 0 : Room, 0);
}

bool FilePathEdit::eventFilter(QObject *Object, QEvent *Event) {
  // A tool button can otherwise pass Return through the line edit to OK.
  if (Object == Browse && Event->type() == QEvent::KeyPress) {
    const auto *Key = static_cast<QKeyEvent *>(Event);
    if ((Key->key() == Qt::Key_Return || Key->key() == Qt::Key_Enter) &&
        (Key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
      Browse->click();
      return true;
    }
  }
  return QLineEdit::eventFilter(Object, Event);
}
} // namespace neverd::gui
