//===- LiteralPool.h - Words AArch32 code keeps beside it -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// AArch32 code loads the numbers and addresses it needs from pools among its
/// instructions, relative to the PC. BinaryImage::readImmutableARMLiteral
/// reads a word there that nothing changes; the word a relocation makes an
/// address is read here.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARM_LITERALPOOL_H
#define NEVERD_LOADER_ARM_LITERALPOOL_H

#include "neverd/Common.h"

#include <cstdint>
#include <optional>

namespace neverd {

struct BinaryImage;
class ExecutableCodeOwnerIndex;

/// Index where relocations write in a linked ARM image
/// (BinaryImage::ARMRelocations), whose records are complete.
void indexARMRelocations(BinaryImage &Img);

/// Whether a relocation may write one of the \p Size bytes at \p Addr of
/// \p Img: one can begin before them and end in them.
bool mayBeRelocatedARM(const BinaryImage &Img, va_t Addr, uint16_t Size);

/// An address that a relocation put into a word of a literal pool.
struct ARMAddressLiteral {
  /// The word itself. Bit 0 is set in the address of a Thumb function.
  uint32_t Word = 0;
  /// The section or segment the address belongs to. It may be the end of it.
  va_t OwnerVA = InvalidVA;
  bool IsCode = false;
};

/// The address that the word at \p Place of \p Img holds, which no store can
/// change. Nothing where no relocation put one there, and where the file has
/// it name code and data. \p Owners is the index of the image's code, if there
/// is one.
std::optional<ARMAddressLiteral>
readARMAddressLiteral(const BinaryImage &Img, va_t Place,
                      const ExecutableCodeOwnerIndex *Owners = nullptr);

} // namespace neverd

#endif // NEVERD_LOADER_ARM_LITERALPOOL_H
