//===- AArch64LinuxEntry.cpp - Boot and exception entries ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxEntry.h"

#include "AArch64LinuxBranchScan.h"
#include "AArch64LinuxEL1Vectors.h"
#include "AArch64LinuxVectors.h"

#include "neverd/loader/AArch64LinuxTargets.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/DenseSet.h"

#include <tuple>

namespace neverd::linux_arm64 {

// A BL into the two local text symbols does not use the C calling
// convention. The vector routine can also branch straight to its scalar
// sibling. Keep these as distinct entries, not a single oversized body or
// three ordinary calls. In an Image the final label can include a literal
// pool and unrelated alignment; ELF has the exact instruction sizes.
void publishPoly1305Assembly(BinaryImage &Image,
                             AArch64LinuxKernelMetadata &Metadata,
                             llvm::MutableArrayRef<KernelRoutine> Candidates) {
  using ABI = AArch64LinuxRoutineABI;
  constexpr ABI Roles[] = {ABI::Poly1305Init,        ABI::Poly1305Blocks,
                           ABI::Poly1305Emit,        ABI::MachineContinuation,
                           ABI::MachineContinuation, ABI::Poly1305BlocksNeon};
  constexpr size_t Count = std::size(Roles);
  if (Candidates.size() < Count)
    return;
  llvm::sort(Candidates,
             [](const auto &L, const auto &R) { return L.Entry < R.Entry; });
  for (size_t I = Count; I <= Candidates.size(); ++I) {
    const auto Group = Candidates.slice(I - Count, Count);
    const auto &[Init, Blocks, Emit, Mult, Splat, Neon] =
        std::tie(Group[0], Group[1], Group[2], Group[3], Group[4], Group[5]);
    if (Neon.Name != "poly1305_blocks_neon" || Splat.Name != "poly1305_splat" ||
        Mult.Name != "poly1305_mult" || Emit.Name != "poly1305_emit" ||
        !((Init.Name == "poly1305_init_arm64" &&
           Blocks.Name == "poly1305_blocks") ||
          (Init.Name == "poly1305_block_init" &&
           Blocks.Name == "poly1305_blocks_arm64")))
      continue;
    bool Scalar = false, Multiply = false, Broadcast = false;
    // The source assembly has one exit per symbol. Even a single branch
    // beyond it rules out the proof; don't crop a split function at a RET.
    const auto extent = [&](size_t Index) -> uint64_t {
      const KernelRoutine &F = Group[Index];
      const bool Last = Index == Count - 1;
      const va_t Entry = F.Entry;
      if (!F.Size || (Entry | F.Size) % 4 || F.Size > InvalidVA - Entry ||
          Metadata.RoutineABIs.contains(Entry))
        return 0;
      const auto *Code = fileBytes(Image, Entry, F.Size, true);
      if (!Code)
        return 0;
      va_t Furthest = Entry;
      for (uint64_t Offset = 0; Offset < F.Size; Offset += 4) {
        const va_t PC = Entry + Offset;
        const uint32_t Word = readLE<uint32_t>(Code + Offset);
        if (Word == 0xd65f03c0) { // ret x30
          const va_t End = PC + 4;
          if (PC < Furthest || (Image.isELF() && End != Entry + F.Size) ||
              hasPatch(Metadata.AlternativeSites, Entry, End) ||
              hasForeignSite(Metadata, Entry, End))
            return 0;
          if (!Last) {
            const va_t Next = Group[Index + 1].Entry;
            // Each member can be aligned to a fresh 16-byte boundary.
            if (Next < Entry + F.Size || Next - End >= 16 ||
                (Next != End && Next % 16) ||
                (!Image.isELF() && Next != Entry + F.Size) ||
                !fileBytes(Image, Entry, Next - Entry, true))
              return 0;
            for (va_t A = End; A < Next; A += 4)
              if (readLE<uint32_t>(Code + (A - Entry)) != aarch64::kNop)
                return 0;
          }
          return End - Entry;
        }
        if (auto Delta = branchDisplacement(Word)) {
          const auto Target = relativeAddress(PC, *Delta);
          if (!Target)
            return 0;
          if (branch::A64BranchLink.matches(Word)) {
            if (!Last || (*Target != Mult.Entry && *Target != Splat.Entry))
              return 0;
            Multiply |= *Target == Mult.Entry;
            Broadcast |= *Target == Splat.Entry;
          } else if (Last && *Target == Blocks.Entry &&
                     !branch::A64Branch.matches(Word)) {
            Scalar = true;
          } else if (*Target < Entry || *Target >= Entry + F.Size) {
            return 0;
          } else {
            Furthest = std::max(Furthest, *Target);
          }
        } else if (!Word || hasControlTransfer(Word)) {
          return 0;
        }
      }
      return 0;
    };
    std::array<uint64_t, Count> Sizes;
    for (size_t J = 0; J < Count; ++J) {
      Sizes[J] = extent(J);
      if (!Sizes[J])
        return;
    }
    if (!Scalar || !Multiply || !Broadcast)
      return;
    for (size_t J = 0; J < Count; ++J) {
      const KernelRoutine &F = Group[J];
      Metadata.RoutineABIs.emplace(F.Entry, Roles[J]);
      if (!Image.isELF())
        Image.addSymbol(F.Name, F.Entry, Sizes[J], true);
    }
    return;
  }
}

// Kallsyms assigns an owner only the bytes up to its first inner label.
// Never walk through an alias or a global entry, even if its name matches.
std::optional<va_t> localLabelEnd(const linux_arm64::KernelSymbols &Symbols,
                                  va_t At, llvm::StringRef Name) {
  auto Label = Symbols.textSymbolAtOrBefore(At, /*LocalLabel=*/true);
  if (!Label || Label->Name != Name || !Label->Size || Label->Size % 4 ||
      Label->Size > InvalidVA - At)
    return std::nullopt;
  return At + Label->Size;
}

// arm64 entry.S: check the TTBR0 ASID and set/clear the saved PSTATE
// bit, or bypass that check by calling the inner TTBR1 path directly.
static constexpr unsigned PANPrefix = 5 * 4;

static unsigned panBodySize(const BinaryImage &Image, va_t Owner) {
  if (Owner % 4 || Owner > InvalidVA - 14 * 4)
    return 0;
  const auto *Code = fileBytes(Image, Owner, 13 * 4, true);
  if (!Code)
    return 0;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  if (word(0) != 0xd5382015 || word(1) != 0xf2503ebf || word(2) != 0xb26a02f7 ||
      (word(3) & 0xff00001f) != 0x54000000 || word(4) != 0x9269faf7 ||
      word(5) != 0xd5382035 || word(6) != 0x9240beb5 ||
      (word(7) & 0xffc003ff) != 0xd14002b5 || !(word(7) & 0x003ffc00) ||
      word(8) != 0xd5182015)
    return 0;
  // Some implementations serialize both TTBR writes. The inverse ADD
  // must restore exactly the offset taken off X21 before writing TTBR0.
  const unsigned Add = word(9) == 0xd5033fdf ? 10 : 9;
  const unsigned Size = (Add + 4) * 4;
  if (!fileBytes(Image, Owner, Size, true) ||
      word(Add) != (word(7) ^ 0x40000000) || word(Add + 1) != 0xd5182035 ||
      word(Add + 2) != 0xd5033fdf || word(Add + 3) != 0xd65f03c0 ||
      branch::a64ConditionalBranchDisplacement(word(3)) != Size - 16)
    return 0;
  return Size;
}

uint64_t sharedPANSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Entry,
                       const KernelSymbols *Flat) {
  // Raw kallsyms stops the outer routine at the next label. ELF has
  // the full outer size, but omits the size of the inner symbol.
  if (!Flat && Entry < PANPrefix)
    return 0;
  const va_t Owner = Flat ? Entry : Entry - PANPrefix;
  const unsigned Size = panBodySize(Image, Owner);
  if (!Size || hasPatch(PatchWords, Owner, Owner + Size) ||
      hasForeignSite(Metadata, Owner, Owner + Size))
    return 0;
  const va_t Inner = Owner + PANPrefix;
  if (Flat && localLabelEnd(*Flat, Inner, "__swpan_entry_el0") != Owner + Size)
    return 0;
  // kernel_entry emits a BL/NOP alternative for each exception level.
  bool OuterCall = false, InnerCall = false;
  for (const auto &Alt : Metadata.Alternatives) {
    if (Alt.Size != 4 || !Alt.ReplacementNops)
      continue;
    const auto *Site = fileBytes(Image, Alt.Site, 4, true);
    if (!Site || !branch::A64BranchLink.matches(readLE<uint32_t>(Site)))
      continue;
    const auto Dest = branch::a64BranchTarget(readLE<uint32_t>(Site), Alt.Site);
    OuterCall |= Dest == Owner;
    InnerCall |= Dest == Inner;
    if (OuterCall && InnerCall)
      return Owner + Size - Entry;
  }
  return 0;
}

