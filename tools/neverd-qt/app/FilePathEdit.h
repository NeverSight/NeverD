//===- FilePathEdit.h - File input with a chooser -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A path and its keyboard-accessible browse button share one frame.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_FILEPATHEDIT_H
#define NEVERD_GUI_APP_FILEPATHEDIT_H

#include <QLineEdit>

class QToolButton;

namespace neverd::gui {
class FilePathEdit final : public QLineEdit {
public:
  FilePathEdit(const QString &Text, const QString &Purpose, QWidget *Parent);

  /// The owning dialog supplies the file picker, filter and starting directory.
  QToolButton *const Browse;

protected:
  void resizeEvent(QResizeEvent *Event) override;
  void changeEvent(QEvent *Event) override;
  bool eventFilter(QObject *Object, QEvent *Event) override;

private:
  void placeButton();
};
} // namespace neverd::gui

#endif // NEVERD_GUI_APP_FILEPATHEDIT_H
