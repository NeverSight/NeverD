//===- X86LinuxPatchSites.cpp - Linux x86 exception and static branches ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/X86LinuxPatchSites.h"

#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/support/SortedSearch.h"
#include "neverd/support/X86LinuxJumpLabel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/BinaryFormat/ELF.h"
#include "llvm/Object/ELFObjectFile.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <optional>

namespace neverd {

namespace {

// Most comparison immediates do not even denote a mapped word. Test
// the bytes before looking a symbol up in the public, unsorted image.
bool circularLinks(const BinaryImage &Image, va_t Head, unsigned Word) {
  if (!Head || Head % Word)
    return false;
  const auto *Data = Image.readVA(Head, 2 * Word);
  return Data && readPtr(Data, Word == 8) == Head &&
         readPtr(Data + Word, Word == 8) == Head && Image.isDataAddress(Head) &&
         !Image.hasBytePatchIn(Head, 2 * Word) &&
         !isLinkedPerCpuOffset(Image, Head);
}

bool headSymbol(const Symbol &S, unsigned Word) {
  return S.Size == 2 * Word && !S.Name.empty() && !S.IsFunc && !S.IsSection &&
         !S.IsBoundaryGuess && S.Origin == NameOrigin::Stated;
}

using RelocationRun = X86LinuxPatchSites::RelocationRun;

struct LinkedDataRuns {
  std::optional<RelocationRun> Arrays;
  std::optional<RelocationRun> Initializers;
};

// Record a slice, not a second copy of every relocation. A second
// table or an out-of-order field makes absence inconclusive.
void indexLinkedRun(const BinaryImage &Image, size_t First,
                    X86LinuxPatchSites &Sites, const Section *Rodata,
                    LinkedDataRuns &Data) {
  const bool Wide = Image.Arch == Arch::X64;
  const auto &R = Image.Relocations[First];
  if (!R.ELF || R.ELF->Source != ELFRelocationSource::SectionTable ||
      R.ELF->Ordinal || R.HasExplicitAddend != Wide)
    return;
  const auto *S = Image.getSectionFor(R.Address);
  auto Name = llvm::StringRef(R.SectionName);
  if (!S || !Name.consume_front(Wide ? ".rela" : ".rel") || Name != S->Name)
    return;
  RelocationRun *Slice;
  if (S == Rodata ||
      (!Wide && Rodata && S->Name == ".data" && S->isReadable() &&
       S->isWritable() && !S->isExecutable())) {
    auto &DataRun = S == Rodata ? Data.Arrays : Data.Initializers;
    if (DataRun) {
      DataRun->Count = 0;
      return;
    }
    Slice = &DataRun.emplace(RelocationRun{First, 1});
  } else {
    if (!S->isExecutable())
      return;
    auto [It, Inserted] =
        Sites.CodeRelocations.try_emplace(S->VA, RelocationRun{First, 1});
    if (!Inserted) {
      It->second.Count = 0;
      return;
    }
    Slice = &It->second;
  }
  auto &Run = *Slice;
  for (size_t I = First + 1; I < Image.Relocations.size(); ++I) {
    const auto &Next = Image.Relocations[I];
    if (!Next.ELF || Next.ELF->TableFileOffset != R.ELF->TableFileOffset ||
        !Next.ELF->Ordinal)
      break;
    if (Next.ELF->Source != R.ELF->Source || Next.ELF->Ordinal != Run.Count ||
        Next.HasExplicitAddend != Wide || Next.SectionName != R.SectionName ||
        Next.Address < Image.Relocations[I - 1].Address ||
        !S->contains(Next.Address)) {
      Run.Count = 0;
      break;
    }
    ++Run.Count;
  }
}

// The run already establishes the section table and REL/RELA format.
bool pointsIntoRodata(const RelocationEntry &R, const Section &Rodata,
                      va_t Target) {
  const unsigned Type = R.HasExplicitAddend ? unsigned(llvm::ELF::R_X86_64_64)
                                            : unsigned(llvm::ELF::R_386_32);
  if (R.Type != Type || !R.ELF->Symbol || !Rodata.contains(Target))
    return false;
  const auto &Sym = *R.ELF->Symbol;
  return Sym.Type == llvm::ELF::STT_SECTION && Sym.isDefined() &&
         Sym.SectionIndex < llvm::ELF::SHN_LORESERVE &&
         Sym.Value == Rodata.VA &&
         (!R.HasExplicitAddend ||
          (R.Addend >= 0 && Target - Sym.Value == uint64_t(R.Addend)));
}

// Unlike RELA, a linked i386 REL has no separate addend. Only use
// the final S + A word when its own named storage and the target section
// are both known. In particular, a static cursor may initially name an
// anonymous default string before the first store from a pointer table.
void linkedWordInitializers(BinaryImage &Image, const Section &Rodata,
                            RelocationRun Run,
                            const llvm::DenseSet<va_t> &Words) {
  constexpr unsigned Word = 4;
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  llvm::SmallVector<AbsolutePointerRelocation, 16> Slots;
  for (const auto &[I, R] : llvm::enumerate(Fields)) {
    const va_t At = R.Address;
    if (At % Word || !Words.contains(At) ||
        (I && At - Fields[I - 1].Address < Word) ||
        (I + 1 < Fields.size() && Fields[I + 1].Address - At < Word) ||
        Image.hasBytePatchIn(At, Word))
      continue;
    const auto *Storage = Image.getSectionFor(At);
    if (!Storage || Storage->Size - (At - Storage->VA) < Word)
      continue;
    const auto *Bytes = Image.readVA(At, Word);
    if (!Bytes)
      continue;
    const auto Target = readLE<uint32_t>(Bytes);
    if (pointsIntoRodata(R, Rodata, Target))
      Slots.push_back({At, Target, Rodata.VA});
  }
  recordAbsolutePointerRelocations(Image, Slots);
}

// A named array of pointers to anonymous data has no object symbol for
// the individual targets. Retained absolute relocations against .rodata
// still identify every pointer. Permit interior null slots between two
// proven pointers, but not a missing field for a nonzero word or an
// unproven prefix or suffix. Reject a bad array as a whole.
void linkedPointerArrays(BinaryImage &Image, const Section &Data,
                         RelocationRun Run,
                         const llvm::DenseMap<va_t, uint64_t> &Objects,
                         X86LinuxPatchSites &Sites) {
  const unsigned Word = Image.getPointerSize();
  const bool Wide = Word == 8;
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  llvm::SmallVector<AbsolutePointerRelocation, 16> Slots;
  for (const auto &[Start, Size] : Objects) {
    if (!Size)
      continue;
    auto Field = llvm::lower_bound(
        Fields, Start, [](const auto &R, va_t At) { return R.Address < At; });
    if (Field == Fields.end() || Field->Address != Start ||
        (Field != Fields.begin() && Start - std::prev(Field)->Address < Word) ||
        Image.hasBytePatchIn(Start, Size))
      continue;
    const auto *Bytes = Image.readVA(Start, Size);
    if (!Bytes)
      continue;
    const size_t First = Slots.size();
    uint64_t Offset = 0;
    for (; Offset < Size && Field != Fields.end(); Offset += Word) {
      const auto Target = readPtr(Bytes + Offset, Wide);
      if (!Target && Offset + Word < Size && Field->Address > Start + Offset)
        continue;
      if (Field->Address != Start + Offset ||
          !pointsIntoRodata(*Field, Data, Target))
        break;
      Slots.push_back({Field->Address, Target, Data.VA});
      ++Field;
    }
    if (Offset != Size ||
        (Field != Fields.end() && Field->Address - Start < Size))
      Slots.resize(First);
    else
      Sites.PointerArrays.try_emplace(Start, Size);
  }
  recordAbsolutePointerRelocations(Image, Slots);
}

// --emit-relocs can retain the exact operand of CMP even when the
// cursor is a PHI, or SETcc consumes the flags instead of a branch.
// Publish that field only, never every occurrence of its value.
void linkedDataFields(BinaryImage &Image, X86LinuxPatchSites &Sites,
                      const llvm::object::ELFObjectFileBase *File) {
  if (!Image.LoadsAtLinkAddress || Image.Relocations.empty())
    return;
  const unsigned Word = Image.getPointerSize();
  const bool Wide = Word == 8;
  const auto *Rodata = Image.getSectionByName(".rodata");
  if (Rodata && (!Rodata->isReadable() || Rodata->isExecutable()))
    Rodata = nullptr;
  LinkedDataRuns DataRuns;
  llvm::DenseMap<va_t, uint64_t> Arrays;
  llvm::DenseSet<va_t> Heads, Words;
  for (const auto &S : Image.Symbols) {
    if (headSymbol(S, Word) && circularLinks(Image, S.Addr, Word))
      Heads.insert(S.Addr);
    if (S.Size < Word || S.Name.empty() || S.IsFunc || S.IsSection ||
        S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    if (S.Size == Word)
      Words.insert(S.Addr);
    else if (Rodata && S.Size % Word == 0 && S.Addr % Word == 0 &&
             Rodata->contains(S.Addr) &&
             S.Size <= Rodata->Size - (S.Addr - Rodata->VA)) {
      auto [It, New] = Arrays.try_emplace(S.Addr, S.Size);
      if (!New && It->second != S.Size)
        It->second = 0;
    }
  }
  llvm::DenseMap<va_t, llvm::SmallVector<va_t, 2>> Initializers;
  llvm::SmallVector<std::pair<va_t, va_t>, 16> Literals;

  // A linker-defined end may equal the first byte of another section.
  // Index by the ELF symbol's section, not the section at that byte.
  llvm::SmallDenseMap<uint64_t, const Section *, 4> Tables;
  if (Wide && File && !Image.DataPtrRelocSlots.empty()) {
    for (const auto &S : File->sections()) {
      if (!S.getSize() || S.getSize() % Word ||
          !Image.DataPtrRelocSlots.count(S.getAddress()))
        continue;
      const auto *Sec = Image.getSectionFor(S.getAddress());
      if (!Sec || Sec->VA != S.getAddress() || Sec->Size != S.getSize() ||
          !Sec->isReadable() || Sec->isWritable() || Sec->isExecutable() ||
          Sec->Size > InvalidVA - Sec->VA ||
          Image.hasBytePatchIn(Sec->VA, Sec->Size))
        continue;
      auto Slot = Image.DataPtrRelocSlots.lower_bound(Sec->VA);
      va_t At = Sec->VA;
      while (At < Sec->VA + Sec->Size &&
             Slot != Image.DataPtrRelocSlots.end() && *Slot == At) {
        ++Slot;
        At += Word;
      }
      if (At == Sec->VA + Sec->Size)
        Tables.try_emplace(S.getIndex(), Sec);
    }
  }

  // Debug tables can outnumber mapped fields by orders of magnitude.
  // Reject their offsets without consulting any per-record metadata.
  va_t First = InvalidVA;
  for (const auto &S : Image.Sections)
    if ((S.isExecutable() || S.isReadable()) && S.Size && S.VA)
      First = std::min(First, S.VA);
  const unsigned Type =
      Wide ? unsigned(llvm::ELF::R_X86_64_32S) : unsigned(llvm::ELF::R_386_32);
  const unsigned PointerType =
      Wide ? unsigned(llvm::ELF::R_X86_64_64) : unsigned(llvm::ELF::R_386_32);
  for (const auto &[I, R] : llvm::enumerate(Image.Relocations)) {
    if (R.Address < First)
      continue;
    if (R.ELF && !R.ELF->Ordinal)
      indexLinkedRun(Image, I, Sites, Rodata, DataRuns);
    const bool Slot = R.Type == PointerType && Words.contains(R.Address);
    if ((!Slot && R.Type != Type) || R.HasExplicitAddend != Wide || !R.ELF ||
        R.ELF->Source != ELFRelocationSource::SectionTable || !R.ELF->Symbol ||
        !R.ELF->Symbol->isDefined())
      continue;
    const auto &Sym = *R.ELF->Symbol;
    if (Sym.SectionIndex >= llvm::ELF::SHN_LORESERVE)
      continue;
    // A linker may use the address of a named object as an arithmetic
    // constant (e.g. a page offset). Require independent evidence of
    // pointer identity, not just a symbol with a nonzero size.
    const bool Code = Sym.Type == llvm::ELF::STT_FUNC;
    if ((Wide && Code) ||
        (Sym.Type == llvm::ELF::STT_OBJECT && !Heads.contains(Sym.Value))) {
      const unsigned Width = Slot ? Word : 4;
      const auto *Storage = Image.getSectionFor(R.Address);
      auto Name = llvm::StringRef(R.SectionName);
      if (!Sym.Size || (Wide && R.Addend) || !Storage ||
          !Name.consume_front(Wide ? ".rela" : ".rel") ||
          Storage->Name != Name ||
          Width > Storage->Size - (R.Address - Storage->VA) ||
          Image.hasBytePatchIn(R.Address, Width))
        continue;
      const auto *Owner = Image.getSectionFor(Sym.Value);
      if (!Owner || !Owner->isReadable() || Code != Owner->isExecutable() ||
          Sym.Size > Owner->Size - (Sym.Value - Owner->VA) ||
          (Code ? !Image.isCodeRange(Sym.Value, Sym.Size)
                : (Owner->Name == ".data..percpu" ||
                   isLinkedPerCpuOffset(Image, Sym.Value))))
        continue;
      const auto *Bytes = Image.readVA(R.Address, Width);
      if (!Bytes)
        continue;
      // REL stores the addend in the word. Only pair an exact object
      // address; an interior pointer does not initialize this sentinel.
      const va_t Linked = Width == 8 ? readLE<uint64_t>(Bytes)
                          : Wide
                              ? llvm::SignExtend64<32>(readLE<uint32_t>(Bytes))
                              : va_t(readLE<uint32_t>(Bytes));
      if (Linked != Sym.Value)
        continue;
      if (Slot) {
        if (Storage->isWritable() && !Storage->isExecutable())
          Initializers[Sym.Value].push_back(R.Address);
      } else if (Image.isCodeRange(R.Address, Width))
        Literals.emplace_back(R.Address, Sym.Value);
      continue;
    }
    if (Wide && Slot)
      continue;
    const auto *Table = Sym.Type == llvm::ELF::STT_NOTYPE
                            ? Tables.lookup(Sym.SectionIndex)
                            : nullptr;
    if (!Table && Sym.Type != llvm::ELF::STT_OBJECT &&
        Sym.Type != llvm::ELF::STT_SECTION)
      continue;
    const auto *Field = Image.readVA(R.Address, 4);
    if (!Field)
      continue;
    const auto Bits = readLE<uint32_t>(Field);
    const va_t Target = Wide ? llvm::SignExtend64<32>(Bits) : va_t(Bits);
    if (Wide && (R.Addend < 0 || Target < Sym.Value ||
                 Target - Sym.Value != uint64_t(R.Addend)))
      continue;
    const Section *Data;
    if (Table) {
      if (Sym.Size || R.Addend || Target != Table->VA + Table->Size)
        continue;
      Data = Table;
    } else {
      if (!Heads.contains(Target))
        continue;
      Data = Image.getSectionFor(Target);
      if (!Data || Data->isExecutable() || !Data->isReadable() ||
          isLinkedPerCpuOffset(Image, Target) ||
          (Sym.Type == llvm::ELF::STT_SECTION
               ? Data->VA != Sym.Value
               : Target != Sym.Value ||
                     Sym.Size > Data->Size - (Target - Data->VA)))
        continue;
    }
    const auto *Storage = Image.getSectionFor(R.Address);
    auto Name = llvm::StringRef(R.SectionName);
    if (!Name.consume_front(Wide ? ".rela" : ".rel") || !Storage ||
        Storage->Name != Name || Image.hasBytePatchIn(R.Address, 4))
      continue;
    // An i386 REL word already contains S + A. Use its linked value,
    // not the zero explicit addend, for a separate cursor into the list.
    if (!Storage->isExecutable()) {
      if (!Wide && Storage->isReadable() &&
          Storage->Size - (R.Address - Storage->VA) >= Word)
        recordAbsolutePointerRelocation(Image, R.Address, Target, Data->VA);
      continue;
    }
    if (Image.isCodeRange(R.Address, 4))
      Image.DataAddressRelocOperands.try_emplace(
          R.Address, RelocatedAddressField{Bits, Target, 4, Data->VA});
  }

  if (DataRuns.Arrays && DataRuns.Arrays->Count)
    linkedPointerArrays(Image, *Rodata, *DataRuns.Arrays, Arrays, Sites);
  if (DataRuns.Initializers && DataRuns.Initializers->Count)
    linkedWordInitializers(Image, *Rodata, *DataRuns.Initializers, Words);

  // A mutable cursor or callback and a code literal naming the same
  // object must compare equal even when the unit is relocated. Record
  // each initializer once, regardless of the number of comparisons.
  for (auto [At, Target] : Literals) {
    auto It = Initializers.find(Target);
    if (It == Initializers.end())
      continue;
    const auto *Owner = Image.getSectionFor(Target);
    auto &Operands = Owner->isExecutable() ? Image.CodeAddressRelocOperands
                                           : Image.DataAddressRelocOperands;
    Operands.try_emplace(
        At, RelocatedAddressField{uint32_t(Target), Target, 4, Owner->VA});
    for (va_t Address : It->second)
      recordAbsolutePointerRelocation(Image, Address, Target, Owner->VA);
    It->second.clear();
  }
}

} // namespace

bool isX86LinuxCircularListHead(const BinaryImage &Image, va_t Head) {
  const unsigned Word = Image.getPointerSize();
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !Image.LoadsAtLinkAddress || Image.IsRelocatable ||
      !circularLinks(Image, Head, Word))
    return false;
  const auto *S = Image.findSymbolAt(Head);
  return S && headSymbol(*S, Word) &&
         (Image.X86LinuxSites || isLinuxKernelTypeImage(Image));
}

static bool jumpsToPlainReturn(const BinaryImage &Image, va_t Target,
                               va_t Expected = InvalidVA) {
  // A return thunk is reached by one direct jump. Follow neither a call
  // (which writes another return PC) nor a relocation without linked bytes.
  const size_t Length = getDirectBranchLength(Image.Arch);
  const auto *Bytes = Image.readVA(Target, Length);
  if (!Bytes || *Bytes != 0xe9 || !Image.isCodeRange(Target, Length) ||
      Image.hasBytePatchIn(Target, Length))
    return false;
  const auto Jump = decodeDirectBranch(Image.Arch, Image.Mode, Bytes, Length,
                                       Target, {.Jumps = true});
  if (!Jump)
    return false;
  const auto Destination = Jump->target();
  if (!Destination || (Expected != InvalidVA && Expected != *Destination) ||
      !Image.isCodeAddress(*Destination) ||
      Image.hasBytePatchIn(*Destination, 1))
    return false;
  const auto *Thunk = Image.readVA(*Destination, 1);
  return Thunk && *Thunk == 0xc3;
}

bool isX86LinuxPlainReturn(const BinaryImage &Image, va_t Target) {
  const auto *Code = Image.readVA(Target, 1);
  if (!Code || (*Code != 0xc3 && *Code != 0xe9) ||
      !isLinuxKernelTypeImage(Image) || Image.hasBytePatchIn(Target, 1))
    return false;
  if (*Code == 0xc3)
    return Image.isCodeAddress(Target);
  return jumpsToPlainReturn(Image, Target);
}

bool X86LinuxPatchSites::isReturnThunkJump(const BinaryImage &Image, va_t Site,
                                           unsigned Size,
                                           va_t Destination) const {
  if (ReturnThunk == InvalidVA || Destination != ReturnThunk)
    return false;
  // Clang-built x86-64 kernels also use 2E E9 rel32. The decoded
  // destination is relative to the end of the *six*-byte instruction.
  if (Size == 6 && Image.Arch == Arch::X64) {
    const auto *Code = Image.readVA(Site, Size);
    if (!Code || Code[0] != 0x2e || !Image.isCodeRange(Site, Size) ||
        Image.hasBytePatchIn(Site, 1))
      return false;
    ++Site;
  } else if (Size != 5) {
    return false;
  }
  return jumpsToPlainReturn(Image, Site, ReturnThunk);
}

namespace {

std::optional<va_t> relative(va_t Field, int64_t Delta) {
  const auto Value = static_cast<va_t>(Delta);
  if (Delta < 0 ? Field < va_t(0) - Value : Field > InvalidVA - Value)
    return std::nullopt;
  return Field + Value;
}

const uint8_t *tableBytes(const BinaryImage &Image, va_t VA, uint64_t Size) {
  if (!Size || VA > InvalidVA - Size)
    return nullptr;
  const Section *S = Image.getSectionFor(VA);
  if (!S || S->isExecutable() || !rangeInBounds(VA - S->VA, Size, S->FileSz) ||
      Image.hasBytePatchIn(VA, Size))
    return nullptr;
  return Image.readVA(VA, Size);
}

template <typename T> bool sortUnique(std::vector<T> &Entries) {
  llvm::sort(Entries, [](const T &A, const T &B) { return A.Site < B.Site; });
  return std::adjacent_find(Entries.begin(), Entries.end(),
                            [](const T &A, const T &B) {
                              return A.Site == B.Site;
                            }) == Entries.end();
}

// arch/x86/include/asm/bug.h: i386 fields are absolute. Each amd64
// displacement is relative to its own field, including the file pointer.
// DEBUG_BUGVERBOSE adds the file and line; a compact entry has tail padding.
bool readBugs(const BinaryImage &Image, const Section &S, const uint8_t *Data,
              bool Verbose, std::vector<X86LinuxBugEntry> &Entries) {
  const unsigned Stride = Verbose ? 12 : 8;
  if (S.Size % Stride)
    return false;
  for (uint64_t I = 0; I < S.Size; I += Stride) {
    const auto Field = [&](unsigned Offset) -> std::optional<va_t> {
      const auto *P = Data + I + Offset;
      if (Image.Arch == Arch::X86)
        return readLE<uint32_t>(P);
      return relative(S.VA + I + Offset, readLE<int32_t>(P));
    };
    const auto Site = Field(0);
    if (!Site || !Image.isCodeRange(*Site, 2))
      return false;
    const auto *P = Image.readVA(*Site, 2);
    if (!P || P[0] != 0x0f || P[1] != 0x0b)
      return false;
    va_t File = InvalidVA;
    uint16_t Line = 0;
    if (Verbose) {
      const auto Address = Field(4);
      if (!Address || !Image.isDataAddress(*Address) ||
          !Image.readVA(*Address, 1))
        return false;
      File = *Address;
      Line = readLE<uint16_t>(Data + I + 8);
    } else if (readLE<uint16_t>(Data + I + 6)) {
      return false;
    }
    const uint16_t Flags = readLE<uint16_t>(Data + I + (Verbose ? 10 : 4));
    Entries.push_back({*Site, S.VA + I, File, Line, Flags});
  }
  return sortUnique(Entries);
}

void bugEntries(const BinaryImage &Image, const Section &S,
                X86LinuxPatchSites &Sites) {
  if (S.VA % 4)
    return;
  const auto *P = tableBytes(Image, S.VA, S.Size);
  if (!P)
    return;
  std::vector<X86LinuxBugEntry> Verbose, Compact;
  const bool V = readBugs(Image, S, P, true, Verbose);
  const bool C = readBugs(Image, S, P, false, Compact);
  if (V == C)
    return;
  // Split only after validating uniqueness across both kinds. Preserve
  // the sorted order and all flags, including ONCE and taint.
  constexpr uint16_t BugFlagWarning = 1;
  for (const auto &Entry : V ? Verbose : Compact)
    (Entry.Flags & BugFlagWarning ? Sites.Warnings : Sites.FatalBugs)
        .push_back(Entry);
}

std::optional<X86LinuxJumpLabel> jump(const BinaryImage &Image, va_t Record,
                                      const uint8_t *P) {
  const auto Site = relative(Record, readLE<int32_t>(P));
  if (!Site)
    return std::nullopt;
  const uint8_t *Code = Image.readVA(*Site, 2);
  if (!Code)
    return std::nullopt;
  const bool LongMode = Image.Arch == Arch::X64;
  const bool Short = Code[0] == 0xeb ||
                     llvm::ArrayRef(Code, 2) == x86LinuxLabelNop(Image.Arch, 2);
  const bool Taken = Code[0] == 0xeb || Code[0] == 0xe9;
  if (!Short) {
    const auto Nop = x86LinuxLabelNop(Image.Arch, 5);
    if (!Taken && Code[0] != Nop.front())
      return std::nullopt;
    Code = Image.readVA(*Site, 5);
    if (!Code || (!Taken && llvm::ArrayRef(Code, 5) != Nop))
      return std::nullopt;
  }
  const uint8_t Size = Short ? 2 : 5;
  const auto Target = relative(Record + 4, readLE<int32_t>(P + 4));
  const auto Key = relative(Record + 8, LongMode ? readLE<int64_t>(P + 8)
                                                 : readLE<int32_t>(P + 8));
  if (!Target || !Key || !Image.isCodeRange(*Site, Size) ||
      !Image.isCodeAddress(*Target) || !Image.readVA(*Target, 1) ||
      !Image.isDataAddress(*Key & ~va_t(3)) ||
      (*Target >= *Site && *Target < *Site + Size))
    return std::nullopt;
  // The inactive NOP must be replaceable by a same-width jump. When the
  // installed bytes are a jump they must already name this exact target.
  const va_t Next = *Site + Size;
  const auto Span = *Target - Next;
  if (!(Short ? llvm::isInt<8>(static_cast<int64_t>(Span))
              : llvm::isInt<32>(static_cast<int64_t>(Span))))
    return std::nullopt;
  if (Taken && relative(Next, Short ? static_cast<int8_t>(Code[1])
                                    : readLE<int32_t>(Code + 1)) != Target)
    return std::nullopt;
  return X86LinuxJumpLabel{*Site, Record, *Target, *Key, Size, Taken};
}

void jumps(const BinaryImage &Image, const Section *Table,
           X86LinuxPatchSites &Sites) {
  const uint64_t Width = Image.Arch == Arch::X64 ? 8 : 4;
  const uint64_t Stride = 8 + Width;
  va_t Begin = InvalidVA, End = InvalidVA;
  if (Table) {
    if (Table->Size > InvalidVA - Table->VA)
      return;
    Begin = Table->VA;
    End = Begin + Table->Size;
  } else {
    for (const auto &S : Image.Symbols) {
      if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
        continue;
      if (S.Name == "__start___jump_table") {
        if (Begin != InvalidVA && Begin != S.Addr)
          return;
        Begin = S.Addr;
      } else if (S.Name == "__stop___jump_table") {
        if (End != InvalidVA && End != S.Addr)
          return;
        End = S.Addr;
      }
    }
  }
  if (Begin == InvalidVA && End == InvalidVA) {
    // In a stripped linked kernel the linker folds the table into .rodata.
    // Require one unambiguous run of consecutive records corroborated by
    // both installed forms, including a JMP whose encoded target agrees.
    const auto *RO = Image.getSectionByName(".rodata");
    if (!RO || RO->VA % Width || RO->Size < Stride)
      return;
    const auto *Bytes = tableBytes(Image, RO->VA, RO->Size);
    if (!Bytes)
      return;
    for (uint64_t I = 0; I <= RO->Size - Stride;) {
      auto J = jump(Image, RO->VA + I, Bytes + I);
      if (!J) {
        I += Width;
        continue;
      }
      std::vector<X86LinuxJumpLabel> Run;
      bool Nop = false, Branch = false;
      do {
        Nop |= !J->Taken;
        Branch |= J->Taken;
        Run.push_back(*J);
        I += Stride;
      } while (I <= RO->Size - Stride &&
               (J = jump(Image, RO->VA + I, Bytes + I)));
      if (!Nop || !Branch)
        continue;
      if (!Sites.Jumps.empty()) {
        Sites.Jumps.clear();
        return;
      }
      Sites.Jumps = std::move(Run);
    }
  } else {
    if (Begin >= End || End == InvalidVA || Begin % Width ||
        (End - Begin) % Stride)
      return;
    const auto *Bytes = tableBytes(Image, Begin, End - Begin);
    if (!Bytes)
      return;
    for (auto VA = Begin; VA < End; VA += Stride) {
      auto J = jump(Image, VA, Bytes + (VA - Begin));
      if (!J) {
        Sites.Jumps.clear();
        return;
      }
      Sites.Jumps.push_back(*J);
    }
  }
  if (!sortUnique(Sites.Jumps))
    Sites.Jumps.clear();
}

// Linux arch/x86/include/asm/extable_fixup_types.h. Validate the layout
// independently of __bug_table. Even a different fixup type at the same
// address would make the register write ambiguous.
void registerFixups(const BinaryImage &Image, const Section &S,
                    X86LinuxPatchSites &Sites) {
  constexpr unsigned Stride = 12;
  if (S.VA % 4 || S.Size % Stride)
    return;
  const auto *P = tableBytes(Image, S.VA, S.Size);
  if (!P)
    return;
  std::vector<X86LinuxRegisterFixup> Entries;
  for (uint64_t I = 0; I < S.Size; I += Stride) {
    auto PC = relative(S.VA + I, readLE<int32_t>(P + I));
    auto Target = relative(S.VA + I + 4, readLE<int32_t>(P + I + 4));
    if (!PC || !Target || !Image.isCodeAddress(*PC) ||
        !Image.isCodeAddress(*Target))
      return;
    // FAULT_MCE_SAFE and FAULT_SGX both set AX, but only the latter
    // tags the trap number. Neither admits extra register or flag bits.
    using Kind = X86LinuxRegisterFixup::Kind;
    const auto Data = readLE<uint32_t>(P + I + 8);
    const auto Handler = Data == 15   ? Kind::TrapNumber
                         : Data == 18 ? Kind::Sgx
                                      : Kind::Immediate;
    const unsigned Reg = (Data >> 8) & 15;
    const bool Immediate = (Data & 0xf0ff) == 17 &&
                           (Image.Arch == Arch::X64 || Reg < 8) && Reg != 4;
    Entries.push_back({*PC, S.VA + I, *Target,
                       Handler != Kind::Immediate || Immediate ? Reg : 16,
                       readLE<int16_t>(P + I + 10), Handler});
  }
  if (sortUnique(Entries)) {
    std::erase_if(Entries, [](const auto &F) { return F.Register == 16; });
    Sites.RegisterFixups = std::move(Entries);
  }
}

// Several translation units can contain the same static function name.
// STT_FILE starts a new group of local symbols, even for identical file
// names. Only ambiguous hot/cold candidates need that additional evidence.
static void localGroups(const llvm::object::ELFObjectFileBase &File,
                        llvm::DenseMap<va_t, unsigned> &Groups,
                        llvm::SmallVectorImpl<unsigned> *VerifierUnits) {
  unsigned Unit = 0;
  for (const auto &S : File.symbols()) {
    if (S.getBinding() != llvm::ELF::STB_LOCAL)
      break;
    if (S.getELFType() == llvm::ELF::STT_FILE) {
      ++Unit;
      if (VerifierUnits) {
        auto FileName = S.getName();
        if (!FileName)
          llvm::consumeError(FileName.takeError());
        else if (*FileName == "verifier.c" ||
                 *FileName == "kernel/bpf/verifier.c")
          VerifierUnits->push_back(Unit);
      }
      continue;
    }
    if (!Unit || S.getELFType() != llvm::ELF::STT_FUNC || !S.getSize())
      continue;
    auto Value = S.getValue();
    if (!Value) {
      llvm::consumeError(Value.takeError());
      continue;
    }
    if (auto It = Groups.find(*Value); It != Groups.end()) {
      auto &Owner = It->second;
      Owner = !Owner || Owner == Unit ? Unit : UINT_MAX;
    }
  }
}

// Dynamic ftrace identifies a callee by the return PC of its entry
// probe. The table can also contain NOPs, which are not calls to retain.
struct FtraceTable {
  va_t Start = 0, End = 0, Probe = 0;
  bool Invalid = false;

