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

#include "Icons.h"
#include "Theme.h"

#include <QEvent>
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
  bool event(QEvent *event) override {
    if (event->type() == QEvent::DevicePixelRatioChange)
      refresh();
    return QLabel::event(event);
  }

  void refresh() {
    const int Side = style()->pixelMetric(QStyle::PM_SmallIconSize);
    setPixmap(Glyph.pixmap(QSize(Side, Side), devicePixelRatioF()));
  }

  QIcon Glyph;
};

/// The in-window mark is artwork, not a tinted command or an OS app icon.
/// Quick start and About size it independently of the small-icon metric.
class BrandLabel final : public QLabel {
public:
  BrandLabel(int side, QWidget *parent) : QLabel(parent) {
    setFixedSize(side, side);
    connect(&Theme::instance(), &Theme::changed, this, &BrandLabel::refresh);
    refresh();
  }

private:
  bool event(QEvent *event) override {
    if (event->type() == QEvent::DevicePixelRatioChange)
      refresh();
    return QLabel::event(event);
  }

  void refresh() {
    const QString path = Theme::instance().dark()
                             ? QStringLiteral(":/neverd/icons/app.svg")
                             : QStringLiteral(":/neverd/brand/logo-light.svg");
    setPixmap(renderArtwork(path, width(), devicePixelRatioF()));
  }
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_ICONLABEL_H
