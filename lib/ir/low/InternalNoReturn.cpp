//===- InternalNoReturn.cpp - No-return proofs for internal callees -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// The LowIR counterpart of the MedIR no-return proof (MedNoReturn.h), run on
/// a callee lifted on demand so that a single-function decompile can cut the
/// path after a call into an internal routine that never returns, such as a
/// wrapper around a bug check.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/low/InternalNoReturn.h"

#include "neverd/Limits.h"
#include "neverd/decode/Decoder.h"
#include "neverd/ir/low/AArch64LinuxAlternative.h"
#include "neverd/libc/LibCNames.h"
#include "neverd/loader/AArch64LinuxKernel.h"
#include "neverd/loader/DataSymbolBinding.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <capstone/arm.h>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

namespace neverd {

/// Use the same local PLT binding as the source call. Only an exact
/// executable stub can transfer the proof, never a pointer variable or
/// the import's name alone. A user override on the stub takes precedence.
va_t localNoReturnCallee(const BinaryImage &Img, va_t Target) {
  if (Img.Arch == Arch::ARM && Img.isELF() && !Img.IsRelocatable &&
      !Img.CodePtrRelocSlots.empty())
    if (const Import *Imp = Img.findImportStubAt(Target);
        Imp && !Img.functionHasBytePatch(Target) && !Img.userNoReturnAt(Target))
      return ownRoutineOfImport(Img, *Imp).value_or(Target);
  return Target;
}

namespace {
/// Whether a call to \p Callee never comes back by what the user states of
/// it or by its name.
bool callNeverReturns(const BinaryImage &Img, va_t Callee,
                      const libc::NoReturnTargetIndex *Names) {
  if (const auto Stated = Img.userNoReturnAt(Callee))
    return *Stated;
  return libc::isNoReturnTarget(Img, Callee, Names);
}

} // namespace

InternalNoReturnIndex::InternalNoReturnIndex(
    const BinaryImage &Img, const std::set<va_t> *KnownFuncEntries,
    const libc::NoReturnTargetIndex *NoReturnTargets,
    const detail::AbsoluteRelocationRootIndex *Roots,
    const ExecutableCodeOwnerIndex *CodeOwners)
    : Img(Img), KnownFuncEntries(KnownFuncEntries),
      NoReturnTargets(NoReturnTargets), Roots(Roots), CodeOwners(CodeOwners) {
  if (Img.Format != BinaryFormat::MachO)
    return;
  for (const Symbol &Sym : Img.Symbols)
    if (Sym.IsFunc)
      MachOFunctionStarts.push_back(
          normalizeCodeAddress(Sym.Addr, Img.Arch, Img.Mode));
  llvm::sort(MachOFunctionStarts);
  MachOFunctionStarts.erase(
      std::unique(MachOFunctionStarts.begin(), MachOFunctionStarts.end()),
      MachOFunctionStarts.end());
}

void InternalNoReturnIndex::clearMemoizedProofs() {
  std::lock_guard<std::mutex> Lock(Mutex);
  Proofs.clear();
  Screens.clear();
  Instructions.clear();
  Transfers.clear();
  FollowedCalls.clear();
}

void InternalNoReturnIndex::trimMemoizedProofs(size_t MaxAnswers) {
  std::lock_guard<std::mutex> Lock(Mutex);
  Instructions.clear();
  Transfers.clear();
  if (Proofs.size() + Screens.size() + FollowedCalls.size() > MaxAnswers) {
    Proofs.clear();
    Screens.clear();
    FollowedCalls.clear();
  }
}

void InternalNoReturnIndex::configureCalleeBuilder(CFGBuilder &Builder,
                                                   unsigned Depth) const {
  Builder.setKnownFuncEntries(KnownFuncEntries);
  Builder.setNoReturnTargetIndex(NoReturnTargets);
  Builder.setAbsoluteRelocationRootIndex(Roots);
  Builder.setExecutableCodeOwnerIndex(CodeOwners);
  Builder.setNoReturnCalleeProver(this, Depth);
  if (Img.Arch != Arch::AArch64)
    return;
  std::call_once(MachineOutlinedEntriesReady, [&] {
    MachineOutlinedEntries = machineOutlinedRoutineEntries(Img);
  });
  Builder.setMachineOutlinedRoutines(Img, MachineOutlinedEntries);
}

bool InternalNoReturnIndex::neverReturns(va_t Target, unsigned Depth) const {
  Target = localNoReturnCallee(Img, Target);
  if (const auto Stated = Img.userNoReturnAt(Target))
    return *Stated;
  if (aarch64LinuxExceptionReturnToCaller(Img, Target) ||
      Depth >= limits::kMaxNoReturnProofDepth ||
      !Img.hasExecutableCodeOwnerAt(Target))
    return false;
  const auto Key = std::make_pair(Target, Depth);
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    if (auto It = Proofs.find(Key); It != Proofs.end())
      return It->second;
  }
  // Two builds may prove the same callee at once; both reach the same
  // answer, so the lock is not held while lifting.
  Decoder Dec;
  bool Proved = false;
  if (Dec.init(Img)) {
    CFGBuilder Builder;
    configureCalleeBuilder(Builder, Depth + 1);
    // These proofs consume only the graph. The calls within it still use
    // NoReturnTargets and the image's explicit overrides. Looking up the
    // discarded display name would scan the symbols for each new target.
    const std::string Name = Img.Arch == Arch::AArch64 || Img.Arch == Arch::X64
                                 ? std::string()
                                 : Img.getFunctionNameAt(Target);
    Proved = Builder.buildNoReturnProof(Img, Dec, Target, Name);
  }
  std::lock_guard<std::mutex> Lock(Mutex);
  return Proofs.emplace(Key, Proved).first->second;
}