  void observe(const Symbol &S) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      return;
    va_t *Field = llvm::StringSwitch<va_t *>(S.Name)
                      .Case("__start_mcount_loc", &Start)
                      .Case("__stop_mcount_loc", &End)
                      .Case("__fentry__", &Probe)
                      .Default(nullptr);
    if (Field) {
      Invalid |= (*Field && *Field != S.Addr) || !S.Addr ||
                 S.IsFunc != (Field == &Probe);
      *Field = S.Addr;
    }
  }

  void collect(const BinaryImage &Image, std::vector<va_t> &Sites) const {
    const unsigned Word = Image.getPointerSize();
    if (Invalid || !Start || Start >= End || Start % Word || End % Word ||
        !Probe || !Image.isCodeAddress(Probe))
      return;
    const auto *Table = tableBytes(Image, Start, End - Start);
    if (!Table)
      return;
    const auto Len = getDirectBranchLength(Image.Arch);
    for (uint64_t Off = 0; Off < End - Start; Off += Word) {
      const va_t Site = readPtr(Table + Off, Word == 8);
      const auto *Bytes = Image.readVA(Site, Len);
      if (!Bytes || !Image.isCodeRange(Site, Len))
        continue;
      const auto Call = decodeDirectBranch(Image.Arch, Image.Mode, Bytes, Len,
                                           Site, {.Calls = true});
      if (Call && Call->target() == Probe)
        Sites.push_back(Site);
    }
    if (!std::is_sorted(Sites.begin(), Sites.end()))
      llvm::sort(Sites);
  }
};

struct LogDataBounds {
  va_t Start = 0, Mutable = 0, MutableEnd = 0, End = 0;
  bool Invalid = false;

