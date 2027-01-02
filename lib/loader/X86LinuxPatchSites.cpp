//===- X86LinuxPatchSites.cpp - Linux x86 exception and static branches ---===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "neverd/loader/X86LinuxPatchSites.h"

#include "neverd/Limits.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DirectBranch.h"
#include "neverd/loader/ELF/PerCpuTemplate.h"
#include "neverd/loader/LinuxKernelTypes.h"
#include "neverd/loader/PointerRelocation.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/ByteScan.h"
#include "neverd/support/ProloguePatterns.h"
#include "neverd/support/SortedSearch.h"
#include "neverd/support/X86LinuxJumpLabel.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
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
using PointerInitializers = llvm::DenseMap<va_t, llvm::SmallVector<va_t, 2>>;
struct SelfLink {
  va_t Base;
  size_t Index;
  unsigned Section = 0;
};
using SelfLinkOwners = llvm::SmallDenseMap<va_t, SelfLink, 16>;

// Linker bounds, not the ELF section's flags, distinguish records that
// are writable during kernel initialization from ordinary .rodata.
struct InitWritableRange {
  va_t Begin = 0, End = 0;

  bool contains(va_t Address, uint64_t Size) const {
    return Address >= Begin && Address < End && Size <= End - Address;
  }
};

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
  if (S == Rodata || (S->Name == ".data" && S->isReadable() &&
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
bool pointsIntoSection(const RelocationEntry &R, const Section &Owner,
                       va_t Target) {
  const unsigned Type = R.HasExplicitAddend ? unsigned(llvm::ELF::R_X86_64_64)
                                            : unsigned(llvm::ELF::R_386_32);
  if (R.Type != Type || !R.ELF->Symbol || !Owner.contains(Target))
    return false;
  const auto &Sym = *R.ELF->Symbol;
  return Sym.Type == llvm::ELF::STT_SECTION && Sym.isDefined() &&
         Sym.SectionIndex < llvm::ELF::SHN_LORESERVE && Sym.Value == Owner.VA &&
         (!R.HasExplicitAddend ||
          (R.Addend >= 0 && Target - Sym.Value == uint64_t(R.Addend)));
}

// The static linker may replace a local STT_FUNC with its section plus
// an offset. A raw address somewhere in .text is not a callback. Both
// direct stores and initializer fields must name the exact same entry.
bool callbackTarget(const BinaryImage &Image, const RelocationEntry &R,
                    va_t Target, const X86LinuxPatchSites &Sites) {
  if (!Sites.CallbackEntries.contains(Target) || !R.ELF->Symbol)
    return false;
  const auto &Sym = *R.ELF->Symbol;
  const auto *Text = Image.getSectionFor(Target);
  if (!Text || !Text->isExecutable() || !Sym.isDefined() ||
      Sym.SectionIndex >= llvm::ELF::SHN_LORESERVE)
    return false;
  if (Sym.Type == llvm::ELF::STT_FUNC)
    return Sym.Value == Target && Sym.Size &&
           Sym.Size <= Text->Size - (Target - Text->VA) &&
           (!R.HasExplicitAddend || !R.Addend);
  return Sym.Type == llvm::ELF::STT_SECTION && Sym.Value == Text->VA &&
         (!R.HasExplicitAddend ||
          (R.Addend >= 0 && uint64_t(R.Addend) == Target - Text->VA));
}

// The callback scan has already matched a cold label and delimited the
// object. Only a complete run of retained absolute text relocations to
// that label and this parent's interior distinguishes a local-label array
// from mixed callbacks. Do not seed global entries via CodePtrRelocSlots.
void linkedLabelTable(const BinaryImage &Image, X86LinuxPatchSites &Sites,
                      llvm::ArrayRef<RelocationEntry> Fields, va_t Base,
                      uint64_t Size, va_t Cold) {
  const unsigned Word = Image.getPointerSize();
  if (Fields.size() < 3 || Fields.size() != Size / Word)
    return;
  const auto *Text = Image.getSectionByName(".text");
  const auto *Load = Image.getSegmentFor(Base);
  if (!Text || !Text->isExecutable() || !Load || !Load->isReadable() ||
      Load->isWritable() || Size > InvalidVA - Base ||
      !Load->contains(Base + Size - 1))
    return;
  const auto &Part = Sites.ColdParts.find(Cold)->second;
  if (Cold < Part.Parent + Part.ParentSize && Part.Parent < Cold + Part.Size)
    return;
  const auto *Bytes = Image.readVA(Base, Size);
  if (!Bytes)
    return;
  va_t First = InvalidVA;
  bool Distinct = false;
  for (const auto &[I, Field] : llvm::enumerate(Fields)) {
    const va_t Target = readPtr(Bytes + I * Word, Word == 8);
    if (Field.Address != Base + I * Word ||
        !pointsIntoSection(Field, *Text, Target))
      return;
    if (Target == Cold)
      continue;
    if (Target <= Part.Parent || Target - Part.Parent >= Part.ParentSize ||
        Sites.CallbackEntries.contains(Target))
      return;
    if (First == InvalidVA)
      First = Target;
    else
      Distinct |= Target != First;
  }
  if (!Distinct)
    return;
  auto [Slot, New] = Sites.LabelTables.try_emplace(
      Part.Parent, X86LinuxPatchSites::LabelTable{Base, Cold, Size});
  if (!New)
    Slot->second.Base = InvalidVA;
}

// These runs are sorted by field address. A second relocation, including
// a duplicate at the same address, invalidates the field proof.
bool isolatedWord(llvm::ArrayRef<RelocationEntry> Fields, size_t Index,
                  unsigned Width) {
  const auto At = Fields[Index].Address;
  return (!Index || At - Fields[Index - 1].Address >= Width) &&
         (Index + 1 == Fields.size() ||
          Fields[Index + 1].Address - At >= Width);
}

// A linked kernel may put __ro_after_init in the same SHF_WRITE section
// as its strings. Only the linker-delimited prefix is already constant.
bool inReadOnlyPrefix(const X86LinuxPatchSites &Sites, const Section &Rodata,
                      va_t Addr, uint64_t Size) {
  const auto [Start, End] = Sites.LogData;
  return Start == Rodata.VA && Addr >= Start && Addr < End &&
         End - Start <= Rodata.Size && Size <= End - Addr;
}

struct LinkedRecordIndex {
  InitWritableRange DuringInit;
  llvm::SmallVector<std::pair<va_t, va_t>, 0> Objects;
  llvm::ArrayRef<RelocationEntry> RodataFields;
  llvm::SmallDenseMap<va_t, unsigned, 8> StringTableTargets;
  std::optional<llvm::SmallDenseMap<unsigned, const Section *, 4>> Sections;
  llvm::SmallDenseMap<va_t, const RelocationEntry *, 8> MemberBases;
  llvm::DenseMap<va_t, const RelocationEntry *> RecordUses;

  // Tiny and unaligned objects also occupy bytes, even though they
  // cannot be pointer tables. A nested label must not hide a longer
  // object, so remember the farthest end up to each start.
  void indexObjects() {
    llvm::sort(Objects);
    Objects.erase(std::unique(Objects.begin(), Objects.end()), Objects.end());
    va_t End = 0;
    for (auto &Range : Objects) {
      End = std::max(End, Range.second);
      Range.second = End;
    }
  }

  auto firstObject(va_t Addr) const {
    return llvm::lower_bound(
        Objects, Addr, [](const auto &R, va_t At) { return R.first < At; });
  }

  // A string may occupy a gap, but never bytes in a named object.
  uint64_t available(va_t Addr) const {
    auto It = firstObject(Addr);
    if (It != Objects.begin() && (It - 1)->second > Addr)
      return 0;
    return It == Objects.end() ? InvalidVA - Addr : It->first - Addr;
  }

  // No other object may cover the start or begin in the stated extent.
  // Identical aliases were folded before indexing.
  uint64_t objectSize(va_t Addr) const {
    auto It = firstObject(Addr);
    if (It == Objects.end() || It->first != Addr ||
        (It != Objects.begin() && (It - 1)->second > Addr) ||
        (It + 1 != Objects.end() && (It + 1)->first < It->second))
      return 0;
    return It->second - Addr;
  }
};

// Include a field starting before the text but extending into it.
bool touchesLinkedText(llvm::ArrayRef<RelocationEntry> Fields, va_t Target,
                       uint64_t Size) {
  const auto It = llvm::lower_bound(
      Fields, Target, [](const auto &R, va_t At) { return R.Address < At; });
  return (It != Fields.begin() &&
          Target - (It - 1)->Address < sizeof(uint32_t)) ||
         (It != Fields.end() && It->Address - Target < Size);
}

// The REL proves a pointer, not a string. A pooled suffix may have no
// symbol or preceding NUL. Require its own file-backed terminator and
// exclude relocations affecting any byte, including that terminator.
size_t linkedStringBytes(const BinaryImage &Image,
                         const X86LinuxPatchSites &Sites, const Section &Rodata,
                         const LinkedRecordIndex &Records, va_t Target) {
  const auto *Load = Image.getSegmentFor(Target);
  if (!Load || !Load->isReadable() || Load->isWritable())
    return 0;
  const auto Offset = Target - Load->VA;
  const auto Available =
      std::min<uint64_t>({Load->Data.size(), Load->Size, Load->FileSz});
  const auto InSection = Target - Rodata.VA;
  const auto FileBytes = std::min(Rodata.Size, Rodata.FileSz);
  if (Offset >= Available || InSection >= FileBytes)
    return 0;
  const auto Limit =
      std::min<uint64_t>({limits::kMaxStringScanLen, Available - Offset,
                          FileBytes - InSection, Records.available(Target)});
  const auto *Bytes = Load->Data.data() + Offset;
  const size_t Length = strings::detail::textASCIIPrefix(Bytes, Limit);
  if (!Length || Length == Limit || Bytes[Length])
    return 0;
  const auto Size = Length + 1;
  if (Image.hasBytePatchIn(Target, Size) ||
      (Rodata.isWritable() && !inReadOnlyPrefix(Sites, Rodata, Target, Size)))
    return 0;
  if (touchesLinkedText(Records.RodataFields, Target, Size))
    return 0;
  return Size;
}

bool fileBackedRecord(const BinaryImage &Image, const Section &Owner, va_t Base,
                      uint64_t Length) {
  const auto *Load = Image.getSegmentFor(Base);
  return Load && Load->isReadable() &&
         rangeInBounds(Base - Owner.VA, Length, Owner.FileSz) &&
         rangeInBounds(
             Base - Load->VA, Length,
             std::min<uint64_t>({Load->Size, Load->FileSz, Load->Data.size()}));
}

bool intactDataRecord(const BinaryImage &Image, const LinkedRecordIndex &Index,
                      va_t Start, uint64_t Size) {
  const auto *Data = Image.getSectionFor(Start);
  const auto *Load = Image.getSegmentFor(Start);
  return Data && Data->Name == ".data" && Load && Load->isWritable() &&
         rangeInBounds(Start - Data->VA, Size, Data->FileSz) &&
         rangeInBounds(Start - Load->VA, Size,
                       std::min<uint64_t>(
                           {Load->Size, Load->FileSz, Load->Data.size()})) &&
         Index.objectSize(Start) == Size;
}

// A writable name is an object, not a literal. For a retained i386 REL
// against .data require a separate stated object, with the terminator at
// its exact end. The address names that storage, not the initial text.
bool namedWritableText(const BinaryImage &Image, const LinkedRecordIndex &Index,
                       llvm::ArrayRef<RelocationEntry> Fields,
                       const RelocationEntry &R, va_t Target) {
  const auto &Sym = *R.ELF->Symbol;
  const auto *Data = Image.getSectionFor(Target);
  if (!Data || Data->Name != ".data" || Sym.Size ||
      !pointsIntoSection(R, *Data, Target) ||
      (Index.Sections && Index.Sections->lookup(Sym.SectionIndex) != Data))
    return false;
  const auto Length = Index.objectSize(Target);
  if (Length < 2 || Length > limits::kMaxStringScanLen ||
      !intactDataRecord(Image, Index, Target, Length) ||
      Image.hasBytePatchIn(Target, Length) ||
      touchesLinkedText(Fields, Target, Length))
    return false;
  const auto *Bytes = Image.readVA(Target, Length);
  return Bytes && !Bytes[Length - 1] &&
         strings::detail::textASCIIPrefix(Bytes, Length) == Length - 1;
}

// Every field needs its own REL and bounded text. Spacing cannot supply a
// missing relocation or turn the intervening scalar bytes into pointers.
bool linkedStringFields(const BinaryImage &Image,
                        const X86LinuxPatchSites &Sites, const Section &Rodata,
                        const LinkedRecordIndex &Index,
                        llvm::ArrayRef<RelocationEntry> Fields,
                        llvm::ArrayRef<AbsolutePointerRelocation> Slots,
                        uint64_t Step) {
  if (Slots.empty() || Slots.size() != Fields.size() ||
      Index.RodataFields.empty())
    return false;
  const auto SectionIndex = Fields.front().ELF->Symbol->SectionIndex;
  va_t Expected = Slots.front().SlotVA;
  for (const auto &[R, Slot] : llvm::zip(Fields, Slots)) {
    const auto &Sym = *R.ELF->Symbol;
    if (Slot.SlotVA != Expected || Sym.Size ||
        Sym.SectionIndex != SectionIndex ||
        !linkedStringBytes(Image, Sites, Rodata, Index, Slot.TargetVA))
      return false;
    Expected += Step;
  }
  return true;
}

// A complete table consists of string pointers or ends each row with
// one. Interior fields alone give no such bound for indexed loads.
bool linkedStringSequence(const BinaryImage &Image,
                          const X86LinuxPatchSites &Sites,
                          const Section &Rodata, const LinkedRecordIndex &Index,
                          va_t Start, uint64_t Size,
                          llvm::ArrayRef<RelocationEntry> Fields,
                          llvm::ArrayRef<AbsolutePointerRelocation> Slots) {
  const unsigned Word = Image.getPointerSize();
  if (Slots.size() < 2 || Slots.back().SlotVA - Start != Size - Word)
    return false;
  const auto Step = Slots.front().SlotVA - Start + Word;
  return (Step == Word || Step >= 2 * Word) &&
         linkedStringFields(Image, Sites, Rodata, Index, Fields, Slots, Step);
}

// A writable dispatch record can also point at object members. In a
// retained REL the slot itself supplies S + A. A named object bounds the
// addend; a section relocation can only identify an exact object start.
// Keep the base of each proved member for code which subtracts that base
// from the copied pointer. Neither the load nor the callback is constant.
void linkedCallbackData(
    const BinaryImage &Image, LinkedRecordIndex &Index, va_t Start,
    uint64_t Size, llvm::ArrayRef<RelocationEntry> Fields,
    llvm::SmallVectorImpl<AbsolutePointerRelocation> &Slots) {
  const unsigned Word = Image.getPointerSize();
  const bool Wide = Word == 8;
  if (!intactDataRecord(Image, Index, Start, Size))
    return;
  for (const auto &[I, R] : llvm::enumerate(Fields)) {
    if (!R.ELF->Symbol || R.Address % Word || !isolatedWord(Fields, I, Word))
      continue;
    const auto &Sym = *R.ELF->Symbol;
    const bool SectionTarget = Sym.Type == llvm::ELF::STT_SECTION;
    if ((!SectionTarget && Sym.Type != llvm::ELF::STT_OBJECT) ||
        !Sym.isDefined() || Sym.SectionIndex >= llvm::ELF::SHN_LORESERVE)
      continue;
    // The generic ELF loader already published RELA slots. Only their
    // independently relocated base literals need to be paired here.
    if (Wide ? (SectionTarget || R.Type != llvm::ELF::R_X86_64_64 ||
                R.Addend <= 0 || !Image.DataPtrRelocSlots.count(R.Address))
             : R.Type != llvm::ELF::R_386_32)
      continue;
    const auto *Bytes = Image.readVA(R.Address, Word);
    if (!Bytes)
      continue;
    const va_t Target = readPtr(Bytes, Wide);
    const auto *Owner = Index.Sections
                            ? Index.Sections->lookup(Sym.SectionIndex)
                            : Image.getSectionFor(Target);
    if (!Owner || !Owner->contains(Target) || !Owner->isReadable() ||
        Owner->isExecutable() ||
        (Owner->Name != ".data" && Owner->Name != ".bss" &&
         (SectionTarget || Owner->Name != ".rodata")))
      continue;
    const va_t Base = SectionTarget ? Target : Sym.Value;
    if (SectionTarget) {
      if (Sym.Size || Sym.Value != Owner->VA)
        continue;
    } else if (!Sym.Name || Sym.Name->empty() || !Owner->contains(Base) ||
               Target < Base || Target - Base >= Sym.Size ||
               (Wide && Target - Base != uint64_t(R.Addend)))
      continue;
    const uint64_t Length = Index.objectSize(Base);
    if (!Length || (!SectionTarget && Length != Sym.Size) ||
        (Base < Start + Size && Start < Base + Length))
      continue;
    if (Base != Target)
      Index.MemberBases.try_emplace(Base, &R);
    if (!Wide)
      Slots.push_back({R.Address, Target, Owner->VA});
  }
}

bool sameRecordSymbol(const RelocationEntry &Field,
                      const RelocationEntry &Use) {
  const auto &A = *Field.ELF->Symbol;
  const auto &B = *Use.ELF->Symbol;
  return Field.SymbolIndex == Use.SymbolIndex &&
         A.TableSectionIndex == B.TableSectionIndex &&
         A.SectionIndex == B.SectionIndex && A.Type == B.Type &&
         A.Size == B.Size && A.Name == B.Name;
}

// Whole-record copies must see relocated callbacks, not the original code
// bytes. A record can also contain integers and holes: prove each field
// separately, without treating the entire object as a pointer array.
void linkedRecordFields(BinaryImage &Image, RelocationRun Run,
                        const Section *Rodata,
                        const llvm::DenseMap<va_t, uint64_t> &Records,
                        X86LinuxPatchSites &Sites, PointerInitializers &Paired,
                        LinkedRecordIndex &Index,
                        SelfLinkOwners *SelfLinks = nullptr) {
  const unsigned Word = Image.getPointerSize();
  const unsigned Type = Word == 8 ? unsigned(llvm::ELF::R_X86_64_64)
                                  : unsigned(llvm::ELF::R_386_32);
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  llvm::SmallVector<AbsolutePointerRelocation, 16> DataSlots;
  struct PendingRecord {
    size_t FirstChild, Children;
    size_t FirstText, Texts;
  };
  llvm::SmallVector<PendingRecord, 0> Pending;
  llvm::SmallVector<AbsolutePointerRelocation, 0> Literals;
  llvm::SmallVector<AbsolutePointerRelocation, 0> NamedChildren;
  llvm::SmallVector<std::pair<const RelocationEntry *, va_t>, 4> MemberFields;
  // The initializer alone gives neither an immutable slot nor a bound
  // for indexed loads. Keep it separate from complete pointer arrays.
  const auto NoteString = [&](const AbsolutePointerRelocation &Slot) {
    if (Image.CodePtrRelocSlots.count(Slot.SlotVA))
      return;
    const auto Effect = decideAbsolutePointerRelocation(
        Image, Slot.SlotVA, Slot.TargetVA, Slot.TargetOwnerVA);
    if (Effect.What == AbsolutePointerRelocationEffect::Kind::DataSlotToData)
      Sites.StringInitializers.insert(Slot.SlotVA);
  };
  const auto CallbackSize = [&](va_t Child) -> uint64_t {
    const auto Size = Sites.CallbackRecords.lookup(Child);
    if (Size <= Word || Index.objectSize(Child) != Size ||
        (Rodata->isWritable() &&
         !inReadOnlyPrefix(Sites, *Rodata, Child, Size)))
      return 0;
    return Size;
  };
  for (const auto &[Start, Size] : Records) {
    if (!Size)
      continue;
    // Whole-record facts require an intact object. A patch to another
    // member cannot invalidate a separately checked pair of self-links.
    const bool Patched = Image.hasBytePatchIn(Start, Size);
    if (Patched && !SelfLinks)
      continue;
    const bool Mutable = SelfLinks || Index.DuringInit.contains(Start, Size);
    const auto First = DataSlots.size();
    auto It = llvm::lower_bound(
        Fields, Start, [](const auto &R, va_t At) { return R.Address < At; });
    const auto Begin = It;
    // A leading scalar distinguishes a mixed record from an incomplete
    // pointer array. A record starting with a pointer needs a callback
    // or a complete series of names with scalars or a NULL terminator.
    const auto FirstText = Literals.size();
    const auto FirstNamed = NamedChildren.size();
    MemberFields.clear();
    const bool TextOwner =
        Rodata && !Mutable && Size > Word && Begin != Fields.end() &&
        Begin->Address - Start <= Size - Word &&
        (Begin->Address == Start || Begin->Address - Start >= Word) &&
        (!Rodata->isWritable() ||
         inReadOnlyPrefix(Sites, *Rodata, Start, Size)) &&
        Index.objectSize(Start) == Size;
    va_t Cold = InvalidVA;
    for (; It != Fields.end() && It->Address - Start <= Size - Word; ++It) {
      const auto At = It->Address;
      if (At % Word || It->Type != Type ||
          !isolatedWord(Fields, It - Fields.begin(), Word))
        continue;
      const auto *Bytes = Image.readVA(At, Word);
      if (!Bytes)
        continue;
      const auto Target = readPtr(Bytes, Word == 8);
      // A section relocation alone does not delimit a list. Reuse this
      // record walk to prove room for both links in one named object.
      // The initializer pair and the text field are checked separately.
      if (Target == At && SelfLinks && Size > 2 * Word &&
          Size - (At - Start) >= 2 * Word) {
        auto [Owner, Inserted] = SelfLinks->try_emplace(
            At, SelfLink{Start, size_t(It - Fields.begin())});
        if (!Inserted && Owner->second.Base != Start)
          Owner->second.Base = InvalidVA;
      }
      if (Patched)
        continue;
      if (callbackTarget(Image, *It, Target, Sites)) {
        Sites.CallbackInitializers.insert(At);
        Sites.CallbackRecords.try_emplace(Start, Size);
        // Only immutable-array candidates can grant local ownership.
        // A mutable initializer is a callback, not a local label.
        if (!Mutable && Cold == InvalidVA && Sites.ColdParts.contains(Target))
          Cold = Target;
        // A standalone callback can name a local function via the text
        // section and an addend. For members of larger dispatch records
        // still require the named function. Both need a matching literal.
        if (Mutable &&
            (Size == Word || It->ELF->Symbol->Type == llvm::ELF::STT_FUNC))
          Paired[Target].push_back(At);
      } else if (Rodata && pointsIntoSection(*It, *Rodata, Target)) {
        // i386 REL carries S + A in the field itself. In a mixed
        // .rodata record a nested table can be the only pointer. Prove
        // both extents without granting array or callback ownership.
        if (!SelfLinks) {
          if (Mutable || Size == Word || Sites.PointerArrays.contains(Start))
            continue;
          const auto Child = Records.find(Target);
          uint64_t ChildSize;
          if (Child != Records.end())
            ChildSize = Child->second;
          else {
            if (!TextOwner)
              continue;
            if (Begin->Address == Start) {
              if (!It->ELF->Symbol->Size)
                Literals.push_back({At, Target, Rodata->VA});
              continue;
            }
            ChildSize = linkedStringBytes(Image, Sites, *Rodata, Index, Target);
          }
          if (!ChildSize ||
              (Start < Target + ChildSize && Target < Start + Size))
            continue;
        }
        DataSlots.push_back({At, Target, Rodata->VA});
      } else if (SelfLinks && At != Start && It->ELF->Symbol &&
                 It->ELF->Symbol->Type == llvm::ELF::STT_OBJECT) {
        // A writable record need not have any callbacks of its own.
        // Require S + 0, not a member address, in the linked REL field.
        const auto &S = *It->ELF->Symbol;
        if (S.Value != Target || S.Size <= Word || !S.isDefined() ||
            S.SectionIndex >= llvm::ELF::SHN_LORESERVE || !S.Name ||
            S.Name->empty() || It->HasExplicitAddend || It->Addend ||
            Image.CodePtrRelocSlots.count(At))
          continue;
        if (Rodata && Rodata->contains(Target) &&
            (!Index.Sections ||
             Index.Sections->lookup(S.SectionIndex) == Rodata) &&
            CallbackSize(Target) == S.Size &&
            fileBackedRecord(Image, *Rodata, Target, S.Size)) {
          MemberFields.emplace_back(&*It, Rodata->VA);
        } else if (Word == 4 && Target != Start) {
          // For another writable record an independent instruction
          // operand must refer to the very same ELF object.
          if (const auto *Use = Index.RecordUses.lookup(Target);
              Use && sameRecordSymbol(*It, *Use))
            MemberFields.emplace_back(&*It, Image.getSectionFor(Target)->VA);
        }
      } else if (SelfLinks && Word == 4 && At != Start && It->ELF->Symbol &&
                 It->ELF->Symbol->Type == llvm::ELF::STT_SECTION &&
                 (Target < Start || Target - Start >= Size) &&
                 namedWritableText(Image, Index, Fields, *It, Target) &&
                 intactDataRecord(Image, Index, Start, Size)) {
        NoteString({At, Target, It->ELF->Symbol->Value});
      } else if (TextOwner && Begin->Address == Start && At != Start &&
                 Begin->ELF->Symbol && It->ELF->Symbol) {
        // In another translation unit the same operations record can
        // retain its own symbol rather than a section plus an addend.
        // Pair it with the first field's validated section, never an
        // interior member or a different table at the same offset.
        const auto &Sym = *It->ELF->Symbol;
        if (Sym.Type == llvm::ELF::STT_OBJECT && Sym.Name &&
            !Sym.Name->empty() && Target == Sym.Value && Target != Start &&
            Sym.SectionIndex == Begin->ELF->Symbol->SectionIndex &&
            Sym.Size > Word && Records.lookup(Target) == Sym.Size &&
            !Image.CodePtrRelocSlots.count(At))
          NamedChildren.push_back({At, Target, Rodata->VA});
      }
    }
    const bool Isolated =
        (Begin == Fields.begin() || Start - (Begin - 1)->Address >= Word) &&
        (It == Fields.end() || It->Address - Start >= Size);
    if (Cold != InvalidVA && Isolated)
      linkedLabelTable(Image, Sites, {Begin, It}, Start, Size, Cold);
    // A mixed record can have just one external reference following
    // its scalars. A linked i386 REL retains the named child rather than
    // its section. Require both complete objects and the exact S + 0 word;
    // this proves no callback, array or address for equal scalar bits.
    if (TextOwner && Isolated && It - Begin == 1 && Begin->Address != Start &&
        Begin->Address % Word == 0 && Begin->Type == Type &&
        Begin->ELF->Symbol &&
        Begin->ELF->Symbol->Type == llvm::ELF::STT_OBJECT) {
      const auto &Sym = *Begin->ELF->Symbol;
      const auto Child = Sym.Value;
      const auto *Bytes = Image.readVA(Begin->Address, Word);
      const auto *Owner = Index.Sections
                              ? Index.Sections->lookup(Sym.SectionIndex)
                              : Image.getSectionFor(Child);
      if (Sym.isDefined() && Sym.SectionIndex < llvm::ELF::SHN_LORESERVE &&
          Sym.Name && !Sym.Name->empty() && Owner == Rodata && Child != Start &&
          Sym.Size > Word && Bytes && readPtr(Bytes, false) == Child &&
          Records.lookup(Child) == Sym.Size &&
          Index.objectSize(Child) == Sym.Size &&
          fileBackedRecord(Image, *Rodata, Start, Size) &&
          fileBackedRecord(Image, *Rodata, Child, Sym.Size) &&
          !Image.hasBytePatchIn(Child, Sym.Size) &&
          (!Rodata->isWritable() ||
           inReadOnlyPrefix(Sites, *Rodata, Child, Sym.Size)) &&
          !Image.CodePtrRelocSlots.count(Begin->Address))
        DataSlots.push_back({Begin->Address, Child, Rodata->VA});
    }
    if (Literals.size() != FirstText) {
      const bool Sparse = Isolated && size_t(It - Begin) < Size / Word;
      const bool Mixed = Sites.CallbackRecords.contains(Start);
      // A table may start with a name but supply an indirect call through
      // a different field. Rebase only the actual initializer, without
      // turning that table base into a data-only load contract.
      const auto Text = llvm::ArrayRef(Literals).drop_front(FirstText);
      if (Sparse && Mixed) {
        for (const auto &Slot : Text)
          if (linkedStringBytes(Image, Sites, *Rodata, Index, Slot.TargetVA))
            NoteString(Slot);
      } else if (Sparse && Text.size() >= 2 && Text.front().SlotVA == Start &&
                 Size % Text.size() == 0 && Size / Text.size() >= 2 * Word &&
                 fileBackedRecord(Image, *Rodata, Start, Size) &&
                 linkedStringFields(Image, Sites, *Rodata, Index, {Begin, It},
                                    Text, Size / Text.size())) {
        // Each row starts with a name. Its remaining words are not slots.
        for (const auto &Slot : Text)
          NoteString(Slot);
      } else if (Sparse && Text.size() >= 2 &&
                 Size == (Text.size() + 1) * Word &&
                 fileBackedRecord(Image, *Rodata, Start, Size) &&
                 linkedStringSequence(Image, Sites, *Rodata, Index, Start,
                                      Size - Word, {Begin, It}, Text)) {
        const auto *End = Image.readVA(Start + Size - Word, Word);
        if (End && !readPtr(End, Word == 8))
          for (const auto &Slot : Text)
            NoteString(Slot);
      }
      if (Sparse && !Mixed && DataSlots.size() != First)
        Pending.push_back({First, DataSlots.size() - First, FirstText,
                           Literals.size() - FirstText});
      else
        Literals.resize(FirstText);
    }
    if (NamedChildren.size() != FirstNamed &&
        !Sites.StringInitializers.contains(Start))
      NamedChildren.resize(FirstNamed);
    if (!SelfLinks || Patched)
      continue;
    if (Sites.CallbackRecords.contains(Start)) {
      if (Isolated)
        linkedCallbackData(Image, Index, Start, Size, {Begin, It}, DataSlots);
      continue;
    }
    if (DataSlots.size() != First) {
      const auto Slots = llvm::ArrayRef(DataSlots).drop_front(First);
      const bool Intact =
          Isolated && intactDataRecord(Image, Index, Start, Size);
      if (Intact && linkedStringSequence(Image, Sites, *Rodata, Index, Start,
                                         Size, {Begin, It}, Slots)) {
        Index.StringTableTargets.try_emplace(Start,
                                             Begin->ELF->Symbol->SectionIndex);
      } else {
        // Adjacent interior names in writable storage prove only their
        // own initializers, not the layout of the surrounding bytes.
        if (Intact && Slots.front().SlotVA - Start >= Word &&
            Slots.back().SlotVA - Start < Size - Word &&
            linkedStringFields(Image, Sites, *Rodata, Index, {Begin, It}, Slots,
                               Word))
          for (const auto &Slot : Slots)
            NoteString(Slot);
        DataSlots.resize(First);
      }
    }
    // Only the initial pointer is known. Never infer a method on the
    // enclosing record or replace its live load by that initial value.
    if (!MemberFields.empty() && Isolated &&
        intactDataRecord(Image, Index, Start, Size))
      for (auto [Field, Owner] : MemberFields) {
        const auto Target = Field->ELF->Symbol->Value;
        DataSlots.push_back({Field->Address, Target, Owner});
        Index.MemberBases.try_emplace(Target, Field);
      }
  }
  // A named operations table can follow its parent in the record walk.
  // Resolve only the parent's own checked children, once, after all direct
  // callbacks are known. Do not infer callback or array ownership transitively.
  const auto HasCallback = [&](const AbsolutePointerRelocation &Slot) {
    return CallbackSize(Slot.TargetVA) != 0;
  };
  for (const auto &Slot : NamedChildren)
    if (HasCallback(Slot))
      DataSlots.push_back(Slot);
  for (const auto &P : Pending) {
    if (llvm::none_of(llvm::ArrayRef(DataSlots).slice(P.FirstChild, P.Children),
                      HasCallback))
      continue;
    for (const auto &Slot :
         llvm::ArrayRef(Literals).slice(P.FirstText, P.Texts))
      if (linkedStringBytes(Image, Sites, *Rodata, Index, Slot.TargetVA))
        DataSlots.push_back(Slot);
  }
  recordAbsolutePointerRelocations(Image, DataSlots);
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
    if (pointsIntoSection(R, Rodata, Target))
      Slots.push_back({At, Target, Rodata.VA});
  }
  recordAbsolutePointerRelocations(Image, Slots);
}

// A named array of pointers to anonymous data has no object symbol for
// the individual targets. Retained absolute relocations against .rodata
// still identify every pointer. Permit interior null slots between two
// proven pointers, but not a missing field for a nonzero word or an
// unproven prefix or suffix. A linker group of stated pointer slots may
// also include a pointer into writable storage but cannot contain holes.
void linkedPointerArrays(BinaryImage &Image, const Section &Data,
                         RelocationRun Run,
                         const llvm::DenseMap<va_t, uint64_t> &Objects,
                         X86LinuxPatchSites &Sites,
                         const Section *WritableMembers = nullptr,
                         const LinkedRecordIndex *Index = nullptr) {
  const auto *Targets = Index ? Image.getSectionByName(".data") : nullptr;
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
    // A .rodata descriptor list can end in an unrelocated NULL. Do
    // not relax the missing-suffix rule for ordinary arrays. On i386
    // require a complete REL for every preceding slot, each pointing
    // at an unambiguous named extent in .data, and prove the final zero.
    // Record the fields only: the terminator is not a pointer relocation.
    if (Targets && Size >= 3 * Word && !readPtr(Bytes + Size - Word, Wide) &&
        pointsIntoSection(*Field, *Targets, readPtr(Bytes, Wide))) {
      if (Index->objectSize(Start) != Size ||
          (Data.isWritable() && !inReadOnlyPrefix(Sites, Data, Start, Size)))
        continue;
      for (; Offset < Size - Word && Field != Fields.end();
           Offset += Word, ++Field) {
        const auto Target = readPtr(Bytes + Offset, Wide);
        if (Field->Address != Start + Offset ||
            !pointsIntoSection(*Field, *Targets, Target))
          break;
        const uint64_t Length = Index->objectSize(Target);
        if (!Length || !intactDataRecord(Image, *Index, Target, Length) ||
            Image.hasBytePatchIn(Target, Length))
          break;
        Slots.push_back({Field->Address, Target, Targets->VA});
      }
      if (Offset != Size - Word ||
          (Field != Fields.end() && Field->Address - Start < Size))
        Slots.resize(First);
      continue;
    }
    for (; Offset < Size && Field != Fields.end(); Offset += Word) {
      const auto Target = readPtr(Bytes + Offset, Wide);
      if (!WritableMembers && !Target && Offset + Word < Size &&
          Field->Address > Start + Offset)
        continue;
      if (Field->Address != Start + Offset)
        break;
      const auto *Owner = &Data;
      if (!pointsIntoSection(*Field, Data, Target)) {
        if (!WritableMembers ||
            !pointsIntoSection(*Field, *WritableMembers, Target))
          break;
        Owner = WritableMembers;
      }
      if (!WritableMembers || !Image.DataPtrRelocSlots.count(Field->Address))
        Slots.push_back({Field->Address, Target, Owner->VA});
      ++Field;
    }
    if (Offset != Size ||
        (Field != Fields.end() && Field->Address - Start < Size))
      Slots.resize(First);
    else
      Sites.PointerArrays.try_emplace(Start, Size);
  }
  if (!Slots.empty())
    recordAbsolutePointerRelocations(Image, Slots);
}