bool sharedPANFallthrough(const BinaryImage &Image, va_t Owner, va_t Target) {
  if (Target - Owner != PANPrefix || !Image.AArch64LinuxKernel)
    return false;
  const auto &ABIs = Image.AArch64LinuxKernel->RoutineABIs;
  const auto Continuation = [&](va_t PC) {
    const auto It = ABIs.find(PC);
    return It != ABIs.end() &&
           It->second == AArch64LinuxRoutineABI::MachineContinuation;
  };
  const auto Size = panBodySize(Image, Owner);
  return Size && Continuation(Owner) && Continuation(Target) &&
         !Image.hasBytePatchIn(Owner, Size);
}

// Newer primary entries form ADRP references to early linker-reserved
// stack and page-table pages outside vmlinux PT_LOAD. The proved tail
// branch allows the same symbolic page operands as other boot transfers.
AArch64LinuxRoutineABI bootBlockABI(llvm::StringRef Name) {
  return Name == "primary_entry"
             ? AArch64LinuxRoutineABI::TailBranchContinuation
             : AArch64LinuxRoutineABI::MachineContinuation;
}

// The idmap entry and the next text label need not abut.  Keep literal
// storage mapped, but out of the extent of the code which loads it.
static va_t idmapTransferEnd(const BinaryImage &Image,
                             const KernelSymbols &Symbols,
                             const KernelRoutine &Routine, const uint8_t *Code,
                             va_t Limit) {
  const va_t Entry = Routine.Entry;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Entry));
  };
  if ((Limit - Image.Base + Symbols.LinkText) % 8)
    return Limit;
  if (Routine.Name == "enter_vhe") {
    // hyp-stub.S: TLBI/DSB/ISB, transfer SCTLR_EL12 to SCTLR_EL1,
    // then write SCTLR_EL12, clear X0 and ERET. Only a zero fill word
    // between the return and the next aligned entry is outside the body.
    if (Limit - Entry < 9 * 4 || word(Limit - 4) || word(Entry) != 0xd508871f ||
        word(Entry + 4) != 0xd503379f || word(Entry + 8) != 0xd5033fdf ||
        word(Entry + 12) != 0xd53d1000 || word(Entry + 16) != 0xd5181000 ||
        word(Limit - 16) != 0xd51d1000 || word(Limit - 12) != 0xaa1f03e0 ||
        word(Limit - 8) != 0xd69f03e0)
      return Limit;
    return Limit - 4;
  }

  // sleep.S: ADRP X1 [, ADRP X2]; BL __enable_mmu;
  // LDR X8, =_cpu_resume; BR X8; .ltorg. The literal is a link VA.
  if (Limit - Entry < 24)
    return Limit;
  const va_t Pool = Limit - 8;
  const auto Pad = word(Pool - 4);
  const va_t End = Pool - ((!Pad || Pad == aarch64::kNop) ? 4 : 0);
  if (End - Entry < 16 || word(End - 4) != 0xd61f0100 ||
      (word(End - 8) & 0xff00001f) != 0x58000008 ||
      !branch::A64BranchLink.matches(word(End - 12)))
    return Limit;
  va_t Page = End - 16;
  if (Page > Entry &&
      (word(Page) & aarch64::kADRP_FixedBits) == (aarch64::kADRP_Op | 2))
    Page -= 4;
  const auto Load = aarch64::decodeLiteralLoad(word(End - 8), End - 8);
  if ((word(Page) & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | 1) ||
      !Load || Load->Address != Pool)
    return Limit;
  const uint64_t Target = readLE<uint64_t>(Code + (Pool - Entry));
  if (Target < Symbols.LinkText ||
      Target - Symbols.LinkText > InvalidVA - Image.Base)
    return Limit;
  const auto names = [&](va_t Address, llvm::StringRef Name) {
    const auto Label = Symbols.textSymbolAtOrBefore(Address);
    return Label && Label->Addr == Address && Label->Name == Name &&
           fileBytes(Image, Address, 4, true);
  };
  const auto Call = branch::a64BranchTarget(word(End - 12), End - 12);
  return Call && names(*Call, "__enable_mmu") &&
                 names(Image.Base + (Target - Symbols.LinkText), "_cpu_resume")
             ? End
             : Limit;
}

// Kallsyms supplies the *next name*, not the end of an assembly routine.
// head.S places a literal pool after its indirect transfer. Older kernels
// can also have tens of KiB of unnamed code after the jump to start_kernel.
static std::optional<va_t>
primarySwitchTransfer(const BinaryImage &Image,
                      const linux_arm64::KernelSymbols &Symbols,
                      const PatchRanges &PatchWords) {
  const auto Find = [&](llvm::StringRef Name) {
    return llvm::find_if(Symbols.Routines,
                         [&](const auto &R) { return R.Name == Name; });
  };
  const auto Switch = Find("__primary_switch");
  const auto Switched = Find("__primary_switched");
  if (Switch == Symbols.Routines.end() || Switched == Symbols.Routines.end() ||
      Switch->Entry >= Switched->Entry || !Symbols.LinkText ||
      !Symbols.soleTextLabel(Switch->Entry, "__primary_switch") ||
      !Symbols.soleTextLabel(Switched->Entry, "__primary_switched"))
    return std::nullopt;
  const auto *Code = fileBytes(Image, Switch->Entry, Switch->Size, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Switch->Entry));
  };
  const va_t Limit = Switch->Entry + Switch->Size;
  if (hasPatch(PatchWords, Switch->Entry, Limit))
    return std::nullopt;
  const va_t Slide = Image.Base - Symbols.LinkText;
  for (va_t PC = Switch->Entry + 8; PC < Limit; PC += 4) {
    if (word(PC) != 0xd61f0100)
      continue;
    bool Independent = true;
    for (va_t At = Switch->Entry + 4; At < PC; At += 4)
      Independent &= !hasControlTransfer(word(At));
    const auto Load = word(PC - 8);
    const auto Page = word(PC - 4);
    const auto Pool = aarch64::decodeLiteralLoad(Load, PC - 8);
    if (!Independent || (Load & 0xff00001f) != 0x58000008 ||
        (Page & aarch64::kADRP_FixedBits) != aarch64::kADRP_Op ||
        (Page & 31) != 0 ||
        aarch64::decodePCRelativeAddress(Page, PC - 4 - Slide) !=
            Symbols.LinkText ||
        !Pool || Pool->Address <= PC || Pool->Address >= Limit ||
        Limit - Pool->Address < 8 || (Pool->Address - Slide) % 8 ||
        aarch64::encodePointerLiteralLoad(8, PC - 8, Pool->Address) != Load ||
        readLE<uint64_t>(Code + (Pool->Address - Switch->Entry)) !=
            Symbols.LinkText + (Switched->Entry - Image.Base))
      return std::nullopt;
    return PC + 4;
  }
  return std::nullopt;
}

// Kallsyms supplies the *next name*, not the end of an assembly routine.
// head.S places a literal pool after its indirect transfer. Older kernels
// can also have tens of KiB of unnamed code after the jump to start_kernel.
static va_t primaryTransferEnd(const BinaryImage &Image,
                               const linux_arm64::KernelSymbols &Symbols,
                               const linux_arm64::KernelRoutine &Routine,
                               const uint8_t *Code, va_t End,
                               const PatchRanges &PatchWords) {
  const bool Indirect = Routine.Name == "__primary_switch";
  const auto Name = Indirect ? "__primary_switched" : "start_kernel";
  const auto Target = llvm::find_if(
      Symbols.Routines, [&](const auto &R) { return R.Name == Name; });
  if (Target == Symbols.Routines.end())
    return End;
  const auto Linked = primarySwitchTransfer(Image, Symbols, PatchWords);
  if (!Linked)
    return End;
  if (Indirect)
    return *Linked;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Routine.Entry));
  };
  for (va_t PC = Routine.Entry + 8; PC < End; PC += 4) {
    // Clear the frame chain before the tail call, not the earlier
    // conditional return to the KASLR remapping path.
    if (!branch::A64Branch.matches(word(PC)) ||
        branch::a64BranchTarget(word(PC), PC) != Target->Entry ||
        word(PC - 8) != 0xd280001d || word(PC - 4) != 0xd280001e ||
        !Symbols.soleTextLabel(Target->Entry, "start_kernel",
                               /*RequireGlobal=*/true))
      continue;
    va_t Guard = 0;
    bool Valid = true;
    for (va_t At = Routine.Entry + 4; At < PC - 8; At += 4) {
      if (Guard && At == Guard + 4)
        continue;
      const auto Delta = kernelConditionalDisplacement(word(At));
      if (Delta && At + *Delta == PC - 8 && At + 4 < PC - 8 &&
          word(At + 4) == 0xd65f03c0 && !Guard) {
        Guard = At;
        continue;
      }
      if (hasControlTransfer(word(At)))
        Valid = false;
    }
    // Without a remapping path the frame reset immediately follows BTI C.
    // Do not treat an arbitrary prefix as a missing conditional return.
    const bool Direct =
        PC == Routine.Entry + 12 && word(Routine.Entry) == aarch64::kBTI_C;
    if (Valid && (Guard || Direct) &&
        !hasPatch(PatchWords, Routine.Entry, PC + 4))
      return PC + 4;
  }
  return End;
}

