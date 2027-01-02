//===- DataSymbolBinding.cpp - Symbol-bound data pointer storage ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
#include "neverd/loader/DataSymbolBinding.h"

#include "MachO/DarwinRuntimeImport.h"

#include "neverd/libc/LibCNames.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/COFF/RTTI.h"
#include "neverd/loader/ELF/ELFLoaderUtils.h"
#include "neverd/loader/ELF/MIPSGPAnchor.h"
#include "neverd/loader/ELF/PPC64FunctionDescriptor.h"
#include "neverd/loader/Limits.h"
#include "neverd/loader/ReadOnlyBytesScope.h"
#include "neverd/support/BinaryEncoding.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/BinaryFormat/ELF.h"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace neverd {
namespace {
bool isDataSlot(Arch Target, uint32_t Type) {
#define NEVERD_ELF_DATA_SLOT(ISA, Reloc)                                       \
  if (Target == Arch::ISA && Type == llvm::ELF::Reloc)                         \
    return true;
#include "ELF/ELFDynamicRelocations.def"
  return false;
}

// collectDataSymbolBindings asks each data slot's relocation how it values
// its symbol, and an image with a relocation that has no answer is refused
// whole: a GNU-linked PowerPC image was, whose GOT slots R_PPC_GLOB_DAT and
// R_PPC64_GLOB_DAT bind. Each relocation of the one role has the other.
struct RelocationRole {
  Arch Target;
  uint32_t Type;
};
constexpr RelocationRole kDataSlots[] = {
#define NEVERD_ELF_DATA_SLOT(ISA, Reloc) {Arch::ISA, llvm::ELF::Reloc},
#include "ELF/ELFDynamicRelocations.def"
};
constexpr RelocationRole kSymbolValues[] = {
#define NEVERD_ELF_SYMBOL_VALUE(ISA, Reloc, Addend)                            \
  {Arch::ISA, llvm::ELF::Reloc},
#include "ELF/ELFDynamicRelocations.def"
};
constexpr RelocationRole kAbsoluteSymbols[] = {
#define NEVERD_ELF_ABSOLUTE_SYMBOL(ISA, Reloc) {Arch::ISA, llvm::ELF::Reloc},
#include "ELF/ELFDynamicRelocations.def"
};
template <size_t N>
constexpr bool everyOneValuesItsSymbol(const RelocationRole (&Roles)[N]) {
  for (const RelocationRole &Role : Roles) {
    bool Valued = false;
    for (const RelocationRole &Value : kSymbolValues)
      Valued |= Role.Target == Value.Target && Role.Type == Value.Type;
    if (!Valued)
      return false;
  }
  return true;
}
static_assert(everyOneValuesItsSymbol(kDataSlots),
              "a data slot relocation has no symbol-value policy");
static_assert(everyOneValuesItsSymbol(kAbsoluteSymbols),
              "an absolute symbol relocation has no symbol-value policy");

bool immutableSlot(const BinaryImage &Image, va_t Slot) {
  const unsigned Width = Image.getPointerSize();
  return Image.readVA(Slot, Width) &&
         Image.readOnlyAfterRelocations(Slot, Width);
}

/// The words of std::type_info every type_info begins with: its virtual
/// table pointer and its name (Itanium C++ ABI 2.9.4).
constexpr unsigned kItaniumTypeInfoWords = 2;

/// The bytes the Itanium C++ ABI gives the identity object \p Sym names, in
/// an image whose symbols state no extent (Mach-O, COFF) and whose debug
/// information describes no type_info: a type_info's first two words, where
/// code takes its address, and a type's name up to its terminating NUL. A
/// virtual table or a VTT, whose entries the class's layout counts, spans
/// to the next symbol \p Starts holds, within its section: on Mach-O each
/// single-function C unit otherwise defined its own copy of `__ZTV4Base`,
/// and linking them failed on the duplicates. None for an image whose
/// symbols state an extent.
uint64_t itaniumIdentityExtent(const BinaryImage &Image, const Symbol &Sym,
                               llvm::ArrayRef<va_t> Starts) {
  if (!Image.isMachO() && Image.Format != BinaryFormat::COFF)
    return 0;
  llvm::StringRef Name = Sym.Name;
  if (Name.starts_with("__Z"))
    Name = Name.drop_front();
  const uint64_t Word = Image.getPointerSize();
  if (Name.starts_with("_ZTI"))
    return Word && Image.readVA(Sym.Addr, kItaniumTypeInfoWords * Word)
               ? kItaniumTypeInfoWords * Word
               : 0;
  if (isItaniumTableSymbol(Name)) {
    // Within its section, or its segment where the image names no section.
    va_t Begin = 0;
    uint64_t Size = 0;
    if (const Section *Owner = Image.getSectionFor(Sym.Addr)) {
      Begin = Owner->VA;
      Size = Owner->Size;
    } else if (const Segment *Mapped = Image.getSegmentFor(Sym.Addr)) {
      Begin = Mapped->VA;
      Size = Mapped->Size;
    }
    if (!Word || !Size || Size > InvalidVA - Begin)
      return 0;
    va_t End = Begin + Size;
    if (const auto Next =
            std::upper_bound(Starts.begin(), Starts.end(), Sym.Addr);
        Next != Starts.end() && *Next < End)
      End = *Next;
    const uint64_t Bytes = End - Sym.Addr;
    return Bytes >= 2 * Word &&
                   Bytes <= ::neverd::limits::loader::kItaniumVTableMaxBytes &&
                   Image.readVA(Sym.Addr, Bytes)
               ? Bytes
               : 0;
  }
  if (!Name.starts_with("_ZTS"))
    return 0;
  for (uint64_t Length = 0;
       Length < ::neverd::limits::loader::kLSDAMaxTypeNameBytes &&
       Length < InvalidVA - Sym.Addr;
       ++Length) {
    const uint8_t *Byte = Image.readVA(Sym.Addr + Length, 1);
    if (!Byte)
      return 0;
    if (*Byte == 0)
      return Length + 1;
  }
  return 0;
}
} // namespace

