//===- EqualMergePass.h - Merges of equal computations ----------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Compute a value where its ways meet instead of merging one copy of it from
/// each way. GVN leaves such merges: where some ways into a block have
/// computed what the block computes, it computes it on the others too and
/// merges the results. For a machine that saves work. A source view loses what
/// the value is, as that an address is a member of a parameter's record, and
/// with it the member's type.
//===----------------------------------------------------------------------===//

#ifndef NEVERD_PASS_IR_SIMPLIFY_EQUALMERGEPASS_H
#define NEVERD_PASS_IR_SIMPLIFY_EQUALMERGEPASS_H

#include "llvm/IR/PassManager.h"

namespace neverd {

/// Only computations that give the same result wherever they stand are moved:
/// none that reads memory, calls, or freezes a value. The new one promises no
/// more than each of those it replaces did (no overflow, in bounds).
struct EqualMergePass : public llvm::PassInfoMixin<EqualMergePass> {
  llvm::PreservedAnalyses run(llvm::Function &F,
                              llvm::FunctionAnalysisManager &FAM);
  /// Whether \p F changed.
  static bool fold(llvm::Function &F);
};

} // namespace neverd

#endif // NEVERD_PASS_IR_SIMPLIFY_EQUALMERGEPASS_H
