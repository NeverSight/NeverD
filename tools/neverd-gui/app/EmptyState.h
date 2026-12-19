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
#include <QHeaderView>
#include <QLabel>
#include <QScrollBar>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>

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
  if (auto *tree = qobject_cast<QTreeView *>(&view);
      tree && !tree->isHeaderHidden()) {
    // A tree can shrink until its header and horizontal scroll bar leave
    // no room for the empty message. Keep a line even before filtering.
    tree->header()->ensurePolished();
    const auto margins = layout->contentsMargins();
    const int row =
        margins.top() + label->fontMetrics().height() + margins.bottom();
    const int height = tree->header()->sizeHint().height() + row +
                       tree->horizontalScrollBar()->sizeHint().height() +
                       2 * tree->frameWidth();
    tree->setMinimumHeight(std::max(tree->minimumHeight(), height));
    // Center in the full row. A fallback font can use the reserved
    // padding for taller glyphs, even if the text arrives later.
    layout->setContentsMargins(margins.left(), 0, margins.right(), 0);
  }
  return label;
}

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_EMPTYSTATE_H
