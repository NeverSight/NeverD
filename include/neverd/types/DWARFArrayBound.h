//===- DWARFArrayBound.h - Bounds of a DWARF array --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// The bounds of an array's dimension as DWARF states them, for debug types
/// and local types.

#ifndef NEVERD_TYPES_DWARFARRAYBOUND_H
#define NEVERD_TYPES_DWARFARRAYBOUND_H

#include "llvm/BinaryFormat/Dwarf.h"
#include "llvm/DebugInfo/DWARF/DWARFDie.h"
#include "llvm/DebugInfo/DWARF/DWARFFormValue.h"
#include "llvm/DebugInfo/DWARF/DWARFUnit.h"
#include "llvm/Support/MathExtras.h"

#include <cstdint>
#include <optional>

namespace neverd::types {

/// The number that \p Bound, a bound or the count of \p Dimension, states;
/// none where an expression or a variable gives it.
///
/// Only DW_FORM_sdata says that its number has a sign. The other forms leave
/// out leading zeros: GCC writes the last index of `char Name[256]` as the
/// byte 0xff. An index is as wide as an address, though, and no object takes
/// half of what addresses reach: a number that has the top bit of that width
/// is below zero, as the last index of a zero-length array is.
inline std::optional<int64_t>
dwarfArrayBound(const llvm::DWARFDie &Dimension,
                const llvm::DWARFFormValue &Bound) {
  if (Bound.getForm() == llvm::dwarf::DW_FORM_sdata)
    return Bound.getAsSignedConstant();
  const std::optional<uint64_t> Number = Bound.getAsUnsignedConstant();
  if (!Number)
    return std::nullopt;
  const unsigned Bits = Dimension.getDwarfUnit()->getAddressByteSize() * 8;
  return Bits && Bits < 64 && llvm::isUIntN(Bits, *Number)
             ? llvm::SignExtend64(*Number, Bits)
             : static_cast<int64_t>(*Number);
}

/// The first index of \p Dimension: the one it states, else the one its
/// language begins an array at, as Ada and Fortran do at one; none where an
/// expression or a variable gives it.
inline std::optional<int64_t>
dwarfArrayLowerBound(const llvm::DWARFDie &Dimension) {
  if (const auto Stated = Dimension.find(llvm::dwarf::DW_AT_lower_bound))
    return dwarfArrayBound(Dimension, *Stated);
  const std::optional<uint64_t> Language = Dimension.getLanguage();
  if (!Language || *Language > llvm::dwarf::DW_LANG_hi_user)
    return 0;
  return llvm::dwarf::LanguageLowerBound(
             static_cast<llvm::dwarf::SourceLanguage>(*Language))
      .value_or(0);
}

} // namespace neverd::types

#endif // NEVERD_TYPES_DWARFARRAYBOUND_H
