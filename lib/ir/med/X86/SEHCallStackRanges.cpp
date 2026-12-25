//===- SEHCallStackRanges.cpp - Source handler stack bounds --------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Keep every protected SP alternative in physical return-slot validation.
///
//===----------------------------------------------------------------------===//

#include "SEHCallStackRanges.h"

#include "SEHFrame.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/SEHFrameProof.h"
#include "neverd/ir/low/X64ProbedAllocations.h"
#include "neverd/ir/med/LowToMedError.h"
#include "neverd/ir/med/MedProvenStackOffsets.h"
#include "neverd/loader/BinaryImage.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <optional>
#include <set>
#include <vector>

namespace neverd::x86_seh {

std::map<const MedOp *, EntryStackOffsetRange> sourceHandlerCallStackRanges(
    const MedFunc &Func, const LowFunc &Source, const BinaryImage &Image,
    const std::map<const MedOp *, MedVar> &Stacks,
    const std::map<int, MedVar> &BlockEntries,
    llvm::ArrayRef<ProvenStackOffsetRange> Allocations,
    llvm::ArrayRef<ProvenStackAllocation> Lowering, size_t &Remaining) {
  if (Image.Arch != Arch::X64 || Func.Entry != Source.Entry ||
      !Source.ExceptionMetadata || !Source.ExceptionMetadata->SEH ||
      !Func.HasUnresolvedSEHFrame)
    return {};
  const auto &TRI = getTargetRegInfo(Image.Arch);
  const auto Charge = [&](size_t Count) {
    if (Count > Remaining) {
      Remaining = 0;
      return false;
    }
    Remaining -= Count;
    return true;
  };
  const auto IsStack = [&](const MedVar &Value) {
    return Value.Kind == MedVar::Reg && Value.RegOff == TRI.StackPointer &&
           Value.Size == TRI.PointerSize;
  };
  struct Candidate {
    ProvenStackOffsetRange Seed;
    std::vector<MedVar> Inputs;
    /// What the seed's definition adds to the SP the handler resumes with.
    int64_t Step = 0;
    bool Complete = false;
  };
  std::vector<Candidate> Candidates;
  // The allocations a page probe checked, found where the first handler
  // needs them.
  std::optional<std::set<LowOpSite>> ProbedAllocations;
  for (const auto &Block : Func.Blocks) {
    if (!Charge(1 + Block.Phis.size() + Block.Ops.size() +
                Block.ExceptionalPreds.size()))
      return {};
    if (Block.ExceptionalPreds.empty() ||
        !llvm::all_of(Block.ExceptionalPreds, [](const auto &Edge) {
          return Edge.Kind == ExceptionalEdgeKind::SEHHandler;
        }))
      continue;
    Candidate Current;
    for (const auto &Phi : Block.Phis)
      if (IsStack(Phi.Output) && Phi.ExceptionalEntry &&
          Phi.ExceptionalEntry->Kind == MedVar::Unspecified) {
        Current.Seed.Join = &Phi;
        if (!Charge(Phi.Args.size()))
          return {};
        for (const auto &[Pred, Value] : Phi.Args)
          Current.Inputs.push_back(Value);
        break;
      }
    if (!Current.Seed.Join)
      for (const auto &Op : Block.Ops) {
        if (Op.Addr != Block.StartAddr)
          break;
        if (!Op.Dead && Op.Opcode == NdOp::COPY && IsStack(Op.Output) &&
            Op.NumInputs == 1 && Op.Inputs[0].Kind == MedVar::Unspecified) {
          Current.Seed.Definition = &Op;
          break;
        }
      }
    // A seed one operation alone reads is that operation's input by now: the
    // first SP after a block only the dispatcher enters is then the
    // unspecified entry value moved by a constant, as before a call that makes
    // room for its callee. That operation may stand in a block the handler
    // alone falls into.
    if (!Current.Seed.Definition && !Current.Seed.Join && Block.Preds.empty()) {
      const auto OfStack = [&](const MedVar &Value) {
        return Value.Kind == MedVar::Reg &&
               Value.RegOff / TRI.PointerSize ==
                   TRI.StackPointer / TRI.PointerSize;
      };
      const MedBlock *At = &Block;
      for (size_t Steps = 0; At && Steps <= Func.Blocks.size(); ++Steps) {
        if (!Charge(1 + At->Ops.size()))
          return {};
        const MedOp *First = nullptr;
        for (const auto &Op : At->Ops)
          if (!Op.Dead &&
              (OfStack(Op.Output) ||
               std::any_of(Op.Inputs.begin(), Op.Inputs.begin() + Op.NumInputs,
                           OfStack))) {
            First = &Op;
            break;
          }
        if (First) {
          int64_t Step = 0;
          if (IsStack(First->Output) &&
              (First->Opcode == NdOp::INT_SUB ||
               First->Opcode == NdOp::INT_ADD) &&
              First->NumInputs == 2 &&
              First->Inputs[0].Kind == MedVar::Unspecified &&
              First->Inputs[0].Size == TRI.PointerSize &&
              First->Inputs[1].isConst() &&
              First->Inputs[1].Size == TRI.PointerSize &&
              !(First->Opcode == NdOp::INT_SUB
                    ? llvm::SubOverflow(
                          int64_t(0), int64_t(First->Inputs[1].ConstVal), Step)
                    : llvm::AddOverflow(int64_t(0),
                                        int64_t(First->Inputs[1].ConstVal),
                                        Step))) {
            Current.Seed.Definition = First;
            Current.Step = Step;
          }
          break;
        }
        // On to the one block this one alone enters.
        if (!Charge(Func.Blocks.size()))
          return {};
        const MedBlock *Next = nullptr;
        if (At->Succs.size() == 1 && At->Phis.empty())
          for (const MedBlock &Other : Func.Blocks)
            if (Other.Id == At->Succs.front() && Other.Preds.size() == 1 &&
                Other.Preds.front() == At->Id &&
                Other.ExceptionalPreds.empty() && Other.Phis.empty()) {
              Next = &Other;
              break;
            }
        At = Next;
      }
    }
    if (!Current.Seed.Definition && !Current.Seed.Join)
      continue;
    if (!ProbedAllocations)
      ProbedAllocations =
          x64_stack_probe::probedAllocationSites(Source, Image, Remaining);
    auto Proof = proveLowSEHEstablisherFrame(
        Source, Block.StartAddr, TRI, !Block.Preds.empty(), Remaining, {},
        false, LowSEHFrameUse::SourceProjection, {}, &*ProbedAllocations);
    if (!Proof) {
      llvm::consumeError(Proof.takeError());
      if (!Remaining)
        return {};
      continue;
    }
    if (!Proof->HasVaryingEntrySP)
      continue;
    std::vector<int> Protected;
    try {
      projectProtectedSources(Source, Func, *Proof, Remaining, &Protected,
                              nullptr);
    } catch (const LowToMedConversionError &) {
      if (!Remaining)
        return {};
      continue;
    }
    // Every current exceptional predecessor must be represented by the fresh
    // decoded scope. A stale or edited scope cannot discard another entry.
    if (llvm::any_of(Block.ExceptionalPreds, [&](const auto &Edge) {
          return !std::binary_search(Protected.begin(), Protected.end(),
                                     Edge.BlockId);
        }))
      continue;
    bool Covered = true;
    for (int Id : Protected) {
      const auto &From = Func.Blocks[Id];
      if (!Charge(From.Ops.size() + 1))
        return {};
      std::optional<MedVar> Stack;
      if (const auto It = BlockEntries.find(Id); It != BlockEntries.end())
        Stack = It->second;
      // The guard follows the certified prologue. Its entry block may also
      // contain the prologue, whose earlier SPs cannot fault in that guard.
      for (const auto &Op : From.Ops) {
        if (Op.Dead)
          continue;
        const bool AfterPrologue =
            Op.Addr >= Source.Entry + Source.ExceptionMetadata->PrologueSize;
        if (AfterPrologue) {
          if (!Stack) {
            Covered = false;
            break;
          }
          Current.Inputs.push_back(*Stack);
        }
        if (Op.Output.Kind == MedVar::Reg &&
            Op.Output.RegOff == TRI.StackPointer) {
          if (!IsStack(Op.Output)) {
            Covered = false;
            break;
          }
          Stack = Op.Output;
          if (AfterPrologue)
            Current.Inputs.push_back(*Stack);
        }
      }
      if (!Covered)
        break;
    }
    if (Covered && !Current.Inputs.empty())
      Candidates.push_back(std::move(Current));
  }
  // A later handler can be protected by an earlier one. Publish a bound only
  // when all of its sources are already proven; cycles without a seed stay
  // unknown. These bounds never become executable values or memory facts.
  std::vector<ProvenStackOffsetRange> Seeds(Allocations.begin(),
                                            Allocations.end());
  const size_t Given = Seeds.size();
  // The allocations the caller has not bounded: each starts from an SP only a
  // handler's bound places.
  std::vector<const ProvenStackAllocation *> Unplaced;
  for (const ProvenStackAllocation &Allocation : Lowering)
    if (Allocation.Definition && Allocation.Definition->NumInputs == 2 &&
        llvm::none_of(Allocations, [&](const ProvenStackOffsetRange &Known) {
          return Known.Definition == Allocation.Definition;
        }))
      Unplaced.push_back(&Allocation);
  bool Changed = true;
  while (Changed) {
    Changed = false;
    if (!Unplaced.empty()) {
      if (!Charge(Unplaced.size() + Func.Blocks.size()))
        return {};
      std::vector<MedVar> Bases;
      for (const ProvenStackAllocation *Allocation : Unplaced)
        Bases.push_back(Allocation->Definition->Inputs[0]);
      const auto Ranges = entryStackOffsetRangesFromProvenDefinitions(
          Func, Bases, Seeds, Image.Arch, Image.abiFormat(), Func.EntryKind);
      std::vector<const ProvenStackAllocation *> Left;
      for (size_t I = 0; I < Unplaced.size(); ++I) {
        const uint64_t Most = Unplaced[I]->MaximumBytes;
        if (!Ranges[I] || Most > uint64_t(INT64_MAX) ||
            Ranges[I]->Min < INT64_MIN + int64_t(Most)) {
          Left.push_back(Unplaced[I]);
          continue;
        }
        Seeds.push_back({Unplaced[I]->Definition,
                         nullptr,
                         {Ranges[I]->Min - int64_t(Most), Ranges[I]->Max}});
        Changed = true;
      }
      Unplaced = std::move(Left);
    }
    for (auto &Candidate : Candidates) {
      if (!Charge(1 + Candidate.Inputs.size()))
        return {};
      if (Candidate.Complete)
        continue;
      const auto Bounds = entryStackOffsetRangesFromProvenDefinitions(
          Func, Candidate.Inputs, Seeds, Image.Arch, Image.abiFormat(),
          Func.EntryKind);
      if (llvm::any_of(Bounds, [](const auto &Bound) { return !Bound; }))
        continue;
      EntryStackOffsetRange Range = *Bounds.front();
      for (const auto &Bound : Bounds) {
        Range.Min = std::min(Range.Min, Bound->Min);
        Range.Max = std::max(Range.Max, Bound->Max);
      }
      if (llvm::AddOverflow(Range.Min, Candidate.Step, Range.Min) ||
          llvm::AddOverflow(Range.Max, Candidate.Step, Range.Max))
        continue;
      Candidate.Seed.Range = Range;
      Seeds.push_back(Candidate.Seed);
      Candidate.Complete = true;
      Changed = true;
    }
  }
  if (Seeds.size() == Given || !Charge(Stacks.size()))
    return {};
  std::vector<MedVar> Values;
  for (const auto &[Call, Stack] : Stacks)
    Values.push_back(Stack);
  const auto Bounds = entryStackOffsetRangesFromProvenDefinitions(
      Func, Values, Seeds, Image.Arch, Image.abiFormat(), Func.EntryKind);
  std::map<const MedOp *, EntryStackOffsetRange> Result;
  size_t I = 0;
  for (const auto &[Call, Stack] : Stacks) {
    if (Bounds[I])
      Result.emplace(Call, *Bounds[I]);
    ++I;
  }
  return Result;
}

} // namespace neverd::x86_seh
