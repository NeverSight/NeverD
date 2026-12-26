//===- ReportTable.h - Read-only report rows -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read-only result tables with a common row height and selection behavior.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_REPORTTABLE_H
#define NEVERD_GUI_APP_REPORTTABLE_H

#include "WorkbenchStyle.h"

#include <QTableView>
#include <initializer_list>

class QAbstractItemModel;
class QEvent;
class QPaintEvent;
class QResizeEvent;

namespace neverd::gui {

/// Keep a fully visible target in view when its viewport gets shorter.
/// Do not pull someone who scrolled elsewhere back to the selection.
void keepVisibleRow(QAbstractItemView &View, const QResizeEvent &Event);

// Stretching the last section gives all the space to a state or address.
// Instead expand the name or share the space between the two instructions.
// Keep the sections interactive: once a reader sets a text width, leave it.
class ReportTable final : public QTableView {
public:
  ReportTable(QWidget *Parent, QAbstractItemModel *Model, const char *Name,
              std::initializer_list<int> Text = {});

  /// Compact inventories start at translated header widths, not a
  /// measurement of the data: reading a cell can request a new page.
  static ReportTable *byHeadings(QWidget *Parent, QAbstractItemModel *Model,
                                 const char *Name);

  /// Accommodate translated headings without freezing the column width.
  void setInitialWidth(int Column, int Width);
  /// Fit a local table's leading fields once, leaving a gutter between
  /// adjacent values. Never sample paged models just to set column widths.
  void fitLeadingColumns(int Count);
  void fitText();

  /// Give a custom cell delegate the same full-row hover as its neighbors.
  void initCellStyle(QStyleOptionViewItem &Option,
                     const QModelIndex &Index) const;

protected:
  void resizeEvent(QResizeEvent *Event) override;
  void paintEvent(QPaintEvent *Event) override;
  bool viewportEvent(QEvent *Event) override;

private:
  class RowDelegate;
  RowDelegate *Rows;
  TableTextWidths Columns;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_REPORTTABLE_H
