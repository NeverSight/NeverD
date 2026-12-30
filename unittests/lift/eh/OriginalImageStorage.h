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

#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/BinaryFormat/COFF.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/COFF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Object/MachO.h"
#include "llvm/Object/ObjectFile.h"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace neverd::test {

/// The bytes a pointer of \p Image takes: 4 for a 32-bit image, else 8.
inline unsigned originalImagePointerBytes(const std::string &Image) {
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return 8;
  }
  return Binary->getBinary()->getBytesInAddress();
}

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
  // A 64-bit or a 32-bit ELF image's loadable segments.
  const auto Load = [&](const auto &File, llvm::StringRef Data) {
    auto Headers = File.program_headers();
    if (!Headers) {
      llvm::consumeError(Headers.takeError());
      return false;
    }
    for (const auto &Header : *Headers)
      if (Header.p_type == llvm::ELF::PT_LOAD && Header.p_offset < Data.size())
        Place(Header.p_vaddr, Data.substr(Header.p_offset, Header.p_filesz));
    return true;
  };
  if (const auto *ELF =
          llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary()))
    return Load(ELF->getELFFile(), ELF->getData())
               ? std::optional<std::string>(Bytes)
               : std::nullopt;
  if (const auto *ELF =
          llvm::dyn_cast<llvm::object::ELF32LEObjectFile>(Binary->getBinary()))
    return Load(ELF->getELFFile(), ELF->getData())
               ? std::optional<std::string>(Bytes)
               : std::nullopt;
  return std::nullopt;
}

/// The image's own addresses in \p Image's storage from \p Base, \p Size
/// bytes (\p Bytes, as originalImageBytes reads them): each slot's offset in
/// the storage and the offset of the address the loader stores there. None
/// for an image whose loader stores none, an ELF executable linked at its
/// address, or for records that do not read.
inline std::optional<std::vector<std::pair<uint64_t, uint64_t>>>
originalImagePointers(const std::string &Image, uint64_t Base, uint64_t Size,
                      const std::string &Bytes) {
  if (Bytes.size() != Size)
    return std::nullopt;
  auto Binary = llvm::object::ObjectFile::createObjectFile(Image);
  if (!Binary) {
    llvm::consumeError(Binary.takeError());
    return std::nullopt;
  }
  std::vector<std::pair<uint64_t, uint64_t>> Pointers;
  // A slot is a pointer of the image: 4 bytes in a 32-bit one.
  const unsigned Width = Binary->getBinary()->getBytesInAddress();
  const auto HoldsWord = [&](uint64_t Slot) {
    return Slot >= Base && Size >= Width && Slot - Base <= Size - Width;
  };
  const auto Note = [&](uint64_t Slot, uint64_t Target) {
    if (HoldsWord(Slot) && Target >= Base && Target - Base <= Size)
      Pointers.emplace_back(Slot - Base, Target - Base);
  };
  // The address a slot of the storage holds as the file has it.
  const auto Stored = [&](uint64_t Slot) -> std::optional<uint64_t> {
    if (!HoldsWord(Slot))
      return std::nullopt;
    uint64_t Value = 0;
    for (unsigned I = 0; I < Width; ++I)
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
      if ((Width == 4 && Type == llvm::COFF::IMAGE_REL_BASED_HIGHLOW) ||
          (Width == 8 && Type == llvm::COFF::IMAGE_REL_BASED_DIR64))
        if (const auto Value = Stored(Slot))
          Note(Slot, *Value);
    }
    return Pointers;
  }
  // A position-independent ELF image's relative relocations, RELA (x86-64,
  // AArch64) or REL (i386, ARM), whose slot then holds the addend, and RELR.
  const auto Relocate = [&](const auto &File) {
    if (File.getHeader().e_type != llvm::ELF::ET_DYN)
      return false;
    uint32_t Relative = 0;
    switch (File.getHeader().e_machine) {
    case llvm::ELF::EM_X86_64:
      Relative = llvm::ELF::R_X86_64_RELATIVE;
      break;
    case llvm::ELF::EM_AARCH64:
      Relative = llvm::ELF::R_AARCH64_RELATIVE;
      break;
    case llvm::ELF::EM_386:
      Relative = llvm::ELF::R_386_RELATIVE;
      break;
    case llvm::ELF::EM_ARM:
      Relative = llvm::ELF::R_ARM_RELATIVE;
      break;
    default:
      return false;
    }
    auto Sections = File.sections();
    if (!Sections) {
      llvm::consumeError(Sections.takeError());
      return false;
    }
    for (const auto &Section : *Sections) {
      if (Section.sh_type == llvm::ELF::SHT_RELA) {
        auto Relas = File.relas(Section);
        if (!Relas) {
          llvm::consumeError(Relas.takeError());
          return false;
        }
        for (const auto &Rela : *Relas)
          if (Rela.getType(false) == Relative)
            Note(Rela.r_offset, Rela.r_addend);
      } else if (Section.sh_type == llvm::ELF::SHT_REL) {
        auto Rels = File.rels(Section);
        if (!Rels) {
          llvm::consumeError(Rels.takeError());
          return false;
        }
        for (const auto &Rel : *Rels)
          if (Rel.getType(false) == Relative)
            if (const auto Value = Stored(Rel.r_offset))
              Note(Rel.r_offset, *Value);
      } else if (Section.sh_type == llvm::ELF::SHT_RELR ||
                 Section.sh_type == llvm::ELF::SHT_ANDROID_RELR) {
        // A packed relocation's slot holds its addend.
        auto Relrs = File.relrs(Section);
        if (!Relrs) {
          llvm::consumeError(Relrs.takeError());
          return false;
        }
        for (const auto &Rel : File.decode_relrs(*Relrs))
          if (const auto Value = Stored(Rel.r_offset))
            Note(Rel.r_offset, *Value);
      }
    }
    return true;
  };
  if (const auto *ELF =
          llvm::dyn_cast<llvm::object::ELF64LEObjectFile>(Binary->getBinary()))
    return Relocate(ELF->getELFFile()) ? std::optional(Pointers) : std::nullopt;
  if (const auto *ELF =
          llvm::dyn_cast<llvm::object::ELF32LEObjectFile>(Binary->getBinary()))
    return Relocate(ELF->getELFFile()) ? std::optional(Pointers) : std::nullopt;
  return std::nullopt;
}

