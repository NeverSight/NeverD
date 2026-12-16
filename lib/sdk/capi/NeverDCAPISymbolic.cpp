//===- NeverDCAPISymbolic.cpp - Symbolic exploration C API ----------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Exposes bounded, architecture-aware LowIR path exploration as JSON.
///
//===----------------------------------------------------------------------===//

#include "SessionImpl.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/sdk/Limits.h"
#include "neverd/sdk/NeverDCAPI.h"
#include "neverd/solver/ConstraintSolver.h"
#include "neverd/symbolic/SymExplore.h"

#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/JSON.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>

using namespace neverd;
using namespace neverd::sdk;

namespace {

#define FIELD_END(Type, Field)                                                 \
  (offsetof(Type, Field) + sizeof(static_cast<Type *>(nullptr)->Field))

bool reaches(size_t Size, size_t End) { return Size >= End; }

symbolic::ExploreOptions
readOptions(const neverd_symbolic_explore_options *Input) {
  symbolic::ExploreOptions Options;
  if (!Input)
    return Options;

  const size_t Size = Input->struct_size;
  if (reaches(Size, FIELD_END(neverd_symbolic_explore_options, max_paths)) &&
      Input->max_paths)
    Options.MaxPaths = Input->max_paths;
  if (reaches(Size, FIELD_END(neverd_symbolic_explore_options, max_steps)) &&
      Input->max_steps)
    Options.MaxSteps = Input->max_steps;
  if (reaches(Size,
              FIELD_END(neverd_symbolic_explore_options, max_block_visits)) &&
      Input->max_block_visits)
    Options.MaxBlockVisits = Input->max_block_visits;
  return Options;
}

bool includeExpressions(const neverd_symbolic_explore_options *Input) {
  return Input &&
         reaches(Input->struct_size, FIELD_END(neverd_symbolic_explore_options,
                                               include_expressions)) &&
         Input->include_expressions != 0;
}

llvm::SmallVector<symbolic::SymRegisterRange, 16>
callPreservedRanges(const BinaryImage &Image) {
  const TargetRegInfo &TRI = getTargetRegInfo(Image.Arch);
  llvm::SmallVector<symbolic::SymRegisterRange, 16> Ranges;
  for (const TargetRegisterRange &Range :
       TRI.callPreservedRanges(Image.abiFormat()))
    Ranges.push_back({Range.Offset, Range.Bytes});
  return Ranges;
}

llvm::json::Object errorReport(llvm::StringRef Message) {
  return llvm::json::Object{{"ok", false}, {"error", Message}};
}

/// One model of a report: each variable with its width and exact value.
llvm::json::Array modelJson(llvm::ArrayRef<solver::ConstraintValue> Model) {
  llvm::json::Array Assignments;
  for (const auto &Value : Model)
    Assignments.push_back(llvm::json::Object{
        {"name", Value.Name},
        {"width", Value.Width},
        {"value", "0x" + llvm::toString(Value.Value, 16, /*Signed=*/false,
                                        /*formatAsCLiteral=*/false,
                                        /*UpperCase=*/false)}});
  return Assignments;
}

/// A caller's cancel probe, asked by the SAT search.
struct CancelProbe {
  neverd_cancel_probe_fn Probe;
  void *Context;
};

bool askCancel(void *Context) {
  const auto *Cancel = static_cast<const CancelProbe *>(Context);
  return Cancel->Probe(Cancel->Context) != 0;
}

/// The report of neverd_solve_constraints_json_v1, and with \p Listing that
/// of v2: the models listed and whether no other exists.
const char *
solveConstraintsReport(const char *Expression, unsigned Width,
                       const neverd_solve_constraints_options_v2 *Options,
                       bool Listing) {
  solver::ConstraintRequest Request;
  CancelProbe Cancel{};
  Request.Constraints = {Expression ? Expression : ""};
  Request.Width = Width ? Width : kDefaultSymbolicWidth;
  Request.Options = solver::SolverOptions::sourceView();
  if (Options) {
    // A field is read only when the caller's struct reaches it.
    using OptionsV2 = neverd_solve_constraints_options_v2;
    const size_t Size = Options->struct_size;
    if (reaches(Size, FIELD_END(OptionsV2, models)) && Options->models) {
      if (Options->models > NEVERD_SOLVE_CONSTRAINTS_MAX_MODELS_V2)
        return dupStr(jsonToString(errorReport(
            "models is at most " +
            std::to_string(NEVERD_SOLVE_CONSTRAINTS_MAX_MODELS_V2))));
      Request.Solutions = Options->models;
    }
    if (reaches(Size, FIELD_END(OptionsV2, max_conflicts)) &&
        Options->max_conflicts)
      Request.Options.Sat.MaxConflicts = Options->max_conflicts;
    if (reaches(Size, FIELD_END(OptionsV2, max_propagations)) &&
        Options->max_propagations)
      Request.Options.Sat.MaxPropagations = Options->max_propagations;
    if (reaches(Size, FIELD_END(OptionsV2, max_watch_visits)) &&
        Options->max_watch_visits)
      Request.Options.Sat.MaxWatchVisits = Options->max_watch_visits;
    if (reaches(Size, FIELD_END(OptionsV2, max_gates)) && Options->max_gates)
      Request.Options.Blast.MaxGates = static_cast<size_t>(std::min<uint64_t>(
          Options->max_gates, std::numeric_limits<size_t>::max()));
    if (reaches(Size, FIELD_END(OptionsV2, context)) && Options->cancel) {
      Cancel = {Options->cancel, Options->context};
      Request.Options.Sat.Interrupt = askCancel;
      Request.Options.Sat.InterruptContext = &Cancel;
    }
  }
  const auto Report = solver::solveConstraints(Request);
  if (Report.Status == solver::ConstraintStatus::Invalid) {
    auto Refused = errorReport(Report.Error);
    // A constraint the parser could not read says where.
    if (Report.Unreadable)
      Refused["offset"] = static_cast<int64_t>(Report.ErrorOffset);
    return dupStr(jsonToString(std::move(Refused)));
  }
  llvm::json::Object Answer{
      {"ok", true}, {"status", solver::constraintStatusName(Report.Status)}};
  if (!Report.Solutions.empty())
    Answer["model"] = modelJson(Report.Solutions.front());
  if (Listing) {
    llvm::json::Array Models;
    for (const auto &Model : Report.Solutions)
      Models.push_back(modelJson(Model));
    Answer["models"] = std::move(Models);
    Answer["exhausted"] = Report.Exhausted;
  }
  if (!Report.Error.empty())
    Answer["reason"] = Report.Error;
  if (Report.Stopped)
    Answer["stopped"] = true;
  return dupStr(jsonToString(std::move(Answer)));
}

#undef FIELD_END

} // namespace