// A linker can concatenate word-sized objects into a single addressable
// array. Keep both boundaries from retained code operands. A single start,
// an arithmetic addend or a different section does not identify an extent.
struct LinkerBounds {
  va_t Begin = InvalidVA;
  va_t End = InvalidVA;
  uint16_t Section = llvm::ELF::SHN_UNDEF;
  llvm::SmallVector<size_t, 2> Fields;
};

using LinkerArrays = llvm::SmallDenseMap<llvm::StringRef, LinkerBounds, 4>;

void noteLinkerBound(const BinaryImage &Image, size_t I, const Section *Data,
                     LinkerArrays &Arrays, LinkerArrays &Sections) {
  const auto &R = Image.Relocations[I];
  const auto &Sym = *R.ELF->Symbol;
  if (Sym.Size || R.Addend || !Sym.Name || Sym.Value % Image.getPointerSize())
    return;
  llvm::StringRef Name(*Sym.Name);
  bool First = Name.consume_front("__start_");
  const bool Array = First || Name.consume_front("__stop_");
  if (Array) {
    if (!Data || !Data->isReadable() || !Data->isWritable() ||
        Data->isExecutable() || Sym.Value < Data->VA ||
        Sym.Value - Data->VA > Data->Size || Name.empty())
      return;
  } else {
    if (Sym.Binding != llvm::ELF::STB_GLOBAL || !Name.consume_front("__"))
      return;
    First = Name.consume_back("_begin");
    if ((!First && !Name.consume_back("_end")) || Name.empty() ||
        !llvm::all_of(Name,
                      [](char C) { return C == '_' || llvm::isAlnum(C); }))
      return;
  }
  const auto *Text = Image.getSectionFor(R.Address);
  auto Rel = llvm::StringRef(R.SectionName);
  if (!Text || !Text->isExecutable() ||
      !Rel.consume_front(R.HasExplicitAddend ? ".rela" : ".rel") ||
      Rel != Text->Name || Text->Size - (R.Address - Text->VA) < 4 ||
      !Image.isCodeRange(R.Address, 4) || Image.hasBytePatchIn(R.Address, 4))
    return;
  const auto *Bytes = Image.readVA(R.Address, 4);
  if (!Bytes)
    return;
  const auto Bits = readLE<uint32_t>(Bytes);
  const va_t Linked =
      R.HasExplicitAddend ? llvm::SignExtend64<32>(Bits) : va_t(Bits);
  if (Linked != Sym.Value)
    return;
  auto &Pair = (Array ? Arrays : Sections)[Name];
  auto &At = First ? Pair.Begin : Pair.End;
  if ((Pair.Section && Pair.Section != Sym.SectionIndex) ||
      (At != InvalidVA && At != Linked)) {
    Pair.Section = llvm::ELF::SHN_ABS;
    return;
  }
  Pair.Section = Sym.SectionIndex;
  At = Linked;
  if (!Array)
    Pair.Fields.push_back(I);
}

