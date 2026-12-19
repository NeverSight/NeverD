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

#include <QSize>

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

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_SCREENROOM_H
