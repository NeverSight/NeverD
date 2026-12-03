//===- SBFReturnedWordTargets.cpp - Normal return and stored word proofs --===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//

#include "SBFReturnedWordTargets.h"

#include "neverd/sbf/analysis/SBFAnalysisLimits.h"
#include "neverd/sbf/runtime/SBFSemantics.h"

#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StableHashing.h"
#include "llvm/Support/Endian.h"

#include <array>
#include <numeric>

namespace neverd::sbf {
namespace {

// An address is a pending read at the original effective address. A stored
// value, including a previously loaded formal word, has already lost that
// address. Only the former can be filtered by a guard on the object's base.
enum class Kind { Number, Address, Formal, FormalAddress, FormalWord };

struct Term {
  Kind K;
  uint64_t Value;
  unsigned Register = 0;
  bool operator==(const Term &) const = default;
};

using Terms = llvm::SmallVector<Term, kCallXContextValueAlternatives>;
using Answer = std::optional<Terms>;

struct Use {
  unsigned Register;
  uint64_t Offset;
  bool Word;
  bool RequireLoad = false;
  bool operator==(const Use &) const = default;
};

struct QueryPoint {
  size_t Entry, Block, End;
  Use Operand;
  bool operator==(const QueryPoint &) const = default;

  size_t cacheIndex() const {
    return llvm::stable_hash_combine(End, Operand.Register, Operand.Offset,
                                     Operand.Word) %
           kCallXReturnedWordCacheEntries;
  }
};

struct CachedTerms {
  QueryPoint Point{};
  Terms Values;
  uint32_t QueryID = 0;
};

bool include(Terms &Into, Term T) {
  if (llvm::is_contained(Into, T))
    return true;
  if (Into.size() == kCallXContextValueAlternatives)
    return false;
  Into.push_back(T);
  return true;
}

class WordQuery {
public:
  WordQuery(const SBFProgram &Program, const MedInstructionIndex &Index,
            const std::map<size_t, size_t> &Entries,
            llvm::ArrayRef<size_t> Offsets, llvm::ArrayRef<size_t> Successors,
            llvm::ArrayRef<uint8_t> MayReturn, DirectGuestCallee Direct,
            size_t &Visits, size_t CacheEntries)
      : Program(Program), Index(Index), Entries(Entries), Offsets(Offsets),
        Successors(Successors), MayReturn(MayReturn), Direct(Direct),
        Visits(Visits), PredOffsets(Offsets.size()),
        Predecessors(Successors.size()), Marks(MayReturn.size()),
        Cache(CacheEntries) {
    for (size_t To : Successors)
      ++PredOffsets[To + 1];
    std::partial_sum(PredOffsets.begin(), PredOffsets.end(),
                     PredOffsets.begin());
    auto Next = PredOffsets;
    for (const auto &B : Program.Med.Blocks)
      for (size_t To :
           Successors.slice(Offsets[B.ID], Offsets[B.ID + 1] - Offsets[B.ID]))
        Predecessors[Next[To]++] = B.ID;
    Queue.reserve(Marks.size());
  }

  std::optional<uint64_t> target(size_t Entry, size_t Slot);

private:
  bool step() {
    if (Visits == Stop)
      return false;
    ++Visits;
    return true;
  }

  Answer values(Answer Words) const;
  Answer addresses(Answer Bases, uint64_t Offset) const;
  Answer before(size_t Entry, size_t Block, size_t End, Use U);
  Answer reachingTerms(size_t Entry, size_t Block, size_t End, Use U);
  Answer atCall(size_t Entry, size_t Block, size_t Call, size_t Child, Use U);
  bool accepts(const MedBlock &Block, size_t Next, Use U, Term T);