/// The symbols a unit says slots of the storage hold, by slot address,
/// added to \p Functions: the functions the code slots of the image objects
/// it hands out hold (`/* neverd.image-code: 0x<slot>=<symbol> ... */`), and
/// the symbols the loader binds the slots it reads to (`/*
/// neverd.image-data: ... */`, as `weak:<symbol>` and `<symbol>+0x<n>`).
inline void originalImageCodeSlots(const std::string &Unit,
                                   std::map<uint64_t, std::string> &Functions) {
  for (const llvm::StringLiteral Marker :
       {llvm::StringLiteral("/* neverd.image-code:"),
        llvm::StringLiteral("/* neverd.image-data:")})
    for (size_t At = Unit.find(Marker.data()); At != std::string::npos;
         At = Unit.find(Marker.data(), At + 1)) {
      const size_t End = Unit.find("*/", At);
      if (End == std::string::npos)
        break;
      llvm::SmallVector<llvm::StringRef, 8> Pairs;
      llvm::StringRef(Unit)
          .slice(At + Marker.size(), End)
          .split(Pairs, ' ', -1, /*KeepEmpty=*/false);
      for (const llvm::StringRef Pair : Pairs) {
        auto [Slot, Symbol] = Pair.split('=');
        uint64_t Address = 0;
        if (!Symbol.empty() && Slot.consume_front("0x") &&
            !Slot.getAsInteger(16, Address))
          Functions[Address] = Symbol.str();
      }
    }
}

/// C that stores each of \p Pointers again into the storage \p Name as the
/// program starts, each a pointer of \p PointerBytes: the slot's offset holds
/// the storage's address of the target's offset, or, for a slot \p Functions
/// names by its offset, the address of that symbol (originalImageCodeSlots'
/// spelling), which the program links by the image's symbol: the storage's copy
/// of the code does not run, and a symbol another module defines is where the
/// loader binds the slot.
inline std::string originalImageRelocation(
    const std::string &Name,
    const std::vector<std::pair<uint64_t, uint64_t>> &Pointers,
    const std::map<uint64_t, std::string> &Functions = {},
    unsigned PointerBytes = 8) {
  const std::string Word = PointerBytes == 4 ? "uint32_t" : "uint64_t";
  std::string Table, Externs, Stores;
  for (const auto &[Slot, Target] : Pointers)
    if (!Functions.count(Slot))
      Table += "    {" + std::to_string(Slot) + "u, " + std::to_string(Target) +
               "u},\n";
  unsigned Count = 0;
  for (const auto &[Slot, Spelled] : Functions) {
    llvm::StringRef Symbol = Spelled;
    const bool Weak = Symbol.consume_front("weak:");
    std::string Addend;
    if (const size_t Sign = Symbol.find_last_of("+-");
        Sign != llvm::StringRef::npos &&
        Symbol.substr(Sign + 1).starts_with("0x")) {
      Addend = std::string(" ") + Symbol[Sign] + " (uint64_t)" +
               Symbol.substr(Sign + 1).str() + "u";
      Symbol = Symbol.take_front(Sign);
    }
    const std::string Function = "neverd_function_" + std::to_string(Count++);
    Externs += "extern char " + Function + "[] __asm__(\"" + Symbol.str() +
               "\")" + (Weak ? " __attribute__((weak))" : "") + ";\n";
    Stores += "  neverd_store(" + std::to_string(Slot) + "u, (" + Word +
              ")((uintptr_t)" + Function + Addend + "));\n";
  }
  // A HIGHLOW field can be an unaligned immediate in the image bytes.
  return "#include <stddef.h>\n#include <stdint.h>\nextern uint8_t " + Name +
         "[];\n" + Externs + "static void neverd_store(size_t offset, " + Word +
         " value) {\n"
         "  __builtin_memcpy(" +
         Name + " + offset, &value, sizeof value);\n}\n" +
         "static const uint64_t neverd_pointers[][2] = {\n" + Table +
         "    {0u, 0u}};\n__attribute__((constructor)) static void "
         "neverd_relocate(void) {\n  for (size_t i = 0; i + 1 < "
         "sizeof neverd_pointers / sizeof neverd_pointers[0]; ++i)\n"
         "    neverd_store(neverd_pointers[i][0], (" +
         Word + ")(uintptr_t)(" + Name + " + neverd_pointers[i][1]));\n" +
         Stores + "}\n";
}

} // namespace neverd::test

#endif // NEVERD_UNITTESTS_LIFT_EH_ORIGINALIMAGESTORAGE_H