// A branch, an alternative or an exception fixup can make words beyond
// an apparent terminator live. Check the candidate tail before trimming.
bool hasTailReference(const AArch64LinuxKernelMetadata &Metadata,
                      const uint8_t *Code, va_t Entry, va_t End, va_t Limit,
                      bool LocalJumpSitesVerified) {
  for (const auto &Site : Metadata.exceptionSitesIn(Entry, Limit))
    if (Site.PC >= End || (Site.Fixup >= End && Site.Fixup < Limit))
      return true;
  const auto Before = [](const auto &J, va_t A) { return J.Site < A; };
  if (!LocalJumpSitesVerified) {
    const auto Jump = llvm::lower_bound(Metadata.JumpLabels, Entry, Before);
    if (Jump != Metadata.JumpLabels.end() && Jump->Site < Limit)
      return true;
  }
  const auto &Alts = Metadata.Alternatives;
  for (auto It = llvm::lower_bound(Alts, Entry, Before);
       It != Alts.end() && It->Site < End; ++It)
    if (It->DirectTarget >= End && It->DirectTarget < Limit)
      return true;
  for (const auto &Site : Metadata.exceptionSitesIn(Entry, End))
    if (Site.Fixup >= End && Site.Fixup < Limit)
      return true;
  const auto &Transfers = Metadata.ReplacementTransfers;
  for (auto It = llvm::lower_bound(Transfers, Entry, Before);
       It != Transfers.end() && It->Site < End; ++It)
    if (It->Target >= End && It->Target < Limit)
      return true;
  for (va_t PC = Entry; PC < End; PC += 4)
    if (auto Offset = branchDisplacement(readLE<uint32_t>(Code + (PC - Entry))))
      if (auto Target = relativeAddress(PC, *Offset);
          Target && *Target >= End && *Target < Limit)
        return true;
  return false;
}

// A proved terminal may be followed by the alternative speculation
// barrier, then alignment NOPs. Neither part may be a live target; the
// terminal itself must never be subject to an alternative.
static bool closedExceptionExit(const BinaryImage &Image,
                                const AArch64LinuxKernelMetadata &Metadata,
                                const PatchRanges &PatchWords, va_t Entry,
                                uint64_t Size, uint64_t End,
                                unsigned Barrier = 0) {
  const auto *Code = fileBytes(Image, Entry, Size, true);
  const va_t Limit = Entry + Size;
  const va_t After = Entry + End - Barrier;
  if (!Code || kernelTextSize(Metadata, Entry, Size) != Size ||
      hasPatch(PatchWords, After - 4, After) ||
      hasPatch(PatchWords, Entry + End, Limit) ||
      !Metadata.exceptionSitesIn(Entry, Limit).empty() ||
      hasTailReference(Metadata, Code, Entry, After, Limit))
    return false;
  return After == Limit || !hasMetadataTarget(Metadata, After, Limit);
}

constexpr unsigned ExceptionBank = 15 * 4;

static bool exceptionRegisterBank(const uint8_t *Code, bool Load) {
  const uint32_t Opcode = Load ? 0xa9400000 : 0xa9000000;
  for (unsigned R = 0; R < 30; R += 2) {
    const uint32_t Pair = (R << 15) | ((R + 1) << 10) | (31u << 5) | R;
    if (readLE<uint32_t>(Code + R * 2) != (Opcode | Pair))
      return false;
  }
  return true;
}

// kernel_exit 0 may contain an ERET and one or more trampoline branches.
// Keep all of them; only the final speculation barrier bounds this frame.
uint64_t userRestoreSize(const BinaryImage &Image,
                         const AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &PatchWords, va_t Entry,
                         uint64_t Size) {
  constexpr unsigned Minimum = 8 + ExceptionBank + 12;
  if (Size < Minimum || (Entry | Size) % 4 || Size >= InvalidVA - Entry)
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return 0;
  const auto word = [&](uint64_t I) { return readLE<uint32_t>(Code + I); };
  // The following vector table has 2 KiB alignment. A patched NOP or
  // any other instruction in the gap rules out this boundary.
  uint64_t End = Size;
  if ((Entry + Size) % 2048 == 0)
    while (End > Minimum && Size - End < 2044 && word(End - 4) == aarch64::kNop)
      End -= 4;
  if ((word(End - 12) != 0xd69f03e0 && word(End - 12) != 0xd61f03c0) ||
      word(End - 8) != 0xd503379f || word(End - 4) != 0xd5033fdf)
    return 0;
  uint64_t Restore = 0;
  while (Restore + Minimum <= End && word(Restore) != 0xd5184035)
    Restore += 4;
  if (Restore + Minimum > End || word(Restore + 4) != 0xd5184016 ||
      !exceptionRegisterBank(Code + Restore + 8, true) ||
      hasPatch(PatchWords, Entry + Restore,
               Entry + Restore + 8 + ExceptionBank))
    return 0;
  return closedExceptionExit(Image, Metadata, PatchWords, Entry, Size, End, 8)
             ? End
             : 0;
}

bool hypExceptionCall(const uint8_t *Code) {
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  for (unsigned I = 0; I < 9; ++I) {
    const unsigned R = I == 8 ? 29 : 2 * (I + 1);
    const uint32_t Pair = ((R + 1) << 10) | R;
    if (word(I) != (0xa9bf03e0 | Pair) || word(18 - I) != (0xa8c103e0 | Pair))
      return false;
  }
  return branch::A64BranchLink.matches(word(9)) && word(19) == 0xa8c107e0 &&
         word(20) == 0xd69f03e0;
}

// hyp-entry.S enters el2_error with X0/X1 already saved by the vector.
// Its local ELF label has no size. Require the complete remaining push
// and pop sequence, including the final matching X0/X1 pop.
static uint64_t hypErrorSize(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Metadata,
                             const PatchRanges &PatchWords, va_t Entry,
                             uint64_t Size) {
  constexpr unsigned End = HypCallBytes + 8;
  if ((Size && Size != End) || Entry % 4 || Entry >= InvalidVA - End)
    return 0;
  const auto *Code = fileBytes(Image, Entry, End, true);
  if (!Code)
    return 0;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + 4 * I); };
  if (!hypExceptionCall(Code) || word(21) != 0xd503379f ||
      word(22) != 0xd5033fdf || hasPatch(PatchWords, Entry, Entry + End - 8))
    return 0;
  return closedExceptionExit(Image, Metadata, PatchWords, Entry, End, End, 8)
             ? End
             : 0;
}