// The two labels bounding a complete .data_<name> section are addresses
// supplied by the linker. Independent C objects do not preserve the distance
// between them, even when both happen to have a name at the same byte.
void linkedSectionLabels(BinaryImage &Image, X86LinuxPatchSites &Sites,
                         const LinkerArrays &Sections,
                         const llvm::object::ELFObjectFileBase *File) {
  llvm::SmallDenseMap<uint16_t, const LinkerBounds *, 4> Owners;
  for (const auto &[Name, Pair] : Sections) {
    if (Pair.Section >= llvm::ELF::SHN_LORESERVE || Pair.End == InvalidVA ||
        Pair.Begin >= Pair.End)
      continue;
    const auto *S = Image.getSectionFor(Pair.Begin);
    if (!S || !S->isReadable() || !S->isWritable() || S->isExecutable() ||
        S->VA != Pair.Begin || S->Size != Pair.End - Pair.Begin ||
        Image.hasBytePatchIn(S->VA, S->Size))
      continue;
    llvm::StringRef Stem(S->Name);
    if (!Stem.consume_front(".data_") || Stem != Name)
      continue;
    auto [It, Inserted] = Owners.try_emplace(Pair.Section, &Pair);
    if (!Inserted)
      It->second = nullptr;
  }
  if (Owners.empty())
    return;

  auto Publish = [&](const LinkerBounds &Pair) {
    for (size_t I : Pair.Fields) {
      const va_t Field = Image.Relocations[I].Address;
      const auto Run =
          Sites.CodeRelocations.lookup(Image.getSectionFor(Field)->VA);
      if (I - Run.First >= Run.Count ||
          (I > Run.First && Field - Image.Relocations[I - 1].Address < 4) ||
          (I + 1 < Run.First + Run.Count &&
           Image.Relocations[I + 1].Address - Field < 4))
        return;
    }
    for (size_t I : Pair.Fields) {
      const auto &R = Image.Relocations[I];
      const auto &Sym = *R.ELF->Symbol;
      Image.DataAddressRelocOperands.try_emplace(
          R.Address,
          RelocatedAddressField{uint32_t(Sym.Value), Sym.Value, 4, Pair.Begin});
      Sites.SectionLabels.try_emplace(std::pair{Pair.Begin, Sym.Value},
                                      *Sym.Name);
    }
  };
  if (File) {
    for (const auto &Sec : File->sections()) {
      if (Sec.getIndex() >= llvm::ELF::SHN_LORESERVE)
        continue;
      if (const auto *Pair = Owners.lookup(Sec.getIndex());
          Pair && Pair->Begin == Sec.getAddress() &&
          Pair->End - Pair->Begin == Sec.getSize())
        Publish(*Pair);
    }
  } else {
    for (const auto &[Index, Pair] : Owners)
      if (Pair)
        Publish(*Pair);
  }
}

