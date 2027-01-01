//===- CFloatConstant.h - C constants of floating numbers ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Spells the number whose bits a constant holds, for both C views.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_C_CFLOATCONSTANT_H
#define NEVERD_LIB_BACKEND_C_CFLOATCONSTANT_H

#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/APInt.h"

#include <charconv>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>

namespace neverd {

/// The C constant for the float or double, by its \p Bytes, whose bits \p Bits
/// are. C has none for an infinity or a NaN.
inline std::optional<std::string> cFloatConstant(uint64_t Bits,
                                                 unsigned Bytes) {
  const bool Single = Bytes == sizeof(float);
  if (!Single && Bytes != sizeof(double))
    return std::nullopt;
  const llvm::APFloat Number(Single ? llvm::APFloat::IEEEsingle()
                                    : llvm::APFloat::IEEEdouble(),
                             llvm::APInt(Bytes * 8, Bits));
  if (!Number.isFinite())
    return std::nullopt;
  // The shortest decimal that reads back as the same bits: exact, the way
  // the source spelled it, and in no locale's notation.
  char Buffer[64];
  const std::to_chars_result Written =
      Single
          ? std::to_chars(Buffer, std::end(Buffer), Number.convertToFloat())
          : std::to_chars(Buffer, std::end(Buffer), Number.convertToDouble());
  std::string Text(Buffer, Written.ptr);
  // `1` alone would be an integer constant.
  if (Text.find_first_of(".e") == std::string::npos)
    Text += ".0";
  return Text + (Single ? "f" : "");
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_C_CFLOATCONSTANT_H