bool InternalNoReturnIndex::mayNeverReturn(va_t Target) const {
  // The stub has no return of its own to screen. Ask for a bounded
  // proof of the actual body, including its callers' remaining depth.
  if (localNoReturnCallee(Img, Target) != Target)
    return true;
  // A callee whose returns all follow calls that cannot come back is worth
  // the proof: it still holds those returns, but no path reaches them, as
  // where its compiler did not know its callee never returns (DMD's
  // druntime `_d_arraybounds_indexp` keeps its epilogue after the raiser).
  return !aarch64LinuxExceptionReturnToCaller(Img, Target) &&
         (nothingReturns(Target) ||
          returnsFollowNoReturnCalls(Target, limits::kMaxNoReturnProofDepth));
}

va_t InternalNoReturnIndex::screenedEnd(va_t Target, bool AllowLabel) const {
  va_t End = Img.getFunctionMetadataEnd(Target, CodeOwners);
  if (const ExceptionFunction *Unwind =
          Img.ExceptionMetadata.findFunctionEntry(Target);
      Unwind && Unwind->Kind == RuntimeFunctionKind::Primary &&
      Unwind->CodeRange.isValid())
    End = Unwind->CodeRange.End;
  if (End == InvalidVA && !MachOFunctionStarts.empty())
    if (const auto Next = llvm::upper_bound(MachOFunctionStarts, Target);
        Next != MachOFunctionStarts.end())
      End = *Next;
  // A kernel Image may retain a private callee's label but no symbol
  // size. Limit this cheap screen to its first labelled span. This is
  // NOT an ownership boundary: neverReturns still proves the full CFG,
  // including branches and fallthrough beyond an internal label.
  if (AllowLabel && End == InvalidVA && Img.AArch64LinuxKernel &&
      Img.Format == BinaryFormat::Raw) {
    const auto &Starts = Img.AArch64LinuxKernel->EmbeddedTextStarts;
    const auto Next = llvm::upper_bound(Starts, Target);
    if (Next != Starts.begin() && Next != Starts.end() &&
        *std::prev(Next) == Target)
      End = *Next;
  }
  const Segment *Seg = Img.getSegmentFor(Target);
  if (End == InvalidVA || End <= Target ||
      End - Target > limits::kMaxNoReturnScreenBytes || !Seg ||
      Target < Seg->VA || End - Seg->VA > Seg->Data.size())
    return InvalidVA;
  return End;
}

