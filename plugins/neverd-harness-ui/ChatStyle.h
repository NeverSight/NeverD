//===- ChatStyle.h - Workbench conversation colors -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Host-owned colors for the launcher, transcript, composer and pickers.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_PLUGINS_HARNESS_UI_CHATSTYLE_H
#define NEVERD_PLUGINS_HARNESS_UI_CHATSTYLE_H

#include "GuiPluginUi.h"

#include <QAccessibilityHints>
#include <QGuiApplication>
#include <QIcon>
#include <QPalette>
#include <QStyleHints>
#include <QVariantMap>
#include <cmath>

namespace neverd::gui::pluginui {
// A single, opaque surface: text underneath a floating launcher must not
// show through. Both endpoints come from the active workbench theme.
inline QColor mix(QColor base, QColor ink, float fraction) {
  return QColor::fromRgbF(std::lerp(base.redF(), ink.redF(), fraction),
                          std::lerp(base.greenF(), ink.greenF(), fraction),
                          std::lerp(base.blueF(), ink.blueF(), fraction));
}

// The workbench's color roles: the host's theme when it offers one, else the
// application palette's nearest roles, which the workbench also sets.
class Colors {
public:
  explicit Colors(const AppearanceContext *appearance = nullptr)
      : Appearance(appearance) {}
  QColor operator()(const char *role) const {
    if (Appearance)
      if (const auto color = Appearance->themeColor(QLatin1String(role));
          color.isValid())
        return color;
    const auto palette = QGuiApplication::palette();
    const QLatin1StringView name(role);
    const auto is = [&name](const char *other) {
      return name == QLatin1StringView(other);
    };
    if (is("IconNavigation") || is("Link"))
      return palette.color(QPalette::Link);
    if (is("Menu") || is("Window"))
      return palette.color(QPalette::Window);
    if (is("AlternateBase"))
      return palette.color(QPalette::AlternateBase);
    if (is("Button"))
      return palette.color(QPalette::Button);
    if (is("ButtonHover") || is("ToolBarHover") || is("WindowCloseHover"))
      return palette.color(QPalette::Midlight);
    if (is("WindowClosePressed"))
      return palette.color(QPalette::Mid);
    if (is("ButtonText"))
      return palette.color(QPalette::ButtonText);
    if (is("SecondaryText"))
      return palette.color(QPalette::PlaceholderText);
    if (is("ButtonPrimary") || is("ButtonPrimaryBorder") || is("Accent") ||
        is("Focus"))
      return palette.color(QPalette::Accent);
    if (is("ButtonPrimaryHover"))
      return palette.color(QPalette::Accent).lighter(115);
    if (is("ButtonPrimaryText"))
      return palette.color(QPalette::HighlightedText);
    if (is("Border") || is("FloatingWindowBorder") || is("InputBorder"))
      return palette.color(QPalette::Mid);
    if (is("Base") || is("Input") || is("ChatInput"))
      return palette.color(QPalette::Base);
    if (is("ToolBarHoverBorder") || is("ButtonHoverBorder"))
      return Qt::transparent;
    if (is("ToolButtonChecked"))
      return palette.color(QPalette::Midlight);
    if (is("ToolButtonCheckedText"))
      return palette.color(QPalette::ButtonText);
    return palette.color(QPalette::Text);
  }

  bool highContrast() const { return (*this)("ButtonHoverBorder").alpha() > 0; }

  bool animate() const {
    return !highContrast() &&
           QGuiApplication::styleHints()->accessibility()->motionPreference() !=
               Qt::MotionPreference::ReducedMotion;
  }

  // This card belongs to the workbench. On graphite use the same surface
  // as its panels, not the darker standalone chat canvas.
  bool dark() const {
    return (*this)("Text").lightness() > (*this)("Base").lightness();
  }
  QColor paper() const {
    return (*this)(dark() && !highContrast() ? "Window" : "Base");
  }
  QColor layer(float amount) const {
    return mix(paper(), (*this)("TabActiveText"), amount);
  }
  QColor foreground() const {
    const auto text = (*this)("Text");
    return dark() && !highContrast()
               ? mix(text, (*this)("TabActiveText"), 0.28f)
               : text;
  }
  // Keep the same quiet syntax ink in answers and their saved evidence.
  QVariantMap readingPalette() const {
    const bool hc = highContrast();
    const bool dim = dark() && !hc;
    const auto ink = (*this)("CodeDefault");
    const auto text = foreground();
    const auto token = [&](const char *name) {
      return mix((*this)(name), text, hc ? 0.34f : dim ? 0.13f : 0.17f);
    };
    const auto constant = token("CodeConstant");
    return {
        {"inlineCode", hc ? constant : mix(constant, ink, dim ? 0.36f : 0.45f)},
        {"keyword", token("CodeKeyword")},
        {"control", token("CodeControl")},
        {"type", token("CodeType")},
        {"function", token("CodeFunction")},
        {"variable", token("CodeVariable")},
        {"constant", constant},
        {"number", token("CodeNumber")},
        {"string", token("CodeString")},
        {"comment", token("CodeComment")},
        {"added", token("DiffAdded")},
        {"removed", token("DiffRemoved")}};
  }
  QColor secondary() const {
    return highContrast() ? (*this)("SecondaryText")
                          : layer(dark() ? 0.64f : 0.76f);
  }

private:
  const AppearanceContext *Appearance;
};

/// Keep the mark's ink when a row becomes active or selected.
QIcon chatIcon(const QString &name, const QColor &ink);
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATSTYLE_H
