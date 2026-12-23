//===- HoverFade.h - Reversible hover feedback ------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Vary the strength of an existing surface, never its geometry or input.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_HOVER_FADE_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_HOVER_FADE_H

#include "Theme.h"

#include <QAbstractAnimation>
#include <QAccessibilityHints>
#include <QEasingCurve>
#include <QGuiApplication>
#include <QStyleHints>
#include <QVariantAnimation>
#include <QWidget>

namespace neverd::gui {

class HoverFade {
public:
  explicit HoverFade(QWidget &owner) {
    fade_.setStartValue(0.0);
    fade_.setEndValue(1.0);
    fade_.setDuration(90);
    fade_.setEasingCurve(QEasingCurve::InOutSine);
    QObject::connect(&fade_, &QVariantAnimation::valueChanged, &owner,
                     qOverload<>(&QWidget::update));
  }

  qreal amount() const { return fade_.currentValue().toReal(); }

  void setActive(bool active, bool immediate = false) {
    const int target = active ? fade_.duration() : 0;
    if (immediate || Theme::instance().highContrast() ||
        QGuiApplication::styleHints()->accessibility()->motionPreference() ==
            Qt::MotionPreference::ReducedMotion) {
      fade_.stop();
      fade_.setCurrentTime(target);
      return;
    }
    // Reverse in place when the pointer crosses several adjacent targets.
    fade_.setDirection(active ? QAbstractAnimation::Forward
                              : QAbstractAnimation::Backward);
    if (fade_.state() == QAbstractAnimation::Stopped &&
        fade_.currentTime() != target)
      fade_.start();
  }

private:
  QVariantAnimation fade_;
};

} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_HOVER_FADE_H
