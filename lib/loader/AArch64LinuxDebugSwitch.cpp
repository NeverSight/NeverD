//===- AArch64LinuxDebugSwitch.cpp - Anonymous nVHE debug exchanges -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "AArch64LinuxGuest.h"
#include "AArch64LinuxVectors.h"

#include "neverd/loader/Limits.h"
#include "neverd/support/AArch64Literal.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallBitVector.h"

#include <array>
#include <cstdint>
#include <optional>

namespace neverd::linux_arm64 {
namespace {

// Old flat Images lose the nVHE symbol namespace. The debug-state
// exchanges are built twice from hyp/include/hyp/debug-sr.h. Match the
// named VHE pair, including both save/restore edges, rather than labeling
// every BL near __guest_enter or every use of kvm_update_va_mask.
struct DebugFields {
  unsigned Flags = 0, Pointer = 0, Context = 0, State = 0;
  bool operator==(const DebugFields &) const = default;
};

struct DebugExchange {
  va_t Entry = 0, End = 0;
  va_t PerCPU = InvalidVA;
  std::array<va_t, 2> Calls{};
  DebugFields Fields{};
};

// Compare the two exchanges by their effects. VHE has a shadow stack and
// a patched thread pointer. The compiler can reschedule the independent
// ADDs and exchange the two saved temporaries, but cannot change which
// values reach the calls. In particular, an incoming X1 is not a vCPU.
std::optional<DebugExchange>
debugExchange(const BinaryImage &Image, va_t Entry, va_t End, va_t Mask,
              bool ToHost, const AArch64LinuxPhysicalPatch *TP) {
  const auto *Bytes = fileBytes(Image, Entry, End - Entry, true);
  if (!Bytes)
    return std::nullopt;
  DebugExchange Body{Entry, End};
  va_t PC = Entry;
  auto next = [&]() -> uint32_t {
    if (PC == End)
      return 0; // no accepted instruction encodes as zero
    const auto W = readLE<uint32_t>(Bytes + (PC - Entry));
    PC += 4;
    return W;
  };
  if (next() != 0xd503233f || (TP && next() != 0xf800865e)) // PACIASP; push SCS
    return std::nullopt;
  // The register sets are part of the proof. In particular, accepting
  // another ADD destination without its spill would leak a clobber.
  if (ToHost) {
    if (next() != 0xa9bd7bfd || next() != 0xf9000bf5) // FP, LR; X21
      return std::nullopt;
    const auto A = next(), B = next(); // X20, X19 and MOV FP, SP
    if (!((A == 0xa9024ff4 && B == 0x910003fd) ||
          (A == 0x910003fd && B == 0xa9024ff4)))
      return std::nullopt;
  } else if (next() != 0xa9be7bfd || next() != 0xa9014ff4 ||
             next() != 0x910003fd)
    return std::nullopt;
  const auto Flags = next();
  const auto Guard = PC;
  const auto Test = next();
  if ((Flags & 0xffc003ff) != 0x39400008 || // LDRB W8, [X0, #flags]
      (Test & 0xfff8001f) != 0x36000008 ||  // TBZ W8, #0, restore
      (ToHost && next() != 0xaa0003f3))     // MOV X19, X0
    return std::nullopt;
  Body.Fields.Flags = branch::A64AddImm12.extract(Flags);
  const auto Page = PC;
  const auto High = next();
  if ((High & (aarch64::kADRP_Mask | 31)) != (aarch64::kADRP_Op | 9))
    return std::nullopt;
  // kvm_update_va_mask acts on *debug_ptr in X19 (to guest) or
  // X0 (to host). The other three operands are the vCPU context,
  // the host debug state, and the per-CPU host context.
  const unsigned Ptr = ToHost ? 0 : 19;
  const unsigned Base = ToHost ? 19 : 0;
  bool Thread = false, Pointer = false, Context = false;
  unsigned PerCPU = 31, State = 31;
  for (unsigned J = 0; J != 6; ++J) {
    const auto At = PC;
    const auto W = next();
    const auto Dst = W & 31;
    const auto Imm = branch::A64AddImm12.extract(W);
    if (TP && At == TP->Site) {
      if (Thread || W != 0xd538d088 ||
          readLE<uint32_t>(Image.readVA(TP->Replacement, 4)) != 0xd53cd048)
        return std::nullopt;
      Thread = true;
    } else if (!TP && !Thread && W == 0xd53cd048) {
      Thread = true;
    } else if (Body.PerCPU == InvalidVA && (W & 0xffc003ff) == 0x91000129) {
      auto VA = bootDataAddress(High, W, Page - Image.Base, 9);
      if (!VA)
        return std::nullopt;
      Body.PerCPU = *VA;
    } else if (!Pointer && (W & 0xffc003ff) == (0xf9400000 | Ptr)) {
      Pointer = true;
      Body.Fields.Pointer = Imm * 8;
    } else if (PerCPU == 31 && Thread && Body.PerCPU != InvalidVA &&
               (W & ~31u) == 0x8b090100) {
      PerCPU = Dst; // ADD Xd, X8, X9
    } else if ((W & 0xffc003e0) == (0x91000000 | Base << 5)) {
      if (!Context && Dst == (ToHost ? 1 : 20)) {
        Context = true;
        Body.Fields.Context = Imm;
      } else if (State == 31 && Pointer &&
                 (ToHost ? Dst == 20 || Dst == 21 : Dst == 0)) {
        State = Dst;
        Body.Fields.State = Imm;
      } else
        return std::nullopt;
    } else
      return std::nullopt;
  }
  if (!Context || !Pointer || State == 31 ||
      PerCPU != (ToHost ? (State == 20 ? 21 : 20) : 1) || PC != Mask)
    return std::nullopt;
  const unsigned Lane = Ptr << 5 | Ptr;
  const unsigned Rotate = Ptr << 16 | Lane;
  if (next() != (0x92400000 | Lane) || next() != (0x93c00400 | Rotate) ||
      next() != (0x91000000 | Lane) || next() != (0x91400000 | Lane) ||
      next() != (0x93c0fc00 | Rotate))
    return std::nullopt;
  for (unsigned I = 0; I < Body.Calls.size(); ++I) {
    const auto At = PC;
    const auto W = next();
    if (!branch::A64BranchLink.matches(W))
      return std::nullopt;
    const auto Dest = branch::a64BranchTarget(W, At);
    if (!Dest)
      return std::nullopt;
    Body.Calls[I] = *Dest;
    if (!I && (next() != (0xaa0003e0 | (ToHost ? State : 19) << 16) ||
               next() != (0xaa0003e1 | (ToHost ? PerCPU : 20) << 16)))
      return std::nullopt;
  }
  if (ToHost) {
    const auto Load = next();
    if ((Load & 0xffc003ff) != 0xf9400268 ||
        branch::A64AddImm12.extract(Load) * 8 != Body.Fields.Flags ||
        next() != 0x927ff908 || next() != (Load ^ (1u << 22)))
      return std::nullopt;
  }
  if (relativeAddress(Guard, *branchDisplacement(Test)) != PC)
    return std::nullopt;
  if (ToHost) {
    if (next() != 0xa9424ff4 || next() != 0xf9400bf5 || next() != 0xa8c37bfd)
      return std::nullopt;
  } else if (next() != 0xa9414ff4 || next() != 0xa8c27bfd)
    return std::nullopt;
  if ((TP && next() != 0xf85f8e5e) || next() != 0xd50323bf ||
      next() != 0xd65f03c0 || PC != End || Body.Calls[0] == Body.Calls[1])
    return std::nullopt;
  return Body;
}

// A signed frame can branch past an unreachable switch or skip the
// guest entirely. Require an actual forward path through each witness,
// allowing an initially taken Linux jump label to be a NOP. This is
// positive evidence for the call sites, never a bound on the function:
// the cold blocks and the guest loop can cross the return instruction.
struct DebugCaller {
  const AArch64LinuxKernelMetadata &Metadata;
  const uint8_t *Code;
  va_t Begin, Limit;