// An embedded list head has no symbol of its own (for instance after a
// wait queue's lock). Match both unambiguous links to the same member.
// The bytes alone could be unrelated scalar constants.
// A retained symbol can name either the entire object or its section.
// The field pair itself must agree. For REL, circularLinks checked S+A
// in both words; RELA also has to carry that exact addend.
unsigned linkedHeadSection(llvm::ArrayRef<RelocationEntry> Fields, size_t Index,
                           va_t Start, uint64_t Size, va_t DataVA,
                           unsigned Word) {
  const auto &First = Fields[Index];
  if (Index + 1 == Fields.size() || !First.ELF->Symbol)
    return 0;
  const auto &S = *First.ELF->Symbol;
  if (!S.isDefined() || S.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
      (!(S.Type == llvm::ELF::STT_OBJECT && S.Value == Start &&
         S.Size == Size) &&
       !(S.Type == llvm::ELF::STT_SECTION && S.Value == DataVA && !S.Size)))
    return 0;
  const auto &Next = Fields[Index + 1];
  if (!Next.ELF->Symbol || Next.Type != First.Type ||
      Next.Address - First.Address != Word ||
      !isolatedWord(Fields, Index + 1, Word))
    return 0;
  const auto &T = *Next.ELF->Symbol;
  if (T.Type != S.Type || T.SectionIndex != S.SectionIndex ||
      T.Value != S.Value || T.Size != S.Size ||
      (First.HasExplicitAddend &&
       (First.Addend < 0 || First.Addend != Next.Addend ||
        uint64_t(First.Addend) != First.Address - S.Value)))
    return 0;
  return S.SectionIndex;
}

bool isolatedCodeField(const BinaryImage &Image,
                       const X86LinuxPatchSites &Sites, size_t Index) {
  const auto *Text = Image.getSectionFor(Image.Relocations[Index].Address);
  if (!Text || !Text->isExecutable())
    return false;
  const auto Code = Sites.CodeRelocations.lookup(Text->VA);
  return Index >= Code.First && Index - Code.First < Code.Count &&
         isolatedWord(
             llvm::ArrayRef(Image.Relocations).slice(Code.First, Code.Count),
             Index - Code.First, 4);
}

// A one-word mutable sentinel can initially hold its own address. Only
// the retained code operands and the retained initializer move together;
// this does not prove a list, or that later loads still return &sentinel.
using SelfWordReferences = std::map<va_t, llvm::SmallVector<size_t, 2>>;

void linkedSelfWords(BinaryImage &Image, const X86LinuxPatchSites &Sites,
                     const Section &Data,
                     llvm::ArrayRef<RelocationEntry> Fields,
                     SelfWordReferences &References) {
  if (References.empty())
    return;
  const unsigned Word = Image.getPointerSize();
  // The symbols are unsorted. Reject conflicting extents in one pass
  // over them, not once per code operand. Equal-sized aliases are fine.
  for (const auto &S : Image.Symbols) {
    if (!S.Size || S.IsSection || S.IsFunc || S.IsBoundaryGuess ||
        S.Origin != NameOrigin::Stated || !Data.contains(S.Addr) ||
        (S.Size == Word && S.Addr % Word == 0))
      continue;
    auto It = References.lower_bound(llvm::alignDown(S.Addr, Word));
    while (It != References.end() &&
           (It->first < S.Addr || It->first - S.Addr < S.Size))
      It = References.erase(It);
    if (References.empty())
      return;
  }
  for (const auto &[At, Uses] : References) {
    const auto Field = llvm::lower_bound(
        Fields, At, [](const auto &R, va_t VA) { return R.Address < VA; });
    if (Field == Fields.end() || Field->Address != At ||
        !isolatedWord(Fields, Field - Fields.begin(), Word) ||
        !pointsIntoSection(*Field, Data, At) || Field->ELF->Symbol->Size ||
        isLinkedPerCpuOffset(Image, At))
      continue;
    bool Referenced = false;
    for (size_t Index : Uses) {
      const auto &R = Image.Relocations[Index];
      if (R.ELF->Symbol->SectionIndex != Field->ELF->Symbol->SectionIndex ||
          !isolatedCodeField(Image, Sites, Index))
        continue;
      Image.DataAddressRelocOperands.try_emplace(
          R.Address, RelocatedAddressField{uint32_t(At), At, 4, Data.VA});
      Referenced = true;
    }
    if (Referenced)
      recordAbsolutePointerRelocation(Image, At, At, Data.VA);
  }
}

// A text reference to &object (e.g. mutex_lock(&object)) also exposes
// its embedded list links. Validate each pair once, not once per use.
// Only an operand naming the actual head gets address provenance here.
void linkedListHeads(BinaryImage &Image, const X86LinuxPatchSites &Sites,
                     llvm::ArrayRef<RelocationEntry> Fields,
                     const llvm::DenseMap<va_t, uint64_t> &Records,
                     SelfLinkOwners &Links,
                     llvm::ArrayRef<std::pair<size_t, va_t>> References,
                     va_t DataVA) {
  if (References.empty() || Links.empty())
    return;
  const unsigned Word = Image.getPointerSize();
  llvm::SmallDenseMap<std::pair<va_t, unsigned>, bool, 16> Referenced;
  for (auto &[Head, Link] : Links) {
    if (Link.Base == InvalidVA || !circularLinks(Image, Head, Word))
      continue;
    Link.Section = linkedHeadSection(Fields, Link.Index, Link.Base,
                                     Records.lookup(Link.Base), DataVA, Word);
    if (Link.Section)
      Referenced.try_emplace(std::make_pair(Link.Base, Link.Section), false);
  }
  for (auto [Index, Target] : References) {
    const auto &R = Image.Relocations[Index];
    const auto &S = *R.ELF->Symbol;
    const auto It = Links.find(Target);
    const bool Direct =
        It != Links.end() && It->second.Section == S.SectionIndex;
    const auto Base = Direct ? It->second.Base : Target;
    auto Owner = Referenced.find({Base, S.SectionIndex});
    if (Owner == Referenced.end() ||
        (S.Type == llvm::ELF::STT_OBJECT && S.Value != Base))
      continue;
    if (!isolatedCodeField(Image, Sites, Index))
      continue;
    Owner->second = true;
    if (Direct)
      Image.DataAddressRelocOperands.try_emplace(
          R.Address,
          RelocatedAddressField{uint32_t(Target), Target, 4, DataVA});
  }
  for (const auto &[Head, Link] : Links) {
    if (!Link.Section || !Referenced.lookup({Link.Base, Link.Section}))
      continue;
    recordAbsolutePointerRelocation(Image, Head, Head, DataVA);
    recordAbsolutePointerRelocation(Image, Head + Word, Head, DataVA);
  }
}

// Index only named absolute references. SYM_INNER_LABEL has zero size;
// require a strictly enclosing stated assembly extent in the same section.
// A bare name, an end label or the next symbol is not an extent.
struct AssemblyReference {
  const Symbol *Name = nullptr;
  const Symbol *Owner = nullptr;
  bool Ambiguous = false;
  const RelocationEntry *Literal = nullptr;
  llvm::SmallVector<va_t, 0> Slots;

  bool weak() const {
    return Literal && Literal->ELF->Symbol->Binding == llvm::ELF::STB_WEAK;
  }

