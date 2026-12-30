//===- HighCValueAvailability.cpp - Availability in scalar C flow --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Adapt the final structured body and the C writer's flag transfers to the
/// shared availability proof. Track only exact scalar identities. Omitted
/// and moved statements cannot supply observation points.
//===----------------------------------------------------------------------===//

#include "../../../ir/high/HighSignedOrder.h"
#include "../../../ir/high/pass/HighFlowGraph.h"
#include "HighCWriter.h"

#include "neverd/backend/Limits.h"
#include "neverd/ir/SourceABI.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringSet.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace neverd {
namespace {

std::optional<std::pair<uint8_t, bool>> comparisonRelation(NdOp Op) {
  using namespace c_availability;
  switch (Op) {
  case NdOp::INT_EQUAL:
    return {{Equal, false}};
  case NdOp::INT_NOTEQUAL:
    return {{Less | Greater, false}};
  case NdOp::INT_LESS:
    return {{Less, false}};
  case NdOp::INT_LESSEQUAL:
    return {{Less | Equal, false}};
  case NdOp::INT_SLESS:
    return {{Less, true}};
  case NdOp::INT_SLESSEQUAL:
    return {{Less | Equal, true}};
  default:
    return std::nullopt;
  }
}

/// Keep statement observation offsets while putting an unconditional linear
/// sequence in one proof node. Unrelated calls/statements consume no path
/// depth; conditions, entries, joins, barriers and cycles retain their edges.
void compactFlow(
    c_availability::Graph &Flow,
    llvm::DenseMap<const HighStmt *, c_availability::Point> &Points) {
  using namespace c_availability;
  const size_t Count = Flow.Nodes.size();
  std::vector<size_t> Successors(Count), OnlySuccessor(Count);
  for (size_t I = 0; I < Count; ++I)
    for (const Edge &E : Flow.Nodes[I].Predecessors) {
      ++Successors[E.Predecessor];
      OnlySuccessor[E.Predecessor] = I;
    }
  std::vector<bool> Mergeable(Count), Mapped(Count);
  for (size_t I = 0; I < Count; ++I) {
    const Node &N = Flow.Nodes[I];
    if (N.Entry || N.Barrier || N.Predecessors.size() != 1)
      continue;
    const Edge &E = N.Predecessors.front();
    Mergeable[I] = Successors[E.Predecessor] == 1 && !E.Condition &&
                   E.Copies.empty() && !Flow.Nodes[E.Predecessor].Barrier;
  }
  Graph Compact;
  Compact.Nodes.reserve(Count);
  std::vector<Point> Locations(Count);
  std::vector<size_t> Heads;
  auto Chain = [&](size_t Head) {
    const size_t Group = Compact.Nodes.size();
    Node &N = Compact.Nodes.emplace_back();
    N.Entry = Flow.Nodes[Head].Entry;
    N.Barrier = Flow.Nodes[Head].Barrier;
    Heads.push_back(Head);
    for (size_t I = Head;;) {
      Locations[I] = {Group, N.Assignments.size()};
      Mapped[I] = true;
      N.Assignments.append(Flow.Nodes[I].Assignments);
      if (Successors[I] != 1)
        break;
      const size_t Next = OnlySuccessor[I];
      if (Mapped[Next] || !Mergeable[Next])
        break;
      I = Next;
    }
  };
  for (size_t I = 0; I < Count; ++I)
    if (!Mergeable[I] && !Mapped[I])
      Chain(I);
  // An isolated cycle has no chain head. Retain its closing edge instead of
  // making it an acyclic path or inferring that it is unreachable.
  for (size_t I = 0; I < Count; ++I)
    if (!Mapped[I])
      Chain(I);
  for (const size_t Head : Heads)
    for (const Edge &E : Flow.Nodes[Head].Predecessors) {
      Edge Incoming = E;
      Incoming.Predecessor = Locations[E.Predecessor].Node;
      Compact.Nodes[Locations[Head].Node].Predecessors.push_back(
          std::move(Incoming));
    }
  for (auto &[Statement, At] : Points) {
    const Point Location = Locations[At.Node];
    At = {Location.Node, Location.Before + At.Before};
  }
  Flow = std::move(Compact);
}

} // namespace

std::string HighCWriter::deferredReadTest(const std::string &Name,
                                          unsigned Bytes) const {
  const std::string &Flag = DeferredUnknownFlags.at(Name);
  const auto Width = DeferredPartialWidths.find(Name);
  if (Width == DeferredPartialWidths.end())
    return Flag;
  return Flag + " >= " +
         std::to_string(Bytes ? std::min(Bytes, Width->second) : Width->second);
}

