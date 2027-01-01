//===- ELFMIPSDynamic.cpp - MIPS dynamic GOT import identities ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// MIPS binds its global GOT suffix in dynamic-symbol order, independently of
/// the PLT relocation table. Decode that ABI-owned mapping in both byte orders.
//===----------------------------------------------------------------------===//

#include "ELFLoaderDetail.h"
#include "ELFMIPSInstructionRelocations.h"
#include "ELFMIPSStaticGOT.h"

#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ELF/ELFProgramMetadata.h"
#include "neverd/loader/ELF/MIPSCodeMode.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/loader/RelocationProvenance.h"
#include "neverd/support/BinaryEncoding.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <type_traits>

namespace neverd {

// The primary GOT starts with the resolver and module tag.
static constexpr unsigned ReservedGOTWords = 2;

std::optional<MIPSLocalGOT> mipsLocalGOT(const BinaryImage &Image) {
  if (!Image.isELF() || !Image.MIPS || !isMIPS(Image.Arch) ||
      Image.IsRelocatable || Image.RuntimeCallablePointerSlots.empty())
    return std::nullopt;
  auto Dynamic = readELFProgramDynamicTable(Image);
  if (!Dynamic) {
    llvm::consumeError(Dynamic.takeError());
    return std::nullopt;
  }
  std::optional<va_t> Base, Count;
  for (const auto &Entry : *Dynamic) {
    if (Entry.Tag == llvm::ELF::DT_PLTGOT) {
      if (Base)
        return std::nullopt;
      Base = Entry.Value;
    } else if (Entry.Tag == llvm::ELF::DT_MIPS_LOCAL_GOTNO) {
      if (Count)
        return std::nullopt;
      Count = Entry.Value;
    }
  }
  const unsigned Width = Image.getPointerSize();
  if (!Base || !Count || *Count <= ReservedGOTWords ||
      (Width != 4 && Width != 8) || *Base % Width ||
      (Image.DynInfo.PltGotAddr && Image.DynInfo.PltGotAddr != *Base) ||
      *Count > (InvalidVA - *Base) / Width ||
      !Image.hasRuntimeCallablePointerSlotAt(
          *Base, RuntimeCallablePointerSlotKind::ELFLazyResolver))
    return std::nullopt;
  const auto *GOT = Image.getSectionFor(*Base);
  if (!GOT || GOT->VA != *Base || GOT->Name != section_names::elf::Got ||
      GOT->Size < *Count * Width || !GOT->isReadable() || GOT->isExecutable() ||
      GOT->Type != llvm::ELF::SHT_PROGBITS)
    return std::nullopt;
  return MIPSLocalGOT{*Base + ReservedGOTWords * Width, *Base + *Count * Width};
}

std::optional<va_t> MIPSLocalGOT::initialDataAddress(
    const BinaryImage &Image, va_t Slot,
    const RelocationProvenanceIndex *Relocations) const {
  const unsigned Width = Image.getPointerSize();
  if (!Width || Slot < Begin || Slot >= End || Width > End - Slot ||
      Slot % Width || !Image.DataPtrRelocSlots.contains(Slot) ||
      Image.CodePtrRelocSlots.contains(Slot) ||
      Image.RelDataPtrRelocSlots.contains(Slot) ||
      Image.RelCodeRelocSlots.contains(Slot) ||
      Image.hasBytePatchIn(Slot, Width) || Image.findImportAt(Slot) ||
      overlapsRuntimeCallablePointerSlot(Image, Slot, Width, Relocations) ||
      hasRelocationProvenanceIn(Image, Slot - std::min<va_t>(Slot, Width - 1),
                                Slot, Relocations) ||
      hasRelocationProvenanceIn(Image, Slot + 1, Slot + Width, Relocations))
    return std::nullopt;
  const auto *Bytes = Image.readVA(Slot, Width);
  const auto Owner = Image.DataPtrRelocTargetOwners.find(Slot);
  if (!Bytes || Owner == Image.DataPtrRelocTargetOwners.end())
    return std::nullopt;
  const auto Address = readPtr(Bytes, Width == 8, archLittleEndian(Image.Arch));
  // A one-past pointer can have the value of the next section's start.
  const auto *Segment = Image.getSegmentFor(Address);
  const auto *Section = Image.getSectionFor(Address);
  if (!Segment || !Segment->contains(Owner->second) ||
      (Section && !Section->contains(Owner->second)))
    return std::nullopt;
  return Address;
}

} // namespace neverd

