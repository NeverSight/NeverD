//===- TerminalPalette.h - Terminal reading colors -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Share the reading palette between conversation and source views.

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALPALETTE_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALPALETTE_H

#include <ftxui/screen/color.hpp>
#include <ftxui/screen/terminal.hpp>

namespace neverd::harness::terminal::palette {
using ftxui::Color;

// Follow the graphite reading palette in Harness GUI's Theme.qml. Keep
// separate gray steps when FTXUI rounds them to the xterm 256-color ramp.
inline const auto Background = Color::RGB(24, 24, 24);
inline const auto Question = Color::RGB(41, 41, 41);
inline const auto Panel = Color::RGB(48, 48, 48);
inline const auto Selection = Color::RGB(58, 58, 58);
inline const auto Rule = Color::RGB(68, 68, 68);
inline const auto Muted = Color::RGB(171, 171, 171);
inline const auto Ink = Color::RGB(233, 233, 233);
inline const auto Accent = Color::RGB(222, 186, 137);
inline const auto Ready = Color::RGB(154, 197, 156);

// The nearest ANSI colors turn amber keywords red and lose the distinction
// between the two speakers. Use the same warm highlight on 16-color consoles.
inline Color warm(Color preferred) {
  if (ftxui::Terminal::ColorSupport() == ftxui::Terminal::Color::Palette16)
    return Color::YellowLight;
  return preferred;
}

inline const auto Gold = warm(Color::RGB(236, 182, 85));
} // namespace neverd::harness::terminal::palette

#endif