  void observe(const Symbol &S) {
    if (S.IsFunc || S.IsSection || S.Origin != NameOrigin::Stated)
      return;
    va_t *Bound = llvm::StringSwitch<va_t *>(S.Name)
                      .Case("__start_rodata", &Start)
                      .Case("__start_ro_after_init", &Mutable)
                      .Case("__end_ro_after_init", &MutableEnd)
                      .Case("__end_rodata", &End)
                      .Default(nullptr);
    if (Bound) {
      Invalid |= *Bound != 0 || !S.Addr;
      *Bound = S.Addr;
    }
  }

  std::pair<va_t, va_t> prefix() const {
    if (!Invalid && Start && Start < Mutable && Mutable <= MutableEnd &&
        MutableEnd <= End)
      return {Start, Mutable};
    return {};
  }
};

// A linked kernel generally lacks user-space .eh_frame ownership.
// Index only unambiguous stated hot/cold pairs. Do not delete either
// symbol or infer an edge here; the CFG still needs a real direct jump.
void linkedFunctions(const BinaryImage &Image, X86LinuxPatchSites &Sites,
                     const llvm::object::ELFObjectFileBase *File) {
  using Logger = X86LinuxPatchSites::Logger;
  llvm::DenseMap<llvm::StringRef, llvm::SmallVector<const Symbol *, 1>> Parents;
  llvm::SmallVector<std::pair<const Symbol *, llvm::StringRef>, 16> Parts;
  llvm::SmallVector<va_t, 1> VerifierLogs;
  LogDataBounds Bounds;
  FtraceTable Ftrace;
  bool AmbiguousReturn = false;
  auto Stated = [](const Symbol &S) {
    return S.IsFunc && !S.IsSection && !S.IsBoundaryGuess && S.Size &&
           S.Origin == NameOrigin::Stated;
  };
  for (const auto &S : Image.Symbols) {
    Bounds.observe(S);
    Ftrace.observe(S);
    // SYM_CODE_START can be STT_NOTYPE. The exact linked label and its
    // actual RET matter, independent of ELF type, size or an entry probe.
    if (!AmbiguousReturn && S.Name == "__x86_return_thunk" &&
        S.Origin == NameOrigin::Stated && !S.IsSection && !S.IsBoundaryGuess) {
      if (Sites.ReturnThunk != InvalidVA && Sites.ReturnThunk != S.Addr)
        AmbiguousReturn = true;
      Sites.ReturnThunk = AmbiguousReturn ? InvalidVA : S.Addr;
    }
    if (!Stated(S))
      continue;
    llvm::StringRef Name = S.Name;
    if (S.Size == 8 && Image.LoadsAtLinkAddress && Name.starts_with("__SCT__"))
      if (auto Target = x86LinuxStaticCallTarget(Image, S);
          Target && Image.isCodeAddress(*Target))
        Sites.StaticCallEntries.push_back(S.Addr);
    // "verbose" is also a variable and a common local symbol. Use the
    // BPF declaration only for a function in the verifier's own unit.
    if (Name == "verbose" && Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr))
      VerifierLogs.push_back(S.Addr);
    // GCC may bake the literal into a variadic callee. It keeps the
    // original va_start position and the caller still passes the format.
    // Do not generalize this to clones with a different calling convention.
    auto Routine = Name;
    if (Name.starts_with("devkmsg_emit.") ||
        Name.starts_with("test_can_verify_check.")) {
      const auto [Base, Suffix] = Name.split(".constprop.");
      unsigned Clone;
      if (!Suffix.empty() && !Suffix.getAsInteger(10, Clone))
        Routine = Base;
    }
    const auto Contract =
        llvm::StringSwitch<Logger>(Routine)
            .Case("devkmsg_emit", {3, true, Logger::Prefix::FacilityLevel})
            .Case("test_can_verify_check",
                  {1, true, Logger::Prefix::CursorReader})
            .Cases({"_printk", "_printk_deferred"}, {1, true})
            .Case("sscanf", {2, true, Logger::Prefix::Context, true})
            .Case("xenbus_scanf", {4, true, Logger::Prefix::LeadingWord, true})
            .Case("xenbus_printf", {4, true, Logger::Prefix::LeadingWord})
            .Case("alloc_workqueue", {3, true, Logger::Prefix::Workqueue})
            .Case("kthread_create_on_node", {4, true, Logger::Prefix::Thread})
            .Case("logfc", {4, false, Logger::Prefix::LogLevel})
            .Case("__btf_verifier_log_type",
                  {4, false, Logger::Prefix::TypeDetail})
            .Case("warn_alloc", {3, false, Logger::Prefix::LeadingWord})
            .Case("verbose_linfo", {3, false, Logger::Prefix::ContextOffset})
            .Case("tomoyo_addprintf", {3, false, Logger::Prefix::ContextInt})
            .Case("device_create", {5, true, Logger::Prefix::Device})
            .Case("cpu_device_create", {4, true, Logger::Prefix::Factory})
            .Cases({"clkdev_create", "clkdev_hw_create"},
                   {3, true, Logger::Prefix::Clock})
            .Case("dynamic_dname", {3, true, Logger::Prefix::DynamicName})
            .Case("kthread_create_worker", {2, true, Logger::Prefix::Worker})
            .Case("kthread_create_worker_on_cpu",
                  {3, true, Logger::Prefix::Worker})
            .Case("led_trigger_snprintf",
                  {3, true, Logger::Prefix::SignedBounded})
            .Case("audit_log", {4, false, Logger::Prefix::Audit})
            .Case("xenbus_switch_fatal",
                  {4, false, Logger::Prefix::ContextInts})
            .Cases({"acpi_ut_predefined_warning", "acpi_ut_predefined_info",
                    "acpi_ut_predefined_bios_error"},
                   {5, false, Logger::Prefix::Predefined})
            .Cases({"xen_raw_printk", "dump_stack_set_arch_desc"}, {1, false})
            .Cases({"slab_bug", "slab_fix", "tomoyo_write_log"}, {2, false})
            .Cases({"fscrypt_msg", "fsverity_msg", "slab_err", "umip_printk",
                    "__quota_error"},
                   {3, false})
            .Cases({"btf_verifier_log_member", "btf_verifier_log_vsi"},
                   {4, false, Logger::Prefix::MemberDetail})
            .Cases({"seq_buf_printf", "tomoyo_supervisor", "bdi_register"},
                   {2, true})
            .Cases({"sysfs_emit", "dev_set_name", "sprintf", "add_uevent_var",
                    "cn_printf", "cn_esc_printf", "pnp_printf"},
                   {2, true})
            .Case("kobject_set_name", {2, true, Logger::Prefix::Kobject})
            .Case("kobject_add", {3, true, Logger::Prefix::Kobject})
            .Case("kobject_init_and_add", {4, true, Logger::Prefix::Kobject})
            .Cases({"sysctl_err", "trace_output_call"}, {3, true})
            .Cases({"snprintf", "scnprintf"},
                   {3, true, Logger::Prefix::Bounded})
            .Case("kasprintf", {2, true, Logger::Prefix::Allocating})
            .Case("devm_kasprintf", {3, true, Logger::Prefix::Allocating})
            .Case("iommu_device_sysfs_add", {4, true})
            .Case("__request_module", {2, true, Logger::Prefix::WaitFlag})
            .Cases({"sysfs_emit_at", "dev_err_probe"},
                   {3, true, Logger::Prefix::ContextInt})
            .Cases({"xenbus_dev_error", "xenbus_dev_fatal"},
                   {3, false, Logger::Prefix::ContextInt})
            .Cases({"acpi_error", "acpi_warning", "acpi_bios_error",
                    "acpi_bios_warning"},
                   {3, false, Logger::Prefix::ModuleLine})
            .Case("acpi_exception", {4, false, Logger::Prefix::ModuleLine})
            .Cases({"panic", "panic_show_mem", "__warn_printk",
                    "vmcoreinfo_append_str", "acpi_os_printf", "acpi_info",
                    "early_printk", "rdt_last_cmd_printf"},
                   {1, false})
            .Cases({"_dev_emerg", "_dev_alert", "_dev_crit", "_dev_err",
                    "_dev_warn", "_dev_notice", "_dev_info"},
                   {2, false})
            .Cases({"netdev_emerg", "netdev_alert", "netdev_crit", "netdev_err",
                    "netdev_warn", "netdev_notice", "netdev_info"},
                   {2, false})
            .Cases({"seq_printf", "trace_seq_printf", "__dynamic_pr_debug",
                    "trace_event_printf", "audit_log_format", "bpf_log",
                    "SEQ_printf", "tomoyo_io_printf", "btf_verifier_log",
                    "__btf_verifier_log", "btf_show"},
                   {2, false})
            .Cases({"_dev_printk", "netdev_printk", "__dynamic_dev_dbg",
                    "__dynamic_netdev_dbg", "__acpi_handle_debug",
                    "acpi_handle_printk", "_ldm_printk",
                    "__blk_trace_note_message"},
                   {3, false})
            .Default({0, false});
    if (Contract.FixedCount && Image.isCodeRange(S.Addr, S.Size) &&
        !Image.functionHasBytePatch(S.Addr)) {
      Sites.Loggers.try_emplace(S.Addr, Contract);
      continue;
    }
    if (!Name.consume_back(".cold") || Name.empty())
      continue;
    Parents.try_emplace(Name);
    Parts.emplace_back(&S, Name);
  }
  llvm::sort(Sites.StaticCallEntries);
  Ftrace.collect(Image, Sites.FtraceSites);
  if (!Sites.FtraceSites.empty()) {
    Sites.FtraceProbe = Ftrace.Probe;
    Sites.FtraceTableStart = Ftrace.Start;
    Sites.FtraceTableSize = Ftrace.End - Ftrace.Start;
  } else if (Image.Arch == Arch::X86 && !Image.IsRelocatable &&
             !Ftrace.Invalid && !Ftrace.Start && !Ftrace.End && Ftrace.Probe &&
             Image.isCodeAddress(Ftrace.Probe)) {
    // Without KALLSYMS_ALL, i386 can retain the probe but neither data
    // boundary. This does not establish a tracing table or any new roots.
    Sites.FtraceProbe = Ftrace.Probe;
  }
  Sites.LogData = Bounds.prefix();
  for (const auto &S : Image.Symbols) {
    if (!Stated(S))
      continue;
    auto It = Parents.find(S.Name);
    if (It == Parents.end())
      continue;
    It->second.push_back(&S);
  }
  llvm::DenseMap<va_t, unsigned> Groups;
  if (File && Image.ReadsStaticSymbols) {
    for (auto [Part, Name] : Parts) {
      const auto &Candidates = Parents.find(Name)->second;
      if (Candidates.size() < 2)
        continue;
      Groups.try_emplace(Part->Addr, 0);
      for (const auto *S : Candidates)
        Groups.try_emplace(S->Addr, 0);
    }
    for (va_t Address : VerifierLogs)
      Groups.try_emplace(Address, 0);
    if (!Groups.empty()) {
      llvm::SmallVector<unsigned, 1> VerifierUnits;
      localGroups(*File, Groups,
                  VerifierLogs.empty() ? nullptr : &VerifierUnits);
      for (va_t Address : VerifierLogs)
        if (llvm::is_contained(VerifierUnits, Groups.lookup(Address)))
          Sites.Loggers.try_emplace(Address, Logger{2, false});
    }
  }
  for (auto [Part, Name] : Parts) {
    const auto &Candidates = Parents.find(Name)->second;
    const Symbol *Parent = nullptr;
    if (Candidates.size() == 1)
      Parent = Candidates.front();
    else if (unsigned Unit = Groups.lookup(Part->Addr);
             Unit && Unit != UINT_MAX) {
      for (const auto *S : Candidates) {
        if (Groups.lookup(S->Addr) != Unit)
          continue;
        if (Parent && Parent->Addr != S->Addr) {
          Parent = nullptr;
          break;
        }
        Parent = S;
      }
    }
    if (!Parent || Parent->Addr == Part->Addr ||
        !Image.isCodeRange(Parent->Addr, Parent->Size) ||
        !Image.isCodeRange(Part->Addr, Part->Size))
      continue;
    Sites.ColdParts.try_emplace(
        Part->Addr,
        X86LinuxPatchSites::ColdPart{Parent->Addr, Parent->Size, Part->Size});
  }
}

} // namespace

