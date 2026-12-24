//===- SBFCallXResult.cpp - Correlated object-return guards ---------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Relate normal guest returns to the caller's result and drop guards.
/// An unaccounted return cannot rule out a call.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace neverd::sbf::callx {
namespace {

/// A result producer has an exit common to all normal paths. The final
/// stores to its out-pointer give the discriminant and a payload word.
/// For one discriminant, every payload is an immutable table with a null
/// drop. The payload on other arms need not even be an address.
struct Return {
  int Tag;
  int Payload;
  uint64_t Success;
  uint64_t Failure;
  bool Pair = false;
};

static bool wordStore(const MedInstruction &I) {
  return I.Op == Operation::Store && I.Form == OperandForm::StoreReg &&
         I.Semantics.MemoryWidth == kDoubleWordBitWidth;
}

/// Require an unconditional copy of the out argument into a saved
/// register. No other ordinary definition, return or tail entry can
/// stand in for this particular return.
static bool returnsVia(const Graph &G, size_t PC, size_t Exit, unsigned Base) {
  if (Base < kFirstCalleeSavedRegister || Base >= kFramePointerRegister)
    return false;
  const auto *I = G.Index.find(PC);
  while (I && !I->BranchTarget && I->Call == CallKind::None &&
         I->Op != Operation::Exit) {
    if (!G.charge())
      return false;
    if (I->Semantics.WritesDestination) {
      if (I->Dst == kFirstArgumentRegister)
        return false;
      if (I->Dst == Base)
        break;
    }
    I = G.Index.find(after(*I));
  }
  if (!I || I->Op != Operation::Mov || I->Form != OperandForm::DstSrc ||
      I->Dst != Base || I->Src != kFirstArgumentRegister ||
      I->Width != kDoubleWordBitWidth)
    return false;
  llvm::DenseSet<size_t> Seen;
  Slots Work{after(*I)};
  while (!Work.empty()) {
    auto S = Work.pop_back_val();
    if (!Seen.insert(S).second)
      continue;
    auto *J = G.Index.find(S);
    if (!J || Seen.size() > kCallXQualificationCone || !G.charge() ||
        (J->Semantics.WritesDestination && J->Dst == Base) ||
        (J->Op == Operation::Exit && S != Exit))
      return false;
    if (J->BranchTarget)
      Work.push_back(*J->BranchTarget);
    if (!G.stops(*J))
      Work.push_back(after(*J));
  }
  return Seen.contains(Exit);
}

static std::optional<Return> summary(const Graph &G, const MedInstruction &Tag,
                                     const MedInstruction &Payload,
                                     const std::set<uint64_t> &Tables) {
  if (!wordStore(Tag) || Tag.Dst != Payload.Dst ||
      (Tag.Offset < Payload.Offset + 8 && Payload.Offset < Tag.Offset + 8))
    return std::nullopt;
  std::map<uint64_t, bool> Null;
  for (auto PC : G.Pred[Tag.Slot]) {
    RegisterState Args{};
    for (auto P : G.prefix(PC, kCallXQualificationPrefix))
      applyRegisterTransfer(*G.Index.find(P), Args, G.P.ExecutableImage);
    applyRegisterTransfer(*G.Index.find(PC), Args, G.P.ExecutableImage);
    auto K = Args[Tag.Src], T = Args[Payload.Src];
    if (K.ValueKind != Kind::Constant)
      return std::nullopt;
    auto [It, New] = Null.try_emplace(K.Value, true);
    It->second &= T.ValueKind == Kind::Constant && Tables.contains(T.Value);
  }
  if (Null.size() != 2 || (!Null.begin()->second && !Null.rbegin()->second))
    return std::nullopt;
  const auto First = Null.begin()->second;
  return Return{Tag.Offset, Payload.Offset,
                First ? Null.begin()->first : Null.rbegin()->first,
                First ? Null.rbegin()->first : Null.begin()->first};
}

using Returns = llvm::DenseMap<size_t, Return>;
/// When a constructor returns a pair rather than a Result, every
/// definition of the returned table must be immutable with a null drop.
/// No single producer path, however precise, can justify this exclusion.
static bool allNull(const Graph &G, const MedInstruction &Store,
                    const std::set<uint64_t> &Tables) {
  using Point = std::pair<size_t, unsigned>;
  llvm::SmallVector<Point, 8> Work{{Store.Slot, Store.Src}};
  llvm::DenseSet<Point> Seen;
  bool Found = false;
  while (!Work.empty()) {
    auto [S, R] = Work.pop_back_val();
    if (!Seen.insert({S, R}).second)
      continue;
    if (!G.charge() || G.entry(S) || G.Pred[S].empty() ||
        Seen.size() > kCallXQualificationPrefix)
      return false;
    for (auto P : G.Pred[S]) {
      const auto &I = *G.Index.find(P);
      if (R < callClobberedRegisterCount(I.Call))
        return false;
      if (!I.Semantics.WritesDestination || I.Dst != R)
        Work.emplace_back(P, R);
      else if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc &&
               I.Width == kDoubleWordBitWidth)
        Work.emplace_back(P, I.Src);
      else if (I.Op == Operation::LoadImm && Tables.contains(I.Immediate))
        Found = true;
      else
        return false;
    }
  }
  return Found;
}

