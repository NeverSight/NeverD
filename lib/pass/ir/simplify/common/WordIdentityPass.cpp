//===- WordIdentityPass.cpp - Exact word identities of a pair ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Fold the sums, differences and AND of one pair's bitwise words that equal
/// a single word operation of the pair.
//===----------------------------------------------------------------------===//

#include "neverd/pass/ir/simplify/WordIdentityPass.h"

#include "llvm/ADT/SmallVector.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InstIterator.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PatternMatch.h"
#include "llvm/IR/ValueHandle.h"
#include "llvm/Transforms/Utils/Local.h"

using namespace llvm;
using namespace llvm::PatternMatch;

namespace neverd {
namespace {

/// The value \p I equals, or null. A new operation is built before \p I.
Value *wordIdentity(BinaryOperator &I, IRBuilder<> &Builder) {
  Value *X = nullptr, *Y = nullptr;
  // Twice the AND of the pair, however the doubling is spelled.
  const auto TwiceAnd = [&](Value *V) {
    Value *Word = nullptr;
    if (!match(V, m_Shl(m_Value(Word), m_One())) &&
        !match(V, m_c_Mul(m_Value(Word), m_SpecificInt(2))) &&
        !match(V, m_Add(m_Value(Word), m_Deferred(Word))))
      return false;
    return match(Word, m_c_And(m_Specific(X), m_Specific(Y)));
  };
  switch (I.getOpcode()) {
  case Instruction::Add:
    for (unsigned K = 0; K < 2; ++K) {
      Value *L = I.getOperand(K), *R = I.getOperand(1 - K);
      // (x ^ y) + 2 * (x & y): the sum without its carries, then the
      // carries, as an adder computes it.
      if (match(L, m_Xor(m_Value(X), m_Value(Y))) && TwiceAnd(R))
        return Builder.CreateAdd(X, Y);
      // (x | y) + (x & y): each bit both words set counts once in each.
      if (match(L, m_Or(m_Value(X), m_Value(Y))) &&
          match(R, m_c_And(m_Specific(X), m_Specific(Y))))
        return Builder.CreateAdd(X, Y);
    }
    return nullptr;
  case Instruction::Sub:
    // The bits both words set, and those only one sets, partition their OR.
    if (!match(I.getOperand(0), m_Or(m_Value(X), m_Value(Y))))
      return nullptr;
    if (match(I.getOperand(1), m_c_And(m_Specific(X), m_Specific(Y))))
      return Builder.CreateXor(X, Y);
    if (match(I.getOperand(1), m_c_Xor(m_Specific(X), m_Specific(Y))))
      return Builder.CreateAnd(X, Y);
    return nullptr;
  case Instruction::And:
    // The XOR's set bits are already among the OR's.
    for (unsigned K = 0; K < 2; ++K)
      if (match(I.getOperand(K), m_Or(m_Value(X), m_Value(Y))) &&
          match(I.getOperand(1 - K), m_c_Xor(m_Specific(X), m_Specific(Y))))
        return I.getOperand(1 - K);
    return nullptr;
  default:
    return nullptr;
  }
}

} // namespace

bool WordIdentityPass::fold(Function &F) {
  SmallVector<WeakTrackingVH, 32> Worklist;
  for (Instruction &I : instructions(F))
    if (isa<BinaryOperator>(I) && I.getType()->isIntOrIntVectorTy())
      Worklist.push_back(&I);
  SmallVector<WeakTrackingVH, 8> Replaced;
  // Each rewrite reads only the leaves of the words it replaces, so the
  // expression it leaves its users is shallower: the list empties.
  while (!Worklist.empty()) {
    auto *I = dyn_cast_or_null<BinaryOperator>(Worklist.pop_back_val());
    if (!I || I->use_empty() || !I->getType()->isIntOrIntVectorTy())
      continue;
    // An operation the rewrite builds goes right before I; one it reuses
    // keeps its own name and location.
    const Instruction *Previous = I->getPrevNode();
    IRBuilder<> Builder(I);
    Value *Equal = wordIdentity(*I, Builder);
    if (!Equal || Equal == I)
      continue;
    if (auto *Built = dyn_cast<Instruction>(Equal);
        Built && Built != Previous && Built == I->getPrevNode()) {
      Built->setDebugLoc(I->getDebugLoc());
      Built->takeName(I);
      Worklist.push_back(Built);
    }
    for (User *U : I->users())
      if (auto *Reader = dyn_cast<Instruction>(U))
        Worklist.push_back(Reader);
    I->replaceAllUsesWith(Equal);
    Replaced.push_back(I);
  }
  if (Replaced.empty())
    return false;
  RecursivelyDeleteTriviallyDeadInstructionsPermissive(Replaced);
  return true;
}

PreservedAnalyses WordIdentityPass::run(Function &F,
                                        FunctionAnalysisManager &) {
  if (!fold(F))
    return PreservedAnalyses::all();
  PreservedAnalyses Kept;
  Kept.preserveSet<CFGAnalyses>();
  return Kept;
}

} // namespace neverd
