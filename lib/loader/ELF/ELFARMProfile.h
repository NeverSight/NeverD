//===- ELFARMProfile.h - AArch32 ELF processor profile ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The instruction state an AArch32 ELF image's processor can execute, as
/// its build attributes name the processor.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_ELF_ELFARMPROFILE_H
#define NEVERD_LIB_LOADER_ELF_ELFARMPROFILE_H

#include "neverd/Common.h"

#include <optional>

namespace llvm::object {
class ObjectFile;
}

namespace neverd::elf_loader {

/// Thumb when the image's build attributes name an M-profile processor,
/// which has no ARM instruction state, so every instruction of the image is
/// Thumb; none when the attributes allow both states, are absent, or do not
/// parse.
std::optional<InstructionMode>
readARMRequiredMode(const llvm::object::ObjectFile &Object);

} // namespace neverd::elf_loader

#endif // NEVERD_LIB_LOADER_ELF_ELFARMPROFILE_H