static Returns factories(const Graph &G, bool PairOnly = false) {
  Returns Out;
  std::set<uint64_t> Tables;
  for (const auto &T : G.Sources.Tables)
    if (!T.Drop)
      Tables.insert(T.Base);
  if (Tables.empty())
    return Out;
  for (const auto &I : G.P.Med.Instructions) {
    if (I.Op != Operation::Exit || G.Pred[I.Slot].size() != 1 ||
        G.entry(I.Slot))
      continue;
    const auto &Last = *G.Index.find(G.Pred[I.Slot].front());
    if (!wordStore(Last) || G.Pred[Last.Slot].size() != 1 || G.entry(Last.Slot))
      continue;
    const auto &Tag = *G.Index.find(G.Pred[Last.Slot].front());
    if (G.entry(Tag.Slot))
      continue;
    std::optional<Return> R;
    if (PairOnly) {
      if (wordStore(Tag) && Tag.Dst == Last.Dst && Tag.Offset == 8 &&
          Last.Offset == 0 && allNull(G, Tag, Tables))
        R = Return{0, 8, 0, 0, true};
    } else if (G.Pred[Tag.Slot].size() >= 2)
      R = summary(G, Tag, Last, Tables);
    if (!R)
      continue;
    llvm::DenseSet<size_t> Cone;
    Slots Entries;
    if (!G.cone(Tag.Slot, Cone, Entries, kCallXQualificationCone))
      continue;
    for (auto E : Entries)
      if (returnsVia(G, E, I.Slot, Tag.Dst))
        for (auto C : G.callers(E))
          Out.try_emplace(C, *R);
  }
  return Out;
}

enum class Part { Unknown, Frame, Discriminant, Pending, Table, Zero };
struct Fact {
  Part K = Part::Unknown;
  int64_t Key = 0;
  bool operator==(const Fact &) const = default;
};

/// A pending table and discriminant are correlated only within one
/// invocation. Kill old pending names even if a loop reuses the same
/// result address. At a join, keep only identical must-facts.
struct State {
  std::array<Fact, kRegisterCount> R{};
  std::map<int64_t, Fact> M;

  State() { R[kFramePointerRegister] = {Part::Frame}; }

  bool intersect(const State &Other) {
    bool Changed = false;
    for (unsigned J = 0; J < R.size(); ++J)
      if (R[J].K != Part::Unknown && R[J] != Other.R[J]) {
        R[J] = {};
        Changed = true;
      }
    auto Removed = std::erase_if(M, [&](const auto &E) {
      const auto I = Other.M.find(E.first);
      return I == Other.M.end() || I->second != E.second;
    });
    return Removed || Changed;
  }

