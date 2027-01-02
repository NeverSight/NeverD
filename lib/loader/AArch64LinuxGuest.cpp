//===- AArch64LinuxGuest.cpp - Guest and host continuations
//----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxGuest.h"

#include "AArch64LinuxVectors.h"

#include "neverd/support/AArch64Literal.h"

#include "llvm/ADT/DenseSet.h"

namespace neverd::linux_arm64 {

// smccc-call.S transfers two register banks through a saved X19; nVHE
// host.S forwards one in/out bank through X18. Both use *all* X0-X17,
// unlike the standard eight-input/four-output SMCCC projection.
uint64_t smcccBankSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata,
                       const PatchRanges &PatchWords, va_t Entry,
                       uint64_t Limit, AArch64LinuxRoutineABI ABI, bool HVC) {
  const bool Forward = ABI == AArch64LinuxRoutineABI::KVMForwardSMC;
  const unsigned Core = (Forward ? 21 : 24) * 4;
  if (Limit < Core || Entry % 4 || Limit > InvalidVA - Entry)
    return 0;
  const auto *Code =
      fileBytes(Image, Entry, std::min<uint64_t>(Core + 4, Limit), true);
  if (!Code)
    return 0;
  const unsigned Skip = readLE<uint32_t>(Code) == aarch64::kBTI_C ? 4 : 0;
  const auto Size = Core + Skip;
  if (Size > Limit || hasPatch(PatchWords, Entry, Entry + Size) ||
      hasForeignSite(Metadata, Entry, Entry + Size))
    return 0;
  const auto word = [&](unsigned I) {
    return readLE<uint32_t>(Code + Skip + 4 * I);
  };
  if (Forward) {
    if (word(0) != 0xaa0003f2 || word(10) != 0xd4000003 ||
        word(20) != 0xd65f03c0) // mov x18,x0; ...; smc #0; ...; ret
      return 0;
  } else if (word(0) != 0xa9bf4fe1 || word(1) != 0xaa0003f3 ||
             word(11) != (HVC ? 0xd4000002u : 0xd4000003u) ||
             word(12) != 0xf94003f3 || word(22) != 0xa8c14fff ||
             word(23) != 0xd65f03c0) {
    // STP X1,X19,[SP,#-16]!; MOV X19,X0; ...; LDR X19,[SP];
    // ...; LDP XZR,X19,[SP],#16; RET.
    return 0;
  }
  const unsigned Base = Forward ? 18 : 19;
  for (unsigned R = 0; R < 18; R += 2) {
    const uint32_t Pair = (R << 15) | ((R + 1) << 10) | (Base << 5) | R;
    if (word((Forward ? 1 : 2) + R / 2) != (0xa9400000 | Pair) ||
        word((Forward ? 11 : 13) + R / 2) != (0xa9000000 | Pair))
      return 0;
  }
  return Size;
}

