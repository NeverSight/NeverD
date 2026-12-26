//===- TerminalLine.h - Read-only terminal text ----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_TOOLS_HARNESS_TUI_TERMINALLINE_H
#define NEVERD_TOOLS_HARNESS_TUI_TERMINALLINE_H

#include <cstddef>
#include <ftxui/dom/elements.hpp>
#include <string_view>

namespace neverd::harness {

/// Keep stored evidence in source order, even in visual bidi mode.
ftxui::Element sourceLine(std::string_view value, std::size_t begin,
                          std::size_t end);

/// Display a line, optionally highlighting a range of its logical UTF-8 bytes.
ftxui::Element terminalLine(std::string_view value, std::size_t begin = 0,
                            std::size_t end = 0);

} // namespace neverd::harness

#endif // NEVERD_TOOLS_HARNESS_TUI_TERMINALLINE_H
