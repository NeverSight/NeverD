//===- SBFCallXSlice.cpp - Backward cut, forward guarded replay -----------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Build bounded predecessor cuts and replay their paths forward. Only
/// a completed all-path check can establish a guarded exclusion.
///
//===----------------------------------------------------------------------===//

#include "SBFCallXQualificationDetail.h"
#include "SBFCallXRouteFacts.h"

#include "llvm/ADT/FoldingSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Allocator.h"

#include <algorithm>
#include <array>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <unordered_set>
#include <utility>
#include <vector>

namespace neverd::sbf::callx {
namespace {

constexpr uint64_t Sign = uint64_t(1) << 63;

enum class Focus {
  Local,
  Vector,
  Box,
  Parts,
  Field,
  Tagged,
  Reader,
  Capacity,
  Collection,
  Resize
};

/// An invocation enters its child only at the selected direct calls. Every
/// incoming edge crossing the outer cut supplies an *unknown* machine.
struct Scope {
  llvm::DenseSet<size_t> Live;
  llvm::DenseSet<size_t> Down;
  Slots Roots;
};

struct Plan {
  std::vector<Scope> Scopes;
  Focus Mode;
  std::optional<int16_t> Pointer;
  size_t Goal;

  bool build(Graph &G, unsigned Depth);
};

/// Grow the reverse cut one instruction at a time. A limit is not a reason
/// to drop a predecessor: it becomes another root. At an enclosing split
/// we can start with its basic block, rather than unrelated earlier work.
static bool outer(Graph &G, size_t Stop, Scope &Top, bool Split, size_t Limit) {
  std::set<size_t> Frontier{Stop};
  llvm::DenseSet<size_t> Seen;
  bool Root = false;
  size_t LastSingle = 0;
  while (!Frontier.empty() && Seen.size() < Limit) {
    if (!G.charge())
      return false;
    const size_t S = *Frontier.rbegin();
    if (Split && !Root && Frontier.size() == 1 &&
        Seen.size() - LastSingle > kCallXQualificationPrefix / 2) {
      // No entry into the suffix has been seen, and all incoming edges
      // pass this cut. Include the straight prefix feeding its predicate.
      Seen.insert(S);
      size_t Start = S;
      const auto Prefix = G.prefix(S, kCallXQualificationPrefix);
      for (size_t PC : llvm::reverse(Prefix)) {
        const auto &I = *G.Index.find(PC);
        if (I.BranchTarget || I.Call != CallKind::None ||
            !Seen.insert(PC).second)
          break;
        Start = PC;
      }
      Top.Roots.push_back(Start);
      Frontier.clear();
      break;
    }
    if (Frontier.size() == 1)
      LastSingle = Seen.size();
    Frontier.erase(S);
    Seen.insert(S);
    if (G.entry(S)) {
      Root = true;
      Top.Roots.push_back(S);
    }
    for (auto T : G.Pred[S])
      if (!Seen.contains(T))
        Frontier.insert(T);
  }
  // Cut at the successors of unfinished predecessors, not at the predecessor
  // with an accidental assumption about which edge it takes.
  if (!Frontier.empty())
    for (auto S : Seen)
      if (llvm::any_of(G.Pred[S],
                       [&](size_t T) { return Frontier.contains(T); }))
        Top.Roots.push_back(S);
  Top.Live.insert(Seen.begin(), Seen.end());
  return !Top.Roots.empty();
}

bool Plan::build(Graph &G, unsigned Depth) {
  Scopes.resize(Depth + 1);
  Slots Stops{Goal};
  for (size_t D = Depth; D; --D) {
    auto &Inner = Scopes[D];
    auto &Parent = Scopes[D - 1];
    Slots Entries;
    for (size_t S : Stops)
      if (!Inner.Live.contains(S) &&
          !G.cone(S, Inner.Live, Entries, kCallXQualificationCone))
        return false;
    Stops.clear();
    for (size_t S : Entries) {
      if (G.External[S] || G.callers(S).empty())
        return false;
      for (auto C : G.callers(S))
        if (Parent.Down.insert(C).second)
          Stops.push_back(C);
    }
    if (Stops.empty() || Stops.size() > kCallXQualificationSliceCallers)
      return false;
  }
  auto &Top = Scopes.front();
  for (size_t S : Stops)
    if (!outer(G, S, Top, Mode == Focus::Parts || Mode == Focus::Box,
               (Mode == Focus::Tagged || Mode == Focus::Reader)
                   ? kCallXQualificationPrefix / 2
                   : kCallXQualificationCone))
      return false;
  llvm::sort(Top.Roots);
  Top.Roots.erase(std::unique(Top.Roots.begin(), Top.Roots.end()),
                  Top.Roots.end());
  return true;
}

struct SavedFrame {
  size_t Call;
  std::array<Value, kCalleeSavedRegisterCount + 1> Saved;
};

struct Path {
  size_t PC;
  MachineState M;
  llvm::SmallVector<SavedFrame, 2> Helpers;
  size_t ScopeIndex = 0;
  unsigned Objects = 0;
  size_t Origin = 0;
  bool NotSentinel = false;
  size_t History = 0;
};

struct ProfileHash {
  size_t operator()(const llvm::FoldingSetNodeIDRef &ID) const {
    return ID.ComputeHash();
  }
};

struct Body {
  size_t Size = 0;
  bool HeapCursor = false;
  bool HasHalfword = false;
  bool Returns = false;
  bool HasCallX = false;
  bool HasNiche = false;
  bool Cyclic = false;
};

/// Summarize only inlining costs and features. Never use truncation here
/// to remove a control-flow edge.
static Body inspect(const Graph &G, size_t Entry) {
  Body B;
  llvm::DenseSet<size_t> Seen;
  Slots Work{Entry};
  while (!Work.empty()) {
    size_t S = Work.pop_back_val();
    const auto *I = G.Index.find(S);
    if (!I || !Seen.insert(S).second)
      continue;
    if (!G.charge() || ++B.Size > kCallXQualificationCone / 2)
      return {};
    B.HasCallX |= I->Op == Operation::CallX;
    B.Returns |= I->Op == Operation::Exit;
    B.HasHalfword |= I->Op == Operation::Store &&
                     I->Semantics.MemoryWidth == kHalfWordBitWidth;
    B.HeapCursor |= I->Op == Operation::LoadImm && I->Immediate == kHeapStart;
    B.HasNiche |= I->Op == Operation::LoadImm && (I->Immediate & Sign);
    if (I->BranchTarget)
      Work.push_back(*I->BranchTarget);
    if (!G.stops(*I))
      Work.push_back(after(*I));
  }
  // Expanding a copy or a scanner can enumerate one distinct counter
  // for every byte. Keep cyclic helpers opaque, even if their text is tiny.
  llvm::DenseMap<size_t, unsigned> InDegree;
  for (size_t S : Seen) {
    auto &N = InDegree[S];
    for (size_t Pred : G.Pred[S])
      N += Seen.contains(Pred);
    if (!N)
      Work.push_back(S);
  }
  size_t Done = 0;
  while (!Work.empty()) {
    auto S = Work.pop_back_val();
    ++Done;
    const auto &I = *G.Index.find(S);
    auto Visit = [&](size_t T) {
      if (auto It = InDegree.find(T);
          It != InDegree.end() && It->second && !--It->second)
        Work.push_back(T);
    };
    if (I.BranchTarget)
      Visit(*I.BranchTarget);
    if (!G.stops(I))
      Visit(after(I));
  }
  B.Cyclic = Done != Seen.size();
  return B;
}

class Slice {
public:
  explicit Slice(Graph &G, std::optional<size_t> CapacityTest = std::nullopt)
      : G(G), CapacityTest(CapacityTest) {}
  bool check(CallXProof &Proof, Focus Mode, unsigned Depth,
             std::optional<int16_t> Pointer = std::nullopt);

private:
  Graph &G;
  llvm::DenseMap<size_t, Body> Bodies;
  std::vector<Path> Work;
  struct Profiles {
    llvm::BumpPtrAllocator Storage;
    std::unordered_set<llvm::FoldingSetNodeIDRef, ProfileHash> Keys;
  };
  std::shared_ptr<const SymbolicAddressSpace> Heap;
  Plan A{};
  size_t Visits = 0;
  size_t Bytes = 0;
  size_t Pruned = 0;
  llvm::DenseMap<size_t, RegisterState> LoopInputs;
  std::set<size_t> Private, Allocations, Capacities, Inlined, NullGuards;
  std::map<std::pair<size_t, size_t>, MachineState> Joins;
  bool Incomplete = false;
  std::optional<Value> Required;
  std::optional<size_t> CapacityTest;
  std::optional<std::pair<size_t, unsigned>> Filter;
  llvm::DenseSet<size_t> ResizeCalls;
  Slots Summary;
  std::vector<std::pair<size_t, size_t>> Steps;
  std::optional<CallXProof> Selected;
  bool Reached = false;
  bool select(const Path &S);
  bool resize(size_t Entry, Value Header, Slots &Evidence);
  bool run();
  bool seen(Path &S, Profiles &Visited);
  bool expand(const MedInstruction &I, const Path &S);
  void opaque(Path &S);
  void transfer(Path &S, const MedInstruction &I);
  void branch(Path &S, const MedInstruction &I);
};

bool Slice::seen(Path &S, Profiles &Visited) {
  if (G.Pred[S.PC].size() < 2 && !G.entry(S.PC))
    return false;
  // The loop at the call site may count an arbitrary number of items.
  // Meet its frame fields at each join, without coalescing two calls to
  // a helper that happen to use the same argument register.
  if (A.Mode == Focus::Field && S.Helpers.empty()) {
    auto [It, New] = Joins.try_emplace(std::pair{S.Origin, S.PC}, S.M);
    auto &Old = It->second;
    if (New) {
      Bytes += sizeof(MachineState) + Old.Scratch.retainedByteEstimate();
      if (Bytes > kCallXContextRetainedByteBudget)
        Incomplete = true;
      return false;
    }
    auto Joined = Old;
    for (unsigned R = 0; R < kRegisterCount; ++R)
      if (Joined[R] != S.M[R])
        Joined.Registers[R] = {};
    Joined.Scratch.meet(S.M.Scratch);
    if (Joined.Registers == Old.Registers && Joined.Scratch == Old.Scratch)
      return true;
    S.M = Old = std::move(Joined);
    return false;
  }
  llvm::FoldingSetNodeID ID;
  const auto Add = [&](const auto &R) {
    for (const auto &V : R) {
      ID.AddInteger(unsigned(V.ValueKind));
      ID.AddInteger(V.Value);
      ID.AddInteger(uint64_t(V.Offset));
    }
  };
  ID.AddInteger(S.PC);
  ID.AddInteger(S.Objects);
  ID.AddInteger(unsigned(S.NotSentinel));
  ID.AddInteger(S.ScopeIndex);
  ID.AddInteger(S.Helpers.size());
  for (const auto &F : S.Helpers) {
    ID.AddInteger(F.Call);
    Add(F.Saved);
  }
  Add(S.M.Registers);
  S.M.Scratch.Values.profile(ID);
  const auto Ref = ID.Intern(Visited.Storage);
  Bytes += Ref.getSize() * sizeof(unsigned) + sizeof(Ref);
  if (Bytes > kCallXContextRetainedByteBudget)
    Incomplete = true;
  return !Visited.Keys.insert(Ref).second;
}

bool Slice::expand(const MedInstruction &I, const Path &S) {
  if (!G.guest(I) ||
      S.Helpers.size() + S.ScopeIndex >= kCallXQualificationSliceDepth ||
      A.Mode == Focus::Local ||
      llvm::any_of(S.Helpers,
                   [&](const SavedFrame &F) { return F.Call == I.Slot; }))
    return false;
  const size_t Entry = *I.CallTarget;
  auto [It, New] = Bodies.try_emplace(Entry);
  if (New)
    It->second = inspect(G, Entry);
  const auto &B = It->second;
  if (!B.Returns || (A.Mode != Focus::Tagged && A.Mode != Focus::Field &&
                     (B.HasCallX || B.Cyclic)))
    return false;
  switch (A.Mode) {
  case Focus::Capacity:
    return false;
  case Focus::Collection:
    if (B.Size > kCallXQualificationPrefix)
      return false;
    if (S.Helpers.empty())
      return memoryAddress(S.M[1]) ==
             memoryAddress(S.M[kFramePointerRegister], *A.Pointer);
    return S.Helpers.size() == 1 && B.HeapCursor &&
           S.M[1].ValueKind == Kind::StackAddress &&
           S.M[2] == Value{Kind::Constant, 8} &&
           S.M[3].ValueKind == Kind::Constant && S.M[3].Value &&
           S.M[3].Value % 16 == 0;
  case Focus::Resize:
    return Filter && S.Helpers.empty() && B.Size <= kCallXQualificationPrefix;
  case Focus::Reader:
    return B.HasNiche || B.HeapCursor || B.HasHalfword ||
           B.Size <= kCallXQualificationPrefix || S.Helpers.empty() ||
           (S.M[1].ValueKind == Kind::StackAddress &&
            S.M[2].ValueKind == Kind::StackAddress);
  case Focus::Tagged:
    // Enter output-producing helpers in the caller, not an unrelated
    // invocation after the payload has already been passed on.
    return S.ScopeIndex + 1 < A.Scopes.size() &&
           (S.Helpers.empty() || B.Size <= kCallXQualificationPrefix) &&
           llvm::any_of(
               llvm::ArrayRef(S.M.Registers)
                   .slice(kFirstArgumentRegister,
                          kFirstCalleeSavedRegister - kFirstArgumentRegister),
               [](Value V) { return V.ValueKind == Kind::StackAddress; });
  case Focus::Field:
    return B.Size <= kCallXQualificationCone / 4 &&
           llvm::any_of(
               llvm::ArrayRef(S.M.Registers)
                   .slice(kFirstArgumentRegister,
                          kFirstCalleeSavedRegister - kFirstArgumentRegister),
               [](Value V) { return V.ValueKind == Kind::StackAddress; });
  case Focus::Parts:
    return B.Size <= kCallXQualificationPrefix && B.HasHalfword;
  case Focus::Vector:
    return B.Size <= kCallXQualificationPrefix && !B.HeapCursor;
  case Focus::Box:
    return B.HasNiche || B.HeapCursor ||
           (B.Size <= kCallXQualificationPrefix && !B.HasHalfword) ||
           S.Helpers.empty();
  case Focus::Local:
    return false;
  }
  llvm_unreachable("unknown slice focus");
}

void Slice::opaque(Path &S) {
  const auto &I = *G.Index.find(S.PC);
  if (!G.Options.PrivateFrames || A.Mode == Focus::Box ||
      (A.Mode == Focus::Local &&
       (I.Op != Operation::CallX ||
        llvm::any_of(
            llvm::ArrayRef(S.M.Registers).take_front(kFirstCalleeSavedRegister),
            [](const Value &V) {
              return V.ValueKind == Kind::StackAddress;
            })))) {
    S.M.Scratch.clear();
    return;
  }
  if (A.Mode == Focus::Collection && I.Call != CallKind::None) {
    if (!S.Helpers.empty()) {
      // Outside the two checked builders allow only a literal return.
      auto *Leaf = G.guest(I) ? G.Index.find(*I.CallTarget) : nullptr;
      if (!Leaf || Leaf->Op != Operation::Exit)
        Incomplete = true;
    } else {
      const auto Base = memoryAddress(S.M[kFramePointerRegister], *A.Pointer);
      if (!Base) {
        Incomplete = true;
        return;
      }
      const auto Ref =
          S.M.Scratch.Values.readValues(*memoryAddress(*Base, 8)).singleton();
      for (unsigned R = 1; R < kFirstCalleeSavedRegister; ++R) {
        auto A = memoryAddress(S.M[R]);
        if (A &&
            ((A->ValueKind == Kind::StackAddress &&
              A->Value - Base->Value < 24) ||
             (A->ValueKind == Kind::SymbolicAddress &&
              Ref.ValueKind == Kind::SymbolicAddress && Ref.Value == A->Value)))
          Incomplete = true;
      }
    }
  }
  if (A.Mode == Focus::Resize && Filter) {
    S.M.Scratch.clear();
    return;
  }
  if ((A.Mode == Focus::Reader || A.Mode == Focus::Tagged ||
       A.Mode == Focus::Vector) &&
      I.Call != CallKind::None) {
    // A caller-owned output can be filled by an opaque helper. A
    // privacy premise for the rest of the frame cannot preserve it.
    const auto Out = memoryAddress(S.M[kFirstArgumentRegister]);
    const auto FP = memoryAddress(S.M[kFramePointerRegister]);
    if (Out && FP && Out->ValueKind == Kind::StackAddress &&
        Out->Value < FP->Value &&
        FP->Value - Out->Value <= G.P.Config.StackFrameSize)
      S.M.Scratch.Values.invalidate(*Out, FP->Value - Out->Value);
  }
  if (A.Mode == Focus::Field || A.Mode == Focus::Resize) {
    // Unknown writes do not own a reference to an unexposed private
    // field. If a call receives an address into that frame, forget the
    // entire suffix starting at that address, not just its first word.
    auto &V = S.M.Scratch.Values;
    auto Old = V;
    S.M.Scratch.clear();
    V.includeCells(Old, [&](Value Cell) {
      if (Cell.ValueKind != Kind::StackAddress)
        return false;
      if (I.Call != CallKind::None)
        for (unsigned R = kFirstArgumentRegister; R < kFirstCalleeSavedRegister;
             ++R)
          if (auto A = memoryAddress(S.M[R]);
              A && A->ValueKind == Kind::StackAddress &&
              A->Value < Cell.Value + 8)
            return false;
      const auto Word = Old.readValues(Cell).singleton();
      return Word.ValueKind == Kind::StackAddress ||
             Word == Value{Kind::Constant, 0};
    });
  }
  // A private frame or a borrowed formatting slice is an explicit
  // condition, not a property of an arbitrary pointer into the caller.
  // Concrete frame stores always take the ordinary alias-aware transfer.
  if (A.Mode == Focus::Parts && !G.Options.BorrowedFormatting)
    S.M.Scratch.clear();
  if (S.NotSentinel || !S.M.Scratch.Values.empty())
    Private.insert(S.PC);
}

static bool vecCapacity(const Graph &G, const MedInstruction &I,
                        const MachineState &M) {
  if (I.Op != Operation::Load ||
      I.Semantics.MemoryWidth != kDoubleWordBitWidth ||
      M[I.Src].ValueKind != Kind::StackAddress)
    return false;
  const auto *Next = G.Index.find(after(I));
  if (!Next || Next->Op != Operation::Store ||
      Next->Semantics.MemoryWidth != kDoubleWordBitWidth)
    return false;
  const auto Base = memoryAddress(M[I.Src], I.Offset);
  if (!Base)
    return false;
  // Destructive extraction leaves the empty byte vector (0, 1, 0).
  if (memoryAddress(M[Next->Dst], Next->Offset) == Base &&
      operand(*Next, M.Registers) == Value{Kind::Constant, 0}) {
    const auto Cell = [&](int D) {
      const auto K = memoryAddress(*Base, D);
      return K ? M.Scratch.Values.readValues(*K).singleton() : Value{};
    };
    return Cell(8) == Value{Kind::Constant, 1} &&
           Cell(16) == Value{Kind::Constant, 0};
  }
  // A complete (capacity, data, length) triple copied into a fresh box.
  if (Next->Form != OperandForm::StoreReg || Next->Src != I.Dst ||
      Next->Offset || M[Next->Dst].ValueKind != Kind::SymbolicAddress ||
      Next->Dst == I.Dst)
    return false;
  const auto Prefix = G.prefix(I.Slot, 4);
  if (Prefix.size() != 4)
    return false;
  for (size_t P = 0; P < 4; P += 2) {
    const auto &Load = *G.Index.find(Prefix[P]);
    const auto &Store = *G.Index.find(Prefix[P + 1]);
    if (Load.Op != Operation::Load || Load.Src != I.Src ||
        Load.Semantics.MemoryWidth != kDoubleWordBitWidth ||
        Load.Dst == I.Src || Load.Dst == Next->Dst ||
        Store.Op != Operation::Store || Store.Form != OperandForm::StoreReg ||
        Store.Semantics.MemoryWidth != kDoubleWordBitWidth ||
        Store.Src != Load.Dst || Store.Dst != Next->Dst ||
        Store.Offset != int(16 - P * 4) ||
        Load.Offset != I.Offset + Store.Offset)
      return false;
  }
  return true;
}

void Slice::transfer(Path &S, const MedInstruction &I) {
  auto &M = S.M;
  auto &R = M.Registers;
  if (I.Op == Operation::Store) {
    const auto Address = memoryAddress(R[I.Dst], I.Offset);
    if (S.NotSentinel && Address && Address->ValueKind == Kind::StackAddress) {
      const auto Key = memoryAddress(M[kFramePointerRegister], *A.Pointer);
      if (!Key || (Address->Value < Key->Value + 8 &&
                   Key->Value <
                       Address->Value + I.Semantics.MemoryWidth / kBitsPerByte))
        S.NotSentinel = false;
    }
    if ((A.Mode == Focus::Box || A.Mode == Focus::Reader ||
         A.Mode == Focus::Collection) &&
        G.Options.FreshAllocations &&
        Address == Value{Kind::Constant, kHeapStart} &&
        I.Form == OperandForm::StoreReg &&
        I.Semantics.MemoryWidth == kDoubleWordBitWidth) {
      const auto *Next = G.Index.find(after(I));
      const Value Base = R[I.Src];
      const bool Outside = Base.ValueKind == Kind::Constant &&
                           (Base.Value < kHeapStart + sizeof(uint64_t) ||
                            Base.Value >= kHeapStart + kMemoryRegionSize);
      if (!Outside &&
          (I.Src == kReturnRegister ||
           (A.Mode == Focus::Collection &&
            (aggregateCommit(G, I, M) ||
             (Next && Next->Op == Operation::Store && Next->Dst == I.Src &&
              Next->Offset >= 0))) ||
           (Next && Next->Op == Operation::Mov &&
            Next->Form == OperandForm::DstSrc && Next->Dst == kReturnRegister &&
            Next->Src == I.Src && Next->Width == kDoubleWordBitWidth))) {
        if (S.Objects == Heap->size()) {
          Incomplete = true;
          return;
        }
        // Capture only the successfully committed address. The failure
        // return stays a separate path and has no allocation identity.
        Allocations.insert(S.PC);
        R[I.Src] = {Kind::SymbolicAddress, S.Objects++};
        M.Scratch.Values.invalidate(kHeapStart, sizeof(uint64_t));
        return;
      }
    }
    if (!Address || (Address->ValueKind != Kind::StackAddress &&
                     Address->ValueKind != Kind::SymbolicAddress)) {
      opaque(S);
      return;
    }
  }
  const bool Capacity = (A.Mode == Focus::Box || A.Mode == Focus::Reader) &&
                        G.Options.ValidByteVectors && vecCapacity(G, I, M);
  const auto Before = R[I.Dst];
  const auto Separate = [&](const StoredRegisterMemory &, const Value &Old,
                            unsigned) {
    return A.Mode == Focus::Collection &&
           Old.ValueKind == Kind::SymbolicAddress && Old.Value < S.Objects &&
           Old.Offset >= 0 && M[I.Dst].ValueKind == Kind::SymbolicAddress &&
           M[I.Dst].Value < S.Objects && M[I.Dst].Offset >= 0 &&
           M[I.Dst].Offset >= -int64_t(I.Offset) && M[I.Dst].Value != Old.Value;
  };
  applyTransfer(I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues,
                Separate);
  M.Scratch.Memory.clear();
  if (Capacity && R[I.Dst].ValueKind == Kind::Unknown) {
    Capacities.insert(S.PC);
    R[I.Dst] = unsignedRangeValue({0, Sign - 1});
  }
  if (I.Op == Operation::Xor && I.Form == OperandForm::DstSrc &&
      I.Width == kDoubleWordBitWidth && I.Src != I.Dst &&
      Before.ValueKind == Kind::UnsignedRange &&
      uint64_t(Before.Offset) < Sign && R[I.Src] == Value{Kind::Constant, Sign})
    R[I.Dst] = unsignedRangeValue({Sign, UINT64_MAX});
}

void Slice::branch(Path &S, const MedInstruction &I) {
  if (S.NotSentinel && I.Slot == CapacityTest) {
    ++Pruned;
    S.PC = after(I);
    return;
  }
  if (auto B = decide(I, S.M)) {
    if ((A.Mode == Focus::Field || A.Mode == Focus::Collection) &&
        I.Op == Operation::Eq && I.Form == OperandForm::BranchImm &&
        !I.Immediate && S.M[I.Dst] == Value{Kind::Constant, 0} && *B)
      NullGuards.insert(I.Slot);
    S.PC = *B ? *I.BranchTarget : after(I);
    ++Pruned;
    return;
  }
  S.PC = after(I);
  if (S.PC == *I.BranchTarget)
    return;
  auto &Taken = Work.emplace_back(S);
  Taken.PC = *I.BranchTarget;
  const auto Source = operand(I, S.M.Registers);
  if (A.Mode == Focus::Capacity && I.Width == kDoubleWordBitWidth &&
      I.Op == Operation::SGe && Source == Value{Kind::Constant, 0} &&
      S.M[I.Dst].ValueKind == Kind::Unknown) {
    Taken.M.Registers[I.Dst] = unsignedRangeValue({0, Sign - 1});
    return;
  }
  // A tiny range check precedes narrowing a variant index to a byte.
  // Keep each low value separate until the store. The other arm still
  // includes every unknown value; it is never discarded.
  if (A.Mode == Focus::Reader && I.Width == kDoubleWordBitWidth &&
      I.Op == Operation::UGe && Source.ValueKind == Kind::Constant &&
      Source.Value && Source.Value <= kCallXContextValueAlternatives &&
      (S.M[I.Dst].ValueKind == Kind::Unknown ||
       S.M[I.Dst].ValueKind == Kind::UnsignedRange)) {
    for (uint64_t V = 1; V < Source.Value; ++V)
      Work.emplace_back(S).M.Registers[I.Dst] = {Kind::Constant, V};
    S.M.Registers[I.Dst] = {Kind::Constant, 0};
    return;
  }
  if (I.Width == kDoubleWordBitWidth &&
      (I.Op == Operation::Eq || I.Op == Operation::Ne) &&
      S.M[I.Dst].ValueKind == Kind::Unknown &&
      Source.ValueKind == Kind::Constant) {
    auto &Equal = I.Op == Operation::Eq ? Taken : S;
    auto &Different = I.Op == Operation::Eq ? S : Taken;
    Equal.M.Registers[I.Dst] = Source;
    if (!Source.Value)
      Different.M.Registers[I.Dst] = unsignedRangeValue({1, UINT64_MAX});
  }
}

/// Check a helper's success path, rather than recognizing grow routines
/// by their addresses. It must return through an adjacent pair of stores.
/// First replay from the call's actual argument layout to verify the
/// destination of the first word. Then refute a sentinel at that store:
/// start with the same unknown inputs and test the value at a cut where
/// the stored register is already fixed. This lets ordinary SBF transfer
/// evaluate e.g. a lowered wide multiplication and both overflow checks.
bool Slice::resize(size_t Entry, Value Header, Slots &Evidence) {
  Slots Q{Entry};
  llvm::DenseSet<size_t> Body;
  std::optional<size_t> Exit;
  while (!Q.empty()) {
    auto PC = Q.pop_back_val();
    if (!Body.insert(PC).second)
      continue;
    const auto *I = G.Index.find(PC);
    if (!I || !G.charge() || Body.size() > kCallXQualificationPrefix)
      return false;
    if (I->Op == Operation::Exit) {
      if (Exit)
        return false;
      Exit = PC;
    }
    if (I->BranchTarget)
      Q.push_back(*I->BranchTarget);
    if (!G.stops(*I))
      Q.push_back(after(*I));
  }
  if (!Exit)
    return false;
  auto Pair = G.prefix(*Exit, 2);
  if (Pair.size() != 2)
    return false;
  const auto &Cap = *G.Index.find(Pair[0]);
  const auto &Data = *G.Index.find(Pair[1]);
  if (Cap.Op != Operation::Store || Cap.Offset ||
      Cap.Form != OperandForm::StoreReg ||
      Cap.Semantics.MemoryWidth != kDoubleWordBitWidth ||
      Cap.Src < kFirstCalleeSavedRegister || Cap.Src == kFramePointerRegister ||
      Data.Op != Operation::Store || Data.Dst != Cap.Dst || Data.Offset != 8 ||
      Data.Semantics.MemoryWidth != kDoubleWordBitWidth)
    return false;
  // Every arrival at Cap must cross Cut. Do not move the substitution
  // past a definition, an entry or a call that may clobber the value.
  std::set<size_t> Frontier{Cap.Slot};
  llvm::DenseSet<size_t> Tail;
  size_t Cut = Cap.Slot;
  while (!Frontier.empty()) {
    auto PC = *Frontier.rbegin();
    const auto &I = *G.Index.find(PC);
    if (!G.charge() || !Body.contains(PC) || G.entry(PC) ||
        (I.Semantics.WritesDestination && I.Dst == Cap.Src) ||
        Cap.Src < callClobberedRegisterCount(I.Call))
      break;
    if (Frontier.size() == 1)
      Cut = PC;
    Frontier.erase(PC);
    Tail.insert(PC);
    for (size_t P : G.Pred[PC])
      if (!Tail.contains(P))
        Frontier.insert(P);
  }
  if (Cut == Cap.Slot)
    return false;
  for (bool Test : {false, true}) {
    Slice Probe(G);
    Probe.A.Mode = Focus::Resize;
    Probe.A.Goal = Cap.Slot;
    Probe.A.Scopes.emplace_back().Live = Body;
    if (Test)
      Probe.Filter = std::pair{Cut, unsigned(Cap.Src)};
    else
      Probe.Required = Header;
    Path S{Entry, G.initial(), {}};
    pushAbstractFrame(S.M.Registers, G.P);
    S.M.Registers[1] = Header;
    S.M.Registers[4] = S.M.Registers[5] = {Kind::Constant, 1};
    Probe.Work.push_back(std::move(S));
    if (!Probe.run())
      return false;
    Private.insert(Probe.Private.begin(), Probe.Private.end());
    Inlined.insert(Probe.Inlined.begin(), Probe.Inlined.end());
  }
  Evidence.append({Entry, Cut, Cap.Slot, *Exit});
  return true;
}

// A path through a private aggregate may be a useful proposal even if
// the all-path query cannot exclude the dispatch. Certify the complete
// route independently; no register, pointer or scratch value from the
// bounded slice is passed to the route checker.
bool Slice::select(const Path &S) {
  const auto *I = G.Index.find(S.PC);
  if (!I || I->Op != Operation::CallX || !S.Helpers.empty())
    return false;
  const auto Target = G.target(S.M[I->CallRegister]);
  if (!Target || !llvm::binary_search(G.Closure.ReleasedSlots, *Target))
    return false;
  llvm::SmallVector<unsigned, 64> Route;
  Route.push_back(S.PC);
  for (auto N = S.History; N; N = Steps[N - 1].second) {
    if (Route.size() >= kCallXQualificationRouteSteps)
      return false;
    Route.push_back(Steps[N - 1].first);
  }
  std::reverse(Route.begin(), Route.end());
  // A slice join may have retained the first of two equivalent
  // abstract states, but only the other history is consistent. Try
  // bypassing a contradictory guard once. This cannot prune a path
  // or supply an exclusion; each attempt starts from scratch.
  bool Repaired = false;
  for (;;) {
    if (Route.size() > kCallXQualificationRouteSteps || !G.charge(Route.size()))
      return false;
    CallXProof P;
    auto M = G.initial();
    RouteFacts Facts(G, P);
    auto T = verifyRoute(G.P, Route, M, Facts);
    if (!T) {
      llvm::consumeError(T.takeError());
      if (Repaired || !Facts.Reconsider || !Facts.Conflict ||
          !detour(G, Route, *Facts.Reconsider, *Facts.Conflict + 1,
                  Facts.Conflict, /*Feedback=*/false))
        return false;
      Repaired = true;
      continue;
    }
    if (*T != Target)
      return false;
    P.Slot = S.PC;
    P.TargetSlot = *Target;
    P.Kind = CallXProofKind::SelectedRoute;
    llvm::append_range(P.Witness, Route);
    Selected = std::move(P);
    return true;
  }
}

bool Slice::run() {
  // Interned keys belong to one traversal. Discard the keys before their
  // backing slabs; do not recycle a reset slab across the LLVM ABI.
  Profiles Visited;
  while (!Work.empty() && !Incomplete) {
    Path S = std::move(Work.back());
    Work.pop_back();
    auto &M = S.M;
    auto &R = M.Registers;
    for (;;) {
      const auto &Where = A.Scopes[S.ScopeIndex];
      if (S.Helpers.empty() && !Where.Live.contains(S.PC))
        break;
      const auto *MI = G.Index.find(S.PC);
      if (S.PC == A.Goal) {
        if (A.Mode == Focus::Collection) {
          Reached = true;
          if (select(S))
            return true;
          break;
        }
        if (Required && S.Helpers.empty() && MI &&
            memoryAddress(M[MI->Dst], MI->Offset) == Required)
          break;
        return false;
      }
      if (Filter && S.PC == Filter->first && S.Helpers.empty()) {
        auto &V = R[Filter->second];
        if (V.ValueKind == Kind::Constant && V.Value != Sign)
          break;
        V = {Kind::Constant, Sign};
      }
      if (!MI || !G.charge() || ++Visits > kCallXQualificationSliceVisits ||
          Work.size() > kCallXQualificationCone) {
        Incomplete = true;
        return false;
      }
      const auto &I = *MI;
      if (A.Pointer && S.Helpers.empty() && !M.Scratch.Values.empty()) {
        // At the outer cut only the private data word is demanded. The
        // byte count can grow in a loop and has no bearing on its nullness.
        const auto Key = memoryAddress(R[kFramePointerRegister], *A.Pointer);
        auto Kept = M.Scratch.Values;
        M.Scratch.Values.clear();
        M.Scratch.Values.includeCells(Kept, [&](const Value &V) {
          if (A.Mode == Focus::Collection && Key) {
            if (V.ValueKind == Kind::StackAddress)
              return V.Value - Key->Value < 24;
            const auto Buffer =
                Kept.readValues(*memoryAddress(*Key, 8)).singleton();
            return V.ValueKind == Kind::SymbolicAddress &&
                   Buffer.ValueKind == Kind::SymbolicAddress &&
                   V.Value == Buffer.Value;
          }
          return Key && memoryAddress(V) == Key;
        });
      }
      // Vector payload induction variables need not converge to prove the
      // header invariant. At a join with a back edge, widen the loop-carried
      // scalars; the private pointer cell is still common to that iteration.
      if (A.Pointer && S.Helpers.empty() && A.Mode != Focus::Collection &&
          (A.Mode != Focus::Capacity || S.NotSentinel ||
           !M.Scratch.Values.empty()) &&
          G.Pred[S.PC].size() > 1 &&
          llvm::any_of(G.Pred[S.PC], [&](size_t P) { return P >= S.PC; })) {
        const auto [It, First] = LoopInputs.try_emplace(S.PC, R);
        if (!First)
          for (unsigned Reg = 0; Reg < kFramePointerRegister; ++Reg)
            if (R[Reg] != It->second[Reg] &&
                R[Reg].ValueKind != Kind::StackAddress)
              R[Reg] = {};
      }
      if (seen(S, Visited) || Incomplete)
        break;
      if (A.Mode == Focus::Collection) {
        Steps.emplace_back(S.PC, S.History);
        S.History = Steps.size();
      }
      if (I.Op == Operation::Exit) {
        if (S.Helpers.empty())
          break;
        auto Frame = S.Helpers.pop_back_val();
        S.PC = after(*G.Index.find(Frame.Call));
        const auto Base =
            memoryAddress(R[kFramePointerRegister],
                          -static_cast<int64_t>(G.P.Config.StackFrameSize));
        if (!Base)
          return false;
        M.Scratch.Values.invalidate(*Base, G.P.Config.StackFrameSize);
        std::copy(Frame.Saved.begin(), Frame.Saved.end(),
                  R.begin() + kFirstCalleeSavedRegister);
        std::fill(R.begin() + kFirstArgumentRegister,
                  R.begin() + kFirstCalleeSavedRegister, Value{});
        continue;
      }
      if (I.Call != CallKind::None) {
        if (S.Helpers.empty() && Where.Down.contains(S.PC)) {
          if (!G.guest(I))
            return false;
          Path Child = S;
          Child.PC = *I.CallTarget;
          ++Child.ScopeIndex;
          Child.Origin = S.PC;
          pushAbstractFrame(Child.M.Registers, G.P);
          Child.M.Registers[kReturnRegister] = {};
          Work.push_back(std::move(Child));
        }
        if (G.stops(I))
          break;
        if (S.Helpers.empty() && !Where.Live.contains(after(I)))
          break;
        if (A.Mode == Focus::Capacity) {
          const auto Key = memoryAddress(M[kFramePointerRegister], *A.Pointer);
          if (!Key)
            return false;
          for (unsigned Arg = kFirstArgumentRegister;
               Arg < kFirstCalleeSavedRegister; ++Arg) {
            const auto Addr = memoryAddress(M[Arg]);
            if (!Addr || Addr->ValueKind != Kind::StackAddress ||
                Addr->Value >= Key->Value + 8)
              continue;
            if (Arg != 1 || Addr != Key || !G.guest(I) ||
                M[4] != Value{Kind::Constant, 1} ||
                M[5] != Value{Kind::Constant, 1})
              return false;
            if (ResizeCalls.insert(*I.CallTarget).second &&
                !resize(*I.CallTarget, *Key, Summary))
              return false;
            Inlined.insert(S.PC);
            // Only this bit-pattern is impossible. Do not turn the
            // counterfactual into a numeric bound on the other values.
            M.Scratch.Values.invalidate(*Key, sizeof(uint64_t));
            S.NotSentinel = true;
          }
        }
        if ((A.Mode == Focus::Field || !Where.Down.contains(S.PC)) &&
            expand(I, S)) {
          Inlined.insert(S.PC);
          auto &Frame = S.Helpers.emplace_back();
          Frame.Call = S.PC;
          std::copy(R.begin() + kFirstCalleeSavedRegister, R.end(),
                    Frame.Saved.begin());
          pushAbstractFrame(R, G.P);
          R[kReturnRegister] = {};
          S.PC = *I.CallTarget;
          continue;
        }
        opaque(S);
        std::fill_n(R.begin(), callClobberedRegisterCount(I.Call), Value{});
        S.PC = after(I);
      } else if (I.Op == Operation::Jump) {
        S.PC = *I.BranchTarget;
      } else if (I.Semantics.Terminator == TerminatorKind::ConditionalJump) {
        branch(S, I);
      } else {
        transfer(S, I);
        S.PC = after(I);
      }
    }
  }
  return !Incomplete && (Pruned || Required);
}

/// A call can sit immediately after a join between different argument
/// setups. Only retain constants agreed on by every incoming edge. Externally
/// named blocks and the beginning of a callee have unknown inputs.
static RegisterState arguments(const Graph &G, size_t Call) {
  RegisterState Args{};
  auto Tail = G.prefix(Call, kCallXQualificationPrefix);
  const size_t Start = Tail.empty() ? Call : Tail.front();
  auto apply = [&](RegisterState &R, size_t PC) {
    applyRegisterTransfer(*G.Index.find(PC), R, G.P.ExecutableImage);
  };
  auto &Pred = G.Pred[Start];
  if (!G.entry(Start) && Pred.size() > 1 &&
      Pred.size() <= kCallXQualificationSliceCallers) {
    bool First = true;
    for (size_t PC : Pred) {
      RegisterState Incoming{};
      for (size_t S : G.prefix(PC, kCallXQualificationPrefix))
        apply(Incoming, S);
      apply(Incoming, PC);
      for (size_t R = 0; R < Args.size(); ++R)
        if (First)
          Args[R] = Incoming[R];
        else if (Args[R] != Incoming[R])
          Args[R] = {};
      First = false;
    }
  }
  for (size_t PC : Tail)
    apply(Args, PC);
  return Args;
}

bool Slice::check(CallXProof &Proof, Focus Mode, unsigned Depth,
                  std::optional<int16_t> Pointer) {
  A = {{}, Mode, Pointer, Proof.Slot};
  if (!A.build(G, Depth))
    return false;
  Work.clear();
  LoopInputs.clear();
  Joins.clear();
  NullGuards.clear();
  Inlined.clear();
  Private.clear();
  Allocations.clear();
  Capacities.clear();
  ResizeCalls.clear();
  Summary.clear();
  Steps.clear();
  Reached = false;
  Selected.reset();
  Visits = 0;
  Bytes = 0;
  Pruned = 0;
  Incomplete = false;
  Slots Incoming;
  for (size_t S : A.Scopes.front().Roots) {
    // At a closed guest entry immediate arguments describe every way
    // into this invocation. A branch into the prologue or even one
    // independently released address requires an unknown input instead.
    if (Mode == Focus::Local && !G.External[S] && G.Pred[S].empty() &&
        !G.callers(S).empty() &&
        G.callers(S).size() + Work.size() <= kCallXQualificationCone) {
      for (size_t C : G.callers(S)) {
        auto Args = arguments(G, C);
        Path Start{S, G.initial(), {}};
        for (unsigned R = kFirstArgumentRegister; R < kFirstCalleeSavedRegister;
             ++R)
          if (Args[R].ValueKind == Kind::Constant)
            Start.M.Registers[R] = Args[R];
        Incoming.push_back(C);
        Work.push_back(std::move(Start));
      }
      continue;
    }
    Path Start{S, G.initial(), {}};
    if ((Mode == Focus::Box || Mode == Focus::Reader ||
         Mode == Focus::Collection) &&
        G.Options.FreshAllocations) {
      if (!Heap)
        Heap = std::make_shared<SymbolicAddressSpace>(
            kCallXQualificationSliceDepth,
            UnsignedValueRange{kHeapStart + sizeof(uint64_t),
                               kHeapStart + kMemoryRegionSize - 1});
      Start.M.Scratch.Values.setSymbolicAddresses(Heap);
    }
    Work.push_back(std::move(Start));
  }
  bool Good = run();
  if (!Good) {
    if (Incomplete)
      ++G.Report.IncompleteSlices;
    return false;
  }
  switch (Mode) {
  case Focus::Resize:
    llvm_unreachable("resize is a nested capacity proof");
  case Focus::Collection:
    if (Selected) {
      Proof = std::move(*Selected);
      return true;
    }
    if (Reached || NullGuards.empty() || Allocations.empty() || Inlined.empty())
      return false;
    // Keep the zero test on the actual drop word, not the unrelated
    // zero-length and success checks inside the growth helper.
    {
      auto P = G.prefix(Proof.Slot, kCallXQualificationPrefix);
      auto Reg = G.Index.find(Proof.Slot)->CallRegister;
      std::optional<size_t> Guard, Drop;
      for (auto PC : llvm::reverse(P)) {
        const auto &I = *G.Index.find(PC);
        if (I.Call != CallKind::None)
          return false;
        if (NullGuards.contains(PC) && I.Dst == Reg)
          Guard = PC;
        if (!I.Semantics.WritesDestination || I.Dst != Reg)
          continue;
        if (!Guard || I.Op != Operation::Load || I.Offset ||
            I.Semantics.MemoryWidth != kDoubleWordBitWidth)
          return false;
        Drop = PC;
        break;
      }
      if (!Guard || !Drop)
        return false;
      NullGuards = {*Guard, *Drop};
    }
    Proof.Kind = CallXProofKind::NullDropGuard;
    llvm::append_range(Proof.InputCalls, Inlined);
    break;
  case Focus::Capacity:
    if (ResizeCalls.empty())
      return false;
    Proof.Kind = CallXProofKind::CapacityGuard;
    llvm::append_range(Proof.InputCalls, Inlined);
    break;
  case Focus::Tagged:
    if (Inlined.empty())
      return false;
    Proof.Kind = CallXProofKind::TaggedGuard;
    [[fallthrough]];
  case Focus::Field:
    if (Mode == Focus::Field &&
        (NullGuards.empty() || (Inlined.empty() && !Depth)))
      return false;
    if (Mode == Focus::Field)
      Proof.Kind = CallXProofKind::FieldGuard;
    llvm::append_range(Proof.InputCalls, Inlined);
    for (const auto &Sc : A.Scopes)
      llvm::append_range(Proof.InputCalls, Sc.Down);
    llvm::sort(Proof.InputCalls);
    Proof.InputCalls.erase(
        std::unique(Proof.InputCalls.begin(), Proof.InputCalls.end()),
        Proof.InputCalls.end());
    break;
  case Focus::Local:
    Proof.Kind = CallXProofKind::LocalGuard;
    break;
  case Focus::Parts:
    Proof.Kind = CallXProofKind::PartsGuard;
    break;
  case Focus::Vector:
    Proof.Kind = CallXProofKind::VectorGuard;
    break;
  case Focus::Reader:
    if (Capacities.empty() || Allocations.empty())
      return false;
    llvm::append_range(Proof.InputCalls, Inlined);
    for (const auto &Sc : A.Scopes)
      llvm::append_range(Proof.InputCalls, Sc.Down);
    llvm::sort(Proof.InputCalls);
    [[fallthrough]];
  case Focus::Box:
    Proof.Kind = CallXProofKind::BoxGuard;
    break;
  }
  Proof.PrivateEffects.assign(Private.begin(), Private.end());
  Proof.Allocations.assign(Allocations.begin(), Allocations.end());
  Proof.CapacityLoads.assign(Capacities.begin(), Capacities.end());
  llvm::append_range(Proof.InputCalls, Incoming);
  Proof.Witness.assign(A.Scopes.front().Roots.begin(),
                       A.Scopes.front().Roots.end());
  if (Mode == Focus::Field || Mode == Focus::Collection)
    llvm::append_range(Proof.Witness, NullGuards);
  llvm::append_range(Proof.Witness, Summary);
  return true;
}

// Search preference only. Require a pointer-sized member tested for
// null, and an actual pair of frame references passed to a direct guest.
// The proof still covers every path through the enclosing direct callers.
static bool framePair(const Graph &G, size_t PC) {
  auto M = G.initial();
  for (auto S : G.prefix(PC, kCallXQualificationPrefix))
    applyRegisterTransfer(*G.Index.find(S), M.Registers, G.P.ExecutableImage);
  return M[1].ValueKind == Kind::StackAddress &&
         M[2].ValueKind == Kind::StackAddress;
}

static void fieldGuard(Graph &G, Slice &Engine, CallXProof &Proof) {
  llvm::DenseSet<size_t> Live;
  Slots Entries;
  if (!G.cone(Proof.Slot, Live, Entries, kCallXQualificationCone / 4) ||
      Entries.size() != 1)
    return;
  bool Zero = false;
  Slots Calls;
  for (auto S : Live) {
    auto &I = *G.Index.find(S);
    if (G.guest(I))
      Calls.push_back(S);
    if (I.Op != Operation::Eq || I.Form != OperandForm::BranchImm ||
        I.Immediate || G.Pred[S].size() != 1)
      continue;
    const auto &Load = *G.Index.find(G.Pred[S].front());
    Zero |= Load.Op == Operation::Load && Load.Dst == I.Dst && Load.Offset &&
            Load.Semantics.MemoryWidth == kDoubleWordBitWidth &&
            (!Live.contains(*I.BranchTarget) || *I.BranchTarget > Proof.Slot);
  }
  if (!Zero)
    return;
  auto Pair = [&](size_t S) { return framePair(G, S); };
  llvm::sort(Calls);
  if (llvm::any_of(Calls, Pair) && Engine.check(Proof, Focus::Field, 0))
    return;
  auto Incoming = G.callers(Entries.front());
  if (!G.External[Entries.front()] && Incoming.size() > 1 &&
      Incoming.size() <= kCallXQualificationSliceCallers &&
      llvm::any_of(Incoming, Pair))
    Engine.check(Proof, Focus::Field, 1);
}

void proveGuard(Graph &G, Slice &Engine, CallXProof &Proof) {
  const auto *Call = G.Index.find(Proof.Slot);
  if (!Call)
    return;
  const auto Prefix = G.prefix(Proof.Slot, kCallXQualificationPrefix);
  const bool Pair = llvm::any_of(Prefix, [&](size_t PC) {
    const auto &I = *G.Index.find(PC);
    return I.Op == Operation::Load && I.Offset == 7 &&
           I.Semantics.MemoryWidth == kDoubleWordBitWidth;
  });
  llvm::DenseSet<size_t> Near;
  Slots Work{Proof.Slot};
  size_t Next = 0;
  bool WideTag = false, ByteTag = false, Niche = false, Repeated = false;
  std::optional<int16_t> Pointer;
  // Classify the guard from uses, not from the location of a function.
  while (Next < Work.size() && Near.size() < kCallXQualificationPrefix) {
    size_t PC = Work[Next++];
    if (!Near.insert(PC).second)
      continue;
    if (!G.charge())
      return;
    const auto &I = *G.Index.find(PC);
    if (I.Op == Operation::Load) {
      WideTag |= I.Semantics.MemoryWidth == kHalfWordBitWidth;
      ByteTag |= I.Semantics.MemoryWidth == kBitsPerByte;
    }
    if (!Pointer && I.Op == Operation::Ne && I.Form == OperandForm::BranchImm &&
        !I.Immediate && G.Pred[PC].size() == 1) {
      auto Before = G.prefix(PC, 3);
      for (size_t P : llvm::reverse(Before)) {
        const auto &L = *G.Index.find(P);
        if (L.Dst != I.Dst || !L.Semantics.WritesDestination)
          continue;
        if (L.Op == Operation::Load && L.Src == kFramePointerRegister &&
            L.Semantics.MemoryWidth == kDoubleWordBitWidth)
          Pointer = L.Offset;
        break;
      }
    }
    Niche |= I.Op == Operation::LoadImm && I.Immediate == Sign;
    Repeated |= I.Op == Operation::CallX && PC != Proof.Slot &&
                I.CallRegister == Call->CallRegister;
    llvm::append_range(Work, G.Pred[PC]);
  }
  if (Pair && Pointer && Engine.check(Proof, Focus::Vector, 0, Pointer))
    return;
  if (Pair && Niche && Engine.check(Proof, Focus::Box, 0))
    return;
  if (Pair && ByteTag && Engine.check(Proof, Focus::Box, 1))
    return;
  if (!Pair && WideTag && Engine.check(Proof, Focus::Parts, 2))
    return;
  if (Repeated || (Pair && Near.size() < kCallXQualificationPrefix))
    Engine.check(Proof, Focus::Local, 0);
  if (Proof.Kind == CallXProofKind::Unresolved && G.Options.PrivateFrames)
    fieldGuard(G, Engine, Proof);
}

} // namespace

void proveGuardedSlices(Graph &G) {
  if (!frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  Slice Engine(G);
  for (auto &Proof : G.Report.Sites)
    if (Proof.Kind == CallXProofKind::Unresolved)
      proveGuard(G, Engine, Proof);
}

void proveTaggedGuards(Graph &G) {
  if (!G.Options.PrivateFrames || !G.Options.BorrowedFormatting ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  Slice Engine(G);
  for (auto &P : G.Report.Sites) {
    if (P.Kind != CallXProofKind::Unresolved)
      continue;
    auto Prefix = G.prefix(P.Slot, kCallXQualificationPrefix);
    if (!llvm::any_of(Prefix, [&](size_t S) {
          const auto &I = *G.Index.find(S);
          return I.Op == Operation::Load && I.Offset == 7 &&
                 I.Semantics.MemoryWidth == kDoubleWordBitWidth;
        }))
      continue;
    if (!Engine.check(P, Focus::Tagged, 1) &&
        !Engine.check(P, Focus::Tagged, 2) && G.Options.ValidByteVectors &&
        G.Options.FreshAllocations)
      Engine.check(P, Focus::Reader, 1);
  }
}

// A capacity/Err switch guarding a non-returning borrowed error
// argument can indirectly release more methods. Exclude the entire arm
// only after checking every predecessor, then close the release set again.
void proveCapacityGuards(Graph &G) {
  if (!G.Options.PrivateFrames || !G.Options.ValidByteVectors ||
      versionHasFeature(G.P.Low.TheVersion,
                        VersionFeature::ManualStackFrames) ||
      !G.Options.BorrowedFormatting ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config) ||
      !llvm::any_of(G.Report.Sites, [](const auto &P) {
        return P.Kind == CallXProofKind::Unresolved;
      }))
    return;
  for (const auto &I : G.P.Med.Instructions) {
    if (I.Op != Operation::Eq || !I.BranchTarget ||
        I.Form != OperandForm::BranchReg || I.Width != kDoubleWordBitWidth ||
        !G.Reachable[I.Slot] || *I.BranchTarget <= after(I))
      continue;
    auto Pre = G.prefix(I.Slot, 2);
    if (Pre.size() != 2)
      continue;
    const auto &Read = *G.Index.find(Pre.front());
    const auto &Mask = *G.Index.find(Pre.back());
    if (Read.Op != Operation::Load || Read.Src != kFramePointerRegister ||
        Read.Dst != I.Dst ||
        Read.Semantics.MemoryWidth != kDoubleWordBitWidth ||
        Mask.Op != Operation::LoadImm || Mask.Immediate != Sign ||
        I.Src == I.Dst || Mask.Dst != I.Src)
      continue;
    const auto *Use = G.Index.find(*I.BranchTarget);
    std::optional<size_t> Origin;
    for (size_t N = 0; Use && N < kCallXQualificationPrefix; ++N) {
      if (!G.charge())
        return;
      if (Use->Call != CallKind::None || Use->Op == Operation::Exit ||
          Use->BranchTarget)
        break;
      if (G.Sources.Releases.contains(Use->Slot))
        Origin = Use->Slot;
      Use = G.Index.find(after(*Use));
    }
    if (!Origin || !Use || !G.guest(*Use) || !G.stops(*Use))
      continue;
    Slice Check(G, I.Slot);
    CallXProof Hole;
    Hole.Slot = *I.BranchTarget;
    if (!Check.check(Hole, Focus::Capacity, 0, Read.Offset))
      continue;
    Hole.CapacityLoads.push_back(Read.Slot);
    Hole.Witness.push_back(I.Slot);
    Hole.Witness.push_back(Hole.Slot);
    Hole.Witness.push_back(*Origin);
    G.reclose(Hole);
  }
}

// A small empty vector of two-word records can be grown in a helper,
// populated inline, and consumed via both calls and nullable drops. Its
// initial words are a search hint, not a conclusion about the contents.
void proveCollections(Graph &G) {
  if (!G.Options.PrivateFrames || !G.Options.FreshAllocations ||
      !frameTranslationLimit(G.P.Low.TheVersion, G.P.Config))
    return;
  Slice Engine(G);
  for (auto &P : G.Report.Sites) {
    if (P.Kind != CallXProofKind::Unresolved)
      continue;
    const auto *Use = G.Index.find(P.Slot);
    auto Prefix = G.prefix(P.Slot, kCallXQualificationPrefix);
    if (!llvm::any_of(Prefix, [&](size_t S) {
          const auto *I = G.Index.find(S);
          return I->Op == Operation::Load && I->Dst == Use->CallRegister &&
                 I->Semantics.MemoryWidth == kDoubleWordBitWidth &&
                 !(I->Offset % 8) && (!I->Offset || I->Offset >= 24);
        }))
      continue;
    llvm::DenseSet<size_t> Live;
    Slots Entries;
    if (!G.cone(P.Slot, Live, Entries, kCallXQualificationCone) ||
        Entries.size() != 1)
      continue;
    auto M = G.initial();
    const auto *I = G.Index.find(Entries.front());
    for (size_t N = 0; I && N < kCallXQualificationPrefix; ++N) {
      if (!G.charge() || I->BranchTarget || I->Op == Operation::Exit ||
          I->Call != CallKind::None)
        break;
      applyTransfer(*I, M, G.P.ExecutableImage,
                    ScratchLoadPolicy::ProvenValues);
      if (I->Op == Operation::Store && I->Dst == kFramePointerRegister &&
          I->Semantics.MemoryWidth == kDoubleWordBitWidth) {
        auto cell = [&](int Offset) {
          auto A = memoryAddress(M[kFramePointerRegister], I->Offset + Offset);
          return A ? M.Scratch.Values.readValues(*A).singleton() : Value{};
        };
        if (cell(0) == Value{Kind::Constant, 0} &&
            cell(8) == Value{Kind::Constant, 8} &&
            cell(16) == Value{Kind::Constant, 0} &&
            Engine.check(P, Focus::Collection, 0, I->Offset))
          break;
      }
      I = G.Index.find(after(*I));
    }
  }
}

} // namespace neverd::sbf::callx