bool HighCWriter::isDeferredScalarSelect(const HighExpr &Value) {
  if (Value.Kind != ExprKind::BinOp || Value.Op != NdOp::SELECT ||
      Value.Operands.size() != 3 || !Value.Operands[0] || !Value.Type ||
      Value.Type->Kind != NdTypeKind::Int || Value.Type->IsEnum ||
      isSourceBooleanType(Value.Type))
    return false;
  // The transfer graph records the two immediate inputs. A nested selection
  // keeps ordinary expression emission, including its depth limits.
  const auto scalarArm = [&](const ExprPtr &Arm) {
    return Arm && Arm->Type && Arm->Type->Kind == NdTypeKind::Int &&
           Arm->Type->Size == Value.Type->Size &&
           !(Arm->Kind == ExprKind::BinOp && Arm->Op == NdOp::SELECT);
  };
  return scalarArm(Value.Operands[1]) && scalarArm(Value.Operands[2]);
}

const HighExpr *HighCWriter::deferredScalarSource(const HighExpr &Value) const {
  const auto Unmasked = [this](const HighExpr *E) {
    E = peelIntegerViewOps(E);
    // XOR with a literal is total and reversible. An unused updated payload
    // can travel through a loop without observing the incoming register.
    if (E && E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_XOR &&
        E->Operands.size() == 2 && E->Operands[0] && E->Operands[1])
      for (unsigned I : {0u, 1u})
        if (E->Operands[I]->Kind == ExprKind::Const)
          return peelIntegerViewOps(E->Operands[1 - I].get());
    return E;
  };
  const HighExpr *E = Unmasked(&Value);
  // A variable whose value prints where it is read is absent from the text:
  // the copy reads what that value reads.
  for (unsigned Depth = 0;
       E && Depth < limits::kMaxIntegerViewUnwrapDepth &&
       (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi);
       ++Depth) {
    const auto Forward = ValueForward.find(copyForwardName(varName(E->Var)));
    if (Forward == ValueForward.end() || !Forward->second)
      break;
    E = Unmasked(Forward->second);
  }
  return E;
}

unsigned HighCWriter::deferredPrefixDemand(const HighExpr &Value,
                                           const HighExpr &Source) {
  // Full availability can cross other casts, but a partial payload can
  // cross only operations whose low bits depend on the same input bits.
  unsigned Bytes = 8;
  const HighExpr *E = &Value;
  for (unsigned I = 0; E && I < limits::kMaxIntegerViewUnwrapDepth; ++I) {
    if (!E->Type || E->Type->Kind != NdTypeKind::Int || E->Type->IsEnum ||
        isSourceBooleanType(E->Type) || E->Type->SourceName == "bool" ||
        !E->Type->Size || E->Type->Size > 8 ||
        E->MemoryOrdering != NdMemoryOrdering::None ||
        E->MemoryAddressSpace != NdMemoryAddressSpace::Default)
      return 0;
    Bytes = std::min<unsigned>(Bytes, E->Type->Size);
    if (E == &Source)
      return Bytes;
    if (E->Operands.size() == 1 &&
        (E->Kind == ExprKind::Cast || E->Kind == ExprKind::BitCast ||
         (E->Kind == ExprKind::UnaryOp &&
          (E->Op == NdOp::INT_ZEXT || E->Op == NdOp::INT_SEXT)))) {
      E = E->Operands[0].get();
    } else if (E->Kind == ExprKind::BinOp && E->Operands.size() == 2 &&
               E->Op == NdOp::SUBBYTES && E->Operands[1] &&
               E->Operands[1]->Kind == ExprKind::Const &&
               E->Operands[1]->ConstVal == 0) {
      E = E->Operands[0].get();
    } else if (E->Kind == ExprKind::BinOp && E->Op == NdOp::INT_XOR &&
               E->Operands.size() == 2 && E->Operands[0] && E->Operands[1] &&
               (E->Operands[0]->Kind == ExprKind::Const ||
                E->Operands[1]->Kind == ExprKind::Const)) {
      E = E->Operands[E->Operands[0]->Kind == ExprKind::Const ? 1 : 0].get();
    } else {
      return 0;
    }
  }
  return 0;
}

HighCWriter::DeferredAssignment
HighCWriter::deferredAssignment(const HighExpr &Value) const {
  using c_availability::FlagWrite;
  // A selected scalar transports the availability of the arm taken. A
  // straight-line proof cannot establish which incoming flag it copied.
  if (isDeferredScalarSelect(Value) || knownVoidCall(Value) ||
      isDeferredUnknownInput(&Value))
    return {FlagWrite::Unknown, {}};
  const HighExpr *Source = deferredScalarSource(Value);
  if (Source &&
      (Source->Kind == ExprKind::Var || Source->Kind == ExprKind::Phi)) {
    std::string Name = copyForwardName(varName(Source->Var));
    if (DeferredUnknownFlags.count(Name)) {
      const unsigned Bytes = DeferredPartialWidths.count(Name)
                                 ? deferredPrefixDemand(Value, *Source)
                                 : 0;
      return {FlagWrite::Copy, std::move(Name), Bytes};
    }
  }
  return {FlagWrite::Known, {}};
}

