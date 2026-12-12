//===- MedLLVMARMCodePointer.h - AArch32 code constants --------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Match the mode bit of a serialized AArch32 code pointer against the
/// loader's independent instruction mode at its destination.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_LLVM_ARM_MEDLLVMARMCODEPOINTER_H
#define NEVERD_LIB_BACKEND_LLVM_ARM_MEDLLVMARMCODEPOINTER_H

#include "neverd/loader/BinaryImageModel.h"

namespace neverd {

/// An even code occurrence can already be an instruction address. Only a
/// tagged code occurrence requires a Thumb destination. This conversion
/// does not apply to data or to architectural PC arithmetic.
inline std::optional<va_t> armCodeConstant(const BinaryImage &Image, va_t Raw) {
  if (!(Raw & 1))
    return Raw;
  const va_t Entry = normalizeCodeAddress(Raw, Image.Arch, Image.Mode);
  if (Entry == Raw || Image.instructionModeAt(Entry) != InstructionMode::Thumb)
    return std::nullopt;
  return Entry;
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_LLVM_ARM_MEDLLVMARMCODEPOINTER_H