  bool matches(const RelocationEntry &R) const {
    const auto &Label = *Literal->ELF->Symbol;
    const auto &Sym = *R.ELF->Symbol;
    return R.SymbolIndex == Literal->SymbolIndex &&
           Sym.TableSectionIndex == Label.TableSectionIndex &&
           Sym.SectionIndex == Label.SectionIndex && Sym.Name == Label.Name &&
           Sym.Binding == Label.Binding && Sym.Size == Label.Size;
  }
};

// Pair a weak inner label or a sized assembly body with a separately
// retained initializer. A co-located alias must not bind the word.
void pairAssemblyLabels(const BinaryImage &Image,
                        const LinkedRecordIndex &Index, RelocationRun Data,
                        llvm::ArrayRef<size_t> Slots,
                        std::map<va_t, AssemblyReference> &References) {
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Data.First, Data.Count);
  for (size_t I : Slots) {
    if (I < Data.First || I - Data.First >= Data.Count ||
        !isolatedWord(Fields, I - Data.First, 4))
      continue;
    const auto &R = Image.Relocations[I];
    const auto &Sym = *R.ELF->Symbol;
    auto It = References.find(Sym.Value);
    if (It == References.end() || !It->second.Literal)
      continue;
    auto &Ref = It->second;
    const auto Size = Index.objectSize(R.Address);
    if (Ref.matches(R) && (Ref.weak() ? Size >= 4 : Size == 4) &&
        intactDataRecord(Image, Index, R.Address, Size) &&
        !Image.hasBytePatchIn(R.Address, Size))
      Ref.Slots.push_back(R.Address);
  }
}

void indexAssemblyLabels(const BinaryImage &Image, X86LinuxPatchSites &Sites,
                         std::map<va_t, AssemblyReference> &References) {
  if (References.empty())
    return;
  // Record an interval only at its first interior reference. Carry the
  // farthest end through the sorted keys, not a scan per operand or label.
  const auto Farther = [](const Symbol *A, const Symbol *B) {
    return B && (!A || A->Addr + A->Size < B->Addr + B->Size) ? B : A;
  };
  for (const auto &S : Image.Symbols) {
    if (S.IsSection || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated ||
        S.Name.empty() || S.Addr > References.rbegin()->first)
      continue;
    auto It = References.lower_bound(S.Addr);
    if (It->first == S.Addr) {
      auto &Ref = It->second;
      if (!Ref.weak() || Ref.Slots.empty() || S.Size || S.IsFunc ||
          S.Name == *Ref.Literal->ELF->Symbol->Name) {
        Ref.Ambiguous |= Ref.Name != nullptr;
        Ref.Name = &S;
      }
      ++It;
    }
    if (!S.IsFunc && It != References.end() && It->first - S.Addr < S.Size &&
        S.Size <= InvalidVA - S.Addr && Image.isCodeRange(S.Addr, S.Size))
      It->second.Owner = Farther(It->second.Owner, &S);
  }
  const Symbol *Active = nullptr;
  for (auto &[Address, Ref] : References) {
    Active = Farther(Active, Ref.Owner);
    if (!Ref.Name || Ref.Ambiguous || Ref.Name->IsFunc ||
        (Ref.weak() && (Ref.Slots.empty() || Ref.Name->Size ||
                        Ref.Name->Name != *Ref.Literal->ELF->Symbol->Name)))
      continue;
    const auto *Owner = Ref.Name->Size ? Ref.Name : Active;
    if (!Owner || Address - Owner->Addr >= Owner->Size ||
        !Image.isCodeRange(Owner->Addr, Owner->Size))
      continue;
    Sites.AssemblyLabels.try_emplace(
        Address,
        X86LinuxPatchSites::AssemblyLabel{
            size_t(Ref.Name - Image.Symbols.data()), Owner->Addr, Owner->Size});
    if (Ref.Literal && Ref.Name->Name == *Ref.Literal->ELF->Symbol->Name &&
        Ref.Name->Size == Ref.Literal->ELF->Symbol->Size)
      Sites.CallbackInitializers.insert(Ref.Slots.begin(), Ref.Slots.end());
  }
}

// An in-place pointer comparison or replacement carries two adjacent
// relocations: the word being accessed, then the new callback. The
// initial value can be a different callback. Require an independent
// relocation for that initial word before binding the other target.
bool alternativeCallback(const BinaryImage &Image,
                         const X86LinuxPatchSites &Sites,
                         const LinkedRecordIndex &Index, RelocationRun Data,
                         size_t I, va_t Target) {
  if (!I)
    return false;
  const auto &Ref = Image.Relocations[I - 1];
  const auto &R = Image.Relocations[I];
  const bool Wide = Image.Arch == Arch::X64;
  const unsigned Word = Image.getPointerSize();
  if (R.Address - Ref.Address != 4 ||
      Ref.Type != (Wide ? unsigned(llvm::ELF::R_X86_64_PC32)
                        : unsigned(llvm::ELF::R_386_32)) ||
      !Sites.CallbackEntries.contains(Target) || !Ref.ELF || !Ref.ELF->Symbol ||
      !R.ELF->Ordinal || !isolatedCodeField(Image, Sites, I) ||
      !isolatedCodeField(Image, Sites, I - 1) ||
      Image.hasBytePatchIn(Ref.Address, 8) ||
      Image.functionHasBytePatch(Target))
    return false;
  const auto &S = *Ref.ELF->Symbol;
  const auto Slot = S.Value;
  if (S.Type != llvm::ELF::STT_OBJECT || !S.isDefined() ||
      S.SectionIndex >= llvm::ELF::SHN_LORESERVE || S.Size != Word ||
      Slot % Word || (Wide && Ref.Addend != -8) ||
      Index.objectSize(Slot) != Word || Image.hasBytePatchIn(Slot, Word))
    return false;
  const auto *Bytes = Image.readVA(Ref.Address, 4);
  if (!Bytes)
    return false;
  const auto Bits = readLE<uint32_t>(Bytes);
  if ((Wide ? R.Address + 4 + llvm::SignExtend64<32>(Bits) : va_t(Bits)) !=
      Slot)
    return false;
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Data.First, Data.Count);
  const auto It = llvm::lower_bound(
      Fields, Slot, [](const auto &E, va_t At) { return E.Address < At; });
  const auto *Initial = Image.readVA(Slot, Word);
  if (It == Fields.end() || It->Address != Slot || !Initial ||
      It->Type != (Wide ? unsigned(llvm::ELF::R_X86_64_64)
                        : unsigned(llvm::ELF::R_386_32)) ||
      !isolatedWord(Fields, It - Fields.begin(), Word) || !It->ELF->Symbol)
    return false;
  const auto Value = readPtr(Initial, Wide);
  // The initializer may point at an inner assembler label. It proves
  // pointer storage, not a new function boundary.
  return callbackTarget(Image, *It, Value, Sites) ||
         (!Wide && Sites.CallbackInitializers.count(Slot) &&
          Sites.assemblyLabel(Image, Value));
}

