//===- ReportTable.cpp - Read-only report rows --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read-only result tables with a common row height and selection behavior.
//===----------------------------------------------------------------------===//

#include "ReportTable.h"

#include "DevicePixels.h"
#include "Theme.h"

#include <QAbstractItemModel>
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
#include <QResizeEvent>
#include <QScrollBar>
#include <QStyle>
#include <QStyleOptionViewItem>
#include <QStyledItemDelegate>
#include <algorithm>

namespace neverd::gui {

// Qt flags the cell under the pointer, even in SelectRows mode. Tint the
// entire line, leaving text, selection and keyboard focus to the style.
class ReportTable::RowDelegate final : public QStyledItemDelegate {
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

ReportTable::ReportTable(QWidget *Parent, QAbstractItemModel *Model,
                         const char *Name, std::initializer_list<int> Text)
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

ReportTable *ReportTable::byHeadings(QWidget *Parent, QAbstractItemModel *Model,
                                     const char *Name) {
  auto *View = new ReportTable(Parent, Model, Name);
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

void ReportTable::setInitialWidth(int Column, int Width) {
  setColumnWidth(Column,
                 std::max(Width, horizontalHeader()->sectionSizeHint(Column)));
}

void ReportTable::fitLeadingColumns(int Count) {
  const int Gap = fontMetrics().horizontalAdvance(QLatin1Char('M'));
  for (int I = 0; I < Count; ++I) {
    resizeColumnToContents(I);
    setColumnWidth(I, columnWidth(I) + Gap);
  }
  fitText();
}

void ReportTable::fitText() {
  Columns.fit(*horizontalHeader(), viewport()->width());
}

void ReportTable::initCellStyle(QStyleOptionViewItem &Option,
                                const QModelIndex &Index) const {
  Rows->initStyleOption(&Option, Index);
}

void keepVisibleRow(QAbstractItemView &View, const QResizeEvent &Event) {
  if (Event.size().height() >= Event.oldSize().height())
    return;
  const auto Current = View.currentIndex();
  const auto Row = View.visualRect(Current);
  if (Row.top() < 0 || Row.bottom() >= Event.oldSize().height() ||
      Row.bottom() < Event.size().height())
    return;
  // Reveal just the row. The reader may be looking at another column.
  auto *Across = View.horizontalScrollBar();
  const int Offset = Across->value();
  View.scrollTo(Current);
  Across->setValue(Offset);
}

void ReportTable::resizeEvent(QResizeEvent *Event) {
  QTableView::resizeEvent(Event);
  fitText();
  keepVisibleRow(*this, *Event);
}

void ReportTable::paintEvent(QPaintEvent *Event) {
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

bool ReportTable::viewportEvent(QEvent *Event) {
  if (Event->type() == QEvent::HoverLeave)
    Rows->HoverY = -1;
  else if (Event->type() == QEvent::HoverMove ||
           Event->type() == QEvent::HoverEnter)
    Rows->HoverY = static_cast<QHoverEvent *>(Event)->position().toPoint().y();
  return QTableView::viewportEvent(Event);
}

} // namespace neverd::gui
