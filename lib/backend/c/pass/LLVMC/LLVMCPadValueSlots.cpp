//===- LLVMCPadValueSlots.cpp - Exception pad values in slots ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// A PHI of an exception pad takes the value of the edge the unwind came
/// along: the invoke that raised, the inner dispatch that declined, or the
/// cleanup that ended. C has no such edge, and its `__except` or `__finally`
/// reads what the protected code last wrote, so LLVM C printed such a PHI as
/// a variable no statement assigned. Code generation meets the same problem
/// in WinEH preparation, which gives each funclet PHI a stack slot: each edge
/// stores its value where it leaves, and each use loads the slot. This does
/// the same on the private source clone. The accesses are volatile, so that
/// a C compiler keeps each store before the call or fault that may raise. A
/// landing pad, which LLVM C prints as code no C path reaches, keeps its PHIs.
//===----------------------------------------------------------------------===//

#include "LLVMCPadValueSlots.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"

#include <utility>
#include <vector>

namespace neverd::llvmc {
namespace {

/// A value one edge into a pad stores, right before \p At.
struct EdgeStore {
  llvm::Value *Value;
  llvm::Instruction *At;
};

/// Adds to \p Stores where the edge \p From -> \p To stores \p Value: before
/// the invoke that unwinds along it, before the cleanup return that ends
/// along it, or, for a dispatch that declines along it, on each edge into
/// that dispatch, with the value that edge carries. False when the edge
/// leaves otherwise.
bool placeEdge(llvm::BasicBlock *From, llvm::BasicBlock *To, llvm::Value *Value,
               std::vector<EdgeStore> &Stores,
               llvm::SmallPtrSetImpl<llvm::BasicBlock *> &Declining) {
  llvm::Instruction *Term = From->getTerminator();
  if (auto *Invoke = llvm::dyn_cast<llvm::InvokeInst>(Term)) {
    if (Invoke->getUnwindDest() != To || Invoke->getNormalDest() == To)
      return false;
    Stores.push_back({Value, Invoke});
    return true;
  }
  if (auto *Return = llvm::dyn_cast<llvm::CleanupReturnInst>(Term)) {
    if (Return->getUnwindDest() != To)
      return false;
    Stores.push_back({Value, Return});
    return true;
  }
  auto *Switch = llvm::dyn_cast<llvm::CatchSwitchInst>(Term);
  if (!Switch || Switch->getUnwindDest() != To ||
      !Declining.insert(From).second)
    return false;
  // A dispatch block holds only PHIs and the dispatch: what it passes on is
  // a value from before it, or one of its PHIs, which each edge sets.
  auto *Carried = llvm::dyn_cast<llvm::PHINode>(Value);
  if (Carried && Carried->getParent() != From)
    Carried = nullptr;
  for (llvm::BasicBlock *Into : llvm::predecessors(From))
    if (!placeEdge(Into, From,
                   Carried ? Carried->getIncomingValueForBlock(Into) : Value,
                   Stores, Declining))
      return false;
  Declining.erase(From);
  return true;
}

bool hasScalarSlotType(const llvm::Type *Type) {
  return Type->isIntegerTy() || Type->isPointerTy() ||
         Type->isFloatingPointTy();
}

} // namespace

std::optional<std::string> slotExceptionPadValues(llvm::Function &Function) {
  std::vector<std::pair<llvm::PHINode *, std::vector<EdgeStore>>> Plans;
  llvm::SmallPtrSet<llvm::PHINode *, 8> PadPhis;
  for (llvm::BasicBlock &Block : Function) {
    // A landing pad prints as code no C path reaches; its PHIs stay.
    if (!Block.isEHPad() || Block.isLandingPad())
      continue;
    for (llvm::PHINode &Phi : Block.phis()) {
      if (!hasScalarSlotType(Phi.getType()))
        return std::string("an exception pad value has no scalar C type");
      std::vector<EdgeStore> Stores;
      llvm::SmallPtrSet<llvm::BasicBlock *, 4> Declining;
      for (unsigned I = 0; I < Phi.getNumIncomingValues(); ++I)
        if (!placeEdge(Phi.getIncomingBlock(I), &Block, Phi.getIncomingValue(I),
                       Stores, Declining))
          return std::string("an exception pad value enters along an edge "
                             "C states no place for");
      Plans.emplace_back(&Phi, std::move(Stores));
      PadPhis.insert(&Phi);
    }
  }
  if (Plans.empty())
    return std::nullopt;
  // A use loads the slot right before it, or for a PHI at the end of its
  // edge. Nothing stands before a pad, and a dispatch block holds nothing but
  // its dispatch.
  for (const auto &[Phi, Stores] : Plans)
    for (const llvm::Use &Use : Phi->uses()) {
      const auto *User = llvm::cast<llvm::Instruction>(Use.getUser());
      const auto *Into = llvm::dyn_cast<llvm::PHINode>(User);
      if (Into && PadPhis.contains(Into))
        continue;
      if (Into ? Into->getIncomingBlock(Use)->getTerminator()->isEHPad()
               : User->isEHPad())
        return std::string("an exception pad value is used where C states no "
                           "place to read it");
    }

  // Everything is checked: nothing below can fail.
  llvm::BasicBlock &Entry = Function.getEntryBlock();
  llvm::Instruction *SlotAt = &*Entry.getFirstInsertionPt();
  std::vector<std::pair<llvm::PHINode *, llvm::AllocaInst *>> Slots;
  for (auto &[Phi, Stores] : Plans) {
    auto *Slot = new llvm::AllocaInst(
        Phi->getType(), Function.getDataLayout().getAllocaAddrSpace(), nullptr,
        Phi->getName() + ".slot", SlotAt->getIterator());
    // A slot holds a value on every path, as an undefined edge value may.
    new llvm::StoreInst(llvm::Constant::getNullValue(Phi->getType()), Slot,
                        /*isVolatile=*/true, SlotAt->getIterator());
    for (const EdgeStore &Store : Stores)
      if (!llvm::isa<llvm::UndefValue>(Store.Value))
        new llvm::StoreInst(Store.Value, Slot, /*isVolatile=*/true,
                            Store.At->getIterator());
    Slots.emplace_back(Phi, Slot);
  }
  for (auto &[Phi, Slot] : Slots) {
    llvm::SmallVector<llvm::Use *, 8> Uses;
    for (llvm::Use &Use : Phi->uses())
      if (!PadPhis.contains(llvm::dyn_cast<llvm::PHINode>(Use.getUser())))
        Uses.push_back(&Use);
    for (llvm::Use *Use : Uses) {
      auto *User = llvm::cast<llvm::Instruction>(Use->getUser());
      llvm::Instruction *At = User;
      if (auto *Into = llvm::dyn_cast<llvm::PHINode>(User))
        At = Into->getIncomingBlock(*Use)->getTerminator();
      auto *Load =
          new llvm::LoadInst(Phi->getType(), Slot, Phi->getName() + ".value",
                             /*isVolatile=*/true, At->getIterator());
      Use->set(Load);
    }
  }
  for (auto &[Phi, Slot] : Slots)
    Phi->replaceAllUsesWith(llvm::PoisonValue::get(Phi->getType()));
  for (auto &[Phi, Slot] : Slots)
    Phi->eraseFromParent();
  return std::nullopt;
}

} // namespace neverd::llvmc
