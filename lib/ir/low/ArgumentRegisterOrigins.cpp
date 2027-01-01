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

/// Meet over the ordinary edges from the entry. A missing input means no
/// known path yet. Notify visitors only after all loop edges have settled.
template <class State, class Transfer, class Merge>
std::vector<std::optional<State>>
blockInputs(llvm::ArrayRef<RegisterBlock> Blocks, const State &Entry,
            const Transfer &Run, const Merge &Combine) {
  std::vector<std::optional<State>> In(Blocks.size());
  if (Blocks.empty())
    return In;
  In.front() = Entry;
  std::deque<size_t> Work{0};
  std::vector<bool> Queued(Blocks.size(), false);
  Queued.front() = true;
  while (!Work.empty()) {
    const size_t B = Work.front();
    Work.pop_front();
    Queued[B] = false;
    const auto Out = Run(Blocks[B], *In[B], /*Tell=*/false);
    if (!Out)
      continue;
    for (const size_t Succ : Blocks[B].Succs) {
      if (Succ >= Blocks.size())
        continue;
      auto &Next = In[Succ];
      if (!Next)
        Next = *Out;
      else if (!Combine(*Next, *Out))
        continue;
      if (!Queued[Succ]) {
        Queued[Succ] = true;
        Work.push_back(Succ);
      }
    }
  }
  return In;
}

} // namespace

void visitWholeRegisterSetups(
    const LocalRegisterEffect &Effect,
    llvm::function_ref<void(const RegisterStep &, GPRFamilyMask)> Visit) {
  const auto Run = [&](const RegisterBlock &Block, GPRFamilyMask Set,
                       bool Tell) -> std::optional<GPRFamilyMask> {
    for (const RegisterStep &Step : Block.Steps) {
      if (Tell && Step.Callee != InvalidVA)
        Visit(Step, Set);
      if (leaves(Step))
        return std::nullopt;
      if (isCall(Step))
        Set = 0;
      else
        Set |= Step.Kills;
    }
    return Set;
  };
  const auto &Blocks = Effect.Blocks;
  std::vector<std::optional<GPRFamilyMask>> In;
  if (Blocks.size() > 1 && canTraceRegisterSetups(Effect))
    In = blockInputs(Blocks, GPRFamilyMask{0}, Run,
                     [](GPRFamilyMask &Set, GPRFamilyMask Other) {
                       const auto Before = Set;
                       Set &= Other;
                       return Before != Set;
                     });
  // Retain calls outside the ordinary entry graph as evidence too.
  for (size_t B = 0; B < Blocks.size(); ++B)
    Run(Blocks[B], In.empty() ? 0 : In[B].value_or(0), /*Tell=*/true);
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
  const auto Combine = [](ArgumentOrigins &S, const ArgumentOrigins &Other) {
    bool Changed = false;
    for (size_t K = 0; K < S.size(); ++K) {
      Changed |= (Other[K] & ~S[K]) != 0;
      S[K] |= Other[K];
    }
    return Changed;
  };
  const auto In = blockInputs(
      Blocks, ArgumentOrigins(Families.size(), EntryValue), Run, Combine);
  for (size_t B = 0; B < Blocks.size(); ++B)
    if (In[B])
      Run(Blocks[B], *In[B], /*Tell=*/true);
}

} // namespace neverd
