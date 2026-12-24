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
///
/// Machine state that was not recovered (LLVMSourceUnknownValue.h) is no value
/// to store: C reports it where it is used, and the pad may never use it. A
/// second slot then says whether the first holds a value, and each use chooses
/// by it.
//===----------------------------------------------------------------------===//

#include "LLVMCPadValueSlots.h"

#include "neverd/backend/LLVMSourceUnknownValue.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/CFG.h"
#include "llvm/IR/Constants.h"
#include "llvm/IR/DataLayout.h"
#include "llvm/IR/Function.h"
#include "llvm/IR/IRBuilder.h"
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

/// The two slots of a pad value. \p Known is null where every edge carries a
/// value.
struct PadSlot {
  llvm::AllocaInst *Value = nullptr;
  llvm::AllocaInst *Known = nullptr;
};

/// Whether \p Value can be missing machine state: the marker for it, or a
/// join, a choice or a cast of one.
bool mayBeMissing(const llvm::Value *Value) {
  llvm::SmallVector<const llvm::Value *, 8> Work{Value};
  llvm::SmallPtrSet<const llvm::Value *, 8> Seen;
  while (!Work.empty()) {
    const llvm::Value *V = Work.pop_back_val();
    if (!Seen.insert(V).second)
      continue;
    if (llvm_source_unknown::isValue(V))
      return true;
    if (const auto *Phi = llvm::dyn_cast<llvm::PHINode>(V))
      Work.append(Phi->value_op_begin(), Phi->value_op_end());
    else if (const auto *Select = llvm::dyn_cast<llvm::SelectInst>(V))
      Work.append({Select->getTrueValue(), Select->getFalseValue()});
    else if (const auto *Cast = llvm::dyn_cast<llvm::CastInst>(V))
      Work.push_back(Cast->getOperand(0));
  }
  return false;
}

/// Missing machine state as a value of the scalar \p Type.
llvm::Value *missingValue(llvm::IRBuilder<> &B, llvm::Type *Type) {
  const llvm::DataLayout &Layout = B.GetInsertBlock()->getDataLayout();
  auto *Bits = B.getIntNTy(Layout.getTypeSizeInBits(Type).getFixedValue());
  return B.CreateBitOrPointerCast(llvm_source_unknown::create(B, Bits), Type);
}

/// Says on each path whether a value is one or missing machine state.
class KnownValues {
public:
  explicit KnownValues(
      const llvm::DenseMap<const llvm::Value *, PadSlot> &PadSlots)
      : PadSlots(PadSlots) {}

