//===- WindowFrameEdges.h - Caption and resize hit testing ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The Widgets workbench and Quick Harness draw the same window controls.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_WINDOWFRAMEEDGES_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_WINDOWFRAMEEDGES_H

#include "../Config.h"

#include <QRect>

namespace neverd::gui {
inline Qt::Edges windowFrameEdgesAt(QPoint at, QSize size, QMargins shadow) {
  const QRect window(QPoint(), size);
  const QRect visible = window.marginsRemoved(shadow);
  namespace metrics = ::neverd::limits::gui_config;
  // A fully painted button must never start a resize. Keep the wider
  // edge below the caption, and measure from the frame, not its shadow.
  constexpr int titleInset =
      (metrics::kTitleBarHeight - metrics::kIconButtonFaceSize) / 2;
  const int inset = at.y() < visible.top() + metrics::kTitleBarHeight
                        ? titleInset
                        : metrics::kWindowFrameResizeInset;
  const QRect inner = visible.adjusted(inset, inset, -inset, -inset);
  if (!window.contains(at) || inner.contains(at))
    return {};
  Qt::Edges edges;
  if (at.x() < inner.left())
    edges |= Qt::LeftEdge;
  else if (at.x() > inner.right())
    edges |= Qt::RightEdge;
  if (at.y() < inner.top())
    edges |= Qt::TopEdge;
  else if (at.y() > inner.bottom())
    edges |= Qt::BottomEdge;
  if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
    if (at.y() < visible.top() + metrics::kWindowFrameCornerReach)
      edges |= Qt::TopEdge;
    else if (at.y() > visible.bottom() - metrics::kWindowFrameCornerReach)
      edges |= Qt::BottomEdge;
  }
  if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
    if (at.x() < visible.left() + metrics::kWindowFrameCornerReach)
      edges |= Qt::LeftEdge;
    else if (at.x() > visible.right() - metrics::kWindowFrameCornerReach)
      edges |= Qt::RightEdge;
  }
  return edges;
}
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_WINDOWFRAMEEDGES_H