std::map<va_t, DataSymbolBinding>
collectDataSymbolBindings(const BinaryImage &Image) {
  std::map<va_t, DataSymbolBinding> Bindings;
  // A relocatable object's GOT cell holds the address ObjectExterns gives an
  // undefined data symbol: the cell binds that symbol, which another module
  // defines.
  if (Image.IsRelocatable) {
    for (const auto &[Cell, Name] : Image.ObjectExternDataCells) {
      DataSymbolBinding Binding;
      Binding.Name = Name;
      Binding.Immutable = immutableSlot(Image, Cell);
      Bindings.emplace(Cell, std::move(Binding));
    }
    return Bindings;
  }
  // A Mach-O image's non-lazy pointer slot binds the symbol it imports, and
  // the loader records an import no stub calls by that slot: a called import's
  // address is its stub. The code loads the slot for the symbol's address
  // (`__ZTIi` for `throw 42`), never its file bytes. Such a slot also holds a
  // function the code or the unwind information takes the address of, as the
  // personality routine, and an imported symbol carries no type: only objects
  // known as data bind, the C++ ABI's type_info, its name, vtables and VTTs,
  // the objects a C library header declares and the runtime's stack guard.
  if (Image.isMachO()) {
    const auto KnownData = [](llvm::StringRef Symbol) {
      llvm::StringRef Name = Symbol;
      Name.consume_front("_");
      return Name.starts_with("_ZTI") || Name.starts_with("_ZTS") ||
             Name.starts_with("_ZTV") || Name.starts_with("_ZTT") ||
             libc::headerOfDataObject(std::string_view(Name)) != nullptr;
    };
    for (const Import &Imp : Image.Imports) {
      const auto Slot = Image.ImportPtrSlots.find(Imp.IATAddr);
      if (Imp.IATAddr == 0 || Imp.Name.empty() ||
          Slot == Image.ImportPtrSlots.end() || Slot->second != Imp.Name ||
          Image.isCodeAddress(Imp.IATAddr) ||
          !Image.readVA(Imp.IATAddr, Image.getPointerSize()))
        continue;
      // Keep both loads of the guard. Its non-lazy pointer holds the
      // address dyld binds, not the file's chained fixup encoding.
      if (!KnownData(Imp.Name) && !(Imp.Name == kDarwinStackGuardSymbol &&
                                    darwinRuntimeImport(Image, Imp.IATAddr)))
        continue;
      DataSymbolBinding Binding;
      Binding.Name = Imp.Name;
      Binding.Immutable = immutableSlot(Image, Imp.IATAddr);
      Bindings.emplace(Imp.IATAddr, std::move(Binding));
    }
    return Bindings;
  }
  if (!Image.isELF())
    return Bindings;
  if (Image.MIPS) {
    ReadOnlyBytesScope Reads(Image, /*AnyFormat=*/true);
    for (va_t Slot : Image.MIPS->UnmappedGOTPageSlots)
      if (const auto Page = mipsGOTPageBinding(Image, Slot)) {
        auto &Binding = Bindings[Slot];
        Binding.Definition = Page->Base;
        Binding.Addend = Page->Addend;
      }
    for (const auto &Object : Image.MIPS->GOTDataBindings) {
      auto &Binding = Bindings[Object.Slot];
      Binding.Name = Object.Name;
      Binding.Weak = Object.Weak;
      Binding.Immutable = immutableSlot(Image, Object.Slot);
    }
  }
  // The words two absolute relocations bind differently: neither binding
  // is the word's, and the rest of the image keeps its own.
  std::set<va_t> Ambiguous;
  const unsigned PointerBytes = Image.getPointerSize();
  for (const auto &Relocation : Image.Relocations) {
    if (!Relocation.ELF || !Relocation.ELF->Symbol)
      continue;
    const bool MIPSRelative =
        Image.MIPS && elf_loader::isMIPSRuntimeSymbolPointer(
                          Relocation, Image.getPointerSize());
    const auto &Symbol = *Relocation.ELF->Symbol;
    // An ordinary data word an absolute relocation starts at the address
    // of a symbol another module defines: `int *p = &shared;`, a table's
    // entry, the virtual table pointer a type_info begins with. One in
    // code is a field of an instruction, and one the image's own
    // relocation resolved is its pointer already.
    const bool Word =
        !MIPSRelative && !isDataSlot(Image.Arch, Relocation.Type) &&
        elf_loader::isAbsoluteSymbolRelocation(Image.Arch, Relocation.Type) &&
        !Symbol.isDefined() && !Image.isCodeAddress(Relocation.Address) &&
        !Image.CodePtrRelocSlots.count(Relocation.Address) &&
        !Image.DataPtrRelocSlots.count(Relocation.Address);
    if (!MIPSRelative && !Word && !isDataSlot(Image.Arch, Relocation.Type))
      continue;
    // A function another module defines binds as an object does: its slot
    // holds its address. One the image defines is code the image owns, and
    // a MIPS symbolic REL32 of one starts a pointer variable
    // (collectExternalFunctionPointers).
    const bool ExternalFunction =
        !MIPSRelative && Symbol.isFunction() && !Symbol.isDefined();
    if (!Symbol.Name || Symbol.Name->empty() ||
        (Symbol.Type != llvm::ELF::STT_OBJECT &&
         Symbol.Type != llvm::ELF::STT_NOTYPE && !ExternalFunction) ||
        !Image.readVA(Relocation.Address, Image.getPointerSize()))
      continue;
    DataSymbolBinding Binding;
    Binding.Name = *Symbol.Name;
    Binding.Function = ExternalFunction;
    Binding.Word = Word;
    Binding.Weak = Symbol.Binding == llvm::ELF::STB_WEAK &&
                   (!MIPSRelative || !Symbol.isDefined());
    Binding.Immutable = immutableSlot(Image, Relocation.Address);
    // A MIPS symbolic REL32 uses the primary GOT's runtime lookup, including
    // when the same DSO supplies a fallback definition.
    if (Symbol.isDefined() && !MIPSRelative) {
      if (Symbol.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
          !Image.readVA(Symbol.Value, 1) || Image.isCodeAddress(Symbol.Value))
        continue;
      Binding.Definition = Symbol.Value;
    }
    // GLOB_DAT ignores the encoded slot for REL on x86 and ARM. AArch64
    // uses an explicit RELA addend; never borrow already relocated bytes.
    if (MIPSRelative)
      Binding.Addend = Relocation.Addend;
    else if (const auto UsesAddend = elf_loader::symbolRelocationValue(
                 Image.Arch, Relocation.Type, 0, 1);
             !UsesAddend)
      throw std::invalid_argument("data relocation has no symbol-value policy");
    else if (*UsesAddend != 0) {
      if (Relocation.HasExplicitAddend) {
        Binding.Addend = Relocation.Addend;
      } else if (Word && PointerBytes && PointerBytes <= sizeof(uint64_t)) {
        // A REL record's addend is the word's own bytes, which no loader
        // write has changed: the symbol is another module's. The word is
        // as wide as an address, whose sign it carries.
        const uint8_t *Bytes = Image.readVA(Relocation.Address, PointerBytes);
        const uint64_t Stored = readPtr(Bytes, PointerBytes == sizeof(uint64_t),
                                        archLittleEndian(Image.Arch));
        Binding.Addend = PointerBytes == sizeof(uint64_t)
                             ? static_cast<int64_t>(Stored)
                             : static_cast<int32_t>(Stored);
      } else {
        continue;
      }
    }
    auto [It, Inserted] = Bindings.emplace(Relocation.Address, Binding);
    if (Inserted || It->second == Binding)
      continue;
    // Two relocations that bind a GOT cell differently are a malformed
    // image, which fails clearly. A data word they disagree on is one word
    // the image leaves unbound.
    if (!Word && !It->second.Word)
      throw std::invalid_argument(
          "conflicting data symbol relocation bindings");
    Ambiguous.insert(Relocation.Address);
  }
  for (const va_t Slot : Ambiguous)
    Bindings.erase(Slot);
  return Bindings;
}