// nVHE host.S saves a physical exception frame (including x8), calls
// handle_trap, then restores the frame through x29. The separately callable
// __host_enter sets x29 and branches back to the same post-call restore.
bool hasHostRestore(const BinaryImage &Image,
                    const AArch64LinuxKernelMetadata &Metadata,
                    const PatchRanges &PatchWords,
                    const linux_arm64::KernelSymbols *Symbols, va_t Exit,
                    uint64_t Size, va_t Enter, uint64_t EnterSize) {
  if (Exit % 4 || Enter % 4 || Exit >= Enter || Enter - Exit < 172 ||
      (EnterSize != 8 && EnterSize != 12) || EnterSize > InvalidVA - Enter)
    return false;
  const uint64_t Span = Enter - Exit;
  if (kernelTextSize(Metadata, Exit, Span + EnterSize) != Span + EnterSize ||
      Metadata.isReplacementStorage(Exit))
    return false;
  const auto *Code = fileBytes(Image, Exit, Span + EnterSize, true);
  if (!Code)
    return false;
  const auto word = [&](uint64_t At) { return readLE<uint32_t>(Code + At); };
  const unsigned Start = word(0) == aarch64::kBTI_C ? 4 : 0;
  const uint64_t Loads = Span - 76;
  const uint64_t Jump = Span + EnterSize - 4;
  if (Loads < Start + 96 ||
      word(Start + 8) != 0xd53cd041 ||  // mrs x1, TPIDR_EL2
      word(Start + 20) != 0xa9010c02 || // stp x2,x3,[x0,#16]
      word(Start + 24) != 0xa8c10fe2 || // ldp x2,x3,[sp],#16
      word(Start + 28) != 0xa9000c02 || // stp x2,x3,[x0]
      word(Start + 88) != 0xaa0003fd ||
      hasPatch(PatchWords, Exit + Start + 20, Exit + Start + 92) ||
      hasPatch(PatchWords, Exit + Loads, Enter - 8) ||
      hasPatch(PatchWords, Enter, Enter + EnterSize) ||
      word(Span - 12) != 0xd69f03e0 || word(Span - 8) != 0xd503379f ||
      word(Span - 4) != 0xd5033fdf || // eret; dsb nsh; isb
      (EnterSize == 12 && word(Span) != aarch64::kBTI_C) ||
      word(Jump - 4) != 0xaa0003fd || !branch::A64Branch.matches(word(Jump)))
    return false;
  // Check all of the register bank, including the LDR/STR X18 between
  // the even and odd pairs. Panic can enter at X8, not just at X0.
  for (unsigned I = 0; I < 16; ++I) {
    const unsigned R = 2 * I - unsigned(I > 9);
    const uint32_t Pair = (R << 15) | ((R + 1) << 10) | R;
    const uint32_t Load = I == 9 ? 0xf9404bb2 : 0xa94003a0 | Pair;
    const uint32_t Save = I == 9 ? 0xf9004812 : 0xa9000000 | Pair;
    if (word(Loads + 4 * I) != Load ||
        (I >= 2 && word(Start + 24 + 4 * I) != Save))
      return false;
  }
  const auto Restore = branch::a64BranchTarget(word(Jump), Jump);
  if (!Restore || *Restore < Start + 96 || *Restore > Loads ||
      !branch::A64BranchLink.matches(word(*Restore - 4)))
    return false;
  // With kernel pointer authentication, each key transfer is guarded
  // by a patchable branch to its corresponding local skip label.
  const bool PAuth = *Restore != Loads;
  if (PAuth) {
    const auto skipsTo = [&](uint64_t At, uint64_t Target) {
      return branch::A64Branch.matches(word(At)) &&
             branch::a64BranchTarget(word(At), At) == Target;
    };
    if (!skipsTo(Start + 92, *Restore - 4) || !skipsTo(*Restore, Loads))
      return false;
  } else if (*Restore != Start + 96)
    return false;
  if (!Symbols)
    return Size == Span;
  if (PAuth) {
    if (Size != *Restore - 4 ||
        localLabelEnd(*Symbols, Exit + Size, "__kvm_nvhe___skip_pauth_save") !=
            Exit + *Restore ||
        localLabelEnd(*Symbols, Exit + *Restore,
                      "__kvm_nvhe___host_enter_restore_full") != Exit + Loads)
      return false;
  } else if (Size != *Restore)
    return false;
  return localLabelEnd(*Symbols, Exit + Loads,
                       PAuth ? "__kvm_nvhe___skip_pauth_restore"
                             : "__kvm_nvhe___host_enter_restore_full") ==
             Exit + Loads + 16 &&
         localLabelEnd(*Symbols, Exit + Loads + 16,
                       "__kvm_nvhe___host_enter_for_panic") == Enter - 12 &&
         localLabelEnd(*Symbols, Enter - 12,
                       "__kvm_nvhe___host_enter_without_restoring") == Enter;
}

// Address materialization and syndrome reads in host.S write one register
// without base writeback. Before the frame is captured X0-X3 are arguments;
// afterwards no operation may change X29 or the bank restored through it.
static bool panicAssignment(uint32_t Word, bool Frame) {
  if (Word == aarch64::kNop)
    return true;
  const unsigned Dest = Word & 31;
  if (Frame ? Dest > 7 : (Dest != 6 && Dest != 30))
    return false;
  return aarch64::decodePCRelativeAddress(Word, 0).has_value() ||
         (Word & 0xff000000) == 0x58000000 || // LDR literal
         (Word & 0xffc00000) == 0xf9400000 || // LDR X, [X, #imm]
         (Word & 0xffc00000) == 0x91000000 || // ADD immediate
         (Word & 0xffe0fc00) == 0x8b000000 || // ADD register
         (Word & 0xffe0ffe0) == 0xaa0003e0 || // MOV register
         (Word & 0xff800000) == 0xd2800000 || // MOVZ
         (Word & 0xff800000) == 0xf2800000 || // MOVK
         (Word & 0xfff00000) == 0xd5300000;   // MRS
}

