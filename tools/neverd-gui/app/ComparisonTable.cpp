//===- ComparisonTable.cpp - Tables shared by comparison views ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read-only result tables with a common row height and selection behavior.
//===----------------------------------------------------------------------===//

#include "ComparisonTable.h"

#include "ComparisonModel.h"
#include "DevicePixels.h"
#include "Theme.h"

#include <QAbstractItemView>
#include <QEvent>
#include <QFontMetrics>
#include <QHeaderView>
#include <QHoverEvent>
#include <QItemSelectionModel>
#include <QModelIndex>
#include <QPainter>
#include <QPen>
#include <QRect>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <algorithm>

namespace neverd::gui {

// Qt flags the cell under the pointer, even in SelectRows mode. Tint the
// entire line, leaving text, selection and keyboard focus to the style.
class ComparisonTable::RowDelegate final : public QStyledItemDelegate {
public:
  using QStyledItemDelegate::QStyledItemDelegate;
  int HoverY = -1;

  void initStyleOption(QStyleOptionViewItem *Option,
                       const QModelIndex &Index) const override {
    QStyledItemDelegate::initStyleOption(Option, Index);
    Option->state &= ~QStyle::State_MouseOver;
    if ((Option->state & QStyle::State_Enabled) &&
        !(Option->state & QStyle::State_Selected) && HoverY >= 0 &&
        HoverY >= Option->rect.top() && HoverY <= Option->rect.bottom())
      Option->backgroundBrush = Theme::instance().chrome("Hover");
  }
};

ComparisonTable::ComparisonTable(QWidget *Parent, ComparisonModel *Model,
                                 const char *Name,
                                 std::initializer_list<int> Text)
    : QTableView(Parent), Rows(new RowDelegate(this)), Columns(Text) {
  setObjectName(Name);
  viewport()->setAttribute(Qt::WA_Hover);
  setItemDelegate(Rows);
  setModel(Model);
  ensurePolished();
  setSelectionBehavior(QAbstractItemView::SelectRows);
  setSelectionMode(QAbstractItemView::SingleSelection);
  setEditTriggers(QAbstractItemView::NoEditTriggers);
  setAlternatingRowColors(true);
  setWordWrap(false);
  setShowGrid(false);
  horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  verticalHeader()->hide();
  verticalHeader()->setDefaultSectionSize(fontMetrics().height() + 8);
}

ComparisonTable *ComparisonTable::byHeadings(QWidget *Parent,
                                             ComparisonModel *Model,
                                             const char *Name) {
  auto *View = new ComparisonTable(Parent, Model, Name);
  auto *Header = View->horizontalHeader();
  Header->setStretchLastSection(true);
  for (int I = 0; I < Model->columnCount(); ++I)
    View->setColumnWidth(
        I,
        Header->fontMetrics().horizontalAdvance(
            Model->headerData(I, Qt::Horizontal, Qt::DisplayRole).toString()) +
            28);
  return View;
}

void ComparisonTable::setInitialWidth(int Column, int Width) {
  setColumnWidth(Column,
                 std::max(Width, horizontalHeader()->sectionSizeHint(Column)));
}

void ComparisonTable::fitText() {
  Columns.fit(*horizontalHeader(), viewport()->width());
}

void ComparisonTable::resizeEvent(QResizeEvent *Event) {
  QTableView::resizeEvent(Event);
  fitText();
}

void ComparisonTable::paintEvent(QPaintEvent *Event) {
  QTableView::paintEvent(Event);
  // The high-contrast palettes can have a transparent selection. Draw
  // their edge once around the row, not around each cell. Other themes
  // intentionally have no edge.
  const auto Edge = Theme::instance().chrome("ListSelectionBorder");
  if (!Edge.alpha())
    return;
  QPainter Painter(viewport());
  DevicePixels Pixels(Painter);
  Painter.setPen(QPen(Edge, Pixels.width(1)));
  for (const auto &Index : selectionModel()->selectedRows()) {
    const int Row = Index.row();
    const QRect Bounds(0, rowViewportPosition(Row), viewport()->width(),
                       rowHeight(Row));
    Painter.drawRect(Pixels.outline(Bounds, 1));
  }
}

bool ComparisonTable::viewportEvent(QEvent *Event) {
  if (Event->type() == QEvent::HoverLeave)
    Rows->HoverY = -1;
  else if (Event->type() == QEvent::HoverMove ||
           Event->type() == QEvent::HoverEnter)
    Rows->HoverY = static_cast<QHoverEvent *>(Event)->position().toPoint().y();
  return QTableView::viewportEvent(Event);
}

} // namespace neverd::gui