// A retained MIPS R_MIPS_32 or R_MIPS_64 can name a read-only word
// initialized to &object. The linker has already consumed the addend. The
// loader classified the word as a data pointer, but the bytes must also
// name that very object. The object itself can hold a mutable callback.
static void recordMIPSObjectCells(BinaryImage &Image) {
  const unsigned Width = Image.getPointerSize();
  if (Image.IsRelocatable || Image.DataPtrRelocSlots.empty() ||
      (Width != 4 && Width != 8) || Width != getPointerSize(Image.is64Bit()))
    return;
  std::map<va_t, const RelocationEntry *> Cells;
  for (const auto &R : Image.Relocations) {
    const va_t Slot = R.Address;
    if (R.Type != (Width == 4 ? llvm::ELF::R_MIPS_32 : llvm::ELF::R_MIPS_64) ||
        !R.ELF || R.ELF->Source != ELFRelocationSource::SectionTable ||
        !R.ELF->Symbol || (R.HasExplicitAddend && R.Addend) || Slot % Width ||
        !Image.DataPtrRelocSlots.contains(Slot) ||
        Image.CodePtrRelocSlots.contains(Slot))
      continue;
    const auto &Symbol = *R.ELF->Symbol;
    if (!Symbol.isDefined() ||
        Symbol.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
        Symbol.Type != llvm::ELF::STT_OBJECT || !immutableSlot(Image, Slot) ||
        Image.hasBytePatchIn(Slot, Width))
      continue;
    const auto Owner = Image.DataPtrRelocTargetOwners.find(Slot);
    const auto *Target = Image.getSectionFor(Symbol.Value);
    if (!Target || Owner == Image.DataPtrRelocTargetOwners.end() ||
        !Target->contains(Owner->second) ||
        readPtr(Image.readVA(Slot, Width), Image.is64Bit(),
                archLittleEndian(Image.Arch)) != Symbol.Value)
      continue;
    Cells.emplace(Slot, &R);
  }
  if (Cells.empty())
    return;
  // A second writer, even one starting in an adjacent word, invalidates
  // the storage proof. Erase only the overlapping candidates.
  auto Discard = [&](va_t Address, const RelocationEntry *Self = nullptr) {
    auto It = Cells.lower_bound(Address >= Width ? Address - Width + 1 : 0);
    while (It != Cells.end() &&
           (It->first < Address || It->first - Address < Width)) {
      if (It->second == Self)
        ++It;
      else
        It = Cells.erase(It);
    }
  };
  for (const auto &R : Image.Relocations)
    Discard(R.Address, &R);
  for (const auto &R : Image.BaseRelocations)
    Discard(R.Address);
  for (const auto &Slot : Image.RuntimeCallablePointerSlots)
    Discard(Slot.SlotVA);
  const auto Imports = Image.collectImportStorageSlots();
  for (const auto &[Slot, R] : Cells)
    if (!Imports.Slots.contains(Slot) && !Imports.Conflicts.contains(Slot))
      Image.BoundObjectCells.emplace(Slot, R->ELF->Symbol->Value);
}

