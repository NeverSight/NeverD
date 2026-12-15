//===- WordIdentityPass.h - Exact word identities of a pair --*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Rewrite a sum, difference or AND of one pair's bitwise words to the single
/// word operation of the pair it equals at every width: an adder's
/// carry-save sum (x ^ y) + 2 * (x & y) and (x | y) + (x & y) are x + y,
/// (x | y) - (x & y) is x ^ y, (x | y) - (x ^ y) is x & y and
/// (x | y) & (x ^ y) is x ^ y. A source view runs it with InstCombine, which
/// leaves the carry-save sum; HighC folds the same set
/// (HighExprSimplify's word identities).
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PASS_IR_SIMPLIFY_WORDIDENTITYPASS_H
#define NEVERD_PASS_IR_SIMPLIFY_WORDIDENTITYPASS_H

#include "llvm/IR/PassManager.h"

namespace neverd {

/// Matches through shared values: an AND both identities of one pair read
/// folds in each. Only integer and integer-vector operations are rewritten;
/// a replaced operation keeps its debug location, and the words that only it
/// read are deleted.
struct WordIdentityPass : public llvm::PassInfoMixin<WordIdentityPass> {
  llvm::PreservedAnalyses run(llvm::Function &F,
                              llvm::FunctionAnalysisManager &FAM);
  /// Whether \p F changed.
  static bool fold(llvm::Function &F);
};

} // namespace neverd

#endif // NEVERD_PASS_IR_SIMPLIFY_WORDIDENTITYPASS_H
