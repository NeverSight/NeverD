//===- OriginalImageStorage.h - A test's original image storage --*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What the tests that link translated C provide as the original loaded image
/// storage the C names (`unk_<base>`): the image's bytes from its segments or
/// sections, and the image's own addresses in them relocated to the storage,
/// as the storage contract leaves to its provider. A position-independent
/// image's records name those addresses (ELF RELATIVE relocations, PE base
/// relocations, Mach-O rebases and chained fixups); an ELF executable keeps
/// none, and its storage goes at the image's own address instead.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_UNITTESTS_LIFT_EH_ORIGINALIMAGESTORAGE_H
#define NEVERD_UNITTESTS_LIFT_EH_ORIGINALIMAGESTORAGE_H

#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::test {

/// The bytes \p Image loads from \p Base, \p Size of them: its segments'
/// (ELF, Mach-O) or its sections' from the image base (PE), each section as
/// long as its virtual size where the file holds more; zero elsewhere.
inline std::optional<std::string>
originalImageBytes(const std::string &Image, uint64_t Base, uint64_t Size) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  std::string Bytes(Size, '\0');
  const auto Place = [&](uint64_t Address, llvm::StringRef Data) {
    for (uint64_t I = 0; I < Data.size(); ++I)
      if (Address + I >= Base && Address + I - Base < Size)
        Bytes[Address + I - Base] = Data[I];
  };
  if (const auto *MachO =
          llvm::dyn_cast<llvm::object::MachOObjectFile>(Binary->getBinary())) {
    const llvm::StringRef File = MachO->getData();
    for (const auto &Command : MachO->load_commands()) {
      if (Command.C.cmd != llvm::MachO::LC_SEGMENT_64)
        continue;
      const llvm::MachO::segment_command_64 Segment =
          MachO->getSegment64LoadCommand(Command);
      if (Segment.fileoff < File.size())
        Place(Segment.vmaddr, File.substr(Segment.fileoff, Segment.filesize));
    }
    return Bytes;
  }
  if (const auto *COFF =
          llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary())) {
    for (const llvm::object::SectionRef &Section : COFF->sections()) {
      const llvm::object::coff_section *Header = COFF->getCOFFSection(Section);
      llvm::ArrayRef<uint8_t> Contents;
      if (llvm::Error Error = COFF->getSectionContents(Header, Contents)) {
        llvm::consumeError(std::move(Error));
        continue;
      }
      uint64_t Length = Contents.size();
      if (Header->VirtualSize && Header->VirtualSize < Length)
        Length = Header->VirtualSize;
      Place(COFF->getImageBase() + Header->VirtualAddress,
            llvm::StringRef(reinterpret_cast<const char *>(Contents.data()),
                            Length));
    }
    return Bytes;
  }
  const auto *ELF =
      llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary());
  if (!ELF)
    return std::nullopt;
  auto Headers = ELF->getELFFile().program_headers();
  if (!Headers) {
    llvm::consumeError(Headers.takeError());
    return std::nullopt;
  }
  const llvm::StringRef File = ELF->getData();
  for (const auto &Header : *Headers)
    if (Header.p_type == llvm::ELF::PT_LOAD && Header.p_offset < File.size())
      Place(Header.p_vaddr, File.substr(Header.p_offset, Header.p_filesz));
  return Bytes;
}