bool InternalNoReturnIndex::decodeScreenedRange(
    va_t Target,
    llvm::function_ref<bool(Decoder &, const DecodedExecutionUnit &)> Visit)
    const {
  const va_t End = screenedEnd(Target);
  const Segment *Seg = Img.getSegmentFor(Target);
  Decoder Dec;
  if (End == InvalidVA || !Dec.init(Img))
    return false;
  for (va_t At = Target; At < End;) {
    DecodedExecutionUnit Unit;
    const int Size =
        Dec.selectMode(Img, At)
            ? Dec.decodeUnitForLift(Seg->Data.data() + (At - Seg->VA),
                                    static_cast<size_t>(End - At), At, Unit)
            : 0;
    if (Size <= 0) {
      // A sized ARM function may contain literal pools. The ELF mapping
      // symbols name their exact extent, including pools before further code.
      // The CFG proof still checks whether any reachable path enters one.
      if (const ARMCodeRegion *Region = Img.armMappingRegionAt(At);
          Region && Region->Kind == ARMCodeRegionKind::Data) {
        At = Region->End;
        continue;
      }
      // A linker pads a function to the next one's alignment with zero
      // bytes, the last of which no x86 instruction fits in before the next
      // function starts (ld64 after a call that never returns).  Every
      // instruction those bytes begin adds, so none returns.
      const uint8_t *Rest = Seg->Data.data() + (At - Seg->VA);
      if ((Img.Arch == Arch::X64 || Img.Arch == Arch::X86) &&
          std::all_of(Rest, Rest + (End - At),
                      [](uint8_t Byte) { return Byte == 0; }))
        break;
      return false;
    }
    if (isMIPS(Img.Arch)) {
      std::vector<LowOp> Ops;
      try {
        Dec.liftUnitToLow(Unit, Ops);
      } catch (const UnliftedInstruction &) {
        return false;
      }
    }
    if (!Visit(Dec, Unit))
      break;
    At += static_cast<va_t>(Size);
  }
  return true;
}

