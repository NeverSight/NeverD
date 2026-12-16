//===- ConstraintSolver.h - Solve C expressions -----------------*- C++ -*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find values for the free variables of bitvector constraints written in the
/// symbolic syntax (see SymParse.h): the C-style infix an expression copied
/// out of a decompilation already has.  Each constraint holds when it is
/// nonzero, as a C condition does.  The answer lists up to the requested
/// number of distinct assignments, says when no further one exists, and
/// reports a constraint it cannot read with its position instead of guessing.
///
//===----------------------------------------------------------------------===//

#ifndef NEVERD_SOLVER_CONSTRAINTSOLVER_H
#define NEVERD_SOLVER_CONSTRAINTSOLVER_H

#include "neverd/solver/BitVectorSolver.h"
#include "neverd/symbolic/SymParse.h"

#include "llvm/ADT/APInt.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace neverd::solver {

struct ConstraintRequest {
  /// Each holds: a one-bit expression as the predicate it is, a wider one
  /// when it is nonzero.
  std::vector<std::string> Constraints;
  /// Width of an identifier or literal written without a `#<bits>` suffix.
  uint32_t Width = 32;
  /// Distinct assignments to list; the search stops at the first when one.
  unsigned Solutions = 1;
  /// Budgets of the whole request: the searches for further solutions spend
  /// what the earlier ones left.  Exhausting one answers Unknown.
  SolverOptions Options;
  /// Nesting and widths the parser accepts, the default width included.
  symbolic::SymParseOptions Parse;
};

enum class ConstraintStatus : uint8_t {
  /// At least one assignment satisfies every constraint.
  Sat,
  /// No assignment does.
  Unsat,
  /// A budget ran out before the search decided.
  Unknown,
  /// A constraint could not be read; nothing was searched.
  Invalid,
};

const char *constraintStatusName(ConstraintStatus Status);

/// One free variable's value in an assignment.
struct ConstraintValue {
  std::string Name;
  uint32_t Width = 0;
  llvm::APInt Value;
};

struct ConstraintReport {
  ConstraintStatus Status = ConstraintStatus::Invalid;
  /// Distinct assignments, each listing every variable of the constraints in
  /// the order they first appear.
  std::vector<std::vector<ConstraintValue>> Solutions;
  /// The constraints have no assignment besides those listed: proved after
  /// the last one, not assumed from a budget.
  bool Exhausted = false;
  /// For Invalid and Unknown, and for a list cut short: what stopped the
  /// answer.
  std::string Error;
  /// The caller's interrupt (SolverOptions::Sat.Interrupt) stopped the search
  /// rather than a budget.
  bool Stopped = false;
  /// For Invalid: whether the parser could not read a constraint, and then
  /// which one and the byte offset at fault.
  bool Unreadable = false;
  size_t ErrorConstraint = 0;
  size_t ErrorOffset = 0;
};

/// Solve \p Request.  Variables are shared by name across constraints; the
/// parser refuses one name at two widths as Invalid rather than reading two
/// variables.
ConstraintReport solveConstraints(const ConstraintRequest &Request);

} // namespace neverd::solver

#endif // NEVERD_SOLVER_CONSTRAINTSOLVER_H