// __hyp_do_panic has its own four-argument entry but exits through two
// labels inside the already proved host restore. Its X0-X7 assignments
// are live across ERET, including on the path with no host context.
uint64_t hostPanicSize(const BinaryImage &Image,
                       const AArch64LinuxKernelMetadata &Metadata, va_t Enter,
                       va_t Entry, uint64_t Limit) {
  if (Enter < 60 || (Entry - Enter != 8 && Entry - Enter != 12) || Limit < 12 ||
      Limit > InvalidVA - Entry)
    return 0;
  // The host code lies within the aligned region before the host vectors.
  Limit = std::min<uint64_t>(Limit, HypVectorTables::Bytes);
  const auto *Code = fileBytes(Image, Entry, Limit, true);
  if (!Code)
    return 0;
  const auto word = [&](unsigned I) { return readLE<uint32_t>(Code + I); };
  const unsigned Start = word(0) == aarch64::kBTI_C ? 4 : 0;
  if (word(Start) != 0xd28078be || word(Start + 4) != 0xd51c401e)
    return 0; // SPSR_EL2 = DAIF | EL1h
  bool Frame = false, Syndrome = false, PerCPU = false;
  for (unsigned At = Start + 8; At + 8 <= Limit; At += 4) {
    const uint32_t W = word(At);
    if (!Frame && W == 0xd51c403e && word(At + 4) == 0xaa0003fd) {
      Frame = true; // MSR ELR_EL2,LR; MOV X29,X0
      At += 4;
      continue;
    }
    if (Frame && (W == 0xd53c5200 || W == 0xd53c5203))
      Syndrome = true; // ESR_EL2 in X0 or X3
    if (Frame && (W == 0xd53cd045 || W == 0xd53cd047))
      PerCPU = true; // TPIDR_EL2 in X5 or X7
    if (panicAssignment(W, Frame))
      continue;
    // Only the final CBZ X29; B pair can transfer control. Their targets
    // are ERET itself and the X8-X30 tail of the same X29-based restore.
    if (!Frame || !Syndrome || !PerCPU || At < 8 ||
        !((word(At - 8) == 0xd53c6004 && word(At - 4) == 0xd53c6085) ||
          (word(At - 8) == 0xd53c6006 && word(At - 4) == 0xd53c6087)) ||
        (W & 0xff00001f) != 0xb400001d ||
        relativeAddress(Entry + At, *branchDisplacement(W)) != Enter - 12 ||
        !branch::A64Branch.matches(word(At + 4)) ||
        branch::a64BranchTarget(word(At + 4), Entry + At + 4) != Enter - 60 ||
        hasForeignSite(Metadata, Entry, Entry + At + 8))
      return 0;
    // The kernel offset callback rewrites a four-word MOVZ/MOVK chain
    // in X6. It must not be able to change the restore selector or tail.
    auto Patches = physicalPatches(Image, &Metadata, Entry, Entry + At + 8);
    if (!Patches)
      return 0;
    for (const auto &P : *Patches) {
      if (!P.Size)
        continue;
      const auto I = P.Site - Entry;
      if (!P.Callback || P.Size != 16 || I + 16 > At || word(I) != 0xd2800006 ||
          word(I + 4) != 0xf2a00006 || word(I + 8) != 0xf2c00006 ||
          word(I + 12) != 0xf2e00006)
        return 0;
    }
    return At + 8;
  }
  return 0;
}

// entry.S puts several global continuation labels inside __guest_enter.
// Prove the transition from the guest restore to EL2 panic handling, and
// from there to __guest_exit. Neither proximity nor the label names alone
// are sufficient: the same per-CPU context and panic target must be used.
std::optional<va_t> guestFramePanic(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    va_t Enter, va_t Restore, va_t Panic,
                                    va_t Exit, va_t End) {
  const va_t First = Restore == InvalidVA ? Panic : Restore;
  if (Enter >= First || First - Enter < 36 ||
      (Restore != InvalidVA && (Restore >= Panic || Panic - Restore != 24)) ||
      Panic >= Exit || Exit - Panic != 80 || Exit >= End || End - Exit < 20 ||
      (Enter | First | Exit | End) % 4 ||
      Metadata.isReplacementStorage(Enter) ||
      kernelTextSize(Metadata, Enter, End - Enter) != End - Enter)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Enter, End - Enter, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](va_t At) {
    return readLE<uint32_t>(Code + (At - Enter));
  };
  const auto context = [&](va_t At, unsigned Temp,
                           unsigned Dest) -> std::optional<va_t> {
    const uint32_t Page = word(At), Add = word(At + 4);
    if ((Page & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | Temp) ||
        (Add & ~branch::A64AddImm12.mask()) !=
            (0x91000000 | Temp << 5 | Dest) ||
        word(At + 8) != (0xd53cd040 | Temp) || // mrs tmp, tpidr_el2
        word(At + 12) != (0x8b000000 | Temp << 16 | Dest << 5 | Dest))
      return std::nullopt;
    return *aarch64::decodePCRelativeAddress(Page, At) +
           branch::A64AddImm12.extract(Add);
  };
  const va_t Save = Enter + (word(Enter) == aarch64::kBTI_C ? 4 : 0);
  const auto Host = context(Save, 2, 1);
  if (!Host || word(Save + 16) != 0xf9004832 || // str x18, [x1, #144]
      word(First - 16) != 0xa94efbbd ||         // ldp x29, x30, [x29, #232]
      word(First - 12) != 0xd69f03e0 ||         // eret; dsb nsh; isb
      word(First - 8) != 0xd503379f || word(First - 4) != 0xd5033fdf)
    return std::nullopt;
  if (Restore != InvalidVA &&
      (context(Restore, 1, 0) != Host ||
       (word(Restore + 16) & 0xffc003ff) != 0xf9400000 ||
       word(Restore + 20) != 0xd51c4020)) // msr elr_el2, x0
    return std::nullopt;
  if (context(Panic, 0, 1) != Host || context(Panic + 28, 1, 0) != Host ||
      (word(Panic + 16) & 0xffc003ff) != 0xf9400020 ||
      word(Panic + 20) != 0xb5000040 || // cbnz x0, .+8
      !branch::A64Branch.matches(word(Panic + 24)) ||
      word(Panic + 52) != 0xf9007801) // str x1, [x0, #240]
    return std::nullopt;
  // Both the no-vCPU branch and the replacement host LR name hyp_panic.
  // LLD can relax its ADRP/ADD pair into NOP/ADR.
  const auto Target = branch::a64BranchTarget(word(Panic + 24), Panic + 24);
  const uint32_t Page = word(Panic + 44), Add = word(Panic + 48);
  const auto LR = Page == aarch64::kNop && (Add & aarch64::kADRP_FixedBits) ==
                                               (aarch64::kADR_Op | 1)
                      ? aarch64::decodePCRelativeAddress(Add, Panic + 48)
                      : linux_arm64::bootDataAddress(Page, Add, Panic + 44, 1);
  if (Target && Target == LR && (*Target < Enter || *Target >= End) &&
      fileBytes(Image, *Target, 4, true) &&
      (word(Exit) & ~branch::A64AddImm12.mask()) == 0x91000021 &&
      word(Exit + 4) == aarch64::kNop && word(Exit + 8) == 0xa9010c22 &&
      word(Exit + 12) == 0xa8c10fe2 && word(Exit + 16) == 0xa9000c22)
    return Target;
  return std::nullopt;
}

