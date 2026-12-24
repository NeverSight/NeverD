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
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QScrollBar>
#include <QStyle>
#include <QTableView>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>

namespace neverd::gui {

/// Leave the message centered, even in a list only one line tall. The
/// optional mark lives in spare space, not in the list's size hint.
class EmptyStateLabel final : public QLabel {
public:
  EmptyStateLabel(const QString &text, const QIcon &mark, QWidget *parent)
      : QLabel(text, parent), mark_(mark) {}

private:
  void paintEvent(QPaintEvent *event) override {
    QLabel::paintEvent(event);
    if (mark_.isNull() || text().isEmpty())
      return;
    const int side = style()->pixelMetric(QStyle::PM_SmallIconSize);
    const int gap = side / 2;
    const int top = (height() - heightForWidth(width())) / 2 - gap - side;
    if (top < gap || width() < side + 2 * gap)
      return;
    QPainter painter(this);
    mark_.paint(&painter, (width() - side) / 2, top, side, side);
  }

  QIcon mark_;
};

inline QLabel *emptyStateLabel(QAbstractScrollArea &view, const QString &text,
                               const QIcon &mark = {}) {
  auto *label = new EmptyStateLabel(text, mark, view.viewport());
  label->setTextFormat(Qt::PlainText);
  label->setProperty("emptyState", true);
  label->setAttribute(Qt::WA_TransparentForMouseEvents);
  label->setAlignment(Qt::AlignCenter);
  label->setWordWrap(true);
  label->hide();
  auto *layout = new QVBoxLayout(view.viewport());
  layout->addWidget(label);
  QHeaderView *header = nullptr;
  if (auto *tree = qobject_cast<QTreeView *>(&view))
    header = tree->header();
  else if (auto *table = qobject_cast<QTableView *>(&view))
    header = table->horizontalHeader();
  if (header && !header->isHidden()) {
    // Keep a line between the header and horizontal scroll bar even
    // before filtering. Showing the hint must not move the splitter.
    header->ensurePolished();
    const auto margins = layout->contentsMargins();
    const int row =
        margins.top() + label->fontMetrics().height() + margins.bottom();
    const int height = header->sizeHint().height() + row +
                       view.horizontalScrollBar()->sizeHint().height() +
                       2 * view.frameWidth();
    view.setMinimumHeight(std::max(view.minimumHeight(), height));
    // Center in the full row. A fallback font can use the reserved
    // padding for taller glyphs, even if the text arrives later.
    layout->setContentsMargins(margins.left(), 0, margins.right(), 0);
  }
  return label;
}

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_EMPTYSTATE_H