std::optional<va_t>
X86LinuxPatchSites::dataImmediateOwner(const BinaryImage &Image, va_t At,
                                       unsigned Size, unsigned Width,
                                       va_t Target) const {
  // A linked instruction can initialize or compare a pointer without
  // dereferencing the immediate. Match only the retained field, not other
  // uses of its bits (including an adjacent displacement).
  const bool Wide = Image.Arch == Arch::X64;
  if (Width != 4 || Size <= Width || !Image.isDataAddress(Target))
    return std::nullopt;
  const auto *Text = Image.getSectionFor(At);
  if (!Text || Size > Text->Size - (At - Text->VA) ||
      Image.hasBytePatchIn(At, Size))
    return std::nullopt;
  const auto Run = CodeRelocations.lookup(Text->VA);
  if (!Run.Count)
    return std::nullopt;
  const va_t Field = At + Size - Width;
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  const auto It = llvm::lower_bound(
      Fields, Field, [](const auto &R, va_t PC) { return R.Address < PC; });
  const unsigned Type =
      Wide ? unsigned(llvm::ELF::R_X86_64_32S) : unsigned(llvm::ELF::R_386_32);
  if (It == Fields.end() || It->Address != Field || It->Type != Type ||
      !It->ELF->Symbol ||
      (It + 1 != Fields.end() && (It + 1)->Address < At + Size))
    return std::nullopt;

  // In REL the instruction bytes carry the only linked value. In
  // RELA also check that the symbol and explicit addend reproduce it.
  const auto *Bytes = Image.readVA(Field, Width);
  if (!Bytes)
    return std::nullopt;
  const auto Bits = readLE<uint32_t>(Bytes);
  const va_t Linked = Wide ? llvm::SignExtend64<32>(Bits) : va_t(Bits);
  const auto &Sym = *It->ELF->Symbol;
  if (Linked != Target || !Sym.isDefined() ||
      Sym.SectionIndex >= llvm::ELF::SHN_LORESERVE || Target < Sym.Value ||
      (Wide && (It->Addend < 0 || Target - Sym.Value != uint64_t(It->Addend))))
    return std::nullopt;
  // On i386 even a nonzero template address can be the displacement
  // of an FS access. The CPU base is supplied separately at runtime.
  const auto *Data = Image.getSectionFor(Target);
  if (!Data || !Data->isReadable() || Data->isExecutable() ||
      Data->Name == ".data..percpu")
    return std::nullopt;
  if (Sym.Type == llvm::ELF::STT_SECTION) {
    if (Data->VA != Sym.Value)
      return std::nullopt;
  } else if (Sym.Type != llvm::ELF::STT_OBJECT || !Data->contains(Sym.Value) ||
             Target - Sym.Value >= Sym.Size ||
             Sym.Size > Data->Size - (Sym.Value - Data->VA)) {
    return std::nullopt;
  }
  return Data->VA;
}

