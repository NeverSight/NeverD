//===- FindInViewDialog.h - Search the originating pane --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One modeless find dialog for pseudocode, IR and disassembly text.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_FINDINVIEWDIALOG_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_FINDINVIEWDIALOG_H

#include "ViewSearch.h"
#include "WrappingDialog.h"

#include <QMetaObject>
#include <QPointer>
#include <QTimer>
#include <QVector>
#include <utility>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QToolButton;

namespace neverd::gui {

class CodeText;
class IconLabel;
class ListingView;

class FindInViewDialog final : public WrappingDialog {
  Q_OBJECT
public:
  explicit FindInViewDialog(QWidget *parent);
  ~FindInViewDialog() override;
  QSize sizeHint() const override;
  enum class Content { Native, Bytecode, Web };
  void search(CodeText *code, ListingView *listing,
              Content content = Content::Native);

protected:
  bool eventFilter(QObject *object, QEvent *event) override;
  void done(int result) override;

private:
  QWidget *target() const;
  void releaseTarget();
  void updateScope();
  void refreshDocument();
  void rebuildMatches(bool select);
  void step(bool forward, bool skipSelected = true);
  enum class RangeEdge { None, Start, End };
  void updateStatus(RangeEdge edge = RangeEdge::None);
  QString statusText() const;
  std::pair<int, int> selection() const;
  QPointer<CodeText> Code;
  QPointer<ListingView> Listing;
  Content Kind = Content::Native;
  QVector<QMetaObject::Connection> Connections;
  QLineEdit *Input;
  QCheckBox *MatchCase, *WholeWords, *Wrap;
  IconLabel *ScopeIcon;
  QLabel *Scope, *Status, *Boundary;
  QToolButton *Relax;
  QPushButton *Previous, *Next;
  QTimer Delay;
  QString Document;
  QVector<int> Matches;
  ViewSearchQuery Query;
  RangeEdge Reached = RangeEdge::None;
  bool Ready = false, Pending = false, Selecting = false;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_FINDINVIEWDIALOG_H
