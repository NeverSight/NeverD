//===- ConstraintSolver.cpp - Solve constraints written as C expressions --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Parse each constraint into one shared context, assert it, and search; each
/// further assignment is asked for with the earlier ones excluded.
///
//===----------------------------------------------------------------------===//

#include "neverd/solver/ConstraintSolver.h"

#include "neverd/symbolic/SymExpr.h"
#include "neverd/symbolic/SymParse.h"

#include <utility>

using namespace neverd::symbolic;

namespace neverd::solver {
namespace {
ConstraintReport invalid(std::string Error) {
  ConstraintReport Report;
  Report.Status = ConstraintStatus::Invalid;
  Report.Error = std::move(Error);
  return Report;
}

std::string encodingFailure(BlastError Error) {
  switch (Error) {
  case BlastError::WidthTooLarge:
    return "A value is wider than the solver encodes.";
  case BlastError::TooManyGates:
    return "The constraints are larger than the encoding budget.";
  case BlastError::Malformed:
  case BlastError::None:
    break;
  }
  return "A constraint could not be encoded.";
}
} // namespace

const char *constraintStatusName(ConstraintStatus Status) {
  switch (Status) {
  case ConstraintStatus::Sat:
    return "sat";
  case ConstraintStatus::Unsat:
    return "unsat";
  case ConstraintStatus::Unknown:
    return "unknown";
  case ConstraintStatus::Invalid:
    return "invalid";
  }
  return "invalid";
}

ConstraintReport solveConstraints(const ConstraintRequest &Request) {
  if (Request.Constraints.empty())
    return invalid("Give at least one constraint.");
  if (Request.Solutions == 0)
    return invalid("Ask for at least one solution.");

  SymContext Ctx;
  std::vector<SymRef> Roots;
  Roots.reserve(Request.Constraints.size());
  for (size_t Index = 0; Index != Request.Constraints.size(); ++Index) {
    const auto Parsed = parseSymExpr(Ctx, Request.Constraints[Index],
                                     Request.Width, Request.Parse);
    if (!Parsed) {
      auto Report = invalid(Parsed.Error);
      Report.Unreadable = true;
      Report.ErrorConstraint = Index;
      Report.ErrorOffset = Parsed.ErrorOffset;
      return Report;
    }
    Roots.push_back(Parsed.Root);
  }

  // The parser already refused one name at two widths, so each name is one
  // variable, in the order the constraints introduce them.
  std::vector<uint32_t> Variables;
  for (uint32_t Id = 0; Id != Ctx.numVars(); ++Id)
    if (!Ctx.varInfo(Id).Fresh)
      Variables.push_back(Id);

  ConstraintReport Report;
  BitVectorSolver Solver(Ctx, Request.Options);
  for (const SymRef Root : Roots)
    if (!Solver.assertTrue(Root)) {
      Report.Status = Solver.encodeError() == BlastError::Malformed
                          ? ConstraintStatus::Invalid
                          : ConstraintStatus::Unknown;
      Report.Error = encodingFailure(Solver.encodeError());
      return Report;
    }

  // The budgets bound the whole enumeration, not each search: a later search
  // may spend only what the earlier ones left.
  const SatOptions Budget = Request.Options.Sat;
  const auto left = [](uint64_t Max, uint64_t Spent) -> uint64_t {
    return Max == 0 ? 0 : Spent >= Max ? 1 : Max - Spent;
  };
  while (Report.Solutions.size() < Request.Solutions) {
    if (!Report.Solutions.empty()) {
      const SatStats &Spent = Solver.stats();
      SatOptions Rest = Solver.sat().options();
      Rest.MaxConflicts = left(Budget.MaxConflicts, Spent.Conflicts);
      Rest.MaxPropagations = left(Budget.MaxPropagations, Spent.Propagations);
      Rest.MaxWatchVisits = left(Budget.MaxWatchVisits, Spent.WatchVisits);
      Solver.sat().setOptions(Rest);
    }
    const SatResult Result = Solver.check();
    if (Result == SatResult::Unsat) {
      Report.Exhausted = true;
      break;
    }
    if (Result != SatResult::Sat) {
      // An interrupt stays raised once raised, so asking again says whether
      // it, rather than a budget, ended the search.
      const SatOptions &Asked = Request.Options.Sat;
      Report.Stopped = Result == SatResult::Unknown && Asked.Interrupt &&
                       Asked.Interrupt(Asked.InterruptContext);
      if (Report.Solutions.empty()) {
        Report.Status = Result == SatResult::Invalid
                            ? ConstraintStatus::Invalid
                            : ConstraintStatus::Unknown;
        Report.Error =
            Result == SatResult::Invalid ? "The constraints are malformed."
            : Report.Stopped ? "The search was stopped before it decided."
                             : "The search ran out of its budget.";
        return Report;
      }
      // The solutions found stand; whether more exist is not known.
      Report.Error = Report.Stopped
                         ? "The search for a further solution was stopped."
                         : "The search for a further solution ran out of its "
                           "budget.";
      break;
    }
    const BitVectorModel &Model = Solver.model();
    std::vector<ConstraintValue> Assignment;
    std::vector<SymRef> Differs;
    for (const uint32_t Id : Variables) {
      const auto &Info = Ctx.varInfo(Id);
      // A variable the formula no longer mentions takes any value; zero is
      // one.
      llvm::APInt Value = Model.value(Id).value_or(llvm::APInt(Info.Width, 0));
      Differs.push_back(
          Ctx.mkNot(Ctx.mkEq(Ctx.varRef(Id), Ctx.mkConst(Value))));
      Assignment.push_back({Info.Name, Info.Width, std::move(Value)});
    }
    Report.Solutions.push_back(std::move(Assignment));
    if (Report.Solutions.size() == Request.Solutions)
      break;
    // Constraints without a variable have this one assignment only.
    if (Differs.empty()) {
      Report.Exhausted = true;
      break;
    }
    if (!Solver.assertTrue(Ctx.mkOr(Differs))) {
      Report.Error = encodingFailure(Solver.encodeError());
      break;
    }
  }
  Report.Status = Report.Solutions.empty() ? ConstraintStatus::Unsat
                                           : ConstraintStatus::Sat;
  return Report;
}

} // namespace neverd::solver
