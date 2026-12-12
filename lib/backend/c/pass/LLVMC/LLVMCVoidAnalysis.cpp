//===- LLVMCVoidAnalysis.cpp - Void return analysis -------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Void-return inference and dead-chain propagation for the LLVM-route
/// C emitter.
///
//===----------------------------------------------------------------------===//

#include "LLVMCFrameAliases.h"

#include "neverd/backend/LLVMValueProvenance.h"
#include "neverd/backend/c/pass/LLVMC/LLVMCPasses.h"

#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/IntrinsicInst.h"

namespace neverd {

bool analyzeVoidReturn(const LLVMCAnalysisState &State, llvm::Function &Fn) {
  // Whether the function returns a value is settled on MedIR, for both C
  // backends (settleReturnContracts): this IR folds the undefined register a
  // function hands back to the same constant as a deliberate zero, and a
  // callee's result handed back is a value unless that callee returns none.
  (void)State;
  return Fn.getReturnType()->isVoidTy() ||
         llvm_value_provenance::returnsNoValue(Fn);
}

void analyzeVoidDeadChain(LLVMCAnalysisState &State, llvm::Function &Fn) {
  if (Fn.getReturnType()->isVoidTy())
    return;

  // A machine return can be the only consumer of a loop-carried register.
  // Find its removable slice first: waiting for every user to be dead
  // before visiting a PHI would keep the whole cycle, including edge
  // copies that read unspecified bytes. Calls and effects are never in it.
  using Inst = const llvm::Instruction *;
  llvm::SmallPtrSet<Inst, 32> Dead;
  llvm::SmallVector<Inst, 32> Work;
  auto collect = [&](const llvm::Value *V) {
    if (auto *I = llvm::dyn_cast_if_present<llvm::Instruction>(V))
      if (llvmc::canDropDeadFrameValue(*I) && Dead.insert(I).second)
        Work.push_back(I);
  };
  for (const auto &BB : Fn)
    if (auto *Ret = llvm::dyn_cast<llvm::ReturnInst>(BB.getTerminator()))
      collect(Ret->getReturnValue());
  if (Work.empty())
    return;
  const auto inputs = [&](Inst I, auto visit) {
    for (const auto &Op : I->operands())
      visit(Op.get());
    // A forwarded read also consumes what will actually be printed.
    if (const auto It = State.ForwardedLoads.find(I);
        It != State.ForwardedLoads.end())
      visit(It->second);
  };
  while (!Work.empty())
    inputs(Work.pop_back_val(), collect);

  // Every use outside the slice (except an omitted return or dead store)
  // keeps its producers live. Walk backwards once, including around PHIs.
  for (Inst I : Dead)
    if (llvm::any_of(I->users(), [&](const llvm::User *U) {
          const auto *User = llvm::dyn_cast<llvm::Instruction>(U);
          return !User ||
                 (!llvm::isa<llvm::ReturnInst>(User) && !Dead.contains(User) &&
                  !State.DeadFrameStores.count(User));
        }))
      Work.push_back(I);
  const auto keep = [&](const llvm::Value *V) {
    if (const auto *I = llvm::dyn_cast_if_present<llvm::Instruction>(V))
      if (Dead.erase(I))
        Work.push_back(I);
  };
  for (Inst I : Work)
    Dead.erase(I);
  // A forwarded load can itself be elided. Its replacement is still
  // printed at live uses, even if the load is in DeadFrameStores.
  for (const auto &[Read, Value] : State.ForwardedLoads)
    if (const auto *I = llvm::dyn_cast<llvm::Instruction>(Read);
        !I || !Dead.contains(I))
      keep(Value);
  while (!Work.empty())
    inputs(Work.pop_back_val(), keep);
  State.DeadFrameStores.insert(Dead.begin(), Dead.end());
}

} // namespace neverd