bool InternalNoReturnIndex::nothingReturns(va_t Target) const {
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    if (auto It = Screens.find(Target); It != Screens.end())
      return It->second;
  }
  // An x64, ARM or ARM64 image unwinds through a table entry for each
  // function but a leaf, so no metadata may give a leaf routine its range;
  // its paths can still all end where nothing resumes them. An x86 image has
  // no such table, and no entry there marks a leaf. A binary file has no
  // metadata at all, so its every routine is screened by its paths.
  if (screenedEnd(Target, /*AllowLabel=*/false) == InvalidVA &&
      (Img.Format == BinaryFormat::Raw ||
       (Img.Format == BinaryFormat::COFF && Img.Arch != Arch::X86))) {
    // An unsized wrapper may end with BL immediately before another
    // routine. Reading through that label would see the *next* RET.
    // A return-free labelled span only requests the full proof. If the
    // span includes an unreachable return, screen the actual paths too.
    bool Ends = false;
    if (Img.AArch64LinuxKernel && Img.Format == BinaryFormat::Raw) {
      const auto &Span = screenedInstructions(Target);
      Ends = !Span.empty() &&
             llvm::all_of(Span, [](const ScreenedInstruction &Insn) {
               return Insn.Returns == false;
             });
    }
    Ends = Ends || entryFlowNeverResumes(Target);
    std::lock_guard<std::mutex> Lock(Mutex);
    return Screens.emplace(Target, Ends).first->second;
  }
  // Straight-line flow ends at a terminator other than a resumable trap, and
  // at a call to a routine stated or known by name never to return; padding
  // after either does not resume it. A return there is reached only by a
  // branch: unless one in the range targets it, nothing reaches it.
  // Each such return, with the padding before it: a branch to either reaches
  // the return.
  std::vector<va_t> Unreached, Padding;
  bool FlowEnded = false;
  const auto &Insns = screenedInstructions(Target);
  bool Returns = Insns.empty();
  for (const ScreenedInstruction &Insn : Insns) {
    const bool Ended = FlowEnded && Insn.Addr != Target;
    if (Insn.Returns && *Insn.Returns && Ended) {
      Unreached.insert(Unreached.end(), Padding.begin(), Padding.end());
      Unreached.push_back(Insn.Addr);
      Padding.clear();
      continue;
    }
    Returns = !Insn.Returns || *Insn.Returns;
    if (Returns)
      break;
    const bool Pads = Ended && Insn.AlignmentNop;
    if (Pads)
      Padding.push_back(Insn.Addr);
    else
      Padding.clear();
    FlowEnded = Insn.StopsFallthrough ||
                (Insn.CallTarget != InvalidVA &&
                 callNeverReturns(Img, Insn.CallTarget, NoReturnTargets)) ||
                Pads;
  }
  if (!Returns && !Unreached.empty()) {
    const ScreenedTransfers &Branches = screenedTransfers(Target);
    Returns = !Branches.Known || llvm::any_of(Unreached, [&](va_t At) {
      return Branches.Inside.count(At);
    });
  }
  std::lock_guard<std::mutex> Lock(Mutex);
  return Screens.emplace(Target, !Returns).first->second;
}

bool InternalNoReturnIndex::entryFlowNeverResumes(va_t Target) const {
  Decoder Dec;
  if (!Dec.init(Img))
    return false;
  std::vector<va_t> Pending{Target};
  llvm::DenseSet<va_t> Visited;
  uint64_t Screened = 0;
  while (!Pending.empty()) {
    const va_t At = Pending.back();
    Pending.pop_back();
    if (!Visited.insert(At).second)
      continue;
    const Segment *Seg = Img.getSegmentFor(At);
    if (!Seg || At < Seg->VA || At - Seg->VA >= Seg->Data.size())
      return false;
    const size_t Off = static_cast<size_t>(At - Seg->VA);
    DecodedExecutionUnit Unit;
    const DecodedInsn &Insn = Unit.Head;
    const int Size =
        Dec.selectMode(Img, At)
            ? Dec.decodeUnitForLift(Seg->Data.data() + Off,
                                    Seg->Data.size() - Off, At, Unit)
            : 0;
    if (Size <= 0 || !Img.hasExecutableCodeOwnerRange(At, Size))
      return false;
    Screened += static_cast<uint64_t>(Size);
    if (Screened > limits::kMaxNoReturnScreenBytes)
      return false;
    const va_t Next = At + static_cast<va_t>(Size);
    // Validate the instruction before trusting a stated or named no-return
    // target. An adjacent function entry alone does not prove this call.
    const va_t Callee = Dec.directCallTarget(Insn);
    std::vector<LowOp> Ops;
    try {
      Dec.liftUnitToLow(Unit, Ops);
    } catch (const UnliftedInstruction &) {
      return false;
    }
    if (Callee != InvalidVA && callNeverReturns(Img, Callee, NoReturnTargets))
      continue;
    if (Dec.isFatalARMTrap(Img, Insn))
      continue;
    // A KCFI warning can resume at the guarded indirect transfer.
    if (Img.AArch64LinuxKernel && liftLinuxCFIBreak(Img, At, Ops))
      return false;
    // The loader checked the exact BUG encoding as well as the table
    // flags. As in the CFG, a WARN or a modified breakpoint may resume.
    if (Img.AArch64LinuxKernel && Dec.isResumableTrap(Insn) &&
        Img.AArch64LinuxKernel->isFatalBugAt(At, Img) &&
        !Img.hasBytePatchIn(At, Size))
      continue;
    bool Ends = false, Branches = false;
    for (const LowOp &Op : Ops) {
      if (isArchitecturalNoReturn(Op)) {
        if (terminalMayResumeCaller(
                static_cast<Intrinsic>(Op.Inputs[0].Offset)))
          return false;
        Ends = true;
        break;
      }
      // A raw cartridge stub can tail-call a reset service in the other
      // instruction set. Only request a CFG proof here. That proof must
      // resolve the actual BX register and prove its destination too.
      if (Op.Opcode == NdOp::INDIR_BR && Img.ARMGameBoyAdvance &&
          Insn.Id == ARM_INS_BX && !Img.ARMVeneerTargets.empty()) {
        Ends = true;
        break;
      }
      if (Op.Opcode == NdOp::RETURN || Op.Opcode == NdOp::INDIR_BR)
        return false;
      if (Op.Opcode != NdOp::BRANCH && Op.Opcode != NdOp::COND_BR)
        continue;
      if (Op.NumInputs == 0 || !Op.Inputs[0].isConst())
        return false;
      Pending.push_back(Op.Inputs[0].Offset);
      if (Op.Opcode == NdOp::COND_BR)
        Pending.push_back(Next);
      Branches = true;
    }
    if (Ends || Branches)
      continue;
    // A resumable trap, or a terminator no lifted branch names.
    if (Dec.isFunctionTerminator(Insn))
      return false;
    Pending.push_back(Next);
  }
  return true;
}