// Older Images omit the nVHE names. The two copies of entry.S differ
// only in relocated addresses: require exact agreement for the whole
// frame, including register choices and all internal control transfers.
static bool sameGuestCode(const BinaryImage &Image, va_t Named, va_t Enter,
                          va_t Panic, va_t End) {
  const auto *VHE = fileBytes(Image, Named, End - Enter, true);
  const auto *NVHE = fileBytes(Image, Enter, End - Enter, true);
  if (!VHE || !NVHE)
    return false;
  for (va_t Offset = 0; Offset < End - Enter; Offset += 4) {
    const auto A = readLE<uint32_t>(VHE + Offset);
    const auto B = readLE<uint32_t>(NVHE + Offset);
    // guestFramePanic already proved the external branch and host LR.
    if (Offset == Panic - Enter + 24)
      continue;
    if ((A & aarch64::kADRP_Mask) == aarch64::kADRP_Op &&
        ((A ^ B) & aarch64::kADRP_FixedBits) == 0 &&
        Offset + 8 <= End - Enter) {
      const auto Add = readLE<uint32_t>(VHE + Offset + 4);
      const auto Other = readLE<uint32_t>(NVHE + Offset + 4);
      if ((Add & 0xffc003e0) == (0x91000000 | (A & 31) << 5) &&
          !((Add ^ Other) & ~branch::A64AddImm12.mask())) {
        Offset += 4;
        continue;
      }
    }
    if (A != B)
      return false;
  }
  return true;
}

void publishUnnamedGuest(BinaryImage &Image,
                         AArch64LinuxKernelMetadata &Metadata,
                         const KernelSymbols &Symbols, const FlatGuest &Named,
                         const HypVectorTables &Vectors,
                         const PatchRanges &PatchWords, va_t Begin, va_t Limit,
                         KernelExtentProofs &Proofs) {
  if (!Named.Complete || Named.Restore)
    return;
  const va_t Owner = Named.Owner->Entry;
  const auto &Storage = Metadata.ReplacementRanges;
  for (const auto &Row : Metadata.exceptionSitesIn(Begin, Limit)) {
    if (Row.Format != AArch64LinuxExceptionSite::KVM ||
        Row.Fixup - Row.PC != 12 || Row.PC - Begin < Named.Site - Owner ||
        Limit - Row.PC < Named.End - Named.Site)
      continue;
    const va_t Enter = Row.PC - (Named.Site - Owner);
    const va_t End = Row.PC + (Named.End - Named.Site);
    const auto Next = llvm::lower_bound(Storage, std::pair{End, va_t{0}});
    if (Next == Storage.end() || Next == Storage.begin() ||
        Next->first != End || std::prev(Next)->second != Enter)
      continue;
    const va_t Exit = Enter + (Named.Exit->Entry - Owner);
    const va_t Panic = Enter + (Named.Panic->Entry - Owner);
    const auto Target =
        guestFramePanic(Image, Metadata, Enter, InvalidVA, Panic, Exit, End);
    if (!Target || !sameGuestCode(Image, Owner, Enter, Panic, End))
      continue;
    auto Window = guestExitWindow(Image, Metadata, Exit, Row.PC, End);
    if (!Window || Window->End != End)
      continue;
    Window->Owner = Enter;
    Window->Panic = Panic;
    Metadata.GuestExitWindows.push_back(*Window);
    Image.Symbols.push_back(Symbol::makeFunc(Enter, End - Enter));
    Image.Symbols.push_back(Symbol::makeFunc(Panic, Exit - Panic));
    Image.Symbols.push_back(Symbol::makeFunc(Exit, End - Exit));
    using ABI = AArch64LinuxRoutineABI;
    Metadata.RoutineABIs.emplace(Enter, ABI::KVMGuestEntry);
    Metadata.RoutineABIs.emplace(Panic, ABI::MachineContinuation);
    Metadata.RoutineABIs.emplace(Exit, ABI::MachineContinuation);
    if (*Target >= Begin && *Target < Limit)
      linux_arm64::publishUnnamedPanic(Image, Metadata, *Target, Limit);
    Vectors.publishUnnamed(Image, Metadata, PatchWords, End, Limit, Panic);
    publishDebugExchanges(Image, Metadata, Symbols, Begin, Limit, Enter,
                          Proofs);
  }
}

