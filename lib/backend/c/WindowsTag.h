//===- WindowsTag.h - Windows driver tag literals ------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Display documented WDK tags without changing call recovery or the ABI.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_BACKEND_C_WINDOWSTAG_H
#define NEVERD_BACKEND_C_WINDOWSTAG_H

#include <cstdint>
#include <string>

namespace neverd::c_detail {

/// MSVC-compatible multicharacter literals spell the high byte first,
/// not in the byte order of a little-endian pool dump. Keep spaces.
inline std::string windowsTagLiteral(uint64_t Bits) {
  if (!Bits || Bits > UINT32_MAX)
    return {};
  std::string Text = "'";
  for (int Shift = 24; Shift >= 0; Shift -= 8) {
    const uint8_t C = Bits >> Shift;
    if (!C && Text.size() == 1)
      continue;
    if (C < 0x20 || C > 0x7e)
      return {};
    if (C == '\'' || C == '\\' || C == '?')
      Text += '\\';
    Text += static_cast<char>(C);
  }
  return Text + "'";
}

/// GCC enables -Wmultichar by default. Limit the exception to the code
/// using the WDK spelling; never change a caller's diagnostic settings.
inline constexpr char WindowsTagBegin[] =
    R"(#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmultichar"
#if defined(__clang__)
#pragma clang diagnostic ignored "-Wfour-char-constants"
#endif
#endif
)";
inline constexpr char WindowsTagEnd[] = R"(
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif
)";

} // namespace neverd::c_detail

#endif // NEVERD_BACKEND_C_WINDOWSTAG_H
