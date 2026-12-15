//===- ReportDialog.h - Resizable report windows ---------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep report commands together without squeezing the inputs above them.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_REPORTDIALOG_H
#define NEVERD_GUI_APP_REPORTDIALOG_H

#include "WrappingDialog.h"

class QPushButton;
class QVBoxLayout;

namespace neverd::gui {

class ReportDialog : public WrappingDialog {
protected:
  explicit ReportDialog(QWidget *Parent);

  /// One unit for wrapping and visibility, two separate keyboard targets.
  QWidget *commandPair(QPushButton *First, QPushButton *Second);
  QVBoxLayout *const Layout;

private:
  bool event(QEvent *Event) override;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_REPORTDIALOG_H
