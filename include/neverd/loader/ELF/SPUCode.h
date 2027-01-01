//===- SPUCode.h - SPU local-store transfers -------------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Validate the destination of a resolved SPU indirect branch.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_SPUCODE_H
#define NEVERD_LOADER_ELF_SPUCODE_H

#include "neverd/decode/SPU/Instruction.h"
#include "neverd/loader/BinaryImageModel.h"

namespace neverd::spu {

/// A masked local-store offset may be an ordinary integer. Only follow a
/// whole word of code supplied by the image. Zero fill would decode as STOP.
inline bool mappedInstruction(const BinaryImage &Image, va_t At) {
  return Image.Arch == Arch::SPU && Image.isELF() && !Image.IsRelocatable &&
         validPC(At) && Image.isCodeRange(At, kInstructionBytes) &&
         Image.vaToFileOffset(At + kInstructionBytes - 1) != InvalidVA &&
         Image.readVA(At, kInstructionBytes);
}

} // namespace neverd::spu

#endif // NEVERD_LOADER_ELF_SPUCODE_H
