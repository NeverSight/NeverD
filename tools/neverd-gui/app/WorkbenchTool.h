//===- WorkbenchTool.h - A review surface hosted as a workbench tab -------===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Host a review in a document tab with the workbench close lifecycle.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_WORKBENCHTOOL_H
#define NEVERD_GUI_APP_WORKBENCHTOOL_H

#include <QCloseEvent>
#include <QDialog>
#include <QPushButton>

namespace neverd::gui {

enum class ToolPlacement { Window, Dock };

/// Keep the existing independent viewer and its session, but leave the
/// frame, lifetime and close command to the dock when used in the workbench.
class WorkbenchTool : public QDialog {
public:
  bool embedded() const { return placement_ == ToolPlacement::Dock; }

  void reject() override {
    if (!embedded())
      QDialog::reject();
  }

protected:
  WorkbenchTool(QWidget *parent, ToolPlacement placement)
      : QDialog(parent), placement_(placement) {
    if (embedded()) {
      setWindowFlags(Qt::Widget);
      setAttribute(Qt::WA_QuitOnClose, false);
      setAcceptDrops(true);
    } else {
      setWindowFlags((windowFlags() | Qt::WindowMinMaxButtonsHint) &
                     ~Qt::WindowContextHelpButtonHint);
      setAttribute(Qt::WA_DeleteOnClose);
    }
  }

  void closeEvent(QCloseEvent *event) override {
    // The dock forwards its close event to its guest. QDialog normally
    // calls reject() and vetoes the close if the dialog is still visible.
    // A workbench tab is hidden by its host, not finished or destroyed.
    if (embedded())
      event->accept();
    else
      QDialog::closeEvent(event);
  }

  void showEvent(QShowEvent *event) override {
    QDialog::showEvent(event);
    if (!embedded())
      return;
    // Return in a filter or in a different tab must never activate a form
    // command. Leave modal pickers and their OK buttons alone.
    for (auto *button : findChildren<QPushButton *>())
      if (button->window() == window()) {
        button->setAutoDefault(false);
        button->setDefault(false);
      }
  }

private:
  const ToolPlacement placement_;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_WORKBENCHTOOL_H