namespace neverd::elf_loader {
static constexpr uint32_t relativePointerType(unsigned Width) {
  using namespace llvm::ELF;
  return Width == 8 ? R_MIPS_REL32 | (R_MIPS_64 << 8) : R_MIPS_REL32;
}

bool detail::isMIPSRelativePointer(const BinaryImage &Img,
                                   const RelocationEntry &R) {
  // A primary GOT binding uses the same relocation type. Require the
  // loader's evidence for this particular in-place pointer.
  return R.Type == relativePointerType(Img.getPointerSize()) &&
         !R.HasExplicitAddend && R.ELF && !R.ELF->Symbol &&
         R.ELF->Source == ELFRelocationSource::ProgramDynamicTable &&
         (Img.CodePtrRelocSlots.count(R.Address) ||
          Img.DataPtrRelocSlots.count(R.Address));
}

static bool usesPrimarySymbolValue(unsigned Type) {
  return Type == llvm::ELF::STT_OBJECT || Type == llvm::ELF::STT_FUNC;
}

static bool interposableDefinition(unsigned Section, unsigned Binding,
                                   unsigned Visibility) {
  using namespace llvm::ELF;
  return Section != SHN_UNDEF && Section < SHN_LORESERVE &&
         (Binding == STB_GLOBAL || Binding == STB_WEAK) &&
         Visibility == STV_DEFAULT;
}

bool isMIPSRuntimeSymbolPointer(const RelocationEntry &R, unsigned Width) {
  if (R.Type != relativePointerType(Width) || R.HasExplicitAddend || !R.ELF ||
      R.ELF->Source != ELFRelocationSource::ProgramDynamicTable ||
      !R.ELF->Symbol)
    return false;
  const auto &Sym = *R.ELF->Symbol;
  return usesPrimarySymbolValue(Sym.Type) &&
         (!Sym.isDefined() ||
          interposableDefinition(Sym.SectionIndex, Sym.Binding, Sym.Other & 3));
}
} // namespace neverd::elf_loader

