//===- LowScalarTargets.cpp - Finite scalar targets ----------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Propagate finite integer sets without reading or emulating guest memory.
//===----------------------------------------------------------------------===//

#include "LowScalarTargets.h"

#include "neverd/Limits.h"
#include "neverd/ir/low/CallRegisterBody.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowScalarConstant.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <deque>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {
using Values = llvm::SmallVector<uint64_t, 1>;
using Slot = std::pair<uint64_t, uint16_t>;
using State = std::map<Slot, Values>;

uint64_t widthMask(uint16_t Size) {
  return UINT64_MAX >> ((sizeof(uint64_t) - Size) * 8);
}

void canonicalize(Values &V) {
  if (V.size() < 2)
    return;
  std::sort(V.begin(), V.end());
  V.erase(std::unique(V.begin(), V.end()), V.end());
}

// Stored covers are already sorted, unique and masked to the slot width.
// Only a literal or a narrower slice needs its own storage. Consume a
// borrowed cover before changing the state, including on a self-write.
llvm::ArrayRef<uint64_t> readRegister(const State &S, const NdVar &V,
                                      Values &Scratch,
                                      bool NumericFragments = false) {
  if (!V.Size || V.Size > sizeof(uint64_t))
    return {};
  if (V.isConst() &&
      (NumericFragments ||
       V.Provenance != ConstantAddressProvenance::AddressFragment)) {
    Scratch.push_back(V.Offset & widthMask(V.Size));
    return Scratch;
  }
  if (!V.isReg() || V.Offset > UINT64_MAX - V.Size)
    return {};
  auto I = S.upper_bound({V.Offset, UINT16_MAX});
  if (I == S.begin())
    return {};
  --I;
  const auto [Offset, Size] = I->first;
  if (Offset > V.Offset || V.Offset - Offset + V.Size > Size)
    return {};
  if (V.Size == Size)
    return I->second;
  Scratch = I->second;
  for (auto &Bits : Scratch)
    Bits = (Bits >> ((V.Offset - Offset) * 8)) & widthMask(V.Size);
  canonicalize(Scratch);
  return Scratch;
}
} // namespace

