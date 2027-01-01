//===- AArch64LinuxVectors.cpp - Linux exception vector ranges
//--------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxVectors.h"

#include "AArch64LinuxEntry.h"
#include "AArch64LinuxGuest.h"

#include "llvm/ADT/StringSwitch.h"

#include <cstring>

namespace neverd::linux_arm64 {

// Both inline and split HVC handling start in an EL1 synchronous
// vector. Verify the exception stack save and the ESR_EL2 class test.
bool isHostSyncSlot(const uint8_t *Slot) {
  return readLE<uint32_t>(Slot) == 0xa9bf07e0 &&     // stp x0,x1,[sp,#-16]!
         readLE<uint32_t>(Slot + 4) == 0xd53c5200 && // mrs x0,esr_el2
         readLE<uint32_t>(Slot + 8) == 0xd35a7c00 && // ubfx x0,x0,#26,#6
         readLE<uint32_t>(Slot + 12) == 0xf100581f;  // cmp x0,#EC_HVC64
}

void HypVectorTables::record(llvm::StringRef Name, va_t Address) {
  if (Name == "__hyp_stub_vectors")
    Stub = Address;
  else if (Name == "hibernate_el2_vectors")
    Hibernate = Address;
  else if (Name == "enter_vhe")
    EnterVHE = Address;
  else {
    const bool NVHE = Name.consume_front("__kvm_nvhe_");
    if (Name == "__kvm_hyp_vector")
      KVM[NVHE] = Address;
    else if (Name == "__guest_exit_panic")
      Panic[NVHE] = Address;
  }
}

// A bare stub vector branches straight to a parked B .; an invalid
// KVM slot saves the incoming pair before branching to a panic stub.
std::optional<va_t>
HypVectorTables::slot(const BinaryImage &Image,
                      const AArch64LinuxKernelMetadata &Metadata, va_t Table,
                      unsigned Index, std::optional<va_t> GuestPanic) const {
  if (Table > InvalidVA - Bytes || (Table - Slide) % Bytes)
    return std::nullopt;
  const va_t Start = Table + Index * Stride;
  const auto *P = fileBytes(Image, Start, GuestPanic ? 16 : 4, true);
  if (!P)
    return std::nullopt;
  unsigned Offset = 0;
  if (GuestPanic) {
    if (readLE<uint32_t>(P) != aarch64::kNop ||
        readLE<uint32_t>(P + 4) != 0xa9bf07e0)
      return std::nullopt;
    Offset = readLE<uint32_t>(P + 8) == 0xd503249f ? 12 : 8; // optional BTI j
  }
  const auto Jump = readLE<uint32_t>(P + Offset);
  if (!branch::A64Branch.matches(Jump))
    return std::nullopt;
  const auto Entry = branch::a64BranchTarget(Jump, Start + Offset);
  if (!Entry || *Entry - Table < Bytes ||
      hasPatch(Metadata.ReplacementRanges, Start, Start + Offset + 4) ||
      Metadata.isReplacementStorage(*Entry))
    return std::nullopt;
  const auto *Handler = fileBytes(Image, *Entry, 4, true);
  if (!Handler)
    return std::nullopt;
  const auto Tail = readLE<uint32_t>(Handler);
  if (!branch::A64Branch.matches(Tail) ||
      branch::a64BranchTarget(Tail, *Entry) != GuestPanic.value_or(*Entry))
    return std::nullopt;
  return Entry;
}

bool HypVectorTables::reaches(const BinaryImage &Image,
                              const AArch64LinuxKernelMetadata &Metadata,
                              llvm::StringRef Name, va_t Entry) const {
  const auto Park = llvm::StringSwitch<unsigned>(Name)
                        .Case("el2_sync_invalid", 0)
                        .Case("el2_irq_invalid", 1)
                        .Case("el2_fiq_invalid", 2)
                        .Case("el2_error_invalid", 3)
                        .Case("el1_sync_invalid", 12)
                        .Case("el1_irq_invalid", 13)
                        .Case("el1_fiq_invalid", 14)
                        .Case("el1_error_invalid", 15)
                        .Default(16);
  if (Park < 16 && (slot(Image, Metadata, Stub, Park) == Entry ||
                    slot(Image, Metadata, Hibernate, Park) == Entry))
    return true;
  const bool NVHE = Name.consume_front("__kvm_nvhe_");
  const auto Index = llvm::StringSwitch<unsigned>(Name)
                         .Case("el2t_sync_invalid", 0)
                         .Case("el2t_irq_invalid", 1)
                         .Case("el2t_fiq_invalid", 2)
                         .Case("el2t_error_invalid", 3)
                         .Case("el2h_irq_invalid", 5)
                         .Case("el2h_fiq_invalid", 6)
                         .Case("el1_fiq_invalid", 10)
                         .Default(16);
  return Index < 16 && Panic[NVHE] != InvalidVA &&
         fileBytes(Image, Panic[NVHE], 4, true) &&
         !Metadata.isReplacementStorage(Panic[NVHE]) &&
         slot(Image, Metadata, KVM[NVHE], Index, Panic[NVHE]) == Entry;
}

// Older flat Images omit every nVHE label. Within the proven guest
// window, require all six invalid EL2 slots to select consecutive
// branches to this exact panic path. Some kernels also route EL1 FIQ
// to a seventh stub; never infer its presence from adjacency.
void HypVectorTables::publishUnnamed(BinaryImage &Image,
                                     AArch64LinuxKernelMetadata &Metadata,
                                     const PatchRanges &PatchWords, va_t Begin,
                                     va_t Limit, va_t GuestPanic) const {
  const auto Padding = (Slide - Begin) % Bytes;
  if (Limit - Begin < Padding + Bytes ||
      !fileBytes(Image, Begin, Limit - Begin, true))
    return;
  for (va_t Table = Begin + Padding; Table <= Limit - Bytes; Table += Bytes) {
    const auto First = slot(Image, Metadata, Table, 0, GuestPanic);
    if (!First || *First < Begin || *First >= Table ||
        hasPatch(PatchWords, Table, Table + Bytes))
      continue;
    unsigned Count = 1;
    for (unsigned Index : {1u, 2u, 3u, 5u, 6u, 10u}) {
      if (slot(Image, Metadata, Table, Index, GuestPanic) != *First + Count * 4)
        break;
      ++Count;
    }
    if (Count < 6 || hasPatch(PatchWords, *First, *First + Count * 4))
      continue;
    for (unsigned I = 0; I < Count; ++I) {
      const auto Entry = *First + I * 4;
      Image.Symbols.push_back(Symbol::makeFunc(Entry, 4));
      Metadata.RoutineABIs.emplace(Entry,
                                   AArch64LinuxRoutineABI::MachineContinuation);
    }
    // Without nVHE names, use this independently anchored table as
    // the dispatch target. Adjacency alone never proves another array.
    auto Anonymous = *this;
    Anonymous.KVM[1] = Table;
    for (const auto &[Name, Entry] :
         {std::pair{"__kvm_nvhe___kvm_hyp_vector", Table},
          std::pair{"__kvm_nvhe___bp_harden_hyp_vecs", Table + Bytes}}) {
      if (const auto Size = Anonymous.extent(Image, Metadata, PatchWords, Name,
                                             Entry, Limit - Entry)) {
        Image.Symbols.push_back(Symbol::makeFunc(Entry, Size));
        Metadata.VectorEnds.emplace(Entry, Entry + Size);
        Metadata.RoutineABIs.emplace(Entry,
                                     AArch64LinuxRoutineABI::ExceptionVectors);
        if (Entry == Table) {
          Anonymous.Panic[1] = GuestPanic;
          Anonymous.handlers(Image, Metadata, PatchWords, true)
              .publishNVHE(Image, Metadata, nullptr);
        }
      }
    }
    return;
  }
}

// A hardware table has no separate exception handlers or static keys to
// import. The hardening tables do have alternatives, checked per slot below.
bool hasForeignSite(const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                    va_t End) {
  const auto Jump = llvm::lower_bound(
      Metadata.JumpLabels, Begin,
      [](const auto &Item, va_t Address) { return Item.Site < Address; });
  return (Jump != Metadata.JumpLabels.end() && Jump->Site < End) ||
         !Metadata.exceptionSitesIn(Begin, End).empty() ||
         hasPatch(Metadata.ReplacementRanges, Begin, End);
}

namespace {

constexpr auto Stride = HypVectorTables::Stride;
constexpr auto Page = HypVectorTables::Bytes;
constexpr unsigned LastSlot = Page - Stride;
constexpr uint32_t ESB = 0xd503221f;
constexpr uint32_t PushPair = 0xa9bf07e0; // stp x0,x1,[sp,#-16]!
constexpr uint32_t BTIJ = 0xd503249f;

// Linux hyp-entry.S dispatches to a per-slot handler after saving x0/x1.
// BTI J, when present, is part of the landing pad, not another entry.
unsigned dispatchOffset(const uint8_t *Slot) {
  const auto First = readLE<uint32_t>(Slot);
  if ((First != aarch64::kNop && First != ESB) ||
      readLE<uint32_t>(Slot + 4) != PushPair)
    return 0;
  return readLE<uint32_t>(Slot + 8) == BTIJ ? 12 : 8;
}

std::optional<va_t> externalTarget(const BinaryImage &Image,
                                   const AArch64LinuxKernelMetadata &Metadata,
                                   va_t Entry, va_t Site, uint32_t Word) {
  const auto Delta = branchDisplacement(Word);
  if (!Delta || isAArch64CallWord(Word))
    return std::nullopt;
  auto Target = relativeAddress(Site, *Delta);
  if (!Target || *Target - Entry < Page ||
      !fileBytes(Image, *Target, 4, true) ||
      Metadata.isReplacementStorage(*Target))
    return std::nullopt;
  return Target;
}

bool isPadding(const uint8_t *Slot, unsigned Begin, uint32_t Fill) {
  for (unsigned I = Begin; I < Stride; I += 4)
    if (readLE<uint32_t>(Slot + I) != Fill)
      return false;
  return true;
}

// hyp-stub.S uses a single B per slot; .align fills only the gaps. Slot
// eight accepts HVC_SET_VECTORS and may share its handler with EL2h.
// hibernate-asm.S has a distinct restore through X24 instead.
std::optional<va_t> stubSync(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Metadata,
                             const PatchRanges &PatchWords, va_t Table,
                             bool Hibernate) {
  const va_t Slot = Table + 8 * Stride;
  const auto *P = fileBytes(Image, Slot, 4, true);
  if (!P || !branch::A64Branch.matches(readLE<uint32_t>(P)) ||
      hasPatch(PatchWords, Slot, Slot + 4))
    return std::nullopt;
  const auto Target =
      externalTarget(Image, Metadata, Table, Slot, readLE<uint32_t>(P));
  const auto Length = Hibernate ? 8u : 24u;
  if (!Target || *Target > InvalidVA - Length ||
      hasPatch(PatchWords, *Target, *Target + Length) ||
      hasForeignSite(Metadata, *Target, *Target + Length))
    return std::nullopt;
  const auto *Code = fileBytes(Image, *Target, Length, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  if (Hibernate) {
    if (word(0) != 0xd51cc018 || word(4) != 0xd69f03e0)
      return std::nullopt;
  } else if (word(0) != 0xf100001f || word(4) != 0x54000061 ||
             word(8) != 0xd51cc001 || !branch::A64Branch.matches(word(12)) ||
             word(16) != 0xf1000c1f || (word(20) & 0xff00001f) != 0x54000000) {
    return std::nullopt;
  }
  return Target;
}

uint64_t stubSize(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const PatchRanges &PatchWords, va_t Entry, uint64_t Limit,
                  bool Hibernate) {
  constexpr unsigned Size = LastSlot + 4;
  if (Limit < Size || Entry > InvalidVA - Page ||
      hasForeignSite(Metadata, Entry, Entry + Size) ||
      hasPatch(PatchWords, Entry, Entry + Size))
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  const auto Sync = stubSync(Image, Metadata, PatchWords, Entry, Hibernate);
  if (!Code || !Sync)
    return 0;
  va_t Parks[8];
  for (unsigned I = 0; I < 16; ++I) {
    const auto *Slot = Code + I * Stride;
    const auto Jump = readLE<uint32_t>(Slot);
    if (!branch::A64Branch.matches(Jump) ||
        (I != 15 && !isPadding(Slot, 4, aarch64::kNop)))
      return 0;
    const auto Target =
        externalTarget(Image, Metadata, Entry, Entry + I * Stride, Jump);
    if (!Target)
      return 0;
    if (I == 8 || (!Hibernate && I == 4 && *Target == *Sync))
      continue;
    // Each invalid exception class parks at its own B .; the two
    // groups of four use the same handlers in the repeated slots.
    const unsigned Index = (I >= 8 ? 4 : 0) + I % 4;
    if (I < 4 || I == 12 || (I >= 9 && I < 12)) {
      const auto *Handler = fileBytes(Image, *Target, 4, true);
      if (readLE<uint32_t>(Handler) != 0x14000000 ||
          hasPatch(PatchWords, *Target, *Target + 4))
        return 0;
      Parks[Index] = *Target;
    } else if (*Target != Parks[Index])
      return 0;
  }
  return Size;
}

// trans_pgd-asm.S is copied as a single VBAR page. The labels precede
// .align, so each invalid slot loops through the NOPs following the
// previous slot, not through a handler outside the table. The one longer
// slot handles both vector replacement and the soft restart handoff.
uint64_t transPgdSize(const BinaryImage &Image,
                      const AArch64LinuxKernelMetadata &Metadata,
                      const PatchRanges &PatchWords, va_t Entry, uint64_t Limit,
                      const KernelSymbols *Flat) {
  if ((Limit != Page && !(Flat && Limit == 4)) || Entry > InvalidVA - Page ||
      hasForeignSite(Metadata, Entry, Entry + Page) ||
      hasPatch(PatchWords, Entry, Entry + Page))
    return 0;
  const auto *Code = fileBytes(Image, Entry, Page, true);
  if (!Code)
    return 0;
  constexpr uint32_t Sync[] = {
      0xf100001f, 0x54000081, 0xd51cc001, 0xaa1f03e0, 0xd69f03e0, // SET_VECTORS
      0xf100041f, 0x540000c1, 0xaa0203e0, 0xaa0403e2, 0xaa0103e4,
      0xaa0303e1, 0xd61f0080,              // SOFT_RESTART: BR X4
      0xd2a175a0, 0xf2994220, 0xd69f03e0}; // HVC_STUB_ERR
  unsigned Label = 0;
  for (unsigned I = 0; I < Page; I += Stride) {
    const auto *Slot = Code + I;
    const bool Handler = I == Page / 2;
    const unsigned Used = Handler ? sizeof(Sync) : 4;
    if (Handler) {
      for (unsigned J = 0; J < Used; J += 4)
        if (readLE<uint32_t>(Slot + J) != Sync[J / 4])
          return 0;
    } else {
      const auto B = readLE<uint32_t>(Slot);
      if (!branch::A64Branch.matches(B) ||
          branch::a64BranchTarget(B, I) != Label)
        return 0;
    }
    if (!isPadding(Slot, Used, aarch64::kNop))
      return 0;
    if (I && Limit == 4) {
      // The first inner label gives kallsyms a four-byte extent. Require
      // the complete chain of unique local labels before extending it.
      const auto S = Flat->textSymbolAtOrBefore(Entry + Label, true);
      const auto Next = I == LastSlot ? Page : I + Used;
      if (!S || S->Size != Next - Label ||
          (Handler ? S->Name != "el1_sync"
                   : !S->Name.starts_with("hyp_stub_") ||
                         !S->Name.ends_with("_invalid")))
        return 0;
    }
    Label = I + Used;
  }
  if (!Flat && llvm::any_of(Image.Symbols, [&](const Symbol &S) {
        return S.Addr > Entry && S.Addr < Entry + Page && S.IsFunc &&
               S.Origin == NameOrigin::Stated;
      }))
    return 0;
  return Page;
}

uint64_t dispatchSize(const BinaryImage &Image,
                      const AArch64LinuxKernelMetadata &Metadata,
                      const PatchRanges &PatchWords, va_t Entry,
                      uint64_t Limit) {
  if (Limit < LastSlot + 12 || Entry > InvalidVA - Page)
    return 0;
  const auto *Code =
      fileBytes(Image, Entry, std::min<uint64_t>(Limit, Page), true);
  if (!Code)
    return 0;
  const auto Offset = dispatchOffset(Code);
  const unsigned Size = LastSlot + Offset + 4;
  if (!Offset || Limit < Size || hasPatch(PatchWords, Entry, Entry + Size) ||
      hasForeignSite(Metadata, Entry, Entry + Size))
    return 0;
  for (unsigned I = 0; I < Page; I += Stride) {
    const auto *Slot = Code + I;
    const auto Tail = readLE<uint32_t>(Slot + Offset);
    if (dispatchOffset(Slot) != Offset || !branch::A64Branch.matches(Tail) ||
        !externalTarget(Image, Metadata, Entry, Entry + I + Offset, Tail) ||
        (I != LastSlot && !isPadding(Slot, Offset + 4, aarch64::kNop)))
      return 0;
  }
  return Size;
}

// Three complete pages of repeated slots. Unlike normal text, the final
// .org in each page belongs to the symbol. The common transfer in slot I
// must select slot I of the corresponding (VHE or nVHE) dispatch table,
// skipping exactly its ESB/NOP and pair save, not the optional BTI.
uint64_t hardenedSize(const BinaryImage &Image,
                      const AArch64LinuxKernelMetadata &Metadata,
                      const PatchRanges &PatchWords, va_t Entry, uint64_t Limit,
                      va_t Dispatch) {
  constexpr unsigned Size = 3 * Page;
  if (Limit < Size || Entry > InvalidVA - Size || Dispatch > InvalidVA - Page ||
      Dispatch - Entry < Size || Entry - Dispatch < Page ||
      (Entry - Dispatch) % Page ||
      hasForeignSite(Metadata, Entry, Entry + Size) ||
      !dispatchSize(Image, Metadata, PatchWords, Dispatch, Page))
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return 0;
  unsigned Ends[3];
  for (unsigned Group = 0; Group < 3; ++Group) {
    const auto *First = Code + Group * Page;
    // The SMC variants allocate x2/x3 as well as x0/x1. The other
    // template pushes x0/x1 directly before its mitigation sequence.
    if (readLE<uint32_t>(First) != ESB ||
        (Group == 1 ? readLE<uint32_t>(First + 4) != PushPair
                    : readLE<uint32_t>(First + 4) != 0xd10083ff ||
                          readLE<uint32_t>(First + 8) != 0xa9000fe2 ||
                          readLE<uint32_t>(First + 12) != 0xa90107e0))
      return 0;
    // A page's .align slots share instruction bytes: the relocation
    // source and destination move by exactly the same stride.
    unsigned End = Stride;
    while (End && readLE<uint32_t>(First + End - 4) == aarch64::kNop)
      End -= 4;
    if (End < 12)
      return 0;
    const auto Tail = readLE<uint32_t>(First + End - 4);
    if (!branch::A64Branch.matches(Tail) ||
        branch::a64BranchTarget(Tail, Entry + Group * Page + End - 4) !=
            Dispatch + 8)
      return 0;
    for (unsigned I = 4; I < End - 4; I += 4) {
      const auto Word = readLE<uint32_t>(First + I);
      if (!(Word >> 16) || isAArch64UnallocatedWord(Word) ||
          isAArch64CallWord(Word))
        return 0;
      if (const auto Delta = branchDisplacement(Word)) {
        if (!*Delta || I + *Delta < 8 || I + *Delta >= End ||
            (branch::A64Branch.matches(Word) && *Delta < 0))
          return 0;
      } else if (Word != 0xd4000003 && hasControlTransfer(Word)) // SMC #0
        return 0;
    }
    for (unsigned I = Stride; I < Page; I += Stride)
      if (std::memcmp(First, First + I, End) ||
          !isPadding(First + I, End, I == LastSlot ? 0 : aarch64::kNop))
        return 0;
    Ends[Group] = End;
  }
  const auto Patches = physicalPatches(Image, &Metadata, Entry, Entry + Size);
  if (!Patches)
    return 0;
  for (const auto &Patch : *Patches) {
    const auto Offset = Patch.Site - Entry;
    if (Offset % Stride + Patch.Size > Ends[Offset / Page] - 4)
      return 0;
  }
  return Size;
}

// The host array has two layouts: older kernels use inline HVC dispatch
// in slot 8; newer kernels share a split HVC stub from slots 8 and 12.
// In both layouts the final EL1 slot ends at its external B (no .org).
uint64_t hostSize(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const PatchRanges &PatchWords, va_t Entry, uint64_t Limit) {
  constexpr unsigned Size = LastSlot + 20;
  if (Limit < Size || Entry > InvalidVA - Size ||
      hasPatch(PatchWords, Entry, Entry + Size) ||
      hasForeignSite(Metadata, Entry, Entry + Size))
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code || !isHostSyncSlot(Code + 8 * Stride))
    return 0;
  const bool Split =
      branch::A64Branch.matches(readLE<uint32_t>(Code + 8 * Stride + 20));
  std::optional<va_t> HVC;
  for (unsigned I = 0; I < 16; ++I) {
    const auto *Slot = Code + I * Stride;
    const auto word = [Slot](unsigned At) {
      return readLE<uint32_t>(Slot + At);
    };
    const auto outside = [&](unsigned At) {
      return externalTarget(Image, Metadata, Entry, Entry + I * Stride + At,
                            word(At));
    };
    unsigned End = 20;
    if (I < 8) {
      // Invalid EL2 slots can have a stack-overflow arm ending in ASM_BUG.
      if (word(0) != PushPair &&
          !(word(0) == 0x8b2063ff && word(4) == 0xcb2063e0))
        return 0;
      End = Stride;
      while (End && word(End - 4) == aarch64::kNop)
        End -= 4;
      const bool Overflow = word(0) != PushPair;
      if (End < 8 ||
          (Overflow && (End < 20 || word(End - 4) != BugInstruction)))
        return 0;
      const unsigned Tail = End - (Overflow ? 8 : 4);
      if (!branch::A64Branch.matches(word(Tail)) || !outside(Tail))
        return 0;
      // Only the stack test can branch within the slot. It must select
      // the arm immediately following the normal path's external B.
      unsigned Normal = Tail;
      if (Overflow) {
        const auto Delta = branch::a64ConditionalBranchDisplacement(word(8));
        if (!Delta || *Delta < 8 || 8 + *Delta > Tail ||
            !branch::A64Branch.matches(word(4 + *Delta)) ||
            !outside(4 + *Delta))
          return 0;
        Normal = 4 + *Delta;
      }
      for (unsigned At = 4; At < Tail; At += 4) {
        if ((Overflow && At == 8) || At == Normal)
          continue;
        const auto Op = word(At);
        if (!(Op >> 16) || isAArch64UnallocatedWord(Op) ||
            (hasControlTransfer(Op) &&
             ((Op & 0xff00001f) != 0xb5000000 || !outside(At))))
          return 0;
      }
      continue;
    }
    if (I == 8 || (I == 12 && Split)) {
      if (!isHostSyncSlot(Slot) ||
          (word(16) & 0xff00001f) != (Split ? 0x54000000 : 0x54000001))
        return 0;
      const auto Handler = outside(16);
      if (!Handler || (HVC && HVC != Handler))
        return 0;
      HVC = Handler;
      End = Split ? 24 : 56;
      if (!Split) {
        if (word(20) != 0xa94007e0 || (word(28) & 0xff00001f) != 0x54000002 ||
            outside(28) != Handler || word(End - 4) != 0xd61f00a0)
          return 0;
        for (unsigned At = 24; At < End - 4; At += 4)
          if (At != 28 &&
              (!(word(At) >> 16) || isAArch64UnallocatedWord(word(At)) ||
               hasControlTransfer(word(At))))
            return 0;
      }
    } else if (word(0) != 0xaa1f03e0 || word(4) != 0xd53c4001 ||
               word(8) != 0xd53c4022 || word(12) != 0xd5387403) {
      return 0;
    }
    if ((I != 8 || Split) &&
        (!branch::A64Branch.matches(word(End - 4)) || !outside(End - 4)))
      return 0;
    if (I != 15 && !isPadding(Slot, End, aarch64::kNop))
      return 0;
  }
  return Size;
}

} // namespace

void publishUnnamedHostVector(BinaryImage &Image,
                              AArch64LinuxKernelMetadata &Metadata,
                              const PatchRanges &PatchWords, va_t Entry,
                              va_t Limit) {
  if (const auto Size =
          hostSize(Image, Metadata, PatchWords, Entry, Limit - Entry)) {
    Image.Symbols.push_back(Symbol::makeFunc(Entry, Size));
    Metadata.VectorEnds.emplace(Entry, Entry + Size);
    Metadata.RoutineABIs.emplace(Entry,
                                 AArch64LinuxRoutineABI::ExceptionVectors);
    // Older flat Images omit the nVHE symbols. The synchronous host table
    // identifies the location, not the validity, of the adjacent SMC stub.
    const va_t Stub = Entry + Size;
    constexpr auto ABI = AArch64LinuxRoutineABI::KVMForwardSMC;
    if (const auto Span = smcccBankSize(Image, Metadata, PatchWords, Stub,
                                        Limit - Stub, ABI)) {
      Image.Symbols.push_back(Symbol::makeFunc(Stub, Span));
      Metadata.RoutineABIs.emplace(Stub, ABI);
    }
  }
}

// hyp-entry.S has the same local labels as several unrelated exception
// tables. Require the hardware slots, the repeated EL1 dispatch, the paired
// register banks, and all four guest exits to agree on one layout.
HypHandlers
HypVectorTables::handlers(const BinaryImage &Image,
                          const AArch64LinuxKernelMetadata &Metadata,
                          const PatchRanges &PatchWords, bool NVHE) const {
  const va_t Table = KVM[NVHE];
  if (Table == InvalidVA || (Table - Slide) % Bytes ||
      !dispatchSize(Image, Metadata, PatchWords, Table, Bytes))
    return {};
  const auto *Code = fileBytes(Image, Table, Bytes, true);
  if (!Code)
    return {};
  const unsigned Offset = dispatchOffset(Code);
  const auto handler = [&](unsigned I) {
    const auto At = I * Stride + Offset;
    return *branch::a64BranchTarget(readLE<uint32_t>(Code + At), Table + At);
  };
  for (unsigned I = 8; I < 12; ++I)
    if (handler(I) != handler(I + 4))
      return {};
  // Some kernels park FIQ instead of sharing the IRQ handler.
  if (handler(10) != handler(9) &&
      slot(Image, Metadata, Table, 10, Panic[NVHE]) != handler(10))
    return {};
  const va_t Sync = handler(8), IRQ = handler(9), Error = handler(11);
  const va_t EL2Sync = handler(4), EL2Error = handler(7), End = handler(0);
  constexpr unsigned Tail = 8 * 4;
  if (!(Sync < IRQ && IRQ < Error && Error < EL2Sync && EL2Sync < EL2Error &&
        EL2Error < End && End < Table) ||
      IRQ - Sync != 17 * 4 + Tail || Error - IRQ != Tail ||
      EL2Sync - Error != Tail ||
      EL2Error - EL2Sync != 8 + HypCallBytes + Tail ||
      End - EL2Error != HypCallBytes + 8 || hasForeignSite(Metadata, Sync, End))
    return {};
  const va_t Trap = IRQ - Tail, HostTrap = EL2Error - Tail;
  const auto *Body = fileBytes(Image, Sync, End - Sync, true);
  if (!Body || hasPatch(PatchWords, Sync, Trap - 8) ||
      hasPatch(PatchWords, Trap, End - 8))
    return {};
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Body + (PC - Sync));
  };
  // The guest-workaround epilogue ends in ERET plus an alternative
  // speculation barrier. Its conditional branches skip to an exit tail,
  // not another function. The EL2 host path has its own matching ERET.
  const auto jumps = [&](va_t From, uint32_t Op, va_t To,
                         uint32_t Mask = 0xff00001f) {
    return (word(From) & Mask) == Op &&
           branch::a64ConditionalBranchDisplacement(word(From)) ==
               static_cast<int64_t>(To - From);
  };
  const va_t Epilogue = Trap - 5 * 4;
  if (word(Sync) != 0xd53c5200 || // mrs x0, ESR_EL2
      !jumps(Sync + 16, 0x54000001, Trap) ||
      !jumps(Sync + 28, 0x34000001, Epilogue) ||
      !jumps(Sync + 36, 0x34000001, Epilogue) ||
      !jumps(Sync + 44, 0x35000001, Trap) || word(Epilogue) != 0xaa1f03e0 ||
      word(Epilogue + 4) != 0x910043ff || word(Trap - 12) != 0xd69f03e0 ||
      word(Trap - 8) != 0xd503379f || word(Trap - 4) != 0xd5033fdf ||
      word(EL2Sync) != 0xd53c4000 || // mrs x0, SPSR_EL2
      !jumps(EL2Sync + 4, 0x37a00000, HostTrap, 0xfff8001f) || // tbnz w0, #20
      !hypExceptionCall(Body + (EL2Sync - Sync) + 8) ||
      !hypExceptionCall(Body + (EL2Error - Sync)) ||
      word(End - 8) != 0xd503379f || word(End - 4) != 0xd5033fdf)
    return {};
  for (unsigned I : {1u, 2u, 3u, 5u, 6u, 8u, 10u})
    if (hasControlTransfer(word(Sync + I * 4)))
      return {};
  // Every vCPU dispatch obtains the per-CPU pointer via TPIDR_EL2 and
  // tail-branches to the same guest exit with its own reason in X0.
  const auto Exit = branch::a64BranchTarget(word(IRQ - 4), IRQ - 4);
  if (!Exit || *Exit >= Sync || !fileBytes(Image, *Exit, 4, true) ||
      Metadata.isReplacementStorage(*Exit))
    return {};
  for (const auto &[At, Reason] :
       {std::pair{Trap, 2u}, {IRQ, 0u}, {Error, 1u}, {HostTrap, 3u}}) {
    if ((word(At) & 0x9f00001f) != 0x90000001 ||
        (word(At + 4) & 0xffc003ff) != 0x91000020 ||
        word(At + 8) != 0xd53cd041 || word(At + 12) != 0x8b010000 ||
        (word(At + 16) & 0xffc003ff) != 0x91000000 ||
        (word(At + 20) & 0xffc003ff) != 0xf9400001 ||
        word(At + 24) != (0xd2800000 | Reason << 5) ||
        !branch::A64Branch.matches(word(At + 28)) ||
        branch::a64BranchTarget(word(At + 28), At + 28) != Exit)
      return {};
  }
  return {Sync, Trap, IRQ, Error, EL2Sync, EL2Error, End};
}

