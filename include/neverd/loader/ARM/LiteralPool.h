//===- LiteralPool.h - Words AArch32 code keeps beside it -------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// AArch32 code loads the numbers it needs from pools among its instructions,
/// relative to the PC. BinaryImage::readImmutableARMLiteral reads a word there
/// that nothing changes.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ARM_LITERALPOOL_H
#define NEVERD_LOADER_ARM_LITERALPOOL_H

namespace neverd {

struct BinaryImage;

/// Index where relocations write in a linked ARM image
/// (BinaryImage::ARMRelocations), whose records are complete.
void indexARMRelocations(BinaryImage &Img);

} // namespace neverd

#endif // NEVERD_LOADER_ARM_LITERALPOOL_H