  void test(int64_t Key, bool OK) {
    const auto Refine = [&](Fact &V) {
      if (V.Key != Key)
        return;
      if (V.K == Part::Pending)
        V = {OK ? Part::Table : Part::Unknown};
      else if (V.K == Part::Discriminant)
        V = {};
    };
    for (auto &V : R)
      Refine(V);
    for (auto &[K, V] : M)
      Refine(V);
    std::erase_if(M, [](const auto &E) { return E.second.K == Part::Unknown; });
  }
  void write(int64_t Offset, int Width, Fact V) {
    std::erase_if(M, [&](const auto &E) {
      return E.first < Offset + Width && E.first + 8 > Offset;
    });
    if (V.K != Part::Unknown && Width == 8)
      M.emplace(Offset, V);
  }

  void assign(const MedInstruction &I) {
    Fact V;
    if (I.Op == Operation::Load &&
        I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
      auto Base = R[I.Src];
      if (Base.K == Part::Frame) {
        if (auto It = M.find(Base.Key + I.Offset); It != M.end())
          V = It->second;
      } else if (Base.K == Part::Table && !I.Offset)
        V = {Part::Zero};
    } else if (I.Width == kDoubleWordBitWidth) {
      if (I.Op == Operation::Mov && I.Form == OperandForm::DstSrc)
        V = R[I.Src];
      if ((I.Op == Operation::Add || I.Op == Operation::Sub) &&
          I.Form == OperandForm::DstImm && R[I.Dst].K == Part::Frame) {
        const auto Delta = int64_t(int32_t(I.Immediate));
        V = {Part::Frame,
             R[I.Dst].Key + (I.Op == Operation::Add ? Delta : -Delta)};
      }
    }
    R[I.Dst] = V;
  }
};

class Propagate {
  Graph &G;
  const Returns &Sites;
  const std::set<uint64_t> *Null;
  llvm::BitVector Region;
  llvm::BitVector Reached;
  std::map<size_t, State> Joins;
  llvm::SmallVector<std::pair<size_t, State>, 4> Work;
  std::set<size_t> Private;
  std::set<size_t> Guards;

  void send(size_t S, const State &V) {
    if (S < Region.size() && Region[S])
      Work.emplace_back(S, V);
  }
  void branch(const MedInstruction &I, State &S);
  bool run();

public:
  Propagate(Graph &G, const Returns &Sites,
            const std::set<uint64_t> *Null = nullptr)
      : G(G), Sites(Sites), Null(Null), Region(G.Reachable.size()),
        Reached(G.Reachable.size()) {}
  void prove(const llvm::BitVector *Restricted = nullptr);
};

void Propagate::branch(const MedInstruction &I, State &S) {
  const auto Test = S.R[I.Dst];
  if ((I.Op == Operation::Eq || I.Op == Operation::Ne) &&
      I.Form == OperandForm::BranchImm && I.Width == kDoubleWordBitWidth) {
    const uint64_t K = operand(I, {}).Value;
    const auto Edge = [&](bool Match) {
      return (I.Op == Operation::Eq) == Match ? *I.BranchTarget : after(I);
    };
    if (Test.K == Part::Zero) {
      Guards.insert(I.Slot);
      send(Edge(K == 0), S);
      return;
    }
    if (Test.K == Part::Discriminant) {
      auto &Output = Sites.find(Test.Key)->second;
      if (K == Output.Success || K == Output.Failure) {
        auto T = S;
        T.test(Test.Key, true);
        S.test(Test.Key, false);
        send(Edge(K == Output.Success), T);
        send(Edge(K == Output.Failure), S);
        return;
      }
    }
  }
  send(*I.BranchTarget, S);
  if (I.Op != Operation::Jump)
    send(after(I), S);
}

