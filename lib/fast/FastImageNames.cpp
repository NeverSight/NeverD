//===- FastImageNames.cpp - Fast image names ------------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Names and immutable image metadata shared by the fast route.
///
//===----------------------------------------------------------------------===//

#include "FastImageNames.h"

#include "neverd/loader/BinaryImage.h"

namespace neverd::fast {

const std::string *ImageNames::pointedFunction(const BinaryImage &Image,
                                               va_t Pointer) const {
  if (Image.Arch != Arch::ARM)
    return functionAt(Pointer);
  const va_t Entry = Pointer & ~va_t(1);
  const std::string *Name = functionAt(Entry);
  return Name && (Image.instructionModeAt(Entry) == InstructionMode::Thumb) ==
                     (Pointer != Entry)
             ? Name
             : nullptr;
}

} // namespace neverd::fast