void HighCWriter::buildAvailabilityFlow(const HighFunc &Func) {
  using namespace c_availability;
  if (DeferredUnknownFlags.empty())
    return;
  auto &Flow = AvailabilityFlow.emplace();

  // A name has one C local identity, including different HighIR occurrences
  // of that local. Constant identities include their exact machine width.
  auto Local = [&](llvm::StringRef Name) {
    const size_t Next = AvailabilityValues.size() + 1;
    return AvailabilityValues.try_emplace(Name, Next).first->second;
  };
  for (const auto &[Name, Flag] : DeferredUnknownFlags)
    Local(Name);
  llvm::StringSet<> Addressed;
  llvm::SmallVector<const HighExpr *> Choices;
  std::function<void(const HighExpr &, bool)> InspectExpr;
  InspectExpr = [&](const HighExpr &E, bool Address) {
    Address |= E.Kind == ExprKind::Addr;
    if (E.Kind == ExprKind::BinOp && E.Op == NdOp::SELECT &&
        E.Operands.size() == 3 && E.Operands[0] && E.Operands[1] &&
        E.Operands[2])
      Choices.push_back(&E);
    if (Address && (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi))
      Addressed.insert(varName(E.Var));
    if (E.Kind == ExprKind::Call && libc::isReturnsTwiceFunction(E.CallTarget))
      Flow.Complete = false;
    E.forEachChildExpr([&](const ExprPtr &Child) {
      if (Child)
        InspectExpr(*Child, Address);
    });
  };
  llvm::DenseMap<va_t, llvm::SmallVector<const HighStmt *, 2>> Labels;
  // The nodes of each landing pad's label, which the calls that unwind into
  // it enter (below).
  std::map<va_t, std::vector<size_t>> PadNodes;
  llvm::DenseMap<const HighStmt *, const HighStmt *> SignBeforeOverflow;
  llvm::SmallVector<const HighStmt *> HandlerEntries;
  llvm::DenseSet<const HighStmt *> OmittedCopies;
  std::function<void(const std::vector<HighStmt> &, va_t)> InspectList;
  InspectList = [&](const std::vector<HighStmt> &Body, va_t Parent) {
    va_t Previous = Parent;
    const HighStmt *Prior = nullptr;
    for (const HighStmt &S : Body) {
      if (Prior && S.Kind == StmtKind::Assign && S.Val &&
          S.Val->Op == NdOp::INT_SBOR && Prior->Kind == StmtKind::Assign &&
          Prior->Val && Prior->Val->Op == NdOp::INT_SLESS &&
          !GotoTargets.count(S.Addr) && !LandingPadLabels.count(S.Addr) &&
          !CatchContinuationLabels.count(S.Addr))
        SignBeforeOverflow.try_emplace(&S, Prior);
      // writeStmts omits the unaddressed PHI copies after a terminal
      // call. No branch or exception can enter these synthetic copies.
      // An addressed join following them can have real predecessors.
      if (Prior && S.Kind == StmtKind::Assign && !S.Addr && S.IsPhiCopy &&
          (OmittedCopies.contains(Prior) ||
           (Prior->Kind == StmtKind::Call && isNoReturnCallStmt(*Prior) &&
            !stmtSuppressedAsDead(*Prior) && !stmtHiddenFromC(*Prior))))
        OmittedCopies.insert(&S);
      Prior = &S;
      // The writer emits the first occurrence. Branch presentation can
      // reverse distinct occurrences, so each candidate becomes an entry.
      if (S.Addr != Previous && GotoTargets.count(S.Addr))
        Labels[S.Addr].push_back(&S);
      Previous = S.Addr;
      if (S.Kind == StmtKind::SEHTry) {
        // An except body is an independent entry. It cannot assume
        // any assignment made before or during the protected range.
        // A finally also intercepts normal exits and needs other edges.
        if (!S.EHIsReducible || S.EHClauses.empty() ||
            S.EHClauseBodies.size() != S.EHClauses.size())
          Flow.Complete = false;
        else
          for (size_t I = 0; I < S.EHClauses.size(); ++I) {
            if (S.EHClauses[I].Kind != HighEHClauseKind::SEHExcept ||
                S.EHClauseBodies[I].empty()) {
              Flow.Complete = false;
              break;
            }
            HandlerEntries.push_back(&S.EHClauseBodies[I].front());
          }
      } else if (!S.EHClauseBodies.empty() || !S.EHClauses.empty())
        Flow.Complete = false;
      if (S.Kind == StmtKind::CxxTry || S.LeavesTry || S.AbnormalExit ||
          !S.CxxContinuationReturnTargets.empty())
        Flow.Complete = false;
      forEachExprAndFilter(S, [&](const ExprPtr &E) {
        if (E)
          InspectExpr(*E, false);
      });
      InspectList(S.Body, S.Addr);
      InspectList(S.ElseBody, 0);
      for (const SwitchCase &C : S.Cases)
        InspectList(C.Body, 0);
      InspectList(S.DefaultBody, 0);
      for (const auto &Clause : S.EHClauseBodies)
        InspectList(Clause, 0);
    }
  };
  InspectList(Func.Body, 0);
  if (!Flow.Complete)
    return;

  HighFlowGraph Structured(Func.Body, [&](const HighStmt &S) {
    // Omitted copies cannot reintroduce a fallthrough edge at the
    // next label when disconnected statements become independent roots.
    return (S.Kind == StmtKind::Goto && S.GotoTarget == InvalidVA) ||
           isNoReturnCallStmt(S) || OmittedCopies.contains(&S);
  });
  Flow.Complete = Structured.Complete;
  if (!Flow.Complete)
    return;
  Flow.Nodes.resize(Structured.Nodes.size());
  Flow.Nodes[Structured.Entry].Entry = true;
  for (const HighStmt *Handler : HandlerEntries) {
    size_t N = Structured.NodeOf.at(Handler);
    if (Handler->Kind == StmtKind::DoWhile)
      N = Structured.Nodes[N].Successors.front();
    Flow.Nodes[N].Entry = true;
  }
  for (const auto &[Address, Candidates] : Labels)
    if (Candidates.size() > 1)
      for (const HighStmt *S : Candidates) {
        size_t N = Structured.NodeOf.at(S);
        // The do-while's label enters its body, before the trailing test.
        if (S->Kind == StmtKind::DoWhile)
          N = Structured.Nodes[N].Successors.front();
        Flow.Nodes[N].Entry = true;
      }

  llvm::StringMap<TypeRef> ParameterTypes;
  for (size_t I = 0; I < Func.Params.size(); ++I) {
    MedVar Param;
    Param.Kind = MedVar::Param;
    Param.Id = static_cast<int>(I);
    ParameterTypes.try_emplace(varName(Param), emittedParamType(Func, I));
  }
  for (const auto &[Offset, Slot] : FrameSlots)
    Addressed.insert(Slot.Name);
  llvm::DenseSet<Value> PredicateValues;
  std::vector<std::string> PredicateNames;
  auto Scalar = [&](const HighExpr &E) -> std::optional<Value> {
    if (!E.Type || E.Type->Kind != NdTypeKind::Int || E.Type->IsEnum ||
        !E.Type->Size)
      return std::nullopt;
    if (E.Kind == ExprKind::Const)
      return Local("#" + std::to_string(E.Type->Size) + ":" +
                   std::to_string(E.ConstVal));
    if (E.Kind != ExprKind::Var && E.Kind != ExprKind::Phi)
      return std::nullopt;
    std::string Name = varName(E.Var);
    // A value-forwarded temporary is absent from C. Resolve one exact
    // scalar spelling at its use, then require the printed local itself
    // to satisfy the ordinary identity checks. Never forward a destination.
    if (auto It = ValueForward.find(Name); It != ValueForward.end()) {
      const HighExpr *From = It->second;
      if (!From ||
          (From->Kind != ExprKind::Var && From->Kind != ExprKind::Phi) ||
          !From->Type || From->Type->Kind != NdTypeKind::Int ||
          From->Type->IsEnum || From->Type->Size != E.Type->Size ||
          copyForwardName(Name) != Name || FieldForward.count(Name) ||
          Addressed.contains(Name) || DeferredUnknownFlags.count(Name) ||
          UnknownOnlyNames.count(Name))
        return std::nullopt;
      Name = varName(From->Var);
    }
    if (Addressed.contains(Name) || copyForwardName(Name) != Name ||
        FieldForward.count(Name) || ValueForward.count(Name) ||
        ProjectedResultNames.count(Name) || FrameAliases.count(Name) ||
        frameStorageSlotNamed(Name) || CatchAliasTemps.count(Name) ||
        UnknownOnlyNames.count(Name))
      return std::nullopt;
    const auto LocalType = DeclaredCTypes.find(Name);
    const auto ParameterType = ParameterTypes.find(Name);
    const TypeRef Declared =
        LocalType != DeclaredCTypes.end()       ? LocalType->second
        : ParameterType != ParameterTypes.end() ? ParameterType->second
                                                : nullptr;
    if (!Declared || Declared->Kind != NdTypeKind::Int || Declared->IsEnum ||
        Declared->Size != E.Type->Size)
      return std::nullopt;
    const Value ID = Local(Name);
    if (PredicateValues.insert(ID).second)
      PredicateNames.push_back(Name);
    return ID;
  };
  auto Comparison = [&](const HighExpr &Condition) -> std::optional<Predicate> {
    const HighExpr *E = &Condition;
    bool Inverted = false;
    while (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
           E->Operands.size() == 1 && E->Operands[0]) {
      Inverted = !Inverted;
      E = E->Operands[0].get();
    }
    if (E->Kind == ExprKind::Var || E->Kind == ExprKind::Phi) {
      const auto V = Scalar(*E);
      if (!V)
        return std::nullopt;
      return Predicate{*V, Local("#" + std::to_string(E->Type->Size) + ":0"),
                       unsigned(E->Type->Size) * 8,
                       uint8_t(Inverted ? Equal : Less | Greater), false};
    }
    if (E->Kind != ExprKind::BinOp || E->Operands.size() != 2 ||
        !E->Operands[0] || !E->Operands[1])
      return std::nullopt;
    const auto Relation = comparisonRelation(E->Op);
    if (!Relation)
      return std::nullopt;
    const auto [Mask, Signed] = *Relation;
    const HighExpr *Left = E->Operands[0].get();
    const HighExpr *Right = E->Operands[1].get();
    if (E->Op == NdOp::INT_EQUAL || E->Op == NdOp::INT_NOTEQUAL) {
      if (Left->Kind == ExprKind::Const && !Left->ConstVal)
        std::swap(Left, Right);
      // The whole subtraction/xor is zero iff its inputs are equal. A
      // truncated difference cannot establish equality of the whole words.
      if (Right->Kind == ExprKind::Const && !Right->ConstVal &&
          Left->Kind == ExprKind::BinOp &&
          (Left->Op == NdOp::INT_SUB || Left->Op == NdOp::INT_XOR) &&
          Left->Type && Right->Type && Left->Type->Size == Right->Type->Size &&
          Left->Operands.size() == 2 && Left->Operands[0] &&
          Left->Operands[1] && Left->Operands[0]->Type &&
          Left->Operands[1]->Type &&
          Left->Operands[0]->Type->Size == Left->Type->Size &&
          Left->Operands[1]->Type->Size == Left->Type->Size) {
        Right = Left->Operands[1].get();
        Left = Left->Operands[0].get();
      }
    }
    const auto L = Scalar(*Left), R = Scalar(*Right);
    if (!L || !R || Left->Type->Size != Right->Type->Size)
      return std::nullopt;
    return Predicate{*L, *R, unsigned(Left->Type->Size) * 8,
                     uint8_t(Inverted ? Any ^ Mask : Mask), Signed};
  };

  // Only branch operands need predicate kills. Unknown payload transport
  // retains every actual flag write, including narrowed integer copies.
  struct SelectedBranch {
    Predicate Test;
    std::optional<Predicate> TrueArm;
    std::optional<Predicate> FalseArm;
    bool Inverted;
  };
  // Lazy arm tests are observation predicates too. Discover them before
  // indexing ordinary copies and definitions, including earlier writes.
  for (const auto *Choice : Choices)
    if (auto Test = Comparison(*Choice->Operands[0]))
      SelectTests.try_emplace(Choice, *Test);
  llvm::DenseMap<size_t, SelectedBranch> Branches;
  std::vector<std::optional<Predicate>> Conditions(Flow.Nodes.size());
  for (size_t I = 1; I < Structured.Nodes.size(); ++I) {
    const HighStmt &S = *Structured.Nodes[I].Statement;
    if (S.Cond && !Analysis.DeadStmts.count(&S) &&
        (S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse ||
         S.Kind == StmtKind::While || S.Kind == StmtKind::DoWhile ||
         S.Kind == StmtKind::For)) {
      Conditions[I] = Comparison(*S.Cond);
      const HighExpr *E = S.Cond.get();
      bool Inverted = false;
      while (E->Kind == ExprKind::UnaryOp && E->Op == NdOp::BOOL_NOT &&
             E->Operands.size() == 1 && E->Operands[0]) {
        E = E->Operands.front().get();
        Inverted = !Inverted;
      }
      if (auto It = SelectTests.find(E); It != SelectTests.end() && E->Type &&
                                         E->Type->Kind == NdTypeKind::Int &&
                                         !E->Type->IsEnum) {
        // A narrowed result can be zero even when the chosen value is not.
        auto Arm = [&](const HighExpr &A) -> std::optional<Predicate> {
          if (!A.Type || A.Type->Kind != NdTypeKind::Int ||
              A.Type->Size != E->Type->Size)
            return std::nullopt;
          return Comparison(A);
        };
        Branches.try_emplace(I, SelectedBranch{It->second, Arm(*E->Operands[1]),
                                               Arm(*E->Operands[2]), Inverted});
      }
    }
    // An exact deferred copy can rename a predicate operand. Index its
    // source before collecting writes, including writes earlier in the body.
    // Other exact copies are indexed from the predicate worklist below.
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi) &&
        DeferredUnknownFlags.count(varName(S.Dst->Var)) &&
        (S.Val->Kind == ExprKind::Var || S.Val->Kind == ExprKind::Phi))
      Scalar(*S.Val);
  }
  struct RelationAssignment {
    Predicate Comparison;
    Predicate TrueValue;
  };
  // Index candidate definitions once, then follow only predicate dependencies.
  // A stored difference can precede the Boolean comparison that first gives
  // its destination a predicate role; source order is not a proof boundary.
  llvm::StringMap<llvm::SmallVector<size_t, 1>> Definitions;
  for (size_t I = 1; I < Structured.Nodes.size(); ++I) {
    const HighStmt &S = *Structured.Nodes[I].Statement;
    if (S.Kind != StmtKind::Assign || !S.Dst || !S.Val ||
        (S.Dst->Kind != ExprKind::Var && S.Dst->Kind != ExprKind::Phi))
      continue;
    const auto &E = *S.Val;
    if (E.Kind == ExprKind::Var || E.Kind == ExprKind::Phi ||
        (E.Kind == ExprKind::BinOp &&
         (comparisonRelation(E.Op) || E.Op == NdOp::INT_SBOR ||
          E.Op == NdOp::INT_SUB || E.Op == NdOp::INT_XOR)) ||
        (E.Kind == ExprKind::UnaryOp && E.Op == NdOp::BOOL_NOT))
      Definitions[varName(S.Dst->Var)].push_back(I);
  }
  llvm::DenseMap<size_t, RelationAssignment> Relations;
  llvm::DenseMap<size_t, Assignment> Copies;
  for (size_t K = 0; K < PredicateNames.size(); ++K) {
    const auto Defined = Definitions.find(PredicateNames[K]);
    if (Defined == Definitions.end())
      continue;
    for (const size_t I : Defined->second) {
      const HighStmt &S = *Structured.Nodes[I].Statement;
      if (stmtSuppressedAsDead(S) || stmtHiddenFromC(S))
        continue;
      if (ValueForward.count(varName(S.Dst->Var)))
        continue;
      const auto Destination = Scalar(*S.Dst);
      if (!Destination)
        continue;
      if (S.Val->Kind == ExprKind::Var || S.Val->Kind == ExprKind::Phi) {
        if (auto Source = Scalar(*S.Val);
            Source && S.Val->Type->Size == S.Dst->Type->Size &&
            !DeferredUnknownFlags.count(varName(S.Dst->Var)) &&
            !isSourceBooleanType(S.Dst->Type))
          Copies.try_emplace(I, Assignment{*Destination, *Source,
                                           unsigned(S.Dst->Type->Size) * 8});
        continue;
      }
      if (auto At = SignBeforeOverflow.find(&S);
          At != SignBeforeOverflow.end()) {
        // No alternate entry between the two writes. Publish N != V at
        // the second write only if computing N preserved both inputs.
        const HighStmt &Sign = *At->second;
        if (!Sign.Dst ||
            (Sign.Dst->Kind != ExprKind::Var &&
             Sign.Dst->Kind != ExprKind::Phi) ||
            stmtSuppressedAsDead(Sign) || stmtHiddenFromC(Sign) ||
            ValueForward.count(varName(Sign.Dst->Var)) ||
            DeferredUnknownFlags.count(varName(Sign.Dst->Var)) ||
            DeferredUnknownFlags.count(varName(S.Dst->Var)))
          continue;
        auto N = Scalar(*Sign.Dst);
        if (!N || N == Destination || Sign.Dst->Type->Size != S.Dst->Type->Size)
          continue;
        auto Order = signedOrderFromFlags(
            HighExpr::makeBinop(NdOp::INT_NOTEQUAL, Sign.Val, S.Val));
        if (!Order)
          continue;
        auto Test = Comparison(*Order);
        if (Test && Test->Left != *N && Test->Right != *N)
          Relations.try_emplace(
              I, RelationAssignment{*Test,
                                    {*N, *Destination,
                                     unsigned(S.Dst->Type->Size) * 8,
                                     Less | Greater, false}});
        continue;
      }
      auto Test = Comparison(*S.Val);
      uint8_t TrueMask = Less | Greater;
      const auto &E = *S.Val;
      if (!Test && E.Kind == ExprKind::BinOp &&
          (E.Op == NdOp::INT_SUB || E.Op == NdOp::INT_XOR) && E.Type &&
          E.Type->Size == S.Dst->Type->Size && E.Operands.size() == 2 &&
          E.Operands[0] && E.Operands[1] && E.Operands[0]->Type &&
          E.Operands[1]->Type && E.Operands[0]->Type->Size == E.Type->Size &&
          E.Operands[1]->Type->Size == E.Type->Size) {
        const auto L = Scalar(*E.Operands[0]), R = Scalar(*E.Operands[1]);
        if (L && R) {
          Test = Predicate{*L, *R, unsigned(E.Type->Size) * 8, Equal, false};
          TrueMask = Equal;
        }
      }
      if (!Test)
        continue;
      const Value Zero = Local("#" + std::to_string(S.Dst->Type->Size) + ":0");
      Relations.try_emplace(I,
                            RelationAssignment{*Test,
                                               {*Destination, Zero,
                                                unsigned(S.Dst->Type->Size) * 8,
                                                TrueMask, false}});
    }
  }
  auto Transfer = [&](Value Destination, const HighExpr &Rhs) {
    Assignment A;
    A.Destination = Destination;
    const auto Write = deferredAssignment(Rhs);
    A.Availability = Write.Availability;
    const HighExpr *Source = deferredScalarSource(Rhs);
    if (Source &&
        (Source->Kind == ExprKind::Var || Source->Kind == ExprKind::Phi) &&
        copyForwardName(varName(Source->Var)) != varName(Source->Var)) {
      // CopyForward may be erased during emission. It cannot supply a
      // stable availability source for a cross-statement proof.
      A.Availability = FlagWrite::Unknown;
    } else if (Write.Availability == FlagWrite::Copy) {
      A.Source = Local(Write.Source);
    }
    return A;
  };
  Flow.Nodes.reserve(Flow.Nodes.size() +
                     2 * (Relations.size() + Branches.size()));
  for (size_t I = 1; I < Structured.Nodes.size(); ++I) {
    const HighStmt &S = *Structured.Nodes[I].Statement;
    Node &N = Flow.Nodes[I];
    AvailabilityPoints[&S] = {I, 0};
    if (CatchContinuationLabels.count(S.Addr))
      N.Entry = true;
    if (LandingPadLabels.count(S.Addr))
      PadNodes[S.Addr].push_back(I);
    // These structural statements are absent from C, rather than a test
    // whose taken body can publish a flag. Bypass them as the writer does.
    if ((S.Kind == StmtKind::If || S.Kind == StmtKind::IfElse) && !S.Cond)
      Flow.Complete = false;
    if (S.Kind == StmtKind::Switch && !S.SwitchExpr)
      Flow.Complete = false;
    if (Analysis.DeadStmts.count(&S) &&
        (!S.Body.empty() || !S.ElseBody.empty() || !S.Cases.empty() ||
         !S.DefaultBody.empty()))
      Flow.Complete = false;
    if (S.Kind == StmtKind::Assign && S.Dst && S.Val &&
        (S.Dst->Kind == ExprKind::Var || S.Dst->Kind == ExprKind::Phi)) {
      const std::string Name = varName(S.Dst->Var);
      const auto ID = AvailabilityValues.find(Name);
      if (ID != AvailabilityValues.end()) {
        Assignment A;
        A.Destination = ID->second;
        if (const auto Copy = Copies.find(I); Copy != Copies.end())
          A = Copy->second;
        if (DeferredUnknownFlags.count(Name) && !stmtSuppressedAsDead(S) &&
            !stmtHiddenFromC(S)) {
          A = Transfer(A.Destination, *S.Val);
          if ((S.Val->Kind == ExprKind::Var || S.Val->Kind == ExprKind::Phi) &&
              S.Val->Type && S.Dst->Type &&
              S.Val->Type->Size == S.Dst->Type->Size)
            if (auto Copy = Scalar(*S.Val)) {
              A.Source = *Copy;
              A.CopyBits = unsigned(S.Val->Type->Size) * 8;
            }
        }
        N.Assignments.push_back(A);
      }
    }
    // Multi-output intrinsics write ordinary scalar locals too. No
    // previously tested comparison about those locals survives the write.
    forEachRhsExprAndFilter(S, [&](const ExprPtr &Root) {
      std::function<void(const HighExpr &)> Outputs = [&](const HighExpr &E) {
        for (const MedVar &Output : E.IntrinsicOutputs) {
          const auto ID = AvailabilityValues.find(varName(Output));
          if (ID != AvailabilityValues.end())
            N.Assignments.push_back(
                {ID->second, std::nullopt, 0, FlagWrite::None});
        }
        E.forEachChildExpr([&](const ExprPtr &Child) {
          if (Child)
            Outputs(*Child);
        });
      };
      if (Root)
        Outputs(*Root);
    });
    if (S.Kind == StmtKind::Assign && S.Val && N.Assignments.size() == 1 &&
        N.Assignments.front().Availability == FlagWrite::Unknown &&
        isDeferredScalarSelect(*S.Val) && SelectTests.contains(S.Val.get())) {
      const Value Destination = N.Assignments.front().Destination;
      N.Assignments.clear();
      const auto True = Transfer(Destination, *S.Val->Operands[1]);
      const auto False = Transfer(Destination, *S.Val->Operands[2]);
      const size_t Join =
          Flow.appendSelect(I, SelectTests.lookup(S.Val.get()), True, False);
      for (const size_t Next : Structured.Nodes[I].Successors)
        Flow.Nodes[Next].Predecessors.emplace_back().Predecessor = Join;
      continue;
    }
    if (const auto Branch = Branches.find(I); Branch != Branches.end()) {
      // The result of (test ? a : b) constrains only the arm selected.
      const auto &Choice = Branch->second;
      for (bool Taken : {true, false}) {
        const size_t Arm = Flow.Nodes.size();
        Edge &Test = Flow.Nodes.emplace_back().Predecessors.emplace_back();
        Test.Predecessor = I;
        Test.Condition = Choice.Test;
        if (!Taken)
          Test.Condition->Allowed ^= Any;
        for (size_t K = 0; K < Structured.Nodes[I].Successors.size(); ++K) {
          Node &Next = Flow.Nodes[Structured.Nodes[I].Successors[K]];
          Edge &E = Next.Predecessors.emplace_back();
          E.Predecessor = Arm;
          E.Condition = Taken ? Choice.TrueArm : Choice.FalseArm;
          if (E.Condition && (bool(K) != Choice.Inverted))
            E.Condition->Allowed ^= Any;
        }
      }
      continue;
    }
    if (const auto Relation = Relations.find(I); Relation != Relations.end()) {
      // C evaluates the operands before writing the result. Publish only
      // the exact zero/nonzero relation after the write, retaining the old
      // operands when a later statement changes them. A stored sub/xor
      // supplies equality of whole-width inputs, not its arithmetic value.
      const auto Writes = std::move(N.Assignments);
      for (const bool Taken : {true, false}) {
        Node Outcome;
        Outcome.Assignments = Writes;
        Edge Test;
        Test.Predecessor = I;
        Test.Condition = Relation->second.Comparison;
        if (!Taken)
          Test.Condition->Allowed ^= Any;
        Outcome.Predecessors.push_back(std::move(Test));
        const size_t OutcomeIndex = Flow.Nodes.size();
        Flow.Nodes.push_back(std::move(Outcome));
        for (const size_t Next : Structured.Nodes[I].Successors) {
          Edge Result;
          Result.Predecessor = OutcomeIndex;
          Result.Condition = Relation->second.TrueValue;
          if (!Taken)
            Result.Condition->Allowed ^= Any;
          Flow.Nodes[Next].Predecessors.push_back(std::move(Result));
        }
      }
      continue;
    }
    for (size_t K = 0; K < Structured.Nodes[I].Successors.size(); ++K) {
      Edge E;
      E.Predecessor = I;
      E.Condition = Conditions[I];
      if (E.Condition && K)
        E.Condition->Allowed ^= Any;
      Flow.Nodes[Structured.Nodes[I].Successors[K]].Predecessors.push_back(
          std::move(E));
    }
  }
  // The unwinder enters a landing pad from each call HighC enters it from
  // (writeItaniumInvoke), after the copies of the pad's joins (MedToHigh)
  // and before the call writes its own result: the edge leaves a copy of the
  // call's node without its assignments. A pad no such call reaches is
  // entered as an unknown root.
  std::map<size_t, size_t> BeforeCalls;
  auto BeforeCall = [&](size_t Invoke) {
    if (const auto It = BeforeCalls.find(Invoke); It != BeforeCalls.end())
      return It->second;
    Node Before;
    Before.Predecessors = Flow.Nodes[Invoke].Predecessors;
    Before.Entry = Flow.Nodes[Invoke].Entry;
    Before.Barrier = Flow.Nodes[Invoke].Barrier;
    const size_t Index = Flow.Nodes.size();
    Flow.Nodes.push_back(std::move(Before));
    BeforeCalls.emplace(Invoke, Index);
    return Index;
  };
  for (const auto &[Address, Nodes] : PadNodes) {
    std::vector<size_t> Invokes;
    for (const auto &[Statement, Invoke] : ItaniumInvokes)
      if (Invoke.Landing == Address)
        if (const auto At = AvailabilityPoints.find(Statement);
            At != AvailabilityPoints.end())
          Invokes.push_back(At->second.Node);
    for (const size_t Pad : Nodes) {
      if (Invokes.empty()) {
        Flow.Nodes[Pad].Entry = true;
        continue;
      }
      for (const size_t Invoke : Invokes) {
        Edge E;
        E.Predecessor = BeforeCall(Invoke);
        Flow.Nodes[Pad].Predecessors.push_back(std::move(E));
      }
    }
  }
  // An unconnected statement can be an entry omitted by structural recovery.
  // Do not use its lack of predecessors as an unreachable-path proof.
  for (Node &N : Flow.Nodes)
    if (N.Predecessors.empty())
      N.Entry = true;
  if (Flow.Complete)
    compactFlow(Flow, AvailabilityPoints);
}

bool HighCWriter::deferredValueAvailable(llvm::StringRef Name) {
  if (!EmittingStmt || EmittingStmt->Kind == StmtKind::SEHTry ||
      !AvailabilityFlow || !AvailabilityFlow->Complete)
    return false;
  const auto Point = AvailabilityPoints.find(EmittingStmt);
  const auto Value = AvailabilityValues.find(Name);
  return Point != AvailabilityPoints.end() &&
         Value != AvailabilityValues.end() &&
         c_availability::availableBefore(*AvailabilityFlow, Point->second,
                                         Value->second, SelectedArm);
}

} // namespace neverd
