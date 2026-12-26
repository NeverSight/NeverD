//===- SBFCallXRouteSearch.cpp - Producer-directed route discovery -------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Find producers and balanced continuations for CALLX operands. Check
/// each proposed route from scratch before publishing its target.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"
#include "SBFCallXRouteFacts.h"

#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <map>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace neverd::sbf::callx {
namespace {

using Route = llvm::SmallVector<unsigned, 32>;
using Links = llvm::DenseMap<size_t, size_t>;

/// Search preferences, not proofs. For a vtable load, consider a producer
/// only if the word at the actual displacement is a code word. Track the
/// common tagged-box unpack to avoid expanding unrelated argument builders.
struct Demand {
  std::optional<int16_t> Field;
  const MedInstruction *Projection = nullptr;
  bool Tagged = false;
};

static Demand demand(const Graph &G, size_t S) {
  unsigned Reg = G.Index.find(S)->CallRegister;
  auto Prefix = G.prefix(S, kCallXQualificationPrefix);
  Demand D;
  for (auto PC : llvm::reverse(Prefix)) {
    const auto &I = *G.Index.find(PC);
    if (I.Call != CallKind::None && Reg < callClobberedRegisterCount(I.Call))
      break;
    if (I.Dst != Reg || I.Op == Operation::Store || I.BranchTarget ||
        I.Call != CallKind::None)
      continue;
    if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc)
      Reg = I.Src;
    else if (I.Op == Operation::Load &&
             I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
      if (D.Field) {
        D.Tagged = I.Offset == 7;
        break;
      }
      if (I.Src == kFramePointerRegister || I.Offset < 0)
        break;
      D.Field = I.Offset;
      D.Projection = &I;
      Reg = I.Src;
    } else
      break;
  }
  return D;
}

struct Body {
  Links Prev;
  Slots Seeds;
  Slots Calls;
};

/// Every edge used to propose a witness is a raw intra-procedural edge or
/// an actual direct call. A callee result is proposed by joining a path
/// to its producer with a balanced path back to its caller. The checker
/// independently enforces register clobbers, call depth, branches, memory
/// effects, exact entries and matching returns.
enum class Phase {
  Producers,
  Connect,
  Distant,
  Callback,
  Initialized,
  Recent,
  Shared,
  Feedback,
  Binding
};
class Search {
  Graph &G;
  llvm::DenseMap<uint64_t, const Origins::Table *> Tables;
  std::map<uint64_t, size_t> DataCode;
  std::map<size_t, Body> Bodies;
  std::map<size_t, Route> Constructors, Stores, Leaves;
  std::map<size_t, std::map<size_t, Route>> Incoming;
  llvm::DenseMap<size_t, const CallXProof *> Prior;
  size_t StoredSteps = 0;
  bool Connecting = false;
  bool Collecting = false;
  bool Initialize = false;
  bool Recent = false;
  bool Feedback = false;
  const Route &setup(size_t Start);
  std::map<size_t, Route> Prologues;
  void includeValidator(llvm::ArrayRef<size_t> Setup, size_t Begin,
                        Route &R) const;
  bool inbound(size_t PC);
  bool dispatchPath(const Graph::Dispatch &D, Route &R) const;
  const Graph::Dispatch *blocked(const CallXProof &P);
  bool dispatch(size_t PC);
  bool join(size_t PC, Route R);
  const Route &viaOutput(size_t Seed);
  size_t Evidence = 0;
  using Cost = std::tuple<bool, bool, size_t, size_t, size_t>;
  std::optional<Cost> Best;
  size_t Verified = 0;
  size_t Attempts = 0;
  size_t Visits = 0;
  CallXProof *Result = nullptr;
  Demand Want;
  Links Towards;

  bool room() const {
    return Attempts < kCallXQualificationRouteAttempts &&
           Visits < kCallXQualificationRouteVisits &&
           Evidence < kCallXQualificationEvidenceElements;
  }

  bool interested(size_t PC) const {
    auto V = G.P.Low.Instructions[PC].Immediate;
    const auto It = V % 8 ? Tables.end() : Tables.find(V);
    if (It == Tables.end()) {
      if (!Want.Field) {
        if (DataCode.contains(V) || G.target({Kind::Constant, V}))
          return true;
        // A lookup table can hold parallel arrays of keys and code
        // words. Look for a relocated base plus a scaled index and a
        // constant displacement. The route has to derive the actual
        // index and read the chosen entry, not just find an array.
        const auto &Base = *G.Index.find(PC);
        const auto *Add = G.Index.find(after(Base));
        if (Base.Op != Operation::LoadImm || !Add ||
            Add->Op != Operation::Add || Add->Dst != Base.Dst ||
            Add->Form != OperandForm::DstSrc)
          return false;
        const auto *Read = G.Index.find(after(*Add));
        return Read && Read->Op == Operation::Load &&
               Read->Semantics.MemoryWidth == kDoubleWordBitWidth &&
               Read->Src == Base.Dst && DataCode.contains(V + Read->Offset);
      }
      // Arrays of records and non-trait dispatch descriptors can contain
      // code at offsets within a nominal Rust vtable header as well.
      return DataCode.contains(V + *Want.Field);
    }
    if (!Want.Field)
      return true;
    if (*Want.Field == 0)
      return It->second->Drop.has_value();
    if (*Want.Field < 24 || *Want.Field % 8 || !Want.Projection)
      return false;
    // A supertrait reference need not be a text address, and can
    // separate two groups of methods. Query the actual projected word;
    // never extend the relocated closure's table shape by assumption.
    const auto &Load = *Want.Projection;
    RegisterState R{};
    R[Load.Src] = {Kind::Constant, V};
    applyRegisterTransfer(Load, R, G.P.ExecutableImage);
    return G.target(R[Load.Dst]).has_value();
  }

  void returns(size_t PC, Route &R,
               size_t Limit = kCallXQualificationRouteSteps) const {
    while (G.canReturn(PC) && R.size() <= Limit) {
      R.push_back(PC);
      if (G.ExitNext[PC] == PC)
        return;
      PC = G.ExitNext[PC];
    }
  }

  const Body &body(size_t Entry) {
    auto [It, New] = Bodies.try_emplace(Entry);
    Body &B = It->second;
    if (!New)
      return B;
    Slots Q{Entry};
    B.Prev.try_emplace(Entry, Entry);
    for (size_t J = 0; J < Q.size() && J < kCallXQualificationCone; ++J) {
      if (!G.charge())
        break;
      const auto S = Q[J];
      const auto &I = *G.Index.find(S);
      if (I.Op == Operation::LoadImm || G.Sources.Releases.contains(S))
        B.Seeds.push_back(S);
      if (G.guest(I) && !G.stops(I))
        B.Calls.push_back(S);
      auto visit = [&](size_t Next) {
        if (G.canReturn(Next) && B.Prev.try_emplace(Next, S).second)
          Q.push_back(Next);
      };
      if (!G.stops(I))
        visit(after(I));
      if (I.BranchTarget)
        visit(*I.BranchTarget);
    }
    return B;
  }

  /// Seek a successful return from a checked cursor allocator (or
  /// its one-call forwarding shim). This is only path construction: the
  /// symbolic identity requires an actual cursor commit during replay.
  bool allocation(size_t E, Route &R) const {
    const auto *I = G.Index.find(E);
    const MedInstruction *Shim = nullptr;
    if (I && G.guest(*I)) {
      Shim = G.Index.find(after(*I));
      if (!Shim || Shim->Op != Operation::Exit)
        return false;
      R.push_back(E);
      I = G.Index.find(*I->CallTarget);
    }
    if (!I || I->Op != Operation::LoadImm || I->Immediate != kHeapStart)
      return false;
    struct Candidate {
      size_t PC;
      MachineState M;
      Route Path;
      bool Committed = false;
    };
    llvm::SmallVector<Candidate, 2> Work;
    Work.push_back({I->Slot, G.initial(), R});
    size_t Left = kCallXQualificationPrefix;
    while (!Work.empty()) {
      auto C = Work.pop_back_val();
      while (const auto *Step = G.Index.find(C.PC)) {
        if (!Left-- || !G.charge())
          return false;
        if (Step->Call != CallKind::None)
          break;
        C.Path.push_back(C.PC);
        if (Step->Op == Operation::Exit) {
          if (!C.Committed)
            break;
          if (Shim)
            C.Path.push_back(Shim->Slot);
          R = std::move(C.Path);
          return true;
        }
        C.PC = after(*Step);
        if (Step->BranchTarget) {
          auto Taken = Step->Op == Operation::Jump ? std::optional<bool>(true)
                                                   : decide(*Step, C.M);
          if (!Taken)
            Work.emplace_back(C).PC = *Step->BranchTarget;
          else if (*Taken)
            C.PC = *Step->BranchTarget;
        } else {
          if (Step->Op == Operation::Store &&
              memoryAddress(C.M[Step->Dst], Step->Offset) ==
                  Value{Kind::Constant, kHeapStart})
            C.Committed = true;
          const bool MaskZero = Step->Op == Operation::And &&
                                C.M[Step->Dst] == Value{Kind::Constant, 0};
          applyRegisterTransfer(*Step, C.M.Registers, G.P.ExecutableImage);
          if (MaskZero)
            C.M.Registers[Step->Dst] = {Kind::Constant, 0};
        }
      }
    }
    return false;
  }

