//===- KernelCallDomain.cpp - Private AArch64 call inputs ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file Validate kernel-local direct callers before constraining a live-in.
//===----------------------------------------------------------------------===//

#include "KernelCallDomain.h"

#include "neverd/Limits.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/BinaryImage.h"
#include "neverd/loader/DWARF/EHFrame.h"
#include "neverd/support/AArch64Literal.h"
#include "neverd/support/BinaryEncoding.h"
#include "neverd/support/BranchEncoding.h"
#include "neverd/support/ISAEncoding.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <optional>

namespace neverd::aarch64 {

unsigned kernelGuardOffset(const BinaryImage &Img, va_t Entry) {
  const auto *Bytes = Img.readVA(Entry, 4);
  return Bytes && readLE<uint32_t>(Bytes) == kBTI_C ? 8 : 4;
}

namespace {

// A linked ELF records global and weak functions as exports (including
// StaticOnly). A flat Image instead needs the binding of *all* kallsyms
// aliases. Never assume an unnamed target is local.
bool privateEntry(const BinaryImage &Img, va_t Entry) {
  if (Entry == Img.Entry || Img.findExportAt(Entry) || Entry < 4)
    return false;
  const auto &K = *Img.AArch64LinuxKernel;
  if (Img.isELF()) {
    const Symbol *Definition = nullptr;
    for (const Symbol &S : Img.Symbols)
      if (S.Addr == Entry && S.Origin == NameOrigin::Stated && !S.IsSection) {
        if (Definition || !S.IsFunc || !S.Size)
          return false;
        Definition = &S;
      }
    if (!Definition)
      return false;
  } else {
    auto I = llvm::lower_bound(K.EmbeddedTextStarts, Entry);
    if (I == K.EmbeddedTextStarts.end() || *I != Entry ||
        K.LocalTextStarts.size() != K.EmbeddedTextStarts.size() ||
        !K.LocalTextStarts[I - K.EmbeddedTextStarts.begin()] ||
        !K.LinkedTextBase)
      return false;
  }
  // Require the preceding code to terminate explicitly. A padding word,
  // a type hash or the absence of a symbol is not a fallthrough proof.
  const auto *Bytes = Img.readVA(Entry - 4, 4);
  if (!Bytes)
    return false;
  const auto Before = readLE<uint32_t>(Bytes);
  return Before == 0xd65f03c0 || // RET
         (branch::A64Branch.matches(Before) &&
          branch::a64BranchDisplacement(Before) < 0);
}

std::optional<va_t> owner(const BinaryImage &Img, va_t PC) {
  if (!Img.isELF()) {
    const auto &Starts = Img.AArch64LinuxKernel->EmbeddedTextStarts;
    const auto I = llvm::upper_bound(Starts, PC);
    if (I == Starts.begin())
      return std::nullopt;
    return *std::prev(I);
  }
  std::optional<va_t> Start;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc && Sym.Origin == NameOrigin::Stated && PC >= Sym.Addr &&
        PC - Sym.Addr < Sym.Size) {
      if (Start && *Start != Sym.Addr)
        return std::nullopt;
      Start = Sym.Addr;
    }
  return Start;
}

struct CallSite {
  va_t Owner;
  va_t PC;
  va_t Target;
};

// A relative pointer can be a callback just as an absolute one can. The
// initial_location in .eh_frame is different: it describes the current
// definition. Ask the shared CFI reader to validate the CIE through this
// FDE, including the exact field that referenced this entry.
bool frameReference(const BinaryImage &Img, const Segment &S, size_t At,
                    va_t Entry) {
  if (At < 8)
    return false;
  const auto *Data = S.Data.data();
  const uint32_t Length = readLE<uint32_t>(Data + At - 8);
  const uint32_t Back = readLE<uint32_t>(Data + At - 4);
  if (Back <= 4 || Back > At - 4 || Length < 12 ||
      Length > S.Data.size() - (At - 4))
    return false;
  const size_t Start = At - 4 - Back;
  const dwarf_eh::FrameSection Section{Data + Start, size_t(Back) + Length,
                                       S.VA + Start};
  const auto Frames = dwarf_eh::parseEHFrame(Img, Section, {});
  if (Frames.FDEs.empty())
    return false;
  const auto &FDE = Frames.FDEs.back();
  return FDE.ParseStatus == ExceptionParseStatus::Complete &&
         FDE.InitialLocationOffset == At - Start &&
         FDE.InitialLocation == Entry && FDE.AddressRange;
}

// Scan only on a failed local proof, not at kernel load or for every CFG.
// Read the current mapped words, not a cached list from before a byte edit.
// In particular, an ADRP of the same page is ambiguous unless a neighboring
// ADD consumes and replaces that base with a different address.
bool checkReferences(const BinaryImage &Img, va_t Entry,
                     const KernelTableUse *Table, const auto &Exposed,
                     const auto &Page, const auto &DirectEdge) {
  const auto &K = *Img.AArch64LinuxKernel;
  for (const auto &R : Img.Relocations)
    if (R.HasExplicitAddend && Exposed(static_cast<va_t>(R.Addend)))
      return false;
  for (const auto &A : K.Alternatives)
    if (Exposed(A.DirectTarget) || Exposed(A.Site) ||
        (Entry != InvalidVA && Entry - 4 - A.Site < A.Size))
      return false;
  for (const auto &T : K.ReplacementTransfers)
    if (Exposed(T.Target))
      return false;
  for (const auto &J : K.JumpLabels)
    if (Exposed(J.Target) || (Entry != InvalidVA && J.Site == Entry - 4) ||
        Exposed(J.Site))
      return false;
  for (const Segment &S : Img.Segments) {
    const auto *Bytes = S.Data.data();
    for (size_t I = 0; I + 4 <= S.Data.size(); I += 4) {
      if (I + 8 <= S.Data.size() && Exposed(readLE<uint64_t>(Bytes + I)))
        return false;
      const va_t PC = S.VA + I;
      const uint32_t Word = readLE<uint32_t>(Bytes + I);
      const va_t Relative = PC + static_cast<int32_t>(Word);
      if (Exposed(Relative) &&
          (Entry == InvalidVA || !frameReference(Img, S, I, Entry)))
        return false;
      if (!S.isExecutable() && Img.isELF())
        continue;
      if (auto Addr = decodePCRelativeAddress(Word, PC)) {
        // Only the proved self-relative ADR in the dispatch is a local
        // numeric anchor. In particular an ADR elsewhere still escapes.
        if (Exposed(*Addr) && !(Table && PC == Table->Anchor && *Addr == PC))
          return false;
        if ((Word & kADRP_Mask) == kADRP_Op && Page(*Addr)) {
          if (I + 8 > S.Data.size())
            return false;
          const uint32_t Add = readLE<uint32_t>(Bytes + I + 4);
          const uint32_t Reg = Word & kRdMask;
          if ((Add & 0xffc003ffu) != (0x91000000u | Reg << 5 | Reg) ||
              Exposed(*Addr + branch::A64AddImm12.extract(Add)))
            return false;
        }
        continue;
      }
      const bool Direct = branch::A64BranchOrLink.matches(Word);
      const auto Offset =
          Direct ? std::optional(branch::a64BranchDisplacement(Word))
                 : branch::a64ConditionalBranchDisplacement(Word);
      if (!Offset || !Exposed(PC + *Offset))
        continue;
      if (!DirectEdge(S, I, PC, Word, PC + *Offset))
        return false;
    }
  }
  return true;
}

bool collect(const BinaryImage &Img, va_t Entry, bool Forwarded,
             llvm::SmallVectorImpl<CallSite> &Calls,
             const KernelTableUse *Table) {
  if (!privateEntry(Img, Entry))
    return false;
  const auto &K = *Img.AArch64LinuxKernel;
  const va_t Linked = K.LinkedTextBase.value_or(Img.Base) + (Entry - Img.Base);
  const auto Last =
      Table ? Table->Branch - Entry : kernelGuardOffset(Img, Entry);
  auto Exposed = [&](va_t VA) {
    return VA - Entry <= Last || VA - Linked <= Last;
  };
  std::optional<va_t> Forward;
  const auto Count = Calls.size();
  auto DirectEdge = [&](const Segment &S, size_t I, va_t PC, uint32_t Word,
                        va_t Target) {
    if (Target != Entry || !S.isExecutable() || K.isReplacementStorage(PC))
      return false;
    const auto From = owner(Img, PC);
    if (!From || *From == Entry)
      return false;
    if (branch::A64BranchLink.matches(Word)) {
      if (Calls.size() == limits::kMaxScalarBranchFiniteValues)
        return false;
      Calls.push_back({*From, PC, Entry});
      return true;
    }
    // CMP Wn,#imm; B.cond next_function. This entry writes only NZCV.
    // Recheck its private callers, including any bypass of the CMP, and
    // union their inputs. A tail jump or a second forwarding hop is unknown.
    if (Table || Forwarded || Forward ||
        !branch::A64ConditionalBranch.matches(Word) ||
        PC != *From + kernelGuardOffset(Img, *From) || I < 4 ||
        (readLE<uint32_t>(S.Data.data() + I - 4) & 0xff80001fu) != 0x7100001fu)
      return false;
    Forward = *From;
    return true;
  };
  auto Page = [&](va_t VA) { return VA == (Entry & kPageMask); };
  return checkReferences(Img, Entry, Table, Exposed, Page, DirectEdge) &&
         Calls.size() != Count &&
         (!Forward || collect(Img, *Forward, true, Calls, Table));
}

} // namespace

