//===- Win64WideFormat.h - Immutable wide format operands ------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Read the same fixed UTF-16 literal for ABI recovery and stack borrows.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_MED_ABI_WIN64WIDEFORMAT_H
#define NEVERD_IR_MED_ABI_WIN64WIDEFORMAT_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/ReadOnlyBytes.h"
#include "neverd/loader/StringLiteralSymbols.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/Endian.h"

#include <cstdint>
#include <optional>

namespace neverd {

// A wide format must be read as whole code units. Looking for a zero byte
// instead of a terminator would stop in the first ASCII character.
inline std::optional<llvm::SmallVector<uint16_t, 32>>
win64WideFormat(const BinaryImage &Image, va_t Address,
                const RelocationProvenanceIndex *Relocations = nullptr) {
  if (!Address || Address % 2)
    return std::nullopt;
  const bool InCode = Image.isCodeAddress(Address);
  if (InCode && !paddedWideLiteralAt(Image, Address, Relocations))
    return std::nullopt;

  llvm::SmallVector<uint16_t, 32> Units;
  for (uint32_t I = 0; I <= limits::loader::kObjCFormattedCallsMaxUnits; ++I) {
    const uint32_t Size = 2 * (I + 1);
    if (Address > InvalidVA - Size)
      return std::nullopt;
    const auto *Word = Image.readVA(Address + 2 * I, 2);
    if (!Word)
      return std::nullopt;
    const uint16_t Unit = llvm::support::endian::read16le(Word);
    if (Unit) {
      Units.push_back(Unit);
      continue;
    }
    if (Units.empty() || Image.hasBytePatchIn(Address, Size) ||
        !(InCode ? readImmutableCodeBytes(Image, Address, Size)
                 : readImmutableImageBytes(Image, Address, Size)))
      return std::nullopt;
    return Units;
  }
  return std::nullopt;
}

} // namespace neverd

#endif // NEVERD_IR_MED_ABI_WIN64WIDEFORMAT_H