  const SBFProgram &Program;
  const MedInstructionIndex &Index;
  const std::map<size_t, size_t> &Entries;
  llvm::ArrayRef<size_t> Offsets, Successors;
  llvm::ArrayRef<uint8_t> MayReturn;
  DirectGuestCallee Direct;
  size_t &Visits;
  std::vector<size_t> PredOffsets, Predecessors;
  std::vector<uint32_t> Marks;
  std::vector<size_t> Queue;
  std::vector<CachedTerms> Cache;
  uint32_t QueryID = 0;
  uint32_t Generation = 0;
  size_t Stop = 0;
  unsigned Depth = 0;
  bool UsedReturn = false;
};

Answer WordQuery::values(Answer Words) const {
  if (!Words)
    return std::nullopt;
  for (auto &T : *Words) {
    if (T.K == Kind::FormalAddress)
      T.K = Kind::FormalWord;
    else if (T.K == Kind::Address) {
      const auto *Region =
          Program.ExecutableImage.findRegion(T.Value, sizeof(uint64_t), true);
      if (!Region)
        return std::nullopt;
      const auto *Bytes = Region->Bytes.data() + (T.Value - Region->Address);
      T = {Kind::Number, llvm::support::endian::read64le(Bytes)};
    }
  }
  return Words;
}

Answer WordQuery::addresses(Answer Bases, uint64_t Offset) const {
  if (!Bases)
    return std::nullopt;
  for (auto &T : *Bases) {
    if (T.K != Kind::Number)
      return std::nullopt;
    T = {Kind::Address, T.Value + Offset};
  }
  return Bases;
}

bool WordQuery::accepts(const MedBlock &Block, size_t Next, Use U, Term T) {
  const auto *Branch = Index.find(Block.EndSlot - 1);
  if (!Branch || !Branch->BranchTarget ||
      Branch->Semantics.Terminator != TerminatorKind::ConditionalJump ||
      *Branch->BranchTarget == Branch->Slot + Branch->SlotWidth ||
      T.K != (U.Word ? Kind::Address : Kind::Number))
    return true;
  const uint64_t Base = T.Value - U.Offset;
  const bool Immediate = Branch->Form == OperandForm::BranchImm;
  uint64_t Right =
      normalizeImmediate(Branch->Immediate, Branch->Semantics.Immediate);
  uint64_t Left = Base;
  if (Branch->Dst != U.Register || !Immediate) {
    // Under this particular base alternative, evaluate the comparison's
    // operands from the suffix in which that register holds this same value.
    size_t Start = Branch->Slot;
    while (Start > Block.StartSlot) {
      if (!step())
        return true;
      const auto *I = Index.find(Start - 1);
      if (I && (I->Call != CallKind::None ||
                (I->Semantics.WritesDestination && I->Dst == U.Register)))
        break;
      --Start;
    }
    RegisterState Known{};
    Known[U.Register] = {RegisterValue::Kind::Constant, Base};
    for (size_t S = Start; S < Branch->Slot; ++S) {
      if (!step())
        return true;
      if (const auto *I = Index.find(S))
        applyRegisterTransfer(*I, Known, Program.ExecutableImage);
    }
    if (Known[Branch->Dst].ValueKind != RegisterValue::Kind::Constant)
      return true;
    Left = Known[Branch->Dst].Value;
    if (!Immediate) {
      if (Known[Branch->Src].ValueKind != RegisterValue::Kind::Constant)
        return true;
      Right = Known[Branch->Src].Value;
    }
  }
  return evaluateBranchCondition(Branch->Op, Branch->Width, Left, Right) ==
         (Next == *Branch->BranchTarget);
}

Answer WordQuery::atCall(size_t Entry, size_t Block, size_t Call, size_t Child,
                         Use U) {
  UsedReturn = true;
  // Enumerate exits before following any nested call. The queue and visitation
  // marks are shared by every query on the image. Over-budget exits stay open.
  ++Generation;
  Queue.clear();
  Queue.push_back(Child);
  Marks[Child] = Generation;
  llvm::SmallVector<size_t, kCallXReturnedWordExitLimit> Exits;
  for (size_t N = 0; N < Queue.size(); ++N) {
    const size_t B = Queue[N];
    if (!step())
      return std::nullopt;
    if (!MayReturn[B])
      continue;
    const auto *Last = Index.find(Program.Med.Blocks[B].EndSlot - 1);
    if (Last && Last->Op == Operation::Exit) {
      if (Exits.size() == kCallXReturnedWordExitLimit)
        return std::nullopt;
      Exits.push_back(B);
    }
    for (size_t K = Offsets[B]; K < Offsets[B + 1]; ++K) {
      if (!step())
        return std::nullopt;
      size_t To = Successors[K];
      if (Marks[To] != Generation) {
        Marks[To] = Generation;
        Queue.push_back(To);
      }
    }
  }

  Terms Out;
  for (size_t B : Exits) {
    auto Result = before(Child, B, Program.Med.Blocks[B].EndSlot - 1, U);
    if (!Result)
      return std::nullopt;
    for (auto T : *Result) {
      if (T.K == Kind::Number || T.K == Kind::Address) {
        if (!include(Out, T))
          return std::nullopt;
        continue;
      }
      if (T.Register == kReturnRegister || T.Register >= kFramePointerRegister)
        return std::nullopt;
      auto Actual = before(Entry, Block, Call,
                           {T.Register, T.Value, T.K != Kind::Formal});
      if (T.K == Kind::FormalWord)
        Actual = values(std::move(Actual));
      if (!Actual ||
          !llvm::all_of(*Actual, [&](Term A) { return include(Out, A); }))
        return std::nullopt;
    }
  }
  return Out;
}

Answer WordQuery::before(size_t Entry, size_t Block, size_t End, Use U) {
  if (Cache.empty())
    return reachingTerms(Entry, Block, End, U);
  const QueryPoint Point{Entry, Block, End, U};
  auto &Saved = Cache[Point.cacheIndex()];
  if (Saved.QueryID == QueryID && Saved.Point == Point)
    return step() ? Answer(Saved.Values) : std::nullopt;
  auto Result = reachingTerms(Entry, Block, End, U);
  // A failed lookup can depend on the remaining recursion or visit budget.
  // Only a completed proof can be reused at another join in this query.
  if (Result) {
    Saved.Point = Point;
    Saved.Values = *Result;
    Saved.QueryID = QueryID;
  }
  return Result;
}

Answer WordQuery::reachingTerms(size_t Entry, size_t Block, size_t End, Use U) {
  if (Depth == kCallXReturnedWordDepthLimit)
    return std::nullopt;
  ++Depth;
  const auto Pop = llvm::scope_exit([&] { --Depth; });
  const auto &B = Program.Med.Blocks[Block];
  for (size_t S = End; S > B.StartSlot;) {
    if (!step())
      return std::nullopt;
    const auto *I = Index.find(--S);
    if (!I)
      continue;
    if (I->Op == Operation::Invalid)
      return std::nullopt;
    if (I->Call != CallKind::None) {
      if (U.RequireLoad) {
        if (U.Register < callClobberedRegisterCount(I->Call))
          return std::nullopt;
        continue;
      }
      const auto Child = Direct(*I);
      if (Child && !MayReturn[*Child])
        return Terms{};
      if (Child && U.Register == kReturnRegister)
        return atCall(Entry, Block, S, *Child, U);
      if (U.Register < callClobberedRegisterCount(I->Call))
        return std::nullopt;
      if (!U.Word)
        continue;
      return addresses(before(Entry, Block, S, {U.Register, 0, false}),
                       U.Offset);
    }
    if (I->Op == Operation::Store && U.Word) {
      if (I->Dst != U.Register)
        return addresses(before(Entry, Block, S, {U.Register, 0, false}),
                         U.Offset);
      const uint64_t StoreOffset = static_cast<uint64_t>(I->Offset);
      const unsigned Size = I->Width / kBitsPerByte;
      if (StoreOffset == U.Offset && Size == sizeof(uint64_t)) {
        if (I->Form == OperandForm::StoreReg)
          return before(Entry, Block, S, {I->Src, 0, false});
        return Terms{{Kind::Number, normalizeImmediate(
                                        I->Immediate, I->Semantics.Immediate)}};
      }
      if (U.Offset - StoreOffset < Size ||
          StoreOffset - U.Offset < sizeof(uint64_t))
        return std::nullopt;
      continue;
    }
    if (!I->Semantics.WritesDestination || I->Dst != U.Register)
      continue;
    // The first reaching definition must be a method load or a full
    // register copy. The caller can check the loaded method in a separate
    // block before using it.
    if (U.RequireLoad &&
        (I->Width != kDoubleWordBitWidth ||
         (I->Op != Operation::Load &&
          !(I->Op == Operation::Mov && I->Form == OperandForm::DstSrc))))
      return std::nullopt;
    if (I->Width == kDoubleWordBitWidth) {
      if (I->Op == Operation::Mov && I->Form == OperandForm::DstSrc) {
        U.Register = I->Src;
        continue;
      }
      if ((I->Op == Operation::Add || I->Op == Operation::Sub) &&
          I->Form == OperandForm::DstImm && !I->Semantics.SwapOperands) {
        const auto Delta =
            normalizeImmediate(I->Immediate, I->Semantics.Immediate);
        U.Offset += I->Op == Operation::Add ? Delta : -Delta;
        continue;
      }
      if (I->Op == Operation::Load) {
        auto Loaded = values(before(
            Entry, Block, S, {I->Src, static_cast<uint64_t>(I->Offset), true}));
        if (U.Word)
          return addresses(std::move(Loaded), U.Offset);
        if (Loaded && U.Offset)
          for (auto &T : *Loaded) {
            if (T.K != Kind::Number && T.K != Kind::Formal)
              return std::nullopt;
            T.Value += U.Offset;
          }
        return Loaded;
      }
    }
    RegisterState Literal{};
    applyRegisterTransfer(*I, Literal, Program.ExecutableImage);
    const auto &V = Literal[I->Dst];
    if (V.ValueKind != RegisterValue::Kind::Constant)
      return std::nullopt;
    return Terms{{U.Word ? Kind::Address : Kind::Number, V.Value + U.Offset}};
  }

  Terms Out;
  if (Block == Entry && U.RequireLoad)
    return std::nullopt;
  if (Block == Entry)
    Out.push_back(
        {U.Word ? Kind::FormalAddress : Kind::Formal, U.Offset, U.Register});
  if (Out.empty() && PredOffsets[Block] == PredOffsets[Block + 1])
    return std::nullopt;
  for (size_t K = PredOffsets[Block]; K < PredOffsets[Block + 1]; ++K) {
    const auto Pred = Predecessors[K];
    const size_t EndSlot = Program.Med.Blocks[Pred].EndSlot;
    auto Incoming = before(Entry, Pred, EndSlot, U);
    if (!Incoming)
      return std::nullopt;
    for (auto T : *Incoming)
      if (accepts(Program.Med.Blocks[Pred], B.StartSlot, U, T) &&
          !include(Out, T))
        return std::nullopt;
  }
  return Out;
}

std::optional<uint64_t> WordQuery::target(size_t Entry, size_t Slot) {
  // The normal-return witness belongs to this query, including on cache hits.
  ++QueryID;
  Stop = std::min(kCallXContextInstructionVisitBudget,
                  Visits + kCallXReturnedWordVisitLimit);
  UsedReturn = false;
  const auto *Call = Index.find(Slot);
  auto Owner = Entries.find(Entry);
  auto B = Entries.upper_bound(Slot);
  if (!Call || Owner == Entries.end() || B == Entries.begin())
    return std::nullopt;
  const auto Block = std::prev(B)->second;
  auto Result =
      before(Owner->second, Block, Slot, {Call->CallRegister, 0, false, true});
  if (!UsedReturn || !Result || Result->empty())
    return std::nullopt;
  const auto First = Result->front();
  if (First.K != Kind::Number ||
      !llvm::all_of(*Result, [&](Term T) { return T == First; }))
    return std::nullopt;
  const auto Target = rawCallXTargetSlot(First.Value, Program.Low.TextAddress,
                                         Program.Low.Instructions.size());
  return Target && Index.find(*Target) ? std::optional(First.Value)
                                       : std::nullopt;
}

} // namespace

void recoverReturnedWordTargets(
    const SBFProgram &Program, const MedInstructionIndex &Index,
    const std::map<size_t, size_t> &Entries, llvm::ArrayRef<size_t> Offsets,
    llvm::ArrayRef<size_t> Successors, llvm::ArrayRef<uint8_t> MayReturn,
    DirectGuestCallee Direct, llvm::MutableArrayRef<CallXContextEvidence> Sites,
    size_t &Visits, uint64_t Retained, uint64_t &PeakRetained,
    llvm::function_ref<void(CallXContextEvidence &, uint64_t)> Publish) {
  if (Sites.empty())
    return;
  // Live recursion retains at most one exit list and the scalar/word
  // alternatives during each nested return, actual-argument and CFG join.
  constexpr size_t FrameStorage =
      9 * sizeof(Answer) + sizeof(QueryPoint) +
      sizeof(llvm::SmallVector<size_t, kCallXReturnedWordExitLimit>);
  const uint64_t Bytes =
      Sites.size() * sizeof(CallXContextEvidence *) +
      (2 * Offsets.size() + Successors.size() + MayReturn.size()) *
          sizeof(size_t) +
      MayReturn.size() * sizeof(uint32_t) +
      kCallXReturnedWordDepthLimit * FrameStorage;
  const size_t Setup = Offsets.size() + 2 * Successors.size();
  if (Bytes > kCallXContextRetainedByteBudget - Retained ||
      Setup > kCallXContextInstructionVisitBudget - Visits)
    return;
  PeakRetained = std::max(PeakRetained, Retained + Bytes);
  std::vector<CallXContextEvidence *> Pending;
  Pending.reserve(Sites.size());
  for (auto &Site : Sites)
    if (Site.Result == CallXContextResult::UnknownTarget &&
        !Site.EntryPrefixOnly)
      Pending.push_back(&Site);
  if (Pending.empty())
    return;
  const uint64_t Available = kCallXContextRetainedByteBudget - Retained - Bytes;
  const size_t CacheEntries =
      kCallXReturnedWordCacheEntries * sizeof(CachedTerms) <= Available
          ? kCallXReturnedWordCacheEntries
          : 0;
  PeakRetained = std::max(PeakRetained, Retained + Bytes +
                                            CacheEntries * sizeof(CachedTerms));
  const auto Key = [](const CallXContextEvidence *Site) {
    return std::pair{Site->CalleeEntrySlot, Site->CallXSlot};
  };
  llvm::sort(Pending, [&](auto *A, auto *B) { return Key(A) < Key(B); });
  Visits += Setup;
  WordQuery Query(Program, Index, Entries, Offsets, Successors, MayReturn,
                  Direct, Visits, CacheEntries);
  size_t I = 0;
  while (I < Pending.size() && Visits < kCallXContextInstructionVisitBudget) {
    const auto [Entry, Slot] = Key(Pending[I]);
    const auto Target = Query.target(Entry, Slot);
    do {
      if (Target)
        Publish(*Pending[I], *Target);
      ++I;
    } while (I < Pending.size() && Key(Pending[I]) == std::pair{Entry, Slot});
  }
}

} // namespace neverd::sbf