bool X86LinuxPatchSites::hasUnrelocatedLea(const BinaryImage &Image, va_t At,
                                           unsigned Size) const {
  const auto *S = Image.getSectionFor(At);
  if (!S || Image.hasBytePatchIn(At, Size) || S->Size - (At - S->VA) < Size)
    return false;
  const auto Run = CodeRelocations.lookup(S->VA);
  if (!Run.Count)
    return false;
  auto Fields = llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  const auto Field = llvm::lower_bound(
      Fields, At, [](const auto &R, va_t PC) { return R.Address < PC; });
  return Field == Fields.end() || Field->Address - At >= Size;
}

bool X86LinuxPatchSites::hasFtraceSites(const BinaryImage &Image) const {
  return !FtraceSites.empty() &&
         !Image.hasBytePatchIn(FtraceTableStart, FtraceTableSize);
}

bool X86LinuxPatchSites::isPreservingProbe(const BinaryImage &Image, va_t Entry,
                                           va_t Site, va_t Destination) const {
  if (FtraceProbe == InvalidVA || Destination != FtraceProbe)
    return false;
  const auto Len = getDirectBranchLength(Image.Arch);
  if (Image.hasBytePatchIn(Site, Len))
    return false;
  if (FtraceSites.empty()) {
    // A bare RET at the unique linked i386 probe preserves EAX, including
    // its use as the first regparm argument. Verify the direct entry CALL
    // itself when no mcount location table can attest its address.
    const auto *Bytes = Image.readVA(Site, Len);
    const auto *Body = Image.readVA(Destination, 1);
    if (Site != Entry || !Bytes || !Image.isCodeRange(Site, Len) || !Body ||
        *Body != 0xc3 || Image.hasBytePatchIn(Destination, 1))
      return false;
    const auto Call = decodeDirectBranch(Image.Arch, Image.Mode, Bytes, Len,
                                         Site, {.Calls = true});
    return Call && Call->target() == Destination;
  }
  if (!hasFtraceSites(Image) || !llvm::binary_search(FtraceSites, Site))
    return false;
  if (isX86LinuxPlainReturn(Image, Destination))
    return true;
  // The inactive x86-64 CALL_DEPTH_ACCOUNT alternative in __fentry__
  // can occupy nine single-byte NOPs before the return instruction.
  constexpr unsigned Padding = 9;
  const auto *Code = Image.readVA(Destination, Padding);
  return Image.Arch == Arch::X64 && Code &&
         Image.isCodeRange(Destination, Padding) &&
         !Image.hasBytePatchIn(Destination, Padding) &&
         llvm::all_of(llvm::ArrayRef(Code, Padding),
                      [](uint8_t Byte) { return Byte == 0x90; }) &&
         isX86LinuxPlainReturn(Image, Destination + Padding);
}