  uint32_t word(va_t PC) const { return readLE<uint32_t>(Code + (PC - Begin)); }

  bool fixed(va_t PC, unsigned Size) const {
    return !hasForeignSite(Metadata, PC, PC + Size) &&
           !hasPatch(Metadata.AlternativeSites, PC, PC + Size);
  }

  bool reaches(va_t From, va_t To) const {
    if (From > To)
      return false;
    llvm::SmallBitVector Targets((To - From) / 4 + 1);
    bool Fallthrough = true;
    for (va_t PC = From; PC < To; PC += 4) {
      if (!Fallthrough && !Targets[(PC - From) / 4])
        continue;
      const auto W = word(PC);
      Fallthrough = true;
      if (branch::A64BranchLink.matches(W))
        continue;
      const auto Delta = branchDisplacement(W);
      if (!Delta) {
        Fallthrough = !hasControlTransfer(W);
        continue;
      }
      if (*Delta > 0 && uint64_t(*Delta) <= To - PC)
        Targets.set((PC + *Delta - From) / 4);
      if (branch::A64Branch.matches(W)) {
        const auto J = llvm::lower_bound(
            Metadata.JumpLabels, PC,
            [](const auto &Label, va_t VA) { return Label.Site < VA; });
        Fallthrough = J != Metadata.JumpLabels.end() && J->Site == PC &&
                      J->InitiallyTaken;
      }
    }
    return Fallthrough || Targets[(To - From) / 4];
  }