  /// Replay straight-line guest copies and field projections instead
  /// of granting them an opaque return. In particular an out-of-line
  /// fat-pointer copy must transfer both words from the actual argument.
  const Route &leaf(size_t Entry) {
    auto [It, New] = Leaves.try_emplace(Entry);
    auto &R = It->second;
    if (!New)
      return R;
    const auto *I = G.Index.find(Entry);
    while (I && !I->BranchTarget && I->Call == CallKind::None &&
           R.size() < kCallXQualificationPrefix && G.charge()) {
      R.push_back(I->Slot);
      if (I->Op == Operation::Exit)
        return R;
      I = G.Index.find(after(*I));
    }
    R.clear();
    return R;
  }

  const Route &ctor(size_t Entry) {
    auto [It, New] = Constructors.try_emplace(Entry);
    auto &R = It->second;
    if (!New)
      return R;
    Route Tail;
    returns(Entry, Tail);
    if (Tail.size() > kCallXQualificationPrefix)
      return R;
    bool Table = false, Tag = false, Alloc = false;
    for (auto PC : Tail) {
      auto &I = *G.Index.find(PC);
      R.push_back(PC);
      if (G.guest(I)) {
        Route A;
        if (allocation(*I.CallTarget, A)) {
          llvm::append_range(R, A);
          Alloc = true;
        }
      }
      if (Table && I.Op == Operation::Store &&
          I.Form == OperandForm::StoreReg && I.Src == kReturnRegister &&
          I.Offset == 8)
        Tag = true;
      if (I.Dst == kReturnRegister) {
        Table |= I.Op == Operation::Store && I.Offset == 8 &&
                 I.Semantics.MemoryWidth == kDoubleWordBitWidth;
        Tag |= I.Op == Operation::Add && I.Form == OperandForm::DstImm &&
               I.Immediate == 1;
      }
    }
    if (!Table || !Tag || !Alloc)
      R.clear();
    return R;
  }

  bool fix(Route &R, size_t Bad,
           std::optional<size_t> JoinBefore = std::nullopt,
           std::optional<size_t> Avoid = std::nullopt) {
    return detour(G, R, Bad, JoinBefore, Avoid,
                  Feedback ? Detour::AvoidOverflow : Detour::Shortest);
  }
  bool returnInstead(Route &R, size_t Bad);
  bool avoidStore(Route &R, const RouteFacts &Facts,
                  llvm::SmallDenseSet<size_t, 16> &Retried);
  bool cursorPath(Route &R, const CallXProof &P,
                  llvm::SmallDenseSet<size_t, 16> &Tried);
  bool expand(Route &R, const RouteFacts &Facts);
  bool viaCarrier(size_t Start, Route &R);
  bool beginReplay(const Route &R) {
    if (!room() || R.size() > kCallXQualificationRouteSteps ||
        !G.charge(R.size()))
      return false;
    ++Attempts;
    Visits += R.size();
    return true;
  }
  void separateMatches(Route &R, CallXProof &P, const RouteFacts &Facts,
                       size_t Target, size_t &Choices);
  bool includeJoinedGuard(Route &R, CallXProof &P, const RouteFacts &Facts,
                          size_t Target, size_t &Choices);
  void prepare(Route &R, size_t Start);
  bool check(Route R, bool Forwarded = false);
  bool propose(size_t Start, const Route &Interior, bool Arguments = false,
               bool Forwarded = false);
  bool nested(size_t Start, Slots &Steps, unsigned Depth);

public:
  explicit Search(Graph &G);
  void run(CallXProof &Proof, Phase Strategy);
};

Search::Search(Graph &G) : G(G) {
  for (auto [Address, PC] : G.Sources.CodeWords)
    if (G.Reachable[PC])
      DataCode.try_emplace(Address, PC);
  for (const auto &T : G.Sources.Tables)
    Tables.try_emplace(T.Base, &T);
}

} // namespace

// If replay selected the other branch, try a short path from that edge
// back into the same invocation. Never jump across a return or a descent.
bool detour(const Graph &G, llvm::SmallVectorImpl<unsigned> &R, size_t Bad,
            std::optional<size_t> JoinBefore, std::optional<size_t> Avoid,
            Detour Strategy) {
  auto &I = *G.Index.find(R[Bad]);
  if (!I.BranchTarget || I.Op == Operation::Jump)
    return false;
  const size_t Alt = *I.BranchTarget == R[Bad + 1] ? after(I) : *I.BranchTarget;
  Links At;
  size_t Depth = 0;
  for (size_t K = Bad + 1; K < R.size(); ++K) {
    const auto &J = *G.Index.find(R[K]);
    if (!Depth) {
      if (!Avoid || K > *Avoid)
        At.try_emplace(R[K], K);
      if (K == JoinBefore || J.Op == Operation::Exit ||
          (!JoinBefore && G.Sources.Releases.contains(R[K])))
        break;
    }
    if (J.Op == Operation::Exit)
      --Depth;
    else if (J.Call != CallKind::None && K + 1 < R.size() &&
             R[K + 1] != after(J))
      ++Depth;
    if (JoinBefore && K >= *JoinBefore)
      break;
  }
  Links Back;
  Back.try_emplace(Alt, Alt);
  Slots Q{Alt};
  // A successful arm can copy a full aggregate before rejoining the
  // error arm. The shared cone and replay budgets bound both searches.
  const size_t Limit = kCallXQualificationCone;
  for (size_t J = 0; J < Q.size() && J < Limit; ++J) {
    auto S = Q[J];
    if (!G.charge())
      return false;
    if (Avoid && S == R[*Avoid])
      continue;
    if (auto It = At.find(S); It != At.end()) {
      R.erase(R.begin() + Bad + 1, R.begin() + It->second);
      Route Detour;
      while (S != Alt) {
        S = Back.lookup(S);
        Detour.push_back(S);
      }
      R.insert(R.begin() + Bad + 1, Detour.rbegin(), Detour.rend());
      return true;
    }
    const auto *A = G.Index.find(S);
    if (!A || G.Excluded[S])
      continue;
    if (!G.stops(*A) && Back.try_emplace(after(*A), S).second)
      Q.push_back(after(*A));
    // An inserted loop may visit the same overflow check multiple
    // times. Prefer the non-overflow edge also in the detour.
    if (Strategy == Detour::AvoidOverflow && A->BranchTarget && !G.stops(*A)) {
      const auto *Set = G.Index.find(after(*A));
      if (Set && Set->Op == Operation::Mov &&
          Set->Form == OperandForm::DstImm && !Set->Immediate) {
        const auto *Jump = G.Index.find(after(*Set));
        if (after(*Set) == A->BranchTarget ||
            (Jump && Jump->Op == Operation::Jump &&
             Jump->BranchTarget == A->BranchTarget))
          continue;
      }
    }
    if (A->BranchTarget &&
        (Strategy != Detour::Forward || *A->BranchTarget > S) &&
        Back.try_emplace(*A->BranchTarget, S).second)
      Q.push_back(*A->BranchTarget);
  }
  return false;
}