uint64_t HypHandlers::size(llvm::StringRef Name, va_t Address) const {
  if (Sync == InvalidVA || Address < Sync || Address >= End)
    return 0;
  if (Address == Sync && Name == "el1_sync")
    return IRQ - Sync;
  if (Address == IRQ && Name == "el1_irq")
    return Error - IRQ;
  if (Address == Error && Name == "el1_error")
    return EL2Sync - Error;
  if (Address == EL2Sync && Name == "el2_sync")
    return EL2Error - EL2Sync;
  if (Address == EL2Error && Name == "el2_error")
    return End - EL2Error;
  return 0;
}

void HypHandlers::publishNVHE(BinaryImage &Image,
                              AArch64LinuxKernelMetadata &Metadata,
                              const KernelSymbols *Symbols) const {
  if (Sync == InvalidVA)
    return;
  using ABI = AArch64LinuxRoutineABI;
  for (const auto &[At, Limit] : {std::pair{Sync, IRQ},
                                  {IRQ, Error},
                                  {Error, EL2Sync},
                                  {EL2Sync, EL2Error},
                                  {EL2Error, End}}) {
    if (!Metadata.RoutineABIs
             .emplace(At, At == EL2Error ? ABI::ExceptionFrame
                                         : ABI::MachineContinuation)
             .second)
      continue;
    if (Symbols) {
      const auto Label = Symbols->textSymbolAtOrBefore(At);
      if (Label && Label->Addr == At &&
          llvm::StringRef(Label->Name).starts_with("__kvm_nvhe_")) {
        Image.addSymbol(Label->Name, At, Limit - At, true);
        continue;
      }
    }
    Image.Symbols.push_back(Symbol::makeFunc(At, Limit - At));
  }
}

