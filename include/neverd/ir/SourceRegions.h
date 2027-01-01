//===- SourceRegions.h - Structured source control --------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// A control-only plan. Blocks and edge transfers are references to the
/// caller's IR, not copies of its expressions or a rewrite of the input CFG.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_IR_SOURCEREGIONS_H
#define NEVERD_IR_SOURCEREGIONS_H

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"

#include <list>
#include <optional>
#include <vector>

namespace neverd::source_regions {

struct Edge {
  unsigned Target;
  bool HasCopies = false;
};

struct Block {
  /// Zero edges for a terminal statement, one for an unconditional edge,
  /// true then false for a branch, one per distinct target for a switch.
  llvm::SmallVector<Edge, 2> Edges;
  bool Switch = false;
  /// The block has no statements before its outgoing edge(s).
  bool Empty = false;
  /// A pure return which can be spelled on each incoming edge, *after* its
  /// own transfers. This never authorizes duplication of a call or read.
  bool ReturnOnly = false;
  /// A short unconditional path of local assignments. Only a direct
  /// successor marked ReturnOnly allows spelling these on incoming edges.
  bool ReturnPrefix = false;
  /// A terminal which needs the end of the outer sequence. In particular,
  /// falling off a function is not a return we can put inside an arm.
  bool MustBeLast = false;
  /// A required input can stop execution before the recorded transfer.
  /// Keep dependent work inside its guard; do not remove the transfer.
  bool KeepGuard = false;
};

struct Test {
  enum Kind { Branch, Flag, Constant } K = Branch;
  unsigned Index = 0;
  bool Invert = false;

  Test inverted() const { return {K, Index, !Invert}; }
};

struct Region {
  // Splicing a straight-line suffix into its sole predecessor must not
  // repeatedly copy or move the statements of a large function.
  using List = std::list<Region>;
  enum Kind {
    Body,
    Copies,
    If,
    Switch,
    Loop,
    DoWhile,
    Break,
    Continue,
    Declare,
    Set
  } K;
  /// Body or switch block, edge source, or flag being declared/written.
  unsigned Index = 0;
  unsigned Target = 0; // Copies only.
  /// A loop starts unconditional. A pretest may read a saved guard
  /// or evaluate the first branch. A post-test evaluates the latch.
  Test Condition{Test::Constant};
  /// Then/else, switch arms in edge order, or the sole loop body.
  std::vector<List> Arms;

  explicit Region(Kind K, unsigned Index = 0, unsigned Target = 0)
      : K(K), Index(Index), Target(Target) {}
};

struct Plan {
  Region::List Code;
  unsigned Flags = 0;
};

/// Block-scoped temporaries must not be read in a sibling arm.
enum class LocalScope { Function, Block };

/// Recover complete single-entry regions. Block numbers are indices into
/// Blocks. Failure leaves the original representation (including its labels
/// and every edge) with the caller.
std::optional<Plan> build(llvm::ArrayRef<Block> Blocks, unsigned Entry,
                          LocalScope Scope = LocalScope::Function);

} // namespace neverd::source_regions

#endif // NEVERD_IR_SOURCEREGIONS_H