bool isX86LinuxTracedEntry(const BinaryImage &Image, va_t Entry) {
  if (!Image.X86LinuxSites || !Image.X86LinuxSites->hasFtraceSites(Image))
    return false;
  const auto &Sites = Image.X86LinuxSites->FtraceSites;
  const auto I = sorted::lowerBound64(Sites.data(), Sites.size(), Entry);
  if (I == Sites.size())
    return false;
  const auto Prefix = Sites[I] - Entry;
  if (Prefix) {
    if (Prefix != x86::kEndbrLen)
      return false;
    const auto *Bytes = Image.readVA(Entry, Prefix);
    if (!Bytes || x86BranchTargetMarkerLength(Bytes, Prefix) != Prefix)
      return false;
  }
  return !Image.hasBytePatchIn(Entry,
                               Prefix + getDirectBranchLength(Image.Arch));
}

std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             const Symbol &S) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !S.IsFunc ||
      S.IsBoundaryGuess || S.Origin != NameOrigin::Stated || S.Size != 8 ||
      !llvm::StringRef(S.Name).starts_with("__SCT__") ||
      !Image.isCodeRange(S.Addr, S.Size) ||
      Image.hasBytePatchIn(S.Addr, S.Size))
    return std::nullopt;
  const auto *P = Image.readVA(S.Addr, S.Size);
  if (!P || P[0] != 0xe9 || P[5] != 0x0f || P[6] != 0xb9 || P[7] != 0xcc)
    return std::nullopt;
  const auto Jump =
      decodeDirectBranch(Image.Arch, Image.Mode, P, 5, S.Addr, {.Jumps = true});
  return Jump ? Jump->target() : std::nullopt;
}