bool Propagate::run() {
  size_t Visits = 0;
  size_t Saved = 0;
  while (!Work.empty()) {
    auto [PC, S] = Work.pop_back_val();
    if (++Visits > kCallXQualificationSliceVisits || !G.charge() ||
        Work.size() > kCallXQualificationCone ||
        S.M.size() > kCallXQualificationPrefix)
      return false;
    if (G.Pred[PC].size() > 1 || G.entry(PC)) {
      auto [It, New] = Joins.try_emplace(PC, S);
      if (!New) {
        if (!It->second.intersect(S))
          continue;
        S = It->second;
      } else {
        Saved += S.R.size() + S.M.size();
        if (Saved > kCallXQualificationEvidenceElements)
          return false;
      }
    }
    Reached.set(PC);
    const auto &I = *G.Index.find(PC);
    if (I.BranchTarget) {
      branch(I, S);
      continue;
    }
    if (G.stops(I))
      continue;
    if (I.Call != CallKind::None) {
      if (!S.M.empty())
        Private.insert(PC);
      if (auto It = Sites.find(PC); It != Sites.end()) {
        S.test(PC, false);
        const auto Out = S.R[kFirstArgumentRegister];
        const auto &F = It->second;
        if (Out.K == Part::Frame) {
          const auto Lo = Out.Key + std::min(F.Tag, F.Payload);
          S.write(Lo, std::abs(F.Payload - F.Tag) + 8, {});
          if (F.Pair)
            S.write(Out.Key + F.Payload, 8, {Part::Table});
          else {
            S.write(Out.Key + F.Tag, 8, {Part::Discriminant, int64_t(PC)});
            S.write(Out.Key + F.Payload, 8, {Part::Pending, int64_t(PC)});
          }
        } else {
          S.M.clear();
        }
      } else {
        // A saved result is private only after it has been checked.
        // Never transport an unchecked tag through another invocation.
        std::erase_if(S.M, [](const auto &E) {
          return E.second.K == Part::Pending ||
                 E.second.K == Part::Discriminant;
        });
      }
      std::fill_n(S.R.begin(), callClobberedRegisterCount(I.Call), Fact{});
    } else if (I.Op == Operation::Store) {
      const auto Base = S.R[I.Dst];
      if (Base.K == Part::Frame)
        S.write(Base.Key + I.Offset, I.Semantics.MemoryWidth / kBitsPerByte,
                I.Form == OperandForm::StoreReg ? S.R[I.Src] : Fact{});
      else if (!S.M.empty())
        Private.insert(PC);
    } else if (Null && I.Op == Operation::LoadImm &&
               Null->contains(I.Immediate)) {
      S.R[I.Dst] = {Part::Table};
    } else if (I.Op == Operation::And && I.Form == OperandForm::DstImm &&
               S.R[I.Dst].K == Part::Discriminant &&
               I.Width == kDoubleWordBitWidth) {
      const auto &F = Sites.find(S.R[I.Dst].Key)->second;
      // Masking a boolean discriminant with one is an identity on
      // both reaching values, not a new assertion about other bits.
      if ((F.Success | F.Failure) & ~operand(I, {}).Value)
        S.R[I.Dst] = {};
    } else if (I.Semantics.WritesDestination) {
      S.assign(I);
    }
    send(after(I), S);
  }
  return true;
}