bool KernelCallerInputs::closed() const {
  if (Sites.empty())
    return false;
  const auto &K = *Img.AArch64LinuxKernel;
  llvm::SmallDenseSet<va_t, 8> Pages;
  for (va_t PC : Sites) {
    if (PC == Img.Entry || Img.RuntimeFunctionAddrs.count(PC) ||
        llvm::binary_search(K.EmbeddedTextStarts, PC))
      return false;
    Pages.insert(PC & kPageMask);
  }
  // Reject address-taken slices and direct entries not seen by the
  // reaching-definition walk. A normal call to the owner's entry is fine.
  const auto [First, Last] = std::minmax_element(Sites.begin(), Sites.end());
  const va_t Slide = K.LinkedTextBase.value_or(Img.Base) - Img.Base;
  auto Contains = [&](va_t VA) {
    return VA - *First <= *Last - *First && Sites.contains(VA);
  };
  return checkReferences(
      Img, InvalidVA, nullptr,
      [&](va_t VA) { return Contains(VA) || (Slide && Contains(VA - Slide)); },
      [&](va_t VA) { return Pages.contains(VA); },
      [&](const Segment &, size_t, va_t PC, uint32_t, va_t Target) {
        return LocalEdges.contains({PC, Target});
      });
}

bool visitKernelCalls(
    const BinaryImage &Img, va_t Entry, CallerLift Lift,
    llvm::function_ref<bool(const LowFunc &, const LowBlock &, unsigned)> Visit,
    const KernelTableUse *Table) {
  llvm::SmallVector<CallSite, 8> Calls;
  if (!collect(Img, Entry, false, Calls, Table))
    return false;
  llvm::sort(Calls, [](const CallSite &A, const CallSite &B) {
    return A.Owner < B.Owner;
  });
  LowFunc Caller;
  unsigned Functions = 0;
  for (const auto &C : Calls) {
    if (!Functions || C.Owner != Caller.Entry) {
      if (++Functions > limits::kMaxCFGCallRegisterProofFunctions)
        return false;
      Caller = Lift(C.Owner);
      if (Caller.Entry != C.Owner || Caller.AnalysisOnly ||
          !Caller.hasCompleteLiftCoverage())
        return false;
    }
    bool Found = false;
    for (const auto &B : Caller.Blocks) {
      if (C.PC < B.StartAddr || C.PC >= B.EndAddr)
        continue;
      for (auto [I, Op] : llvm::enumerate(B.Ops))
        if (Op.Addr == C.PC && Op.Opcode == NdOp::CALL &&
            Op.Inputs[0].isConst() && Op.Inputs[0].Offset == C.Target) {
          if (Found || !Visit(Caller, B, I))
            return false;
          Found = true;
        }
    }
    if (!Found)
      return false;
  }
  return true;
}

} // namespace neverd::aarch64
