//===- EmptyState.h - Feedback above an empty viewport -----------*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep feedback out of the model: it is not a command Return can activate.
/// The viewport excludes headings and scroll bars.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_EMPTYSTATE_H
#define NEVERD_GUI_APP_EMPTYSTATE_H

#include <QAbstractScrollArea>
#include <QLabel>
#include <QVBoxLayout>

namespace neverd::gui {

inline QLabel *emptyStateLabel(QAbstractScrollArea &view, const QString &text) {
  auto *label = new QLabel(text, view.viewport());
  label->setTextFormat(Qt::PlainText);
  label->setProperty("emptyState", true);
  label->setAttribute(Qt::WA_TransparentForMouseEvents);
  label->setAlignment(Qt::AlignCenter);
  label->setWordWrap(true);
  label->hide();
  auto *layout = new QVBoxLayout(view.viewport());
  layout->addWidget(label);
  return label;
}

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_EMPTYSTATE_H