// --emit-relocs can retain the exact operand of CMP even when the
// cursor is a PHI, or SETcc consumes the flags instead of a branch.
// Publish that field only, never every occurrence of its value.
void linkedDataFields(BinaryImage &Image, X86LinuxPatchSites &Sites,
                      const llvm::object::ELFObjectFileBase *File,
                      InitWritableRange DuringInit) {
  if (!Image.LoadsAtLinkAddress || Image.Relocations.empty())
    return;
  const unsigned Word = Image.getPointerSize();
  const bool Wide = Word == 8;
  const auto *Rodata = Image.getSectionByName(".rodata");
  if (Rodata && (!Rodata->isReadable() || Rodata->isExecutable()))
    Rodata = nullptr;
  if (!Rodata || DuringInit.Begin >= DuringInit.End ||
      !Rodata->contains(DuringInit.Begin) ||
      !Rodata->contains(DuringInit.End - 1))
    DuringInit = {};
  LinkedDataRuns DataRuns;
  LinkedRecordIndex Index;
  Index.DuringInit = DuringInit;
  llvm::DenseMap<va_t, uint64_t> Arrays, Records;
  const auto *Writable = Image.getSectionByName(".data");
  const auto *Bss = Image.getSectionByName(".bss");
  llvm::DenseSet<va_t> Heads, Words;
  for (const auto &S : Image.Symbols) {
    if (S.IsFunc && S.Size && !S.Name.empty() && !S.IsBoundaryGuess &&
        S.Origin == NameOrigin::Stated && !S.IsSection) {
      Sites.CallbackEntries.insert(S.Addr);
      continue;
    }
    if (headSymbol(S, Word) && circularLinks(Image, S.Addr, Word))
      Heads.insert(S.Addr);
    if (!S.Size || S.Name.empty() || S.IsFunc || S.IsSection ||
        S.IsBoundaryGuess || S.Origin != NameOrigin::Stated)
      continue;
    const bool InRodata = Rodata && Rodata->contains(S.Addr);
    const auto *Owner = InRodata ? Rodata : Writable;
    const bool InSection = Owner && Owner->contains(S.Addr) &&
                           S.Size <= Owner->Size - (S.Addr - Owner->VA);
    if (InSection || (Bss && Bss->contains(S.Addr) &&
                      S.Size <= Bss->Size - (S.Addr - Bss->VA)))
      Index.Objects.emplace_back(S.Addr, S.Addr + S.Size);
    if (S.Size == Word)
      Words.insert(S.Addr);
    else if (InSection && S.Size % Word == 0 && S.Addr % Word == 0) {
      auto &Objects = Owner == Rodata ? Arrays : Records;
      auto [It, New] = Objects.try_emplace(S.Addr, S.Size);
      if (!New && It->second != S.Size)
        It->second = 0;
    }
  }
  LinkerArrays Ranges, Sections;
  PointerInitializers Initializers;
  llvm::SmallVector<std::pair<size_t, va_t>, 16> Literals;
  llvm::SmallVector<std::pair<size_t, va_t>, 8> Embedded;
  SelfWordReferences Sentinels;
  std::map<va_t, AssemblyReference> Assembly;
  llvm::SmallVector<size_t, 4> AssemblySlots;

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
    // A kernel .rodata section can carry SHF_WRITE. As for larger
    // records, prove the initializer, not an immutable runtime callee.
    // Only a stated word with a text reference merits the field and
    // function-entry checks in linkedRecordFields.
    if (Slot && Rodata && !(R.Address % Word) && Rodata->contains(R.Address) &&
        Word <= Rodata->Size - (R.Address - Rodata->VA) &&
        (Sym.Type == llvm::ELF::STT_FUNC ||
         Sym.Type == llvm::ELF::STT_SECTION) &&
        Image.isCodeAddress(Sym.Value))
      Arrays.try_emplace(R.Address, Word);
    const bool Global = Sym.Binding == llvm::ELF::STB_GLOBAL &&
                        R.Type == Type && (!Wide || !R.Addend);
    const bool WeakInner =
        !Wide && !Sym.Size && Sym.Binding == llvm::ELF::STB_WEAK;
    const bool AssemblyTarget =
        Sym.Type == llvm::ELF::STT_NOTYPE && (Global || WeakInner) &&
        Sym.Name && !Sym.Name->empty() && Image.isCodeAddress(Sym.Value);
    if (AssemblyTarget && Global && Image.isCodeRange(R.Address, 4))
      Assembly.try_emplace(Sym.Value);
    if (AssemblyTarget && !Wide && (WeakInner || Sym.Size)) {
      const auto *Bytes = Image.readVA(R.Address, 4);
      if (!Bytes || readLE<uint32_t>(Bytes) != Sym.Value ||
          Image.hasBytePatchIn(R.Address, 4))
        continue;
      if (Writable && R.Address % Word == 0 && Writable->contains(R.Address))
        AssemblySlots.push_back(I);
      else if (isolatedCodeField(Image, Sites, I)) {
        auto &Ref = Assembly[Sym.Value];
        if (Ref.Literal && !Ref.matches(R))
          Ref.Ambiguous = true;
        Ref.Literal = &R;
      }
      continue;
    }
    // A linker may use the address of a named object as an arithmetic
    // constant (e.g. a page offset). Require independent evidence of
    // pointer identity, not just a symbol with a nonzero size.
    const bool Code = Sym.Type == llvm::ELF::STT_FUNC;
    if (Code ||
        (Sym.Type == llvm::ELF::STT_OBJECT && !Heads.contains(Sym.Value))) {
      const unsigned Width = Slot ? Word : 4;
      const auto *Storage = Image.getSectionFor(R.Address);
      auto Name = llvm::StringRef(R.SectionName);
      // A global alias may have zero size. Only an independently sized
      // function at that exact entry can vouch for its code literal.
      const bool Alias = Code && !Slot && !Sym.Size &&
                         Sym.Binding == llvm::ELF::STB_GLOBAL && Sym.Name &&
                         !Sym.Name->empty() &&
                         Sites.CallbackEntries.contains(Sym.Value);
      if ((!Sym.Size && (!Alias || !isolatedCodeField(Image, Sites, I) ||
                         Image.functionHasBytePatch(Sym.Value))) ||
          (Wide && R.Addend &&
           (Code || Slot || R.Addend < 0 || uint64_t(R.Addend) >= Sym.Size)) ||
          !Storage || !Name.consume_front(Wide ? ".rela" : ".rel") ||
          Storage->Name != Name ||
          Width > Storage->Size - (R.Address - Storage->VA) ||
          Image.hasBytePatchIn(R.Address, Width))
        continue;
      const auto *Owner = Image.getSectionFor(Sym.Value);
      if (!Owner || !Owner->isReadable() || Code != Owner->isExecutable() ||
          Sym.Size > Owner->Size - (Sym.Value - Owner->VA) ||
          (Code ? !Image.isCodeRange(Sym.Value, Alias ? 1 : Sym.Size)
                : (Owner->Name == ".data..percpu" ||
                   isLinkedPerCpuOffset(Image, Sym.Value))))
        continue;
      const auto *Bytes = Image.readVA(R.Address, Width);
      if (!Bytes)
        continue;
      // REL stores the addend in the word. An interior pointer never
      // initializes the enclosing object's sentinel.
      const va_t Linked = Width == 8 ? readLE<uint64_t>(Bytes)
                          : Wide
                              ? llvm::SignExtend64<32>(readLE<uint32_t>(Bytes))
                              : va_t(readLE<uint32_t>(Bytes));
      if (Wide &&
          (Linked < Sym.Value || Linked - Sym.Value != uint64_t(R.Addend)))
        continue;
      if (Linked != Sym.Value) {
        if (!Code && !Slot && Owner == Writable && Linked > Sym.Value &&
            Sym.Size >= 3 * Word && Linked - Sym.Value <= Sym.Size - 2 * Word &&
            Records.lookup(Sym.Value) == Sym.Size &&
            Image.isCodeRange(R.Address, Width) &&
            circularLinks(Image, Linked, Word))
          Embedded.emplace_back(I, Linked);
        continue;
      }
      if (Slot) {
        // A kernel can mark the entire output .rodata section SHF_WRITE
        // for its init-only members. Do not widen the linker bounds.
        const bool Mutable = Code && Storage == Rodata
                                 ? DuringInit.contains(R.Address, Word)
                                 : Storage->isWritable();
        if (Mutable && !Storage->isExecutable())
          Initializers[Sym.Value].push_back(R.Address);
      } else if (Image.isCodeRange(R.Address, Width)) {
        Literals.emplace_back(I, Sym.Value);
        if (!Code && Owner == Writable && Sym.Size > 2 * Word &&
            Records.lookup(Sym.Value) == Sym.Size)
          Embedded.emplace_back(I, Sym.Value);
      }
      continue;
    }
    if (Wide && Slot)
      continue;
    if (Sym.Type == llvm::ELF::STT_NOTYPE)
      noteLinkerBound(Image, I, Writable, Ranges, Sections);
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
    // A local callback's comparison can use the same section-relative
    // relocation as its initializer. A text address alone is insufficient:
    // require an exact entry and an isolated field in the instruction table.
    if (Sym.Type == llvm::ELF::STT_SECTION && !Sym.Size &&
        callbackTarget(Image, R, Target, Sites)) {
      if (isolatedCodeField(Image, Sites, I) &&
          !Image.hasBytePatchIn(R.Address, 4))
        Literals.emplace_back(I, Target);
      continue;
    }
    const Section *Data;
    if (Table) {
      if (Sym.Size || R.Addend || Target != Table->VA + Table->Size)
        continue;
      Data = Table;
    } else {
      if (!Heads.contains(Target)) {
        // The linker can replace a local object's symbol by its section
        // plus addend in all three fields. Keep only the specific code
        // operand, not other occurrences of the same number.
        if (Sym.Type == llvm::ELF::STT_SECTION && !Sym.Size && Writable &&
            Sym.Value == Writable->VA && Writable->contains(Target) &&
            Target % Word == 0) {
          const bool Pair = Records.lookup(Target) > 2 * Word ||
                            circularLinks(Image, Target, Word);
          const bool Single = Words.contains(Target);
          if ((!Pair && !Single) || !Image.isCodeRange(R.Address, 4) ||
              Image.hasBytePatchIn(R.Address, 4))
            continue;
          if (Pair)
            Embedded.emplace_back(I, Target);
          const auto Offset = Target - Writable->VA;
          const auto FileBytes = std::min(Writable->Size, Writable->FileSz);
          if (Single && Offset < FileBytes && Word <= FileBytes - Offset &&
              !Image.hasBytePatchIn(Target, Word)) {
            const auto *Bytes = Image.readVA(Target, Word);
            if (Bytes && readPtr(Bytes, Wide) == Target)
              Sentinels[Target].push_back(I);
          }
        }
        continue;
      }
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

  if (!Sections.empty())
    linkedSectionLabels(Image, Sites, Sections, File);
  if ((!Wide && DataRuns.Arrays && DataRuns.Arrays->Count) ||
      (DataRuns.Initializers && DataRuns.Initializers->Count)) {
    Index.indexObjects();
    if (File) {
      Index.Sections.emplace();
      for (const auto &S : File->sections())
        for (const auto *Owner : {Writable, Bss, Rodata})
          if (Owner && S.getAddress() == Owner->VA &&
              S.getSize() == Owner->Size)
            Index.Sections->try_emplace(S.getIndex(), Owner);
    }
  }
  if (!AssemblySlots.empty() && DataRuns.Initializers &&
      DataRuns.Initializers->Count)
    pairAssemblyLabels(Image, Index, *DataRuns.Initializers, AssemblySlots,
                       Assembly);
  indexAssemblyLabels(Image, Sites, Assembly);
  if (DataRuns.Arrays && DataRuns.Arrays->Count) {
    linkedPointerArrays(Image, *Rodata, *DataRuns.Arrays, Arrays, Sites,
                        nullptr, Wide ? nullptr : &Index);
    Index.RodataFields =
        llvm::ArrayRef(Image.Relocations)
            .slice(DataRuns.Arrays->First, DataRuns.Arrays->Count);
    linkedRecordFields(Image, *DataRuns.Arrays, Wide ? nullptr : Rodata, Arrays,
                       Sites, Initializers, Index);
  }
  if (DataRuns.Initializers && DataRuns.Initializers->Count) {
    const auto &Run = *DataRuns.Initializers;
    // Reuse the exact .data bases observed in code. Index just one
    // independent witness per object; no section-plus-offset guesses.
    if (!Wide)
      for (auto [I, Target] : Embedded) {
        const auto &R = Image.Relocations[I];
        const auto &S = *R.ELF->Symbol;
        if (S.Type == llvm::ELF::STT_OBJECT && S.Value == Target && S.Name &&
            !S.Name->empty() && !R.Addend &&
            !Index.RecordUses.contains(Target) &&
            (!Index.Sections ||
             Index.Sections->lookup(S.SectionIndex) == Writable) &&
            isolatedCodeField(Image, Sites, I) &&
            intactDataRecord(Image, Index, Target, S.Size) &&
            !Image.hasBytePatchIn(Target, S.Size))
          Index.RecordUses.try_emplace(Target, &R);
      }
    SelfLinkOwners SelfLinks;
    linkedRecordFields(Image, Run, Wide ? nullptr : Rodata, Records, Sites,
                       Initializers, Index, &SelfLinks);
    const auto Fields =
        llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
    linkedListHeads(Image, Sites, Fields, Records, SelfLinks, Embedded,
                    Writable->VA);
    // An iterator can form &table[i] by adding the linked base to a
    // scaled index. Embedded already holds checked .data operands. Only
    // a field naming a proved table's exact start may carry its address;
    // an equal integer elsewhere is not relocation evidence.
    if (!Index.StringTableTargets.empty()) {
      for (const auto &[I, Target] : Embedded) {
        const auto LiteralSection = Index.StringTableTargets.lookup(Target);
        if (!LiteralSection || !isolatedCodeField(Image, Sites, I))
          continue;
        const auto &R = Image.Relocations[I];
        const auto &Sym = *R.ELF->Symbol;
        if (Sym.SectionIndex == LiteralSection ||
            (Sym.Type == llvm::ELF::STT_OBJECT && Sym.Value != Target))
          continue;
        Image.DataAddressRelocOperands.try_emplace(
            R.Address,
            RelocatedAddressField{uint32_t(Target), Target, 4, Writable->VA});
      }
    }
    linkedSelfWords(Image, Sites, *Writable, Fields, Sentinels);
    if (!Wide && Rodata)
      linkedWordInitializers(Image, *Rodata, *DataRuns.Initializers, Words);
    // Check every member's own symbol and relocation. Some arrays mix
    // immutable strings with writable strings: on i386 the latter need
    // the linked REL word, not a zero explicit addend.
    if (Rodata && Writable && !Ranges.empty()) {
      llvm::DenseMap<va_t, uint64_t> Groups;
      for (const auto &[Name, Pair] : Ranges) {
        if (Pair.Section >= llvm::ELF::SHN_LORESERVE || Pair.End == InvalidVA ||
            Pair.Begin >= Pair.End || Pair.End - Pair.Begin <= Word)
          continue;
        va_t At = Pair.Begin;
        while (At < Pair.End && Words.contains(At))
          At += Word;
        if (At != Pair.End)
          continue;
        auto [It, New] = Groups.try_emplace(Pair.Begin, Pair.End - Pair.Begin);
        if (!New && It->second != Pair.End - Pair.Begin)
          It->second = 0;
      }
      linkedPointerArrays(Image, *Rodata, *DataRuns.Initializers, Groups, Sites,
                          Writable);
    }
  }

  // A callback can also be compared in a register. All its operands
  // must carry their own exact relocation, including section addends.
  llvm::SmallDenseSet<va_t, 4> Alternatives;
  if (DataRuns.Initializers && DataRuns.Initializers->Count)
    for (auto [I, Target] : Literals)
      if (alternativeCallback(Image, Sites, Index, *DataRuns.Initializers, I,
                              Target))
        Alternatives.insert(Target);

  // A mutable cursor or callback and a code literal naming the same
  // object must compare equal even when the unit is relocated. Record
  // each initializer once, regardless of the number of comparisons.
  for (auto [I, Target] : Literals) {
    const auto &R = Image.Relocations[I];
    auto It = Initializers.find(Target);
    if (It == Initializers.end() && !Alternatives.contains(Target)) {
      // A member initializer proves the base identity, not another
      // initializer for the base itself. Require the same ELF symbol
      // and an isolated, independently retained instruction field.
      const auto *Member = Index.MemberBases.lookup(Target);
      if (!Member || !sameRecordSymbol(*Member, R))
        continue;
    }
    if (It == Initializers.end() && !isolatedCodeField(Image, Sites, I))
      continue;
    const auto *Owner = Image.getSectionFor(Target);
    auto &Operands = Owner->isExecutable() ? Image.CodeAddressRelocOperands
                                           : Image.DataAddressRelocOperands;
    Operands.try_emplace(
        R.Address,
        RelocatedAddressField{uint32_t(Target), Target, 4, Owner->VA});
    if (It == Initializers.end())
      continue;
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

  bool valid() const {
    return !Invalid && Start && Start < Mutable && Mutable <= MutableEnd &&
           MutableEnd <= End;
  }

  std::pair<va_t, va_t> prefix() const {
    if (!valid())
      return {};
    return {Start, Mutable};
  }

  InitWritableRange writableDuringInit() const {
    if (!valid())
      return {};
    return {Mutable, MutableEnd};
  }
};

// A linked kernel generally lacks user-space .eh_frame ownership.
// Index only unambiguous stated hot/cold pairs. Do not delete either
// symbol or infer an edge here; the CFG still needs a real transfer.
InitWritableRange linkedFunctions(const BinaryImage &Image,
                                  X86LinuxPatchSites &Sites,
                                  const llvm::object::ELFObjectFileBase *File) {
  using Logger = X86LinuxPatchSites::Logger;
  llvm::DenseMap<llvm::StringRef, llvm::SmallVector<const Symbol *, 1>> Parents;
  llvm::SmallVector<std::pair<const Symbol *, llvm::StringRef>, 16> Parts;
  llvm::SmallVector<va_t, 1> VerifierLogs;
  LogDataBounds Bounds;
  FtraceTable Ftrace;
  bool AmbiguousReturn = false;
  va_t Guard = InvalidVA, Failure = InvalidVA;
  bool AmbiguousProtector = false;
  const auto Remember = [&](va_t &Slot, va_t Address) {
    AmbiguousProtector |= Slot != InvalidVA && Slot != Address;
    Slot = Address;
  };
  auto Stated = [](const Symbol &S) {
    return S.IsFunc && !S.IsSection && !S.IsBoundaryGuess && S.Size &&
           S.Origin == NameOrigin::Stated;
  };
  for (const auto &S : Image.Symbols) {
    Bounds.observe(S);
    Ftrace.observe(S);
    if (!S.IsFunc && S.Name == "__stack_chk_guard" && !S.IsSection &&
        !S.IsBoundaryGuess && S.Origin == NameOrigin::Stated &&
        S.Size == (Image.Arch == Arch::X64 ? 8u : 4u))
      Remember(Guard, S.Addr);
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
    if (Name == "__stack_chk_fail" && Image.isCodeRange(S.Addr, S.Size))
      Remember(Failure, S.Addr);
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
  if (!AmbiguousProtector && Failure != InvalidVA) {
    // Before the guard was a separate symbol, x86-64 reserved the sixth
    // word of fixed_percpu_data. The zero-based object is deliberately
    // absent from the ELF address index. Require the entire ABI slot in
    // the per-CPU template; MedIR still has to prove the failure edge.
    constexpr unsigned FixedGuard = 5 * 8;
    if (Guard == InvalidVA && Image.Arch == Arch::X64 &&
        isLinkedPerCpuOffset(Image, FixedGuard + 7))
      Guard = FixedGuard;
    if (Guard != InvalidVA)
      Sites.Protector = X86LinuxPatchSites::StackProtector{Guard, Failure};
  }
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
  return Bounds.writableDuringInit();
}

} // namespace

std::optional<X86LinuxAlternative>
x86LinuxSingleAlternative(const BinaryImage &Image, const Symbol &Function) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) || !Image.isELF() ||
      Image.IsRelocatable || !Function.IsFunc || !Function.Size ||
      Function.Addr > InvalidVA - Function.Size ||
      !Image.isCodeRange(Function.Addr, Function.Size) ||
      Image.hasBytePatchIn(Function.Addr, Function.Size))
    return std::nullopt;
  const auto *Table = Image.getSectionByName(".altinstructions");
  const auto *Bank = Image.getSectionByName(".altinstr_replacement");
  if (!Table || !Bank || !Bank->isExecutable() || !Bank->FileSz ||
      Bank->VA > InvalidVA - Bank->FileSz)
    return std::nullopt;
  const auto *Data = tableBytes(Image, Table->VA, Table->Size);
  if (!Data)
    return std::nullopt;

  // asm/alternative.h: s32, s32, u16 cpuid or u32 ft_flags, u8, u8.
  // Section sizes can be divisible by both strides. Check every relative
  // replacement against its section before trusting either interpretation.
  const auto End = Function.Addr + Function.Size;
  std::optional<X86LinuxAlternative> Result;
  bool Identified = false;
  for (unsigned Stride : {12, 14}) {
    if (Table->Size % Stride)
      continue;
    std::optional<X86LinuxAlternative> Match;
    bool Valid = true, Conflict = false;
    for (uint64_t I = 0; I < Table->Size; I += Stride) {
      const auto *P = Data + I;
      const auto Site = relative(Table->VA + I, readLE<int32_t>(P));
      const auto Replacement =
          relative(Table->VA + I + 4, readLE<int32_t>(P + 4));
      const auto Size = P[Stride - 2], Length = P[Stride - 1];
      if (!Site || !Size || *Site > InvalidVA - Size || Length > Size ||
          !Replacement || *Replacement < Bank->VA ||
          !rangeInBounds(*Replacement - Bank->VA, Length, Bank->FileSz)) {
        Valid = false;
        break;
      }
      if (*Site >= End || *Site + Size <= Function.Addr)
        continue;
      if (Match || *Site < Function.Addr || *Site + Size > End || !Length ||
          Image.hasBytePatchIn(*Replacement, Length)) {
        Conflict = true;
        continue;
      }
      Match = X86LinuxAlternative{*Site,
                                  *Replacement,
                                  Stride == 12 ? readLE<uint16_t>(P + 8)
                                               : readLE<uint32_t>(P + 8),
                                  static_cast<uint8_t>(Stride - 10),
                                  Size,
                                  Length};
    }
    if (!Valid)
      continue;
    if (Conflict || Identified)
      return std::nullopt;
    Identified = true;
    Result = Match;
  }
  return Result;
}

