//===- ArgumentRegisterOrigins.cpp - What calls are entered with ----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "ArgumentRegisterOrigins.h"

#include <deque>
#include <optional>

namespace neverd {

namespace {

bool isCall(const RegisterStep &Step) {
  return Step.Callee != InvalidVA || Step.UnknownCall || Step.UnknownTailCall ||
         Step.FixedArguments || Step.ImportCallee != InvalidVA;
}

/// Whether the routine ends with \p Step.
bool leaves(const RegisterStep &Step) {
  return Step.Exits || Step.TailCallee || Step.UnknownTailCall ||
         Step.FixedTailCall;
}

} // namespace

void visitWholeRegisterSetups(
    llvm::ArrayRef<RegisterBlock> Blocks,
    llvm::function_ref<void(const RegisterStep &, GPRFamilyMask)> Visit) {
  for (const RegisterBlock &Block : Blocks) {
    GPRFamilyMask Set = 0;
    for (const RegisterStep &Step : Block.Steps) {
      if (Step.Callee != InvalidVA)
        Visit(Step, Set);
      if (leaves(Step))
        break;
      if (isCall(Step))
        Set = 0;
      else
        Set |= Step.Kills;
    }
  }
}

void visitArgumentOrigins(
    const std::vector<RegisterBlock> &Blocks, llvm::ArrayRef<unsigned> Families,
    llvm::function_ref<GPRFamilyMask(const RegisterStep &)> Changes,
    llvm::function_ref<void(const RegisterStep &, const ArgumentOrigins &)>
        Visit) {
  if (Blocks.empty())
    return;
  // Runs one block from origins S; those after it, or none where the way ends.
  const auto Run = [&](const RegisterBlock &Block, ArgumentOrigins S,
                       bool Tell) -> std::optional<ArgumentOrigins> {
    for (const RegisterStep &Step : Block.Steps) {
      if (Tell)
        Visit(Step, S);
      if (leaves(Step))
        return std::nullopt;
      const GPRFamilyMask Changed = isCall(Step) ? Changes(Step) : 0;
      for (size_t K = 0; K < Families.size(); ++K) {
        if ((Changed >> Families[K]) & 1)
          S[K] = CallLeftover;
        if (((Step.Kills >> Families[K]) & 1) || Step.LowWrites[Families[K]])
          S[K] = SetValue;
      }
    }
    return S;
  };
  // The origins at the start of each block, to their fixed point.
  std::vector<std::optional<ArgumentOrigins>> In(Blocks.size());
  In.front() = ArgumentOrigins(Families.size(), EntryValue);
  std::deque<size_t> Work{0};
  std::vector<bool> Queued(Blocks.size(), false);
  Queued.front() = true;
  while (!Work.empty()) {
    const size_t B = Work.front();
    Work.pop_front();
    Queued[B] = false;
    const std::optional<ArgumentOrigins> Out =
        Run(Blocks[B], *In[B], /*Tell=*/false);
    if (!Out)
      continue;
    for (const size_t Succ : Blocks[B].Succs) {
      if (Succ >= Blocks.size())
        continue;
      std::optional<ArgumentOrigins> &Next = In[Succ];
      bool Changed = !Next;
      if (!Next)
        Next = *Out;
      for (size_t K = 0; K < Families.size(); ++K) {
        Changed |= ((*Out)[K] & ~(*Next)[K]) != 0;
        (*Next)[K] |= (*Out)[K];
      }
      if (Changed && !Queued[Succ]) {
        Queued[Succ] = true;
        Work.push_back(Succ);
      }
    }
  }
  for (size_t B = 0; B < Blocks.size(); ++B)
    if (In[B])
      Run(Blocks[B], *In[B], /*Tell=*/true);
}

} // namespace neverd