// Linux kernel_entry 1 / kernel_exit 1 use the pt_regs area allocated by
// kernel_ventry, not a caller's stack arguments. Prove the paired X0-X29
// bank, LR slot, saved SP and EL1 exception return in the same body.
static uint64_t exceptionFrameSize(const BinaryImage &Image,
                                   const AArch64LinuxKernelMetadata &Metadata,
                                   const PatchRanges &PatchWords, va_t Entry,
                                   uint64_t Size) {
  constexpr unsigned Bank = ExceptionBank;
  constexpr unsigned Restore = Bank + 6 * 4;
  constexpr unsigned Trailer = Restore + 2 * 4;
  constexpr unsigned Minimum = Bank + 4 + 12 + Trailer;
  if (Size < Minimum || (Entry | Size) % 4 || Size >= InvalidVA - Entry)
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code || readLE<uint32_t>(Code) != 0xa90007e0) // stp x0,x1,[sp]
    return 0;
  const auto word = [&](uint64_t Offset) {
    return readLE<uint32_t>(Code + Offset);
  };
  // entry.S may align the next handler to 64 bytes. Never absorb or
  // discard a second sequence following the speculation barrier.
  uint64_t End = Size;
  if ((Entry + Size) % 64 == 0)
    while (End > Minimum && Size - End < 60 && word(End - 4) == aarch64::kNop)
      End -= 4;
  if (word(End - 12) != 0xd69f03e0 || word(End - 8) != 0xd503379f ||
      word(End - 4) != 0xd5033fdf || // eret; dsb nsh; isb
      word(End - 16) != aarch64::kNop ||
      word(End - 24) != 0xf9407bfe ||        // ldr x30,[sp,#240]
      word(End - Trailer) != 0xd5184035 ||   // msr elr_el1,x21
      word(End - Trailer + 4) != 0xd5184016) // msr spsr_el1,x22
    return 0;
  const uint32_t Pop = word(End - 20);
  // add sp,sp,#S_FRAME_SIZE pairs with add x21,sp,#S_FRAME_SIZE.
  const auto FrameBytes = (Pop >> 10) & 0xfff;
  if ((Pop & 0xffc003ff) != 0x910003ff || word(Bank) != ((Pop & ~31u) | 21u) ||
      FrameBytes < 34 * 8 || FrameBytes % 16)
    return 0;
  if (!exceptionRegisterBank(Code, false) ||
      !exceptionRegisterBank(Code + End - Restore, true))
    return 0;
  // The work between the saves depends on CONFIG_*; the saved LR and
  // original SP must occupy the pair immediately following the GPR bank.
  uint64_t Save = Bank + 4;
  while (Save + 12 <= End - Trailer && word(Save) != 0xd5384036)
    Save += 4;
  if (Save + 12 > End - Trailer ||
      word(Save + 4) != 0xd5384017 || // mrs x22,elr_el1; mrs x23,spsr_el1
      word(Save + 8) != 0xa90f57fe || // stp x30,x21,[sp,#240]
      hasPatch(PatchWords, Entry + Save, Entry + Save + 12))
    return 0;
  if (hasPatch(PatchWords, Entry, Entry + Bank + 4) ||
      hasPatch(PatchWords, Entry + End - Trailer, Entry + End - 16))
    return 0;
  return closedExceptionExit(Image, Metadata, PatchWords, Entry, Size, End, 8)
             ? End
             : 0;
}

uint64_t flatAssemblySize(const BinaryImage &Image,
                          const linux_arm64::KernelSymbols &Symbols,
                          const AArch64LinuxKernelMetadata &Metadata,
                          const linux_arm64::KernelRoutine &Routine,
                          uint64_t Size, const PatchRanges &PatchWords,
                          const FrameRanges &Frames) {
  using ABI = AArch64LinuxRoutineABI;
  const auto Entry = Routine.Entry;
  if (Size < 8 || (Entry | Size) % 4 || Size >= InvalidVA - Entry)
    return Size;
  const bool Boot = Routine.Name == "__primary_switch" ||
                    Routine.Name == "__primary_switched";
  const bool IDMap =
      Routine.Name == "cpu_resume" || Routine.Name == "enter_vhe";
  if (!Boot && !IDMap && Routine.ABI != ABI::ClearPage &&
      Routine.ABI != ABI::CopyPage && Routine.ABI != ABI::MemoryCopy &&
      Routine.ABI != ABI::CopyUser && Routine.ABI != ABI::ClearUser &&
      Routine.ABI != ABI::CRC32 && Routine.ABI != ABI::SuspendRegisters &&
      Routine.ABI != ABI::KVMDebugSwitch)
    return Size;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return Size;
  const va_t Limit = Entry + Size;
  va_t End = Limit;
  if (IDMap) {
    End = idmapTransferEnd(Image, Symbols, Routine, Code, Limit);
    if (End == Limit || hasPatch(PatchWords, Entry, Limit) ||
        hasForeignSite(Metadata, Entry, Limit) ||
        Image.hasBytePatchIn(Entry, Size))
      return Size;
  } else if (Boot) {
    End = primaryTransferEnd(Image, Symbols, Routine, Code, Limit, PatchWords);
    if (End == Limit || hasPatch(PatchWords, End - 12, End))
      return Size;
  } else {
    const auto last = [&] {
      return readLE<uint32_t>(Code + (End - Entry) - 4);
    };
    // A KCFI word belongs to the following frame, not the preceding RET.
    if (Symbols.HasCFIFailureHandler && last() != 0xd65f03c0) {
      const auto Next = llvm::lower_bound(Frames, std::pair{Limit, va_t{0}});
      if (Next != Frames.end() && Next->first == Limit)
        End -= 4;
    }
    while (End > Entry && (!last() || last() == aarch64::kNop))
      End -= 4;
    if (End == Limit || End == Entry || last() != 0xd65f03c0 ||
        hasPatch(PatchWords, End - 4, Limit))
      return Size;
  }
  return hasTailReference(Metadata, Code, Entry, End, Limit) ? Size
                                                             : End - Entry;
}

// proc.S: the CPU that does the remap publishes zero and returns. In
// older Images the walk after that RET has local labels for each level.
// Only join those labels if they are targets of the walk itself.
static bool kptiWalk(const uint8_t *Code, const KernelSymbols *Flat, va_t Entry,
                     uint64_t Size, unsigned Start, unsigned Secondary,
                     bool WithPTE) {
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  llvm::SmallDenseSet<unsigned, 16> Targets;
  bool PGD = false, PTE = false, Released = false;
  for (unsigned I = Start; I < Secondary; I += 4) {
    const auto W = word(I);
    PGD |= W == (WithPTE ? 0xd5182022u : 0xaa0203e5u); // TTBR1 = X2 / X5 = X2
    PTE |= W == 0xaa0503e0; // mov x0, x5 (saved temp_pte_va)
    if (W == 0xd65f03c0) {
      if (I == Start || word(I - 4) != 0xb900009f) // str wzr, [x4]
        return false;
      Released = true;
    } else if (auto Delta = branchDisplacement(W)) {
      const int64_t To = I + *Delta;
      if (To < Start || To >= Secondary ||
          (branch::A64BranchOrLink.matches(W) && !branch::A64Branch.matches(W)))
        return false;
      if (Flat && Size < Secondary)
        Targets.insert(To);
    } else if (hasControlTransfer(W)) {
      return false;
    }
  }
  if (!PGD || PTE != WithPTE || !Released)
    return false;
  if (!Flat)
    return true;
  while (Size < Secondary) {
    if (!Targets.contains(Size))
      return false;
    const auto Label = Flat->textSymbolAtOrBefore(Entry + Size, true);
    if (!Label || !Label->Size || Label->Size % 4 ||
        Label->Size > Secondary - Size)
      return false;
    Size += Label->Size;
  }
  return Size == Secondary;
}