  /// The i1 that holds right before \p At where \p Value is a value.
  llvm::Value *at(llvm::Value *Value, llvm::Instruction *At) {
    auto &Context = Value->getContext();
    if (llvm_source_unknown::isValue(Value))
      return llvm::ConstantInt::getFalse(Context);
    if (!mayBeMissing(Value))
      return llvm::ConstantInt::getTrue(Context);
    llvm::IRBuilder<> B(At);
    if (const auto Slot = PadSlots.find(Value); Slot != PadSlots.end())
      return B.CreateLoad(B.getInt1Ty(), Slot->second.Known,
                          /*isVolatile=*/true, Value->getName() + ".known");
    if (auto *Cast = llvm::dyn_cast<llvm::CastInst>(Value))
      return at(Cast->getOperand(0), At);
    if (llvm::Value *Made = Instructions.lookup(Value))
      return Made;
    if (auto *Select = llvm::dyn_cast<llvm::SelectInst>(Value)) {
      B.SetInsertPoint(Select);
      llvm::Value *True = at(Select->getTrueValue(), Select);
      llvm::Value *False = at(Select->getFalseValue(), Select);
      return Instructions[Value] =
                 B.CreateSelect(Select->getCondition(), True, False,
                                Value->getName() + ".known");
    }
    auto *Phi = llvm::cast<llvm::PHINode>(Value);
    B.SetInsertPoint(Phi);
    auto *Join = B.CreatePHI(B.getInt1Ty(), Phi->getNumIncomingValues(),
                             Value->getName() + ".known");
    // A loop reaches the join again on the way around it.
    Instructions[Value] = Join;
    for (unsigned I = 0; I < Phi->getNumIncomingValues(); ++I) {
      llvm::BasicBlock *From = Phi->getIncomingBlock(I);
      // Two edges from one block carry one value.
      const int Before = Join->getBasicBlockIndex(From);
      Join->addIncoming(
          Before >= 0 ? Join->getIncomingValue(Before)
                      : at(Phi->getIncomingValue(I), From->getTerminator()),
          From);
    }
    return Join;
  }

private:
  const llvm::DenseMap<const llvm::Value *, PadSlot> &PadSlots;
  llvm::DenseMap<const llvm::Value *, llvm::Value *> Instructions;
};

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
  llvm::IRBuilder<> Setup(&*Entry.getFirstInsertionPt());
  llvm::DenseMap<const llvm::Value *, PadSlot> Slots;
  for (auto &[Phi, Stores] : Plans) {
    PadSlot &Slot = Slots[Phi];
    Slot.Value =
        Setup.CreateAlloca(Phi->getType(), nullptr, Phi->getName() + ".slot");
    // A slot holds a value on every path, as an undefined edge value may.
    Setup.CreateStore(llvm::Constant::getNullValue(Phi->getType()), Slot.Value,
                      /*isVolatile=*/true);
    if (!mayBeMissing(Phi))
      continue;
    Slot.Known = Setup.CreateAlloca(Setup.getInt1Ty(), nullptr,
                                    Phi->getName() + ".known.slot");
    Setup.CreateStore(Setup.getTrue(), Slot.Known, /*isVolatile=*/true);
  }
  KnownValues Known(Slots);
  for (auto &[Phi, Stores] : Plans) {
    const PadSlot Slot = Slots.lookup(Phi);
    for (const EdgeStore &Store : Stores) {
      llvm::IRBuilder<> B(Store.At);
      llvm::Value *Value = Store.Value;
      if (Slot.Known) {
        llvm::Value *IsKnown = Known.at(Value, Store.At);
        B.CreateStore(IsKnown, Slot.Known, /*isVolatile=*/true);
        if (!llvm::isa<llvm::ConstantInt>(IsKnown))
          Value = B.CreateSelect(
              IsKnown, Value, llvm::Constant::getNullValue(Value->getType()));
      }
      if (!llvm::isa<llvm::UndefValue>(Value) &&
          !llvm_source_unknown::isValue(Value))
        B.CreateStore(Value, Slot.Value, /*isVolatile=*/true);
    }
  }
  for (auto &[Phi, Stores] : Plans) {
    const PadSlot Slot = Slots.lookup(Phi);
    llvm::SmallVector<llvm::Use *, 8> Uses;
    for (llvm::Use &Use : Phi->uses())
      if (!PadPhis.contains(llvm::dyn_cast<llvm::PHINode>(Use.getUser())))
        Uses.push_back(&Use);
    for (llvm::Use *Use : Uses) {
      auto *User = llvm::cast<llvm::Instruction>(Use->getUser());
      llvm::Instruction *At = User;
      if (auto *Into = llvm::dyn_cast<llvm::PHINode>(User))
        At = Into->getIncomingBlock(*Use)->getTerminator();
      llvm::IRBuilder<> B(At);
      llvm::Value *Value =
          B.CreateLoad(Phi->getType(), Slot.Value,
                       /*isVolatile=*/true, Phi->getName() + ".value");
      if (Slot.Known) {
        llvm::Value *IsKnown = Known.at(Phi, At);
        Value = B.CreateSelect(IsKnown, Value, missingValue(B, Phi->getType()));
      }
      Use->set(Value);
    }
  }
  for (auto &[Phi, Stores] : Plans)
    Phi->replaceAllUsesWith(llvm::PoisonValue::get(Phi->getType()));
  for (auto &[Phi, Stores] : Plans)
    Phi->eraseFromParent();
  return std::nullopt;
}

} // namespace neverd::llvmc
