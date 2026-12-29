//===- HighSemanticSimplifier.h - Scoped semantic search work -*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Reuses identical unsuccessful candidate searches across the semantic
/// cleanup rounds of one HighIR conversion. No reaching definitions,
/// expression pointers or context-local symbolic values cross rounds.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_HIGH_PASS_HIGHSEMANTICSIMPLIFIER_H
#define NEVERD_IR_HIGH_PASS_HIGHSEMANTICSIMPLIFIER_H

#include "neverd/ir/high/HighIR.h"

#include <memory>
#include <set>
#include <vector>

namespace neverd::detail {

class HighSemanticSimplifier {
  struct State;
  std::unique_ptr<State> Work;

public:
  HighSemanticSimplifier();
  ~HighSemanticSimplifier();

  /// \p RuntimeEntries are the addresses in \p Stmts that the exception
  /// runtime enters: no definition ahead of one reaches the code there.
  void simplify(std::vector<HighStmt> &Stmts, unsigned MaxThreads,
                const std::set<va_t> &RuntimeEntries = {});

  /// Whether the conversion's locals still have their SSA names. The first
  /// DCE round merges them (renameVars) and later rounds see the merged
  /// names, where a local written once may be read before that write, so
  /// reading through its definition (HighSSAWords) is sound only before.
  bool SSANames = true;
};

} // namespace neverd::detail

#endif // NEVERD_IR_HIGH_PASS_HIGHSEMANTICSIMPLIFIER_H
