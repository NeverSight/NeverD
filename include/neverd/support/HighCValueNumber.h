//===- HighCValueNumber.h - Numbers held by HighC names --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// HighC skips the numbers a program name reserves. The worker must recognize
/// the same names before re-spelling a rendered page without the writer.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SUPPORT_HIGHCVALUENUMBER_H
#define NEVERD_SUPPORT_HIGHCVALUENUMBER_H

#include <charconv>
#include <optional>
#include <string_view>
#include <system_error>

namespace neverd {

/// Whether Text is a number as HighC writes one, without leading zeros.
inline bool isHighCNumber(std::string_view Text) {
  return !Text.empty() && (Text.size() == 1 || Text.front() != '0') &&
         Text.find_first_not_of("0123456789") == std::string_view::npos;
}

/// The number held by vN or tN, optionally followed by a version (_M).
inline std::optional<int> highCValueNumber(std::string_view Name) {
  if (!Name.starts_with('v') && !Name.starts_with('t'))
    return std::nullopt;
  Name.remove_prefix(1);
  const auto Split = Name.find('_');
  const auto Digits = Name.substr(0, Split);
  if (!isHighCNumber(Digits) || (Split != std::string_view::npos &&
                                 !isHighCNumber(Name.substr(Split + 1))))
    return std::nullopt;
  // No value of a function has a number an int does not hold.
  int Number = 0;
  if (std::from_chars(Digits.data(), Digits.data() + Digits.size(), Number)
          .ec != std::errc{})
    return std::nullopt;
  return Number;
}

} // namespace neverd

#endif // NEVERD_SUPPORT_HIGHCVALUENUMBER_H