// The secondary CPU switches TTBR1, increments the rendezvous word,
// waits for the remapper and restores its original TTBR1. The wait loop
// can also be shared by a branch into wait_linear_map_split_to_ptes.
// In that case count only the branch in the remapper's physical extent.
std::optional<KernelEntryMatch>
kptiEntry(const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
          const KernelSymbols *Flat, llvm::StringRef Name, va_t Entry,
          uint64_t Size) {
  using ABI = AArch64LinuxRoutineABI;
  const bool Remap = Name == "idmap_kpti_install_ng_mappings";
  if ((Entry | Size) % 4 || Size < (Remap ? 44u : 16u) ||
      Size > InvalidVA - Entry)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  unsigned At = word(0) == aarch64::kBTI_C ? 4 : 0;
  // Backports need not change the release banner. Only the four-argument
  // version saves X3 before reading TTBR1 and reuses it as a PTE cursor.
  const bool WithPTE = Remap && word(At) == 0xaa0303e5;
  if (WithPTE)
    At += 4;
  if (word(At) != 0xd5382023)
    return std::nullopt;
  At += 4;
  if (bootDataAddress(word(At), word(At + 4), Entry + At, 4))
    At += 8;
  else if ((word(At) & aarch64::kADRP_FixedBits) == (aarch64::kADR_Op | 4))
    At += word(At + 4) == aarch64::kNop ? 8 : 4;
  else
    return std::nullopt;
  uint64_t Limit = Size;
  if (Remap) {
    if ((word(At) & 0xff00001f) != 0x35000000 || // cbnz w0, secondary
        word(At + 4) != 0xd50320bf || word(At + 8) != 0xd503205f ||
        word(At + 12) != 0x885ffc91 || word(At + 16) != 0x4a010231 ||
        word(At + 20) != 0x35ffffb1) // ldaxr; eor w17,w17,w1; cbnz
      return std::nullopt;
    const auto Delta = branch::a64ConditionalBranchDisplacement(word(At));
    if (!Delta || *Delta <= 24 || uint64_t(*Delta) > InvalidVA - Entry - At)
      return std::nullopt;
    const unsigned Secondary = At + *Delta;
    if (Flat) {
      auto End =
          localLabelEnd(*Flat, Entry + Secondary, "__idmap_kpti_secondary");
      if (!End)
        return std::nullopt;
      Limit = *End - Entry;
    }
    if (Secondary >= Limit || !fileBytes(Image, Entry, Limit, true) ||
        !kptiWalk(Code, Flat, Entry, Size, At + 24, Secondary, WithPTE))
      return std::nullopt;
    At = Secondary;
  } else if (Flat) {
    // The local tail has had different spellings. Require the actual
    // boundary, unique local binding and a complete exclusive loop.
    if (Size != At + 28)
      return std::nullopt;
    const auto Tail = Flat->textSymbolAtOrBefore(Entry + Size, true);
    if (!Tail || Tail->Size > InvalidVA - Entry - Size)
      return std::nullopt;
    Limit += Tail->Size;
  }
  if (Limit < At + 32 || !fileBytes(Image, Entry, Limit, true) ||
      (word(At) & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | 16) ||
      word(At + 4) != 0xaa1003f1 || word(At + 8) != 0xd5182031 ||
      word(At + 12) != 0xd5033fdf || word(At + 16) != 0xd508871f ||
      word(At + 20) != 0xd503379f || word(At + 24) != 0xd5033fdf)
    return std::nullopt;
  At += 28;
  constexpr uint32_t Wait[] = {
      0x885f7c90, 0x11000610, 0x88117c90, 0x35ffffb1, // atomic increment
      0xd50320bf, 0xd503205f, 0x885f7c90, 0x35ffffd0, // wait for zero
      0xd5182023, 0xd5033fdf, 0xd65f03c0};            // restore; isb; ret
  const bool Shared = Remap && branch::A64Branch.matches(word(At));
  const auto End = At + (Shared ? 4 : sizeof(Wait));
  if (End > Limit ||
      (End != Limit &&
       (!Flat || !Shared ||
        hasTailReference(Metadata, Code, Entry, Entry + End, Entry + Limit))))
    return std::nullopt;
  const auto Stable = [&](va_t Begin, uint64_t Bytes) {
    return Bytes <= InvalidVA - Begin &&
           kernelTextSize(Metadata, Begin, Bytes) == Bytes &&
           !hasPatch(Metadata.AlternativeSites, Begin, Begin + Bytes) &&
           Metadata.exceptionSitesIn(Begin, Begin + Bytes).empty();
  };
  if (!Stable(Entry, End))
    return std::nullopt;
  const auto *Loop = Code + At;
  if (Shared) {
    const auto To =
        relativeAddress(Entry + At, branch::a64BranchDisplacement(word(At)));
    if (!To || *To < Entry + End || !Stable(*To, sizeof(Wait)))
      return std::nullopt;
    Loop = fileBytes(Image, *To, sizeof(Wait), true);
    if (!Loop)
      return std::nullopt;
  }
  for (const auto W : Wait) {
    if (readLE<uint32_t>(Loop) != W)
      return std::nullopt;
    Loop += 4;
  }
  return KernelEntryMatch{End, !Remap    ? ABI::VoidFunction
                               : WithPTE ? ABI::KPTIRemapWithPTE
                                         : ABI::KPTIRemap};
}

// secondary_holding_pen is an assembly hand-off, not a C call followed
// by a return. Older kernels consume W0 in set_cpu_boot_mode_flag; later
// kernels compare X2 so that X0 reaches secondary_startup unchanged.
uint64_t holdingPenSize(const BinaryImage &Image,
                        const AArch64LinuxKernelMetadata &Metadata,
                        const linux_arm64::KernelSymbols *Symbols,
                        std::optional<va_t> Release, const PatchRanges &Patches,
                        va_t Entry, uint64_t Size) {
  constexpr unsigned Loop = 5 * 4;
  if (!Release || *Release % 8 || (Entry | Size) % 4 ||
      Size > InvalidVA - Entry)
    return 0;
  if (Symbols) {
    // The raw symbol ends at the inner pen label. Do not cross an alias
    // or accept a different backedge just because the next slot is WFE.
    const auto Next = localLabelEnd(*Symbols, Entry + Size, "pen");
    if (!Next || *Next - Entry - Size != Loop)
      return 0;
    Size += Loop;
  }
  constexpr unsigned MPIDRToEnd = 7 * 4 + Loop;
  if (Size < MPIDRToEnd + 4 || Size > MPIDRToEnd + 12 ||
      kernelTextSize(Metadata, Entry, Size) != Size ||
      hasPatch(Patches, Entry, Entry + Size) ||
      !Metadata.exceptionSitesIn(Entry, Entry + Size).empty())
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return 0;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  const unsigned M = Size - MPIDRToEnd;
  const unsigned Pen = Size - Loop;
  const bool Old = word(M) == 0xd53800a0; // mrs x0 or x2,mpidr_el1
  // MPIDR_HWID_BITMASK; AND; ADR_L x3,secondary_holding_pen_release
  const auto Slide = Symbols ? Symbols->LinkText - Symbols->ImageBase : 0;
  if ((!Old && word(M) != 0xd53800a2) || word(M + 4) != 0xd2c01fe1 ||
      word(M + 8) != 0xf2a01fe1 || word(M + 12) != 0xf29fffe1 ||
      word(M + 16) != (Old ? 0x8a010000u : 0x8a010042u) ||
      linux_arm64::bootDataAddress(word(M + 20), word(M + 24),
                                   Entry + Slide + M + 20,
                                   3) != *Release + Slide ||
      word(Pen) != 0xf9400064 || // ldr x4,[x3]
      word(Pen + 4) != (Old ? 0xeb00009fu : 0xeb02009fu) ||
      (word(Pen + 8) & 0xff00001f) != 0x54000000 ||
      word(Pen + 12) != 0xd503205f ||
      word(Pen + 16) != 0x17fffffc) // wfe; b pen
    return 0;
  const auto targets = [&](unsigned At, llvm::StringRef Name) {
    const auto Delta = branchDisplacement(word(At));
    if (!Delta)
      return false;
    const auto PC = relativeAddress(Entry + At, *Delta);
    if (!PC || *PC - Entry < Size || !fileBytes(Image, *PC, 4, true) ||
        Metadata.isReplacementStorage(*PC))
      return false;
    if (!Symbols)
      return Image.statedFunctionNameAt(*PC) == Name;
    const auto Label = Symbols->textSymbolAtOrBefore(*PC);
    return Label && Label->Addr == *PC && Label->Name == Name;
  };
  unsigned Call = word(0) == aarch64::kBTI_C ? 4 : 0;
  if (!Old && word(Call) == 0xaa1f03e0) // mov x0,xzr
    Call += 4;
  if (M != Call + (Old ? 8 : 4) || !branch::A64BranchLink.matches(word(Call)) ||
      !targets(Call, "init_kernel_el") ||
      (Old && (!branch::A64BranchLink.matches(word(Call + 4)) ||
               !targets(Call + 4, "set_cpu_boot_mode_flag"))) ||
      !targets(Pen + 8, "secondary_startup"))
    return 0;
  return Size;
}

bool bootBlockName(llvm::StringRef Name) {
  return Name == "primary_entry" || Name == "__secondary_too_slow" ||
         Name == "__no_granule_support";
}