namespace neverd::elf_loader::detail {

static void noteLocalGOTPage(BinaryImage &Image, va_t Slot, va_t Value) {
  // Both kinds of primary GOT can hold a rounded page instead of the
  // address of a mapped object. Keep the slot for the GP use proof.
  if (Value && !(Value & 0xffff) && !Image.getSegmentFor(Value))
    Image.MIPS->UnmappedGOTPageSlots.push_back(Slot);
}

template <typename ELFT>
static void
collectStaticGOTPointers(BinaryImage &Img,
                         std::vector<AbsolutePointerRelocation> &Pointers) {
  const auto [Got, Bytes] = staticMIPSGOT(Img);
  constexpr size_t Width = sizeof(typename ELFT::Addr);
  if (!Got || Width != Img.getPointerSize())
    return;
  const bool Little = archLittleEndian(Img.Arch);
  for (size_t Offset = ReservedGOTWords * Width; Offset < Got->Size;
       Offset += Width) {
    const uint64_t Target = readPtr(Bytes + Offset, ELFT::Is64Bits, Little);
    if (Target) {
      Pointers.push_back({Got->VA + Offset, Target});
      noteLocalGOTPage(Img, Got->VA + Offset, Target);
    }
  }
}

// Version requirements are linked lists in PT_LOAD, addressed by PT_DYNAMIC.
// Runtime reconstruction can replace .dynsym and .dynstr's section indices.
using VersionProviders =
    std::map<unsigned, std::pair<llvm::StringRef, llvm::StringRef>>;

static llvm::ArrayRef<uint8_t> fileBackedTail(const BinaryImage &Img,
                                              va_t Addr) {
  const auto *S = Img.getSegmentFor(Addr);
  if (!S || Addr - S->VA >= S->FileSz ||
      !rangeInBounds(S->FileOff, S->FileSz, Img.Raw.size()))
    return {};
  const auto Delta = Addr - S->VA;
  return llvm::ArrayRef<uint8_t>(Img.Raw).slice(S->FileOff + Delta,
                                                S->FileSz - Delta);
}

template <class ELFT>
static bool readVersionProviders(llvm::ArrayRef<uint8_t> Bytes, uint64_t Count,
                                 llvm::StringRef Strings,
                                 VersionProviders &Providers) {
  using namespace llvm::ELF;
  using Need = typename ELFT::Verneed;
  using Aux = typename ELFT::Vernaux;
  uint64_t Pos = 0;
  if (!Count || Count > Bytes.size() / sizeof(Need))
    return false;
  for (uint64_t I = 0; I < Count; ++I) {
    Need N;
    if (!rangeInBounds(Pos, sizeof(N), Bytes.size()))
      return false;
    std::memcpy(&N, Bytes.data() + Pos, sizeof(N));
    if (N.vn_version != VER_NEED_CURRENT || !N.vn_cnt ||
        N.vn_file >= Strings.size() || N.vn_aux < sizeof(N) ||
        (N.vn_next != 0) != (I + 1 < Count) ||
        (N.vn_next && N.vn_next < sizeof(N)) ||
        !rangeInBounds(Pos, N.vn_next, Bytes.size()) ||
        !rangeInBounds(Pos, N.vn_aux, Bytes.size()))
      return false;
    const auto Library = Strings.drop_front(N.vn_file).split('\0').first;
    // vn_next links providers. LLD places their auxiliary records after
    // all provider headers, so vn_next does not bound this auxiliary list.
    uint64_t At = Pos + N.vn_aux;
    for (unsigned J = 0; J < N.vn_cnt; ++J) {
      Aux A;
      if (!rangeInBounds(At, sizeof(A), Bytes.size()))
        return false;
      std::memcpy(&A, Bytes.data() + At, sizeof(A));
      const unsigned Index = A.vna_other & VERSYM_VERSION;
      if (Index <= VER_NDX_GLOBAL || A.vna_name >= Strings.size() ||
          (A.vna_next != 0) != (J + 1 < N.vn_cnt) ||
          (A.vna_next && A.vna_next < sizeof(A)) ||
          !rangeInBounds(At, A.vna_next, Bytes.size()))
        return false;
      const auto Version = Strings.drop_front(A.vna_name).split('\0').first;
      if (A.vna_hash != llvm::object::hashSysV(Version) ||
          !Providers
               .try_emplace(Index, Library,
                            A.vna_flags ? llvm::StringRef{} : Version)
               .second)
        return false;
      At += A.vna_next;
    }
    Pos += N.vn_next;
  }
  return true;
}

// A symbolic REL32 adds the resolved primary GOT value to the original
// word. The glibc loader uses memcpy for this operation, including packed C
// data fields. One initializer cannot describe two overlapping runtime writes.
template <typename ELFT>
static llvm::Error
bindSymbolPointers(BinaryImage &Img, va_t GOT, uint64_t GOTSize,
                   uint64_t FirstSymbol, uint64_t SymbolCount,
                   std::vector<AbsolutePointerRelocation> &Linked) {
  constexpr unsigned Width = sizeof(typename ELFT::Addr);
  llvm::SmallVector<const RelocationEntry *, 0> Fields;
  for (auto &R : Img.Relocations) {
    if (!isMIPSRuntimeSymbolPointer(R, Width))
      continue;
    const auto &Symbol = *R.ELF->Symbol;
    if (Symbol.isFunction() && (!Symbol.Name || Symbol.Name->empty() ||
                                (Symbol.Binding != llvm::ELF::STB_GLOBAL &&
                                 Symbol.Binding != llvm::ELF::STB_WEAK) ||
                                (Symbol.Other & 3) != llvm::ELF::STV_DEFAULT))
      return llvm::createStringError(
          "elf: invalid MIPS external function pointer binding");
    if (R.SymbolIndex < FirstSymbol || R.SymbolIndex >= SymbolCount)
      return llvm::createStringError(
          "elf: MIPS symbol pointer has no primary GOT binding");
    const auto *Storage = Img.getSegmentFor(R.Address);
    const auto *Bytes = Img.readVA(R.Address, Width);
    if (!Storage || !Storage->isWritable() || Storage->isExecutable() || !Bytes)
      return llvm::createStringError(
          "elf: invalid MIPS symbol pointer storage");
    if (R.Address < GOT ? GOT - R.Address < Width : R.Address - GOT < GOTSize)
      return llvm::createStringError(
          "elf: MIPS symbol pointer overlaps the primary GOT");
    using SignedWord = std::conditional_t<ELFT::Is64Bits, int64_t, int32_t>;
    R.Addend = llvm::support::endian::read<SignedWord>(Bytes, ELFT::Endianness);
    Fields.push_back(&R);
  }
  llvm::sort(Fields, [](const auto *L, const auto *R) {
    return L->Address < R->Address;
  });
  const auto Overlaps = [&](va_t Start, uint64_t Size,
                            const RelocationEntry *Self) {
    auto It = llvm::partition_point(Fields, [=](const auto *Field) {
      return Field->Address < Start && Start - Field->Address >= Width;
    });
    if (It != Fields.end() && *It == Self)
      ++It;
    return It != Fields.end() &&
           ((*It)->Address <= Start || (*It)->Address - Start < Size);
  };
  for (const auto &R : Img.Relocations) {
    if (!R.ELF || R.ELF->Source != ELFRelocationSource::ProgramDynamicTable ||
        R.Type == llvm::ELF::R_MIPS_NONE)
      continue;
    const auto Size =
        R.Type == llvm::ELF::R_MIPS_COPY ? R.ELF->Symbol->Size : Width;
    if (Overlaps(R.Address, Size, &R))
      return llvm::createStringError(
          "elf: overlapping MIPS runtime symbol pointer writes");
  }
  // --emit-relocs may also retain the static initializer. Its encoded addend
  // alone cannot establish a local target once the dynamic loader binds it.
  llvm::erase_if(Linked, [&](const auto &P) {
    return Overlaps(P.SlotVA, Width, nullptr);
  });
  return llvm::Error::success();
}

template <typename ELFT>
llvm::Error collectMIPSDynamicGOT(const llvm::object::ELFFile<ELFT> &ELF,
                                  llvm::ArrayRef<typename ELFT::Shdr> Sections,
                                  BinaryImage &Img) {
  using namespace llvm::ELF;
  // Runtime relocation admission is separate from the linker's retained
  // --emit-relocs records: those describe bytes already fixed in an ET_EXEC.
  std::vector<AbsolutePointerRelocation> LinkedPointers;
  llvm::SmallVector<va_t, 0> TLSSlots;
  auto Dynamic = readELFProgramDynamicTable(Img);
  if (!Dynamic)
    return Dynamic.takeError();
  std::map<int64_t, uint64_t> Tags;
  for (const auto &Entry : *Dynamic)
    Tags[Entry.Tag] = Entry.Value;
  const auto HasFlag = [&](int64_t Tag, uint64_t Mask) {
    const auto It = Tags.find(Tag);
    return It != Tags.end() && (It->second & Mask);
  };
  const bool CanPreempt =
      ELF.getHeader().e_type == ET_DYN && !Tags.contains(DT_SYMBOLIC) &&
      !HasFlag(DT_FLAGS, DF_SYMBOLIC) && !HasFlag(DT_FLAGS_1, DF_1_PIE);
  const auto BindsByName = [&](const auto &Sym) {
    return Sym.st_shndx == SHN_UNDEF ||
           (CanPreempt && interposableDefinition(Sym.st_shndx, Sym.getBinding(),
                                                 Sym.getVisibility()));
  };
  bool HasSymbolPointers = false;
  for (const auto &Section : Sections) {
    const bool Runtime = Section.sh_flags & SHF_ALLOC;
    if (Runtime &&
        (Section.sh_type == SHT_RELR || Section.sh_type == SHT_ANDROID_REL ||
         Section.sh_type == SHT_ANDROID_RELA))
      return llvm::createStringError(
          llvm::inconvertibleErrorCode(),
          "elf: unsupported MIPS packed relocation table");
    if (Section.sh_type != SHT_REL && Section.sh_type != SHT_RELA)
      continue;
    llvm::ArrayRef<typename ELFT::Sym> Symbols;
    if (Runtime && Section.sh_link < Sections.size()) {
      auto Entries = ELF.symbols(&Sections[Section.sh_link]);
      if (!Entries)
        return Entries.takeError();
      Symbols = *Entries;
    }
    const auto Check = [&](auto Entries) -> llvm::Error {
      if (!Entries)
        return Entries.takeError();
      for (const auto &Entry : *Entries) {
        const auto Type = Entry.getType(ELF.isMips64EL());
        const auto Index = Entry.getSymbol(ELF.isMips64EL());
        // With symbol zero the dynamic linker adds only the image load bias
        // to the in-place pointer. NeverD maps at the ELF's link addresses.
        // n64 encodes the same operation at pointer width with a second type.
        constexpr unsigned Relative =
            relativePointerType(sizeof(typename ELFT::Addr));
        if (Runtime && Section.sh_type == SHT_REL && !Index &&
            Type == Relative) {
          typename ELFT::Addr Target;
          const uint8_t *Bytes = Img.readVA(Entry.r_offset, sizeof(Target));
          if (!Bytes)
            return llvm::createStringError(
                "elf: unmapped MIPS relative relocation");
          std::memcpy(&Target, Bytes, sizeof(Target));
          LinkedPointers.push_back({Entry.r_offset, Target});
          continue;
        }
        if (Runtime && Section.sh_type == SHT_REL && Type == Relative &&
            Index && Index < Symbols.size() &&
            Sections[Section.sh_link].sh_type == SHT_DYNSYM &&
            BindsByName(Symbols[Index]) &&
            usesPrimarySymbolValue(Symbols[Index].getType())) {
          HasSymbolPointers = true;
          continue;
        }
        if constexpr (ELFT::Is64Bits)
          if ((Type & 0xffffff00u) &&
              (Runtime || Section.sh_type != SHT_RELA ||
               Section.sh_info >= Sections.size() ||
               !(Sections[Section.sh_info].sh_flags & SHF_EXECINSTR) ||
               !mipsPackedGPDisplacement(Type)))
            return llvm::createStringError(
                llvm::inconvertibleErrorCode(),
                "elf: packed MIPS64 relocations are not supported");
        if (!Runtime) {
          // A retained pointer relocation proves that this linked word is an
          // address, without reapplying its already-consumed linker addend.
          if (Type == (ELFT::Is64Bits ? R_MIPS_64 : R_MIPS_32)) {
            constexpr unsigned Width = sizeof(typename ELFT::Addr);
            if (const uint8_t *Bytes = Img.readVA(Entry.r_offset, Width)) {
              typename ELFT::Addr Target;
              std::memcpy(&Target, Bytes, Width);
              LinkedPointers.push_back({Entry.r_offset, Target});
            }
          }
          continue;
        }
        if (Type == R_MIPS_NONE)
          continue;
        // glibc fills these cells with a module ID or a TLS offset. The
        // relocation record owns that runtime write, including its addend.
        constexpr unsigned ModuleID =
            ELFT::Is64Bits ? R_MIPS_TLS_DTPMOD64 : R_MIPS_TLS_DTPMOD32;
        constexpr unsigned ModuleOffset =
            ELFT::Is64Bits ? R_MIPS_TLS_DTPREL64 : R_MIPS_TLS_DTPREL32;
        constexpr unsigned ThreadOffset =
            ELFT::Is64Bits ? R_MIPS_TLS_TPREL64 : R_MIPS_TLS_TPREL32;
        if (Type == ModuleID || Type == ModuleOffset || Type == ThreadOffset) {
          if (Index && (Index >= Symbols.size() ||
                        Sections[Section.sh_link].sh_type != SHT_DYNSYM ||
                        Symbols[Index].getType() != STT_TLS))
            return llvm::createStringError(
                "elf: invalid MIPS runtime relocation symbol for TLS");
          constexpr size_t Width = sizeof(typename ELFT::Addr);
          const auto *Storage = Img.getSegmentFor(Entry.r_offset);
          if (!Storage || !Storage->isWritable() || Entry.r_offset % Width ||
              !rangeInBounds(Entry.r_offset - Storage->VA, Width,
                             Storage->Size))
            return llvm::createStringError("elf: invalid MIPS TLS slot");
          TLSSlots.push_back(Entry.r_offset);
          continue;
        }
        if (!Index || Index >= Symbols.size())
          return llvm::createStringError(
              llvm::inconvertibleErrorCode(),
              "elf: invalid MIPS runtime relocation symbol");
        const auto &Symbol = Symbols[Index];
        const bool Import = Symbol.st_shndx == SHN_UNDEF;
        if ((Type == R_MIPS_JUMP_SLOT || Type == R_MIPS_GLOB_DAT) && Import &&
            (Symbol.getType() == STT_FUNC || Symbol.getType() == STT_NOTYPE)) {
          if constexpr (std::is_same_v<std::remove_cvref_t<decltype(Entry)>,
                                       typename ELFT::Rela>)
            if (Entry.r_addend != 0)
              return llvm::createStringError(
                  llvm::inconvertibleErrorCode(),
                  "elf: unsupported MIPS import addend");
          continue;
        }
        if (Type == R_MIPS_COPY && !Import && Symbol.getType() == STT_OBJECT &&
            (Symbol.st_size == 1 || Symbol.st_size == 2 ||
             Symbol.st_size == 4 || Symbol.st_size == 8) &&
            Symbol.st_value == Entry.r_offset &&
            Img.readVA(Entry.r_offset, Symbol.st_size)) {
          const auto Strings = getLinkedStringTable<ELFT>(
              ELF, Sections, Sections[Section.sh_link]);
          auto Name = Symbol.getName(Strings);
          if (!Name)
            return Name.takeError();
          if (!Name->empty())
            continue;
        }
        return llvm::createStringError(
            llvm::inconvertibleErrorCode(),
            "elf: unsupported MIPS runtime relocation %u", Type);
      }
      return llvm::Error::success();
    };
    if (Section.sh_type == SHT_REL) {
      if (auto Error = Check(ELF.rels(Section)))
        return Error;
    } else if (auto Error = Check(ELF.relas(Section)))
      return Error;
  }
  if (Dynamic->empty() && Img.MIPS && Img.MIPS->PICGP)
    collectStaticGOTPointers<ELFT>(Img, LinkedPointers);
  const auto Fail = [](const char *Reason) {
    return llvm::createStringError(llvm::inconvertibleErrorCode(),
                                   "elf: MIPS GOT %s", Reason);
  };
  const auto GOT = Tags.find(DT_PLTGOT);
  if (GOT == Tags.end()) {
    if (HasSymbolPointers)
      return Fail("is missing for an external symbol pointer");
    recordAbsolutePointerRelocations(Img, LinkedPointers);
    return llvm::Error::success();
  }
  const auto Local = Tags.find(DT_MIPS_LOCAL_GOTNO);
  const auto First = Tags.find(DT_MIPS_GOTSYM);
  const auto Total = Tags.find(DT_MIPS_SYMTABNO);
  if (Local == Tags.end() || First == Tags.end() || Total == Tags.end() ||
      Local->second < ReservedGOTWords || First->second > Total->second)
    return Fail("has incomplete or inconsistent dynamic tags");
  constexpr uint64_t Width = sizeof(typename ELFT::Addr);
  const uint64_t Globals = Total->second - First->second;
  if (Local->second > InvalidVA / Width ||
      Globals > InvalidVA / Width - Local->second)
    return Fail("extent overflows the address space");
  // A linked GOT can end in the zero-filled tail of PT_LOAD. Those bytes
  // are defined by ELF just like file bytes (the dynamic linker fills its
  // reserved resolver cells at runtime).
  const uint64_t Size = (Local->second + Globals) * Width;
  const auto *Owner = Img.getSegmentFor(GOT->second);
  const uint8_t *Bytes = Img.readVA(GOT->second, Size);
  if (!Owner || !rangeInBounds(GOT->second - Owner->VA, Size, Owner->Size) ||
      !Bytes)
    return Fail("is not mapped");
  if (HasSymbolPointers)
    if (auto E = bindSymbolPointers<ELFT>(Img, GOT->second, Size, First->second,
                                          Total->second, LinkedPointers))
      return E;
  recordAbsolutePointerRelocations(Img, LinkedPointers);
  // The primary local and global GOT entries have address or binding
  // semantics. LLD places TLS descriptors after that part of the table.
  for (va_t Slot : TLSSlots)
    if (Slot >= GOT->second && Slot - GOT->second < Size)
      return Fail("overlaps a TLS slot");
  Img.recordRuntimeCallablePointerSlot(
      GOT->second, RuntimeCallablePointerSlotKind::ELFLazyResolver);
  if (const auto PLT = Tags.find(DT_MIPS_PLTGOT); PLT != Tags.end())
    Img.recordRuntimeCallablePointerSlot(
        PLT->second, RuntimeCallablePointerSlotKind::ELFLazyResolver);

  // The first two cells are the runtime resolver and module tag. Local cells
  // after them are link-time addresses rebased by the object's load bias,
  // which is zero in NeverD's linked-image model.
  std::vector<AbsolutePointerRelocation> Pointers;
  for (uint64_t I = ReservedGOTWords; I < Local->second; ++I) {
    typename ELFT::Addr Value;
    std::memcpy(&Value, Bytes + I * Width, Width);
    Pointers.push_back({GOT->second + I * Width, Value});
    noteLocalGOTPage(Img, GOT->second + I * Width, Value);
  }
  recordAbsolutePointerRelocations(Img, Pointers);
  if (!Globals)
    return llvm::Error::success();
  const typename ELFT::Shdr *Symbols = nullptr;
  for (const auto &Section : Sections)
    if (Section.sh_type == SHT_DYNSYM)
      Symbols = &Section;
  if (!Symbols)
    return Fail("has no dynamic symbol table");
  const auto Strings = getLinkedStringTable<ELFT>(ELF, Sections, *Symbols);
  auto Entries = ELF.symbols(Symbols);
  if (!Entries)
    return Entries.takeError();
  if (Entries->size() != Total->second || Strings.empty())
    return Fail("symbol extent or string table is inconsistent");
  llvm::ArrayRef<uint8_t> Versions;
  VersionProviders Providers;
  if (isMIPSN32(Img.Arch) && Img.MIPS && Tags.contains(DT_VERSYM) &&
      Tags.contains(DT_VERNEED) && Tags.contains(DT_VERNEEDNUM)) {
    // The reconstructed dynamic symbol and string tables belong to these tags.
    const auto *StrTab = getShdr<ELFT>(Sections, Symbols->sh_link);
    if (!StrTab || !Tags.contains(DT_SYMTAB) ||
        Tags.at(DT_SYMTAB) != Symbols->sh_addr || !Tags.contains(DT_SYMENT) ||
        Tags.at(DT_SYMENT) != sizeof(typename ELFT::Sym) ||
        !Tags.contains(DT_STRTAB) || Tags.at(DT_STRTAB) != StrTab->sh_addr ||
        !Tags.contains(DT_STRSZ) || Tags.at(DT_STRSZ) != Strings.size())
      return Fail("has inconsistent versioned symbol tables");
    auto Indices = fileBackedTail(Img, Tags.at(DT_VERSYM));
    if (Entries->size() > Indices.size() / sizeof(typename ELFT::Versym) ||
        !readVersionProviders<ELFT>(fileBackedTail(Img, Tags.at(DT_VERNEED)),
                                    Tags.at(DT_VERNEEDNUM), Strings, Providers))
      return Fail("has invalid version requirements");
    Versions =
        Indices.take_front(Entries->size() * sizeof(typename ELFT::Versym));
  }
  for (uint64_t I = First->second; I < Total->second; ++I) {
    const auto &Symbol = (*Entries)[I];
    const va_t Slot = GOT->second + (Local->second + I - First->second) * Width;
    if (Symbol.st_shndx != SHN_UNDEF) {
      typename ELFT::Addr Value;
      std::memcpy(&Value, Bytes + (Local->second + I - First->second) * Width,
                  Width);
      // st_other owns a defined function's encoding; st_value may be even
      // while its GOT cell contains the serialized callable tag. Data symbols
      // retain their literal address, even when they overlap executable bytes.
      uint64_t Expected = Symbol.st_value;
      if (Symbol.getType() == STT_FUNC &&
          Img.Mode == InstructionMode::MixedMIPS) {
        const va_t Address = normalizeCodeAddress(Expected, Img.Arch, Img.Mode);
        const auto Mode = Img.instructionModeAt(Address);
        if (!Mode)
          return Fail("defined function has no instruction mode");
        Expected = serializeCodePointer(Address, Img.Arch, *Mode);
      }
      if (Symbol.getType() == STT_TLS || Symbol.getType() == STT_GNU_IFUNC ||
          uint64_t(Value) != Expected)
        return Fail("requires unsupported runtime symbol resolution");
      if (!usesPrimarySymbolValue(Symbol.getType()) || !BindsByName(Symbol)) {
        recordAbsolutePointerRelocation(Img, Slot, Value);
        continue;
      }
      // The file holds this definition as a fallback. The dynamic linker can
      // select the executable's definition instead, even for a strong symbol.
      // A defined function is neither an import nor a fixed local call target.
      if (Symbol.getType() == STT_FUNC)
        continue;
    }
    if (Symbol.getType() != STT_FUNC && Symbol.getType() != STT_NOTYPE &&
        Symbol.getType() != STT_OBJECT)
      return Fail("requires an unsupported imported symbol type");
    auto Name = Symbol.getName(Strings);
    if (!Name)
      return Name.takeError();
    if (Symbol.getType() == STT_OBJECT) {
      const auto Binding = Symbol.getBinding();
      if ((Binding != STB_GLOBAL && Binding != STB_WEAK) ||
          Symbol.getVisibility() != STV_DEFAULT ||
          !Img.isValidImportStorageSlot(Slot, *Name))
        return Fail("has an invalid external object binding");
      if (Img.ImportStorageSlots.contains(Slot) ||
          Img.ConflictingImportStorageSlots.contains(Slot) ||
          Img.DataPtrRelocSlots.contains(Slot) ||
          Img.CodePtrRelocSlots.contains(Slot))
        return Fail("has a conflicting object cell");
      Img.MIPS->GOTDataBindings.push_back(
          {Slot, Name->str(),
           Binding == STB_WEAK && Symbol.st_shndx == SHN_UNDEF});
      continue;
    }
    if (Name->empty())
      continue;
    if (!Img.recordImportStorageSlot(Slot, *Name, 0,
                                     ImportStorageEvidence::LoaderBind))
      return Fail("has a conflicting import cell");
    Import Imported;
    Imported.Name = Name->str();
    Imported.Module = kExternModule.str();
    if (!Versions.empty() && Symbol.getType() == STT_FUNC &&
        Symbol.getBinding() == STB_GLOBAL &&
        Symbol.getVisibility() == STV_DEFAULT) {
      typename ELFT::Versym V;
      std::memcpy(&V, Versions.data() + I * sizeof(V), sizeof(V));
      const auto It = Providers.find(V.vs_index);
      if (It != Providers.end() && !It->second.second.empty())
        Img.MIPS->RequiredImportVersions.emplace(
            Slot, MIPSImageMetadata::ImportVersion{It->second.first.str(),
                                                   It->second.second.str()});
    }
    Imported.IATAddr = Slot;
    Img.Imports.push_back(std::move(Imported));
  }
  return llvm::Error::success();
}

#define INSTANTIATE(ELFT)                                                      \
  template llvm::Error collectMIPSDynamicGOT<llvm::object::ELFT>(              \
      const llvm::object::ELFFile<llvm::object::ELFT> &,                       \
      llvm::ArrayRef<llvm::object::ELFT::Shdr>, BinaryImage &);
INSTANTIATE(ELF32LE)
INSTANTIATE(ELF32BE)
INSTANTIATE(ELF64LE)
INSTANTIATE(ELF64BE)
#undef INSTANTIATE

} // namespace neverd::elf_loader::detail