/// The image's own addresses in \p Image's storage from \p Base, \p Size
/// bytes (\p Bytes, as originalImageBytes reads them): each slot's offset in
/// the storage and the offset of the address the loader stores there. None
/// for an image whose loader stores none, an ELF executable linked at its
/// address, or for records that do not read.
inline std::optional<std::vector<std::pair<uint64_t, uint64_t>>>
originalImagePointers(const std::string &Image, uint64_t Base, uint64_t Size,
                      const std::string &Bytes) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  std::vector<std::pair<uint64_t, uint64_t>> Pointers;
  const auto Note = [&](uint64_t Slot, uint64_t Target) {
    if (Slot >= Base && Slot - Base + 8 <= Size && Target >= Base &&
        Target - Base <= Size)
      Pointers.emplace_back(Slot - Base, Target - Base);
  };
  // The address a slot of the storage holds as the file has it.
  const auto Stored = [&](uint64_t Slot) -> std::optional<uint64_t> {
    if (Slot < Base || Slot - Base + 8 > Size)
      return std::nullopt;
    uint64_t Value = 0;
    for (unsigned I = 0; I < 8; ++I)
      Value |= uint64_t(uint8_t(Bytes[Slot - Base + I])) << (8 * I);
    return Value;
  };
  if (auto *MachO =
          llvm::dyn_cast<llvm::object::MachOObjectFile>(Binary->getBinary())) {
    llvm::Error Error = llvm::Error::success();
    for (const llvm::object::MachORebaseEntry &Entry :
         MachO->rebaseTable(Error))
      if (const auto Value = Stored(Entry.address()))
        Note(Entry.address(), *Value);
    if (Error) {
      llvm::consumeError(std::move(Error));
      return std::nullopt;
    }
    // A chained fixup's slot holds its encoding; the entry decodes the
    // target.
    for (const llvm::object::MachOChainedFixupEntry &Entry :
         MachO->fixupTable(Error))
      if (Entry.isRebase())
        Note(Entry.address(), Entry.pointerValue());
    if (Error) {
      llvm::consumeError(std::move(Error));
      return std::nullopt;
    }
    return Pointers;
  }
  if (const auto *COFF =
          llvm::dyn_cast<llvm::object::COFFObjectFile>(Binary->getBinary())) {
    for (const llvm::object::BaseRelocRef &Reloc : COFF->base_relocs()) {
      uint8_t Type = 0;
      uint32_t RVA = 0;
      if (llvm::Error Error = Reloc.getType(Type)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      if (llvm::Error Error = Reloc.getRVA(RVA)) {
        llvm::consumeError(std::move(Error));
        return std::nullopt;
      }
      const uint64_t Slot = COFF->getImageBase() + RVA;
      if (Type == llvm::COFF::IMAGE_REL_BASED_DIR64)
        if (const auto Value = Stored(Slot))
          Note(Slot, *Value);
    }
    return Pointers;
  }
  const auto *ELF =
      llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary());
  if (!ELF)
    return std::nullopt;
  const auto &File = ELF->getELFFile();
  if (File.getHeader().e_type != llvm::ELF::ET_DYN)
    return std::nullopt;
  const uint32_t Relative = File.getHeader().e_machine == llvm::ELF::EM_AARCH64
                                ? uint32_t(llvm::ELF::R_AARCH64_RELATIVE)
                                : uint32_t(llvm::ELF::R_X86_64_RELATIVE);
  auto Sections = File.sections();
  if (!Sections) {
    llvm::consumeError(Sections.takeError());
    return std::nullopt;
  }
  for (const auto &Section : *Sections) {
    if (Section.sh_type == llvm::ELF::SHT_RELA) {
      auto Relas = File.relas(Section);
      if (!Relas) {
        llvm::consumeError(Relas.takeError());
        return std::nullopt;
      }
      for (const auto &Rela : *Relas)
        if (Rela.getType(false) == Relative)
          Note(Rela.r_offset, Rela.r_addend);
    } else if (Section.sh_type == llvm::ELF::SHT_RELR) {
      // A packed relocation's slot holds its addend.
      auto Relrs = File.relrs(Section);
      if (!Relrs) {
        llvm::consumeError(Relrs.takeError());
        return std::nullopt;
      }
      for (const auto &Rel : File.decode_relrs(*Relrs))
        if (const auto Value = Stored(Rel.r_offset))
          Note(Rel.r_offset, *Value);
    }
  }
  return Pointers;
}

/// C that stores each of \p Pointers again into the storage \p Name as the
/// program starts: the slot's offset holds the storage's address of the
/// target's offset.
inline std::string originalImageRelocation(
    const std::string &Name,
    const std::vector<std::pair<uint64_t, uint64_t>> &Pointers) {
  std::string Table;
  for (const auto &[Slot, Target] : Pointers)
    Table += "    {" + std::to_string(Slot) + "u, " + std::to_string(Target) +
             "u},\n";
  return "#include <stddef.h>\n#include <stdint.h>\nextern uint8_t " + Name +
         "[];\nstatic const uint64_t neverd_pointers[][2] = {\n" + Table +
         "    {0u, 0u}};\n__attribute__((constructor)) static void "
         "neverd_relocate(void) {\n  for (size_t i = 0; i + 1 < "
         "sizeof neverd_pointers / sizeof neverd_pointers[0]; ++i)\n"
         "    *(uint64_t *)(" +
         Name + " + neverd_pointers[i][0]) = (uint64_t)(uintptr_t)(" + Name +
         " + neverd_pointers[i][1]);\n}\n";
}

} // namespace neverd::test

#endif // NEVERD_UNITTESTS_LIFT_EH_ORIGINALIMAGESTORAGE_H