// head.S enters these blocks by B or a conditional branch, not BL. An
// entry in the Image header is distinct from the PE stub's entry point.
// Keep the two failed-start loops intact, including their status write.
bool hasBootBlock(const BinaryImage &Image,
                  const AArch64LinuxKernelMetadata &Metadata,
                  const uint8_t *Header, llvm::StringRef Name, va_t Entry,
                  uint64_t Size) {
  if (Size < 12 || (Entry | Size) % 4 || Size > InvalidVA - Entry ||
      kernelTextSize(Metadata, Entry, Size) != Size)
    return false;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return false;
  const auto word = [&](uint64_t Off) { return readLE<uint32_t>(Code + Off); };
  const auto Last = word(Size - 4);
  if (!branch::A64Branch.matches(Last))
    return false;
  const auto Target = branch::a64BranchTarget(Last, Entry + Size - 4);
  if (!Target)
    return false;
  if (Name == "primary_entry") {
    if (!Header || !linux_arm64::hasImageHeader({Header, 64}) ||
        !branch::A64BranchLink.matches(word(0)) ||
        !branch::A64BranchLink.matches(word(4)) || *Target - Entry < Size ||
        !fileBytes(Image, *Target, 4, true) ||
        Metadata.isReplacementStorage(*Target))
      return false;
    const unsigned At = readLE<uint16_t>(Header) == 0x5a4d ? 4 : 0;
    const auto Jump = readLE<uint32_t>(Header + At);
    return branch::A64Branch.matches(Jump) &&
           branch::a64BranchTarget(Jump, Image.Base + At) == Entry;
  }
  const unsigned Start = word(0) == aarch64::kBTI_C ? 4 : 0;
  if (word(Size - 12) != 0xd503205f || word(Size - 8) != 0xd503207f)
    return false; // wfe; wfi
  if (Name == "__secondary_too_slow")
    return Size == Start + 12 && *Target == Entry;
  // update_early_cpu_boot_status stores the stuck/no-granule code,
  // publishes it with DMB SY; DC IVAC, and only then enters the loop.
  return Size == Start + 36 && *Target == Entry + Size - 12 &&
         word(Start) == 0xd2804042 &&
         linux_arm64::bootDataAddress(word(Start + 4), word(Start + 8),
                                      Entry + Start + 4, 1) &&
         word(Start + 12) == 0xf9000022 && word(Start + 16) == 0xd5033fbf &&
         word(Start + 20) == 0xd5087621;
}

// The Linux BPF PLT reaches dummy_tramp via BR X10. The incoming return
// address is in X9; the trampoline returns to its caller through saved LR.
uint64_t dummyTrampolineSize(const BinaryImage &Image,
                             const AArch64LinuxKernelMetadata &Metadata,
                             const PatchRanges &PatchWords, va_t Entry,
                             uint64_t Limit) {
  if (Entry % 4 || Limit < 12 || Limit > InvalidVA - Entry)
    return 0;
  const auto *Code = fileBytes(Image, Entry, Limit, true);
  if (!Code)
    return 0;
  const unsigned Skip = readLE<uint32_t>(Code) == 0xd503249f ? 4 : 0; // BTI J
  const unsigned Size = Skip + 12;
  if (Size > Limit || kernelTextSize(Metadata, Entry, Size) != Size ||
      hasPatch(PatchWords, Entry, Entry + Size))
    return 0;
  const auto *Body = Code + Skip;
  return readLE<uint32_t>(Body) == 0xaa1e03ea &&             // MOV X10, X30
                 readLE<uint32_t>(Body + 4) == 0xaa0903fe && // MOV X30, X9
                 readLE<uint32_t>(Body + 8) == 0xd65f0140    // RET X10
             ? Size
             : 0;
}

// hyp-init.S changes both TTBR0_EL2 and SP, then RETs to a continuation
// supplied by its caller, not to LR. The idmap's literal pool follows RET.
// Older images pass an init-params pointer, newer ones pass PGD and SP
// directly. Require the matching disable/restore pair and transfer register.
std::optional<KernelEntryMatch> switchPGDEntry(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
    const PatchRanges &PatchWords, va_t Entry, uint64_t Size, bool Anonymous) {
  Size = kernelTextSize(Metadata, Entry, Size);
  if ((Entry | Size) % 4 || Size < 64 || Size > InvalidVA - Entry)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  uint64_t At = 0;
  const auto word = [&] { return readLE<uint32_t>(Code + At); };
  if (word() == aarch64::kBTI_C)
    At += 4;
  constexpr uint32_t ISB = 0xd5033fdf, DSB = 0xd503379f;
  const auto take = [&](uint32_t Value) {
    if (At == Size || word() != Value)
      return false;
    At += 4;
    return true;
  };
  if (!take(ISB))
    return std::nullopt;
  const bool Params = word() == 0xd53c1002; // MRS X2, SCTLR_EL2
  if (!take(Params ? 0xd53c1002 : 0xd53c1003) ||
      !take(Params ? 0x927ff843 : 0x927ff864) || // clear SCTLR.M
      !take(Params ? 0xd51c1003 : 0xd51c1004) || !take(ISB) ||
      !take(0xd50c871f)) // TLBI ALLE2
    return std::nullopt;
  const auto loadParam = [&](unsigned Reg) {
    if (At == Size || (word() & 0xffc003ffu) != (0xf9400000u | Reg))
      return false; // LDR Xt, [X0, #offset]
    At += 4;
    return true;
  };
  if ((Params && !loadParam(3)) || !take(Params ? 0xaa0303e4 : 0xaa0003e5))
    return std::nullopt;
  const va_t CNP = Entry + At;
  if (!take(aarch64::kNop) || !take(Params ? 0xd51c2004 : 0xd51c2005) ||
      (Params && !loadParam(0)) || !take(Params ? 0x9100001f : 0x9100003f))
    return std::nullopt; // optional CNP patch; MSR TTBR0_EL2; MOV SP, Xn
  if ((take(DSB) && !take(ISB)) || !take(Params ? 0xd51c1002 : 0xd51c1003) ||
      !take(ISB) || !take(0xd508751f) || !take(DSB) ||
      !take(ISB) || // IC IALLU; DSB NSH; ISB
      !take(Params ? 0xd65f0020 : 0xd65f0040))
    return std::nullopt;
  if (hasForeignSite(Metadata, Entry, Entry + At) ||
      hasPatch(PatchWords, Entry, CNP) ||
      hasPatch(PatchWords, CNP + 4, Entry + At) ||
      (Anonymous && !hasPatch(PatchWords, CNP, CNP + 4)))
    return std::nullopt;
  if (hasPatch(PatchWords, CNP, CNP + 4)) {
    const auto Patches = physicalPatches(Image, &Metadata, CNP, CNP + 4);
    if (!Patches || Patches->size() != 1)
      return std::nullopt;
    const auto &P = Patches->front();
    const auto *Code = fileBytes(Image, P.Replacement, 4);
    if (P.Callback || P.Size != 4 || !Code ||
        readLE<uint32_t>(Code) != (Params ? 0xb2400084u : 0xb24000a5u))
      return std::nullopt; // ORR Xt, Xt, #1 on the TTBR operand
  }
  using ABI = AArch64LinuxRoutineABI;
  return KernelEntryMatch{At,
                          Params ? ABI::KVMSwitchParams : ABI::KVMSwitchPGD};
}

// Older flat Images omit all nVHE names between the idmap link markers.
// Accept only a unique switch after ERET with an independent CNP patch site.
void publishUnnamedSwitchPGD(BinaryImage &Image,
                             AArch64LinuxKernelMetadata &Metadata,
                             const linux_arm64::KernelSymbols &Symbols,
                             const PatchRanges &PatchWords, va_t Start,
                             uint64_t Size) {
  if ((Start | Size) % 4 || Size > InvalidVA - Start)
    return;
  const auto End = Symbols.textSymbolAtOrBefore(Start + Size);
  if (!End || End->Name != "__hyp_idmap_text_end" || End->Addr != Start + Size)
    return;
  const auto *Code = fileBytes(Image, Start, Size, true);
  if (!Code)
    return;
  std::optional<std::pair<Symbol, AArch64LinuxRoutineABI>> Match;
  for (uint64_t Offset = 4; Offset < Size; Offset += 4) {
    if (readLE<uint32_t>(Code + Offset - 4) != 0xd69f03e0)
      continue;
    const va_t Entry = Start + Offset;
    if (const auto Switch = switchPGDEntry(Image, Metadata, PatchWords, Entry,
                                           Size - Offset, true)) {
      if (Match)
        return;
      Match.emplace(Symbol::makeFunc(Entry, Switch->Size), Switch->ABI);
    }
  }
  if (Match) {
    Metadata.RoutineABIs.emplace(Match->first.Addr, Match->second);
    Image.Symbols.push_back(std::move(Match->first));
  }
}

