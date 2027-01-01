//===- ELFLoaderUtils.cpp - ELF loader helpers --------------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/ELF/ELFLoaderUtils.h"

#include "ELFLoaderDetail.h"

#include "neverd/loader/ExecutableCodeOwnerIndex.h"
#include "neverd/loader/FunctionDiscovery.h"
#include "neverd/object/ELFLayout.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/bit.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELF.h"
#include "llvm/Support/Debug.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <set>

#define DEBUG_TYPE "neverd-elf-loader"

namespace neverd {
namespace elf_loader {

using namespace llvm::ELF;

namespace {

std::optional<va_t> normalizeELFFunctionAddress(va_t Addr,
                                                const BinaryImage &Img) {
  if (isPowerPC64ELFv1(Img.Arch)) {
    auto It = Img.PPC64Descriptors.find(Addr);
    if (It != Img.PPC64Descriptors.end())
      return It->second.Entry;
    return std::nullopt;
  }
  return Img.Arch == Arch::ARM ? clearThumbBit(Addr)
                               : normalizeCodeAddress(Addr, Img.Arch, Img.Mode);
}

/// The DT_PLTGOT slots the psABI gives the dynamic linker: their callers
/// call what it writes there, whatever the file holds.
void recordLazyBindingSlots(uint64_t PltGot, unsigned PointerSize,
                            BinaryImage &Img) {
#define NEVERD_ELF_LAZY_RESOLVER_SLOT(Target, Index)                           \
  if (Img.Arch == Arch::Target)                                                \
    Img.recordRuntimeCallablePointerSlot(                                      \
        PltGot + Index * PointerSize,                                          \
        RuntimeCallablePointerSlotKind::ELFLazyResolver);
#include "ELFLazyBinding.def"
}

bool isIRelativeRelocation(uint32_t Type, Arch TargetArch) {
#define NEVERD_ELF_IRELATIVE(Target, Kind)                                     \
  if (TargetArch == Arch::Target && Type == Kind)                              \
    return true;
#include "ELFDynamicRelocations.def"
  return false;
}

/// Value of an ARM data-processing instruction's modified immediate: an
/// eight-bit constant rotated right by twice its four-bit rotation field.
uint32_t armModifiedImmediate(uint32_t Insn) {
  return llvm::rotr(branch::ArmModifiedImm8.extract(Insn),
                    2 * branch::ArmModifiedRotation.extract(Insn));
}

/// The GOT cell a standard ARM PLT veneer at \p VA loads its target from, or
/// nullopt when the three instructions there are not one.
///
/// Every ARM ELF PLT entry has the same shape, because the linker writes it:
/// two `add`s build the distance from `pc` to the cell and an `ldr` branches
/// through it.  The middle `add` is omitted when the distance is small enough
/// to need only one, so both lengths are accepted.
///
///     add ip, pc, #hi        e28fcXYZ
///     add ip, ip, #mid       e28ccXYZ   (optional)
///     ldr pc, [ip, #lo]!     e5bcfXYZ
std::optional<va_t> armPLTVeneerTarget(const uint8_t *Bytes, size_t Available,
                                       va_t VA) {
  constexpr size_t Word = branch::ArmInstructionBytes;
  if (Available < 2 * Word)
    return std::nullopt;
  const uint32_t First = readLE<uint32_t>(Bytes);
  if (!branch::ArmAddIPPCImmediate.matches(First))
    return std::nullopt;

  uint64_t Offset = armModifiedImmediate(First);
  size_t Consumed = Word;
  const uint32_t Second = readLE<uint32_t>(Bytes + Word);
  if (branch::ArmAddIPIPImmediate.matches(Second)) {
    if (Available < 3 * Word)
      return std::nullopt;
    Offset += armModifiedImmediate(Second);
    Consumed = 2 * Word;
  }
  const uint32_t Last = readLE<uint32_t>(Bytes + Consumed);
  if (!branch::ArmLoadPCFromIPPreIndexed.matches(Last))
    return std::nullopt;
  // The load's own displacement is a plain twelve-bit immediate rather than a
  // modified one, and the pre-indexed form adds it before the load.
  Offset += branch::ArmLoadImm12.extract(Last);
  // `pc` reads as the address of the instruction plus two instructions.
  return static_cast<va_t>((VA + arm::kPCBias + Offset) & 0xFFFFFFFFull);
}

} // anonymous namespace

std::map<va_t, size_t> findARMPLTVeneers(const BinaryImage &Img) {
  std::map<va_t, size_t> Veneers;
  if (Img.Arch != Arch::ARM || Img.Imports.empty())
    return Veneers;

  std::map<va_t, size_t> CellOwners;
  for (size_t I = 0; I < Img.Imports.size(); ++I)
    if (Img.Imports[I].IATAddr != 0)
      CellOwners.try_emplace(Img.Imports[I].IATAddr, I);
  if (CellOwners.empty())
    return Veneers;

  for (const Section &Sec : Img.Sections) {
    llvm::StringRef Name(Sec.Name);
    if (Name != section_names::elf::Plt && Name != section_names::elf::Iplt &&
        !Name.starts_with(section_names::elf::PltPrefix))
      continue;
    if (Sec.Size == 0 || Sec.Size > std::numeric_limits<size_t>::max())
      continue;
    const size_t Size = static_cast<size_t>(Sec.Size);
    const uint8_t *Bytes =
        !Sec.Data.empty() ? Sec.Data.data() : Img.readVA(Sec.VA, Size);
    if (!Bytes)
      continue;
    const size_t Available =
        !Sec.Data.empty() ? std::min<size_t>(Sec.Data.size(), Size) : Size;

    // Every entry is word-aligned, and the header the linker puts first is
    // not an entry.  Stepping a word at a time rather than an entry at a time
    // costs nothing and does not have to know how long the header was.
    for (size_t Offset = 0; Offset + 8 <= Available; Offset += 4) {
      const va_t VA = static_cast<va_t>(Sec.VA + Offset);
      std::optional<va_t> Cell =
          armPLTVeneerTarget(Bytes + Offset, Available - Offset, VA);
      if (!Cell)
        continue;
      auto Owner = CellOwners.find(*Cell);
      if (Owner != CellOwners.end())
        Veneers.try_emplace(VA, Owner->second);
    }
  }
  return Veneers;
}

size_t recordARMPLTVeneers(BinaryImage &Img) {
  // A mixed ARM/Thumb image pairs its veneers too: the PLT is ARM code
  // whatever the rest is, findARMPLTVeneers reads only ARM encodings, and a
  // stub's import identity does not depend on the callers' instruction set.
  size_t Paired = 0;
  for (const auto &[VA, Import] : findARMPLTVeneers(Img))
    if (Img.recordImportStub(VA, Import))
      ++Paired;
  LLVM_DEBUG(llvm::dbgs() << "elf: paired " << Paired
                          << " ARM PLT veneers with their imports\n");
  return Paired;
}

void recordRuntimePointerArray(va_t Addr, uint64_t Size, std::vector<va_t> &Out,
                               BinaryImage &Img) {
  const uint32_t PtrSize = Img.getPointerSize();
  if (Size < PtrSize)
    return;

  const Segment *Seg = Img.getSegmentFor(Addr);
  if (!Seg || !Seg->isReadable())
    return;
  size_t Offset = static_cast<size_t>(Addr - Seg->VA);
  if (Offset >= Seg->Data.size())
    return;

  uint64_t Count = Size / PtrSize;
  Count = std::min<uint64_t>(Count, (Seg->Data.size() - Offset) / PtrSize);
  for (uint64_t I = 0; I < Count; ++I) {
    if (I > (InvalidVA - Addr) / PtrSize)
      break;
    const uint8_t *P = Img.readVA(Addr + I * PtrSize, PtrSize);
    if (!P)
      break;
    va_t Target = static_cast<va_t>(
        readPtr(P, Img.is64Bit(), archLittleEndian(Img.Arch)));
    if (Target == 0)
      continue;
    recordARMCodePointerMode(Img, Target, ARMCodePointerUse::Called);
    auto Code = normalizeELFFunctionAddress(Target, Img);
    if (!Code || !Img.recordRuntimeFunction(*Code))
      continue;
    if (std::find(Out.begin(), Out.end(), *Code) == Out.end())
      Out.push_back(*Code);
  }
}

RuntimeArray runtimeArrayOf(const Section &Sec) {
  if (Sec.Type == SHT_PREINIT_ARRAY ||
      Sec.Name == section_names::elf::PreinitArray)
    return RuntimeArray::Preinit;
  if (Sec.Type == SHT_INIT_ARRAY || Sec.Name == section_names::elf::InitArray ||
      Sec.Name == section_names::elf::Ctors)
    return RuntimeArray::Init;
  if (Sec.Type == SHT_FINI_ARRAY || Sec.Name == section_names::elf::FiniArray ||
      Sec.Name == section_names::elf::Dtors)
    return RuntimeArray::Fini;
  return RuntimeArray::None;
}

void parseRuntimeSections(BinaryImage &Img) {
  for (const Section &Sec : Img.Sections)
    switch (runtimeArrayOf(Sec)) {
    case RuntimeArray::None:
      break;
    case RuntimeArray::Preinit:
      recordRuntimePointerArray(Sec.VA, Sec.Size, Img.DynInfo.PreinitArray,
                                Img);
      break;
    case RuntimeArray::Init:
      recordRuntimePointerArray(Sec.VA, Sec.Size, Img.DynInfo.InitArray, Img);
      break;
    case RuntimeArray::Fini:
      recordRuntimePointerArray(Sec.VA, Sec.Size, Img.DynInfo.FiniArray, Img);
      break;
    }
}

bool isELFSlotBinding(Arch Target, uint32_t RelocType) {
#define NEVERD_ELF_SLOT_BINDING(TargetArch, Kind)                              \
  if (Target == Arch::TargetArch && RelocType == Kind)                         \
    return true;
#include "ELFDynamicRelocations.def"
  return false;
}

bool recordImportSlotBinding(uint32_t RelocType, va_t Slot,
                             llvm::StringRef Symbol, bool Undefined,
                             int64_t Addend, BinaryImage &Img) {
  if (!Undefined || Symbol.empty() || !isELFSlotBinding(Img.Arch, RelocType))
    return false;
  return Img.recordImportStorageSlot(Slot, Symbol, Addend,
                                     ImportStorageEvidence::LoaderBind);
}

bool isELFEagerFunctionSlot(Arch Target, uint32_t RelocType) {
#define NEVERD_ELF_EAGER_FUNCTION_SLOT(TargetArch, Kind)                       \
  if (Target == Arch::TargetArch && RelocType == Kind)                         \
    return true;
#include "ELFDynamicRelocations.def"
  return false;
}

size_t recordBoundFunctionImports(BinaryImage &Img) {
  // What each bound slot is bound to: one name, or names that disagree.
  std::map<va_t, llvm::StringRef> Bound;
  std::set<va_t> Disagreeing;
  for (const RelocationEntry &R : Img.Relocations) {
    if (!R.ELF || !isELFSlotBinding(Img.Arch, R.Type))
      continue;
    const auto [Slot, Fresh] = Bound.try_emplace(R.Address, R.SymbolName);
    if (!Fresh && Slot->second != R.SymbolName)
      Disagreeing.insert(R.Address);
  }
  std::set<va_t> Owned;
  for (const Import &Imp : Img.Imports)
    if (Imp.IATAddr)
      Owned.insert(Imp.IATAddr);
  std::vector<Import> Added;
  for (const RelocationEntry &R : Img.Relocations) {
    if (!R.ELF || !R.ELF->Symbol || R.SymbolName.empty() ||
        R.ELF->Symbol->isDefined() || !R.ELF->Symbol->isFunction() ||
        (R.HasExplicitAddend && R.Addend != 0) ||
        !isELFEagerFunctionSlot(Img.Arch, R.Type) ||
        Disagreeing.count(R.Address) ||
        Img.ConflictingImportStorageSlots.count(R.Address) ||
        !Owned.insert(R.Address).second)
      continue;
    Import Imp;
    Imp.Module = kExternModule.str();
    Imp.Name = R.SymbolName;
    Imp.IATAddr = R.Address;
    Added.push_back(std::move(Imp));
  }
  Img.Imports.insert(Img.Imports.end(), Added.begin(), Added.end());
  return Added.size();
}

bool recordIRelativeResolver(uint32_t RelocType, va_t Slot,
                             std::optional<int64_t> Addend, BinaryImage &Img) {
  if (!isIRelativeRelocation(RelocType, Img.Arch))
    return false;

  va_t Resolver = 0;
  if (Addend) {
    if (*Addend < 0)
      return false;
    Resolver = static_cast<va_t>(*Addend);
  } else {
    const uint8_t *P = Img.readVA(Slot, Img.getPointerSize());
    if (!P)
      return false;
    Resolver = static_cast<va_t>(
        readPtr(P, Img.is64Bit(), archLittleEndian(Img.Arch)));
  }
  auto Code = normalizeELFFunctionAddress(Resolver, Img);
  return Code && Img.recordRuntimeFunction(*Code);
}

bool recordRuntimeCallableRelocation(uint32_t RelocType, va_t Slot,
                                     BinaryImage &Img) {
  if (isIRelativeRelocation(RelocType, Img.Arch))
    return Img.IndirectFunctionSlots.insert(Slot).second;
#define NEVERD_ELF_TLS_DESCRIPTOR(Target, Kind)                                \
  if (Img.Arch == Arch::Target && RelocType == Kind)                           \
    return Img.recordRuntimeCallablePointerSlot(                               \
        Slot, RuntimeCallablePointerSlotKind::ELFTLSDescriptor);
#include "ELFDynamicRelocations.def"
  return false;
}

bool isRelativeRelocation(Arch Target, uint32_t RelocType) {
#define NEVERD_ELF_RELATIVE(TargetArch, Kind)                                  \
  if (Target == Arch::TargetArch && RelocType == Kind)                         \
    return true;
#include "ELFDynamicRelocations.def"
  return false;
}

bool isImageRelativePointer(const BinaryImage &Img, const RelocationEntry &R) {
  if (R.SymbolIndex || Img.IsRelocatable)
    return false;
  if (isMIPS(Img.Arch))
    return detail::isMIPSRelativePointer(Img, R);
  return isRelativeRelocation(Img.Arch, R.Type);
}

void recordConstantCodeSlots(BinaryImage &Img) {
  if (Img.IsRelocatable)
    return;
  // A slot that another relocation also names, one by symbol in particular,
  // holds whatever the dynamic linker binds there last.
  std::map<va_t, unsigned> Relocations;
  for (const RelocationEntry &Relocation : Img.Relocations)
    ++Relocations[Relocation.Address];
  const unsigned Width = Img.getPointerSize();
  std::optional<ExecutableCodeOwnerIndex> Owners;
  bool CanReuseOwners = false;
  for (const RelocationEntry &Relocation : Img.Relocations) {
    const va_t Slot = Relocation.Address;
    if (!isImageRelativePointer(Img, Relocation) || Relocations[Slot] != 1 ||
        !Img.readOnlyAfterRelocations(Slot, Width))
      continue;
    // The loader initialized the pointer or verified its linked value.
    const uint8_t *Bytes = Img.readVA(Slot, Width);
    if (!Bytes)
      continue;
    const va_t Target = normalizeCodeAddress(
        static_cast<va_t>(
            readPtr(Bytes, Img.is64Bit(), archLittleEndian(Img.Arch))),
        Img.Arch, Img.Mode);
    // Only the slot output changes in this loop; code-ownership metadata is
    // fixed. Index repeated x86-64 lookups, leaving a single lookup live.
    if (CanReuseOwners && !Owners)
      Owners.emplace(Img);
    if (Img.hasAuthenticatedFunctionEntryAt(Target,
                                            Owners ? &*Owners : nullptr))
      Img.ConstantCodeSlots.emplace(Slot, Target);
    CanReuseOwners = Img.Arch == Arch::X64;
  }
}

bool isAbsoluteSymbolRelocation(Arch Target, uint32_t Type) {
#define NEVERD_ELF_ABSOLUTE_SYMBOL(ISA, Reloc)                                 \
  if (Target == Arch::ISA && Type == llvm::ELF::Reloc)                         \
    return true;
#include "ELFDynamicRelocations.def"
  return false;
}

std::optional<uint64_t> symbolRelocationValue(Arch Target, uint32_t RelocType,
                                              uint64_t SymbolVA,
                                              int64_t Addend) {
#define NEVERD_ELF_SYMBOL_VALUE(TargetArch, Kind, AddsAddend)                  \
  if (Target == Arch::TargetArch && RelocType == Kind)                         \
    return SymbolVA + (AddsAddend ? static_cast<uint64_t>(Addend) : 0);
#include "ELFDynamicRelocations.def"
  return std::nullopt;
}

// ===--------------------------------------------------------------------===//
// .dynamic section parsing
// ===--------------------------------------------------------------------===//

template <typename ELFT>
void parseDynamic(const llvm::object::ELFFile<ELFT> &ELF,
                  llvm::ArrayRef<typename ELFT::Shdr> Sections,
                  const typename ELFT::Shdr &DynamicSH, const uint8_t *Data,
                  size_t Size, BinaryImage &Img) {
  using Elf_Dyn = typename ELFT::Dyn;
  if (DynamicSH.sh_entsize < sizeof(Elf_Dyn) ||
      !rangeInBounds(DynamicSH.sh_offset, DynamicSH.sh_size, Size))
    return;

  const auto DynStrTab =
      detail::getLinkedStringTable<ELFT>(ELF, Sections, DynamicSH);

  struct DynEntry {
    int64_t Tag;
    uint64_t Val;
  };
  std::vector<DynEntry> Entries;

  size_t Count = static_cast<size_t>(DynamicSH.sh_size / DynamicSH.sh_entsize);
  for (size_t I = 0; I < Count; ++I) {
    uint64_t Off64 =
        DynamicSH.sh_offset + static_cast<uint64_t>(I) * DynamicSH.sh_entsize;
    if (!rangeInBounds(Off64, sizeof(Elf_Dyn), Size))
      break;
    Elf_Dyn D;
    std::memcpy(&D, Data + static_cast<size_t>(Off64), sizeof(D));
    if (D.d_tag == DT_NULL)
      break;
    Entries.push_back({D.d_tag, D.d_un.d_val});
  }

  auto FindVal = [&](int64_t Tag) -> uint64_t {
    for (auto &E : Entries)
      if (E.Tag == Tag)
        return E.Val;
    return 0;
  };

  for (auto &E : Entries) {
    if (!DynStrTab.empty()) {
      uint64_t NameOff = E.Val;
      switch (E.Tag) {
      case DT_NEEDED:
        if (NameOff < DynStrTab.size()) {
          std::string Lib = readFixedName(DynStrTab.data() + NameOff,
                                          DynStrTab.size() - NameOff);
          Img.DynInfo.NeededLibs.push_back(Lib);
          Import Dep;
          Dep.Module = Lib;
          Dep.Name = Lib;
          Img.Imports.push_back(std::move(Dep));
        }
        break;
      case DT_SONAME:
        if (NameOff < DynStrTab.size())
          Img.DynInfo.SOName = readFixedName(DynStrTab.data() + NameOff,
                                             DynStrTab.size() - NameOff);
        break;
      case DT_RPATH:
      case DT_RUNPATH:
        if (NameOff < DynStrTab.size())
          Img.DynInfo.RPaths.emplace_back(readFixedName(
              DynStrTab.data() + NameOff, DynStrTab.size() - NameOff));
        break;
      default:
        break;
      }
    }
    switch (E.Tag) {
    case DT_INIT:
      if (auto Code = normalizeELFFunctionAddress(E.Val, Img)) {
        Img.DynInfo.InitAddr = *Code;
        Img.recordRuntimeFunction(*Code);
      }
      recordARMCodePointerMode(Img, E.Val, ARMCodePointerUse::Called);
      break;
    case DT_FINI:
      if (auto Code = normalizeELFFunctionAddress(E.Val, Img)) {
        Img.DynInfo.FiniAddr = *Code;
        Img.recordRuntimeFunction(*Code);
      }
      recordARMCodePointerMode(Img, E.Val, ARMCodePointerUse::Called);
      break;
    case DT_PREINIT_ARRAY:
      recordRuntimePointerArray(E.Val, FindVal(DT_PREINIT_ARRAYSZ),
                                Img.DynInfo.PreinitArray, Img);
      break;
    case DT_INIT_ARRAY:
      recordRuntimePointerArray(E.Val, FindVal(DT_INIT_ARRAYSZ),
                                Img.DynInfo.InitArray, Img);
      break;
    case DT_FINI_ARRAY:
      recordRuntimePointerArray(E.Val, FindVal(DT_FINI_ARRAYSZ),
                                Img.DynInfo.FiniArray, Img);
      break;
    case DT_PLTGOT:
      Img.DynInfo.PltGotAddr = E.Val;
      recordLazyBindingSlots(E.Val, sizeof(typename ELFT::Addr), Img);
      break;
    default:
      break;
    }
  }
}

// ===--------------------------------------------------------------------===//
// .rela.plt / .rel.plt import parsing
// ===--------------------------------------------------------------------===//

template <typename ELFT>
void parsePLTImports(const llvm::object::ELFFile<ELFT> &ELF,
                     llvm::ArrayRef<typename ELFT::Shdr> Sections,
                     llvm::StringRef ShStrTab, const uint8_t *Data, size_t Size,
                     BinaryImage &Img) {
  using Elf_Shdr = typename ELFT::Shdr;
  using Elf_Rel = typename ELFT::Rel;
  using Elf_Rela = typename ELFT::Rela;

  auto GetSecName = [&](const Elf_Shdr &SH) -> llvm::StringRef {
    if (SH.sh_name >= ShStrTab.size())
      return {};
    return ShStrTab.substr(SH.sh_name).split('\0').first;
  };

  const Elf_Shdr *DynSymSH = nullptr;
  const Elf_Shdr *RelPltSH = nullptr;
  bool HasAddend = false;
  llvm::StringRef DynStr;

  for (const Elf_Shdr &SH : Sections) {
    llvm::StringRef Name = GetSecName(SH);
    if (SH.sh_type == SHT_DYNSYM)
      DynSymSH = &SH;
    if (Name == section_names::elf::RelaPlt ||
        Name == section_names::elf::RelPlt) {
      RelPltSH = &SH;
      HasAddend = (SH.sh_type == SHT_RELA);
    }
  }

  if (DynSymSH)
    DynStr = detail::getLinkedStringTable<ELFT>(ELF, Sections, *DynSymSH);

  if (!DynSymSH || DynStr.empty() || !RelPltSH || RelPltSH->sh_entsize == 0)
    return;

  auto SymsOr = ELF.symbols(DynSymSH);
  if (!SymsOr) {
    llvm::consumeError(SymsOr.takeError());
    return;
  }

  size_t EntrySize = HasAddend ? sizeof(Elf_Rela) : sizeof(Elf_Rel);
  // sh_offset/sh_size are untrusted; validate the whole relocation region up
  // front so a crafted offset cannot wrap the per-entry check into an
  // out-of-bounds read and a bogus sh_size cannot spin the loop past EOF.
  if (!rangeInBounds(RelPltSH->sh_offset, RelPltSH->sh_size, Size))
    return;
  size_t RelaCount =
      static_cast<size_t>(RelPltSH->sh_size / RelPltSH->sh_entsize);

  for (size_t I = 0; I < RelaCount; ++I) {
    size_t ROff = static_cast<size_t>(RelPltSH->sh_offset) +
                  I * static_cast<size_t>(RelPltSH->sh_entsize);
    if (!rangeInBounds(ROff, EntrySize, Size))
      break;

    uint32_t SymIdx = 0;
    uint32_t Type = 0;
    uint64_t Offset = 0;
    if (HasAddend) {
      Elf_Rela Rela;
      std::memcpy(&Rela, Data + ROff, sizeof(Rela));
      SymIdx = Rela.getSymbol(ELF.isMips64EL());
      Type = Rela.getType(ELF.isMips64EL());
      Offset = Rela.r_offset;
    } else {
      Elf_Rel Rel;
      std::memcpy(&Rel, Data + ROff, sizeof(Rel));
      SymIdx = Rel.getSymbol(ELF.isMips64EL());
      Type = Rel.getType(ELF.isMips64EL());
      Offset = Rel.r_offset;
    }

    // A PLT relocation section can also contain TLS descriptors and IFUNC
    // resolvers. Their symbol is not the callable value the loader installs.
    // Share the exact symbol-address role used by ordinary slot bindings.
    // PPC64 pairs JMP_SLOT with the verified runtime pointer or descriptor
    // and the linker sequence that transfers control through it.
    if ((isPowerPC64(Img.Arch) && Type == R_PPC64_JMP_SLOT) ||
        !isELFSlotBinding(Img.Arch, Type))
      continue;
    if (SymIdx >= SymsOr->size())
      continue;
    auto NameOr = (*SymsOr)[SymIdx].getName(DynStr);
    if (!NameOr) {
      llvm::consumeError(NameOr.takeError());
      continue;
    }
    if (NameOr->empty())
      continue;

    Import Imp;
    Imp.Module = kExternModule.str();
    Imp.Name = NameOr->str();
    Imp.IATAddr = Offset;
    Img.Imports.push_back(std::move(Imp));
  }
}

// ===--------------------------------------------------------------------===//
// .got / .got.plt GOT entry parsing
// ===--------------------------------------------------------------------===//

template <typename ELFT>
void parseGOTEntries(const llvm::object::ELFFile<ELFT> &ELF,
                     llvm::ArrayRef<typename ELFT::Shdr> Sections,
                     const uint8_t *Data, size_t Size, BinaryImage &Img) {
  using Elf_Shdr = typename ELFT::Shdr;
  constexpr size_t PtrSize = sizeof(typename ELFT::Addr);

  auto ShStrTabOr = ELF.getSectionStringTable(Sections);
  if (!ShStrTabOr) {
    llvm::consumeError(ShStrTabOr.takeError());
    return;
  }

  auto GetSecName = [&](const Elf_Shdr &SH) -> llvm::StringRef {
    if (SH.sh_name >= ShStrTabOr->size())
      return {};
    return ShStrTabOr->substr(SH.sh_name).split('\0').first;
  };

  for (const Elf_Shdr &SH : Sections) {
    llvm::StringRef Name = GetSecName(SH);
    if (Name != section_names::elf::Got && Name != section_names::elf::GotPlt)
      continue;
    if (!rangeInBounds(SH.sh_offset, SH.sh_size, Size) || SH.sh_size < PtrSize)
      continue;

    size_t Count = static_cast<size_t>(SH.sh_size / PtrSize);
    for (size_t I = 0; I < Count; ++I) {
      size_t Off = static_cast<size_t>(SH.sh_offset) + I * PtrSize;
      if (!rangeInBounds(Off, PtrSize, Size))
        break;
      typename ELFT::Addr Val;
      std::memcpy(&Val, Data + Off, PtrSize);
      if (Val == 0)
        continue;

      BaseRelocation BR;
      BR.Address = SH.sh_addr + I * PtrSize;
      BR.Type = 0;
      Img.BaseRelocations.push_back(BR);
    }
    LLVM_DEBUG(llvm::dbgs() << "elf: parsed " << Count << " GOT entries from "
                            << Name << "\n");
  }
}

// ===--------------------------------------------------------------------===//
// ELF notes parsing (PT_NOTE / SHT_NOTE)
// ===--------------------------------------------------------------------===//

template <typename ELFT>
void parseNotes(const llvm::object::ELFFile<ELFT> &ELF, const uint8_t *Data,
                size_t Size, BinaryImage &Img) {
  auto PhdrsOr = ELF.program_headers();
  if (!PhdrsOr) {
    llvm::consumeError(PhdrsOr.takeError());
    return;
  }

  bool SawXenEntry = false;
  for (const auto &PH : *PhdrsOr) {
    if (PH.p_type != PT_NOTE)
      continue;
    if (!rangeInBounds(PH.p_offset, PH.p_filesz, Size) ||
        PH.p_filesz < sizeof(ELFNoteHeader))
      continue;

    const uint8_t *P = Data + PH.p_offset;
    const uint8_t *End = P + PH.p_filesz;
    while (static_cast<size_t>(End - P) >= sizeof(ELFNoteHeader)) {
      const ELFNoteHeader NH{
          llvm::support::endian::read32<ELFT::Endianness>(P),
          llvm::support::endian::read32<ELFT::Endianness>(P + 4),
          llvm::support::endian::read32<ELFT::Endianness>(P + 8)};

      uint64_t NameAlign = elfNoteAlign(NH.NameSz);
      uint64_t DescAlign = elfNoteAlign(NH.DescSz);
      uint64_t TotalSize = sizeof(ELFNoteHeader) + NameAlign + DescAlign;
      if (TotalSize > static_cast<uint64_t>(End - P))
        break;

      const char *NoteName =
          reinterpret_cast<const char *>(P + sizeof(ELFNoteHeader));
      llvm::StringRef NoteNameRef(NoteName, NH.NameSz);
      if (!NoteNameRef.empty() && NoteNameRef.back() == '\0')
        NoteNameRef = NoteNameRef.drop_back();

      // The Xen PVH entry is physical, not an ELF VA. Only a unique
      // file-backed executable load and a single note can select code32.
      constexpr uint32_t XenPhys32Entry = 18;
      if ((Img.Arch == Arch::X64 || Img.Arch == Arch::X86) && Img.ELFMetadata &&
          NoteNameRef == "Xen" && NH.Type == XenPhys32Entry) {
        auto &Entry = Img.ELFMetadata->XenPhysical32Entry;
        Entry.reset();
        if (!SawXenEntry && (NH.DescSz == 4 || NH.DescSz == 8)) {
          const uint8_t *Desc = P + sizeof(ELFNoteHeader) + NameAlign;
          const uint64_t PA =
              NH.DescSz == 4
                  ? llvm::support::endian::read32<ELFT::Endianness>(Desc)
                  : llvm::support::endian::read64<ELFT::Endianness>(Desc);
          for (const auto &Load : *PhdrsOr) {
            if (Load.p_type != PT_LOAD || !(Load.p_flags & PF_X) ||
                PA > UINT32_MAX || PA < Load.p_paddr ||
                PA - Load.p_paddr >= Load.p_filesz)
              continue;
            const uint64_t Offset = PA - Load.p_paddr;
            if (Entry || Offset > InvalidVA - Load.p_vaddr ||
                !Img.isCodeAddress(Load.p_vaddr + Offset)) {
              Entry.reset();
              break;
            }
            Entry = ELFImageMetadata::XenEntry{Load.p_vaddr + Offset,
                                               static_cast<uint32_t>(PA)};
          }
        }
        SawXenEntry = true;
      }
      if (NoteNameRef == elf_notes::GnuOwner &&
          NH.Type == elf_notes::GnuBuildId && NH.DescSz > 0) {
        const uint8_t *Desc =
            P + sizeof(ELFNoteHeader) + static_cast<size_t>(NameAlign);
        std::string BuildId;
        for (uint32_t I = 0; I < NH.DescSz; ++I)
          BuildId += llvm::utohexstr(Desc[I], /*LowerCase=*/true, 2);
        Img.DynInfo.PDBPath = (kBuildIdPrefix + BuildId).str();
        LLVM_DEBUG(llvm::dbgs() << "elf: build-id = " << BuildId << "\n");
      }
      if (NoteNameRef == elf_notes::GnuOwner && NH.Type == NT_GNU_ABI_TAG &&
          NH.DescSz == 4 * sizeof(uint32_t) && Img.ELFMetadata) {
        const uint8_t *Desc =
            P + sizeof(ELFNoteHeader) + static_cast<size_t>(NameAlign);
        const uint32_t System =
            llvm::support::endian::read32<ELFT::Endianness>(Desc);
        auto &Metadata = *Img.ELFMetadata;
        Metadata.ConflictingGNUABISystems |=
            Metadata.GNUABISystem && *Metadata.GNUABISystem != System;
        Metadata.GNUABISystem = System;
      }
      // The NDK's identification note leads with the API level.
      if (NoteNameRef == elf_notes::AndroidOwner &&
          NH.Type == elf_notes::AndroidIdent && NH.DescSz >= 4 &&
          Img.ELFMetadata) {
        const uint8_t *Desc =
            P + sizeof(ELFNoteHeader) + static_cast<size_t>(NameAlign);
        Img.ELFMetadata->AndroidApiLevel =
            uint32_t(Desc[0]) | uint32_t(Desc[1]) << 8 |
            uint32_t(Desc[2]) << 16 | uint32_t(Desc[3]) << 24;
      }
      // FreeBSD's ABI tag names the system version the image was built for.
      if (NoteNameRef == elf_notes::FreeBSDOwner &&
          NH.Type == elf_notes::FreeBSDABITag && NH.DescSz >= 4 &&
          Img.ELFMetadata) {
        const uint8_t *Desc =
            P + sizeof(ELFNoteHeader) + static_cast<size_t>(NameAlign);
        Img.ELFMetadata->FreeBSDVersion =
            uint32_t(Desc[0]) | uint32_t(Desc[1]) << 8 |
            uint32_t(Desc[2]) << 16 | uint32_t(Desc[3]) << 24;
      }

      P += static_cast<size_t>(TotalSize);
    }
  }
}

// ===--------------------------------------------------------------------===//
// Explicit template instantiations for ELF32 and ELF64
// ===--------------------------------------------------------------------===//

template void parseDynamic<llvm::object::ELF32LE>(
    const llvm::object::ELFFile<llvm::object::ELF32LE> &,
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>,
    const llvm::object::ELF32LE::Shdr &, const uint8_t *, size_t,
    BinaryImage &);

template void parseDynamic<llvm::object::ELF32BE>(
    const llvm::object::ELFFile<llvm::object::ELF32BE> &,
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>,
    const llvm::object::ELF32BE::Shdr &, const uint8_t *, size_t,
    BinaryImage &);
template void parseDynamic<llvm::object::ELF64LE>(
    const llvm::object::ELFFile<llvm::object::ELF64LE> &,
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>,
    const llvm::object::ELF64LE::Shdr &, const uint8_t *, size_t,
    BinaryImage &);

template void parseDynamic<llvm::object::ELF64BE>(
    const llvm::object::ELFFile<llvm::object::ELF64BE> &,
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>,
    const llvm::object::ELF64BE::Shdr &, const uint8_t *, size_t,
    BinaryImage &);

template void parsePLTImports<llvm::object::ELF32LE>(
    const llvm::object::ELFFile<llvm::object::ELF32LE> &,
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, BinaryImage &);

template void parsePLTImports<llvm::object::ELF32BE>(
    const llvm::object::ELFFile<llvm::object::ELF32BE> &,
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, BinaryImage &);
template void parsePLTImports<llvm::object::ELF64LE>(
    const llvm::object::ELFFile<llvm::object::ELF64LE> &,
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, BinaryImage &);

template void parsePLTImports<llvm::object::ELF64BE>(
    const llvm::object::ELFFile<llvm::object::ELF64BE> &,
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>, llvm::StringRef,
    const uint8_t *, size_t, BinaryImage &);

template void parseGOTEntries<llvm::object::ELF32LE>(
    const llvm::object::ELFFile<llvm::object::ELF32LE> &,
    llvm::ArrayRef<llvm::object::ELF32LE::Shdr>, const uint8_t *, size_t,
    BinaryImage &);

template void parseGOTEntries<llvm::object::ELF32BE>(
    const llvm::object::ELFFile<llvm::object::ELF32BE> &,
    llvm::ArrayRef<llvm::object::ELF32BE::Shdr>, const uint8_t *, size_t,
    BinaryImage &);
template void parseGOTEntries<llvm::object::ELF64LE>(
    const llvm::object::ELFFile<llvm::object::ELF64LE> &,
    llvm::ArrayRef<llvm::object::ELF64LE::Shdr>, const uint8_t *, size_t,
    BinaryImage &);

template void parseGOTEntries<llvm::object::ELF64BE>(
    const llvm::object::ELFFile<llvm::object::ELF64BE> &,
    llvm::ArrayRef<llvm::object::ELF64BE::Shdr>, const uint8_t *, size_t,
    BinaryImage &);

template void parseNotes<llvm::object::ELF32LE>(
    const llvm::object::ELFFile<llvm::object::ELF32LE> &, const uint8_t *,
    size_t, BinaryImage &);

template void parseNotes<llvm::object::ELF32BE>(
    const llvm::object::ELFFile<llvm::object::ELF32BE> &, const uint8_t *,
    size_t, BinaryImage &);
template void parseNotes<llvm::object::ELF64LE>(
    const llvm::object::ELFFile<llvm::object::ELF64LE> &, const uint8_t *,
    size_t, BinaryImage &);

template void parseNotes<llvm::object::ELF64BE>(
    const llvm::object::ELFFile<llvm::object::ELF64BE> &, const uint8_t *,
    size_t, BinaryImage &);

} // namespace elf_loader
} // namespace neverd

namespace neverd {

std::optional<va_t> BinaryImage::linkedI386GlobalOffsetTable() const {
  if (Arch != Arch::X86 || getPointerSize() != 4 || !isELF() || IsRelocatable)
    return std::nullopt;
  std::optional<va_t> GOT;
  if (DynInfo.PltGotAddr != 0)
    GOT = DynInfo.PltGotAddr;
  // A static or unstripped image may name the table itself.  Two records
  // that disagree leave the GOT address unknown.
  if (const Symbol *Sym = findSymbol("_GLOBAL_OFFSET_TABLE_")) {
    if (GOT && *GOT != Sym->Addr)
      return std::nullopt;
    GOT = Sym->Addr;
  }
  if (!GOT || !getSegmentFor(*GOT))
    return std::nullopt;
  return GOT;
}

} // namespace neverd
