//===- EqualMergePass.cpp - Merges of equal computations ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Replace a merge of equal computations by one computation behind the merge.
//===----------------------------------------------------------------------===//

#include "neverd/pass/ir/simplify/EqualMergePass.h"

#include "neverd/pass/Limits.h"

#include "llvm/ADT/PostOrderIterator.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/SmallVectorExtras.h"
#include "llvm/IR/Instructions.h"
#include "llvm/Transforms/Utils/Local.h"

using namespace llvm;

namespace neverd {
namespace {

/// Whether \p I gives the same result wherever its operands have the same
/// values.
bool dependsOnOperandsAlone(const Instruction &I) {
  return isa<BinaryOperator, CastInst, CmpInst, GetElementPtrInst, SelectInst,
             UnaryOperator>(I);
}

/// Whether \p A and \p B compute the same from the same values.
bool computesAlike(const Value *A, const Value *B, unsigned Depth) {
  if (A == B)
    return true;
  const auto *Left = dyn_cast<Instruction>(A);
  const auto *Right = dyn_cast<Instruction>(B);
  return Left && Right && Depth && dependsOnOperandsAlone(*Left) &&
         Left->isSameOperationAs(Right) &&
         all_of(zip_equal(Left->operands(), Right->operands()),
                [&](const auto &Pair) {
                  return computesAlike(std::get<0>(Pair), std::get<1>(Pair),
                                       Depth - 1);
                });
}

/// Compute before \p Place what each of \p Ways computes. A value they share
/// is available there: it dominates each way in, and so the block behind them.
Value *computeOnce(ArrayRef<Value *> Ways, BasicBlock::iterator Place) {
  if (all_equal(Ways))
    return Ways.front();
  auto *First = cast<Instruction>(Ways.front());
  SmallVector<Value *, 4> Operands;
  for (unsigned Index = 0; Index < First->getNumOperands(); ++Index)
    Operands.push_back(computeOnce(
        map_to_vector(Ways,
                      [&](Value *Way) {
                        return cast<Instruction>(Way)->getOperand(Index);
                      }),
        Place));
  Instruction *Once = First->clone();
  for (const auto &[Index, Operand] : enumerate(Operands))
    Once->setOperand(Index, Operand);
  Once->dropUnknownNonDebugMetadata();
  for (Value *Way : Ways.drop_front()) {
    Once->andIRFlags(Way);
    Once->applyMergedLocation(Once->getDebugLoc(),
                              cast<Instruction>(Way)->getDebugLoc());
  }
  Once->insertBefore(Place);
  // The name goes along where nothing but the merge reads the copy.
  if (First->hasOneUse())
    Once->takeName(First);
  else
    Once->setName(First->getName());
  return Once;
}

} // namespace

bool EqualMergePass::fold(Function &F) {
  bool Changed = false;
  // A block after those before it, so that a merge finds the operands of its
  // ways already computed once. Blocks no way reaches are left out: nothing
  // need dominate them.
  for (BasicBlock *Block : ReversePostOrderTraversal<Function *>(&F)) {
    // A pad stands before everything else in its block and may read a merge.
    if (Block->isEHPad())
      continue;
    for (PHINode &Merge : make_early_inc_range(Block->phis())) {
      SmallVector<Value *, 4> Ways(Merge.incoming_values());
      if (!all_of(drop_begin(Ways), [&](const Value *Way) {
            return computesAlike(Ways.front(), Way,
                                 limits::pass::kMaxEqualMergeDepth);
          }))
        continue;
      Merge.replaceAllUsesWith(computeOnce(Ways, Block->getFirstInsertionPt()));
      Merge.eraseFromParent();
      SmallVector<WeakTrackingVH, 4> Unread(Ways.begin(), Ways.end());
      RecursivelyDeleteTriviallyDeadInstructionsPermissive(Unread);
      Changed = true;
    }
  }
  return Changed;
}

PreservedAnalyses EqualMergePass::run(Function &F, FunctionAnalysisManager &) {
  if (!fold(F))
    return PreservedAnalyses::all();
  PreservedAnalyses Kept;
  Kept.preserveSet<CFGAnalyses>();
  return Kept;
}

} // namespace neverd