const std::vector<InternalNoReturnIndex::ScreenedInstruction> &
InternalNoReturnIndex::screenedInstructions(va_t Target) const {
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    if (auto It = Instructions.find(Target); It != Instructions.end())
      return It->second;
  }
  std::vector<ScreenedInstruction> Found;
  if (!decodeScreenedRange(
          Target, [&](Decoder &Dec, const DecodedExecutionUnit &Unit) {
            const DecodedInsn &Insn = Unit.Head;
            const bool Ends = Dec.isFunctionTerminator(Insn);
            Found.push_back({Insn.Addr, Dec.directCallTarget(Insn),
                             Dec.returnsToCaller(Insn), Ends,
                             Ends && (!Dec.isResumableTrap(Insn) ||
                                      Dec.isFatalARMTrap(Img, Insn)),
                             Dec.isAlignmentNop(Insn)});
            return true;
          }))
    Found.clear();
  std::lock_guard<std::mutex> Lock(Mutex);
  return Instructions.emplace(Target, std::move(Found)).first->second;
}

const InternalNoReturnIndex::ScreenedTransfers &
InternalNoReturnIndex::screenedTransfers(va_t Target) const {
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    if (auto It = Transfers.find(Target); It != Transfers.end())
      return It->second;
  }
  ScreenedTransfers Found;
  const va_t End = screenedEnd(Target);
  bool Unknown = false;
  const bool Decoded = decodeScreenedRange(
      Target, [&](Decoder &Dec, const DecodedExecutionUnit &Unit) {
        std::vector<LowOp> Ops;
        // A byte no lifter reads leaves the range's branches unknown, as it
        // ends a CFG build.
        try {
          Dec.liftUnitToLow(Unit, Ops);
        } catch (const UnliftedInstruction &) {
          Unknown = true;
          return false;
        }
        for (const LowOp &Op : Ops) {
          if (Op.Opcode == NdOp::INTRINSIC && Op.NumInputs &&
              Op.Inputs[0].isConst() &&
              isX86BoundedLeafPending(
                  static_cast<Intrinsic>(Op.Inputs[0].Offset))) {
            // The screen has no incoming-register proof. A pending ENCLU or
            // GETSEC may still be a nonlocal machine transition.
            Unknown = true;
          } else if (Op.Opcode == NdOp::INDIR_BR) {
            Unknown = true;
          } else if (Op.Opcode == NdOp::BRANCH || Op.Opcode == NdOp::COND_BR) {
            if (Op.NumInputs == 0 || !Op.Inputs[0].isConst()) {
              Unknown = true;
              continue;
            }
            const va_t To = Op.Inputs[0].Offset;
            (To >= Target && To < End ? Found.Inside : Found.Leaving)
                .insert(To);
          }
        }
        return !Unknown;
      });
  Found.Known = Decoded && !Unknown;
  std::lock_guard<std::mutex> Lock(Mutex);
  return Transfers.emplace(Target, std::move(Found)).first->second;
}