  bool passesVCPU(va_t Frame, va_t Guest, va_t Enter, va_t Host,
                  va_t Ret) const {
    if (Guest - Frame < 12 || Enter - Guest < 8 || Host - Enter < 8 ||
        Ret - Host < 8 || word(Ret - 4) != 0xd50323bf)
      return false;
    const auto Move = word(Enter - 4);
    const unsigned Reg = (Move >> 16) & 31;
    if ((Move & 0xffe0ffff) != 0xaa0003e0 || Reg < 19 || Reg > 28 ||
        word(Host - 4) != Move || !fixed(Host - 4, 8) ||
        !fixed(Guest, Enter - Guest + 4))
      return false;
    // CNTHCTL setup can be scheduled across the first argument move.
    va_t Setup = Guest - 4;
    while (Setup > Frame && word(Setup) != Move) {
      const auto W = word(Setup);
      if (W != 0xd53ce108 && W != 0xd51ce108 && (W & 0x9f8003ff) != 0x92000108)
        return false;
      Setup -= 4;
    }
    if (Setup <= Frame || !fixed(Setup, Guest - Setup))
      return false;
    va_t Capture = 0;
    for (va_t PC = Frame + 4; PC < Host; PC += 4) {
      const auto W = word(PC);
      if ((W & 0xffe0ffff) == (0xaa0003e0 | Reg)) {
        if (W != (0xaa0003e0 | Reg) || Capture || PC >= Setup || !fixed(PC, 4))
          return false;
        Capture = PC;
      }
    }
    return Capture && reaches(Frame, Capture) && reaches(Capture, Setup) &&
           reaches(Guest, Enter - 4) && reaches(Enter, Host - 4) &&
           reaches(Host, Ret - 4);
  }

