//===- ELFMIPSStaticGOT.h - Linked static MIPS GOT -----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Identify the primary address table shared by pointer discovery and
/// immutable reads in static MIPS executables.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_LIB_LOADER_ELF_ELFMIPSSTATICGOT_H
#define NEVERD_LIB_LOADER_ELF_ELFMIPSSTATICGOT_H

#include "neverd/Common.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/ELF/ELFProgramMetadata.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"

#include <cstdint>

namespace neverd::elf_loader::detail {

struct StaticMIPSGOT {
  const Section *Table = nullptr;
  const uint8_t *Bytes = nullptr;
};

// Static GNU GOTs omit DT_MIPS_LOCAL_GOTNO. The primary table starts with
// two reserved cells. A table with TLS can also contain integer offsets.
inline StaticMIPSGOT staticMIPSGOT(const BinaryImage &Image) {
  if (!Image.ELFMetadata || Image.ELFMetadata->Type != llvm::ELF::ET_EXEC ||
      llvm::any_of(Image.ELFMetadata->ProgramHeaders, [](const auto &Header) {
        return Header.Type == llvm::ELF::PT_DYNAMIC ||
               Header.Type == llvm::ELF::PT_TLS;
      }))
    return {};
  const unsigned Width = Image.getPointerSize();
  const Section *Got = Image.getSectionByName(section_names::elf::Got);
  if ((Width != 4 && Width != 8) || !Got ||
      Got->Type != llvm::ELF::SHT_PROGBITS || !Got->isReadable() ||
      Got->isExecutable() || Got->Size < 2 * Width || Got->Size % Width ||
      Got->FileSz != Got->Size)
    return {};
  const uint8_t *Bytes = Image.readVA(Got->VA, Got->Size);
  const bool Little = archLittleEndian(Image.Arch);
  if (!Bytes || readPtr(Bytes, Width == 8, Little) ||
      readPtr(Bytes + Width, Width == 8, Little) !=
          (uint64_t{1} << (Width * kBitsPerByte - 1)))
    return {};
  return {Got, Bytes};
}

} // namespace neverd::elf_loader::detail

#endif // NEVERD_LIB_LOADER_ELF_ELFMIPSSTATICGOT_H
