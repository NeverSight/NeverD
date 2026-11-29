//===- HighFlowOracle.cpp - Structured flow versus MedIR edges ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Every statement keeps the address of the MedIR block it came from, so the
/// block pairs that structured flow runs through can be checked against the
/// MedIR edges: a pair no edge joins is a path the structuring invented, an
/// edge it never takes is a path it lost.  PHI copies, statements without an
/// address, jumps and empty label anchors are transparent: they belong to
/// whichever edge passes through them.  A statement that does not return, such
/// as `int 0x29` or a call that ends a MedIR block, ends its path.  A lost PHI
/// copy is not detected.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/high/HighFlowOracle.h"

#include "HighFlowGraph.h"

#include "neverd/ir/Limits.h"
#include "neverd/libc/LibCNames.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace neverd {

void reportHighFlowOracle(const HighFunc &Func, const MedFunc &Med,
                          llvm::StringRef Stage) {
  const char *Mode = std::getenv("NEVERD_HIGH_FLOW_ORACLE");
  if (!Mode)
    return;
  const bool Detail = Mode[0] == '2';
  const std::string StageName = Stage.str();
  const auto Entry = static_cast<unsigned long long>(Med.Entry);

  std::map<va_t, int> Owner;
  std::map<int, size_t> Index;
  for (size_t I = 0; I < Med.Blocks.size(); ++I) {
    const MedBlock &B = Med.Blocks[I];
    Index[B.Id] = I;
    if (B.StartAddr)
      Owner.emplace(B.StartAddr, B.Id);
    for (const MedOp &Op : B.Ops)
      if (Op.Addr)
        Owner.emplace(Op.Addr, B.Id);
  }
  std::set<std::pair<int, int>> Edges;
  for (const MedBlock &B : Med.Blocks)
    for (int S : B.Succs)
      Edges.insert({B.Id, S});

  // A call that ends a block with no successors does not return, and a copy
  // of it elsewhere, often without an address, ends its path as well; so
  // does a call to a routine known never to return.
  auto CallOf = [](const HighStmt &S) -> const ExprPtr * {
    if (S.Kind != StmtKind::Call && S.Kind != StmtKind::Assign &&
        S.Kind != StmtKind::ExprStmt)
      return nullptr;
    const ExprPtr &E = S.Kind == StmtKind::Call ? S.CallExpr : S.Val;
    return E && E->Kind == ExprKind::Call ? &E : nullptr;
  };
  std::set<va_t> FinalCalls;
  for (const MedBlock &B : Med.Blocks) {
    if (!B.Succs.empty())
      continue;
    auto Last = std::find_if(B.Ops.rbegin(), B.Ops.rend(),
                             [](const MedOp &Op) { return !Op.Dead; });
    if (Last != B.Ops.rend() &&
        (Last->Opcode == NdOp::CALL || Last->Opcode == NdOp::INDIR_CALL))
      FinalCalls.insert(Last->Addr);
  }
  std::set<std::string> NoReturn;
  walkStmts(Func.Body, [&](const HighStmt &S) {
    if (const ExprPtr *Call = CallOf(S);
        Call && FinalCalls.count(S.Addr) && !(*Call)->CallTarget.empty())
      NoReturn.insert((*Call)->CallTarget);
  });
  const HighFlowGraph G(Func.Body, [&](const HighStmt &S) {
    const ExprPtr *Call = CallOf(S);
    if (!Call)
      return false;
    const std::string &Callee = (*Call)->CallTarget;
    return isTerminatingHighCall(*Call) || (*Call)->DoesNotReturn ||
           (!Callee.empty() && (NoReturn.count(Callee) ||
                                ((*Call)->IntrinsicId == Intrinsic::None &&
                                 libc::isNoReturnWhereverDefined(Callee))));
  });
  if (!G.Complete) {
    std::fprintf(stderr, "FLOWORACLE stage=%s entry=%llx incomplete\n",
                 StageName.c_str(), Entry);
    return;
  }

  // A block of nothing but empty blocks and removed statements is a group
  // of labels; it runs nothing of its own.
  std::function<bool(const HighStmt &)> RunsNothing = [&](const HighStmt &S) {
    if (S.Kind == StmtKind::Nop)
      return true;
    return S.Kind == StmtKind::Block &&
           std::all_of(S.Body.begin(), S.Body.end(), RunsNothing);
  };

  // Jumps and empty label anchors run nothing of a block of their own, and
  // a loop test may run at the loop's latch while carrying one address.  An
  // if tests in the block of its branch: when it merges the tests of several
  // blocks (`a || b`) it names the first, and the others keep no statement,
  // which `Reaches` crosses.  Counting it keeps a block that is only a test
  // in the check, so that an edge into it can be found missing.
  auto BlockOf = [&](size_t N) -> int {
    const HighStmt *S = G.Nodes[N].Statement;
    if (!S || S->IsPhiCopy || !S->Addr || S->Addr == InvalidVA)
      return -1;
    switch (S->Kind) {
    case StmtKind::If:
    case StmtKind::IfElse:
      if (!S->Cond)
        return -1;
      break;
    case StmtKind::Goto:
    case StmtKind::Break:
    case StmtKind::Continue:
    case StmtKind::Nop:
    // A try opens protection and runs nothing; its address names its range.
    case StmtKind::SEHTry:
    case StmtKind::CxxTry:
    case StmtKind::ItaniumTry:
    case StmtKind::While:
    case StmtKind::DoWhile:
    case StmtKind::For:
    case StmtKind::Switch:
      return -1;
    case StmtKind::Block:
      if (RunsNothing(*S))
        return -1;
      break;
    default:
      break;
    }
    auto It = Owner.find(S->Addr);
    return It == Owner.end() ? -1 : It->second;
  };
  const size_t Count = G.Nodes.size();

  std::set<int> Present;
  for (size_t N = 0; N < Count; ++N)
    if (const int B = BlockOf(N); B >= 0)
      Present.insert(B);
  std::set<std::pair<int, int>> Pairs;
  std::set<int> ExitFrom;
  for (size_t N = 0; N < Count; ++N) {
    const int A = BlockOf(N);
    if (A < 0)
      continue;
    std::vector<size_t> Work(G.Nodes[N].Successors.begin(),
                             G.Nodes[N].Successors.end());
    std::set<size_t> Seen;
    while (!Work.empty()) {
      const size_t M = Work.back();
      Work.pop_back();
      if (!Seen.insert(M).second)
        continue;
      const HighStmt *T = G.Nodes[M].Statement;
      if (M == 0 || (T && T->Kind == StmtKind::Return))
        ExitFrom.insert(A);
      const int B = BlockOf(M);
      if (B < 0) {
        Work.insert(Work.end(), G.Nodes[M].Successors.begin(),
                    G.Nodes[M].Successors.end());
        continue;
      }
      if (B != A)
        Pairs.insert({A, B});
    }
  }

  // An edge may run through blocks with no statement left.
  auto Reaches = [&](int From, int To) {
    std::vector<int> Work{From};
    std::set<int> Seen{From};
    while (!Work.empty()) {
      const int X = Work.back();
      Work.pop_back();
      auto It = Index.find(X);
      if (It == Index.end())
        continue;
      for (int S : Med.Blocks[It->second].Succs) {
        if (S == To)
          return true;
        if (!Present.count(S) && Seen.insert(S).second)
          Work.push_back(S);
      }
    }
    return false;
  };
  auto Start = [&](int B) {
    auto It = Index.find(B);
    return It == Index.end() ? 0ULL
                             : static_cast<unsigned long long>(
                                   Med.Blocks[It->second].StartAddr);
  };
  // A block without successors never runs into the next statement; a pair
  // from it is the dead fall-through after a call that does not return.
  auto Ends = [&](int B) {
    auto It = Index.find(B);
    return It != Index.end() && Med.Blocks[It->second].Succs.empty();
  };
  // Blocks from which every path returns: a copied return tail need not keep
  // their addresses.
  std::map<int, bool> ReturnOnly;
  std::function<bool(int, int)> Returns = [&](int B, int Depth) {
    if (auto It = ReturnOnly.find(B); It != ReturnOnly.end())
      return It->second;
    auto It = Index.find(B);
    if (It == Index.end() ||
        Depth > ::neverd::limits::ir::
                    kHighFlowOracleReportHighFlowOracleReturnsDepthLimit)
      return false;
    ReturnOnly[B] = false;
    bool All = true;
    for (int S : Med.Blocks[It->second].Succs)
      All = All && Returns(S, Depth + 1);
    return ReturnOnly[B] = All;
  };

  // A copy of B's work runs B's statements on A's path although none of
  // them names B: a tail duplicated over a jump takes the jump's address, so
  // it reads as A's own work, and work sunk into both arms has no address.
  // The edge is taken if a path from A runs such a statement equal to B's
  // first one.
  auto SameStatement = [](const HighStmt &X, const HighStmt &Y) {
    auto Eq = [](const ExprPtr &P, const ExprPtr &Q) {
      return (!P && !Q) || (P && Q && P->structuralEq(*Q));
    };
    return X.Kind == Y.Kind && Eq(X.Dst, Y.Dst) && Eq(X.Val, Y.Val) &&
           Eq(X.CallExpr, Y.CallExpr) && Eq(X.StoreAddr, Y.StoreAddr) &&
           Eq(X.StoreVal, Y.StoreVal) && Eq(X.RetVal, Y.RetVal);
  };
  auto CopiedInto = [&](int A, int B) {
    const HighStmt *First = nullptr;
    for (size_t N = 0; N < Count && !First; ++N)
      if (BlockOf(N) == B)
        First = G.Nodes[N].Statement;
    if (!First)
      return false;
    for (size_t N = 0; N < Count; ++N) {
      if (BlockOf(N) != A)
        continue;
      std::vector<size_t> Work{N};
      std::set<size_t> Seen;
      while (!Work.empty()) {
        const size_t M = Work.back();
        Work.pop_back();
        const int Owner = BlockOf(M);
        if (!Seen.insert(M).second || (Owner >= 0 && Owner != A))
          continue;
        const HighStmt *T = G.Nodes[M].Statement;
        if (M != N && T && !T->IsPhiCopy && SameStatement(*T, *First))
          return true;
        Work.insert(Work.end(), G.Nodes[M].Successors.begin(),
                    G.Nodes[M].Successors.end());
      }
    }
    return false;
  };
  // A pair from A to a block B's successor when B's work was copied onto
  // A's path.
  auto ThroughCopy = [&](int A, int To) {
    auto It = Index.find(A);
    if (It == Index.end())
      return false;
    for (int B : Med.Blocks[It->second].Succs) {
      auto Bt = Index.find(B);
      if (Bt == Index.end())
        continue;
      const auto &Next = Med.Blocks[Bt->second].Succs;
      if (std::find(Next.begin(), Next.end(), To) != Next.end() &&
          CopiedInto(A, B))
        return true;
    }
    return false;
  };

  size_t Extra = 0, Missing = 0;
  for (const auto &[A, B] : Pairs)
    if (!Edges.count({A, B}) && !Reaches(A, B) && !Ends(A) &&
        !ThroughCopy(A, B)) {
      ++Extra;
      if (Detail)
        std::fprintf(stderr, "FLOWEXTRA %s %llx -> %llx\n", StageName.c_str(),
                     Start(A), Start(B));
    }
  for (const auto &[A, B] : Edges)
    if (A != B && Present.count(A) && Present.count(B) &&
        !Pairs.count({A, B}) && !(ExitFrom.count(A) && Returns(B, 0)) &&
        !CopiedInto(A, B)) {
      ++Missing;
      if (Detail)
        std::fprintf(stderr, "FLOWMISSING %s %llx -> %llx\n", StageName.c_str(),
                     Start(A), Start(B));
    }
  std::fprintf(stderr, "FLOWORACLE stage=%s entry=%llx extra=%zu missing=%zu\n",
               StageName.c_str(), Entry, Extra, Missing);
}

} // namespace neverd
