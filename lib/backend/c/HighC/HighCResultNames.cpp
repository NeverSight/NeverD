//===- HighCResultNames.cpp - Locals named after the call that sets them --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// What `Period_GetID()` returns goes by `ID`. The results of several such
/// calls share the name, as a programmer reuses a variable, where they have one
/// type and none is set while the function may still read another.
///
//===----------------------------------------------------------------------===//

#include "../../../ir/high/pass/HighFlowGraph.h"
#include "HighCWriter.h"

#include "neverd/libc/LibCNames.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SparseBitVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"

#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// What the function called \p Callee gets, or nothing where its name does not
/// say.
std::string callResultStem(llvm::StringRef Callee) {
  llvm::StringRef Stem = Callee.substr(Callee.rfind('_') + 1);
  if (!Stem.consume_front("Get") && !Stem.consume_front("get"))
    return {};
  if (Stem.empty() || llvm::isDigit(Stem.front()) ||
      !llvm::all_of(Stem, llvm::isAlnum) || isCProjectionKeyword(Stem))
    return {};
  return Stem.str();
}

/// Whether \p Func calls a routine that can return again, as setjmp does.
bool callsReturnAgain(const HighFunc &Func) {
  if (Func.ObjectRegions && Func.ObjectRegions->ReturnsAgain)
    return true;
  std::vector<const HighExpr *> Work;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachExpr(S, [&](const ExprPtr &E) { Work.push_back(E.get()); });
  });
  HighExprSet Seen;
  while (!Work.empty()) {
    const HighExpr *E = Work.back();
    Work.pop_back();
    if (!E || !Seen.insert(E).second)
      continue;
    if (E->Kind == ExprKind::Call &&
        libc::isReturnsTwiceFunction(E->CallTarget))
      return true;
    E->forEachChildExpr(
        [&](const ExprPtr &Child) { Work.push_back(Child.get()); });
  }
  return false;
}

} // namespace

