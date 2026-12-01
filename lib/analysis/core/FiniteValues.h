//===- FiniteValues.h - Bounded exhaustive bitvector projection ---*- C++
//-*-===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#ifndef NEVERD_ANALYSIS_INTERPRETER_FINITEVALUES_H
#define NEVERD_ANALYSIS_INTERPRETER_FINITEVALUES_H

#include "neverd/analysis/InterpreterSpecialization.h"
#include "neverd/solver/BitVectorSolver.h"

#include "llvm/ADT/STLFunctionalExtras.h"

namespace neverd::analysis::detail {

enum class FiniteValueStatus {
  Complete,
  TooManyValues,
  Unknown,
  Invalid,
  QueryBudgetExceeded,
};

struct FiniteValues {
  FiniteValueStatus Status = FiniteValueStatus::Unknown;
  /// Empty on every incomplete result. Complete with no tuples means the
  /// predicate is unsatisfiable, not that its outputs may take any value.
  std::vector<std::vector<uint64_t>> Tuples;
};

/// Observes a feasible complete projected tuple. Returning false abandons the
/// entire enumeration with Unknown and no tuples; it never filters the domain
/// or proves infeasibility. Observations remain provisional until Complete.
/// The tuple is borrowed only for this call. The observer must not mutate the
/// symbolic context, symbolic state, predicate or solver state.
using FiniteValueObserver = llvm::function_ref<bool(llvm::ArrayRef<uint64_t>)>;

/// One complete predicate encoding before projection or search. The context
/// and solver settings are fixed for this object's lifetime; a different
/// predicate replaces the template. Each enumeration receives independent
/// mutable state with the same gate and search budgets as a fresh encoding.
/// No model, learned clause or incomplete encoding is retained. The context
/// must outlive this object and every solver created from it.
class FiniteDomainEncoding {
public:
  FiniteDomainEncoding(symbolic::SymContext &Ctx,
                       solver::SolverOptions Settings)
      : Ctx(Ctx), Settings(Settings) {
    this->Settings.BuildModel = true;
  }

  symbolic::SymContext &context() const { return Ctx; }
  const solver::SolverOptions &settings() const { return Settings; }

  /// Returns an independent solver with Predicate asserted, including its
  /// encoding error when the assertion fails. The caller must still check
  /// that error and perform the complete finite enumeration.
  std::unique_ptr<solver::BitVectorSolver>
  createSolver(symbolic::SymRef Predicate);

private:
  symbolic::SymContext &Ctx;
  solver::SolverOptions Settings;
  symbolic::SymRef EncodedPredicate;
  std::unique_ptr<solver::BitVectorSolver> Encoding;
};

inline solver::SolverOptions
finiteProofSolverOptions(const SpecializationOptions &Options) {
  solver::SolverOptions Settings;
  Settings.Blast.MaxGates = Options.MaxSolverGates;
  Settings.Sat.MaxConflicts = Options.MaxSolverConflicts;
  Settings.Sat.MaxPropagations = Options.MaxSolverPropagations;
  Settings.Sat.MaxWatchVisits = Options.MaxSolverWatchVisits;
  return Settings;
}

/// True only when Value preserves enough independent variable bits to exceed
/// Limit on every reachable path, and none of those bits influences Predicate
/// or any RelatedValues expression. Whole-variable absence is the cheap path;
/// variables of at most 64 bits can also use a complete bit-dependency proof.
/// Related roots are inspected
/// directly; constructing a Boolean surrogate could simplify away dependencies.
/// Recognized bit mappings include extracts, concatenations,
/// extensions, complements, and bitwise operations with constant masks. This
/// does not establish that Predicate is satisfiable: optional projection may
/// omit the field, but reachability still needs its own proof. All roots,
/// nodes, expression-bit visits, and operand work share MaxVisited; incomplete
/// walks return false. No expressions are created and no solver is invoked.
bool hasUnconstrainedProjectionInput(
    const symbolic::SymContext &Ctx, symbolic::SymRef Predicate,
    symbolic::SymRef Value, uint32_t Limit, uint64_t MaxVisited,
    llvm::ArrayRef<symbolic::SymRef> RelatedValues = {});

FiniteValues
enumerateFiniteValues(symbolic::SymContext &Ctx, symbolic::SymRef Predicate,
                      llvm::ArrayRef<symbolic::SymRef> Values, uint32_t Limit,
                      const SpecializationOptions &Options, uint64_t &Queries,
                      FiniteValueObserver Observe = {});

FiniteValues
enumerateFiniteValues(symbolic::SymContext &Ctx, symbolic::SymRef Predicate,
                      llvm::ArrayRef<symbolic::SymRef> Values, uint32_t Limit,
                      solver::SolverOptions Settings, uint64_t MaxQueries,
                      uint64_t MaxSymbolicNodes, uint64_t &Queries,
                      FiniteValueObserver Observe = {});

FiniteValues enumerateFiniteValues(FiniteDomainEncoding &Encoding,
                                   symbolic::SymRef Predicate,
                                   llvm::ArrayRef<symbolic::SymRef> Values,
                                   uint32_t Limit, uint64_t MaxQueries,
                                   uint64_t MaxSymbolicNodes, uint64_t &Queries,
                                   FiniteValueObserver Observe = {});

/// Same complete enumeration with its actual encoding failure. None for
/// search, global budget, cardinality and successful outcomes.
FiniteValues enumerateFiniteValues(FiniteDomainEncoding &Encoding,
                                   symbolic::SymRef Predicate,
                                   llvm::ArrayRef<symbolic::SymRef> Values,
                                   uint32_t Limit, uint64_t MaxQueries,
                                   uint64_t MaxSymbolicNodes, uint64_t &Queries,
                                   solver::BlastError &EncodingError,
                                   FiniteValueObserver Observe = {});

} // namespace neverd::analysis::detail

#endif // NEVERD_ANALYSIS_INTERPRETER_FINITEVALUES_H
