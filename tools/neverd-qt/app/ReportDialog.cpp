//===- ReportDialog.cpp - Resizable report windows ------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Size a report window for its command rows at the current width.
//===----------------------------------------------------------------------===//

#include "ReportDialog.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui {

ReportDialog::ReportDialog(QWidget *Parent)
    : QDialog(Parent), Layout(new QVBoxLayout(this)) {
  // The frame fits the title; also leave room for the widest command group.
  Layout->setHorizontalSizeConstraint(QLayout::SetMinimumSize);
}

QWidget *ReportDialog::commandPair(QPushButton *First, QPushButton *Second) {
  auto *Group = new QWidget(this);
  auto *Row = new QHBoxLayout(Group);
  Row->setContentsMargins(0, 0, 0, 0);
  for (auto *Button : {First, Second}) {
    Button->setAutoDefault(false);
    Row->addWidget(Button);
  }
  return Group;
}

bool ReportDialog::event(QEvent *Event) {
  // A flat command keeps its own Return without becoming the default.
  // Otherwise QDialog can start a new job from Export or even Close.
  if (Event->type() == QEvent::KeyPress) {
    auto *Key = static_cast<QKeyEvent *>(Event);
    auto *Button = qobject_cast<QPushButton *>(focusWidget());
    if (Button &&
        (Key->key() == Qt::Key_Return || Key->key() == Qt::Key_Enter) &&
        (Key->modifiers() & ~Qt::KeypadModifier) == Qt::NoModifier) {
      Key->accept();
      Button->click();
      return true;
    }
  }
  // Other events, notably DeferredDelete, can destroy this dialog.
  if (Event->type() != QEvent::Show && Event->type() != QEvent::Resize &&
      Event->type() != QEvent::LayoutRequest)
    return QDialog::event(Event);
  const bool Handled = QDialog::event(Event);
  if (isVisible()) {
    // A one-row minimum lets a wrapped footer squeeze the input fields.
    const int Needed = std::max(minimumSizeHint().height(),
                                layout()->totalMinimumHeightForWidth(width()));
    if (minimumHeight() != Needed)
      setMinimumHeight(Needed);
  }
  return Handled;
}

} // namespace neverd::gui