const Symbol *X86LinuxPatchSites::assemblyLabel(const BinaryImage &Image,
                                                va_t Target) const {
  const auto It = AssemblyLabels.find(Target);
  if (It == AssemblyLabels.end())
    return nullptr;
  const auto &[Index, Begin, Size] = It->second;
  if (Index >= Image.Symbols.size() || Image.hasBytePatchIn(Begin, Size))
    return nullptr;
  const auto &S = Image.Symbols[Index];
  return S.Addr == Target && !S.IsFunc && !S.IsBoundaryGuess && !S.IsSection &&
                 S.Origin == NameOrigin::Stated && !S.Name.empty()
             ? &S
             : nullptr;
}

// Return the isolated immediate and the rest of its ordered table. The
// next instruction can have its own relocation; no second lookup is needed.
static llvm::ArrayRef<RelocationEntry>
retainedImmediate(const BinaryImage &Image, const X86LinuxPatchSites &Sites,
                  va_t At, unsigned Size, unsigned Width, va_t Target) {
  const bool Wide = Image.Arch == Arch::X64;
  if (Width != 4 || Size <= Width)
    return {};
  const auto *Text = Image.getSectionFor(At);
  if (!Text || Size > Text->Size - (At - Text->VA) ||
      Image.hasBytePatchIn(At, Size))
    return {};
  const auto Run = Sites.CodeRelocations.lookup(Text->VA);
  if (!Run.Count)
    return {};
  const va_t Field = At + Size - Width;
  const auto Fields =
      llvm::ArrayRef(Image.Relocations).slice(Run.First, Run.Count);
  const auto It = llvm::lower_bound(
      Fields, Field, [](const auto &R, va_t PC) { return R.Address < PC; });
  const unsigned Type =
      Wide ? unsigned(llvm::ELF::R_X86_64_32S) : unsigned(llvm::ELF::R_386_32);
  if (It == Fields.end() || It->Address != Field || It->Type != Type ||
      !It->ELF->Symbol || !isolatedWord(Fields, It - Fields.begin(), Width))
    return {};

  // REL carries the linked value in the word itself. For RELA each
  // caller also checks the symbol and addend appropriate to its use.
  const auto *Bytes = Image.readVA(Field, Width);
  if (!Bytes)
    return {};
  const auto Bits = readLE<uint32_t>(Bytes);
  const va_t Linked = Wide ? llvm::SignExtend64<32>(Bits) : va_t(Bits);
  if (Linked != Target)
    return {};
  return Fields.drop_front(It - Fields.begin());
}

bool X86LinuxPatchSites::isSectionExtent(
    const BinaryImage &Image, ExtentField Lower, ExtentField Upper,
    std::optional<ExtentField> TextSub) const {
  const auto Start = Lower.Target, End = Upper.Target;
  if (Image.Arch != Arch::X64 || Image.IsRelocatable ||
      !Image.LoadsAtLinkAddress || End <= Start)
    return false;
  const auto *Section = Image.getSectionFor(Start);
  if (!Section || !Section->isReadable() ||
      Section->isExecutable() != TextSub.has_value() || Section->VA != Start ||
      Section->Size != End - Start ||
      Image.hasBytePatchIn(Start, Section->Size))
    return false;
  const auto Field = [&](ExtentField F) {
    return retainedImmediate(Image, *this, F.At, F.Size, 4, F.Target);
  };
  const auto First = Field(Lower);
  const auto Last = Field(Upper);
  if (First.empty() || Last.empty())
    return false;
  const auto Label = [](const RelocationEntry &R, va_t Target) {
    const auto &S = *R.ELF->Symbol;
    return R.HasExplicitAddend && !R.Addend && R.SymbolIndex &&
           S.TableSectionIndex && S.isDefined() &&
           S.SectionIndex < llvm::ELF::SHN_LORESERVE &&
           S.Binding == llvm::ELF::STB_GLOBAL &&
           S.Type == llvm::ELF::STT_NOTYPE && S.Value == Target && !S.Size &&
           S.Name && !S.Name->empty();
  };
  const auto &A = *First.front().ELF->Symbol;
  const auto &B = *Last.front().ELF->Symbol;
  if (!Label(First.front(), Start) || !Label(Last.front(), End) ||
      A.TableSectionIndex != B.TableSectionIndex ||
      A.SectionIndex != B.SectionIndex)
    return false;
  if (!TextSub)
    return true;
  const auto Base = Field(*TextSub);
  return TextSub->Target == Start && !Base.empty() &&
         Label(Base.front(), Start) &&
         Base.front().SymbolIndex == First.front().SymbolIndex &&
         Base.front().ELF->Symbol->TableSectionIndex == A.TableSectionIndex &&
         Base.front().ELF->Symbol->SectionIndex == A.SectionIndex;
}

std::optional<X86LinuxPatchSites::DataLabel>
X86LinuxPatchSites::indexedDataLabel(const BinaryImage &Image, va_t At,
                                     unsigned Size, va_t Target) const {
  if (Image.Arch != Arch::X86 || Image.IsRelocatable ||
      !Image.LoadsAtLinkAddress)
    return std::nullopt;
  const auto Fields = retainedImmediate(Image, *this, At, Size, 4, Target);
  if (Fields.empty())
    return std::nullopt;
  const auto &R = Fields.front();
  const auto &S = *R.ELF->Symbol;
  if (!R.SymbolIndex || !S.TableSectionIndex || S.Size || !S.isDefined() ||
      S.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
      S.Binding != llvm::ELF::STB_GLOBAL || S.Type != llvm::ELF::STT_NOTYPE ||
      !S.Name || S.Name->empty())
    return std::nullopt;
  // REL stores S + A, which can precede S. Check the actual interval,
  // without treating the distance to the label as an object size.
  const auto *Data = Image.getSectionFor(S.Value);
  const auto Begin = std::min(S.Value, Target);
  const auto Length = std::max(S.Value, Target) - Begin + 1;
  if (!Data || Data->Name != ".rodata" || !Data->isReadable() ||
      Data->isExecutable() || !Data->contains(Target) ||
      !fileBackedRecord(Image, *Data, Begin, Length) ||
      !isX86LinuxLogData(Image, Begin, Length))
    return std::nullopt;
  return DataLabel{S.Value, S.TableSectionIndex, R.SymbolIndex, S.NameOffset,
                   S.SectionIndex};
}

