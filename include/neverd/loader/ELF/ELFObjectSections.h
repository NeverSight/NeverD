//===- ELFObjectSections.h - Where an object's sections lie -----*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The addresses the sections of a relocatable ELF object have in its image.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LOADER_ELF_ELFOBJECTSECTIONS_H
#define NEVERD_LOADER_ELF_ELFOBJECTSECTIONS_H

#include "neverd/Common.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace neverd {

// Linux rewrites section addresses before laying out an ET_REL module.
// In particular GCC can leave a nonzero address on a link-ordered
// __patchable_function_entries section that overlaps .text. Keep the
// loader's symbol and relocation coordinates disjoint for these objects.
template <typename ELFT>
bool hasLinuxModuleLayout(uint16_t Machine,
                          llvm::ArrayRef<typename ELFT::Shdr> Sections,
                          llvm::StringRef ShStrTab) {
  if (Machine != llvm::ELF::EM_AARCH64 && Machine != llvm::ELF::EM_X86_64 &&
      Machine != llvm::ELF::EM_386)
    return false;
  bool Descriptor = false, Info = false;
  for (const auto &S : Sections) {
    if (S.sh_type != llvm::ELF::SHT_PROGBITS || !S.sh_size)
      continue;
    if (S.sh_name >= ShStrTab.size())
      continue;
    const auto Name = ShStrTab.substr(S.sh_name).split('\0').first;
    if (Name == ".gnu.linkonce.this_module" &&
        (S.sh_flags & llvm::ELF::SHF_WRITE))
      Descriptor = true;
    if (Name == ".modinfo")
      Info = true;
    if (Descriptor && Info)
      return true;
  }
  return false;
}

/// The address each section of a relocatable object has in its image, by the
/// index of its header in \p Sections.  The file leaves every address at zero,
/// and a position in the file is none: the allocated sections lie one after
/// another, in the order of their headers.  One the file does place stays
/// there, except for Linux modules. Both loader and DWARF readers use this
/// placement.
template <typename ELFT>
llvm::Expected<std::vector<va_t>>
elfObjectSectionAddresses(llvm::ArrayRef<typename ELFT::Shdr> Sections,
                          uint16_t Machine, llvm::StringRef SectionNames) {
  const bool LinuxModule =
      hasLinuxModuleLayout<ELFT>(Machine, Sections, SectionNames);
  std::vector<va_t> Addresses(Sections.size(), 0);
  va_t Next = 0;
  for (size_t I = 0; I < Sections.size(); ++I) {
    const typename ELFT::Shdr &Section = Sections[I];
    if (!(Section.sh_flags & llvm::ELF::SHF_ALLOC) || Section.sh_size == 0)
      continue;
    const uint64_t Size = Section.sh_size;
    if (Section.sh_addr != 0 && !LinuxModule) {
      Addresses[I] = Section.sh_addr;
      if (Size > InvalidVA - Addresses[I])
        return llvm::createStringError("elf: section address range overflows");
      Next = std::max<va_t>(Next, Addresses[I] + Size);
      continue;
    }
    const uint64_t Alignment = Section.sh_addralign ? Section.sh_addralign : 1;
    if ((Alignment & (Alignment - 1)) != 0 ||
        Next > InvalidVA - (Alignment - 1))
      return llvm::createStringError("elf: invalid section alignment");
    Next = (Next + Alignment - 1) & ~(Alignment - 1);
    if (Size > InvalidVA - Next)
      return llvm::createStringError(
          "elf: synthesized section range overflows");
    Addresses[I] = Next;
    Next += Size;
  }
  return Addresses;
}

} // namespace neverd

#endif // NEVERD_LOADER_ELF_ELFOBJECTSECTIONS_H