void recordBoundObjectCells(BinaryImage &Image) {
  Image.BoundObjectCells.clear();
  std::map<va_t, DataSymbolBinding> Bindings;
  // Bindings that conflict name no cell here; the emitter that needs them
  // reports the conflict.
  try {
    Bindings = collectDataSymbolBindings(Image);
  } catch (const std::invalid_argument &) {
    return;
  }
  for (const auto &[Cell, Binding] : Bindings)
    if (Binding.Immutable && Binding.Definition && !Binding.Addend)
      Image.BoundObjectCells.emplace(Cell, *Binding.Definition);
  if (Image.isELF() && isMIPS(Image.Arch))
    recordMIPSObjectCells(Image);
}

std::map<va_t, std::string> collectCopiedDataObjects(const BinaryImage &Image) {
  std::map<va_t, std::string> Objects;
  if (!Image.isELF() || Image.IsRelocatable)
    return Objects;
  for (const auto &Relocation : Image.Relocations) {
    bool Copy = false;
#define NEVERD_ELF_COPY_OBJECT(ISA, Kind)                                      \
  Copy |= Image.Arch == Arch::ISA && Relocation.Type == llvm::ELF::Kind;
#include "ELF/ELFDynamicRelocations.def"
    if (Copy && Relocation.ELF && Relocation.ELF->Symbol &&
        Relocation.ELF->Symbol->Name)
      Objects.emplace(Relocation.Address, *Relocation.ELF->Symbol->Name);
  }
  return Objects;
}