std::optional<std::set<std::pair<unsigned, unsigned>>>
HighCWriter::overwrittenInUse(const HighFunc &Func,
                              const llvm::StringMap<unsigned> &Locals) const {
  using Set = llvm::SparseBitVector<>;
  const HighFlowGraph Flow(Func.Body, [](const HighStmt &S) {
    return (S.Kind == StmtKind::Goto && S.GotoTarget == InvalidVA) ||
           isNoReturnCallStmt(S);
  });
  // A Microsoft catch goes on where its continuations say, and setjmp returns
  // from any call behind it.
  if (!Flow.Complete || !MsvcInvokes.empty() || callsReturnAgain(Func))
    return std::nullopt;
  std::vector<Set> Reads(Flow.Nodes.size());
  std::vector<std::optional<unsigned>> Assigns(Flow.Nodes.size());
  // The statements each handler guards, and the calls that unwind into each
  // landing pad.
  std::vector<HighFlowGraph::Raise> Raises;
  for (const auto &[Call, Invoke] : ItaniumInvokes) {
    if (!Invoke.Landing)
      continue;
    const auto Pad = Flow.labelEntry(Invoke.Landing);
    if (!Pad)
      return std::nullopt;
    Raises.push_back({Flow.NodeOf.at(Call), *Pad, std::nullopt});
  }
  walkStmts(Func.Body, [&](const HighStmt &S) {
    const size_t N = Flow.NodeOf.at(&S);
    const auto Read = [&](const ExprPtr &E, Set &Into) {
      anyNameRead(*E, [&](const std::string &Name) {
        if (const auto It = Locals.find(Name); It != Locals.end())
          Into.set(It->second);
        return false;
      });
    };
    forEachRhsExpr(S, [&](const ExprPtr &E) { Read(E, Reads[N]); });
    if (S.Dst && S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      Read(S.Dst, Reads[N]);
    else if (S.Dst)
      if (const auto It = Locals.find(varName(S.Dst->Var)); It != Locals.end())
        Assigns[N] = It->second;
    for (size_t I = 0; I < S.EHClauseBodies.size(); ++I) {
      Flow.addRaises(S, I, std::nullopt, Raises);
      if (const ExprPtr &Filter = S.EHClauses[I].FilterValue)
        walkStmts(S.Body, [&](const HighStmt &Guarded) {
          Read(Filter, Reads[Flow.NodeOf.at(&Guarded)]);
        });
    }
  });
  const std::vector<Set> Live =
      Flow.liveBefore(std::move(Reads), Assigns, Raises);
  std::set<std::pair<unsigned, unsigned>> InUse;
  for (size_t N = 0; N < Flow.Nodes.size(); ++N)
    if (Assigns[N])
      for (const size_t Next : Flow.Nodes[N].Successors)
        for (const unsigned Other : Live[Next])
          InUse.insert(std::minmax(*Assigns[N], Other));
  return InUse;
}

void HighCWriter::collectCallResultNames(const HighFunc &Func) {
  ProjectedResultNames.clear();
  CallResultTypes.clear();
  // What the function calls its objects, and what the writer may.
  std::set<std::string> Taken = {"this", "result", "item", "StackCookie",
                                 "retval"};
  for (const auto &[Disp, Slot] : FrameSlots)
    Taken.insert(Slot.Name);
  // An intrinsic sets its outputs by the names of their variables.
  std::set<std::string> Outputs;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    forEachRhsExpr(S, [&](const ExprPtr &E) {
      for (const MedVar &Output : E->IntrinsicOutputs)
        Outputs.insert(varName(Output));
    });
  });
  // The locals that could go by a name, each with its declaration under it.
  struct Result {
    std::string Local;
    std::string Declaration;
  };
  std::map<std::string, std::vector<Result>> Results;
  llvm::StringMap<unsigned> Locals;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (Analysis.DeadStmts.count(&S) || stmtHiddenFromC(S))
      return;
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val)
      return;
    if (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi)
      return;
    if (Analysis.OmittedCallResults.count(&S))
      return;
    const HighExpr *Call = S.Val.get();
    const bool LowPart =
        Call->Kind == ExprKind::BinOp && Call->Op == NdOp::SUBBYTES &&
        Call->Operands.size() == 2 && Call->Operands[0] && Call->Operands[1] &&
        Call->Operands[1]->Kind == ExprKind::Const &&
        Call->Operands[1]->ConstVal == 0;
    if (LowPart)
      Call = Call->Operands[0].get();
    // The destination does not receive a result: no type or name from it.
    if (Call->Kind != ExprKind::Call || knownVoidCall(*Call))
      return;
    const std::string Name = varName(S.Dst->Var);
    if (Name.empty() || ValueForward.count(Name) || FieldForward.count(Name) ||
        CopyForward.count(Name) || Outputs.count(Name) || Locals.count(Name))
      return;
    TypeRef ReturnType = callResultType(*Call);
    // A word-sized register may carry a smaller enumeration. Only a low
    // slice that keeps the entire declared enum still has its type.
    if (LowPart && (!ReturnType || !ReturnType->IsEnum || !S.Val->Type ||
                    S.Val->Type->Kind != NdTypeKind::Int || !ReturnType->Size ||
                    S.Val->Type->Size != ReturnType->Size || !Call->Type ||
                    Call->Type->Size < ReturnType->Size))
      return;
    if (auto Carrier = integerCallResultCarrier(*Call, ReturnType))
      ReturnType = std::move(Carrier);
    if (ReturnType)
      CallResultTypes[Name] = ReturnType;
    if (LowPart)
      return;
    const std::string Stem = callResultStem(callIdentifier(*Call));
    // A local of a file-scope name would hide it from the code: `msg` for
    // td_ta_event_getmsg's result where it calls msg(), or `addrinfo` for
    // getaddrinfo's where it casts to the record's typedef.
    if (Stem.empty() || Taken.count(Stem) || isReservedParamDisplayName(Stem) ||
        namesFileScope(Stem))
      return;
    Locals.try_emplace(Name, Locals.size());
    Results[Stem].push_back(
        {Name, declarationToC(ReturnType ? ReturnType : S.Dst->Type, Stem)});
  });
  const bool Shares = llvm::any_of(
      Results, [](const auto &Entry) { return Entry.second.size() > 1; });
  const auto InUse = Shares ? overwrittenInUse(Func, Locals) : std::nullopt;
  for (const auto &[Stem, Sharing] : Results) {
    std::vector<unsigned> Held;
    for (const Result &R : Sharing) {
      const unsigned Local = Locals.lookup(R.Local);
      if (R.Declaration != Sharing.front().Declaration ||
          llvm::any_of(Held, [&](unsigned Other) {
            return !InUse || InUse->count(std::minmax(Local, Other));
          }))
        continue;
      Held.push_back(Local);
      ProjectedResultNames[R.Local] = Stem;
      if (const auto Type = CallResultTypes.find(R.Local);
          Type != CallResultTypes.end())
        CallResultTypes[Stem] = Type->second;
    }
  }
}

} // namespace neverd
