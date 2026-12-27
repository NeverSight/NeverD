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
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Error.h"

#include <algorithm>
#include <cstdint>
#include <vector>

namespace neverd {

/// The address each section of a relocatable object has in its image, by the
/// index of its header in \p Sections.  The file leaves every address at zero,
/// and a position in the file is none: the allocated sections lie one after
/// another, in the order of their headers.  One the file does place stays
/// there.
template <typename ELFT>
llvm::Expected<std::vector<va_t>>
elfObjectSectionAddresses(llvm::ArrayRef<typename ELFT::Shdr> Sections) {
  std::vector<va_t> Addresses(Sections.size(), 0);
  va_t Next = 0;
  for (size_t I = 0; I < Sections.size(); ++I) {
    const typename ELFT::Shdr &Section = Sections[I];
    if (!(Section.sh_flags & llvm::ELF::SHF_ALLOC) || Section.sh_size == 0)
      continue;
    const uint64_t Size = Section.sh_size;
    if (Section.sh_addr != 0) {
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