std::optional<KernelEntryMatch> bootModeEntry(
    const BinaryImage &Image, const AArch64LinuxKernelMetadata &Metadata,
    const linux_arm64::KernelSymbols *Symbols, va_t Entry, uint64_t Size) {
  if (Entry % 4 || Size < 12 || Size % 4 || Size > InvalidVA - Entry)
    return std::nullopt;
  const auto *Head = fileBytes(Image, Entry, Size, true);
  if (!Head)
    return std::nullopt;
  const auto head = [&](size_t At) { return readLE<uint32_t>(Head + At); };
  unsigned Start = head(0) == aarch64::kBTI_C ? 4 : 0;
  // Some kernels disable the MMU before checking CurrentEL.
  if (Size >= Start + 24 && head(Start) == 0xd2a60a00 &&
      head(Start + 4) == 0xf2810000 && head(Start + 8) == 0xd5181000)
    Start += 12;
  const unsigned EL1 = Start + 12;
  if (Size < EL1 || (Symbols && Size != EL1))
    return std::nullopt;
  const bool MMU = head(Start) == 0xd5384241; // mrs x1, CurrentEL
  const uint32_t Branch = head(EL1 - 4);
  if ((!MMU && head(Start) != 0xd5384240) ||
      head(Start + 4) != (MMU ? 0xf100203f : 0xf100201f) || // cmp xN, #8
      (Branch & 0xff00001f) != 0x54000000)                  // b.eq
    return std::nullopt;
  const auto Delta = branch::a64ConditionalBranchDisplacement(Branch);
  if (!Delta || *Delta < 16)
    return std::nullopt;
  const uint64_t EL2 = EL1 - 4 + *Delta;
  if (Symbols) {
    const auto Next = localLabelEnd(*Symbols, Entry + EL1, "init_el1");
    if (!Next || *Next - Entry != EL2)
      return std::nullopt;
    const auto Limit = localLabelEnd(*Symbols, *Next, "init_el2");
    if (!Limit)
      return std::nullopt;
    Size = *Limit - Entry;
    if (const auto Tail = localLabelEnd(*Symbols, *Limit, "__cpu_stick_to_vhe"))
      Size = *Tail - Entry;
  }
  if (Size < EL2 + 12 || kernelTextSize(Metadata, Entry, Size) != Size)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](uint64_t At) { return readLE<uint32_t>(Code + At); };
  constexpr uint32_t Eret = 0xd69f03e0;
  if (word(EL2 - 12) != 0xd518403e || // msr elr_el1, lr
      word(EL2 - 8) != 0x5281c220 || word(EL2 - 4) != Eret)
    return std::nullopt;

  using ABI = AArch64LinuxRoutineABI;
  if (word(Size - 12) == 0x5281c240 && word(Size - 8) == 0xaa020000 &&
      word(Size - 4) == Eret) { // mov w0, #BOOT_CPU_MODE_EL2; orr x0,x0,x2
    if (MMU) {
      if (word(EL2) != 0xd51c403e ||                  // msr elr_el2, lr
          (word(EL2 + 4) & 0xff00001f) != 0xb4000000) // cbz x0, ...
        return std::nullopt;
      return KernelEntryMatch{Size, ABI::BootModeInitMMU};
    }
    if (Size >= EL2 + 16 && word(Size - 16) == 0xd51c403e)
      return KernelEntryMatch{Size, ABI::BootModeInitFlags};
    return std::nullopt;
  }
  // Earlier VHE implementations ERET through a local HVC stub. Its RET
  // returns to the original caller, not to the EL2 path.
  uint64_t End = Size;
  if (word(Size - 4) == 0xd65f03c0) {
    if (Size < EL2 + 52 || word(Size - 16) != 0xd2800060 ||
        word(Size - 12) != 0xd4000002 || word(Size - 8) != 0xd281c240 ||
        word(Size - 52) !=
            aarch64::encodePCRelativeAddress(aarch64::AddressInstruction::ADR,
                                             0, Size - 52, Size - 16) ||
        word(Size - 48) != 0xd5184020 || word(Size - 44) != Eret)
      return std::nullopt;
    End -= 16;
  }
  if (MMU || word(End - 12) != 0xd51c403e || word(End - 8) != 0x5281c240 ||
      word(End - 4) != Eret)
    return std::nullopt;
  return KernelEntryMatch{Size, ABI::BootModeInit};
}

// work_pending is also used as an ordinary name elsewhere in the kernel.
// The return-to-user path branches over its fast exit to this label and
// the slow path rejoins at finish_ret_to_user.
std::optional<uint64_t> userReturnWorkSize(const BinaryImage &Image,
                                           const Symbol &Start,
                                           const Symbol &Finish,
                                           const Symbol &Work) {
  if (Start.Addr >= Finish.Addr || Finish.Addr >= Work.Addr ||
      (Work.Addr - Start.Addr) % 4 || (Finish.Addr - Start.Addr) % 4)
    return std::nullopt;
  const uint64_t PrefixSize = Finish.Addr - Start.Addr;
  if (PrefixSize > Start.Size)
    return std::nullopt;
  const auto *Prefix = fileBytes(Image, Start.Addr, PrefixSize, true);
  if (!Prefix)
    return std::nullopt;
  bool HasEntry = false;
  for (uint64_t Offset = 0; Offset != PrefixSize; Offset += 4)
    if (const auto Displacement = branch::a64ConditionalBranchDisplacement(
            readLE<uint32_t>(Prefix + Offset));
        Displacement &&
        relativeAddress(Start.Addr + Offset, *Displacement) == Work.Addr) {
      HasEntry = true;
      break;
    }
  if (!HasEntry)
    return std::nullopt;

  // In vmlinux, the local label may have no size of its own. The enclosing
  // ret_to_user declaration then bounds the scan of its slow path.
  const uint64_t WorkOffset = Work.Addr - Start.Addr;
  const uint64_t Bound = Work.Size                 ? Work.Size
                         : WorkOffset < Start.Size ? Start.Size - WorkOffset
                                                   : 0;
  if (!Bound || Bound % 4)
    return std::nullopt;
  const auto *Body = fileBytes(Image, Work.Addr, Bound, true);
  if (!Body)
    return std::nullopt;
  for (uint64_t Offset = 0; Offset != Bound; Offset += 4) {
    const uint32_t Word = readLE<uint32_t>(Body + Offset);
    if (branch::A64Branch.matches(Word) &&
        branch::a64BranchTarget(Word, Work.Addr + Offset) == Finish.Addr)
      return Offset + 4;
    if (isAArch64BlockEndWord(Word))
      break;
  }
  return std::nullopt;
}

// Flat kallsyms classifies even inline data as local text. Require
// a closed predecessor and an address computed and consumed by the
// following routine. Neither a type word nor a live entry can serve.
bool flatExclusiveWord(const BinaryImage &Image,
                       const linux_arm64::KernelSymbols &Symbols,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Addr) {
  if (Addr < 4)
    return false;
  const auto Prefix = linux_arm64::exclusiveWordUse(Image, Addr);
  const auto *Prior = Prefix ? fileBytes(Image, Addr - 4, 4, true) : nullptr;
  if (!Prior || readLE<uint32_t>(Prior) != 0xd65f03c0 ||
      hasPatch(PatchWords, Addr - 4, Addr + 4 + Prefix) ||
      kernelTextSize(Metadata, Addr - 4, 8 + Prefix) != 8 + Prefix ||
      Image.isFunctionContinuationAt(Addr))
    return false;
  const auto Before = Symbols.textSymbolAtOrBefore(Addr - 4);
  const auto After = Symbols.textSymbolAtOrBefore(Addr + 4);
  if (!Before || !After || After->Addr != Addr + 4 || After->Size < Prefix ||
      Symbols.textSymbolAtOrBefore(Addr + 4, true) ||
      After->Size >= InvalidVA - After->Addr)
    return false;
  const va_t Limit = After->Addr + After->Size;
  const auto *Code = fileBytes(Image, Before->Addr, Limit - Before->Addr, true);
  if (!Code || Before->Addr % 4 || Limit % 4)
    return false;
  for (va_t PC = Before->Addr; PC < Limit; PC += 4)
    if (const auto D =
            branchDisplacement(readLE<uint32_t>(Code + (PC - Before->Addr)));
        D && relativeAddress(PC, *D) == Addr)
      return false;
  const auto targets = [&](const auto &J) {
    return J.Site == Addr || J.Target == Addr;
  };
  return !llvm::any_of(Metadata.JumpLabels, targets) &&
         !llvm::any_of(Metadata.ReplacementTransfers, targets) &&
         !llvm::any_of(Metadata.ExceptionSites, [&](const auto &Site) {
           return Site.PC == Addr || Site.Fixup == Addr;
         });
}

