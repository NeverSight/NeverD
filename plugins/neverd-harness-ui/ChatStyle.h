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

#include <QGuiApplication>
#include <QIcon>
#include <QPalette>
#include <cmath>

namespace neverd::gui::pluginui {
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
    if (is("Menu"))
      return palette.color(QPalette::Window);
    if (is("Button"))
      return palette.color(QPalette::Button);
    if (is("ButtonHover") || is("ToolBarHover"))
      return palette.color(QPalette::Midlight);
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

private:
  const AppearanceContext *Appearance;
};

// A single, opaque surface: text underneath a floating launcher must not
// show through. Both endpoints come from the active workbench theme.
inline QColor mix(QColor base, QColor ink, float fraction) {
  return QColor::fromRgbF(std::lerp(base.redF(), ink.redF(), fraction),
                          std::lerp(base.greenF(), ink.greenF(), fraction),
                          std::lerp(base.blueF(), ink.blueF(), fraction));
}

/// Keep the mark's ink when a row becomes active or selected.
QIcon chatIcon(const QString &name, const QColor &ink);
} // namespace neverd::gui::pluginui

#endif // NEVERD_PLUGINS_HARNESS_UI_CHATSTYLE_H
