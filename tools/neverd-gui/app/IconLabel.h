//===- IconLabel.h - Small live dialog glyphs ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Keep a dialog label in sync with the active icon palette.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_ICONLABEL_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_ICONLABEL_H

#include "Theme.h"

#include <QIcon>
#include <QLabel>
#include <QStyle>

namespace neverd::gui {

/// QLabel stores a snapshot. Retain the icon so an open window can ask
/// its engine for the new theme's color without rebuilding the dialog.
class IconLabel final : public QLabel {
public:
  IconLabel(const QIcon &Icon, QWidget *Parent) : QLabel(Parent), Glyph(Icon) {
    connect(&Theme::instance(), &Theme::changed, this, &IconLabel::refresh);
    refresh();
  }

  void setIcon(const QIcon &Icon) {
    Glyph = Icon;
    refresh();
  }

private:
  void refresh() {
    const int Side = style()->pixelMetric(QStyle::PM_SmallIconSize);
    setPixmap(Glyph.pixmap(Side, Side));
  }

  QIcon Glyph;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_ICONLABEL_H