bool isX86LinuxPatchableEntry(const BinaryImage &Image, va_t Entry) {
  if (isX86LinuxTracedEntry(Image, Entry))
    return true;
  return Image.X86LinuxSites &&
         llvm::binary_search(Image.X86LinuxSites->StaticCallEntries, Entry) &&
         !Image.hasBytePatchIn(Entry, 8);
}

const X86LinuxPatchSites::ColdPart *x86LinuxColdPart(const BinaryImage &Image,
                                                     va_t Entry) {
  if (!Image.X86LinuxSites)
    return nullptr;
  const auto &Parts = Image.X86LinuxSites->ColdParts;
  const auto It = Parts.find(Entry);
  if (It == Parts.end())
    return nullptr;
  const auto &Part = It->second;
  if (Image.hasBytePatchIn(Part.Parent, Part.ParentSize) ||
      Image.hasBytePatchIn(Entry, Part.Size))
    return nullptr;
  return &Part;
}

std::pair<va_t, va_t> x86LinuxLogData(const BinaryImage &Image) {
  if (Image.X86LinuxSites)
    return Image.X86LinuxSites->LogData;
  LogDataBounds Bounds;
  for (const auto &S : Image.Symbols)
    Bounds.observe(S);
  return Bounds.prefix();
}

bool isX86LinuxLogData(const BinaryImage &Image, va_t Addr, uint64_t Size) {
  if (!Image.X86LinuxSites || !Size || Size > InvalidVA - Addr ||
      Image.hasBytePatchIn(Addr, Size))
    return false;
  if (Image.readOnlyAfterRelocations(Addr, Size))
    return true;
  const auto [Start, End] = Image.X86LinuxSites->LogData;
  if (Addr < Start || Addr + Size > End)
    return false;
  const auto *Sec = Image.getSectionFor(Addr);
  const auto *Seg = Image.getSegmentFor(Addr);
  return Sec && Sec->Name == ".rodata" && !Sec->isExecutable() &&
         Start == Sec->VA && End - Start <= Sec->Size && Seg &&
         Seg->isReadable() && !Seg->isWritable() &&
         Seg->contains(Addr + Size - 1);
}

