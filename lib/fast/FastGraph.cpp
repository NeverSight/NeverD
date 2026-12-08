//===- FastGraph.cpp - Blocks of an explored function ---------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Block formation for the fast route.
///
//===----------------------------------------------------------------------===//

#include "FastGraph.h"

#include <algorithm>

using namespace neverd;
using namespace neverd::fast;

namespace {

/// The index of the instruction at \p Address, or UINT32_MAX.
uint32_t indexOf(const std::vector<ExploredInstruction> &Instructions,
                 va_t Address) {
  const auto It = std::lower_bound(
      Instructions.begin(), Instructions.end(), Address,
      [](const ExploredInstruction &I, va_t A) { return I.Address < A; });
  if (It == Instructions.end() || It->Address != Address)
    return UINT32_MAX;
  return static_cast<uint32_t>(It - Instructions.begin());
}

/// Whether control can pass from \p I to the instruction after it.
bool fallsThrough(const ExploredInstruction &I) {
  if (I.CallNeverReturns || I.FallsIntoEntry)
    return false;
  return I.Leaves == Transfer::None || I.Leaves == Transfer::ConditionalJump;
}

} // namespace

void FunctionGraph::build(
    const ExploredFunction &Function,
    llvm::ArrayRef<std::pair<va_t, std::vector<va_t>>> CaseTargets) {
  const std::vector<ExploredInstruction> &Instructions = Function.Instructions;
  const uint32_t N = static_cast<uint32_t>(Instructions.size());
  Blocks.clear();
  Preds.clear();
  Cases.clear();
  Order.clear();
  Entry = NoBlock;
  if (N == 0)
    return;

  Leader.assign(N, 0);
  auto Mark = [&](va_t Address) {
    if (const uint32_t I = indexOf(Instructions, Address); I != UINT32_MAX)
      Leader[I] = 1;
  };
  Leader[0] = 1;
  Mark(Function.Entry);
  for (va_t Address : Function.ExceptionEntries)
    Mark(Address);
  for (const auto &[Jump, Targets] : CaseTargets)
    for (va_t Target : Targets)
      Mark(Target);
  for (uint32_t I = 0; I < N; ++I) {
    const ExploredInstruction &Insn = Instructions[I];
    const bool Jumps = Insn.Leaves == Transfer::Jump ||
                       Insn.Leaves == Transfer::ConditionalJump;
    if (Jumps && !Insn.LeavesFunction)
      Mark(Insn.Target);
    // Whatever follows an instruction that can send control elsewhere, or
    // does not adjoin the next one, starts a block.
    if (I + 1 < N && (Insn.Leaves != Transfer::None || Insn.CallNeverReturns ||
                      Insn.FallsIntoEntry ||
                      Insn.Address + Insn.Size != Instructions[I + 1].Address))
      Leader[I + 1] = 1;
  }

  BlockOf.assign(N, NoBlock);
  for (uint32_t I = 0; I < N;) {
    Block B;
    B.First = I;
    const uint32_t Id = static_cast<uint32_t>(Blocks.size());
    do
      BlockOf[I++] = Id;
    while (I < N && !Leader[I]);
    B.Count = I - B.First;
    Blocks.push_back(B);
  }
  auto BlockAt = [&](va_t Address) {
    const uint32_t I = indexOf(Instructions, Address);
    return I == UINT32_MAX ? NoBlock : BlockOf[I];
  };

  Entry = BlockAt(Function.Entry);
  for (va_t Address : Function.ExceptionEntries)
    if (const uint32_t B = BlockAt(Address); B != NoBlock)
      Blocks[B].ExceptionEntry = true;
  for (const ExploredFunction::LandingRange &Range : Function.LandingRanges)
    if (const uint32_t B = BlockAt(Range.Pad);
        B != NoBlock && Blocks[B].ExceptionEntry)
      Blocks[B].LandingPad = true;
  for (Block &B : Blocks) {
    const uint32_t LastIndex = B.First + B.Count - 1;
    const ExploredInstruction &Last = Instructions[LastIndex];
    const bool Jumps = Last.Leaves == Transfer::Jump ||
                       Last.Leaves == Transfer::ConditionalJump;
    if (Jumps && !Last.LeavesFunction)
      B.Taken = BlockAt(Last.Target);
    if (fallsThrough(Last) && LastIndex + 1 < N &&
        Last.Address + Last.Size == Instructions[LastIndex + 1].Address)
      B.Next = BlockOf[LastIndex + 1];
    if (Last.Leaves == Transfer::IndirectJump)
      for (const auto &[Jump, Targets] : CaseTargets)
        if (Jump == Last.Address) {
          B.FirstCase = static_cast<uint32_t>(Cases.size());
          for (va_t Target : Targets)
            if (const uint32_t Case = BlockAt(Target); Case != NoBlock)
              Cases.push_back(Case);
          B.CaseCount = static_cast<uint32_t>(Cases.size()) - B.FirstCase;
          break;
        }
  }

  // Predecessors, one entry for each edge.
  for (const Block &B : Blocks)
    forEachSuccessor(B, [&](uint32_t S) { ++Blocks[S].PredCount; });
  uint32_t Total = 0;
  for (Block &B : Blocks) {
    B.FirstPred = Total;
    Total += B.PredCount;
    B.PredCount = 0;
  }
  Preds.assign(Total, NoBlock);
  for (uint32_t Id = 0; Id < Blocks.size(); ++Id)
    forEachSuccessor(Blocks[Id], [&](uint32_t S) {
      Block &To = Blocks[S];
      Preds[To.FirstPred + To.PredCount++] = Id;
    });

  // Reverse post-order by an explicit stack: post-order first, then
  // reversed in place for each root.
  Cursor.assign(Blocks.size(), 0);
  auto Walk = [&](uint32_t Root) {
    if (Root == NoBlock || Blocks[Root].OrderIndex != NoBlock)
      return;
    const size_t Begin = Order.size();
    Stack.clear();
    Stack.push_back(Root);
    Blocks[Root].OrderIndex = 0;
    while (!Stack.empty()) {
      const uint32_t Id = Stack.back();
      const Block &B = Blocks[Id];
      const uint32_t Successors =
          (B.Taken != NoBlock) + (B.Next != NoBlock) + B.CaseCount;
      bool Pushed = false;
      while (Cursor[Id] < Successors) {
        // The cases first and the fall-through last: what a walk visits
        // last comes first in the reversed order, right after its block.
        const uint32_t K = Cursor[Id]++;
        uint32_t S;
        if (K < B.CaseCount)
          S = Cases[B.FirstCase + K];
        else if (B.Taken != NoBlock && K == B.CaseCount)
          S = B.Taken;
        else
          S = B.Next;
        if (Blocks[S].OrderIndex == NoBlock) {
          Blocks[S].OrderIndex = 0;
          Stack.push_back(S);
          Pushed = true;
          break;
        }
      }
      if (!Pushed) {
        Order.push_back(Id);
        Stack.pop_back();
      }
    }
    std::reverse(Order.begin() + Begin, Order.end());
  };
  Walk(Entry);
  for (uint32_t Id = 0; Id < Blocks.size(); ++Id)
    if (Blocks[Id].ExceptionEntry)
      Walk(Id);
  for (uint32_t I = 0; I < Order.size(); ++I)
    Blocks[Order[I]].OrderIndex = I;

  // Dominators, by the iteration of Cooper, Harvey and Kennedy over the
  // reverse post-order. The roots hang off one root that is no block; a
  // block whose nearest common dominator with a predecessor is that root
  // has no dominator either.
  constexpr uint32_t Unset = NoBlock - 1;
  for (uint32_t Id : Order)
    Blocks[Id].Dominator = Unset;
  auto IsRoot = [&](uint32_t Id) {
    return Id == Entry || Blocks[Id].ExceptionEntry;
  };
  auto Intersect = [&](uint32_t A, uint32_t B) {
    while (A != B) {
      if (A == NoBlock || B == NoBlock)
        return NoBlock;
      while (A != NoBlock && B != NoBlock &&
             Blocks[A].OrderIndex > Blocks[B].OrderIndex)
        A = Blocks[A].Dominator;
      while (A != NoBlock && B != NoBlock &&
             Blocks[B].OrderIndex > Blocks[A].OrderIndex)
        B = Blocks[B].Dominator;
    }
    return A;
  };
  for (bool Changed = true; Changed;) {
    Changed = false;
    for (uint32_t Id : Order) {
      uint32_t New = Unset;
      if (IsRoot(Id)) {
        New = NoBlock;
      } else {
        for (uint32_t Pred : preds(Blocks[Id])) {
          if (Blocks[Pred].OrderIndex == NoBlock ||
              Blocks[Pred].Dominator == Unset)
            continue;
          New = New == Unset ? Pred : Intersect(New, Pred);
        }
        if (New == Unset)
          New = NoBlock;
      }
      if (New != Blocks[Id].Dominator) {
        Blocks[Id].Dominator = New;
        Changed = true;
      }
    }
  }
}
