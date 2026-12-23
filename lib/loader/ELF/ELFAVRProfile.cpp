//===- ELFAVRProfile.cpp - AVR ELF profile admission ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The AVR core an ELF file's flags name, and the files NeverD reads: linked
/// little-endian 32-bit executables for the classic and enhanced cores.
///
//===----------------------------------------------------------------------===//

#include "ELFIntegerProfile.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"

namespace neverd::elf_loader {

llvm::Expected<avr::Profile>
readAVRProfile(const llvm::object::ObjectFile &Object) {
  using namespace llvm::ELF;
  const auto *ELF = llvm::dyn_cast<llvm::object::ELF32LEObjectFile>(&Object);
  if (!ELF)
    return llvm::createStringError("elf: AVR files are 32-bit little-endian");
  const auto &Header = ELF->getELFFile().getHeader();
  if (Header.e_type == ET_REL)
    return llvm::createStringError(
        "elf: an AVR object file is read once linked: NeverD does not apply "
        "its relocations");
  if (Header.e_type != ET_EXEC)
    return llvm::createStringError("elf: unsupported AVR ELF image type");
  if (Header.e_ident[EI_OSABI] != ELFOSABI_NONE)
    return llvm::createStringError("elf: unsupported AVR platform ABI");
  if (Header.e_flags & ~uint32_t(EF_AVR_ARCH_MASK | EF_AVR_LINKRELAX_PREPARED))
    return llvm::createStringError("elf: unsupported AVR ELF flags");
  const uint8_t Core = Header.e_flags & EF_AVR_ARCH_MASK;
  if (const std::optional<avr::Profile> Profile = avr::profileOf(Core))
    return *Profile;
  return llvm::createStringError(
      llvm::Twine("elf: NeverD reads the AVR cores avr2 to avr6; this file is "
                  "for ") +
      avr::coreName(Core));
}

} // namespace neverd::elf_loader
