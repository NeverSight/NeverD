//===- WindowsProcedure.h - Windows ARM64 procedure evidence ---*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Instruction pages and complete procedure bodies used to check the
/// Windows ARM64 runtime protocols before projecting their source effects.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_IR_LOW_AARCH64_WINDOWSPROCEDURE_H
#define NEVERD_LIB_IR_LOW_AARCH64_WINDOWSPROCEDURE_H

#include "neverd/loader/BinaryImage.h"
#include "neverd/support/BinaryEncoding.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace neverd::windows_arm64 {

inline constexpr size_t InsnBytes = 4;

/// The page an `adrp` at \p At names and the register it writes, or nullopt.
inline std::optional<std::pair<va_t, uint32_t>> adrpPage(uint32_t Word,
                                                         va_t At) {
  if ((Word & 0x9f000000u) != 0x90000000u)
    return std::nullopt;
  int64_t Page = static_cast<int64_t>((((Word >> 5) & 0x7ffff) << 2) |
                                      ((Word >> 29) & 0x3))
                 << 12;
  if (Page & (int64_t(1) << 32))
    Page |= ~((int64_t(1) << 33) - 1);
  return std::pair{(At & ~va_t(0xfff)) + static_cast<va_t>(Page), Word & 0x1f};
}

/// The words at \p Address, when they are code.
inline std::optional<std::vector<uint32_t>>
codeWords(const BinaryImage &Image, va_t Address, size_t Count) {
  if (Address % InsnBytes || !Image.isCodeRange(Address, Count * InsnBytes))
    return std::nullopt;
  const uint8_t *Bytes = Image.readVA(Address, Count * InsnBytes);
  if (!Bytes)
    return std::nullopt;
  std::vector<uint32_t> Words(Count);
  for (size_t I = 0; I < Count; ++I)
    Words[I] = readLE<uint32_t>(Bytes + I * InsnBytes);
  return Words;
}

/// Accept only a complete procedure with a single executable owner.
inline std::optional<std::vector<uint32_t>> procedure(const BinaryImage &Image,
                                                      va_t At, size_t Count) {
  const auto *EH = Image.ExceptionMetadata.findFunctionEntry(At);
  if (!EH || EH->CodeRange.Begin != At ||
      EH->CodeRange.size() != Count * InsnBytes ||
      EH->Kind != RuntimeFunctionKind::Primary || !EH->FragmentRanges.empty() ||
      !Image.hasExecutableCodeOwnerRange(At, Count * InsnBytes))
    return std::nullopt;
  return codeWords(Image, At, Count);
}

} // namespace neverd::windows_arm64

#endif