// Modern entry.S splits each kernel_ventry from its save frame and
// shares a return sequence between the handlers of the same EL. Do not
// extend the table, the frame, or either C handler across those edges.
bool EL1VectorTables::isFrame(const BinaryImage &Image,
                              const AArch64LinuxKernelMetadata &Metadata,
                              const PatchRanges &PatchWords,
                              llvm::StringRef Name, va_t Entry, uint64_t Size,
                              const KernelSymbols *Flat) const {
  const auto Index = el1HandlerSlot(Name);
  if ((!Index && Name != "ret_to_kernel") || Size < ExceptionBank + 12 ||
      (Entry | Size) % 4 || Size >= InvalidVA - Entry ||
      (Flat && localLabelEnd(*Flat, Entry, Name) != Entry + Size))
    return false;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return false;
  const auto word = [&](uint64_t Offset) {
    return readLE<uint32_t>(Code + Offset);
  };
  if (!Index)
    return word(0) == 0xd5034fdf && word(Size - 12) == 0xd69f03e0 &&
           !hasPatch(PatchWords, Entry, Entry + 4) &&
           userRestoreSize(Image, Metadata, PatchWords, Entry, Size) == Size;

  const bool User = *Index >= 8;
  const auto Return = User ? ReturnUser : ReturnKernel;
  const va_t End = Entry + Size;
  if (Return == InvalidVA || Return - Entry < Size ||
      !fileBytes(Image, Return, 4, true) ||
      Metadata.isReplacementStorage(Return) ||
      word(Size - 12) != 0x910003e0 || // MOV X0, SP
      !branch::A64BranchLink.matches(word(Size - 8)) ||
      !branch::A64Branch.matches(word(Size - 4)) ||
      branch::a64BranchTarget(word(Size - 4), End - 4) != Return ||
      hasPatch(PatchWords, End - 12, End) || !Dispatch ||
      (*Dispatch)[*Index] != Entry)
    return false;
  const auto Target = branch::a64BranchTarget(word(Size - 8), End - 8);
  if (!Target || *Target - Entry < Size ||
      !fileBytes(Image, *Target, 4, true) ||
      Metadata.isReplacementStorage(*Target))
    return false;
  if (Flat) {
    const auto Callee = Flat->textSymbolAtOrBefore(*Target);
    if (!Callee || Callee->Addr != *Target)
      return false;
    llvm::StringRef Handler = Callee->Name;
    if (!Handler.consume_back("_handler") || Handler != Name)
      return false;
  } else if (Handlers[*Index] != Target)
    return false;

  // EL0 may enable DIT before saving x0. A callback or an arbitrary
  // replacement on the leading NOP does not prove that prefix.
  unsigned Prefix = 0;
  if (User && word(0) == aarch64::kNop) {
    const auto Patches = physicalPatches(Image, &Metadata, Entry, Entry + 4);
    if (!Patches || Patches->size() != 1 || Patches->front().Callback ||
        Patches->front().Size != 4 ||
        readLE<uint32_t>(fileBytes(Image, Patches->front().Replacement, 4)) !=
            0xd503415f) // MSR DIT, #1
      return false;
    Prefix = 4;
  }
  const bool Compat = *Index >= 12;
  const unsigned Save = Prefix + (Compat ? 4 : 0);
  return Size >= Save + ExceptionBank + 12 &&
         (!Compat || word(Prefix) == 0x2a0003e0) &&
         exceptionRegisterBank(Code + Save, false) &&
         !hasPatch(PatchWords, Entry + Prefix, Entry + Save + ExceptionBank) &&
         closedExceptionExit(Image, Metadata, PatchWords, Entry, Size, Size);
}

uint64_t vectorFrameSize(const BinaryImage &Image,
                         const AArch64LinuxKernelMetadata &Metadata,
                         const PatchRanges &PatchWords, llvm::StringRef Name,
                         va_t Entry, uint64_t Size,
                         const linux_arm64::KernelSymbols *Flat,
                         const ExceptionLabels *ELF) {
  if (Entry % 4 || Size % 4 || Size >= InvalidVA - Entry)
    return 0;
  if (Name == "el2_error")
    return hypErrorSize(Image, Metadata, PatchWords, Entry, Size);
  if (Name == "finish_ret_to_user" || Name == "ret_to_user") {
    // On older entry.S, a conditional branch skips the fast exit to
    // work_pending, which rejoins at finish_ret_to_user. Prove both
    // edges before extending the outer entry over these two labels.
    if (Flat && Name == "ret_to_user" && Size) {
      const va_t Finish = Entry + Size;
      if (const auto Work =
              localLabelEnd(*Flat, Finish, "finish_ret_to_user")) {
        const auto Next = localLabelEnd(*Flat, *Work, "work_pending");
        if (!Next || userRestoreSize(Image, Metadata, PatchWords, Finish,
                                     *Work - Finish) != *Work - Finish)
          return 0;
        if (const auto Tail =
                userReturnWorkSize(Image, Symbol{"", Entry, Size},
                                   Symbol{"", Finish, *Work - Finish},
                                   Symbol{"", *Work, *Next - *Work})) {
          const auto End = *Work + *Tail;
          if (kernelTextSize(Metadata, Entry, End - Entry) == End - Entry &&
              !hasPatch(PatchWords, Entry, Finish) &&
              !hasPatch(PatchWords, *Work, End))
            return End - Entry;
        }
        return 0;
      }
    }
    return userRestoreSize(Image, Metadata, PatchWords, Entry, Size);
  }
  if (Name == "el1_sync" || Name == "el1_irq" || Name == "el1_error")
    return exceptionFrameSize(Image, Metadata, PatchWords, Entry, Size);
  const bool BadStack = Name == "__bad_stack";
  const bool Naked = Name == "el0_irq_naked" || Name == "el0_error_naked";
  if (!BadStack && !Name.starts_with("el0_") && !Name.starts_with("el1_"))
    return 0;
  if (!Size && ELF) {
    if (BadStack && ELF->Invalid && *ELF->Invalid != InvalidVA &&
        *ELF->Invalid > Entry)
      Size = *ELF->Invalid - Entry;
    else if (Naked) {
      const auto *Outer = Name == "el0_irq_naked" ? ELF->IRQ : ELF->Error;
      if (!Outer || Entry <= Outer->Addr ||
          Entry - Outer->Addr >= Outer->Size ||
          Outer->Size >= InvalidVA - Outer->Addr)
        return 0;
      Size = Outer->Size - (Entry - Outer->Addr);
    }
  }
  if (Flat && Size && (Name == "el0_irq" || Name == "el0_error")) {
    auto Inner = Name == "el0_irq" ? "el0_irq_naked" : "el0_error_naked";
    if (const auto Next = localLabelEnd(*Flat, Entry + Size, Inner))
      Size = *Next - Entry;
  }
  if (!Size || Size % 4 || Size >= InvalidVA - Entry)
    return 0;
  const auto *Code = fileBytes(Image, Entry, Size, true);
  if (!Code)
    return 0;
  const auto word = [&](uint64_t I) { return readLE<uint32_t>(Code + I); };
  if (!Naked) {
    // compat zero-extends W0; the overflow handler first reconstructs
    // SP. Both must then save the complete interrupted register bank.
    const unsigned Save = BadStack ? (word(0) == 0xd53bd060 ? 8 : 20)
                                   : (word(0) == 0x2a0003e0 ? 4 : 0);
    if (Size < Save + ExceptionBank + 8 ||
        !exceptionRegisterBank(Code + Save, false) ||
        hasPatch(PatchWords, Entry, Entry + Save + ExceptionBank))
      return 0;
  }
  uint64_t End = Size;
  if (Flat && (Entry + Size) % 64 == 0)
    while (End > 4 && Size - End < 60 && word(End - 4) == aarch64::kNop)
      End -= 4;
  if (BadStack || Name.contains("_invalid")) {
    // BRK #BUG alone cannot distinguish a non-resumable BUG from WARN.
    if (End < 16 || !branch::A64BranchLink.matches(word(End - 8)) ||
        !Metadata.isFatalBugAt(Entry + End - 4, Image) ||
        hasPatch(PatchWords, Entry + End - 8, Entry + End))
      return 0;
    if (BadStack &&
        (word(End - 16) != 0xf9007fe0 || word(End - 12) != 0x910003e0))
      return 0;
  } else {
    // The compat entry shares the inner handler; both ordinary paths
    // must tail-transfer to the named return sequence.
    if (!Name.starts_with("el0_") || !branch::A64Branch.matches(word(End - 4)))
      return 0;
    const auto Target = branch::a64BranchTarget(word(End - 4), Entry + End - 4);
    if (!Target || *Target - Entry < Size)
      return 0;
    if (Flat) {
      const auto Destination = Name == "el0_irq_compat"     ? "el0_irq_naked"
                               : Name == "el0_error_compat" ? "el0_error_naked"
                                                            : "ret_to_user";
      if (!localLabelEnd(*Flat, *Target, Destination))
        return 0;
    } else if (!ELF || Target != ELF->Return)
      return 0;
  }
  return closedExceptionExit(Image, Metadata, PatchWords, Entry, Size, End)
             ? End
             : 0;
}

} // namespace neverd::linux_arm64
