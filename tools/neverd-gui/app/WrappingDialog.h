//===- WrappingDialog.h - Dialogs with wrapping rows ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep wrapped controls visible while the central view takes the spare room.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_WRAPPINGDIALOG_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_WRAPPINGDIALOG_H

#include <QDialog>

namespace neverd::gui {

/// A resizable dialog whose layout owns the minimum height.
class WrappingDialog : public QDialog {
public:
  using QDialog::QDialog;

protected:
  bool event(QEvent *event) override;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_WRAPPINGDIALOG_H
