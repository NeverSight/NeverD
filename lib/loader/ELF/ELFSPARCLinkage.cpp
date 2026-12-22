//===- ELFSPARCLinkage.cpp - SPARC PLT bindings ---------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Read the SPARC procedure linkage table. A SPARC jump-slot relocation
/// names the PLT entry itself, whose instructions the dynamic linker
/// rewrites to reach the symbol: the entry is the import's veneer, and no
/// data slot holds its address. The first four entries belong to the
/// dynamic linker; the entry of the I-th relocation of the table follows
/// them, 12 bytes each on SPARC32 and 32 bytes each on SPARC64. SPARC64
/// lays out the entries past the 32768th otherwise: their relocations name
/// a pointer word, which the dynamic linker fills.
///
//===----------------------------------------------------------------------===//

#include "ELFIntegerProfile.h"

#include "neverd/loader/BinaryImageModel.h"
#include "neverd/loader/ELF/ELFProgramMetadata.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFTypes.h"

#include <optional>
#include <set>

namespace neverd::elf_loader {
namespace {
constexpr uint64_t ReservedEntries = 4;
constexpr uint64_t SPARC32EntryBytes = 12;
constexpr uint64_t SPARC64EntryBytes = 32;
constexpr uint64_t SPARC64NearEntries = 32768;
constexpr unsigned VisibilityMask = 0x3; // ELF64_ST_VISIBILITY
} // namespace

llvm::Expected<SPARCPLTTable> readSPARCPLTTable(const BinaryImage &Image) {
  using namespace llvm::ELF;
  auto Dynamic = readELFProgramDynamicTable(Image);
  if (!Dynamic)
    return Dynamic.takeError();
  std::optional<va_t> JumpRel, JumpSize, JumpType, PLT;
  for (const auto &[Tag, Value] : *Dynamic) {
    std::optional<va_t> *Field;
    switch (Tag) {
    case DT_JMPREL:
      Field = &JumpRel;
      break;
    case DT_PLTRELSZ:
      Field = &JumpSize;
      break;
    case DT_PLTREL:
      Field = &JumpType;
      break;
    case DT_PLTGOT:
      Field = &PLT;
      break;
    default:
      continue;
    }
    if (*Field)
      return llvm::createStringError("elf: duplicate SPARC PLT dynamic tag");
    *Field = Value;
  }
  if (!JumpRel && !JumpSize && !JumpType)
    return SPARCPLTTable{};
  const size_t RelaSize = Image.Arch == Arch::SPARC64
                              ? sizeof(llvm::object::ELF64BE::Rela)
                              : sizeof(llvm::object::ELF32BE::Rela);
  // DT_PLTGOT holds the address of the PLT on SPARC.
  if (!JumpRel || !JumpSize || JumpType != DT_RELA || !PLT || *PLT % 4 ||
      *JumpSize % RelaSize)
    return llvm::createStringError("elf: invalid SPARC PLT relocation table");
  return SPARCPLTTable{*PLT, *JumpRel, *JumpSize / RelaSize};
}

llvm::Error readSPARCLinkage(BinaryImage &Image, const SPARCPLTTable &Table) {
  using namespace llvm::ELF;
  const bool Wide = Image.Arch == Arch::SPARC64;
  const uint64_t EntryBytes = Wide ? SPARC64EntryBytes : SPARC32EntryBytes;
  std::set<va_t> Entries;
  for (const auto &R : Image.Relocations) {
    if (!R.ELF || R.ELF->Source != ELFRelocationSource::ProgramDynamicTable ||
        R.ELF->TableVirtualAddress != Table.Relocations ||
        R.Type != R_SPARC_JMP_SLOT)
      continue;
    const uint64_t Index = R.ELF->Ordinal + ReservedEntries;
    if (R.ELF->Ordinal >= Table.Count)
      return llvm::createStringError("elf: invalid SPARC PLT entry");
    // The pointer words of SPARC64's far entries are the dynamic linker's
    // to fill, as other targets' slots are.
    if (Wide && Index >= SPARC64NearEntries) {
      if (!Image.isDataAddress(R.Address) || R.Address % 8)
        return llvm::createStringError("elf: invalid SPARC PLT entry");
      continue;
    }
    const auto *Seg = Image.getSegmentFor(R.Address);
    if (R.Address != Table.Address + Index * EntryBytes || !Seg ||
        !Seg->isWritable() || !Image.isCodeRange(R.Address, EntryBytes))
      return llvm::createStringError("elf: invalid SPARC PLT entry");
    if (!Entries.insert(R.Address).second)
      return llvm::createStringError("elf: duplicate SPARC PLT entry");

    const auto &Sym = R.ELF->Symbol;
    if (!R.HasExplicitAddend || R.Addend || !Sym || !Sym->isFunction() ||
        !Sym->Name || Sym->Name->empty() ||
        (Sym->Binding != STB_GLOBAL && Sym->Binding != STB_WEAK) ||
        (Sym->Other & VisibilityMask) != STV_DEFAULT)
      continue;
    const size_t Import = Image.Imports.size();
    Image.Imports.push_back({kExternModule.str(), *Sym->Name, 0, 0});
    if (!Image.recordImportStub(R.Address, Import))
      return llvm::createStringError("elf: conflicting SPARC PLT entry");
  }
  return llvm::Error::success();
}
} // namespace neverd::elf_loader
