//===- WrappingDialog.cpp - Dialogs with wrapping rows -------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Measure a dialog after its layout has seen the new width or content.
//===----------------------------------------------------------------------===//

#include "WrappingDialog.h"

#include <QEvent>
#include <QLayout>
#include <algorithm>

namespace neverd::gui {

bool WrappingDialog::event(QEvent *event) {
  // Do not access the dialog after other events, notably DeferredDelete.
  if (event->type() != QEvent::Show && event->type() != QEvent::Resize &&
      event->type() != QEvent::LayoutRequest)
    return QDialog::event(event);

  const bool handled = QDialog::event(event);
  if (isVisible() && layout()) {
    // The ordinary minimum accounts for a single row. Include the frame
    // and the lines actually needed at this width. Recompute from the
    // layout, not the previous floor, so widening releases the extra room.
    const int needed = std::max(layout()->totalMinimumSize().height(),
                                layout()->totalMinimumHeightForWidth(width()));
    if (minimumHeight() != needed)
      setMinimumHeight(needed);
  }
  return handled;
}

} // namespace neverd::gui
