//===- ELFLoaderSections.cpp - ELF section and symbol tables --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reads the two tables an ELF section header table describes: the sections
/// themselves, with the file bytes each is backed by, and the symbols of
/// every SHT_SYMTAB and SHT_DYNSYM among them.
///
//===----------------------------------------------------------------------===//

#include "../AArch64LinuxKallsyms.h"
#include "ELFIntegerProfile.h"
#include "ELFLoaderDetail.h"
#include "ELFSymbolCollector.h"

#include "neverd/loader/BinaryImageFlags.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/object/SectionNames.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/Error.h"

#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#define DEBUG_TYPE "neverd-elf-loader"

namespace neverd {
namespace elf_loader {
namespace detail {

namespace {

/// A linked image already has its allocated bytes in the segment, and DWARF
/// reads its own file mapping. Copying those ranges again makes a second
/// dirty copy of the file. A relocatable object has no program image, so its
/// section bytes stay.
bool retainSectionFileBytes(bool IsRelocatable, llvm::StringRef Name,
                            uint64_t Flags, uint64_t Offset, uint64_t Size,
                            const BinaryImage &Img) {
  if (Size == 0)
    return false;
  if (IsRelocatable)
    return true;
  if ((Flags & llvm::ELF::SHF_ALLOC) == 0 &&
      section_names::isDebugSectionName(Name))
    return false;
  if (Offset > std::numeric_limits<uint64_t>::max() - Size)
    return true;
  const uint64_t End = Offset + Size;
  for (const Segment &Seg : Img.Segments) {
    if (Seg.FileSz == 0 ||
        Seg.FileOff > std::numeric_limits<uint64_t>::max() - Seg.FileSz)
      continue;
    if (Offset >= Seg.FileOff && End <= Seg.FileOff + Seg.FileSz)
      return false;
  }
  return true;
}

// A local assembler label does not define the size or even the kind
// of an object. For a boot-time synchronization word require the
// enclosing $d/$x interval and a matching use in the adjacent function.
// A KCFI type word can have the same layout but lacks the exclusive load.
struct KernelWord {
  size_t Label;
  unsigned Section;
  unsigned Prefix;
  bool Data = false, Code = false, Function = false;
};

// LLD's Cortex-A53 erratum patch is a displaced load/store, not a callee.
// Keep the local label, but don't let its synthetic STT_FUNC cut the caller
// at the outbound B. Require the linked site, both edges and the same ADRP
// base register. A real function alias retains its independent evidence.
bool isAArch64MemoryPatch(const BinaryImage &Img, llvm::StringRef Name,
                          va_t Patch, va_t Begin, uint64_t Size) {
  va_t Site;
  if (!Name.consume_front("__CortexA53843419_") ||
      Name.getAsInteger(16, Site) || (Patch | Site) % 4 ||
      Size > InvalidVA - Begin || Patch < Begin ||
      !rangeInBounds(Patch - Begin, 8, Size) || Site < Begin ||
      Site - Begin < 8 || !rangeInBounds(Site - Begin, 8, Size) ||
      !(Patch + 8 <= Site - 8 || Site + 8 <= Patch))
    return false;
  const auto *Stub = Img.readVA(Patch, 8);
  const auto *Branch = Img.readVA(Site, 4);
  if (!Stub || !Branch)
    return false;
  const auto JumpsTo = [](uint32_t Word, va_t From, va_t To) {
    return branch::A64Branch.matches(Word) &&
           branch::a64BranchTarget(Word, From) == To;
  };
  if (!JumpsTo(readLE<uint32_t>(Branch), Site, Patch) ||
      !JumpsTo(readLE<uint32_t>(Stub + 4), Patch + 4, Site + 4))
    return false;
  const uint32_t Access = readLE<uint32_t>(Stub);
  const unsigned Base = (Access >> 5) & 31;
  // Integer load/store, unsigned immediate; exclude PRFM and reserved forms.
  const unsigned Op = (Access >> 22) & 3;
  const unsigned Width = Access >> 30;
  if ((Access & 0x3f000000u) != 0x39000000u || Base == 31 ||
      (Op == 2 && Width == 3) || (Op == 3 && Width >= 2))
    return false;
  for (unsigned Back : {8u, 12u}) {
    if (Site - Begin < Back)
      break;
    const auto *Page = Img.readVA(Site - Back, 4);
    if (Page && (readLE<uint32_t>(Page) & aarch64::kADRP_FixedBits) ==
                    (aarch64::kADRP_Op | Base))
      return true;
  }
  return false;
}

} // namespace

template <typename ELFT>
llvm::Error buildSections(llvm::ArrayRef<typename ELFT::Shdr> Sections,
                          llvm::StringRef ShStrTab, const uint8_t *Data,
                          size_t Size, const std::vector<va_t> &SecBase,
                          bool IsRelocatable, BinaryImage &Img) {
  using namespace llvm::ELF;
  using Elf_Shdr = typename ELFT::Shdr;

  // --- Sections ---
  for (uint32_t I = 0; I < Sections.size(); ++I) {
    const Elf_Shdr &SH = Sections[I];
    if (SH.sh_type == SHT_NULL)
      continue;
    Section Sec;
    llvm::StringRef Name = getSectionName<ELFT>(ShStrTab, SH);
    if (!Name.empty())
      Sec.Name = Name.str();
    Sec.VA = IsRelocatable ? SecBase[I] : static_cast<va_t>(SH.sh_addr);
    Sec.Size = SH.sh_size;
    Sec.FileOff = SH.sh_offset;
    Sec.FileSz = (SH.sh_type != SHT_NOBITS) ? SH.sh_size : 0;
    Sec.Type = SH.sh_type;
    if (SH.sh_addralign > std::numeric_limits<uint32_t>::max() ||
        (SH.sh_addralign != 0 &&
         (SH.sh_addralign & (SH.sh_addralign - 1)) != 0))
      return llvm::make_error<llvm::StringError>(
          "elf: invalid section alignment", llvm::inconvertibleErrorCode());
    Sec.Alignment =
        SH.sh_addralign ? static_cast<uint32_t>(SH.sh_addralign) : 1;
    uint64_t Flags = SH.sh_flags;
    if (Img.Arch == Arch::SPU && Name == kSPUIdentifierSection)
      Flags &= ~uint64_t(SHF_EXECINSTR);
    Sec.Flags = elfSHFlagsToNd(Flags);
    if (Sec.Size > InvalidVA - Sec.VA)
      return llvm::make_error<llvm::StringError>(
          "elf: section virtual address range overflows",
          llvm::inconvertibleErrorCode());
    if (Sec.FileSz > 0 && !rangeInBounds(SH.sh_offset, SH.sh_size, Size))
      return llvm::make_error<llvm::StringError>(
          "elf: section file range is out of bounds",
          llvm::inconvertibleErrorCode());
    if (Sec.FileSz > 0 &&
        retainSectionFileBytes(IsRelocatable, Name, SH.sh_flags, SH.sh_offset,
                               SH.sh_size, Img))
      Sec.Data.assign(Data + SH.sh_offset, Data + SH.sh_offset + SH.sh_size);
    Img.Sections.push_back(std::move(Sec));
  }

  return llvm::Error::success();
}

template <typename ELFT>
llvm::Error collectSymbols(const llvm::object::ELFFile<ELFT> &ELF,
                           llvm::ArrayRef<typename ELFT::Shdr> Sections,
                           llvm::ArrayRef<typename ELFT::Shdr> OwnerSections,
                           size_t Size, const std::vector<va_t> &SecBase,
                           bool IsRelocatable,
                           const std::map<std::string, va_t> &CommonSlots,
                           BinaryImage &Img) {
  using namespace llvm::ELF;
  using Elf_Shdr = typename ELFT::Shdr;
  using Elf_Sym = typename ELFT::Sym;

  // A definition may be present in both .symtab and .dynsym. Keep aliases
  // distinct by name, and retain different symbol types at the same address.
  ELFSymbolCollector Symbols(Img);
  // Each export's index in Img.Exports, by address and name.
  std::map<std::pair<va_t, llvm::StringRef>, size_t> ExportKeys;
  std::optional<InstructionMode> ARMMode;
  std::map<va_t, InstructionMode> ARMCodeModes;
  std::map<std::pair<uint32_t, va_t>, ARMCodeRegionKind> ARMMappingPoints;
  auto RecordARMMode = [&](va_t Address, InstructionMode Mode) -> llvm::Error {
    const auto [It, Inserted] = ARMCodeModes.emplace(Address, Mode);
    if (!Inserted && It->second != Mode)
      return llvm::make_error<llvm::StringError>(
          "elf: conflicting ARM/Thumb instruction modes at one code address",
          llvm::inconvertibleErrorCode());
    // Valid mixed images remain available to symbol, section and relocation
    // clients. Consumers needing one instruction mode reject this state.
    ARMMode =
        ARMMode && *ARMMode != Mode ? InstructionMode::MixedARMThumb : Mode;
    return llvm::Error::success();
  };
  if (Img.Arch == Arch::ARM && !IsRelocatable && ELF.getHeader().e_entry != 0 &&
      Img.hasExecutableCodeOwnerAt(Img.Entry)) {
    // The entry address carries its state in bit 0 only where the processor
    // has two.  A linker copies the entry symbol's value, and firmware whose
    // reset routine no directive marked as a Thumb function leaves the bit
    // clear; a processor with no ARM state runs that routine as Thumb.
    const InstructionMode Stated = (ELF.getHeader().e_entry & 1u)
                                       ? InstructionMode::Thumb
                                       : InstructionMode::ARM;
    if (auto Error = RecordARMMode(Img.Entry, Img.ARMRequiredMode !=
                                                      InstructionMode::Default
                                                  ? Img.ARMRequiredMode
                                                  : Stated))
      return Error;
  }

  const bool Kernel = [&] {
    if (Img.Arch != Arch::AArch64 || IsRelocatable || Img.Base != Img.Entry)
      return false;
    const auto *Header = Img.readVA(Img.Base, 64);
    return Header && linux_arm64::hasImageHeader({Header, 64}) &&
           llvm::count_if(Sections, [](const Elf_Shdr &S) {
             return S.sh_type == SHT_SYMTAB || S.sh_type == SHT_DYNSYM;
           }) == 1;
  }();
  // --- Symbol tables ---
  auto AddSymbolsFrom = [&](const Elf_Shdr &SH) -> llvm::Error {
    if (SH.sh_type != SHT_SYMTAB && SH.sh_type != SHT_DYNSYM)
      return llvm::Error::success();
    // A linked image read without its static symbol table keeps what strip
    // leaves: .dynsym, which dynamic linking needs.
    if (SH.sh_type == SHT_SYMTAB && !IsRelocatable && !Img.ReadsStaticSymbols)
      return llvm::Error::success();
    if (!rangeInBounds(SH.sh_offset, SH.sh_size, Size) || SH.sh_entsize == 0)
      return llvm::Error::success();

    auto SymsOr = ELF.symbols(&SH);
    if (!SymsOr) {
      llvm::consumeError(SymsOr.takeError());
      return llvm::Error::success();
    }
    const auto StrTab = getLinkedStringTable<ELFT>(ELF, Sections, SH);
    if (StrTab.empty())
      return llvm::Error::success();

    std::map<va_t, KernelWord> Words;
    for (size_t I = 1; I < SymsOr->size(); ++I) {
      const Elf_Sym &Sym = (*SymsOr)[I];
      if (Sym.st_shndx == SHN_UNDEF)
        continue;

      auto NameOr = Sym.getName(StrTab);
      if (!NameOr) {
        llvm::consumeError(NameOr.takeError());
        continue;
      }
      if (NameOr->empty())
        continue;

      const uint8_t Bind = Sym.getBinding();
      const uint8_t Type = Sym.getType();
      // A local assembler equate names a number, not an image location.
      // In particular, its value can fall inside a linked kernel's per-CPU
      // template and turn a scalar store into &symbol. Relocations read the
      // original symbol table independently of this address index.
      if (Sym.st_shndx == SHN_ABS && Bind == STB_LOCAL && Type == STT_NOTYPE)
        continue;
      const bool IsFunction = Type == STT_FUNC || Type == STT_GNU_IFUNC;
      // The low bit belongs to the ELF symbol value, before a relocatable
      // section is placed in the image's synthesized address space.
      va_t Value = Img.Arch == Arch::ARM && IsFunction
                       ? clearThumbBit(Sym.st_value)
                       : static_cast<va_t>(Sym.st_value);
      if (isMIPS(Img.Arch) && IsFunction)
        Value = normalizeCodeAddress(Value, Img.Arch, Img.Mode);
      if (IsRelocatable && Sym.st_shndx < SHN_LORESERVE &&
          Sym.st_shndx < SecBase.size()) {
        if (Value > InvalidVA - SecBase[Sym.st_shndx])
          continue;
        Value += SecBase[Sym.st_shndx];
      }
      // A common symbol's value is its alignment; it lives where the loader
      // allocated its storage, as a linker allocates it in .bss.
      if (Sym.st_shndx == SHN_COMMON) {
        auto It = CommonSlots.find(NameOr->str());
        if (It == CommonSlots.end())
          continue;
        Value = It->second;
      }
      // Relocatable .o symbols at section start have st_value==0; SecBase may
      // also be 0 — do not treat that as "no address". In a linked image,
      // zero names no address, but where the code a symbol is defined in
      // starts there, as a microcontroller's flash does.
      const auto CodeAtZero = [&] {
        if (Sym.st_shndx >= SHN_LORESERVE)
          return false;
        // Without the file's section headers the segment there tells whether
        // it is code or, as in most images, the ELF header.
        if (OwnerSections.empty()) {
          const Segment *Seg = Img.getSegmentFor(0);
          return Seg && Seg->isExecutable() && !Img.isELFHeaderByte(*Seg, 0);
        }
        if (Sym.st_shndx >= Sections.size())
          return false;
        const Elf_Shdr &Section = Sections[Sym.st_shndx];
        return Section.sh_addr == 0 && Section.sh_size != 0 &&
               (Section.sh_flags & llvm::ELF::SHF_ALLOC) &&
               (Section.sh_flags & llvm::ELF::SHF_EXECINSTR);
      };
      if (Value == 0 && Sym.st_value == 0 && !IsRelocatable && !CodeAtZero())
        continue;

      if (Img.Arch == Arch::ARM) {
        const bool IsARMMapping =
            Bind == STB_LOCAL && Type == STT_NOTYPE &&
            (*NameOr == "$a" || NameOr->starts_with("$a."));
        const bool IsThumbMapping =
            Bind == STB_LOCAL && Type == STT_NOTYPE &&
            (*NameOr == "$t" || NameOr->starts_with("$t."));
        const bool IsDataMapping =
            Bind == STB_LOCAL && Type == STT_NOTYPE &&
            (*NameOr == "$d" || NameOr->starts_with("$d."));
        const auto SymbolMode =
            IsThumbMapping || (IsFunction && (Sym.st_value & 1u))
                ? InstructionMode::Thumb
                : InstructionMode::ARM;
        if ((IsFunction || IsARMMapping || IsThumbMapping || IsDataMapping) &&
            Sym.st_shndx < SHN_LORESERVE &&
            Sym.st_shndx < OwnerSections.size()) {
          const Elf_Shdr &Owner = OwnerSections[Sym.st_shndx];
          const va_t OwnerVA =
              sectionVA<ELFT>(IsRelocatable, SecBase, Owner, Sym.st_shndx);
          if ((Owner.sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) ==
                  (SHF_ALLOC | SHF_EXECINSTR) &&
              Value >= OwnerVA && Value - OwnerVA < Owner.sh_size) {
            const unsigned Alignment = IsDataMapping ? 1
                                       : SymbolMode == InstructionMode::Thumb
                                           ? 2
                                           : 4;
            if (Value % Alignment != 0)
              return llvm::make_error<llvm::StringError>(
                  "elf: misaligned ARM/Thumb code-mode symbol",
                  llvm::inconvertibleErrorCode());
            if (IsARMMapping || IsThumbMapping || IsDataMapping) {
              const ARMCodeRegionKind Kind =
                  IsDataMapping    ? ARMCodeRegionKind::Data
                  : IsThumbMapping ? ARMCodeRegionKind::Thumb
                                   : ARMCodeRegionKind::ARM;
              const auto [It, Inserted] = ARMMappingPoints.emplace(
                  std::make_pair(Sym.st_shndx, Value), Kind);
              if (!Inserted && It->second != Kind)
                return llvm::make_error<llvm::StringError>(
                    "elf: conflicting ARM/Thumb mapping symbols",
                    llvm::inconvertibleErrorCode());
            }
            if (!IsDataMapping)
              if (auto Error = RecordARMMode(Value, SymbolMode))
                return Error;
          }
        } else if (OwnerSections.empty() && !IsRelocatable && IsFunction &&
                   Sym.st_shndx < SHN_LORESERVE &&
                   Img.hasExecutableCodeOwnerAt(Value)) {
          // In a sectionless image st_shndx still names the removed table.
          // The defined dynamic function value retains its ARM/Thumb bit;
          // PT_LOAD supplies code ownership, not an invented section index.
          const unsigned Alignment =
              SymbolMode == InstructionMode::Thumb ? 2 : 4;
          if (Value % Alignment != 0)
            return llvm::make_error<llvm::StringError>(
                "elf: misaligned ARM/Thumb code-mode symbol",
                llvm::inconvertibleErrorCode());
          if (auto Error = RecordARMMode(Value, SymbolMode))
            return Error;
        }
      }

      // A mapping marker names nothing; ARM read its mode above.
      if ((Img.Arch == Arch::ARM || Img.Arch == Arch::AArch64) &&
          Bind == STB_LOCAL && Type == STT_NOTYPE &&
          isMappingSymbolName(*NameOr))
        continue;

      if (isPowerPC64ELFv2(Img.Arch) && !IsRelocatable && Type == STT_FUNC &&
          Sym.st_shndx < SHN_LORESERVE && Img.hasExecutableCodeOwnerAt(Value))
        if (auto E =
                recordPPC64ELFv2Entry(Img, Value, Sym.st_size, Sym.st_other))
          return E;
      bool Callable = IsFunction;
      if (Img.Arch == Arch::AArch64 && !IsRelocatable &&
          SH.sh_type == SHT_SYMTAB && Bind == STB_LOCAL && Type == STT_FUNC &&
          Sym.st_size == 8 && Sym.st_shndx < OwnerSections.size()) {
        const auto &Owner = OwnerSections[Sym.st_shndx];
        if (Owner.sh_type == SHT_PROGBITS &&
            (Owner.sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) ==
                (SHF_ALLOC | SHF_EXECINSTR) &&
            isAArch64MemoryPatch(Img, *NameOr, Value, Owner.sh_addr,
                                 Owner.sh_size))
          Callable = false;
      }
      const auto Index = Img.Symbols.size();
      Symbols.add(*NameOr, Value, Sym.st_size, Type, Callable);
      if (Kernel && SH.sh_type == SHT_SYMTAB && Bind == STB_LOCAL &&
          Type == STT_NOTYPE && !Sym.st_size && Value % 4 == 0 &&
          Sym.st_shndx < OwnerSections.size() && Index < Img.Symbols.size()) {
        const auto &Owner = OwnerSections[Sym.st_shndx];
        if (Owner.sh_type == SHT_PROGBITS &&
            (Owner.sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) ==
                (SHF_ALLOC | SHF_EXECINSTR) &&
            Value >= Owner.sh_addr &&
            rangeInBounds(Value - Owner.sh_addr, 8, Owner.sh_size))
          if (unsigned Prefix = linux_arm64::exclusiveWordUse(Img, Value))
            Words.emplace(Value, KernelWord{Index, Sym.st_shndx, Prefix});
      }

      // st_size is an object boundary only for a defined STT_OBJECT whose
      // complete range belongs to one allocated section.  STT_NOTYPE,
      // section symbols, TLS, COMMON, and distances to neighbouring symbols
      // are not interchangeable with a C object extent.
      if (Type == STT_OBJECT && Sym.st_size != 0 &&
          Sym.st_shndx < SHN_LORESERVE && Sym.st_shndx < OwnerSections.size()) {
        const Elf_Shdr &Owner = OwnerSections[Sym.st_shndx];
        const va_t OwnerVA =
            sectionVA<ELFT>(IsRelocatable, SecBase, Owner, Sym.st_shndx);
        if ((Owner.sh_flags & SHF_ALLOC) != 0 &&
            Owner.sh_size <= InvalidVA - OwnerVA &&
            Sym.st_size <= InvalidVA - Value) {
          const va_t OwnerEnd = OwnerVA + Owner.sh_size;
          const va_t ObjectEnd = Value + Sym.st_size;
          if (Value >= OwnerVA && ObjectEnd <= OwnerEnd)
            Img.ExactDataObjects.push_back(ExactDataObjectExtent{
                Value, Sym.st_size, ExactDataObjectEvidence::ELFObjectSymbol,
                ExactDataObjectPrecision::Storage});
        }
      }

      if (Type == STT_GNU_IFUNC)
        Img.recordRuntimeFunction(Value);

      // A linked image's static table names globals other modules cannot
      // bind to; its dynamic table, or an object file's table, names those
      // they can.
      if (IsFunction && (Bind == STB_GLOBAL || Bind == STB_WEAK)) {
        const bool StaticOnly = SH.sh_type == SHT_SYMTAB && !IsRelocatable;
        const auto [Known, Added] =
            ExportKeys.try_emplace({Value, *NameOr}, Img.Exports.size());
        if (Added) {
          Export Exp;
          Exp.Name = NameOr->str();
          Exp.Addr = Value;
          Exp.StaticOnly = StaticOnly;
          Img.Exports.push_back(std::move(Exp));
        } else if (!StaticOnly) {
          Img.Exports[Known->second].StaticOnly = false;
        }
      }
    }
    // The symbol table is unordered. Recheck just the candidate words in
    // one pass, excluding aliases, nested code and overlapping objects.
    if (!Words.empty()) {
      for (const Elf_Sym &Sym : *SymsOr) {
        if (Words.empty())
          break;
        const va_t At = Sym.st_value;
        if (Sym.st_shndx == SHN_UNDEF || Sym.getType() == STT_SECTION ||
            At > Words.rbegin()->first + 4 ||
            (At < Words.begin()->first &&
             Sym.st_size <= Words.begin()->first - At))
          continue;
        const auto Type = Sym.getType();
        auto It = Words.lower_bound(At >= 4 ? At - 4 : 0);
        while (It != Words.end()) {
          const auto Position = It++;
          auto &[Start, Slot] = *Position;
          if (At < Start && Sym.st_size <= Start - At)
            break;
          if (Sym.st_shndx == Slot.Section && At == Start + 4 &&
              Type == STT_FUNC && Sym.st_size >= Slot.Prefix &&
              rangeInBounds(At - OwnerSections[Slot.Section].sh_addr,
                            Sym.st_size, OwnerSections[Slot.Section].sh_size)) {
            Slot.Function = true;
            continue;
          }
          if (Sym.st_shndx == Slot.Section && Type == STT_NOTYPE &&
              Sym.getBinding() == STB_LOCAL && !Sym.st_size) {
            auto Name = Sym.getName(StrTab);
            if (!Name)
              llvm::consumeError(Name.takeError());
            else if (At == Start && *Name == Img.Symbols[Slot.Label].Name)
              continue;
            else if (At == Start &&
                     (*Name == "$d" || Name->starts_with("$d."))) {
              Slot.Data = true;
              continue;
            } else if (At == Start + 4 &&
                       (*Name == "$x" || Name->starts_with("$x."))) {
              Slot.Code = true;
              continue;
            }
          }
          // Discard overlapping candidates as we visit them. Even a
          // malformed table of intersecting functions stays bounded.
          Words.erase(Position);
        }
      }
      for (const auto &[Addr, Slot] : Words)
        if (Slot.Data && Slot.Code && Slot.Function) {
          Img.Symbols[Slot.Label].Size = 4;
          Img.DataInCode.insert(Addr);
        }
    }
    return llvm::Error::success();
  };

  for (const Elf_Shdr &SH : Sections)
    if (auto Error = AddSymbolsFrom(SH))
      return Error;
  if (Img.Arch == Arch::ARM) {
    for (uint32_t Index = 0; Index < OwnerSections.size(); ++Index) {
      const Elf_Shdr &Owner = OwnerSections[Index];
      if ((Owner.sh_flags & (SHF_ALLOC | SHF_EXECINSTR)) !=
              (SHF_ALLOC | SHF_EXECINSTR) ||
          Owner.sh_size == 0)
        continue;
      const va_t Start = sectionVA<ELFT>(IsRelocatable, SecBase, Owner, Index);
      if (Owner.sh_size > InvalidVA - Start)
        return llvm::make_error<llvm::StringError>(
            "elf: ARM code mapping range overflows",
            llvm::inconvertibleErrorCode());
      const va_t End = Start + Owner.sh_size;
      auto Point = ARMMappingPoints.lower_bound({Index, Start});
      while (Point != ARMMappingPoints.end() && Point->first.first == Index) {
        const auto Next = std::next(Point);
        const va_t RegionEnd =
            Next != ARMMappingPoints.end() && Next->first.first == Index
                ? Next->first.second
                : End;
        if (Point->first.second < RegionEnd)
          Img.ARMCodeRegions.push_back(
              {Point->first.second, RegionEnd, Point->second});
        Point = Next;
      }
    }
    std::sort(Img.ARMCodeRegions.begin(), Img.ARMCodeRegions.end(),
              [](const ARMCodeRegion &Left, const ARMCodeRegion &Right) {
                return Left.Start < Right.Start;
              });
    for (size_t Index = 1; Index < Img.ARMCodeRegions.size(); ++Index)
      if (Img.ARMCodeRegions[Index].Start < Img.ARMCodeRegions[Index - 1].End)
        return llvm::make_error<llvm::StringError>(
            "elf: overlapping ARM code mapping regions",
            llvm::inconvertibleErrorCode());
    Img.ARMCodeModeEntries = std::move(ARMCodeModes);
    Img.Mode = ARMMode.value_or(InstructionMode::ARM);
    // A function may stand on what a mapping symbol calls data: instructions
    // that were written as words. Nothing says then how to read them, and
    // the function has no mode. It keeps no other from being read.
    std::vector<va_t> OnData;
    for (const auto &[Address, Mode] : Img.ARMCodeModeEntries) {
      const auto Mapped = Img.instructionModeAt(Address);
      if (Mapped && *Mapped == Mode)
        continue;
      const ARMCodeRegion *Region = Img.armMappingRegionAt(Address);
      if (!Region || Region->Kind != ARMCodeRegionKind::Data)
        return llvm::make_error<llvm::StringError>(
            "elf: conflicting ARM/Thumb instruction modes at one code address",
            llvm::inconvertibleErrorCode());
      OnData.push_back(Address);
    }
    for (const va_t Address : OnData)
      Img.ARMCodeModeEntries.erase(Address);
    if (!OnData.empty())
      Img.addLoadDiagnostic(
          "elf.arm_function_on_data",
          "function symbols on bytes that mapping symbols call data: " +
              std::to_string(OnData.size()) + ", the first at 0x" +
              llvm::utohexstr(OnData.front()));
  }
  return llvm::Error::success();
}

// ===--------------------------------------------------------------------===//
// Explicit template instantiations for ELF32 and ELF64
// ===--------------------------------------------------------------------===//

template llvm::Error buildSections<llvm::object::ELF32LE>(
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, const std::vector<va_t> &, bool, BinaryImage &);

template llvm::Error buildSections<llvm::object::ELF32BE>(
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, const std::vector<va_t> &, bool, BinaryImage &);
template llvm::Error buildSections<llvm::object::ELF64LE>(
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, const std::vector<va_t> &, bool, BinaryImage &);

template llvm::Error buildSections<llvm::object::ELF64BE>(
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, const std::vector<va_t> &, bool, BinaryImage &);

template llvm::Error collectSymbols<llvm::object::ELF32LE>(
    const llvm::object::ELFFile<llvm::object::ELF32LE> &,
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>,
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>, size_t,
    const std::vector<va_t> &, bool, const std::map<std::string, va_t> &,
    BinaryImage &);

template llvm::Error collectSymbols<llvm::object::ELF32BE>(
    const llvm::object::ELFFile<llvm::object::ELF32BE> &,
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>,
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>, size_t,
    const std::vector<va_t> &, bool, const std::map<std::string, va_t> &,
    BinaryImage &);
template llvm::Error collectSymbols<llvm::object::ELF64LE>(
    const llvm::object::ELFFile<llvm::object::ELF64LE> &,
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>,
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>, size_t,
    const std::vector<va_t> &, bool, const std::map<std::string, va_t> &,
    BinaryImage &);

template llvm::Error collectSymbols<llvm::object::ELF64BE>(
    const llvm::object::ELFFile<llvm::object::ELF64BE> &,
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>,
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>, size_t,
    const std::vector<va_t> &, bool, const std::map<std::string, va_t> &,
    BinaryImage &);

} // namespace detail

llvm::Error addLinkedSectionsAndSymbols(llvm::ArrayRef<uint8_t> Bytes,
                                        BinaryImage &Img) {
  using ELFT = llvm::object::ELF32LE;
  auto File = llvm::object::ELFFile<ELFT>::create(llvm::toStringRef(Bytes));
  if (!File)
    return File.takeError();
  auto Sections = File->sections();
  if (!Sections)
    return Sections.takeError();
  if (Sections->empty())
    return llvm::Error::success();
  auto Names = File->getSectionStringTable(*Sections);
  if (!Names)
    return Names.takeError();
  const std::vector<va_t> Stated(Sections->size(), 0);
  if (llvm::Error E = detail::buildSections<ELFT>(
          *Sections, *Names, Bytes.data(), Bytes.size(), Stated,
          /*IsRelocatable=*/false, Img))
    return E;
  return detail::collectSymbols<ELFT>(*File, *Sections, *Sections, Bytes.size(),
                                      Stated, /*IsRelocatable=*/false,
                                      /*CommonSlots=*/{}, Img);
}

} // namespace elf_loader
} // namespace neverd