// The split host HVC stub precedes the 2 KiB host vector. Its optional
// BTI cannot prove either boundary. Match the EL1 synchronous vector's
// B.EQ to the stub, and all three ways of reaching the same host exit.
std::optional<va_t> splitHostHVCEnd(const BinaryImage &Image,
                                    const AArch64LinuxKernelMetadata &Metadata,
                                    const PatchRanges &PatchWords, va_t Begin,
                                    va_t Vector, va_t LinkText) {
  constexpr unsigned Slot = 8 * 128;
  if (Vector % 4 || Vector - Begin >= 2048 || Vector - Begin < 24 ||
      (LinkText + (Vector - Image.Base)) % 2048 ||
      Vector > InvalidVA - Slot - 24)
    return std::nullopt;
  const auto *Code = fileBytes(Image, Begin, Vector - Begin + Slot + 24, true);
  if (!Code)
    return std::nullopt;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Begin));
  };
  const va_t Pair = Vector + Slot + 16;
  const va_t Load = Begin + (word(Begin) == aarch64::kBTI_C ? 4 : 0);
  const auto Test = word(Pair);
  if (!isHostSyncSlot(Code + (Vector - Begin) + Slot) ||
      (Test & 0xff00001f) != 0x54000000 ||
      branch::a64ConditionalBranchDisplacement(Test) !=
          -int64_t(Pair - Begin) ||
      !branch::A64Branch.matches(word(Pair + 4)) ||
      word(Load) != 0xa94007e0 || // ldp x0, x1, [sp]
      word(Load + 4) != aarch64::kNop ||
      (word(Load + 8) & 0xffc003ff) != 0xf100001f ||  // cmp x0, #imm
      (word(Load + 12) & 0xff00001f) != 0x54000002 || // b.hs
      word(Load + 16) != 0x910043ff)                  // add sp, sp, #16
    return std::nullopt;
  const auto Exit = branch::a64BranchTarget(word(Pair + 4), Pair + 4);
  const auto Delta = branch::a64ConditionalBranchDisplacement(word(Load + 12));
  if (!Exit || *Exit >= Begin || !Delta ||
      relativeAddress(Load + 12, *Delta) != Exit)
    return std::nullopt;
  const auto &Alts = Metadata.Alternatives;
  const auto Alt = llvm::lower_bound(
      Alts, Load + 4, [](const auto &A, va_t PC) { return A.Site < PC; });
  if (Alt == Alts.end() || Alt->Site != Load + 4 || Alt->DirectTarget != *Exit)
    return std::nullopt;
  const auto &Jumps = Metadata.JumpLabels;
  const auto Jump = llvm::lower_bound(
      Jumps, Begin, [](const auto &J, va_t PC) { return J.Site < PC; });
  if (Jump != Jumps.end() && Jump->Site < Vector)
    return std::nullopt;
  va_t End = Vector;
  while (End > Load + 20 && word(End - 4) == aarch64::kNop)
    End -= 4;
  if (End <= Load + 20 || word(End - 4) != 0xd61f00a0 || // br x5
      hasPatch(PatchWords, Begin, Load + 4) ||
      hasPatch(PatchWords, Load + 8, Vector) ||
      hasPatch(PatchWords, Vector + Slot, Pair + 8))
    return std::nullopt;
  for (va_t PC = Load + 20; PC < End - 4; PC += 4)
    if (hasControlTransfer(word(PC)))
      return std::nullopt;
  return End;
}

// This is the exception stack, not a pair of C arguments. In the
// non-protected arm, ADR_L selects the idmap stub and hyp_pa adds the
// runtime translation offset. Verify both address constructions before
// asking the physical writer to preserve SP, x0-x4, the patch and BR x5.
bool hostHVCDispatch(const BinaryImage &Image,
                     const AArch64LinuxKernelMetadata &Metadata, va_t Begin,
                     va_t End, va_t LinkText) {
  if (End - Begin < 40)
    return false;
  const auto *Code = fileBytes(Image, Begin, End - Begin, true);
  if (!Code)
    return false;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Code + (PC - Begin));
  };
  const uint32_t ADRP = word(End - 16), Load = word(End - 12);
  const auto Base = aarch64::decodePCRelativeAddress(ADRP, End - 16);
  if ((ADRP & aarch64::kADRP_FixedBits) != (aarch64::kADRP_Op | 6) ||
      (Load & 0xffc003ff) != 0xf94000c6 || !Base ||
      word(End - 8) != 0x8b0600a5) // add x5,x5,x6
    return false;
  const auto Offset = relativeAddress(*Base, ((Load >> 10) & 4095) * 8);
  if (!Offset)
    return false;
  if (Metadata.HypPhysvirtOffset) {
    if (*Offset != *Metadata.HypPhysvirtOffset)
      return false;
  } else {
    const auto [First, Last] = Metadata.UnnamedHypROData;
    if (!Metadata.Android13HostSetup || *Offset < First || *Offset >= Last ||
        Last - *Offset < 8 || !fileBytes(Image, *Offset, 8))
      return false;
  }
  const va_t Address = Begin + (word(Begin) == aarch64::kBTI_C ? 24 : 20);
  const uint32_t First = word(Address);
  if (End - Address == 20 && (First & 0xff00001f) == 0x58000005) {
    // Older stubs load the linked kernel VA from a literal pool.
    const auto Literal = aarch64::decodeLiteralLoad(First, Address);
    const auto *Slot =
        Literal ? fileBytes(Image, Literal->Address, 8) : nullptr;
    if (!Slot)
      return false;
    const va_t Target = readLE<uint64_t>(Slot);
    return Target >= LinkText && Target - LinkText < Begin - Image.Base &&
           Target % 4 == 0 &&
           fileBytes(Image, Image.Base + (Target - LinkText), 4, true);
  }
  if (End - Address != 24)
    return false;
  // The static linker can relax ADRP + ADD into NOP + ADR.
  const uint32_t Second = word(Address + 4);
  const bool Relaxed =
      First == aarch64::kNop &&
      (Second & aarch64::kADRP_FixedBits) == (aarch64::kADR_Op | 5);
  const auto Target =
      Relaxed ? aarch64::decodePCRelativeAddress(Second, Address + 4)
              : linux_arm64::bootDataAddress(First, Second, Address, 5);
  return Target && *Target % 4 == 0 && fileBytes(Image, *Target, 4, true);
}

