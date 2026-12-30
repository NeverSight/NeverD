//===- CopyFeedback.h - Paired pane copy acknowledgement -------*- C++ -*-===//
//
//                         NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// One check mark per pair of panes, on the button that last copied text.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_GUI_APP_COPYFEEDBACK_H
#define NEVERD_GUI_APP_COPYFEEDBACK_H

#include <QIcon>
#include <QPointer>
#include <QString>
#include <QTimer>

class QToolButton;

namespace neverd::gui {

class CopyFeedback {
public:
  CopyFeedback();
  void copy(QToolButton *button, const QString &text);
  /// Clear the acknowledgement when the displayed content changes.
  void reset();

private:
  QTimer Timer;
  QPointer<QToolButton> Current;
  QIcon Idle;
};

} // namespace neverd::gui

#endif // NEVERD_GUI_APP_COPYFEEDBACK_H
