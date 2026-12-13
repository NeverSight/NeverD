//===- ThemePalette.h - Read-only workbench palette lookup -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve a proposed theme without applying it to the application or writing
/// the user's preferences.
//===----------------------------------------------------------------------===//
#ifndef NEVERD_TOOLS_NEVERD_GUI_APP_THEME_PALETTE_H
#define NEVERD_TOOLS_NEVERD_GUI_APP_THEME_PALETTE_H

#include "Theme.h"

namespace neverd::gui {
Theme::Mode resolveTheme(Theme::Choice choice, Theme::Mode shown);
QColor viewColor(Theme::Mode mode, ColorRole role);
} // namespace neverd::gui

#endif // NEVERD_TOOLS_NEVERD_GUI_APP_THEME_PALETTE_H
