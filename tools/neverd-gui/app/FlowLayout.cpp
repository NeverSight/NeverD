//===- FlowLayout.cpp - Direction-aware wrapping controls ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Preserve each control's size while wrapping rows in the reading direction.
//===----------------------------------------------------------------------===//

#include "FlowLayout.h"

#include <QStyle>
#include <QWidget>
#include <algorithm>

namespace neverd::gui {

FlowLayout::FlowLayout(QWidget *parent) : QLayout(parent) {
  setContentsMargins(0, 0, 0, 0);
}

FlowLayout::~FlowLayout() {
  while (QLayoutItem *item = takeAt(0))
    delete item;
}

void FlowLayout::addLayout(QLayout *layout) {
  addChildLayout(layout);
  addItem(layout);
}

void FlowLayout::addItem(QLayoutItem *item) { items_.append(item); }

int FlowLayout::count() const { return int(items_.size()); }

QLayoutItem *FlowLayout::itemAt(int index) const {
  return index >= 0 && index < items_.size() ? items_.at(index) : nullptr;
}

QLayoutItem *FlowLayout::takeAt(int index) {
  return index >= 0 && index < items_.size() ? items_.takeAt(index) : nullptr;
}

Qt::Orientations FlowLayout::expandingDirections() const { return {}; }

bool FlowLayout::hasHeightForWidth() const { return true; }

int FlowLayout::heightForWidth(int width) const {
  return arrange(QRect(0, 0, width, 0), false);
}

QSize FlowLayout::minimumSize() const {
  // As narrow as its widest item, which then has a row to itself.
  // A hidden command row contributes zero, not QSize()'s invalid -1.
  QSize size(0, 0);
  for (const QLayoutItem *item : items_)
    if (!item->isEmpty())
      size = size.expandedTo(item->minimumSize());
  const QMargins margins = contentsMargins();
  return size + QSize(margins.left() + margins.right(),
                      margins.top() + margins.bottom());
}

QSize FlowLayout::sizeHint() const {
  // Every item on one row.
  int width = 0, height = 0;
  bool first = true;
  for (const QLayoutItem *item : items_) {
    if (item->isEmpty())
      continue;
    const QSize hint = item->sizeHint();
    width += hint.width() + (first ? 0 : horizontalSpacing());
    height = std::max(height, hint.height());
    first = false;
  }
  const QMargins margins = contentsMargins();
  return {width + margins.left() + margins.right(),
          height + margins.top() + margins.bottom()};
}

void FlowLayout::setGeometry(const QRect &rect) {
  QLayout::setGeometry(rect);
  arrange(rect, true);
}

void FlowLayout::setHorizontalSpacing(int spacing) {
  if (horizontalSpacing_ == spacing)
    return;
  horizontalSpacing_ = spacing;
  invalidate();
}

int FlowLayout::arrange(const QRect &rect, bool place) const {
  const QMargins margins = contentsMargins();
  const QRect area = rect.marginsRemoved(margins);
  // The items of each row, a new row where the next item would not fit.
  struct Cell {
    QLayoutItem *item;
    QSize hint;
  };
  struct Row {
    QList<Cell> items;
    int width = 0;
  };
  QList<Row> rows(1);
  for (QLayoutItem *item : items_) {
    if (item->isEmpty())
      continue;
    const QSize hint = item->sizeHint();
    if (!rows.back().items.isEmpty() &&
        rows.back().width + horizontalSpacing() + hint.width() > area.width())
      rows.append(Row());
    Row &row = rows.back();
    if (!row.items.isEmpty())
      row.width += horizontalSpacing();
    row.items.append({item, hint});
    row.width += hint.width();
  }
  if (rows.front().items.isEmpty())
    return margins.top() + margins.bottom();
  int y = area.y();
  for (Row &row : rows) {
    // A filter or a range label can take the space left by the commands.
    // Measure a wrapping message at that width, not at its preferred width.
    int spare = area.width() - row.width;
    int height = 0;
    for (auto &[item, hint] : row.items) {
      if (item->expandingDirections().testFlag(Qt::Horizontal) ||
          (spare < 0 && item->hasHeightForWidth())) {
        hint.setWidth(
            std::max(item->minimumSize().width(), hint.width() + spare));
        spare = 0;
        if (item->hasHeightForWidth())
          hint.setHeight(item->heightForWidth(hint.width()));
      }
      height = std::max(height, hint.height());
    }
    if (place) {
      // Align the integer centres of the inclusive QRect extents. Rounding
      // half the height difference instead shifts even-height items up one
      // pixel beside an odd-height item.
      int left = area.x();
      const int center = y + (height - 1) / 2;
      for (const auto &[item, hint] : row.items) {
        // Only the last item can take up the spare space before it.
        // Keep it at the trailing edge even when it wraps to its own row.
        if (item == row.items.back().item &&
            item->alignment().testFlag(Qt::AlignTrailing))
          left = area.right() + 1 - hint.width();
        const QRect logical(QPoint(left, center - (hint.height() - 1) / 2),
                            hint);
        const auto direction = parentWidget()
                                   ? parentWidget()->layoutDirection()
                                   : Qt::LeftToRight;
        item->setGeometry(QStyle::visualRect(direction, area, logical));
        left += hint.width() + horizontalSpacing();
      }
    }
    y += height + verticalSpacing();
  }
  return y - verticalSpacing() - area.y() + margins.top() + margins.bottom();
}

int FlowLayout::horizontalSpacing() const {
  if (horizontalSpacing_ >= 0)
    return horizontalSpacing_;
  if (spacing() >= 0)
    return spacing();
  const QWidget *owner = parentWidget();
  return owner ? owner->style()->layoutSpacing(QSizePolicy::DefaultType,
                                               QSizePolicy::DefaultType,
                                               Qt::Horizontal, nullptr, owner)
               : 6;
}

int FlowLayout::verticalSpacing() const {
  if (spacing() >= 0)
    return spacing();
  const QWidget *owner = parentWidget();
  return owner ? owner->style()->layoutSpacing(QSizePolicy::DefaultType,
                                               QSizePolicy::DefaultType,
                                               Qt::Vertical, nullptr, owner)
               : 6;
}

} // namespace neverd::gui