// Some nVHE links have no kallsyms for psci-relay.c. Require the whole
// call triangle: the relay passes its saved context to the 0.2 handler
// and CPU_ON, and the handler calls that same CPU_ON with the PSCI64 ID.
// An optional firmware cleanup is shared by both reset paths. Only bind
// ABIs, never infer a name or a function extent from a frame or a RET.
void readUnnamedPSCIRelay(const BinaryImage &Image,
                          AArch64LinuxKernelMetadata &Metadata,
                          const PatchRanges &PatchWords, va_t Begin, va_t End) {
  if (Begin >= End || Begin % 4 || End % 4 ||
      Image.hasBytePatchIn(Begin, End - Begin))
    return;
  const auto *Bytes = fileBytes(Image, Begin, End - Begin, true);
  if (!Bytes)
    return;
  const auto word = [&](va_t PC) {
    return readLE<uint32_t>(Bytes + (PC - Begin));
  };
  const auto fixed = [&](va_t First, va_t Last) {
    return !hasPatch(PatchWords, First, Last) &&
           !hasPatch(Metadata.ReplacementRanges, First, Last);
  };
  struct Frame {
    va_t Entry = 0;
    va_t Calls[3]{};
    unsigned Count = 0;
    unsigned SMCs = 0;
    bool LoadedID = false;
    bool SavedSecond = false;
    bool CPUArgument = false;
  } F, Relay, Handler, CPU;
  constexpr uint32_t PassContext = 0xaa1303e1; // mov x1,x19
  for (va_t PC = Begin; PC < End; PC += 4) {
    const uint32_t W = word(PC);
    if (W == 0xd503233f || W == aarch64::kBTI_C) {
      F = {};
      // PACIASP; STP x29,x30,[sp,#-frame]!
      if (W == 0xd503233f && End - PC >= 8 &&
          (word(PC + 4) & 0xffe07fff) == 0xa9a07bfd && fixed(PC, PC + 8))
        F.Entry = PC;
      continue;
    }
    if (!F.Entry)
      continue;
    if ((W & 0xffe0001f) == 0xd4000002 || // HVC
        ((W & 0xffe0001f) == 0xd4000003 &&
         (W != 0xd4000003 || !fixed(PC, PC + 4)))) {
      F = {};
      continue;
    }
    if (branch::A64BranchLink.matches(W)) {
      if (F.Count == std::size(F.Calls) || !fixed(PC - 4, PC + 4)) {
        F = {};
        continue;
      }
      F.Calls[F.Count++] = PC;
      continue;
    }
    if (W == 0xd4000003) { // smc #0
      ++F.SMCs;
      // The CPU search returns early on invalid MPIDRs. The successful
      // path calls the per-CPU offset helper twice after that epilogue.
      if (F.SMCs == 1 && F.CPUArgument && F.Count == 3) {
        const auto Index = word(F.Calls[0] - 4);
        if ((Index & 0xffe0ffff) == 0x2a0003e0 && // mov w0,wN
            ((Index >> 16) & 31) != 31 && word(F.Calls[1] - 4) == Index &&
            word(F.Calls[2] - 4) == Index) {
          if (CPU.Entry)
            return;
          CPU = F;
        }
      }
    } else if (W == 0xf9400000 && word(PC - 4) == 0xaa0003f3 && !F.Count &&
               fixed(PC - 4, PC + 4))
      F.LoadedID = true; // mov x19,x0; ldr x0,[x0]
    else if (W == 0xaa0103f3 && !F.Count && fixed(PC, PC + 4))
      F.SavedSecond = true; // mov x19,x1
    else if (W == 0xf9400433 && fixed(PC, PC + 4))
      F.CPUArgument = true; // ldr x19,[x1,#8]
    else if (W == 0xa9007e60 && End - PC >= 8 && word(PC + 4) == 0xa9017e7f &&
             F.LoadedID && F.SMCs == 4 && F.Count >= 2 && fixed(PC, PC + 8)) {
      // Return X0 and clear the other three result slots in host_ctxt.
      if (Relay.Entry)
        return;
      Relay = F;
    } else if (W == 0x93407c00 && F.Count && F.Count <= 2 && F.SMCs == 3 &&
               F.Calls[F.Count - 1] == PC - 4 && PC - F.Entry >= 16 &&
               word(PC - 8) == 0x72b88000) {
      // mov w0,#3; [mov x1,x19]; movk w0,#0xc400,lsl #16; bl; sxtw x0,w0
      const bool Restores = word(PC - 12) == PassContext;
      const auto ID = PC - (Restores ? 16 : 12);
      if (Restores != F.SavedSecond || (F.Count == 2 && !Restores) ||
          word(ID) != 0x52800060 || !fixed(ID, PC + 4))
        continue;
      if (Handler.Entry)
        return;
      Handler = F;
    }
  }
  if (!Relay.Entry || !Handler.Entry || !CPU.Entry ||
      Handler.Count + 1 != Relay.Count)
    return;
  const auto target = [&](va_t PC) {
    return branch::a64BranchTarget(word(PC), PC).value_or(InvalidVA);
  };
  const auto Last = Relay.Calls[Relay.Count - 1];
  if (word(Relay.Calls[0] - 4) != PassContext ||
      word(Last - 4) != PassContext ||
      target(Relay.Calls[0]) != Handler.Entry || target(Last) != CPU.Entry ||
      target(Handler.Calls[Handler.Count - 1]) != CPU.Entry)
    return;
  const auto Map = target(CPU.Calls[0]), Offset = target(CPU.Calls[1]);
  const auto Cleanup =
      Handler.Count == 2 ? target(Handler.Calls[0]) : InvalidVA;
  if (Offset != target(CPU.Calls[2]) ||
      (Handler.Count == 2 &&
       (Cleanup == InvalidVA || Cleanup != target(Relay.Calls[1]))))
    return;
  using ABI = AArch64LinuxRoutineABI;
  llvm::SmallVector<std::pair<va_t, ABI>, 6> Roles{
      {Relay.Entry, ABI::KVMPSCIRelay},
      {Handler.Entry, ABI::KVMPSCIHandler},
      {CPU.Entry, ABI::KVMPSCICPUOn},
      {Map, ABI::LogicalCPUMap},
      {Offset, ABI::LogicalCPUMap}};
  if (Cleanup != InvalidVA)
    Roles.emplace_back(Cleanup, ABI::VoidFunction);
  llvm::SmallDenseSet<va_t, 8> Entries;
  for (const auto &Role : Roles) {
    const auto Entry = Role.first;
    if (Entry < Begin || Entry >= End || !Entries.insert(Entry).second ||
        Metadata.RoutineABIs.contains(Entry) || !fixed(Entry, Entry + 4))
      return;
  }
  // The two CPU helpers guard the same index before loading a table
  // entry through [Xn,W0,UXTW #3]. A repeated BL alone is insufficient.
  const auto cpuBound = [&](va_t Entry) -> uint32_t {
    const bool Leaf = word(Entry) == aarch64::kBTI_C;
    if (End - Entry < 20 ||
        (!Leaf && (word(Entry) != 0xd503233f || word(Entry + 4) != 0xa9bf7bfd ||
                   word(Entry + 8) != 0x910003fd)))
      return 0;
    const va_t Test = Entry + (Leaf ? 4 : 12);
    const auto Compare = word(Test), Branch = word(Test + 4);
    if ((Compare & 0xffc003ff) != 0x7100001f ||
        (Branch & 0xff00001f) != 0x54000002) // cmp w0, #N; b.hs
      return 0;
    const auto Delta = branch::a64ConditionalBranchDisplacement(Branch);
    if (!Delta || *Delta <= 0 || uint64_t(*Delta) >= End - Test - 4)
      return 0;
    for (va_t PC = Test + 8; PC < Test + 4 + *Delta; PC += 4) {
      if ((word(PC) & 0xfffffc00) == 0xf8605800 && fixed(Entry, PC + 4))
        return (Compare >> 10) & 0xfff;
      if (hasControlTransfer(word(PC)))
        break;
    }
    return 0;
  };
  const auto Count = cpuBound(Map);
  if (!Count || Count != cpuBound(Offset))
    return;
  // The optional cleanup builds memset(address, 0, size) entirely
  // from global state. Do not give an arbitrary shared call a void ABI.
  if (Cleanup != InvalidVA) {
    if (End - Cleanup < 56 || !fixed(Cleanup, Cleanup + 56))
      return;
    const auto op = [&](unsigned I) { return word(Cleanup + I * 4); };
    if (op(0) != 0xd503233f || op(1) != 0xa9be7bfd || op(2) != 0xa9014ff4 ||
        op(3) != 0x910003fd || (op(4) & 0x9f00001f) != 0x90000008 || // adrp x8
        (op(5) & 0x9f00001f) != 0x90000009 ||                        // adrp x9
        (op(6) & 0x9f00001f) != 0x90000014 ||                        // adrp x20
        op(7) != 0x2a1f03e1 ||                          // mov w1,wzr
        (op(8) & 0xffc003ff) != 0xf9400108 ||           // ldr x8,[x8,#...]
        (op(9) & 0xffc003ff) != 0xf9400129 ||           // ldr x9,[x9,#...]
        (op(10) & 0xffc003ff) != 0xf9400282 ||          // ldr x2,[x20,#...]
        op(11) != 0xcb090113 || op(12) != 0xaa1303e0 || // sub x19; mov x0,x19
        !branch::A64BranchLink.matches(op(13)))
      return;
  }
  Metadata.RoutineABIs.insert(Roles.begin(), Roles.end());
}