// The stub's conditional HVC_FINALISE_EL2 transfer proves a distinct
// continuation, not part of the synchronous handler's fallback ERET.
bool HypVectorTables::stubContinuation(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
    const PatchRanges &PatchWords, llvm::StringRef Name, va_t Entry,
    uint64_t Size) const {
  if (Stub > InvalidVA - Bytes || (Stub - Slide) % Bytes || Size < 28 ||
      Size % 4 || Size > InvalidVA - Entry ||
      hasForeignSite(Metadata, Entry, Entry + Size) ||
      hasPatch(PatchWords, Entry, Entry + Size))
    return false;
  const auto Sync = stubSync(Image, Metadata, PatchWords, Stub, false);
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Sync || !Code)
    return false;
  const auto *Dispatch = fileBytes(Image, *Sync, 24, true);
  const auto Final = relativeAddress(
      *Sync + 20, *branchDisplacement(readLE<uint32_t>(Dispatch + 20)));
  if (!Final)
    return false;
  const auto word = [&](uint64_t I) { return readLE<uint32_t>(Code + I); };
  if (Name == "elx_sync")
    return *Sync == Entry && *Final - Entry >= Size &&
           fileBytes(Image, *Final, 4, true) &&
           !Metadata.isReplacementStorage(*Final) &&
           branch::a64BranchTarget(word(12), Entry + 12) == Entry + Size - 8 &&
           word(Size - 8) == 0xaa1f03e0 && word(Size - 4) == 0xd69f03e0;
  if (*Final != Entry || EnterVHE == InvalidVA || EnterVHE - Entry < Size ||
      word(0) != 0xd5380401 || word(Size - 8) != 0xd5184000 ||
      !branch::A64Branch.matches(word(Size - 4)) ||
      branch::a64BranchTarget(word(Size - 4), Entry + Size - 4) != EnterVHE ||
      !fileBytes(Image, EnterVHE, 4, true) ||
      Metadata.isReplacementStorage(EnterVHE))
    return false;
  // finalise_el2_state varies with feature configuration. Keep all
  // internal branches, including the failed VHE transition's ERET.
  bool Returns = false, SetsHCR = false;
  for (uint64_t I = 0; I < Size - 4; I += 4) {
    const uint32_t Word = word(I);
    if (!Word || isAArch64UnallocatedWord(Word) || isAArch64CallWord(Word))
      return false;
    if (const auto Delta = branchDisplacement(Word)) {
      if (!*Delta || I + *Delta >= Size)
        return false;
    } else if (Word == 0xd69f03e0)
      Returns = true;
    else if (Word == 0xd51c1100)
      SetsHCR = true;
    else if (hasControlTransfer(Word))
      return false;
  }
  return Returns && SetsHCR;
}

