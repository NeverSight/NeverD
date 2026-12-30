//===- RelocatedCodePointer.h - Callable entries in storage ----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Resolve code-pointer storage to callable entries, checking ISA tags
/// against the loader's instruction mode at the destination.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_BACKEND_RELOCATEDCODEPOINTER_H
#define NEVERD_LIB_BACKEND_RELOCATEDCODEPOINTER_H

#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/PPC64FunctionDescriptor.h"

#include <optional>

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

/// Map the word in a proven code-pointer slot to the entry whose native
/// function pointer represents that word. The target ABI supplies the ISA
/// tag or descriptor when linking &function. An odd address on an untagged
/// architecture is an address in its own right.
inline std::optional<va_t> relocatedCodePointerEntry(const BinaryImage &Image,
                                                     va_t Raw) {
  if (Image.Arch == Arch::ARM)
    return armCodeConstant(Image, Raw);
  if (hasCompressedMIPSCode(Image.Mode))
    return mips::serializedCodeTarget(Image, Raw);
  return nativePPC64DescriptorEntry(Image, Raw).value_or(Raw);
}

inline const char *codePointerTagConflict(const BinaryImage &Image) {
  return Image.Arch == Arch::ARM
             ? "ARM code pointer tag conflicts with its destination mode"
             : "MIPS code pointer tag conflicts with its destination mode";
}

} // namespace neverd

#endif // NEVERD_LIB_BACKEND_RELOCATEDCODEPOINTER_H