extern "C" {

const char *neverd_solve_constraints_json_v1(const char *Expression,
                                             unsigned Width) {
  return solveConstraintsReport(Expression, Width, nullptr, /*Listing=*/false);
}

const char *neverd_solve_constraints_json_v2(
    const char *Expression, unsigned Width,
    const neverd_solve_constraints_options_v2 *Options) {
  return solveConstraintsReport(Expression, Width, Options, /*Listing=*/true);
}

const char *
neverd_symbolic_explore_json(neverd_session_t Sess, neverd_va_t FuncEntry,
                             const neverd_symbolic_explore_options *Options) {
  auto *S = toSession(Sess);
  S->clearError();
  if (!S->ensurePipeline())
    return dupStr(jsonToString(errorReport(S->LastError)));

  if (S->PipeResult.EVM || S->PipeResult.SBF) {
    S->setError("symbolic path exploration currently requires native LowIR");
    return dupStr(jsonToString(errorReport(S->LastError)));
  }

  const LowFunc *Function = S->findLowFunc(FuncEntry);
  if (!Function) {
    S->setError("function not found in LowIR");
    return dupStr(jsonToString(errorReport(S->LastError)));
  }

  symbolic::ExploreOptions EngineOptions = readOptions(Options);
  llvm::SmallVector<symbolic::SymRegisterRange, 16> Preserved =
      callPreservedRanges(S->Img);
  EngineOptions.CallPreservedRegisters.assign(Preserved.begin(),
                                              Preserved.end());

  symbolic::SymContext Context;
  symbolic::SymExploration Exploration =
      symbolic::explorePathsDetailed(Context, *Function, EngineOptions);

  llvm::json::Array Paths;
  for (const symbolic::SymPath &Path : Exploration.Paths) {
    llvm::json::Array Blocks;
    for (int Block : Path.Blocks)
      Blocks.push_back(Block);

    llvm::json::Object Item{
        {"outcome", symbolic::pathOutcomeName(Path.Outcome)},
        {"block", Path.BlockId},
        {"blocks", std::move(Blocks)},
        {"constraints", static_cast<int64_t>(Path.Constraints.size())},
        {"unmodelledOps", static_cast<int64_t>(Path.UnmodelledOps)}};
    if (includeExpressions(Options)) {
      Item["predicate"] = Context.toString(Path.predicate(Context));
      if (Path.Target.isValid())
        Item["target"] = Context.toString(Path.Target);
    }
    Paths.push_back(std::move(Item));
  }

  llvm::json::Object Root{
      {"ok", true},
      {"function", Function->Name},
      {"entry", vaHex(Function->Entry)},
      {"liftComplete", Function->hasCompleteInstructionLift()},
      {"complete", Exploration.Complete},
      {"exact", Function->hasCompleteInstructionLift() &&
                    Exploration.Complete && Exploration.UnmodelledOps == 0},
      {"reachablePaths", static_cast<int64_t>(Exploration.ReachablePaths)},
      {"reportedPaths", static_cast<int64_t>(Exploration.Paths.size())},
      {"executedSteps", static_cast<int64_t>(Exploration.ExecutedSteps)},
      {"unmodelledOps", static_cast<int64_t>(Exploration.UnmodelledOps)},
      {"paths", std::move(Paths)}};
  return dupStr(jsonToString(llvm::json::Value(std::move(Root))));
}

} // extern "C"