bool isX86LinuxPathArgument(const BinaryImage &Image, va_t Target,
                            unsigned Arity, unsigned Index) {
  // A comparison consumes text by value, even when the C emitter has
  // disambiguated the linked symbol from a header declaration. Never
  // reinterpret the count as a string or a pointer-identity comparison.
  if (!Image.X86LinuxSites || Index > 1 || Arity < 2 || Arity > 4)
    return false;
  const auto *S = Image.findSymbolAt(Target);
  if (!S || !S->IsFunc || S->IsBoundaryGuess || S->IsSection ||
      S->Origin != NameOrigin::Stated || !S->Size)
    return false;
  const bool Compare = (Arity == 2 && S->Name == "strcmp") ||
                       (Arity == 3 && S->Name == "strncmp");
  const bool Path =
      Index == 1 && ((Arity == 4 && (S->Name == "acpi_evaluate_integer" ||
                                     S->Name == "acpi_evaluate_object")) ||
                     (Arity == 2 && S->Name == "efi_call_virt_check_flags"));
  return (Compare || Path) && Image.isCodeRange(Target, S->Size) &&
         !Image.functionHasBytePatch(Target);
}

void readX86LinuxPatchSites(BinaryImage &Image,
                            const llvm::object::ELFObjectFileBase *File) {
  Image.X86LinuxSites.reset();
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      !isLinuxKernelTypeImage(Image))
    return;
  const Section *Bugs = nullptr, *Labels = nullptr, *Exceptions = nullptr;
  for (const auto &S : Image.Sections) {
    if (S.Name == "__ex_table") {
      if (Exceptions)
        return;
      Exceptions = &S;
    } else if (S.Name == "__bug_table") {
      if (Bugs)
        return;
      Bugs = &S;
    } else if (S.Name == "__jump_table") {
      if (Labels)
        return;
      Labels = &S;
    }
  }
  auto Sites = std::make_shared<X86LinuxPatchSites>();
  if (Bugs)
    bugEntries(Image, *Bugs, *Sites);
  jumps(Image, Labels, *Sites);
  if (Exceptions)
    registerFixups(Image, *Exceptions, *Sites);
  linkedDataFields(Image, *Sites, File);
  linkedFunctions(Image, *Sites, File);
  if (!Sites->CodeRelocations.empty() || !Sites->Warnings.empty() ||
      !Sites->FatalBugs.empty() || !Sites->Jumps.empty() ||
      !Sites->RegisterFixups.empty() || !Sites->ColdParts.empty() ||
      !Sites->Loggers.empty() || Sites->FtraceProbe != InvalidVA ||
      !Sites->StaticCallEntries.empty() || Sites->ReturnThunk != InvalidVA)
    Image.X86LinuxSites = std::move(Sites);
}

} // namespace neverd