bool InternalNoReturnIndex::returnsFollowNoReturnCalls(va_t Target,
                                                       unsigned Levels) const {
  if (Levels == 0)
    return false;
  const auto Key = std::make_pair(Target, Levels);
  {
    std::lock_guard<std::mutex> Lock(Mutex);
    if (auto It = FollowedCalls.find(Key); It != FollowedCalls.end())
      return It->second;
  }
  const std::vector<ScreenedInstruction> &Insns = screenedInstructions(Target);
  // Each return, with the call it follows.
  std::vector<std::pair<size_t, size_t>> Followed;
  bool Holds = true;
  for (size_t I = 0; Holds && I < Insns.size(); ++I) {
    if (!Insns[I].Returns) {
      Holds = false;
      break;
    }
    if (!*Insns[I].Returns)
      continue;
    size_t Call = I;
    while (Call > 0 && Insns[Call - 1].CallTarget == InvalidVA &&
           !Insns[Call - 1].Ends)
      --Call;
    Holds = Call > 0 && Insns[Call - 1].CallTarget != InvalidVA &&
            cannotComeBack(Insns[Call - 1].CallTarget, Target, Levels - 1);
    if (Holds)
      Followed.emplace_back(Call - 1, I);
  }
  Holds = Holds && !Followed.empty();
  // No branch may enter between a call and the return after it.
  if (Holds) {
    const ScreenedTransfers &Branches = screenedTransfers(Target);
    Holds = Branches.Known &&
            llvm::none_of(Followed, [&](const std::pair<size_t, size_t> &At) {
              for (size_t K = At.first + 1; K <= At.second; ++K)
                if (Branches.Inside.count(Insns[K].Addr))
                  return true;
              return false;
            });
  }
  std::lock_guard<std::mutex> Lock(Mutex);
  return FollowedCalls.emplace(Key, Holds).first->second;
}

bool InternalNoReturnIndex::cannotComeBack(va_t Callee, va_t Caller,
                                           unsigned Levels) const {
  if (const auto Stated = Img.userNoReturnAt(Callee))
    return *Stated;
  if (libc::isNoReturnTarget(Img, Callee, NoReturnTargets))
    return true;
  if (Callee == Caller || !Img.hasExecutableCodeOwnerAt(Callee))
    return false;
  if (returnsFollowNoReturnCalls(Callee, Levels))
    return true;
  if (Levels == 0 || !nothingReturns(Callee))
    return false;
  // Look for positive terminal evidence, not just the absence of RET.
  // In a kernel a callee can end directly in an indexed BUG. The full
  // proof still has to show that no path bypasses that instruction.
  const auto leads = [&](va_t To) {
    return cannotComeBack(To, Callee, Levels - 1);
  };
  return llvm::any_of(
             screenedInstructions(Callee),
             [&](const ScreenedInstruction &Insn) {
               return (Insn.CallTarget != InvalidVA &&
                       leads(Insn.CallTarget)) ||
                      (Insn.Ends && Img.AArch64LinuxKernel &&
                       Img.AArch64LinuxKernel->isFatalBugAt(Insn.Addr, Img));
             }) ||
         llvm::any_of(screenedTransfers(Callee).Leaving, leads);
}

} // namespace neverd