bool isItaniumTableSymbol(llvm::StringRef Name) {
  if (Name.starts_with("__Z"))
    Name = Name.drop_front();
  return Name.starts_with("_ZTV") || Name.starts_with("_ZTT");
}

bool isExternalItaniumIdentitySymbol(llvm::StringRef Name) {
  // Mach-O prefixes each symbol with an underscore.
  if (Name.starts_with("__Z"))
    Name = Name.drop_front();
  if (!Name.starts_with("_ZTI") && !Name.starts_with("_ZTS") &&
      !isItaniumTableSymbol(Name))
    return false;
  // `Z<function>E<entity>` is a local entity, `_GLOBAL__N` an anonymous
  // namespace: internal linkage.
  return !Name.drop_front(4).starts_with("Z") && !Name.contains("_GLOBAL__N");
}

std::map<va_t, LinkedDataObject>
collectLinkedDataObjects(const BinaryImage &Image) {
  std::map<va_t, uint64_t> Extents;
  for (const ExactDataObjectExtent &Extent : Image.ExactDataObjects)
    if (Extent.Size)
      Extents.emplace(Extent.Base, Extent.Size);
  std::map<va_t, LinkedDataObject> Objects;
  const auto Add = [&](va_t Addr, const std::string &Name) {
    if (const auto Extent = Extents.find(Addr); Extent != Extents.end())
      Objects.emplace(Addr, LinkedDataObject{Name, Extent->second});
  };
  for (const auto &[Addr, Name] : collectCopiedDataObjects(Image))
    Add(Addr, Name);
  if (Image.IsRelocatable)
    return Objects;
  // Where the next object of a section begins (itaniumIdentityExtent).
  std::vector<va_t> Starts;
  for (const Symbol &Sym : Image.Symbols)
    if (!Sym.IsSection)
      Starts.push_back(Sym.Addr);
  llvm::sort(Starts);
  Starts.erase(std::unique(Starts.begin(), Starts.end()), Starts.end());
  for (const Symbol &Sym : Image.Symbols)
    if (!Sym.IsFunc && isExternalItaniumIdentitySymbol(Sym.Name)) {
      if (Extents.count(Sym.Addr))
        Add(Sym.Addr, Sym.Name);
      else if (const uint64_t Bytes = itaniumIdentityExtent(Image, Sym, Starts))
        Objects.emplace(Sym.Addr, LinkedDataObject{Sym.Name, Bytes});
    }
  // A COFF symbol states no extent: a vftable's is its entries'.
  for (const auto &[Addr, Table] : coff_loader::externalVFTables(Image))
    Objects.emplace(Addr, LinkedDataObject{Table.first, Table.second});
  return Objects;
}