  // The switch helpers are void. The enclosing function stores the 64-bit
  // exit code, reloads the low word at the matched restore, and is called
  // by a handler that sign-extends W0. Do not give another caller this ABI
  // just because it also calls both debug helpers.
  bool returnsInt(va_t Frame, va_t Enter, va_t Host, va_t Ret) const {
    const auto Store = word(Enter + 4);
    const unsigned Slot = branch::A64AddImm12.extract(Store) * 8;
    if ((Store & 0xffc003ff) != 0xf90003e0 || !fixed(Enter + 4, 4))
      return false;
    const auto Sub = word(Frame + 4);
    if ((Sub & 0xffc003ff) != 0xd10003ff ||
        branch::A64AddImm12.extract(Sub) < Slot + 8 ||
        word(Ret - 8) != (Sub ^ (1u << 30)))
      return false;
    va_t PC = Ret - 12;
    while (PC > Host && (word(PC) & 0xffc003e0) == 0xa94003e0 &&
           (word(PC) & 31) >= 19 && ((word(PC) >> 10) & 31) >= 19)
      PC -= 4;
    if (PC <= Host || (word(PC) & 0xffc003ff) != 0xb94003e0 ||
        branch::A64AddImm12.extract(word(PC)) * 4 != Slot ||
        !fixed(PC, Ret - PC + 4) || !reaches(Host, PC))
      return false;
    for (va_t Call = Begin; Call < Limit - 4; Call += 4) {
      const auto W = word(Call);
      if (!branch::A64BranchLink.matches(W) ||
          branch::a64BranchTarget(W, Call) != Frame)
        continue;
      va_t Use = Call + 4;
      unsigned Source = 0;
      if ((word(Use) & ~31u) == 0x2a0003e0 && Use < Limit - 4) {
        Source = word(Use) & 31;
        Use += 4;
      }
      if (Source != 31 && (word(Use) & ~31u) == (0x93407c00 | Source << 5) &&
          (word(Use) & 31) != 31 && fixed(Call, Use - Call + 4))
        return true;
    }
    return false;
  }
};

} // namespace

// Never infer an ABI from a symbol-free gap alone. Tie both entries to
// the proved guest context and require both copies of the exchange to
// agree on the two callees and the relocated per-CPU object.
void publishDebugExchanges(BinaryImage &Image,
                           AArch64LinuxKernelMetadata &Metadata,
                           const KernelSymbols &Symbols, va_t Begin, va_t Limit,
                           va_t Enter, KernelExtentProofs &Proofs) {
  using ABI = AArch64LinuxRoutineABI;
  const KernelRoutine *Named[2]{};
  for (const auto &R : Symbols.Routines) {
    if (R.ABI != ABI::KVMDebugSwitch)
      continue;
    const bool Host = R.Name == "__debug_switch_to_host";
    if (!Host && R.Name != "__debug_switch_to_guest")
      continue;
    if (Named[Host])
      return;
    Named[Host] = &R;
  }
  if (!Named[0] || !Named[1] ||
      Limit - Begin > limits::loader::kMaxImageReadBytes)
    return;
  const auto Patches = physicalPatches(Image, &Metadata, Begin, Limit);
  if (!Patches)
    return;
  size_t Remaining = limits::loader::kMaxImageReadBytes;
  DebugExchange VHE[2], NVHE[2];
  for (unsigned Index = 0; Index != 2; ++Index) {
    const auto &R = *Named[Index];
    const uint64_t Size = kernelTextSize(Metadata, R.Entry, R.Size);
    if (Size < 16 || Size > Remaining || (R.Entry | Size) % 4 ||
        Size > InvalidVA - R.Entry ||
        hasForeignSite(Metadata, R.Entry, R.Entry + Size))
      return;
    const auto Sites =
        physicalPatches(Image, &Metadata, R.Entry, R.Entry + Size);
    if (!Sites || Sites->size() != 2)
      return;
    const auto &Mask = Sites->front().Callback ? Sites->front() : Sites->back();
    const auto &TP = Sites->front().Callback ? Sites->back() : Sites->front();
    if (!Mask.Callback || Mask.Size != 20 || TP.Callback || TP.Size != 4 ||
        Mask.Site - R.Entry < 4 || TP.Site >= Mask.Site)
      return;
    const auto CB = Symbols.textSymbolAtOrBefore(Mask.Replacement);
    if (!CB || CB->Addr != Mask.Replacement || CB->Name != "kvm_update_va_mask")
      return;
    const auto NamedBody =
        debugExchange(Image, R.Entry, R.Entry + Size, Mask.Site, Index, &TP);
    if (!NamedBody)
      return;
    VHE[Index] = *NamedBody;
    const unsigned Offset = Mask.Site - R.Entry - 4;
    for (const auto &P : *Patches) {
      if (!P.Callback || P.Replacement != Mask.Replacement ||
          P.Capability != Mask.Capability || P.Size != Mask.Size ||
          P.Site - Begin < Offset)
        continue;
      const auto Entry = P.Site - Offset;
      if (Size - 8 > Limit - Entry)
        continue;
      const auto End = Entry + Size - 8;
      if (hasForeignSite(Metadata, Entry, End) ||
          hasPatch(Metadata.AlternativeSites, Entry, P.Site) ||
          hasPatch(Metadata.AlternativeSites, P.Site + P.Size, End))
        continue;
      if (Size > Remaining)
        return;
      Remaining -= Size;
      auto B = debugExchange(Image, Entry, End, P.Site, Index, nullptr);
      if (!B || B->Fields != NamedBody->Fields)
        continue;
      if (NVHE[Index].Entry)
        return;
      NVHE[Index] = *B;
    }
    if (!NVHE[Index].Entry)
      return;
  }
  for (const auto *Pair : {VHE, NVHE}) {
    if (Pair[0].PerCPU != Pair[1].PerCPU || Pair[0].Fields != Pair[1].Fields ||
        Pair[0].Calls != Pair[1].Calls ||
        (Pair[0].Entry < Pair[1].End && Pair[1].Entry < Pair[0].End))
      return;
    for (const auto PC : Pair[0].Calls) {
      if ((Pair == NVHE && (PC < Begin || PC >= Limit)) ||
          !fileBytes(Image, PC, 4, true) ||
          (Pair[0].Entry <= PC && PC < Pair[0].End) ||
          (Pair[1].Entry <= PC && PC < Pair[1].End) ||
          Metadata.isReplacementStorage(PC) ||
          hasPatch(Metadata.AlternativeSites, PC, PC + 4))
        return;
    }
  }
  const auto *Code = fileBytes(Image, Begin, Limit - Begin, true);
  if (!Code)
    return;
  const DebugCaller Caller{Metadata, Code, Begin, Limit};
  va_t Frame = 0, Guest = 0, EntryCall = 0, Host = 0, Run = 0;
  bool Paired = false;
  for (va_t PC = Begin; PC < Limit; PC += 4) {
    const auto W = Caller.word(PC);
    if (W == 0xd503233f) {
      Frame = PC;
      Guest = EntryCall = Host = 0;
    } else if (Frame && W == 0xd65f03c0) {
      if (Host && Caller.passesVCPU(Frame, Guest, EntryCall, Host, PC)) {
        if (Paired)
          return;
        Paired = true;
        if (Caller.returnsInt(Frame, EntryCall, Host, PC))
          Run = Frame;
      }
      Frame = 0;
    } else if (Frame && branch::A64BranchLink.matches(W)) {
      const auto Target = branch::a64BranchTarget(W, PC);
      if (!Guest && Target == NVHE[0].Entry)
        Guest = PC;
      else if (Guest && !EntryCall && Target == Enter)
        EntryCall = PC;
      else if (EntryCall && !Host && Target == NVHE[1].Entry)
        Host = PC;
    }
  }
  if (!Paired)
    return;
  // Both named bodies were consumed through their final RET, including
  // the TP and mask sites. A local callback cannot prove a generic gap;
  // the matched exchange pair and caller prove just these two spans.
  for (unsigned I = 0; I != 2; ++I)
    Proofs.DebugSwitches[I] = {VHE[I].Entry, VHE[I].End};
  if (Run)
    Metadata.RoutineABIs.emplace(Run, ABI::KVMVCPURun);
  for (const auto &Body : NVHE) {
    Image.Symbols.push_back(
        Symbol::makeFunc(Body.Entry, Body.End - Body.Entry));
    Metadata.RoutineABIs.emplace(Body.Entry, ABI::KVMDebugSwitch);
  }
}

} // namespace neverd::linux_arm64