std::optional<va_t> X86LinuxPatchSites::literalSuffixOwner(
    const BinaryImage &Image, va_t Start, uint64_t Length, va_t Full,
    unsigned FullSize, va_t Part, unsigned PartSize) const {
  const bool Wide = Image.Arch == Arch::X64;
  if (Full == Part || Length < 2 || Length > limits::kMaxStringScanLen ||
      Length > InvalidVA - Start || !isX86LinuxLogData(Image, Start, Length))
    return std::nullopt;
  const auto *Data = Image.getSectionFor(Start);
  if (!Data || Data->Name != ".rodata" || !Data->isReadable() ||
      Data->isExecutable() || !Data->contains(Start + Length - 1) ||
      !fileBackedRecord(Image, *Data, Start, Length))
    return std::nullopt;
  const auto *Text = Image.readVA(Start, Length);
  if (!Text || Text[Length - 1] ||
      strings::detail::textASCIIPrefix(Text, Length) != Length - 1)
    return std::nullopt;
  const auto Base = retainedImmediate(Image, *this, Full, FullSize, 4, Start);
  const auto Tail = retainedImmediate(Image, *this, Part, PartSize, 4,
                                      Wide ? Start : Start + Length);
  if (Base.empty() || Tail.empty())
    return std::nullopt;
  const auto &A = *Base.front().ELF->Symbol;
  const auto &B = *Tail.front().ELF->Symbol;
  if (A.Type != llvm::ELF::STT_SECTION || A.Value != Data->VA ||
      !A.isDefined() || A.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
      A.SectionIndex != B.SectionIndex || A.Size || B.Size)
    return std::nullopt;
  if (Wide) {
    if (B.Type != llvm::ELF::STT_SECTION || B.Value != A.Value ||
        Base.front().Addend < 0 || Base.front().Addend != Tail.front().Addend ||
        uint64_t(Base.front().Addend) != Start - Data->VA)
      return std::nullopt;
  } else if (B.Type != llvm::ELF::STT_NOTYPE ||
             B.Binding != llvm::ELF::STB_LOCAL || B.Value != Start || !B.Name ||
             B.Name->empty()) {
    return std::nullopt;
  }
  return Data->VA;
}

std::optional<va_t>
X86LinuxPatchSites::copySourceOwner(const BinaryImage &Image, va_t At,
                                    unsigned Size, va_t Target) const {
  if (Image.Arch != Arch::X64 || Image.IsRelocatable ||
      !Image.LoadsAtLinkAddress)
    return std::nullopt;
  const auto Fields = retainedImmediate(Image, *this, At, Size, 4, Target);
  if (Fields.size() < 2)
    return std::nullopt;
  // No scalar addend, peer access, or member offset establishes this
  // base. The instruction must name a complete read-only object.
  const auto &Object = *Fields.front().ELF->Symbol;
  if (Object.Type != llvm::ELF::STT_OBJECT || !Object.isDefined() ||
      Object.SectionIndex >= llvm::ELF::SHN_LORESERVE || !Object.Name ||
      Object.Name->empty() || !Object.Size || Object.Value != Target ||
      Fields.front().Addend)
    return std::nullopt;
  const auto &Use = Fields[1];
  const auto Address = At + Size;
  if (Use.Address != Address + 1 ||
      (Use.Type != llvm::ELF::R_X86_64_PLT32 &&
       Use.Type != llvm::ELF::R_X86_64_PC32) ||
      Use.Addend != -4 || !Use.ELF->Symbol || !isolatedWord(Fields, 1, 4))
    return std::nullopt;
  const auto &Function = *Use.ELF->Symbol;
  if (Function.Type != llvm::ELF::STT_FUNC || !Function.isDefined() ||
      Function.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
      (Function.Binding != llvm::ELF::STB_GLOBAL &&
       Function.Binding != llvm::ELF::STB_WEAK) ||
      !Function.Name || *Function.Name != "memcpy" || !Function.Size ||
      !CallbackEntries.contains(Function.Value) ||
      !Image.isCodeRange(Function.Value, Function.Size) ||
      Image.hasBytePatchIn(Function.Value, Function.Size))
    return std::nullopt;
  const auto *Bytes = Image.readVA(Address, 5);
  if (!Bytes || !Image.isCodeRange(Address, 5) ||
      Image.hasBytePatchIn(Address, 5))
    return std::nullopt;
  const auto Call = decodeDirectBranch(Image.Arch, Image.Mode, Bytes, 5,
                                       Address, {.Calls = true});
  if (!Call || Call->target() != Function.Value)
    return std::nullopt;
  const auto *Data = Image.getSectionFor(Target);
  if (!Data || Data->Name != ".rodata" || !Data->isReadable() ||
      Data->isExecutable() || Object.Size > Data->Size - (Target - Data->VA) ||
      (Data->isWritable() &&
       !inReadOnlyPrefix(*this, *Data, Target, Object.Size)) ||
      !Image.readVA(Target, Object.Size) ||
      Image.hasBytePatchIn(Target, Object.Size))
    return std::nullopt;
  return Data->VA;
}

bool X86LinuxPatchSites::assemblyStoreDestination(const BinaryImage &Image,
                                                  va_t At, unsigned Size,
                                                  va_t Slot,
                                                  va_t Target) const {
  if (Image.Arch != Arch::X86 || Size <= 8 ||
      !CallbackInitializers.count(Slot) || Image.hasBytePatchIn(Slot, 4))
    return false;
  const auto *Label = assemblyLabel(Image, Target);
  const auto *Bytes = Image.readVA(Slot, 4);
  if (!Label || !Label->Size || !Bytes || readLE<uint32_t>(Bytes) != Target)
    return false;
  // In MOV [disp32], imm32, the displacement is itself the final field
  // before the immediate. It must name the complete pointer object.
  const auto Fields = retainedImmediate(Image, *this, At, Size - 4, 4, Slot);
  if (Fields.size() < 2 || Fields[1].Address != At + Size - 4 ||
      !Fields[1].ELF->Symbol ||
      Fields[1].ELF->Symbol->Binding != llvm::ELF::STB_GLOBAL)
    return false;
  const auto &S = *Fields.front().ELF->Symbol;
  return S.Type == llvm::ELF::STT_OBJECT && S.isDefined() &&
         S.SectionIndex < llvm::ELF::SHN_LORESERVE && S.Value == Slot &&
         S.Size == 4;
}

std::optional<va_t> X86LinuxPatchSites::immediateOwner(
    const BinaryImage &Image, va_t At, unsigned Size, unsigned Width,
    va_t Target, va_t CursorBase, bool RequireNamedCode) const {
  const bool Wide = Image.Arch == Arch::X64;
  const bool Label =
      !CallbackEntries.contains(Target) && !Image.isDataAddress(Target);
  if (Label && (CursorBase != InvalidVA || !Image.isCodeAddress(Target)))
    return std::nullopt;
  const auto Fields = retainedImmediate(Image, *this, At, Size, Width, Target);
  if (Fields.empty())
    return std::nullopt;
  const auto *It = Fields.begin();
  const auto &Sym = *It->ELF->Symbol;
  if (callbackTarget(Image, *It, Target, *this)) {
    // An absolute relocation against the actual function is independent
    // of how the word is used, e.g. passed on to an unselected callee.
    // A section-relative seed may instead participate in offset arithmetic.
    if (RequireNamedCode &&
        (Sym.Type != llvm::ELF::STT_FUNC || !Sym.Name || Sym.Name->empty() ||
         Image.hasBytePatchIn(Target, Sym.Size)))
      return std::nullopt;
    return Image.getSectionFor(Target)->VA;
  }
  if (!Sym.isDefined() || Sym.SectionIndex >= llvm::ELF::SHN_LORESERVE ||
      Target < Sym.Value ||
      (Wide && (It->Addend < 0 || Target - Sym.Value != uint64_t(It->Addend))))
    return std::nullopt;
  // A linker-retained address of an assembly label is evidence for
  // this operand, not a new function boundary or a callback table member.
  // Use the entry itself as owner, distinct from a section plus addend.
  if (Label) {
    if (Sym.Type != llvm::ELF::STT_NOTYPE ||
        (Sym.Binding != llvm::ELF::STB_GLOBAL &&
         (Wide || Sym.Binding != llvm::ELF::STB_WEAK)) ||
        Sym.Value != Target || !Sym.Name)
      return std::nullopt;
    const auto *S = assemblyLabel(Image, Target);
    if (!S || S->Size != Sym.Size || S->Name != *Sym.Name)
      return std::nullopt;
    return Target;
  }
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
             Target - Sym.Value > Sym.Size ||
             Sym.Size > Data->Size - (Sym.Value - Data->VA)) {
    return std::nullopt;
  } else if (CursorBase != InvalidVA) {
    // The walk established its endpoint. A relocation for the last
    // element, like one for one-past, must name that same complete array.
    const auto *Array = Image.findSymbolAt(CursorBase);
    if (Sym.Value != CursorBase || !Array || Sym.Size != Array->Size)
      return std::nullopt;
  } else if (Target - Sym.Value == Sym.Size) {
    // A linker-ordered dispatch table can compare &first[1] with &second.
    // Rebase the one-past literal to the same address as the next record
    // only when both extents are independently proved and still intact.
    const auto NextSize = CallbackRecords.lookup(Target);
    if (!NextSize || CallbackRecords.lookup(Sym.Value) != Sym.Size ||
        Image.hasBytePatchIn(Sym.Value, Sym.Size) ||
        Image.hasBytePatchIn(Target, NextSize))
      return std::nullopt;
  }
  return Data->VA;
}

bool X86LinuxPatchSites::hasUnrelocatedLea(const BinaryImage &Image, va_t At,
                                           unsigned Size) const {
  return hasUnrelocatedInstruction(Image, At, Size);
}

bool X86LinuxPatchSites::hasUnrelocatedInstruction(const BinaryImage &Image,
                                                   va_t At,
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

static std::optional<va_t> staticCallTarget(const BinaryImage &Image,
                                            va_t Entry) {
  if ((Image.Arch != Arch::X86 && Image.Arch != Arch::X64) ||
      !Image.isCodeRange(Entry, 8) || Image.hasBytePatchIn(Entry, 8))
    return std::nullopt;
  const auto *P = Image.readVA(Entry, 8);
  if (!P || P[0] != 0xe9 || P[5] != 0x0f || P[6] != 0xb9 || P[7] != 0xcc)
    return std::nullopt;
  const auto Jump =
      decodeDirectBranch(Image.Arch, Image.Mode, P, 5, Entry, {.Jumps = true});
  return Jump ? Jump->target() : std::nullopt;
}

std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             const Symbol &S) {
  if (!S.IsFunc || S.IsBoundaryGuess || S.Origin != NameOrigin::Stated ||
      S.Size != 8 || !llvm::StringRef(S.Name).starts_with("__SCT__"))
    return std::nullopt;
  return staticCallTarget(Image, S.Addr);
}

std::optional<va_t> x86LinuxStaticCallTarget(const BinaryImage &Image,
                                             va_t Entry) {
  if (!Image.X86LinuxSites ||
      !llvm::binary_search(Image.X86LinuxSites->StaticCallEntries, Entry))
    return std::nullopt;
  return staticCallTarget(Image, Entry);
}

bool isX86LinuxPatchableEntry(const BinaryImage &Image, va_t Entry) {
  if (isX86LinuxTracedEntry(Image, Entry))
    return true;
  return Image.X86LinuxSites &&
         llvm::binary_search(Image.X86LinuxSites->StaticCallEntries, Entry) &&
         !Image.hasBytePatchIn(Entry, 8);
}

const X86LinuxPatchSites::LabelTable *
x86LinuxLabelTable(const BinaryImage &Image, va_t Parent) {
  if (!Image.X86LinuxSites)
    return nullptr;
  const auto &Tables = Image.X86LinuxSites->LabelTables;
  const auto It = Tables.find(Parent);
  if (It == Tables.end() || It->second.Base == InvalidVA)
    return nullptr;
  const auto &Table = It->second;
  return x86LinuxColdPart(Image, Table.Cold) &&
                 isX86LinuxLogData(Image, Table.Base, Table.Bytes)
             ? &Table
             : nullptr;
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
  const auto *Sec = Image.getSectionFor(Addr);
  const auto *Seg = Image.getSegmentFor(Addr);
  return Sec && Sec->Name == ".rodata" && !Sec->isExecutable() &&
         inReadOnlyPrefix(*Image.X86LinuxSites, *Sec, Addr, Size) && Seg &&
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
  const auto DuringInit = linkedFunctions(Image, *Sites, File);
  linkedDataFields(Image, *Sites, File, DuringInit);
  if (!Sites->CodeRelocations.empty() || !Sites->CallbackInitializers.empty() ||
      !Sites->Warnings.empty() || !Sites->FatalBugs.empty() ||
      !Sites->Jumps.empty() || !Sites->RegisterFixups.empty() ||
      !Sites->ColdParts.empty() || !Sites->Loggers.empty() ||
      !Sites->FtraceSites.empty() || !Sites->StaticCallEntries.empty() ||
      Sites->FtraceProbe != InvalidVA || Sites->ReturnThunk != InvalidVA ||
      Sites->Protector)
    Image.X86LinuxSites = std::move(Sites);
}

} // namespace neverd