std::map<va_t, std::string>
collectExternalFunctionPointers(const BinaryImage &Image) {
  // The loader applies an object's relocations, so it records these words.
  if (Image.IsRelocatable)
    return Image.ObjectExternFunctionPointers;
  std::map<va_t, std::string> Pointers;
  const unsigned Width = Image.getPointerSize();
  if (!Image.isELF() || Image.IsRelocatable || Width == 0)
    return Pointers;
  std::set<va_t> Conflicts;
  for (const auto &Relocation : Image.Relocations) {
    const bool MIPSRelative =
        Image.MIPS && elf_loader::isMIPSRuntimeSymbolPointer(Relocation, Width);
    if ((!MIPSRelative && !elf_loader::isAbsoluteSymbolRelocation(
                              Image.Arch, Relocation.Type)) ||
        !Relocation.ELF || !Relocation.ELF->Symbol)
      continue;
    // The loader may leave a weak symbol's word null.
    const auto &Symbol = *Relocation.ELF->Symbol;
    if (!Symbol.Name || Symbol.Name->empty() || Symbol.isDefined() ||
        !Symbol.isFunction() || Symbol.Binding == llvm::ELF::STB_WEAK)
      continue;
    const uint8_t *Bytes = Image.readVA(Relocation.Address, Width);
    if (!Bytes)
      continue;
    // The original MIPS REL addend survives later writes to a callback.
    const bool Exact =
        (MIPSRelative || Relocation.HasExplicitAddend)
            ? Relocation.Addend == 0
            : std::all_of(Bytes, Bytes + Width,
                          [](uint8_t Byte) { return Byte == 0; });
    if (!Exact)
      continue;
    auto [It, Inserted] = Pointers.emplace(Relocation.Address, *Symbol.Name);
    if (!Inserted && It->second != *Symbol.Name)
      Conflicts.insert(Relocation.Address);
  }
  for (va_t Slot : Conflicts)
    Pointers.erase(Slot);
  return Pointers;
}

namespace {
/// The code address the relocated pointer-width word at \p Slot holds, where
/// a relocation starts it at code and no data relocation also names it.
std::optional<va_t> relocatedCodeTarget(const BinaryImage &Image, va_t Slot) {
  const unsigned Width = Image.getPointerSize();
  if (Width == 0 || Width != getPointerSize(Image.is64Bit()) ||
      !Image.CodePtrRelocSlots.count(Slot) ||
      Image.DataPtrRelocSlots.count(Slot))
    return std::nullopt;
  const uint8_t *Bytes = Image.readVA(Slot, Width);
  if (!Bytes)
    return std::nullopt;
  const va_t Target = normalizeCodeAddress(
      readPtr(Bytes, Image.is64Bit(), archLittleEndian(Image.Arch)), Image.Arch,
      Image.Mode);
  if (auto Entry = nativePPC64DescriptorEntry(Image, Target))
    return Entry;
  if (!Image.isCodeAddress(Target))
    return std::nullopt;
  return Target;
}
} // namespace

std::map<va_t, PointerVariableCallee>
collectPointerVariableCallees(const BinaryImage &Image) {
  std::map<va_t, PointerVariableCallee> Callees;
  // readPtr reads the image's pointer width.
  const unsigned Width = Image.getPointerSize();
  if (Width == 0 || Width != getPointerSize(Image.is64Bit()))
    return Callees;
  // Import storage names its import already.
  const ImportStorageSlotCollection Imports = Image.collectImportStorageSlots();
  auto IsImportStorage = [&](va_t Slot) {
    return Imports.Slots.count(Slot) || Imports.Conflicts.count(Slot);
  };
  for (auto &[Slot, Name] : collectExternalFunctionPointers(Image))
    if (!IsImportStorage(Slot))
      Callees[Slot].ImportName = std::move(Name);
  for (const uint64_t Slot : Image.CodePtrRelocSlots) {
    if (Callees.count(Slot) || IsImportStorage(Slot))
      continue;
    if (const std::optional<va_t> Target = relocatedCodeTarget(Image, Slot))
      Callees[Slot].LocalEntry = *Target;
  }
  return Callees;
}

std::optional<va_t> ownRoutineOfImport(const BinaryImage &Image,
                                       const Import &Imp) {
  const va_t Slot = Imp.IATAddr;
  if (!Slot || !Image.CodePtrRelocSlots.count(Slot))
    return std::nullopt;
  // A slot the loader binds to another module's routine is import storage.
  const ImportStorageSlotCollection Storage =
      Image.collectImportStorageSlot(Slot);
  if (Storage.Slots.count(Slot) || Storage.Conflicts.count(Slot))
    return std::nullopt;
  return relocatedCodeTarget(Image, Slot);
}
} // namespace neverd