void Propagate::prove(const llvm::BitVector *Restricted) {
  // Start before each call's straight-line argument setup. Every edge
  // entering this region from outside contributes an unknown state, even
  // for shared epilogues and externally released addresses.
  Slots Queue;
  if (Restricted)
    Region = *Restricted;
  else
    for (const auto &[C, R] : Sites) {
      auto Prefix = G.prefix(C, kCallXQualificationPrefix);
      Queue.push_back(Prefix.empty() ? C : Prefix.front());
    }
  while (!Queue.empty()) {
    const auto S = Queue.pop_back_val();
    if (S >= Region.size() || Region[S] || !G.Reachable[S])
      continue;
    if (!G.charge())
      return;
    Region.set(S);
    const auto &I = *G.Index.find(S);
    if (I.BranchTarget)
      Queue.push_back(*I.BranchTarget);
    if (!G.stops(I))
      Queue.push_back(after(I));
  }
  for (size_t S : Region.set_bits())
    if (G.entry(S) || G.Pred[S].empty() ||
        llvm::any_of(G.Pred[S], [&](size_t P) { return !Region[P]; }))
      Work.emplace_back(S, State{});
  if (!run()) {
    ++G.Report.IncompleteSlices;
    return;
  }
  if (Guards.empty())
    return;
  Slots Calls;
  for (const auto &[C, R] : Sites)
    if (Region[C])
      Calls.push_back(C);
  llvm::sort(Calls);
  size_t Remaining = kCallXQualificationEvidenceElements;
  const size_t Size = Guards.size() + Calls.size() + Private.size();
  for (auto &Pr : G.Report.Sites) {
    if (Pr.Kind != CallXProofKind::Unresolved || !Region[Pr.Slot] ||
        Reached[Pr.Slot])
      continue;
    if (Size > Remaining)
      break;
    Remaining -= Size;
    Pr.Kind =
        Null ? CallXProofKind::NullDropGuard : CallXProofKind::ResultGuard;
    Pr.Witness.assign(Guards.begin(), Guards.end());
    Pr.InputCalls.assign(Calls.begin(), Calls.end());
    Pr.PrivateEffects.assign(Private.begin(), Private.end());
  }
}

/// Collect every reaching definition of r0 on a normal return. In
/// particular, a single nonliteral definition or an uninitialized return
/// invalidates the whole summary. A terminal forwarding call can contribute
/// its own result set, subject to the same constraints.
static bool scalarResults(const Graph &G, size_t Entry, unsigned Depth,
                          std::set<uint64_t> &Values, std::set<size_t> &Calls) {
  if (Depth == kCallXQualificationProducerDepth)
    return false;
  llvm::DenseSet<size_t> Body, Seen;
  Slots Work{Entry}, Back;
  while (!Work.empty()) {
    size_t PC = Work.pop_back_val();
    if (!Body.insert(PC).second)
      continue;
    const auto *I = G.Index.find(PC);
    if (!I || !G.Reachable[PC] || Body.size() > kCallXQualificationCone ||
        !G.charge())
      return false;
    if (I->Op == Operation::Exit)
      Back.push_back(PC);
    if (I->BranchTarget)
      Work.push_back(*I->BranchTarget);
    if (!G.stops(*I))
      Work.push_back(after(*I));
  }
  bool Found = false;
  while (!Back.empty()) {
    const size_t PC = Back.pop_back_val();
    if (!Seen.insert(PC).second)
      continue;
    if (PC == Entry || !G.charge())
      return false;
    for (size_t P : G.Pred[PC]) {
      if (!Body.contains(P))
        continue;
      const auto &I = *G.Index.find(P);
      if (I.Call != CallKind::None) {
        if (!G.guest(I) || !Calls.insert(P).second ||
            Calls.size() > kCallXQualificationSliceCallers ||
            !scalarResults(G, *I.CallTarget, Depth + 1, Values, Calls))
          return false;
      } else if (I.Semantics.WritesDestination && I.Dst == kReturnRegister) {
        if (I.Op != Operation::LoadImm &&
            (I.Op != Operation::Mov || I.Form != OperandForm::DstImm))
          return false;
        RegisterState R{};
        applyRegisterTransfer(I, R, G.P.ExecutableImage);
        if (R[kReturnRegister].ValueKind != Kind::Constant)
          return false;
        Values.insert(R[kReturnRegister].Value);
        if (Values.size() > kCallXQualificationSliceCallers)
          return false;
      } else {
        Back.push_back(P);
        continue;
      }
      Found = true;
    }
  }
  return Found;
}