namespace {
struct ScalarValues {
  LowScalarOperandValues Operands;
  LowScalarEntryValues Entries;
};

enum class CallTransfer { Exact, DisplayCandidate };

std::optional<ScalarValues> finiteOperandValues(
    llvm::ArrayRef<LowBlock> Blocks, llvm::ArrayRef<uint8_t> Roots,
    const LowScalarOperandQueries &Queries, size_t *Remaining,
    const LowScalarEntryQueries &EntryQueries = {},
    bool NumericFragments = false, const LowScalarCallEffects *Calls = nullptr,
    CallTransfer Transfer = CallTransfer::Exact) {
  const auto Spend = [&](size_t N) {
    if (!Remaining)
      return true;
    if (N > *Remaining) {
      *Remaining = 0;
      return false;
    }
    *Remaining -= N;
    return true;
  };
  const size_t MaxValues = limits::kMaxScalarValueSet;
  std::map<int, size_t> Ids;
  for (size_t B = 0; B != Blocks.size(); ++B) {
    if (!Spend(1) || !Ids.emplace(Blocks[B].Id, B).second)
      return {};
  }

  std::vector<std::optional<State>> Entries(Blocks.size());
  std::vector<bool> Queued(Blocks.size());
  std::deque<size_t> Work;
  const auto Queue = [&](size_t B) {
    if (!Queued[B]) {
      Queued[B] = true;
      Work.push_back(B);
    }
  };
  for (size_t B = 0; B != Blocks.size(); ++B) {
    if (Roots[B]) {
      Entries[B] = State{};
      Queue(B);
    }
  }
  ScalarValues ValuesAt;
  while (!Work.empty()) {
    const size_t B = Work.front();
    Work.pop_front();
    Queued[B] = false;
    if (!Spend(1 + Entries[B]->size()))
      return {};
    State Registers = *Entries[B], Temps;
    va_t Instruction = InvalidVA;
    const auto Read = [&](const NdVar &V,
                          Values &Scratch) -> llvm::ArrayRef<uint64_t> {
      if (!V.isTemp())
        return readRegister(Registers, V, Scratch, NumericFragments);
      const auto I = Temps.find({V.Offset, V.Size});
      if (I == Temps.end())
        return {};
      return I->second;
    };
    for (size_t Index = 0; Index < Blocks[B].Ops.size(); ++Index) {
      const auto &Op = Blocks[B].Ops[Index];
      if (!Spend(1))
        return {};
      // An instruction-local guard does not execute its following effects
      // on every path. This scalar domain has no guarded transfer: do not
      // promote the selected arm's writes to unconditional register facts.
      if ((Op.Opcode == NdOp::COND_BR || Op.Opcode == NdOp::BRANCH ||
           Op.Opcode == NdOp::INDIR_BR || Op.Opcode == NdOp::RETURN) &&
          Index + 1 < Blocks[B].Ops.size() &&
          Blocks[B].Ops[Index + 1].Addr == Op.Addr)
        return {};
      if (Instruction != Op.Addr) {
        Temps.clear();
        Instruction = Op.Addr;
      }
      if (const auto At = Queries.find(&Op); At != Queries.end())
        for (unsigned Input : At->second) {
          if (!Spend(1) || Input >= Op.NumInputs)
            return {};
          Values Scratch;
          const auto Value = Read(Op.Inputs[Input], Scratch);
          if (Value.empty())
            ValuesAt.Operands.erase({&Op, Input});
          else
            ValuesAt.Operands[{&Op, Input}].assign(Value.begin(), Value.end());
        }
      if (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
          Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::ATOMIC_XCHG ||
          Op.Opcode == NdOp::ATOMIC_ADD || Op.Opcode == NdOp::ATOMIC_CMPXCHG) {
        if (Transfer == CallTransfer::DisplayCandidate &&
            (Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL)) {
          // These numbers are proposals for explicit block-entry conditions,
          // not values the callee preserves. No memory or temporary identity
          // crosses the call, and no exact scalar query uses this transfer.
          Temps.clear();
          continue;
        }
        uint32_t Preserved = 0;
        if (Calls && Op.Opcode == NdOp::CALL && Op.NumInputs > 0 &&
            Op.Inputs[0].isConst() &&
            Op.Inputs[0].Provenance !=
                ConstantAddressProvenance::AddressFragment)
          if (const auto Found = Calls->BodyMayWrite.find(Op.Inputs[0].Offset);
              Found != Calls->BodyMayWrite.end())
            Preserved = ~Found->second;
        if (Preserved) {
          for (auto I = Registers.begin(); I != Registers.end();)
            if (!callPreservesRegisterBytes(Calls->Architecture, Preserved,
                                            I->first.first, I->first.second))
              I = Registers.erase(I);
            else
              ++I;
        } else
          Registers.clear();
        Temps.clear();
        continue;
      }
      const auto &Out = Op.Output;
      if (!Out.Size || (!Out.isReg() && !Out.isTemp()))
        continue;
      Values Result;
      if (Out.Size <= sizeof(uint64_t) && Op.NumInputs <= 2 &&
          Op.MemoryOrdering == NdMemoryOrdering::None &&
          Op.MemoryAddressSpace == NdMemoryAddressSpace::Default) {
        Values LeftScratch, RightScratch;
        const auto A = Op.NumInputs ? Read(Op.Inputs[0], LeftScratch)
                                    : llvm::ArrayRef<uint64_t>{};
        const auto C = Op.NumInputs == 2 ? Read(Op.Inputs[1], RightScratch)
                                         : llvm::ArrayRef<uint64_t>{};
        // AND with a small scalar mask bounds an otherwise unknown value.
        // Enumerate *all* submasks, including values whose target overlaps a
        // different instruction stream. Never filter a value by plausibility.
        if (Op.Opcode == NdOp::INT_AND && Op.NumInputs == 2 &&
            Op.Inputs[0].Size == Out.Size && Op.Inputs[1].Size == Out.Size &&
            (A.empty() || C.empty())) {
          const auto Masks = A.empty() ? C : A;
          if (Masks.size() == 1 &&
              std::popcount(Masks.front()) <= std::countr_zero(MaxValues)) {
            const uint64_t Mask = Masks.front();
            uint64_t V = Mask;
            do {
              Result.push_back(V);
              V = (V - 1) & Mask;
            } while (V != Mask);
          }
        } else if (!A.empty() && (Op.NumInputs == 1 || !C.empty()) &&
                   A.size() * std::max(size_t{1}, C.size()) <=
                       limits::kMaxScalarValueProduct) {
          // Keep the scalar evaluator as the sole width/operation owner.
          // The two literal slots are independent even for identical input
          // registers. Only their bits change across the Cartesian product.
          LowOp Constant = Op;
          Constant.Inputs[0] = NdVar::cst(0, Op.Inputs[0].Size);
          if (Op.NumInputs == 2)
            Constant.Inputs[1] = NdVar::cst(0, Op.Inputs[1].Size);
          const uint64_t Zero = 0;
          const auto Right = C.empty() ? llvm::ArrayRef<uint64_t>(Zero) : C;
          Result.reserve(A.size() * Right.size());
          for (uint64_t L : A) {
            Constant.Inputs[0].Offset = L;
            for (uint64_t R : Right) {
              if (!Spend(1))
                return {};
              if (Op.NumInputs == 2)
                Constant.Inputs[1].Offset = R;
              auto Value =
                  lowScalarConstantResult(Constant, [](const NdVar &V) {
                    return V.isConst() ? std::optional<uint64_t>{V.Offset}
                                       : std::nullopt;
                  });
              if (!Value) {
                Result.clear();
                goto Unresolved;
              }
              Result.push_back(*Value);
            }
          }
        }
      }
    Unresolved:
      canonicalize(Result);
      if (Result.size() > MaxValues)
        Result.clear();
      if (!Spend(1 + (Out.isTemp() ? Temps.size() : Registers.size()) +
                 Result.size()))
        return {};
      State &Written = Out.isTemp() ? Temps : Registers;
      if (Out.Offset > UINT64_MAX - Out.Size) {
        Written.clear();
        continue;
      }
      // Temporary byte intervals overlap just like register intervals. A
      // partial write cannot leave a stale full-width scalar fact behind.
      for (auto I = Written.begin(); I != Written.end();)
        if (I->first.first < Out.Offset + Out.Size &&
            Out.Offset < I->first.first + I->first.second)
          I = Written.erase(I);
        else
          ++I;
      if (!Result.empty())
        Written[{Out.Offset, Out.Size}] = std::move(Result);
    }
    for (int Succ : Blocks[B].Succs) {
      const auto Found = Ids.find(Succ);
      if (!Spend(1 + Registers.size()) || Found == Ids.end())
        return {};
      auto &Entry = Entries[Found->second];
      if (!Entry) {
        Entry = Registers;
        Queue(Found->second);
        continue;
      }
      // Meet exact slices symmetrically. An existing entry can only lose
      // a slot or gain values. Leave unchanged covers in place on backedges.
      bool Changed = false;
      for (auto I = Entry->begin(); I != Entry->end();) {
        const auto At = Registers.find(I->first);
        if (At == Registers.end()) {
          I = Entry->erase(I);
          Changed = true;
          continue;
        }
        Values &Known = I->second;
        const Values &Incoming = At->second;
        if (!Spend(Known.size() + Incoming.size()))
          return {};
        if (std::includes(Known.begin(), Known.end(), Incoming.begin(),
                          Incoming.end())) {
          ++I;
          continue;
        }
        Values Merged;
        Merged.reserve(Known.size() + Incoming.size());
        std::set_union(Known.begin(), Known.end(), Incoming.begin(),
                       Incoming.end(), std::back_inserter(Merged));
        Changed = true;
        if (Merged.size() > MaxValues)
          I = Entry->erase(I);
        else {
          Known = std::move(Merged);
          ++I;
        }
      }
      if (Changed)
        Queue(Found->second);
    }
  }
  if (!EntryQueries.empty())
    for (size_t B = 0; B < Blocks.size(); ++B) {
      if (!Spend(1))
        return {};
      const auto Found = EntryQueries.find(&Blocks[B]);
      if (Found == EntryQueries.end() || !Entries[B])
        continue;
      for (const auto &Register : Found->second) {
        if (!Spend(1))
          return {};
        if (!Register.isReg())
          continue;
        Values Scratch;
        const auto Cover = readRegister(*Entries[B], Register, Scratch);
        if (!Spend(Cover.size()))
          return {};
        if (!Cover.empty())
          ValuesAt.Entries[&Blocks[B]].emplace_back(Register, Cover.vec());
      }
    }
  return ValuesAt;
}

std::optional<std::vector<uint8_t>> scalarFunctionRoots(const LowFunc &Function,
                                                        size_t *Remaining) {
  if (Remaining && Function.Blocks.size() > *Remaining) {
    *Remaining = 0;
    return {};
  }
  if (Remaining)
    *Remaining -= Function.Blocks.size();
  std::vector<uint8_t> Roots(Function.Blocks.size());
  for (size_t B = 0; B < Function.Blocks.size(); ++B) {
    const auto &Block = Function.Blocks[B];
    Roots[B] = Block.StartAddr == Function.Entry || Block.Preds.empty() ||
               !Block.ExceptionalPreds.empty() ||
               Function.ModuleAnalysisRoots.count(Block.StartAddr) ||
               Function.OrdinaryModuleAnalysisRoots.count(Block.StartAddr);
  }
  return Roots;
}
} // namespace

