//===- ELFLoaderSegments.cpp - ELF segment mapping and layout -------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Builds the address space of a loaded ELF image.  An executable or shared
/// object is laid out from its PT_LOAD program headers; a relocatable object
/// has none, so its SHF_ALLOC sections become the load regions instead, at
/// the bases the caller synthesized for them.
///
//===----------------------------------------------------------------------===//

#include "ELFLoaderDetail.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImageFlags.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Error.h"

#include <string>
#include <utility>
#include <vector>

#define DEBUG_TYPE "neverd-elf-loader"

namespace neverd {
namespace elf_loader {
namespace detail {

// arm64 boots the binary Image made from vmlinux's allocated sections.
// Repacking sections (for example, replacing .BTF) can leave PT_LOAD file
// offsets pointing into unrelated bytes. Only use the section layout for a
// recognized boot image with a checked allocation and conflicting offsets.
template <typename ELFT>
static bool needsBootSections(llvm::ArrayRef<typename ELFT::Shdr> Sections,
                              llvm::StringRef Names,
                              llvm::ArrayRef<typename ELFT::Phdr> Headers,
                              va_t Entry, llvm::ArrayRef<uint8_t> Bytes) {
  using namespace llvm::ELF;
  if (Headers.empty() || !Entry)
    return false;
  for (const auto &PH : Headers)
    if (PH.p_type == PT_DYNAMIC || PH.p_type == PT_INTERP)
      return false;
  uint64_t Size = 0;
  va_t End = Entry;
  bool Conflict = false;
  auto Load = Headers.begin();
  for (const auto &SH : Sections) {
    if (!(SH.sh_flags & SHF_ALLOC) || !SH.sh_size)
      continue;
    if (!Size) {
      if (SH.sh_type != SHT_PROGBITS || SH.sh_addr != Entry ||
          !(SH.sh_flags & SHF_EXECINSTR) ||
          getSectionName<ELFT>(Names, SH) != ".head.text" ||
          !rangeInBounds(SH.sh_offset, SH.sh_size, Bytes.size()))
        return false;
      Size = aarch64LinuxImageSize(Bytes.slice(SH.sh_offset, SH.sh_size));
      if (!Size || Size > InvalidVA - Entry)
        return false;
    }
    if (SH.sh_addr < End || SH.sh_addr - Entry > Size ||
        SH.sh_size > Size - (SH.sh_addr - Entry))
      return false;
    End = SH.sh_addr + SH.sh_size;
    if (SH.sh_type == SHT_NOBITS || Conflict)
      continue;
    while (Load != Headers.end() &&
           (Load->p_type != PT_LOAD ||
            (SH.sh_addr >= Load->p_vaddr &&
             SH.sh_addr - Load->p_vaddr >= Load->p_filesz)))
      ++Load;
    if (Load != Headers.end() && SH.sh_addr >= Load->p_vaddr &&
        (SH.sh_offset < Load->p_offset ||
         SH.sh_offset - Load->p_offset != SH.sh_addr - Load->p_vaddr))
      Conflict = true;
  }
  return Conflict;
}

template <typename ELFT>
llvm::Expected<typename ELFT::PhdrRange>
readProgramHeaders(const llvm::object::ELFFile<ELFT> &ELF,
                   bool RequireFileMapping, ELFImageMetadata *Metadata) {
  using namespace llvm::ELF;
  auto Headers = ELF.program_headers();
  if (!Headers)
    return Headers.takeError();

  if (Metadata)
    Metadata->ProgramHeaders.reserve(Headers->size());
  bool HasInterpreter = false, Mapped = false;
  for (const auto &PH : *Headers) {
    if (Metadata)
      Metadata->ProgramHeaders.push_back({PH.p_type, PH.p_flags, PH.p_offset,
                                          PH.p_vaddr, PH.p_filesz, PH.p_memsz,
                                          PH.p_align});
    if (PH.p_type == PT_INTERP) {
      if (HasInterpreter || !PH.p_filesz ||
          !rangeInBounds(PH.p_offset, PH.p_filesz, ELF.getBufSize()))
        return llvm::createStringError("elf: invalid PT_INTERP record");
      HasInterpreter = true;
      const llvm::StringRef Path(reinterpret_cast<const char *>(ELF.base()) +
                                     PH.p_offset,
                                 PH.p_filesz);
      if (Path.back() != '\0' || Path.drop_back().empty() ||
          Path.drop_back().contains('\0'))
        return llvm::createStringError("elf: invalid PT_INTERP path");
      if (Metadata)
        Metadata->Interpreter = Path.drop_back().str();
    }
    if (PH.p_type != PT_LOAD)
      continue;
    if (PH.p_filesz > PH.p_memsz)
      return llvm::createStringError(
          "elf: PT_LOAD file size exceeds memory size");
    if (PH.p_memsz > InvalidVA - static_cast<va_t>(PH.p_vaddr))
      return llvm::createStringError(
          "elf: PT_LOAD virtual address range overflows");
    if (PH.p_filesz &&
        !rangeInBounds(PH.p_offset, PH.p_filesz, ELF.getBufSize()))
      return llvm::createStringError(
          "elf: PT_LOAD file range is out of bounds");
    Mapped |= PH.p_filesz != 0;
  }
  if (RequireFileMapping && !Mapped)
    return llvm::createStringError(
        "elf: cannot recover the image without a file-backed PT_LOAD");
  return *Headers;
}

template <typename ELFT>
llvm::Error buildSegments(const llvm::object::ELFFile<ELFT> &ELF,
                          llvm::ArrayRef<typename ELFT::Shdr> Sections,
                          llvm::StringRef ShStrTab, const uint8_t *Data,
                          size_t Size, const std::vector<va_t> &SecBase,
                          bool RequireFileMapping, BinaryImage &Img) {
  using namespace llvm::ELF;
  using Elf_Phdr = typename ELFT::Phdr;
  using Elf_Shdr = typename ELFT::Shdr;

  // --- PT_LOAD segments ---
  va_t Lo = InvalidVA;
  const auto &Header = ELF.getHeader();
  Img.ELFMetadata = ELFImageMetadata{Header.e_type,
                                     Header.e_ident[EI_OSABI],
                                     Header.e_ident[EI_ABIVERSION],
                                     Header.e_flags,
                                     Header.e_phoff,
                                     Header.e_phentsize,
                                     {}};
  Img.ELFMetadata->HeaderSize = Header.e_ehsize;
  auto PhdrsOr = readProgramHeaders(ELF, RequireFileMapping, &*Img.ELFMetadata);
  if (!PhdrsOr)
    return PhdrsOr.takeError();

  const bool BootSections =
      Img.Arch == Arch::AArch64 &&
      (Header.e_type == ET_EXEC || Header.e_type == ET_DYN) &&
      needsBootSections<ELFT>(Sections, ShStrTab, *PhdrsOr, Header.e_entry,
                              {Data, Size});
  for (const Elf_Phdr &PH : *PhdrsOr) {
    if (PH.p_type != PT_LOAD || BootSections)
      continue;
    Segment Seg;
    Seg.Name = (kLoadSegmentPrefix + std::to_string(Img.Segments.size())).str();
    Seg.VA = PH.p_vaddr;
    Seg.Size = PH.p_memsz;
    Seg.FileOff = PH.p_offset;
    Seg.FileSz = PH.p_filesz;
    Seg.Flags = elfPFlagsToNd(PH.p_flags);

    if (PH.p_filesz > 0)
      Seg.Data.assign(Data + PH.p_offset, Data + PH.p_offset + PH.p_filesz);
    // p_memsz is untrusted; only zero-fill up to the cap (see
    // kMaxSegmentZeroFill) so a crafted size cannot force a huge allocation.
    if (PH.p_memsz > PH.p_filesz && PH.p_memsz <= limits::kMaxSegmentZeroFill)
      Seg.Data.resize(static_cast<size_t>(PH.p_memsz), 0);

    if (Seg.VA < Lo)
      Lo = Seg.VA;
    Img.Segments.push_back(std::move(Seg));
  }

  Img.Base = (Lo != InvalidVA) ? Lo : 0;

  // Relocatable objects and repacked boot images use SHF_ALLOC regions.
  if (Img.Segments.empty()) {
    for (uint32_t I = 0; I < Sections.size(); ++I) {
      const Elf_Shdr &SH = Sections[I];
      if (!(SH.sh_flags & SHF_ALLOC) || SH.sh_size == 0)
        continue;
      Segment Seg;
      llvm::StringRef Name = getSectionName<ELFT>(ShStrTab, SH);
      if (!Name.empty())
        Seg.Name = Name.str();
      Seg.VA = sectionVA<ELFT>(Img.IsRelocatable, SecBase, SH, I);
      Seg.Size = SH.sh_size;
      Seg.FileOff = SH.sh_offset;
      Seg.FileSz = SH.sh_type == SHT_NOBITS ? 0 : SH.sh_size;
      Seg.Flags = elfSHFlagsToNd(SH.sh_flags);
      // A compiler places constant data that needs relocations in
      // `.data.rel.ro`, which a linker maps read-only once relocated (RELRO).
      // The loader is the one that maps an object's sections, so it gives
      // that mapping the same protection.
      if (hasFlag(Seg.Flags, SegmentFlags::Writable) &&
          SH.sh_type != SHT_NOBITS &&
          section_names::isDataRelRoSectionName(Name))
        Seg.ReadOnlyAfterRelocations = true;
      if (Seg.Size > InvalidVA - Seg.VA)
        return llvm::make_error<llvm::StringError>(
            "elf: allocatable section range overflows",
            llvm::inconvertibleErrorCode());
      if (Seg.FileSz > 0 && !rangeInBounds(SH.sh_offset, SH.sh_size, Size))
        return llvm::make_error<llvm::StringError>(
            "elf: allocatable section file range is out of bounds",
            llvm::inconvertibleErrorCode());
      if (Seg.FileSz > 0)
        Seg.Data.assign(Data + SH.sh_offset, Data + SH.sh_offset + SH.sh_size);
      else if (Seg.Size <= limits::kMaxSegmentZeroFill)
        Seg.Data.resize(static_cast<size_t>(Seg.Size), 0);
      Img.Segments.push_back(std::move(Seg));
    }
    if (!Img.Segments.empty()) {
      Lo = InvalidVA;
      for (const auto &S : Img.Segments)
        if (S.VA < Lo)
          Lo = S.VA;
      Img.Base = (Lo != InvalidVA) ? Lo : 0;
    }
  }

  // A load segment keeps its LOAD_n name: the sections it holds, from
  // `.init` to `.fini` or `.data.rel.ro` to `.bss`, name only themselves
  // (Img.Sections).
  if (Img.Segments.empty())
    return llvm::make_error<llvm::StringError>(
        "elf: no loadable segments found", llvm::inconvertibleErrorCode());
  return llvm::Error::success();
}

// ===--------------------------------------------------------------------===//
// Explicit template instantiations for ELF32 and ELF64
// ===--------------------------------------------------------------------===//

#define INSTANTIATE(ELFT)                                                      \
  template llvm::Expected<llvm::object::ELFT::PhdrRange>                       \
  readProgramHeaders<llvm::object::ELFT>(                                      \
      const llvm::object::ELFFile<llvm::object::ELFT> &, bool,                 \
      ELFImageMetadata *);                                                     \
  template llvm::Error buildSegments<llvm::object::ELFT>(                      \
      const llvm::object::ELFFile<llvm::object::ELFT> &,                       \
      llvm::ArrayRef<llvm::object::ELFT::Shdr>, llvm::StringRef,               \
      const uint8_t *, size_t, const std::vector<va_t> &, bool,                \
      BinaryImage &);
INSTANTIATE(ELF32LE)
INSTANTIATE(ELF32BE)
INSTANTIATE(ELF64LE)
INSTANTIATE(ELF64BE)
#undef INSTANTIATE

} // namespace detail
} // namespace elf_loader
} // namespace neverd