/// A discriminant may be returned directly, instead of in a tagged
/// output. Start with r0 alone and require a contradictory branch on
/// the unique suffix for every possible normal return.
static void guardScalar(const Graph &G, CallXProof &Pr) {
  auto Path = G.prefix(Pr.Slot, kCallXQualificationPrefix);
  const auto It = llvm::find_if(llvm::reverse(Path), [&](size_t S) {
    return G.Index.find(S)->Call != CallKind::None;
  });
  if (It == Path.rend() || !G.guest(*G.Index.find(*It)))
    return;
  std::set<uint64_t> Values;
  std::set<size_t> Calls{*It}, Guards;
  if (!scalarResults(G, *G.Index.find(*It)->CallTarget, 0, Values, Calls))
    return;
  for (auto K : Values) {
    MachineState M{};
    M.Registers[kReturnRegister] = {Kind::Constant, K};
    bool Blocked = false;
    for (auto J = It.base(); J != Path.end(); ++J) {
      if (!G.charge())
        return;
      const auto &I = *G.Index.find(*J);
      if (I.Semantics.Terminator == TerminatorKind::ConditionalJump) {
        const auto Next = J + 1 == Path.end() ? Pr.Slot : *(J + 1);
        if (auto Taken = decide(I, M);
            Taken && (*Taken ? *I.BranchTarget : after(I)) != Next) {
          Guards.insert(*J);
          Blocked = true;
          break;
        }
      }
      applyRegisterTransfer(I, M.Registers, G.P.ExecutableImage);
    }
    if (!Blocked)
      return;
  }
  Pr.Kind = CallXProofKind::ScalarGuard;
  Pr.InputCalls.assign(Calls.begin(), Calls.end());
  Pr.Witness.assign(Guards.begin(), Guards.end());
}

} // namespace

void proveScalarGuards(Graph &G) {
  for (auto &P : G.Report.Sites)
    if (P.Kind == CallXProofKind::Unresolved)
      guardScalar(G, P);
}

void proveResultGuards(Graph &G) {
  if (!G.Options.PrivateFrames ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  auto Sites = factories(G);
  if (!Sites.empty())
    Propagate(G, Sites).prove();
}

/// Restrict the direct-table proof to the reverse cones of outstanding
/// guarded calls. An additional entry to any cone contributes an unknown
/// machine. At joins, two different null-drop tables still prove a null
/// drop word; an unknown input or a partial overwrite does not.
void proveNullDropGuards(Graph &G) {
  if (!G.Options.PrivateFrames ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  std::set<uint64_t> Tables;
  for (const auto &T : G.Sources.Tables)
    if (!T.Drop)
      Tables.insert(T.Base);
  if (Tables.empty())
    return;
  llvm::BitVector Region(G.Reachable.size());
  for (const auto &P : G.Report.Sites) {
    if (P.Kind != CallXProofKind::Unresolved || Region[P.Slot])
      continue;
    const auto R = G.Index.find(P.Slot)->CallRegister;
    auto Path = G.prefix(P.Slot, kCallXQualificationPrefix);
    // An error return and a success return may have separate null
    // checks just before the shared call block.
    const auto Head = Path.empty() ? P.Slot : Path.front();
    llvm::append_range(Path, G.Pred[Head]);
    if (!llvm::any_of(Path, [&](size_t S) {
          const auto &I = *G.Index.find(S);
          return I.Dst == R && !I.Immediate &&
                 I.Form == OperandForm::BranchImm &&
                 (I.Op == Operation::Ne || I.Op == Operation::Eq);
        }))
      continue;
    llvm::DenseSet<size_t> Live;
    Slots Entries;
    if (!G.cone(P.Slot, Live, Entries, kCallXQualificationCone))
      continue;
    for (auto S : Live)
      Region.set(S);
  }
  if (Region.none())
    return;
  const auto Sites = factories(G, true);
  Propagate(G, Sites, &Tables).prove(&Region);
}

} // namespace neverd::sbf::callx
