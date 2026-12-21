//===- ELFGNUProperty.cpp - An ELF image's GNU properties -----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ELF/ELFGNUProperty.h"

#include "neverd/loader/ELF/ELFImageMetadata.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Support/Endian.h"
#include "llvm/Support/MathExtras.h"

#include <cstring>

using namespace neverd;

uint32_t neverd::elfX86FeatureAnd(const BinaryImage &Image) {
  if (!Image.isELF() || !Image.ELFMetadata ||
      (Image.Arch != Arch::X86 && Image.Arch != Arch::X64))
    return 0;
  const unsigned Align = Image.Arch == Arch::X64 ? 8 : 4;
  for (const ELFProgramHeader &Header : Image.ELFMetadata->ProgramHeaders) {
    if (Header.Type != llvm::ELF::PT_GNU_PROPERTY || Header.FileSize < 16)
      continue;
    const uint8_t *Bytes = Image.readVA(Header.VirtualAddress, Header.FileSize);
    if (!Bytes)
      return 0;
    using llvm::support::endian::read32le;
    // One note of the GNU owner, its properties after its name.
    const uint64_t Size = Header.FileSize;
    if (read32le(Bytes) != 4 ||
        read32le(Bytes + 8) != llvm::ELF::NT_GNU_PROPERTY_TYPE_0 ||
        std::memcmp(Bytes + 12, "GNU\0", 4) != 0 ||
        read32le(Bytes + 4) > Size - 16)
      return 0;
    const uint64_t End = 16 + read32le(Bytes + 4);
    for (uint64_t Offset = 16; Offset + 8 <= End;) {
      const uint32_t Type = read32le(Bytes + Offset);
      const uint32_t DataSize = read32le(Bytes + Offset + 4);
      if (DataSize > End - Offset - 8)
        return 0;
      if (Type == llvm::ELF::GNU_PROPERTY_X86_FEATURE_1_AND)
        return DataSize == 4 ? read32le(Bytes + Offset + 8) : 0;
      Offset = llvm::alignTo(Offset + 8 + DataSize, Align);
    }
    return 0;
  }
  return 0;
}
