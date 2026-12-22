//===- ScreenRoom.h - Windows that leave room on a small screen -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Start a large window at a size its screen has room for.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_SCREENROOM_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_SCREENROOM_H

#include "../Config.h"

#include <QRect>
#include <QSize>
#include <algorithm>

namespace neverd::gui {

/// \p wanted, smaller where a screen whose usable area is \p available has
/// less room for it.  The window then leaves the margin around it (Config.h),
/// as a window as large as the screen put its title bar and buttons against
/// the screen's edges.  A size the user chose needs no margin: bound it with
/// QSize::boundedTo(\p available).
inline QSize fitToScreen(const QSize &wanted, const QSize &available) {
  return wanted.boundedTo(available -
                          ::neverd::limits::gui_config::kScreenRoomMargin);
}

/// Center a browser over its pane. Keep it inside the visible workspace
/// on each axis that fits; a small floating window need not shrink a useful
/// dialog to its own size. Use global logical coordinates throughout.
inline QPoint paneDialogPosition(QPoint center, QSize size, QRect window,
                                 QRect screen) {
  const QRect room = window.intersected(screen);
  const auto &horizontal = room.width() >= size.width() ? room : screen;
  const auto &vertical = room.height() >= size.height() ? room : screen;
  const auto origin = center - QRect(QPoint(), size).center();
  return {std::clamp(origin.x(), horizontal.left(),
                     std::max(horizontal.left(),
                              horizontal.right() + 1 - size.width())),
          std::clamp(
              origin.y(), vertical.top(),
              std::max(vertical.top(), vertical.bottom() + 1 - size.height()))};
}

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_SCREENROOM_H
