//===- SBFCallXQualification.cpp - Conditional dispatch proofs ------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Build the shared MedIR graph and classify each raw CALLX once.
/// Keep conditional targets, exclusions and unfinished proofs separate.
///
//===----------------------------------------------------------------------===//

#include "neverd/sbf/analysis/SBFCallXQualification.h"

#include "SBFCallXQualificationDetail.h"

#include "neverd/sbf/analysis/SBFCallXEntryClosure.h"
#include "neverd/sbf/runtime/SBFSyscalls.h"

#include "llvm/ADT/STLExtras.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <utility>

namespace neverd::sbf {
namespace callx {

std::optional<bool> decide(const MedInstruction &I, const MachineState &M) {
  if (auto Reflexive = I.reflexiveComparisonResult())
    return Reflexive;
  const auto X = M[I.Dst], Y = operand(I, M.Registers);
  if (X.ValueKind == Kind::Constant && Y.ValueKind == Kind::Constant)
    return evaluateBranchCondition(I.Op, I.Width, X.Value, Y.Value);
  if (I.Width != kDoubleWordBitWidth)
    return std::nullopt;
  if (X.ValueKind == Kind::StackAddress && Y.ValueKind == Kind::StackAddress &&
      (I.Op == Operation::Eq || I.Op == Operation::Ne))
    return (I.Op == Operation::Eq) == (memoryAddress(X) == memoryAddress(Y));
  if (X.ValueKind == Kind::SymbolicAddress &&
      Y.ValueKind == Kind::SymbolicAddress && X.Value == Y.Value &&
      (I.Op == Operation::Eq || I.Op == Operation::Ne))
    return (I.Op == Operation::Eq) == (X.Offset == Y.Offset);
  const auto A = M.Scratch.Values.valueRange(X);
  const auto B = M.Scratch.Values.valueRange(Y);
  if (!A || !B)
    return std::nullopt;
  if (A->Lower > B->Upper || B->Lower > A->Upper) {
    if (I.Op == Operation::Eq || I.Op == Operation::Ne)
      return I.Op == Operation::Ne;
    if (I.Op == Operation::UGt || I.Op == Operation::UGe)
      return A->Lower > B->Upper;
    if (I.Op == Operation::ULt || I.Op == Operation::ULe)
      return B->Lower > A->Upper;
  }
  if (I.Op == Operation::UGt && A->Upper <= B->Lower)
    return false;
  if (I.Op == Operation::ULt && A->Lower >= B->Upper)
    return false;
  return std::nullopt;
}

bool Graph::charge(size_t N) const {
  if (N > kCallXQualificationVisitBudget - Report.InstructionVisits) {
    Report.VisitBudgetExhausted = true;
    return false;
  }
  Report.InstructionVisits += N;
  return true;
}

bool Graph::guest(const MedInstruction &I) const {
  return I.Op != Operation::CallX && I.Call == CallKind::Internal &&
         I.CallTarget && Index.find(*I.CallTarget) &&
         !(I.Dispatch == CallDispatchPolicy::LegacyRuntimeThenFunction &&
           P.isSyscallRegistered(static_cast<uint32_t>(I.Immediate)));
}

bool Graph::stops(const MedInstruction &I) const {
  return I.Op == Operation::Exit || I.Op == Operation::Jump ||
         (I.Call == CallKind::Syscall && I.Syscall &&
          I.Syscall->ReturnKind == SyscallReturnKind::Never) ||
         (I.Call == CallKind::Internal && I.Op != Operation::CallX &&
          I.CallTarget && Sources.NoReturn.contains(*I.CallTarget));
}

std::optional<size_t> Graph::target(Value Address) const {
  if (Address.ValueKind != Kind::Constant)
    return std::nullopt;
  const auto S = rawCallXTargetSlot(Address.Value, P.Low.TextAddress,
                                    P.Low.Instructions.size());
  if (!S || !Index.find(*S) || !Reachable[*S])
    return std::nullopt;
  return S;
}

void Graph::indexExclusions() {
  for (const auto &P : Report.Sites)
    if (P.Kind != CallXProofKind::Unresolved && !P.TargetSlot)
      Excluded.set(P.Slot);
}

void Graph::indexReturns() {
  ExitNext.assign(Pred.size(), Pred.size());
  Slots Q;
  for (const auto &I : P.Med.Instructions)
    if (I.Op == Operation::Exit && Reachable[I.Slot]) {
      ExitNext[I.Slot] = I.Slot;
      Q.push_back(I.Slot);
    }
  for (size_t J = 0; J < Q.size(); ++J) {
    const auto S = Q[J];
    for (auto PC : Pred[S])
      if (!Excluded[PC] && !canReturn(PC)) {
        ExitNext[PC] = S;
        Q.push_back(PC);
      }
  }
}

bool Graph::permitsCall(const MedInstruction &I, const MachineState &M,
                        bool Returns) const {
  if (Returns && stops(I))
    return false;
  if (I.Op != Operation::CallX)
    return true;
  if (Excluded[I.Slot])
    return false;
  const auto &Callee = M[I.CallRegister];
  if (Callee.ValueKind == Kind::StackAddress ||
      Callee.ValueKind == Kind::SymbolicAddress)
    return false;
  if (Callee.ValueKind != Kind::Constant)
    return true;
  auto S = target(Callee);
  return S && llvm::binary_search(Closure.ReleasedSlots, *S) &&
         (!Returns || canReturn(*S));
}

MachineState Graph::initial() const {
  MachineState M;
  M.Registers[kFramePointerRegister] =
      programEntryRegisterFacts(P)[kFramePointerRegister];
  M.Scratch.Values.setFrameTranslationLimit(
      frameTranslationLimit(P.Low.TheVersion, P.Config));
  return M;
}

Slots Graph::prefix(size_t Slot, size_t Limit) const {
  Slots Path;
  llvm::SmallDenseSet<size_t, 16> Seen;
  Seen.insert(Slot);
  while (Path.size() < Limit && !entry(Slot) && Pred[Slot].size() == 1) {
    Slot = Pred[Slot].front();
    if (!Seen.insert(Slot).second || !charge())
      break;
    Path.push_back(Slot);
  }
  std::reverse(Path.begin(), Path.end());
  return Path;
}

bool Graph::cone(size_t Slot, llvm::DenseSet<size_t> &Live, Slots &Entries,
                 size_t Limit) const {
  Slots Work{Slot};
  while (!Work.empty()) {
    const size_t S = Work.pop_back_val();
    if (!Live.insert(S).second)
      continue;
    if (Live.size() > Limit || !charge())
      return false;
    if (entry(S))
      Entries.push_back(S);
    llvm::append_range(Work, Pred[S]);
  }
  return !Entries.empty();
}

/// The adapter borrows a (data, table) pair. It passes the data to a
/// method loaded after the table header, not to the drop word at offset zero.
bool methodAdapter(const Graph &G, size_t PC, Adapter &A, bool Forwarded) {
  enum Part { Unknown, Pair, Data, Table, Method, Writer };
  std::array<Part, kRegisterCount> R{};
  R[kFirstArgumentRegister] = Pair;
  R[2] = Writer;
  bool Wrapped = false;
  while (const auto *I = G.Index.find(PC)) {
    if (!G.charge())
      return false;
    if (I->Op == Operation::CallX) {
      const auto *Ret = G.Index.find(after(*I));
      if (R[I->CallRegister] != Method || R[kFirstArgumentRegister] != Data ||
          (Forwarded && R[2] != Writer) || !Ret || Ret->Op != Operation::Exit)
        return false;
      A.Call = PC;
      return true;
    }
    // A borrowed formatting reference may use a tail wrapper to
    // unpack (object, table) and forward the writer in the third word.
    // The narrower exclusion proof must not depend on this case.
    if (Forwarded && !Wrapped && G.guest(*I) && R[1] == Data && R[2] == Table &&
        R[3] == Writer) {
      auto *End = G.Index.find(after(*I));
      if (!End || End->Op != Operation::Exit)
        return false;
      R[0] = R[kFramePointerRegister] = Unknown;
      Wrapped = true;
      PC = *I->CallTarget;
      continue;
    }
    if (I->Op == Operation::Load &&
        I->Semantics.MemoryWidth == kDoubleWordBitWidth) {
      Part Field = Unknown;
      if (R[I->Src] == Pair && I->Offset == 0)
        Field = Data;
      if (R[I->Src] == Pair && I->Offset == 8)
        Field = Table;
      if (R[I->Src] == Table && I->Offset == 24)
        Field = Method;
      R[I->Dst] = Field;
    } else if (I->Op == Operation::Mov && I->Form == OperandForm::DstSrc &&
               I->Width == kDoubleWordBitWidth) {
      R[I->Dst] = R[I->Src];
    } else {
      return false;
    }
    PC = after(*I);
  }
  return false;
}

/// A diverging formatter may first call a returning helper that packs
/// the argument slice. Follow its actual, determinate size checks and
/// stores, then require that exact descriptor at the non-returning call.
/// This is deliberately not a summary of arbitrary Rust builders.
static bool packagedBorrow(const Graph &G, const MedInstruction &Call,
                           MachineState M, const Value &Pair,
                           const Value &Record) {
  const auto Out = memoryAddress(M[1]);
  const auto Args = memoryAddress(M[4]);
  const auto Count = M[5];
  if (!Out || Out->ValueKind != Kind::StackAddress || !Args ||
      Args->ValueKind != Kind::StackAddress ||
      Count.ValueKind != Kind::Constant || !Count.Value ||
      Count.Value > kCallXQualificationPrefix || Record.Value < Args->Value ||
      (Record.Value - Args->Value) % 16 ||
      (Record.Value - Args->Value) / 16 >= Count.Value)
    return false;
  const auto overlaps = [&](uint64_t A, uint64_t Size) {
    return A < Out->Value + 40 && Out->Value < A + Size;
  };
  if (overlaps(Pair.Value, 16) || overlaps(Args->Value, 16 * Count.Value))
    return false;
  auto T = M;
  T.Registers[0] = {};
  pushAbstractFrame(T.Registers, G.P);
  auto PC = *Call.CallTarget;
  bool Pointer = false, Length = false;
  for (size_t N = 0; N < kCallXQualificationPrefix; ++N) {
    const auto *I = G.Index.find(PC);
    if (!I || !G.charge() || I->Call != CallKind::None)
      return false;
    if (I->Op == Operation::Exit) {
      if (!Pointer || !Length)
        return false;
      std::fill_n(M.Registers.begin(), callClobberedRegisterCount(Call.Call),
                  Value{});
      auto *Next = G.Index.find(after(Call));
      while (Next && Next->Op == Operation::Mov) {
        if (!G.charge())
          return false;
        applyRegisterTransfer(*Next, M.Registers, G.P.ExecutableImage);
        Next = G.Index.find(after(*Next));
      }
      return Next && G.guest(*Next) && G.stops(*Next) &&
             memoryAddress(M[1]) == Out;
    }
    PC = after(*I);
    if (I->BranchTarget) {
      auto Taken =
          I->Op == Operation::Jump ? std::optional<bool>(true) : decide(*I, T);
      if (!Taken)
        return false;
      if (*Taken)
        PC = *I->BranchTarget;
      continue;
    }
    if (I->Op == Operation::Store) {
      if (I->Form != OperandForm::StoreReg ||
          I->Semantics.MemoryWidth != kDoubleWordBitWidth ||
          memoryAddress(T[I->Dst]) != Out || I->Offset < 0 || I->Offset > 32 ||
          I->Offset % 8)
        return false;
      if (I->Offset == 16)
        Pointer = memoryAddress(T[I->Src]) == Args;
      if (I->Offset == 24)
        Length = T[I->Src] == Count;
    }
    applyRegisterTransfer(*I, T.Registers, G.P.ExecutableImage);
  }
  return false;
}

/// Require a direct hand-off, followed by construction of a stack fat
/// pointer and a reference to it paired with the method adapter. The extra
/// Rust premise is that the non-returning formatter only borrows these
/// arguments through their adapters. It is not inferred from divergence.
bool borrowedArgument(const Graph &G, size_t Materialization, Adapter &A,
                      bool Narrow) {
  const auto *Load = G.Index.find(Materialization);
  if (!Load || Load->Op != Operation::LoadImm ||
      Load->Dst <= kFirstArgumentRegister ||
      Load->Dst >= kFirstCalleeSavedRegister)
    return false;
  const unsigned Arg = Load->Dst;
  const auto *Call = G.Index.find(after(*Load));
  while (Call && Call->Op == Operation::LoadImm && Call->Dst != Arg &&
         G.charge())
    Call = G.Index.find(after(*Call));
  if (!Call || !G.guest(*Call) || (Narrow && !G.stops(*Call)))
    return false;
  auto M = G.initial();
  std::optional<int16_t> Object, Table;
  const auto *I = G.Index.find(*Call->CallTarget);
  // A prologue can save a location or other argument. For exclusions
  // never permit a second copy of the table to escape the adapter.
  while (I && I->Op == Operation::Mov && I->Dst >= kFirstCalleeSavedRegister &&
         I->Dst < kFramePointerRegister &&
         (!Narrow || I->Form != OperandForm::DstSrc || I->Src != Arg)) {
    if (!G.charge())
      return false;
    I = G.Index.find(after(*I));
  }
  // The two words must be stored from the original incoming arguments,
  // before any register is assigned in the adapter-building routine.
  while (I && I->Op == Operation::Store && I->Form == OperandForm::StoreReg &&
         I->Dst == kFramePointerRegister &&
         I->Semantics.MemoryWidth == kDoubleWordBitWidth) {
    if (!G.charge())
      return false;
    if ((Table && std::abs(I->Offset - *Table) < 8) ||
        (Object && std::abs(I->Offset - *Object) < 8))
      return false;
    if (I->Src == Arg) {
      if (Table)
        return false;
      Table = I->Offset;
    }
    if (I->Src + 1u == Arg)
      Object = I->Offset;
    I = G.Index.find(after(*I));
  }
  if (!Object || !Table || *Table != *Object + 8)
    return false;
  const auto Pair = memoryAddress(M[kFramePointerRegister], *Object);
  if (!Pair)
    return false;
  bool OriginalTable = true;
  for (; I && I->Call == CallKind::None; I = G.Index.find(after(*I))) {
    if (Narrow && OriginalTable &&
        (I->Op == Operation::Store || I->Form == OperandForm::DstSrc) &&
        I->Src == Arg)
      return false;
    if (I->Semantics.WritesDestination && I->Dst == Arg)
      OriginalTable = false;
    if (!G.charge() || I->BranchTarget || I->Op == Operation::Exit)
      return false;
    if (I->Op == Operation::Store) {
      if (I->Dst != kFramePointerRegister ||
          (I->Offset < *Table + 8 &&
           I->Offset + int(I->Semantics.MemoryWidth / kBitsPerByte) > *Object))
        return false;
    } else if (I->Op != Operation::Mov && I->Op != Operation::LoadImm &&
               I->Op != Operation::Add) {
      return false;
    }
    applyTransfer(*I, M, G.P.ExecutableImage, ScratchLoadPolicy::ProvenValues);
  }
  if (!I || !G.guest(*I))
    return false;
  bool Found = false, OtherUse = false;
  M.Scratch.Values.visitCells(
      [&](const Value &Address, const ProvenValueSet &V) {
        if (memoryAddress(V.singleton()) != Pair)
          return;
        const auto Fn = memoryAddress(Address, 8);
        if (Fn) {
          const auto Target =
              G.target(M.Scratch.Values.readValues(*Fn).singleton());
          Adapter Candidate{};
          if (Target && methodAdapter(G, *Target, Candidate, false) &&
              (!Narrow || G.stops(*I) ||
               packagedBorrow(G, *I, M, *Pair, Address))) {
            if (!Found) {
              Candidate.Entry = *Target;
              A = Candidate;
              Found = true;
            }
            return;
          }
        }
        // One good adapter suffices for a selected binding, never for
        // dropping the other methods from the release closure.
        OtherUse = true;
      });
  return Found && !(Narrow && OtherUse);
}

/// Recompute incoming roots, not the original relocated report. The same
/// address can also be a loose word, a method, a second table's drop, a
/// direct call, or a loader entry. Any unaccounted source keeps it live.
static void followBorrows(Graph &G, const CallXProof *Hole = nullptr) {
  llvm::DenseMap<uint64_t, const Origins::Table *> Tables;
  for (const auto &T : G.Sources.Tables)
    Tables.try_emplace(T.Base, &T);
  Slots Work;
  llvm::BitVector Roots(G.Reachable.size()), Seen(G.Reachable.size());
  const auto release = [&](size_t Target) {
    if (!Roots[Target]) {
      Roots.set(Target);
      Work.push_back(Target);
    }
  };
  release(G.P.Low.EntrySlot);
  for (size_t PC : G.Sources.AlwaysReleased)
    release(PC);
  while (!Work.empty()) {
    const size_t S = Work.pop_back_val();
    const auto *I = G.Index.find(S);
    if (!I || Seen[S] || !G.Reachable[S] || (Hole && S == Hole->Slot))
      continue;
    if (Hole && !G.charge())
      return;
    Seen.set(S);
    if (I->BranchTarget)
      Work.push_back(*I->BranchTarget);
    if (!G.stops(*I))
      Work.push_back(after(*I));
    if (I->CallTarget && G.Index.find(*I->CallTarget))
      Work.push_back(*I->CallTarget);
    auto It = G.Sources.Releases.find(S);
    if (It == G.Sources.Releases.end() ||
        llvm::binary_search(G.Closure.PanicOnlyMaterializations, S))
      continue;
    if (Hole) {
      if (auto Method = G.BorrowedMethods.find(S);
          Method != G.BorrowedMethods.end())
        release(Method->second);
      else
        for (auto Target : It->second)
          release(Target);
      continue;
    }
    Adapter A{};
    auto T = Tables.find(G.P.Low.Instructions[S].Immediate);
    if (T != Tables.end() && !T->second->Methods.empty() &&
        borrowedArgument(G, S, A, true)) {
      // This specific use is a call through byte offset 24. Overlapping
      // vtable candidates do not give the adapter additional reads.
      G.BorrowedMethods.try_emplace(S, T->second->Methods.front());
      release(T->second->Methods.front());
    } else {
      for (size_t Target : It->second)
        release(Target);
    }
  }
  if (Hole) {
    for (auto &P : G.Report.Sites)
      if (P.Kind == CallXProofKind::Unresolved && !Seen[P.Slot]) {
        auto Site = P.Slot;
        P = *Hole;
        P.Slot = Site;
      }
    return;
  }
  for (auto &Proof : G.Report.Sites)
    if (Proof.Kind == CallXProofKind::Unresolved && !Seen[Proof.Slot])
      Proof.Kind = CallXProofKind::BorrowedDispatch;
  G.External = std::move(Roots);
  G.Reachable = std::move(Seen);
}

void Graph::reclose(const CallXProof &Hole) { followBorrows(*this, &Hole); }

Graph::Graph(const SBFProgram &Program, const CallXRelocatedClosure &RC,
             const Origins &Origin, const CallXQualificationOptions &Opts,
             CallXQualification &Result)
    : P(Program), Closure(RC), Sources(Origin), Options(Opts), Report(Result),
      Index(P.Med, P.Low.Instructions.size()),
      Reachable(P.Low.Instructions.size()), External(Reachable.size()),
      Excluded(Reachable.size()), Pred(Reachable.size()) {
  for (auto [A, B] : RC.ReachableRanges)
    Reachable.set(A, B);
  if (Options.BorrowedFormatting)
    followBorrows(*this);
  else
    for (size_t S : RC.ReleasedSlots)
      External.set(S);
  for (const auto &[PC, Targets] : Sources.Releases)
    if (Reachable[PC])
      Materialized.insert(P.Low.Instructions[PC].Immediate);
  External.set(P.Low.EntrySlot);
  for (const auto &I : P.Med.Instructions) {
    if (!Reachable[I.Slot])
      continue;
    const auto Edge = [&](size_t S) {
      if (Index.find(S) && Reachable[S])
        Pred[S].push_back(I.Slot);
    };
    if (I.BranchTarget)
      Edge(*I.BranchTarget);
    if (!stops(I))
      Edge(after(I));
    if (I.CallTarget && Index.find(*I.CallTarget)) {
      if (guest(I))
        Calls[*I.CallTarget].push_back(I.Slot);
      else
        External.set(*I.CallTarget);
    }
  }
}

} // namespace callx

llvm::Expected<CallXQualification>
qualifyCallX(const SBFProgram &Program,
             const CallXQualificationOptions &Options) {
  if (Program.Med.Instructions.empty())
    return llvm::createStringError("CALLX qualification requires MedIR");
  callx::Origins Sources;
  auto Closure = callx::relocatedClosure(Program, &Sources);
  if (!Closure)
    return Closure.takeError();
  if (!Closure->Closed)
    return llvm::createStringError("open call in the relocated CALLX closure");
  CallXQualification Result;
  Result.Options = Options;
  for (const auto &I : Program.Low.Instructions)
    if (I.Info && I.Info->Op == Operation::CallX && !I.IsContinuation) {
      if (Result.Sites.size() == kCallXQualificationEvidenceElements)
        return llvm::createStringError(
            "SBF CALLX qualification site budget exhausted");
      const size_t Slot = I.Slot;
      CallXProof &Proof = Result.Sites.emplace_back();
      Proof.Slot = Slot;
      if (llvm::binary_search(Closure->UnreachableSlots, Slot))
        Proof.Kind = CallXProofKind::RelocatedClosure;
    }
  // A completed VM-entry fixed point needs no formatting or heap
  // premises. Never turn a partially explored entry into an exclusion.
  auto Entry = proveCallXEntryClosure(Program, false);
  if (!Entry)
    return Entry.takeError();
  if (Entry->OpenTransfers.empty())
    for (auto &P : Result.Sites)
      if (P.Kind == CallXProofKind::Unresolved &&
          llvm::binary_search(Entry->UnreachableSlots, P.Slot))
        P.Kind = CallXProofKind::EntryClosure;
  callx::Graph G(Program, *Closure, Sources, Options, Result);
  if (Options.ValidTableHeaders && Options.PrivateFrames)
    callx::proveReserveGuards(G);
  callx::proveResultGuards(G);
  callx::proveGuardedSlices(G);
  G.indexExclusions();
  G.indexReturns();
  callx::proveFormatterBindings(G);
  callx::discoverRoutes(G);
  if (Options.ProjectedMethods)
    callx::proveProjectedDispatch(G);
  callx::proveFormattingReceivers(G);
  callx::provePayloadBindings(G);
  callx::proveNullDropGuards(G);
  callx::proveScalarGuards(G);
  callx::proveTaggedGuards(G);
  callx::proveCapacityGuards(G);
  callx::proveCollections(G);

  // Later passes can rule out an intermediate call that was still
  // open during discovery. A contradictory route supplies neither a
  // target nor an exclusion. Other proof kinds list locations, not paths.
  G.indexExclusions();
  for (auto &P : Result.Sites)
    if (P.Kind == CallXProofKind::SelectedRoute &&
        llvm::any_of(P.Witness, [&](size_t S) { return G.Excluded[S]; })) {
      const size_t Slot = P.Slot;
      P = {};
      P.Slot = Slot;
    }

  // Never truncate a witness to meet an output limit. The budget is per
  // image, and includes the non-route proof kinds and shared closure.
  size_t Remaining = kCallXQualificationEvidenceElements - Result.Sites.size();
  for (const auto &P : Result.Sites) {
    const size_t Count = P.Witness.size() + P.InputCalls.size() +
                         P.PrivateEffects.size() + P.Allocations.size() +
                         P.CapacityLoads.size();
    if (Count > Remaining)
      return llvm::createStringError(
          "SBF CALLX qualification evidence budget exhausted");
    Remaining -= Count;
  }
  if (G.BorrowedMethods.size() > Remaining / 2)
    return llvm::createStringError(
        "SBF CALLX qualification evidence budget exhausted");
  for (auto [Origin, Method] : G.BorrowedMethods)
    Result.BorrowedMethods.emplace_back(Origin, Method);
  llvm::sort(Result.BorrowedMethods);
  return Result;
}

static llvm::StringRef proofName(CallXProofKind Kind) {
  switch (Kind) {
  case CallXProofKind::Unresolved:
    return "unresolved";
  case CallXProofKind::RelocatedClosure:
    return "relocated_closure";
  case CallXProofKind::ProjectedDispatch:
    return "projected_dispatch";
  case CallXProofKind::EntryClosure:
    return "entry_closure";
  case CallXProofKind::BorrowedDispatch:
    return "borrowed_dispatch";
  case CallXProofKind::ReserveGuard:
    return "reserve_guard";
  case CallXProofKind::NullDropGuard:
    return "null_drop_guard";
  case CallXProofKind::TaggedGuard:
    return "tagged_guard";
  case CallXProofKind::ScalarGuard:
    return "scalar_guard";
  case CallXProofKind::ResultGuard:
    return "result_guard";
  case CallXProofKind::FieldGuard:
    return "field_guard";
  case CallXProofKind::LocalGuard:
    return "local_guard";
  case CallXProofKind::CapacityGuard:
    return "capacity_guard";
  case CallXProofKind::VectorGuard:
    return "vector_guard";
  case CallXProofKind::BoxGuard:
    return "box_guard";
  case CallXProofKind::PartsGuard:
    return "parts_guard";
  case CallXProofKind::FormatterBinding:
    return "formatter_binding";
  case CallXProofKind::FormattingReceiver:
    return "formatting_receiver";
  case CallXProofKind::PayloadBinding:
    return "payload_binding";
  case CallXProofKind::SelectedRoute:
    return "selected_route";
  }
  llvm_unreachable("invalid CALLX proof");
}

llvm::json::Object callXQualificationJSON(const CallXQualification &Report) {
  llvm::json::Array Sites;
  int64_t Targets = 0, Excluded = 0, Unresolved = 0;
  for (const auto &Proof : Report.Sites) {
    llvm::json::Object Row{{"slot", static_cast<int64_t>(Proof.Slot)},
                           {"proof", proofName(Proof.Kind)}};
    if (Proof.Kind == CallXProofKind::Unresolved)
      ++Unresolved;
    else if (Proof.TargetSlot) {
      Row["target_slot"] = static_cast<int64_t>(*Proof.TargetSlot);
      ++Targets;
    } else
      ++Excluded;
    const auto AddSlots = [&](llvm::StringRef Key, const auto &List) {
      if (List.empty())
        return;
      llvm::json::Array Values;
      for (size_t S : List)
        Values.push_back(static_cast<int64_t>(S));
      Row[Key] = std::move(Values);
    };
    AddSlots("witness", Proof.Witness);
    AddSlots("input_calls", Proof.InputCalls);
    AddSlots("private_effects", Proof.PrivateEffects);
    AddSlots("allocations", Proof.Allocations);
    AddSlots("capacity_loads", Proof.CapacityLoads);
    Sites.push_back(std::move(Row));
  }
  llvm::json::Array Premises{
      "callx_targets_are_verbatim_image_code_addresses",
      "vtable_entries_are_reached_through_addresses_inside_it"};
  const auto &O = Report.Options;
  if (O.BorrowedFormatting)
    Premises.push_back("borrowed_formatting");
  if (O.ProjectedMethods)
    Premises.push_back("projected_methods");
  if (O.FormattingReceivers)
    Premises.push_back("formatting_receivers");
  if (O.ValidTableHeaders)
    Premises.push_back("valid_table_headers");
  if (O.PrivateFrames)
    Premises.push_back("private_frames");
  if (O.FreshAllocations)
    Premises.push_back("fresh_allocations");
  if (O.BorrowedPayloads)
    Premises.push_back("borrowed_payloads");
  if (O.ValidByteVectors)
    Premises.push_back("valid_byte_vectors");
  llvm::json::Array Methods;
  for (auto [Origin, Target] : Report.BorrowedMethods)
    Methods.push_back(
        llvm::json::Object{{"materialization", static_cast<int64_t>(Origin)},
                           {"method", static_cast<int64_t>(Target)}});
  return llvm::json::Object{
      {"schema", 1},
      {"conditional", true},
      {"enabled_premises", std::move(Premises)},
      {"borrowed_methods", std::move(Methods)},
      {"visit_budget_exhausted", Report.VisitBudgetExhausted},
      {"site_count", static_cast<int64_t>(Sites.size())},
      {"conditional_targets", Targets},
      {"conditional_exclusions", Excluded},
      {"unresolved", Unresolved},
      {"instruction_visits", static_cast<int64_t>(Report.InstructionVisits)},
      {"incomplete_slices", static_cast<int64_t>(Report.IncompleteSlices)},
      {"sites", std::move(Sites)}};
}

} // namespace neverd::sbf