std::optional<LowScalarEntryValues> finiteScalarBlockEntryValues(
    const LowFunc &Function, const LowScalarEntryQueries &Queries,
    size_t *Remaining, const LowScalarCallEffects *Calls) {
  if (!Function.hasCompleteLiftCoverage() ||
      !Function.UnsafeIndirectBranchAddresses.empty())
    return {};
  const auto Roots = scalarFunctionRoots(Function, Remaining);
  if (!Roots)
    return {};
  // Entry observations request numeric bits, including page bases awaiting
  // arithmetic completion. They grant no pointer or code identity. Branch
  // and call-operand consumers retain their original provenance restriction.
  auto Values = finiteOperandValues(Function.Blocks, *Roots, {}, Remaining,
                                    Queries, true, Calls);
  return Values ? std::optional(std::move(Values->Entries)) : std::nullopt;
}

std::optional<LowScalarEntryCandidates>
conditionalScalarEntryCandidates(const LowFunc &Function,
                                 const LowScalarEntryQueries &Queries) {
  if (!Function.hasCompleteLiftCoverage() ||
      !Function.UnsafeIndirectBranchAddresses.empty())
    return {};
  const auto Roots = scalarFunctionRoots(Function, nullptr);
  auto Values =
      finiteOperandValues(Function.Blocks, *Roots, {}, nullptr, Queries, true,
                          nullptr, CallTransfer::DisplayCandidate);
  return Values ? std::optional<LowScalarEntryCandidates>{{std::move(
                      Values->Entries)}}
                : std::nullopt;
}