uint64_t HypVectorTables::extent(const BinaryImage &Image,
                                 const AArch64LinuxKernelMetadata &Metadata,
                                 const PatchRanges &PatchWords,
                                 llvm::StringRef Name, va_t Entry,
                                 uint64_t Limit,
                                 const KernelSymbols *Flat) const {
  if ((Entry - Slide) % Bytes)
    return 0;
  if (Name == "trans_pgd_stub_vectors")
    return transPgdSize(Image, Metadata, PatchWords, Entry, Limit, Flat);
  if (Name == "__hyp_stub_vectors" || Name == "hibernate_el2_vectors")
    return stubSize(Image, Metadata, PatchWords, Entry, Limit,
                    Name == "hibernate_el2_vectors");
  const bool NVHE = Name.consume_front("__kvm_nvhe_");
  if (Name == "__kvm_hyp_vector")
    return dispatchSize(Image, Metadata, PatchWords, Entry, Limit);
  if (Name == "__bp_harden_hyp_vecs")
    return hardenedSize(Image, Metadata, PatchWords, Entry, Limit, KVM[NVHE]);
  return NVHE && Name == "__kvm_hyp_host_vector"
             ? hostSize(Image, Metadata, PatchWords, Entry, Limit)
             : 0;
}

} // namespace neverd::linux_arm64