namespace {
// A rejected backedge can otherwise rejoin its own loop through a
// different arm and repeat the conflict. In a returning producer,
// try the shortest balanced return from the consistent edge instead.
bool Search::returnInstead(Route &R, size_t Bad) {
  if (!llvm::is_contained(llvm::ArrayRef<unsigned>(R).take_front(Bad),
                          R[Bad + 1]))
    return false;
  const auto &I = *G.Index.find(R[Bad]);
  const size_t Alt = *I.BranchTarget == R[Bad + 1] ? after(I) : *I.BranchTarget;
  if (!G.canReturn(Alt))
    return false;
  for (size_t K = Bad + 1; K < R.size(); ++K) {
    const auto &Step = *G.Index.find(R[K]);
    if (G.Sources.Releases.contains(R[K]) ||
        (Step.Call != CallKind::None && K + 1 < R.size() &&
         R[K + 1] != after(Step)))
      return false;
    if (Step.Op == Operation::Exit) {
      Route Tail;
      returns(Alt, Tail);
      R.erase(R.begin() + Bad + 1, R.begin() + K + 1);
      R.insert(R.begin() + Bad + 1, Tail.begin(), Tail.end());
      return true;
    }
  }
  return false;
}

bool Search::avoidStore(Route &R, const RouteFacts &Facts,
                        llvm::SmallDenseSet<size_t, 16> &Retried) {
  // A shorter arm may have initialized a discriminant to a value
  // which rules out the desired continuation. Search for an alternative
  // that bypasses this particular initialization. The spelling of the
  // address is only a hint; the route checker recomputes all aliases.
  const size_t Cut = *Facts.Conflict;
  const auto &Branch = *G.Index.find(R[Cut]);
  const MedInstruction *Load = nullptr;
  for (size_t J = Cut; J && Cut - J < kCallXQualificationPrefix;) {
    const auto &I = *G.Index.find(R[--J]);
    if (I.Op == Operation::Exit)
      return false;
    if (!Load) {
      if (I.Call != CallKind::None)
        return false;
      if (!I.Semantics.WritesDestination || I.Dst != Branch.Dst)
        continue;
      if (I.Op != Operation::Load)
        return false;
      Load = &I;
      continue;
    }
    if (I.Op != Operation::Store || I.Dst != Load->Src ||
        I.Offset != Load->Offset)
      continue;
    for (size_t K : llvm::reverse(Facts.Choices)) {
      if (K >= J || Retried.contains(R[K]))
        continue;
      if (J - K > kCallXQualificationPrefix)
        break;
      if (fix(R, K, Cut + 1, J)) {
        Retried.insert(R[K]);
        return true;
      }
    }
    break;
  }
  return false;
}

// Recognize a direct read of the bump cursor and the empty arm of its test.
// This suggests a path to replay, not a fact about the contents of memory.
template <typename Try>
static bool tryEmptyCursorTest(const Graph &G, llvm::ArrayRef<unsigned> R,
                               size_t J, Try &&Accept) {
  if (J + 2 >= R.size())
    return false;
  const auto &Base = *G.Index.find(R[J]);
  if (Base.Op != Operation::LoadImm || Base.Immediate != kHeapStart)
    return false;
  const auto &Read = *G.Index.find(R[J + 1]);
  if (Read.Op != Operation::Load || Read.Src != Base.Dst || Read.Offset ||
      Read.Semantics.MemoryWidth != kDoubleWordBitWidth)
    return false;
  for (size_t K = J + 2; K + 1 < R.size(); ++K) {
    const auto &I = *G.Index.find(R[K]);
    if (I.Call != CallKind::None || I.Op == Operation::Exit ||
        (I.Semantics.WritesDestination && I.Dst == Read.Dst))
      break;
    if (I.Form == OperandForm::BranchImm && I.Dst == Read.Dst && !I.Immediate &&
        (I.Op == Operation::Eq || I.Op == Operation::Ne) &&
        (I.Op == Operation::Eq) == (R[K + 1] == I.BranchTarget) && Accept(K))
      return true;
  }
  return false;
}

// A second allocation inside the consumer can overwrite a literal
// heap address on the empty-cursor arm. Try the initialized cursor arm
// instead. This only changes the proposal; no heap cell or comparison
// outcome is supplied to replay.
bool Search::cursorPath(Route &R, const CallXProof &P,
                        llvm::SmallDenseSet<size_t, 16> &Tried) {
  auto It = llvm::find(R, P.Allocations.back());
  if (It == R.end())
    return false;
  for (size_t J = It - R.begin() + 1; J + 2 < R.size(); ++J)
    if (tryEmptyCursorTest(G, R, J, [&](size_t K) {
          return Tried.insert(R[K]).second && fix(R, K);
        }))
      return true;
  return false;
}

// Opening skipped calls can expose repeated invocations of one allocator.
// Consider its initialized arm only after a certified earlier commit in
// that same allocator. Ambiguous occurrences of its store do not count.
static std::optional<std::pair<size_t, size_t>>
repeatedCursor(const Graph &G, llvm::ArrayRef<unsigned> R,
               llvm::ArrayRef<size_t> Commits, size_t From, size_t Read) {
  if (Commits.size() < 2)
    return std::nullopt;
  llvm::SmallDenseMap<size_t, int, 4> Credit;
  for (size_t PC : Commits)
    ++Credit[PC];
  for (size_t PC : R)
    if (auto It = Credit.find(PC); It != Credit.end())
      --It->second;
  llvm::SmallDenseMap<std::pair<size_t, size_t>, size_t, 4> FirstCommit;
  std::optional<size_t> Entry;
  for (size_t K = From; K < Read; ++K) {
    const auto &I = *G.Index.find(R[K]);
    if (I.Call != CallKind::None || I.Op == Operation::Exit) {
      Entry.reset();
      if (G.guest(I) && *I.CallTarget == R[K + 1])
        Entry = K + 1;
      continue;
    }
    auto It = Credit.find(I.Slot);
    if (!Entry || It == Credit.end() || It->second)
      continue;
    // A loop can commit twice in one activation, both after its entry.
    auto First =
        FirstCommit.try_emplace(std::pair{size_t(R[*Entry]), I.Slot}, K);
    if (First.first->second >= *Entry)
      continue;
    size_t Branch;
    if (tryEmptyCursorTest(G, R.take_front(K + 1), *Entry, [&](size_t Step) {
          Branch = Step;
          const auto &Test = *G.Index.find(R[Step]);
          return Test.Width == kDoubleWordBitWidth &&
                 Test.BranchTarget != after(Test);
        }))
      return std::pair{Branch, K};
  }
  return std::nullopt;
}

bool Search::expand(Route &R, const RouteFacts &Facts) {
  bool Changed = false;
  for (const auto &C : llvm::reverse(Facts.Calls)) {
    const auto &I = *G.Index.find(R[C.Step]);
    Route Body;
    if (I.Op != Operation::CallX && C.Args[1].ValueKind == Kind::Constant) {
      allocation(C.Entry, Body);
    } else {
      auto M = G.initial();
      M.Registers = C.Args;
      M.Registers[kReturnRegister] = {};
      pushAbstractFrame(M.Registers, G.P);
      size_t PC = C.Entry;
      while (auto *Step = G.Index.find(PC)) {
        // A projected getter may choose an offset using another
        // argument. Allow the same concrete branch replay for indirect
        // getters as for guest copies, after proving the actual entry.
        const bool Copy = Step->Call == CallKind::Syscall && Step->Syscall &&
                          (Step->Syscall->ID == Syscall::Memcpy ||
                           Step->Syscall->ID == Syscall::Memmove);
        if (Body.size() >= kCallXQualificationPrefix || !G.charge() ||
            (Step->Call != CallKind::None && !Copy))
          break;
        Body.push_back(PC);
        if (Step->Op == Operation::Exit)
          break;
        PC = after(*Step);
        if (Step->BranchTarget) {
          auto Take = Step->Op == Operation::Jump ? std::optional<bool>(true)
                                                  : decide(*Step, M);
          if (!Take)
            break;
          if (*Take)
            PC = *Step->BranchTarget;
        } else {
          applyRegisterTransfer(*Step, M.Registers, G.P.ExecutableImage);
        }
      }
    }
    if (Body.empty() || G.Index.find(Body.back())->Op != Operation::Exit ||
        R.size() + Body.size() > kCallXQualificationRouteSteps)
      continue;
    R.insert(R.begin() + C.Step + 1, Body.begin(), Body.end());
    Changed = true;
  }
  return Changed;
}

/// A conjunction lowered to consecutive conditional clears of the
/// same boolean needs *every* clear bypassed to make its true arm
/// possible. A single detour would encounter the same conflict.
static bool keepSet(const Graph &G, Route &R, size_t Cut) {
  const auto &Test = *G.Index.find(R[Cut]);
  if (Test.Form != OperandForm::BranchImm || Test.Immediate ||
      (Test.Op != Operation::Eq && Test.Op != Operation::Ne) ||
      (Test.Op == Operation::Eq) == (Test.BranchTarget == R[Cut + 1]))
    return false;
  Slots Zeros;
  for (size_t K = Cut; K && Cut - K < kCallXQualificationPrefix;) {
    const auto &I = *G.Index.find(R[--K]);
    if (I.Call != CallKind::None || I.Op == Operation::Exit)
      break;
    if (!I.Semantics.WritesDestination || I.Dst != Test.Dst)
      continue;
    if (I.Op == Operation::And && I.Form == OperandForm::DstImm &&
        I.Immediate == 1)
      continue;
    if (I.Op != Operation::Mov || I.Form != OperandForm::DstImm)
      break;
    if (I.Immediate == 1 && Zeros.size() > 1) {
      for (size_t J : Zeros)
        R.erase(R.begin() + J);
      return true;
    }
    if (I.Immediate || !K || R[K + 1] != after(I))
      break;
    const auto &Guard = *G.Index.find(R[K - 1]);
    if (Guard.Semantics.Terminator != TerminatorKind::ConditionalJump ||
        Guard.BranchTarget != after(I))
      break;
    Zeros.push_back(K);
  }
  return false;
}

// Two successful comparisons against the same getter followed by
// an unsuccessful comparison can be incompatible for equality tests.
// The helpers are opaque; this is only a reason to prefer another
// checked route, never to infer their semantics or exclude the call.
static std::optional<size_t> getter(const Graph &G, llvm::ArrayRef<unsigned> R,
                                    const RouteFacts &Facts, size_t End) {
  bool Used = false;
  bool Returned = false;
  for (size_t K = End; K && End - K < kCallXQualificationPrefix;) {
    const auto &I = *G.Index.find(R[--K]);
    if (I.Op == Operation::CallX && Used) {
      if (Returned)
        return R[K + 1];
      for (auto &C : Facts.Calls)
        if (C.Step == K)
          return C.Entry;
      return std::nullopt;
    }
    if (I.Op == Operation::Exit) {
      if (Returned || !Used)
        return std::nullopt;
      Returned = true;
      continue;
    }
    if (I.Call != CallKind::None || I.BranchTarget)
      break;
    if (!Returned && I.Semantics.WritesDestination) {
      if (I.Dst == kReturnRegister)
        break;
      Used |= I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
              I.Src == kReturnRegister && I.Dst >= kFirstArgumentRegister &&
              I.Dst < kFirstCalleeSavedRegister;
    }
  }
  return std::nullopt;
}

void Search::separateMatches(Route &R, CallXProof &P, const RouteFacts &Facts,
                             size_t Target, size_t &Choices) {
  // Only recognize a direct helper passed over on a normal return,
  // possibly with a narrowed integer result. No call summary is supplied.
  auto resultTest = [&](llvm::ArrayRef<unsigned> Path, size_t K,
                        bool Zero) -> std::optional<size_t> {
    auto &Test = *G.Index.find(Path[K]);
    if (!K || Test.Dst != kReturnRegister || Test.Immediate ||
        Test.Form != OperandForm::BranchImm ||
        (Test.Op != Operation::Eq && Test.Op != Operation::Ne) ||
        ((Test.BranchTarget == Path[K + 1]) == (Test.Op == Operation::Eq)) !=
            Zero)
      return std::nullopt;
    if (K >= 3) {
      const auto &A = *G.Index.find(Path[K - 2]),
                 &B = *G.Index.find(Path[K - 1]);
      if (A.Op == Operation::LSh &&
          (B.Op == Operation::RSh || B.Op == Operation::ARSh) &&
          A.Dst == kReturnRegister && B.Dst == kReturnRegister &&
          A.Form == OperandForm::DstImm && B.Form == A.Form &&
          A.Immediate == B.Immediate)
        K -= 2;
    }
    const auto &Call = *G.Index.find(Path[K - 1]);
    if (!G.guest(Call) || Path[K] != after(Call))
      return std::nullopt;
    return K - 1;
  };
  const auto &Tests = Facts.Choices;
  for (size_t I = 2; I < Tests.size(); ++I) {
    auto C = resultTest(R, Tests[I], false);
    if (!C)
      continue;
    auto B = resultTest(R, Tests[I - 1], true),
         A = resultTest(R, Tests[I - 2], true);
    if (!B || !A || Tests[I] - *A > kCallXQualificationPrefix)
      continue;
    const auto Compare = G.Index.find(R[*B])->CallTarget;
    if (Compare != G.Index.find(R[*A])->CallTarget ||
        Compare != G.Index.find(R[*C])->CallTarget)
      continue;
    const auto First = getter(G, R, Facts, *A);
    if (!First || getter(G, R, Facts, *B) != First || getter(G, R, Facts, *C))
      continue;
    // Rejoin immediately after a successful test, through a different
    // getter and the same comparison. Replay the entire path independently.
    for (const auto K : {Tests[I - 2], Tests[I - 1]}) {
      Route Q = R;
      if (!fix(Q, K, K + 1) || Q.size() <= R.size() || !beginReplay(Q))
        continue;
      auto Extra = resultTest(Q, K + (Q.size() - R.size()), true);
      if (!Extra || G.Index.find(Q[*Extra])->CallTarget != Compare)
        continue;
      CallXProof Other;
      RouteFacts Checked(G, Other);
      auto M = G.initial();
      auto T = verifyRoute(G.P, Q, M, Checked);
      if (!T) {
        llvm::consumeError(T.takeError());
        continue;
      }
      const auto Alternative = getter(G, Q, Checked, *Extra);
      if (*T == Target && Alternative && Alternative != First) {
        Choices = Checked.Choices.size();
        R = std::move(Q);
        P = std::move(Other);
        return;
      }
    }
    return;
  }
}

// Open only the skipped calls between a lost saved word and its reload.
// ExitNext supplies the already indexed shortest normal continuation. A
// nested call must be directly known too; no opaque effect is ignored.
// Replay later validates the branch choices, stores and actual returns.
static bool openGuardCalls(const Graph &G, Route &R, size_t From, size_t Read,
                           llvm::ArrayRef<size_t> Conflicts) {
  Route Closed(R.begin(), R.begin() + From);
  Slots Pending;
  size_t Added = 0;
  auto enter = [&](const MedInstruction &I) {
    if (!G.guest(I) || !G.canReturn(*I.CallTarget) ||
        Pending.size() >= G.P.Config.MaxCallDepth)
      return false;
    Pending.push_back(*I.CallTarget);
    return true;
  };
  for (size_t K = From; K < Read; ++K) {
    const auto &Call = *G.Index.find(R[K]);
    Closed.push_back(R[K]);
    if (Call.Call == CallKind::None || after(Call) != R[K + 1])
      continue;
    if (!enter(Call))
      return false;
    while (!Pending.empty()) {
      if (Added == kCallXQualificationRouteSteps - R.size() || !G.charge())
        return false;
      const auto PC = Pending.pop_back_val();
      const auto &I = *G.Index.find(PC);
      Closed.push_back(PC);
      ++Added;
      if (I.Op == Operation::Exit)
        continue;
      size_t Next = G.ExitNext[PC];
      // Replay rejected this particular occurrence of a branch. Do not
      // change other invocations of the same helper or any caller edge.
      if (!Conflicts.empty() && Conflicts.front() == Closed.size() - 1) {
        if (I.Semantics.Terminator != TerminatorKind::ConditionalJump)
          return false;
        Next = Next == *I.BranchTarget ? after(I) : *I.BranchTarget;
        if (!G.canReturn(Next))
          return false;
        Conflicts = Conflicts.drop_front();
      }
      Pending.push_back(Next);
      if (I.Call != CallKind::None && !enter(I))
        return false;
    }
  }
  if (!Added || !Conflicts.empty())
    return false;
  Closed.append(R.begin() + Read, R.end());
  R = std::move(Closed);
  return true;
}

// If two producers share a continuation, the shortest route can start
// *after* the choice between them. Prefer an entry prefix only if replay
// demonstrates it removes an independent decision in the continuation.
bool Search::includeJoinedGuard(Route &R, CallXProof &P,
                                const RouteFacts &Facts, size_t Target,
                                size_t &Choices) {
  if (!privateFrameSize(G) || Facts.Choices.empty() || G.entry(R.front()) ||
      G.Pred[R.front()].size() < 2)
    return false;
  const auto Call =
      llvm::find_if(R, [&](unsigned PC) { return G.guest(*G.Index.find(PC)); });
  if (Call == R.end())
    return false;
  const auto Join = llvm::find(llvm::make_range(Call + 1, R.end()),
                               after(*G.Index.find(*Call)));
  if (Join == R.end() || G.Pred[*Join].size() < 2)
    return false;

  const auto Begin = static_cast<size_t>(Join - R.begin());
  const auto Tail =
      llvm::ArrayRef(R).drop_front(Begin).take_front(kCallXQualificationPrefix);
  const auto Boundary = llvm::find_if(Tail, [&](unsigned PC) {
    const auto &I = *G.Index.find(PC);
    return I.Call != CallKind::None || I.Op == Operation::Exit;
  });
  const size_t End = Begin + (Boundary - Tail.begin());
  const auto Tests = llvm::make_range(llvm::lower_bound(Facts.Choices, Begin),
                                      llvm::lower_bound(Facts.Choices, End));
  if (Tests.empty())
    return false;
  for (auto PC : G.Pred[R.front()]) {
    if (!G.charge())
      break;
    const auto &Guard = *G.Index.find(PC);
    if (Guard.Op != Operation::Eq || Guard.Form != OperandForm::BranchImm ||
        Guard.Width != kDoubleWordBitWidth || Guard.BranchTarget != R.front())
      continue;
    const auto Match = llvm::find_if(Tests, [&](size_t K) {
      const auto &Test = *G.Index.find(R[K]);
      return Test.Op == Guard.Op && Test.Form == Guard.Form &&
             Test.Width == Guard.Width && Test.Immediate == Guard.Immediate &&
             Test.BranchTarget == R[K + 1];
    });
    if (Match == Tests.end())
      continue;
    const auto Reg = G.Index.find(R[*Match])->Dst;
    size_t Read = *Match;
    while (Read > Begin) {
      --Read;
      const auto &I = *G.Index.find(R[Read]);
      if (I.Semantics.WritesDestination && I.Dst == Reg)
        break;
    }
    const auto &Load = *G.Index.find(R[Read]);
    if (Load.Op != Operation::Load || Load.Dst != Reg ||
        Load.Semantics.MemoryWidth != Guard.Width)
      continue;
    const auto Prefix = G.prefix(PC, kCallXQualificationPrefix);
    if (!G.entry(Prefix.empty() ? PC : Prefix.front()))
      continue;
    Route Q(Prefix.begin(), Prefix.end());
    Q.push_back(PC);
    const size_t Start = Q.size();
    llvm::append_range(Q, R);
    size_t ReadStep = Start + Read, TestStep = Start + *Match;
    std::optional<size_t> OpenFrom;
    llvm::SmallVector<size_t, 4> Conflicts;
    auto open = [&] {
      // Rebuild from the same caller route after correcting a newly
      // opened branch. Its successors still have to return normally.
      Q.resize(Start);
      llvm::append_range(Q, R);
      const auto Size = Q.size();
      if (!openGuardCalls(G, Q, *OpenFrom, Start + Read, Conflicts))
        return false;
      ReadStep = Start + Read + (Q.size() - Size);
      TestStep = Start + *Match + (Q.size() - Size);
      return true;
    };
    bool Kept = false;
    while (beginReplay(Q)) {
      CallXProof Other;
      RouteFacts Checked(G, Other);
      auto M = G.initial();
      auto T = verifyRoute(G.P, Q, M, Checked);
      if (!T) {
        llvm::consumeError(T.takeError());
        if (Kept || !OpenFrom || !Checked.Conflict ||
            *Checked.Conflict <= *OpenFrom || *Checked.Conflict >= ReadStep ||
            (!Conflicts.empty() && *Checked.Conflict <= Conflicts.back()))
          break;
        Conflicts.push_back(*Checked.Conflict);
        if (open())
          continue;
        break;
      }
      if (*T != Target || !beginReplay(Q))
        break;
      // Ordinary replay supplies the complete published proof. This
      // separate check can rank it but cannot supply its target.
      CallXProof Scratch;
      RouteFacts Compare(G, Scratch);
      Compare.Guard = RouteFacts::JoinedGuard{
          Prefix.size(), ReadStep, Guard.Dst, {}, false, {}};
      M = G.initial();
      T = verifyRoute(G.P, Q, M, Compare);
      if (!T) {
        llvm::consumeError(T.takeError());
        break;
      }
      if (*T != Target)
        break;
      if (Compare.Guard->OpaqueStep) {
        if (OpenFrom)
          break;
        OpenFrom = Compare.Guard->OpaqueStep;
        if (open())
          continue;
        break;
      }
      if (!Compare.Guard->Reloaded ||
          llvm::is_contained(Compare.Choices, TestStep))
        break;
      if (Kept && Other.Allocations != P.Allocations)
        break;
      if (!Kept && OpenFrom) {
        if (auto Arm =
                repeatedCursor(G, Q, Other.Allocations, *OpenFrom, ReadStep)) {
          Route Trial = Q;
          if (fix(Trial, Arm->first, Arm->second)) {
            // Keep the checked route if either replay of the proposed arm
            // fails or the search budget ends. Do not inject a cursor value.
            ReadStep = Trial.size() - (Q.size() - ReadStep);
            TestStep = Trial.size() - (Q.size() - TestStep);
            R = std::move(Q);
            P = std::move(Other);
            Choices = Checked.Choices.size();
            Kept = true;
            Q = std::move(Trial);
            continue;
          }
        }
      }
      R = std::move(Q);
      P = std::move(Other);
      Choices = Checked.Choices.size();
      return true;
    }
    if (Kept)
      return true;
  }
  return false;
}

void Search::prepare(Route &R, size_t Start) {
  Route Linear(R.begin(), R.begin() + Start);
  // Prefer the non-overflow arm of a lowered flag select. The skip
  // edge is often one instruction shorter, but forces a later trap.
  for (auto PC : llvm::ArrayRef<unsigned>(R).drop_front(Start)) {
    if (!Linear.empty()) {
      const auto &I = *G.Index.find(Linear.back());
      if (G.guest(I) && PC == after(I))
        llvm::append_range(Linear, leaf(*I.CallTarget));
      if (G.guest(I) && PC == after(I) &&
          (Want.Tagged ||
           (!Want.Field.value_or(0) && Linear.size() >= 2 &&
            G.Sources.Releases.contains(Linear[Linear.size() - 2])))) {
        const auto &Box = ctor(*I.CallTarget);
        if (!Box.empty())
          llvm::append_range(Linear, Box);
      }
      if (I.Semantics.Terminator == TerminatorKind::ConditionalJump &&
          I.BranchTarget == PC) {
        const auto *Set = G.Index.find(after(I));
        // Prefer an already initialized cursor to the empty-heap
        // shortcut. The latter can repeat the same top-of-heap literal
        // in two successive inline allocations.
        if (Initialize && I.Op == Operation::Eq &&
            I.Form == OperandForm::BranchImm && !I.Immediate && Set &&
            Set->Op == Operation::And && Set->Form == OperandForm::DstImm) {
          if (const auto *Copy = G.Index.find(after(*Set));
              Copy && Copy->Op == Operation::Mov &&
              Copy->Form == OperandForm::DstSrc && Copy->Src == Set->Dst &&
              after(*Copy) == PC) {
            Linear.push_back(Set->Slot);
            Linear.push_back(Copy->Slot);
          }
        }
        if (Set && Set->Op == Operation::Mov &&
            Set->Form == OperandForm::DstImm && !Set->Immediate) {
          if (after(*Set) == PC)
            Linear.push_back(Set->Slot);
          else if (const auto *Tail = G.Index.find(after(*Set));
                   Tail && Tail->Op == Operation::Jump &&
                   Tail->BranchTarget == PC) {
            Linear.push_back(Set->Slot);
            Linear.push_back(Tail->Slot);
          }
        }
      }
    }
    Linear.push_back(PC);
  }
  R = std::move(Linear);
}

bool Search::check(Route R, bool Forwarded) {
  // A branch can select one of two tables by skipping a single
  // definition. If that definition is the start of a proposed route
  // and has no other entry, include its selecting guard. Otherwise a
  // later test of the same tag could select the opposite receiver.
  size_t First = 0;
  const auto &Head = *G.Index.find(R.front());
  if (!G.entry(Head.Slot) && G.Pred[Head.Slot].size() == 1) {
    const auto &Guard = *G.Index.find(G.Pred[Head.Slot].front());
    if (Guard.Semantics.Terminator == TerminatorKind::ConditionalJump &&
        Guard.BranchTarget == after(Head)) {
      R.insert(R.begin(), Guard.Slot);
      First = 1;
    }
  }
  prepare(R, First);

  bool Bypassed = false;
  unsigned Expanded = 0;
  llvm::SmallDenseSet<size_t, 16> Retried, Cursors, Flags;
  while (beginReplay(R)) {
    CallXProof P;
    auto M = G.initial();
    RouteFacts Facts(G, P);
    auto T = verifyRoute(G.P, R, M, Facts);
    if (!T) {
      llvm::consumeError(T.takeError());
      if (!Facts.Conflict && Expanded < kCallXQualificationProducerDepth &&
          expand(R, Facts)) {
        ++Expanded;
        First = 0;
        Retried.clear();
        continue;
      }
      if (!Facts.Conflict)
        return false;
      // A repaired edge may itself be impossible under an earlier
      // guard. Keep that edge and revisit its specific constraint
      // instead of blindly undoing the last repair.
      if (*Facts.Conflict < First) {
        if (*Facts.Conflict + 1 != First || !Facts.Reconsider ||
            !Retried.insert(R[*Facts.Reconsider]).second ||
            !fix(R, *Facts.Reconsider, *Facts.Conflict))
          return false;
        First = *Facts.Reconsider + 1;
        continue;
      }
      // A comparison may have acquired its value from the preceding
      // arm of a lowered select on that very register. Repair that
      // choice before considering a detour past the producer.
      const auto &Bad = *G.Index.find(R[*Facts.Conflict]);
      if (Flags.insert(Bad.Slot).second && keepSet(G, R, *Facts.Conflict)) {
        First = 0;
        continue;
      }
      // A repeated immediate test can use a different copy, even
      // across another guard. Revisit only the unrepaired suffix: a
      // detour through an earlier overflow check can reset the flag
      // whose value we just repaired. After a repair, prefer the
      // conflicting edge itself until the alternate search pass.
      if (!Facts.Choices.empty() && Bad.Form == OperandForm::BranchImm) {
        const auto Earlier = !First || Recent ? Facts.Reconsider : std::nullopt;
        const size_t K = Earlier.value_or(Facts.Choices.back());
        const auto &Prev = *G.Index.find(R[K]);
        if (K >= First && K < *Facts.Conflict &&
            (Earlier || Prev.Dst == Bad.Dst) && Prev.Form == Bad.Form &&
            Prev.Immediate == Bad.Immediate && Retried.insert(R[K]).second &&
            fix(R, K, *Facts.Conflict)) {
          First = K + 1;
          continue;
        }
      }
      // Two cursors initialized by the empty arm compare equal. Following
      // that edge can only get back to this query by starting the loop
      // again. Try a nonempty initializer *before* that detour instead.
      // This changes the proposed path, not any replayed comparison.
      if (Bad.Form == OperandForm::BranchReg && Bad.Op == Operation::Eq &&
          Bad.BranchTarget != R[*Facts.Conflict + 1]) {
        bool Changed = false;
        for (auto K : llvm::reverse(Facts.Choices)) {
          const auto &Test = *G.Index.find(R[K]);
          if (*Facts.Conflict - K > kCallXQualificationPrefix)
            break;
          if (Test.Op == Operation::Eq && Test.Form == OperandForm::BranchImm &&
              !Test.Immediate && Test.BranchTarget == R[K + 1] &&
              Test.Slot < R[K + 1] && Retried.insert(Test.Slot).second &&
              fix(R, K, *Facts.Conflict)) {
            First = K + 1;
            Changed = true;
            break;
          }
        }
        if (Changed)
          continue;
      }
      // When equality of two words contradicts an earlier bound,
      // try an arm that rejoins past the equality, not the same loop
      // through a different edge.
      if (Facts.Bypass && Retried.insert(R[*Facts.Bypass]).second &&
          fix(R, *Facts.Bypass, *Facts.Conflict + 1, *Facts.Conflict)) {
        First = *Facts.Bypass + 1;
        Bypassed = true;
        prepare(R, First);
        continue;
      }
      // Constructing a record can visit a counted loop more than
      // twice. Only extend a rejected fallthrough after the repaired
      // prefix; each new iteration still consumes the replay budget.
      const bool Iterate = Result->Kind == CallXProofKind::FormatterBinding &&
                           Bad.BranchTarget && *Bad.BranchTarget < Bad.Slot &&
                           R[*Facts.Conflict + 1] == after(Bad);
      if ((Retried.insert(R[*Facts.Conflict]).second || Iterate) &&
          ((Facts.Reconsider && returnInstead(R, *Facts.Conflict)) ||
           // A shortcut back into the loop can repeat the skipped
           // bounds check. Try the forward continuation first.
           (Bypassed && detour(G, R, *Facts.Conflict, std::nullopt,
                               std::nullopt, Detour::Forward)) ||
           fix(R, *Facts.Conflict))) {
        First = *Facts.Conflict + 1;
        continue;
      }
      if (Feedback && avoidStore(R, Facts, Retried)) {
        First = 0;
        continue;
      }
      bool Changed = false;
      // For a materialized predicate, jumping into an earlier branch
      // may re-enter exactly the arm that set the impossible flag. Try
      // the same choice without that definition. Rejoining just past
      // the check also covers duplicated tests on the other arm.
      if (Bad.Form == OperandForm::BranchImm && !Facts.Choices.empty()) {
        for (size_t J = *Facts.Conflict; J;) {
          const auto &Set = *G.Index.find(R[--J]);
          if (Set.Call != CallKind::None || Set.Op == Operation::Exit)
            break;
          if (!Set.Semantics.WritesDestination || Set.Dst != Bad.Dst)
            continue;
          if (Set.Op == Operation::Mov && Set.Form == OperandForm::DstImm) {
            for (size_t K : llvm::reverse(Facts.Choices)) {
              if (K >= J)
                continue;
              if (J - K > kCallXQualificationPrefix || Retried.contains(R[K]) ||
                  !fix(R, K, *Facts.Conflict + 1, J))
                break;
              Retried.insert(R[K]);
              First = K + 1;
              Changed = true;
              break;
            }
          }
          break;
        }
      }
      if (Changed)
        continue;
      // The conflicting comparison may itself be forced by an earlier
      // choice, e.g. a result discriminant set along the error arm.
      // A nearby select can also force this outcome. On a second
      // search, prefer the nearest undecided branch.
      if (Recent || Feedback)
        std::reverse(Facts.Choices.begin(), Facts.Choices.end());
      for (auto K : Facts.Choices) {
        if (K < First && !Feedback)
          continue;
        if (K < *Facts.Conflict && Retried.insert(R[K]).second &&
            fix(R, K, *Facts.Conflict)) {
          First = K + 1;
          Changed = true;
          break;
        }
      }
      if (!Changed)
        return false;
      continue;
    }
    if (!*T && Want.Tagged && !P.Allocations.empty() &&
        cursorPath(R, P, Cursors)) {
      First = 0;
      Retried.clear();
      continue;
    }
    if (!*T && Expanded < kCallXQualificationProducerDepth &&
        expand(R, Facts)) {
      ++Expanded;
      First = 0;
      Retried.clear();
      continue;
    }
    if (!*T || !llvm::binary_search(G.Closure.ReleasedSlots, **T) ||
        !G.Index.find(**T) || !G.Reachable[**T])
      return false;
    size_t Choices = Facts.Choices.size();
    const bool Joined =
        Want.Tagged && includeJoinedGuard(R, P, Facts, **T, Choices);
    if (Forwarded && !Joined)
      return false;
    if (!Joined && Choices >= 3)
      separateMatches(R, P, Facts, **T, Choices);
    ++Verified;
    // An independently checked indirect edge can supply a caller to
    // a later query. Retain the actual path, not a table candidate.
    if (!Connecting &&
        StoredSteps + R.size() <= kCallXQualificationEvidenceElements) {
      auto &Path = Incoming[**T][Result->Slot];
      if (Path.empty() || R.size() < Path.size()) {
        StoredSteps = StoredSteps - Path.size() + R.size();
        Path = R;
      }
    }
    // A shorter constructor arm can bind a diverging method. If the
    // caller has a continuation to EXIT, prefer a checked binding that
    // permits it. Next prefer a producer whose entry fixes a formerly
    // independent decision after the join. Otherwise prefer shorter
    // routes, fewer opaque effects and fewer choices.
    const Cost C{G.canReturn(Result->Slot) && !G.canReturn(**T), !Joined,
                 R.size(), P.PrivateEffects.size(), Choices};
    if (Best && *Best <= C)
      return false;
    if (Best)
      Evidence -= Result->Witness.size() + Result->Allocations.size() +
                  Result->PrivateEffects.size();
    Best = C;
    Evidence += R.size() + P.Allocations.size() + P.PrivateEffects.size();
    if (Evidence > kCallXQualificationEvidenceElements)
      return false;
    P.Slot = Result->Slot;
    P.Kind = CallXProofKind::SelectedRoute;
    P.TargetSlot = **T;
    llvm::append_range(P.Witness, R);
    *Result = std::move(P);
    Prior[Result->Slot] = Result;
    return Connecting || (!Want.Tagged && !Collecting);
  }
  return false;
}

// A shortest return need not be the return that writes the output.
// Search for a normal exit through an actual use of the literal in a
// store. Registers can be redefined along that path; only replay can
// establish whether the value really survived.
const Route &Search::viaOutput(size_t Seed) {
  auto [It, New] = Stores.try_emplace(Seed);
  auto &R = It->second;
  if (!New)
    return R;
  const auto &Init = *G.Index.find(Seed);
  const auto Start = after(Init);
  Links Prev;
  Prev.try_emplace(Start, Start);
  Slots Q{Start};
  for (size_t J = 0; J < Q.size() && J < kCallXQualificationPrefix; ++J) {
    if (!G.charge())
      break;
    const auto PC = Q[J];
    const auto *I = G.Index.find(PC);
    if (!I || !G.canReturn(PC))
      continue;
    if (I->Op == Operation::Store && I->Form == OperandForm::StoreReg &&
        I->Src == Init.Dst && I->Dst != kFramePointerRegister &&
        I->Semantics.MemoryWidth == kDoubleWordBitWidth) {
      for (size_t S = PC; S != Start;) {
        S = Prev.lookup(S);
        R.push_back(S);
      }
      std::reverse(R.begin(), R.end());
      returns(PC, R);
      break;
    }
    if ((I->Semantics.WritesDestination && I->Dst == Init.Dst) ||
        Init.Dst < callClobberedRegisterCount(I->Call))
      continue;
    if (I->BranchTarget && Prev.try_emplace(*I->BranchTarget, PC).second)
      Q.push_back(*I->BranchTarget);
    if (!G.stops(*I) && Prev.try_emplace(after(*I), PC).second)
      Q.push_back(after(*I));
  }
  return R;
}

static void pathTo(Route &R, size_t Entry, size_t PC, const Links &Prev) {
  const auto Offset = R.size();
  R.push_back(PC);
  while (PC != Entry && R.size() <= kCallXQualificationRouteSteps) {
    PC = Prev.lookup(PC);
    R.push_back(PC);
  }
  std::reverse(R.begin() + Offset, R.end());
}

bool Search::join(size_t PC, Route R) {
  R.push_back(PC);
  while (PC != Result->Slot && R.size() < kCallXQualificationRouteSteps) {
    PC = Towards.lookup(PC);
    R.push_back(PC);
  }
  return PC == Result->Slot && check(std::move(R));
}

// Join actual caller and dispatcher edges. The path is a proposal:
// the record and the selected callback still have to survive replay.
bool Search::dispatchPath(const Graph::Dispatch &D, Route &Body) const {
  auto connect = [&](Route &R, size_t Start, size_t End) {
    // Search from the known source. The dispatcher can have many
    // callers; none of those other invocations is needed for this leg.
    Slots Q{Start};
    Links Prev;
    Prev.try_emplace(Start, Start);
    for (size_t N = 0; N < Q.size() && N < kCallXQualificationCone; ++N) {
      if (!G.charge())
        return false;
      const auto Cur = Q[N];
      if (Cur == End) {
        pathTo(R, Start, End, Prev);
        R.pop_back();
        return R.size() < kCallXQualificationRouteSteps;
      }
      auto add = [&](size_t S) {
        if (Prev.try_emplace(S, Cur).second)
          Q.push_back(S);
      };
      const auto *I = G.Index.find(Cur);
      if (!I || G.Excluded[Cur])
        continue;
      if (G.guest(*I))
        add(*I->CallTarget);
      if (!G.stops(*I))
        add(after(*I));
      if (I->BranchTarget)
        add(*I->BranchTarget);
    }
    return false;
  };
  if (!connect(Body, D.Argument, D.Writer) ||
      !connect(Body, D.Writer, D.Entry) || !connect(Body, D.Entry, D.Call))
    return false;
  Body.push_back(D.Call);
  return true;
}

// A separately constructed argument and writer need not share an
// activation. When their direct handoff contradicts the dispatcher's
// first guard, prefer a continuous route through a real caller instead.
// This is a search preference, never an exclusion or a claim about
// every use of this argument.
const Graph::Dispatch *Search::blocked(const CallXProof &P) {
  auto It = G.Dispatches.find(*P.TargetSlot);
  if (It == G.Dispatches.end())
    return nullptr;
  auto Match = llvm::find_if(It->second, [&](const Graph::Dispatch &D) {
    return D.Argument == P.Witness.front() && D.Call == P.Slot;
  });
  Route R;
  if (Match == It->second.end() || !dispatchPath(*Match, R))
    return nullptr;
  const auto Entry = llvm::find(R, Match->Entry);
  const auto Stop = std::find_if(Entry, R.end(), [&](unsigned PC) {
    const auto &I = *G.Index.find(PC);
    return I.Call != CallKind::None || I.BranchTarget;
  });
  if (Stop == R.end() || G.Index.find(*Stop)->Semantics.Terminator !=
                             TerminatorKind::ConditionalJump)
    return nullptr;
  const auto Guard = *Stop;
  llvm::SmallDenseSet<size_t, 16> Retried;
  while (beginReplay(R)) {
    CallXProof Proof;
    RouteFacts Facts(G, Proof);
    auto M = G.initial();
    auto T = verifyRoute(G.P, R, M, Facts);
    if (T)
      return nullptr;
    llvm::consumeError(T.takeError());
    if (!Facts.Conflict)
      return nullptr;
    const size_t Bad = *Facts.Conflict;
    if (R[Bad] == Guard)
      return &*Match;
    // Earlier helper branches may have selected an empty argument
    // list. Retry only on real edges, then recheck from the beginning.
    if (!Retried.insert(R[Bad]).second || !fix(R, Bad))
      return nullptr;
  }
  return nullptr;
}

/// A high-fan-in dispatcher may be reached from many unrelated writers.
/// Search through the actual argument construction and writer call before
/// looking for a producer of the *contents* of the selected argument. The
/// waypoints are hints only: replay includes the real dispatch instruction,
/// and rejects a different record, stale slot, or unresolved callback.
bool Search::dispatch(size_t PC) {
  auto It = G.Dispatches.find(PC);
  if (It == G.Dispatches.end())
    return false;
  for (auto &D : It->second) {
    if (!room() || !G.charge())
      return false;
    Route Body;
    if (!dispatchPath(D, Body))
      continue;
    Slots Q{D.Argument};
    Links Next;
    Next.try_emplace(D.Argument, D.Argument);
    for (size_t N = 0; N < Q.size() && N < kCallXQualificationCone; ++N) {
      if (!room() || !G.charge())
        return false;
      auto Cur = Q[N];
      if (G.Sources.Releases.contains(Cur) && interested(Cur)) {
        Route R;
        for (auto S = Cur; S != D.Argument; S = Next.lookup(S))
          R.push_back(S);
        llvm::append_range(R, Body);
        if (join(PC, std::move(R)))
          return true;
      }
      auto add = [&](size_t S) {
        if (Next.try_emplace(S, Cur).second)
          Q.push_back(S);
      };
      for (auto S : G.Pred[Cur])
        add(S);
      for (auto S : G.callers(Cur))
        add(S);
    }
  }
  return false;
}

bool Search::inbound(size_t PC) {
  // The producer can lie farther away than the reverse search horizon,
  // on a route already checked for another use of the same receiver.
  // Revalidate the whole extension including the previous CALLX.
  if (const auto *P = Prior.lookup(PC); P && PC != Result->Slot) {
    Route Prefix(P->Witness.begin(), P->Witness.end() - 1);
    if (join(PC, std::move(Prefix)))
      return true;
  }
  const auto It = Incoming.find(PC);
  if (It == Incoming.end())
    return false;
  for (auto &[S, R] : It->second)
    if (S != Result->Slot && room() && join(PC, R))
      return true;
  return false;
}

/// A returned pair can be moved into a collection before the projected
/// call. Replaying only the immediate argument setup would lose both the
/// collection address and any initial cursor. Try the closest real entry
/// of the producing frame, without synthesizing any initial argument.
const Route &Search::setup(size_t Start) {
  auto [It, New] = Prologues.try_emplace(Start);
  auto &R = It->second;
  if (!New)
    return R;
  Links Next;
  Slots Q{Start};
  Next.try_emplace(Start, Start);
  for (size_t J = 0; J < Q.size() && J < kCallXQualificationCone; ++J) {
    if (!G.charge())
      return R;
    size_t S = Q[J];
    if (G.entry(S)) {
      while (S != Start) {
        R.push_back(S);
        S = Next.lookup(S);
      }
      break;
    }
    for (auto P : G.Pred[S])
      if (!G.Excluded[P] && Next.try_emplace(P, S).second)
        Q.push_back(P);
  }
  return R;
}

// A constructor can reload a narrow argument that a preceding
// validator has just returned to its caller. A route beginning after
// the guard cannot check that the chosen arm admits that input. Include
// the unique caller prefix and a short explicit return through the
// validator. This is a candidate, not a summary of all its returns.
void Search::includeValidator(llvm::ArrayRef<size_t> Setup, size_t Begin,
                              Route &R) const {
  const auto Prefix = Setup.take_front(Begin);
  if (Prefix.size() < 2 || !privateFrameSize(G) || !G.entry(Prefix.front()))
    return;
  auto &Guard = *G.Index.find(Prefix.back());
  auto &Read = *G.Index.find(Prefix.drop_back().back());
  if (Guard.Form != OperandForm::BranchImm ||
      Guard.Width != kDoubleWordBitWidth || Read.Op != Operation::Load ||
      Read.Dst != Guard.Dst || Read.Src != kFramePointerRegister ||
      Read.Semantics.MemoryWidth >= kDoubleWordBitWidth)
    return;
  // Look for a possible second read in the argument setup. The replay
  // checks the actual input identity, displacement and spill contents.
  if (!llvm::any_of(Setup.drop_front(Begin), [&](size_t PC) {
        const auto &I = *G.Index.find(PC);
        return I.Op == Operation::Load && I.Src != kFramePointerRegister &&
               I.Semantics.MemoryWidth == Read.Semantics.MemoryWidth;
      }))
    return;
  for (size_t J = Prefix.size() - 2; J; --J) {
    auto &Call = *G.Index.find(Prefix[J - 1]);
    if (Call.Call == CallKind::None)
      continue;
    if (!G.guest(Call) || !G.canReturn(*Call.CallTarget))
      return;
    Route Body;
    returns(*Call.CallTarget, Body, kCallXQualificationPrefix);
    if (Body.size() > kCallXQualificationPrefix ||
        llvm::any_of(Body, [&](unsigned PC) {
          return G.Index.find(PC)->Call != CallKind::None;
        }))
      return;
    llvm::append_range(R, Prefix.take_front(J));
    llvm::append_range(R, Body);
    llvm::append_range(R, Prefix.drop_front(J));
    return;
  }
}

bool Search::propose(size_t Start, const Route &Interior, bool Arguments,
                     bool Forwarded) {
  Route R;
  if (Initialize) {
    R = setup(Start);
    if (R.empty())
      return false;
  } else if (Arguments || !Interior.empty()) {
    auto Setup = G.prefix(Start, kCallXQualificationPrefix);
    auto Begin = Setup.end();
    while (Begin != Setup.begin()) {
      auto &I = *G.Index.find(*(Begin - 1));
      if (I.Call != CallKind::None || I.BranchTarget)
        break;
      --Begin;
    }
    includeValidator(Setup, Begin - Setup.begin(), R);
    R.append(Begin, Setup.end());
  }
  R.push_back(Start);
  llvm::append_range(R, Interior);
  while (Start != Result->Slot && R.size() < kCallXQualificationRouteSteps) {
    Start = Towards.lookup(Start);
    R.push_back(Start);
  }
  return Start == Result->Slot && check(std::move(R), Forwarded);
}

// Some callers package a returned trait object in a second dispatch
// object. Find a normal continuation through that outer object's table
// store. No summary crosses either call; replay checks both outputs.
bool Search::viaCarrier(size_t Start, Route &R) {
  const auto &B = body(Start);
  for (auto S : B.Seeds) {
    if (!G.charge())
      return false;
    const auto Base = G.P.Low.Instructions[S].Immediate;
    if (Base % 8 || !Tables.contains(Base))
      continue;
    const auto &Tail = viaOutput(S);
    if (Tail.empty())
      continue;
    pathTo(R, Start, S, B.Prev);
    llvm::append_range(R, Tail);
    return true;
  }
  return false;
}

bool Search::nested(size_t Start, Slots &Steps, unsigned Depth) {
  if (!room() || !G.charge())
    return false;
  const auto &Call = *G.Index.find(Steps.back());
  const auto Entry = *Call.CallTarget;
  if (!G.canReturn(Entry))
    return false;
  const auto &B = body(Entry);
  if (Depth) {
    for (size_t PC : B.Calls) {
      if (!room() || !G.charge())
        return false;
      if (llvm::is_contained(Steps, PC))
        continue;
      Steps.push_back(PC);
      if (nested(Start, Steps, Depth - 1))
        return true;
      Steps.pop_back();
    }
    return false;
  }
  for (size_t Seed : B.Seeds) {
    if (!room() || !G.charge())
      break;
    if (!interested(Seed))
      continue;
    const auto &Literal = *G.Index.find(Seed);
    size_t S = after(Literal);
    const auto *Next = G.Index.find(S);
    // A caller may forward the table to another argument before calling
    // the constructor. Keep the copies in the proposed path.
    const auto BeginArguments = S;
    while (Want.Tagged && Next && Next->Op == Operation::Mov &&
           Next->Form == OperandForm::DstSrc &&
           Next->Width == kDoubleWordBitWidth && Next->Src == Literal.Dst &&
           Next->Dst >= kFirstArgumentRegister &&
           Next->Dst < kFirstCalleeSavedRegister && Next->Dst != Literal.Dst &&
           S - BeginArguments < kCallXQualificationPrefix && G.charge()) {
      S = after(*Next);
      Next = G.Index.find(S);
    }
    const Route *Box =
        Next && G.guest(*Next) ? &ctor(*Next->CallTarget) : nullptr;
    const bool Inline = Next && Next->Op == Operation::Store &&
                        Next->Form == OperandForm::StoreReg &&
                        Next->Offset == 8 && Next->Dst == kReturnRegister &&
                        Next->Src == Literal.Dst;
    if (Want.Tagged && !Inline && (!Box || Box->empty()))
      continue;
    Route R;
    for (size_t J = 0; J < Steps.size(); ++J) {
      const size_t Entry = *G.Index.find(Steps[J])->CallTarget;
      const auto &Prev = body(Entry).Prev;
      size_t PC = J + 1 < Steps.size() ? Steps[J + 1] : Seed;
      pathTo(R, Entry, PC, Prev);
    }
    for (auto PC = BeginArguments; PC < S; PC = after(*G.Index.find(PC)))
      R.push_back(PC);
    const bool Forwarded = S != BeginArguments;
    if (Inline) {
      for (size_t K = R.size(); K; --K) {
        const auto &I = *G.Index.find(R[K - 1]);
        if (I.Call == CallKind::None)
          continue;
        Route A;
        if (G.guest(I) && allocation(*I.CallTarget, A))
          R.insert(R.begin() + K, A.begin(), A.end());
        break;
      }
    }
    if (Box && !Box->empty()) {
      R.push_back(S);
      llvm::append_range(R, *Box);
      S = after(*Next);
    }
    const auto finish = [&](Route Copy) {
      if (!Want.Tagged && Steps.size() > 1) {
        Route Wrapped = Copy;
        bool New = false;
        for (size_t J = Steps.size(); J > 1; --J) {
          auto S = after(*G.Index.find(Steps[J - 1]));
          if (viaCarrier(S, Wrapped))
            New = true;
          else
            returns(S, Wrapped);
        }
        const auto Before = Verified;
        if (New && propose(Start, Wrapped))
          return true;
        if (New && Collecting && Verified != Before)
          return false;
      }
      for (size_t J = Steps.size(); J > 1; --J)
        returns(after(*G.Index.find(Steps[J - 1])), Copy);
      return propose(Start, Copy, /*Arguments=*/false, Forwarded);
    };
    Route Tail;
    returns(S, Tail);
    if (!Want.Tagged && (!Box || Box->empty())) {
      const auto &Out = viaOutput(Seed);
      if (!Out.empty() && Out != Tail) {
        Route Copy = R;
        llvm::append_range(Copy, Out);
        const auto Before = Verified;
        if (finish(std::move(Copy)))
          return true;
        // A shorter error return is not a more useful route through
        // a producer already validated on its output-writing path.
        if (Collecting && Verified != Before)
          continue;
      }
    }
    llvm::append_range(R, Tail);
    if (finish(std::move(R)))
      return true;
  }
  return false;
}

void Search::run(CallXProof &P, Phase Strategy) {
  const bool Shared = Strategy == Phase::Shared;
  const bool Connect = Strategy == Phase::Connect || Shared;
  const bool Distant = Strategy == Phase::Distant;
  const bool Callback = Strategy == Phase::Callback;
  llvm::DenseSet<size_t> Across;
  Result = &P;
  Best.reset();
  Want = demand(G, P.Slot);
  Initialize = Strategy == Phase::Initialized;
  Recent = Strategy == Phase::Recent;
  Feedback = Strategy == Phase::Feedback;
  if (Initialize && Want.Tagged)
    return;
  Connecting = Connect;
  Collecting = false;
  Attempts = Visits = 0;
  const auto *Binding = Strategy == Phase::Binding ? blocked(P) : nullptr;
  if (Strategy == Phase::Binding && !Binding)
    return;
  Towards.clear();
  Towards.try_emplace(P.Slot, P.Slot);
  Slots Q{P.Slot};
  Slots Parents, Seeds, Entries;
  for (size_t J = 0; J < Q.size() && J < kCallXQualificationCone && room();
       ++J) {
    if (!G.charge())
      return;
    auto PC = Q[J];
    auto &I = *G.Index.find(PC);
    if (!Shared && (Connect || Feedback) && inbound(PC))
      return;
    if (Binding) {
      // The callback address is the second word of an argument, not
      // a method projected from a vtable at that same displacement.
      if (I.Op == Operation::LoadImm &&
          G.target({Kind::Constant, I.Immediate})) {
        if (Across.contains(PC))
          Seeds.push_back(PC);
        else if (propose(PC, {}, /*Arguments=*/true))
          return;
      }
    } else if (!Connect && (!Callback || Across.contains(PC))) {
      if (!Distant && !Initialize &&
          (I.Op == Operation::LoadImm || G.Sources.Releases.contains(PC)) &&
          interested(PC)) {
        if (propose(PC, {}))
          return;
        Seeds.push_back(PC);
      }
      if (G.guest(I) && Towards.lookup(PC) == after(I))
        Parents.push_back(PC);
      if (G.Calls.contains(PC))
        Entries.push_back(PC);
    }
    if (Distant)
      if (auto It = Incoming.find(PC); It != Incoming.end())
        for (const auto &[Caller, R] : It->second)
          if (Towards.try_emplace(Caller, PC).second)
            Q.push_back(Caller);
    auto enqueue = [&](size_t S, bool Through) {
      if (!G.Excluded[S] && Towards.try_emplace(S, PC).second) {
        Q.push_back(S);
        if (Through)
          Across.insert(S);
      }
    };
    if (Callback && !Across.contains(PC) && dispatch(PC))
      return;
    if (Callback) {
      // An earlier route may have resolved the outer receiver, but not
      // filled all of its members. Re-search its producers from the
      // inner query as well; the outer target is rechecked on the way.
      if (auto It = Incoming.find(PC); It != Incoming.end())
        for (const auto &[Caller, R] : It->second)
          enqueue(Caller, true);
      if (auto It = G.Callbacks.find(PC); It != G.Callbacks.end())
        for (auto C : It->second)
          enqueue(C, true);
    }
    bool Link = (Binding || Callback) && Across.contains(PC);
    for (auto S : G.Pred[PC])
      enqueue(S, Link);
    if (!Initialize)
      for (auto S : G.callers(PC))
        enqueue(S, Link || (Binding && PC != Binding->Entry));
  }
  if (Binding) {
    // A direct caller does not need a return or a helper to construct
    // its argument. Try those before more distant producers.
    for (auto S : Seeds)
      if (!room() || propose(S, {}, /*Arguments=*/true))
        break;
    return;
  }
  // A sibling call may have needed a nested constructor that the
  // shortest return skipped. Reuse its balanced prefix up to the last
  // shared instruction. Do not import the previous machine or its target.
  if (Shared) {
    // Allocation commits are strong evidence of a complete producer.
    // Only spend the remaining replay budget on private spill routes.
    for (bool Allocated : {true, false})
      for (const auto &Old : G.Report.Sites) {
        if (!room() || !G.charge())
          return;
        const auto &Path = Old.Witness;
        const bool HasAllocation = !Old.Allocations.empty();
        if (Old.Kind != CallXProofKind::SelectedRoute ||
            HasAllocation != Allocated ||
            (!Allocated && Old.PrivateEffects.empty()) || Path.empty() ||
            !Towards.contains(Path.front()))
          continue;
        if (!G.charge(Path.size()))
          return;
        for (size_t J = Path.size(); J > 1; --J)
          if (Towards.contains(Path[J - 1])) {
            Route R(Path.begin(), Path.begin() + J - 1);
            if (join(Path[J - 1], std::move(R)))
              return;
            break;
          }
      }
  }
  if (Connect)
    return;
  // A producer inside a loop may store through an argument. Try its
  // callers when the literal alone cannot identify the destination.
  if (!Want.Tagged && !Seeds.empty()) {
    for (auto E : Entries) {
      const auto &Back = body(E).Prev;
      for (auto PC : Seeds) {
        if (!room() || !G.charge())
          return;
        if (!Back.contains(PC))
          continue;
        for (auto C : G.callers(E)) {
          if (!room() || !G.charge())
            return;
          Route R;
          auto Args = G.prefix(C, kCallXQualificationPrefix);
          llvm::append_range(R, Args);
          R.push_back(C);
          pathTo(R, E, PC, Back);
          R.pop_back();
          if (join(PC, std::move(R)))
            return;
        }
      }
    }
  }
  Collecting = !Initialize && !Distant && Want.Field && *Want.Field >= 24 &&
               !Want.Tagged;
  auto Split =
      std::min(Parents.size(), size_t(kCallXQualificationSliceCallers));
  auto Candidates = Initialize ? llvm::ArrayRef(Parents)
                    : Distant  ? llvm::ArrayRef(Parents).drop_front(Split)
                               : llvm::ArrayRef(Parents).take_front(Split);
  for (unsigned D = 0; D < (Initialize ? 1 : kCallXQualificationProducerDepth);
       ++D) {
    for (auto PC : Candidates) {
      Slots Steps{PC};
      if (!room() || !G.charge() || nested(PC, Steps, D))
        return;
    }
  }
}

} // namespace

void discoverRoutes(Graph &G) {
  Search Engine(G);
  // Explore cheap nearby origins first. Reuse the checked caller paths,
  // then look past the local fan-in for a producer in an enclosing frame.
  for (auto Strategy :
       {Phase::Producers, Phase::Connect, Phase::Distant, Phase::Callback,
        Phase::Initialized, Phase::Recent, Phase::Feedback, Phase::Shared})
    for (auto &P : G.Report.Sites)
      if (P.Kind == CallXProofKind::Unresolved)
        Engine.run(P, Strategy);
  // This cannot consume the search budget needed by unresolved sites.
  for (auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::FormatterBinding &&
        G.WriterCallbacks.contains(P.Slot))
      Engine.run(P, Phase::Binding);
}

} // namespace neverd::sbf::callx