// Some builds omit the entire nVHE object from kallsyms. Its host vectors
// are 2 KiB aligned, and the synchronous EL1 slot (slot 8) pushes exactly
// the x0/x1 pair consumed by the host save. Require this independent edge,
// the paired restore and the SB alternative before exposing either entry.
bool publishUnnamedHost(BinaryImage &Image,
                        AArch64LinuxKernelMetadata &Metadata, va_t Park,
                        va_t Linked, uint64_t Size,
                        const PatchRanges &PatchWords) {
  constexpr unsigned VectorSize = 2048, Slot = VectorSize + 8 * 128;
  const unsigned Padding = VectorSize - Linked % VectorSize;
  if (Linked % 4 || Size < Padding + Slot + 24 || Size > InvalidVA - Park)
    return false;
  const va_t Exit = Park + Padding;
  const auto *Gap = fileBytes(Image, Park, Padding + Slot + 24, true);
  if (!Gap || !llvm::all_of(llvm::ArrayRef(Gap + 4, Padding - 4),
                            [](uint8_t B) { return B == 0; }))
    return false;
  const auto word = [&](uint64_t At) {
    return readLE<uint32_t>(Gap + Padding + At);
  };
  if (word(0) != aarch64::kBTI_C || !isHostSyncSlot(Gap + Padding + Slot))
    return false;
  const uint32_t Test = word(Slot + 16);
  va_t Split = InvalidVA;
  // B.NE __host_exit; LDP ... in the inline HVC path, or B.EQ __host_hvc;
  // B __host_exit with the HVC stub split out.
  if ((Test & 0xff00001f) == 0x54000001) {
    if (branch::a64ConditionalBranchDisplacement(Test) != -int64_t(Slot + 16) ||
        word(Slot + 20) != 0xa94007e0)
      return false;
  } else {
    if ((Test & 0xff00001f) != 0x54000000 ||
        !branch::A64Branch.matches(word(Slot + 20)) ||
        branch::a64BranchTarget(word(Slot + 20), Slot + 20) != 0)
      return false;
    const auto Delta = branch::a64ConditionalBranchDisplacement(Test);
    if (!Delta || *Delta >= 0 || *Delta < -int64_t(Slot + 16))
      return false;
    const auto HVC = Slot + 16 + *Delta;
    if (word(HVC) != aarch64::kBTI_C || word(HVC + 4) != 0xa94007e0)
      return false;
    Split = Exit + HVC;
  }
  constexpr unsigned ExitSize = 44 * 4, EnterSize = 3 * 4;
  const va_t Enter = Exit + ExitSize;
  if (!hasHostRestore(Image, Metadata, PatchWords, nullptr, Exit, ExitSize,
                      Enter, EnterSize))
    return false;
  const auto Patches =
      physicalPatches(Image, &Metadata, Park, Enter + EnterSize);
  if (!Patches || Patches->size() != 1)
    return false;
  const auto &SB = Patches->front();
  if (SB.Callback || SB.Size != 8 || SB.Site != Enter - 8)
    return false;
  const auto *Barrier = fileBytes(Image, SB.Replacement, 8);
  if (!Barrier || readLE<uint32_t>(Barrier) != 0xd50330ff ||
      readLE<uint32_t>(Barrier + 4) != aarch64::kNop)
    return false;
  Image.Symbols.push_back(Symbol::makeFunc(Exit, ExitSize));
  Image.Symbols.push_back(Symbol::makeFunc(Enter, EnterSize));
  Metadata.RoutineABIs.emplace(Exit, AArch64LinuxRoutineABI::KVMHostExit);
  Metadata.RoutineABIs.emplace(Enter, AArch64LinuxRoutineABI::KVMHostEnter);
  const auto Panic = Enter + EnterSize;
  if (const auto Size = hostPanicSize(Image, Metadata, Enter, Panic,
                                      Exit + VectorSize - Panic)) {
    Image.Symbols.push_back(Symbol::makeFunc(Panic, Size));
    Metadata.RoutineABIs.emplace(Panic, AArch64LinuxRoutineABI::KVMHostPanic);
  }
  linux_arm64::publishUnnamedHostVector(Image, Metadata, PatchWords,
                                        Exit + VectorSize, Park + Size);
  if (Split != InvalidVA && Split >= Enter + EnterSize &&
      Split < Exit + VectorSize) {
    const va_t LinkText = Linked - (Park - Image.Base);
    if (const auto End = splitHostHVCEnd(Image, Metadata, PatchWords, Split,
                                         Exit + VectorSize, LinkText);
        End && hostHVCDispatch(Image, Metadata, Split, *End, LinkText)) {
      Image.Symbols.push_back(Symbol::makeFunc(Split, *End - Split));
      Metadata.RoutineABIs.emplace(Split,
                                   AArch64LinuxRoutineABI::MachineContinuation);
    }
  }
  return true;
}

} // namespace neverd::linux_arm64