std::optional<LowScalarOperandValues> finiteScalarOperandValues(
    CallRegisterBodyView Function, const LowScalarOperandQueries &Queries,
    size_t &Remaining, const LowScalarCallEffects *Calls) {
  if (!Function.Complete || Function.UnsafeIndirectBranches ||
      Function.HasIndependentRoots)
    return {};
  std::vector<uint8_t> Roots(Function.Blocks.size());
  for (size_t B = 0; B != Function.Blocks.size(); ++B)
    Roots[B] = B == 0 || Function.Blocks[B].Preds.empty() ||
               !Function.Blocks[B].ExceptionalPreds.empty();
  auto Values = finiteOperandValues(Function.Blocks, Roots, Queries, &Remaining,
                                    {}, false, Calls);
  return Values ? std::optional(std::move(Values->Operands)) : std::nullopt;
}

std::optional<std::map<va_t, std::vector<va_t>>>
finiteScalarBranchTargets(const LowFunc &Function, size_t &Remaining) {
  const auto Roots = scalarFunctionRoots(Function, &Remaining);
  if (!Roots)
    return {};
  std::set<va_t> BranchOccurrences;
  LowScalarOperandQueries Queries;
  for (size_t B = 0; B != Function.Blocks.size(); ++B) {
    const auto &Block = Function.Blocks[B];
    for (const LowOp &Op : Block.Ops) {
      if (!Remaining)
        return {};
      --Remaining;
      // An x87 normalization can clone a branch into state-specific blocks.
      // Such occurrences require their own joint target owner.
      if (Op.Opcode == NdOp::INDIR_BR) {
        if (!BranchOccurrences.insert(Op.Addr).second)
          return {};
        if (Op.NumInputs == 1)
          Queries.emplace(&Op, std::vector<unsigned>{0});
      }
    }
  }
  const auto Values =
      finiteOperandValues(Function.Blocks, *Roots, Queries, &Remaining);
  if (!Values)
    return {};
  std::map<va_t, std::vector<va_t>> Targets;
  for (const auto &[Query, Cover] : Values->Operands)
    Targets.emplace(Query.first->Addr, Cover);
  return Targets;
}

} // namespace neverd
