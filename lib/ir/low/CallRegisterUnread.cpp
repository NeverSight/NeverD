//===- CallRegisterUnread.cpp - Unobserved callee register inputs --------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
///
/// \file
/// Bounded input-observation proofs independent of inferred source arguments:
/// of the registers a function is entered with, and of its stack arguments.
///
//===----------------------------------------------------------------------===//

#include "neverd/ir/Limits.h"
#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/ARMCallRegisters.h"
#include "neverd/ir/low/CallRegisterEffects.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/ir/low/LowInstructionOperations.h"

#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/STLFunctionalExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/Support/MathExtras.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace neverd {
namespace {

/// Every bit of CallRegisterSummaries::Unread, which this proof follows: each
/// general register, and of each vector register the first two four-byte
/// lanes, whose second ones have the bits after all families'.
constexpr GPRFamilyMask AllInputs = ~GPRFamilyMask{0};
constexpr GPRFamilyMask AllGPRs =
    (GPRFamilyMask{1} << kX64VectorFamilyBase) - 1;
constexpr GPRFamilyMask AllVectors = AllInputs & ~AllGPRs;
static_assert(kX64VectorFamilyBase + 2 * kX64VectorArgumentFamilies == 32);

/// The input bits of the registers whose first bytes \p Widths counts: those
/// with any such byte, or, with \p Whole, those it has all bytes of.
GPRFamilyMask inputsOf(const GPRReadWidths &Widths, bool Whole = false) {
  GPRFamilyMask Result = 0;
  for (unsigned I = 0; I < kX64VectorFamilyBase; ++I)
    if (Widths[I] >= (Whole ? sizeof(uint64_t) : 1))
      Result |= GPRFamilyMask{1} << I;
  for (unsigned K = 0; K < kX64VectorArgumentFamilies; ++K) {
    const uint8_t Bytes = Widths[kX64VectorFamilyBase + K];
    const GPRFamilyMask Lane = GPRFamilyMask{1} << (kX64VectorFamilyBase + K);
    if (Bytes >= (Whole ? sizeof(float) : 1))
      Result |= Lane;
    if (Bytes >= (Whole ? sizeof(double) : sizeof(float) + 1))
      Result |= Lane << kX64VectorArgumentFamilies;
  }
  return Result;
}

/// The input bits of the families in \p Families.
constexpr GPRFamilyMask inputsOf(GPRFamilyMask Families) {
  return Families |
         (Families >> kX64VectorFamilyBase << (kX64VectorFamilyBase +
                                               kX64VectorArgumentFamilies));
}

/// The inputs \p Step reads.  How wide a vector register's copy or bitwise
/// result is used does not matter here.
GPRFamilyMask readInputs(const RegisterStep &Step) {
  GPRFamilyMask Families = 0, Lanes = 0;
  if (const auto &Copy = Step.VectorCopy) {
    const GPRFamilyMask Source = GPRFamilyMask{1} << Copy->Source;
    if (!Copy->Computed)
      Families |= Source;
    else if (Copy->Computed < sizeof(double))
      Lanes = inputsOf(Source) & ~Source;
  }
  if (Step.Bitwise)
    Families |= GPRFamilyMask{1} << Step.Bitwise->Left |
                GPRFamilyMask{1} << Step.Bitwise->Right;
  return inputsOf(Step.Reads) | inputsOf(Families) | Lanes;
}

/// The inputs \p Step overwrites whole.
GPRFamilyMask writtenInputs(const RegisterStep &Step) {
  return inputsOf(Step.Kills) | inputsOf(Step.LowWrites, /*Whole=*/true);
}

struct CallerInputs {
  size_t Caller;
  GPRFamilyMask Live;
};

struct Observation {
  GPRFamilyMask Reads = 0;
  GPRFamilyMask EntryKills = 0;
  std::vector<CallerInputs> Callers;
};

bool opaqueEntry(const LocalRegisterEffect &Effect) {
  return Effect.Incomplete || Effect.Unknown || Effect.UnknownEntryReads ||
         Effect.UnknownObservers || Effect.Blocks.empty() ||
         Effect.VariadicFrom >= 0;
}

bool charge(size_t &Budget, size_t Work = 1) {
  if (Work > Budget)
    return false;
  Budget -= Work;
  return true;
}

GPRFamilyMask entryKills(const LocalRegisterEffect &Effect, size_t &Budget) {
  if (opaqueEntry(Effect))
    return 0;
  GPRFamilyMask Result = 0;
  for (const auto &Step : Effect.Blocks.front().Steps) {
    if (!Budget)
      return 0;
    --Budget;
    // Only the unconditional entry prefix is authoritative. In particular,
    // CALL's ABI output and may-write summaries are not definite writes.
    if (Step.Callee != InvalidVA || Step.UnknownCall || Step.UnknownTailCall ||
        Step.FixedArguments || Step.FixedTailCall || Step.TailCallee ||
        Step.Exits)
      break;
    Result |= writtenInputs(Step);
  }
  return Result;
}

// Track the original entry bits that can still reach each observation.
// Kills, including callee entry kills, are fixed before this walk. A direct
// call therefore needs only the intersection of its callee's eventual reads
// with the families reaching this call site.
bool collectObservations(const LocalRegisterEffect &Effect, size_t Caller,
                         const llvm::DenseMap<va_t, size_t> &Indices,
                         std::vector<Observation> &Nodes, size_t &Budget,
                         const std::map<va_t, GPRFamilyMask> *FixedInputs,
                         GPRFamilyMask ImplicitResults) {
  auto &Local = Nodes[Caller];
  if (opaqueEntry(Effect)) {
    Local.Reads = AllInputs;
    return true;
  }
  // The spills of a variadic prologue are no reads of its steps.
  if (Effect.SavesVectorArguments)
    Local.Reads = AllVectors;
  if (!charge(Budget, Effect.Blocks.size()))
    return false;
  for (const auto &Block : Effect.Blocks) {
    if (!charge(Budget, Block.Succs.size()))
      return false;
    for (size_t S : Block.Succs)
      if (S >= Effect.Blocks.size()) {
        Local.Reads = AllInputs;
        return true;
      }
  }

  struct BlockInputs {
    GPRFamilyMask Reached = 0, Pending = 0;
  };
  std::vector<BlockInputs> Inputs(Effect.Blocks.size());
  Inputs.front() = {AllInputs, AllInputs};
  std::deque<size_t> Work{0};
  llvm::SmallDenseMap<size_t, GPRFamilyMask, 8> Calls;
  while (!Work.empty()) {
    if (!charge(Budget))
      return false;
    const size_t B = Work.front();
    Work.pop_front();
    GPRFamilyMask Live = std::exchange(Inputs[B].Pending, 0);
    const auto &Block = Effect.Blocks[B];
    for (const auto &Step : Block.Steps) {
      if (!Live)
        break;
      if (!charge(Budget))
        return false;
      Local.Reads |= readInputs(Step) & Live;
      // An argument register in a frame slot some other routine may read
      // (RegisterStep::SlotRead) is read for this proof.
      if (Step.SlotRead >= 0)
        if (const StackSlotArgumentRead &Slot = Effect.SlotReads[Step.SlotRead];
            !Slot.Observers.empty() || !Slot.Readers.empty())
          Local.Reads |= (GPRFamilyMask{1} << Slot.Family) & Live;
      if (Step.UnknownCall || Step.UnknownTailCall || Step.FixedArguments ||
          Step.FixedTailCall) {
        Local.Reads |= Live;
        Live = 0;
      } else if (Step.Callee != InvalidVA) {
        const auto Target = Indices.find(Step.Callee);
        if (Target == Indices.end()) {
          // A declared callee can leave even a caller-saved word intact.
          // Limit what the call observes, not what can reach later steps.
          GPRFamilyMask Reads = AllGPRs;
          if (FixedInputs && Step.ArgumentsFrom == InvalidVA)
            if (const auto It = FixedInputs->find(Step.Callee);
                It != FixedInputs->end())
              Reads = It->second;
          Local.Reads |= Live & Reads;
          Live &= ~Reads;
        } else {
          Calls[Target->second] |= Live;
          Live &= ~Nodes[Target->second].EntryKills;
        }
      } else {
        Live &= ~writtenInputs(Step);
      }
      if (Step.Exits || Step.TailCallee) {
        Local.Reads |= Live & ImplicitResults;
        Live = 0;
      }
    }
    // On AAPCS64 an incoming argument can also be the implicit return
    // value. A write on just one branch does not kill the entry value on
    // a sibling exit. Observe the surviving bits before ending each path.
    if (Block.Succs.empty())
      Local.Reads |= Live & ImplicitResults;
    if (!Live)
      continue;
    if (!charge(Budget, Block.Succs.size()))
      return false;
    for (size_t S : Block.Succs) {
      auto &Next = Inputs[S];
      const auto Added = Live & ~Next.Reached;
      if (!Added)
        continue;
      if (!Next.Pending)
        Work.push_back(S);
      Next.Pending |= Added;
      Next.Reached |= Added;
    }
  }
  for (const auto &[Callee, Live] : Calls)
    if (const auto Needed = Live & ~Local.Reads)
      Nodes[Callee].Callers.push_back({Caller, Needed});
  return true;
}

/// \p ReturnRegisters gives the inputs whose registers' values at the return
/// of the function at an entry its callers may observe. This requires an
/// unconditional entry kill. For an isolated body whose exits are modeled
/// instead, \p ImplicitResults are observations in the forward walk.
std::map<va_t, GPRFamilyMask> proveUnreadInputs(
    const LocalRegisterEffectRefs &Funcs, GPRFamilyMask Candidates,
    llvm::function_ref<GPRFamilyMask(va_t)> ReturnRegisters, size_t Budget,
    const std::map<va_t, GPRFamilyMask> *FixedInputs = nullptr,
    GPRFamilyMask ImplicitResults = 0) {
  if (!charge(Budget, Funcs.size()))
    return {};
  llvm::DenseMap<va_t, size_t> Indices;
  Indices.reserve(Funcs.size());
  std::vector<Observation> Nodes(Funcs.size());
  size_t I = 0;
  for (const auto &[Entry, Effect] : Funcs) {
    if (!Effect)
      return {};
    Indices.try_emplace(Entry, I);
    Nodes[I++].EntryKills = entryKills(*Effect, Budget);
  }
  I = 0;
  for (const auto &[Entry, Effect] : Funcs)
    if (!collectObservations(*Effect, I++, Indices, Nodes, Budget, FixedInputs,
                             ImplicitResults))
      return {};

  // Grow the least fixed point, including recursive call components. Only
  // newly observed bits propagate. Callee changes never rescan a caller CFG.
  std::deque<size_t> Work;
  std::vector<GPRFamilyMask> Pending(Nodes.size());
  for (I = 0; I < Nodes.size(); ++I)
    if (Nodes[I].Reads && !Nodes[I].Callers.empty()) {
      Pending[I] = Nodes[I].Reads;
      Work.push_back(I);
    }
  while (!Work.empty()) {
    const size_t Callee = Work.front();
    Work.pop_front();
    const auto Reads = std::exchange(Pending[Callee], 0);
    if (!charge(Budget, Nodes[Callee].Callers.size()))
      return {};
    for (const auto &[Caller, Live] : Nodes[Callee].Callers) {
      const auto Added = Live & Reads & ~Nodes[Caller].Reads;
      if (!Added)
        continue;
      Nodes[Caller].Reads |= Added;
      if (Nodes[Caller].Callers.empty())
        continue;
      if (!Pending[Caller])
        Work.push_back(Caller);
      Pending[Caller] |= Added;
    }
  }
  std::map<va_t, GPRFamilyMask> Unread;
  I = 0;
  for (const auto &[Entry, Effect] : Funcs) {
    const auto &Proof = Nodes[I++];
    // Return transport is not represented as an observation. Admit those
    // families only when the complete entry prefix destroys their entry bits.
    if (const auto Mask = Candidates &
                          ~(ReturnRegisters(Entry) & ~Proof.EntryKills) &
                          ~Proof.Reads)
      Unread.emplace_hint(Unread.end(), Entry, Mask);
  }
  return Unread;
}

/// Project physical ARM argument reads into the register-flow solver. Keep
/// one step per block between calls: a read before a definite write always
/// observes the incoming word, even if it only takes a byte of that word.
bool armArgumentEffect(const LowFunc &Func, LocalRegisterEffect &Effect,
                       size_t &Budget) {
  if (Func.AnalysisOnly ||
      !lowBlocksShowEveryEntry(CallRegisterBodyView(Func)) ||
      Func.Blocks.empty() || Func.Blocks.front().StartAddr != Func.Entry ||
      !charge(Budget, Func.Blocks.size()))
    return false;
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  const auto Registers = TRI.IntParamRegs;
  llvm::DenseMap<int, size_t> Index;
  for (const auto &[I, Block] : llvm::enumerate(Func.Blocks))
    Index.try_emplace(Block.Id, I);
  Effect.Blocks.resize(Func.Blocks.size());
  for (const auto &[I, Block] : llvm::enumerate(Func.Blocks)) {
    if (!Block.hasInstructionBoundaries() || !Block.ExceptionalSuccs.empty() ||
        !charge(Budget, Block.Ops.size()) ||
        !charge(Budget, Block.Succs.size()) ||
        !charge(Budget, Block.InstructionBoundaries.size()))
      return false;
    auto &Flow = Effect.Blocks[I];
    for (int Id : Block.Succs) {
      const auto Found = Index.find(Id);
      if (Found == Index.end())
        return false;
      Flow.Succs.push_back(Found->second);
    }
    const auto &Last = Block.InstructionBoundaries.back();
    if (Block.Succs.empty() && Last.Control != LowInstructionControl::Return &&
        Last.Control != LowInstructionControl::TailCall)
      return false;
    if (Last.Control == LowInstructionControl::Branch &&
        hasLowInstructionControlFlag(Last.ControlFlags,
                                     LowInstructionControlFlag::Conditional) &&
        Block.Succs.size() != 2)
      return false;

    RegisterStep Step;
    for (const auto &Insn : Block.InstructionBoundaries) {
      const auto Ops = checkedInstructionOperations(Block, Insn);
      if (!Ops || Insn.Control == LowInstructionControl::Terminator)
        return false;
      const bool Guarded = hasLowInstructionControlFlag(
          Insn.ControlFlags, LowInstructionControlFlag::Conditional);
      for (const LowOp &Op : *Ops) {
        if (Op.Opcode == NdOp::INTRINSIC || Op.Opcode == NdOp::INDIR_BR ||
            Op.Opcode == NdOp::INDIR_CALL)
          return false;
        for (unsigned N = 0; N < Op.NumInputs; ++N) {
          const NdVar &V = Op.Inputs[N];
          if (!V.isReg())
            continue;
          for (const auto &[K, Reg] : llvm::enumerate(Registers))
            if (!(Step.Kills & (GPRFamilyMask{1} << K)) &&
                V.Offset < Reg + TRI.PointerSize &&
                (V.Offset >= Reg || Reg - V.Offset < V.Size))
              Step.Reads[K] = TRI.PointerSize;
        }
        if (Op.Opcode == NdOp::CALL) {
          if (Guarded || !Op.NumInputs || !Op.Inputs[0].isConst() ||
              !charge(Budget))
            return false;
          Flow.Steps.push_back(Step);
          Step = {};
          Step.Callee = Op.Inputs[0].Offset;
          Step.TailCallee = Insn.Control == LowInstructionControl::TailCall;
          Flow.Steps.push_back(Step);
          Step = {};
          continue;
        }
        if (!Guarded && Op.Output.isReg() && Op.Output.Size == TRI.PointerSize)
          for (const auto &[K, Reg] : llvm::enumerate(Registers))
            if (Op.Output.Offset == Reg)
              Step.Kills |= GPRFamilyMask{1} << K;
      }
    }
    Flow.Steps.push_back(Step);
  }
  return true;
}

/// Follows a word of a pair result (ARM R0 and R1, i386 EAX and EDX), which
/// can be an implicit argument of the next call. Prove it overwritten before
/// any read, including a return that might forward it. An overwrite on just
/// one path is not enough, but one that goes round for ever reads nothing.
/// Where the other word is followed with it, the two states tell whether that
/// one still stands: a return takes no pair once it is overwritten.
class ResultWordFlow {
  const TargetRegInfo &TRI;
  const uint64_t Reg;
  const std::optional<uint64_t> Other;
  /// Whether a call can take an argument in the word's register. If not, it
  /// leaves a word of its own there. An i386 compiler hands arguments over in
  /// EAX and EDX where it chose so for a function of its own.
  const bool IsArgument;
  const bool ReturnTakes;
  const unsigned States;
  struct Node {
    bool Continues = false;
    bool Read = false;
    llvm::SmallVector<size_t, 2> Users;
  };
  // Nothing is known of a place that shows no continuation. Only a full write
  // needs none.
  static constexpr size_t Unknown = 0, Written = 1;
  std::vector<Node> Nodes{2};
  size_t Budget = limits::ir::kCallRegisterUnreadWork;

  size_t newNode() {
    Nodes.emplace_back();
    return Nodes.size() - 1;
  }

  /// The first of a node for each state.
  size_t newNodes() {
    const size_t First = Nodes.size();
    Nodes.resize(First + States);
    return First;
  }

  void require(size_t User, size_t Input) {
    Nodes[User].Continues = true;
    Nodes[Input].Users.push_back(User);
  }

public:
  ResultWordFlow(Arch A, uint64_t Register,
                 std::optional<uint64_t> OtherWord = std::nullopt,
                 bool ReturnTakes = true)
      : TRI(getTargetRegInfo(A)), Reg(Register), Other(OtherWord),
        IsArgument(A == Arch::X86 ||
                   llvm::is_contained(TRI.IntParamRegs, Register)),
        ReturnTakes(ReturnTakes), States(OtherWord ? 2 : 1) {}

  size_t entry() { return newNode(); }
  bool admit(size_t Count) { return charge(Budget, Count); }

  /// A block's entry and the continuation of each call depend on the first
  /// access ahead of them. Stop at an implicit use, even for a callee with no
  /// inferred source arguments. \p Callee gives what a call does with the word
  /// it is handed, and is told whether the other one stands with it.
  bool add(const LowFunc &F, size_t Entry,
           llvm::function_ref<size_t(const LowOp &, bool)> Callee,
           llvm::function_ref<void(va_t, size_t)> Record) {
    const auto Bytes = TRI.integerReturnWordBytes();
    if (F.Blocks.empty() || F.Blocks.front().StartAddr != F.Entry)
      return true;
    if (!charge(Budget, F.Blocks.size()))
      return false;
    llvm::DenseMap<int, size_t> Ids;
    for (const auto &B : F.Blocks)
      if (!Ids.try_emplace(B.Id, newNodes()).second)
        return true;
    require(Entry, Ids.lookup(F.Blocks.front().Id));
    for (const auto &B : F.Blocks) {
      if (!B.ExceptionalSuccs.empty() || !B.hasInstructionBoundaries())
        continue;
      if (!charge(Budget, B.Succs.size()) ||
          !charge(Budget, B.InstructionBoundaries.size()) ||
          !charge(Budget, B.Ops.size()))
        return false;
      const auto &Last = B.InstructionBoundaries.back();
      // What stands ahead in each state. One state fills both.
      std::array<size_t, 2> Next{Unknown, Unknown};
      const auto SetBoth = [&](size_t Id) { Next = {Id, Id}; };
      // A conditional return has its other way among its own operations.
      if (!B.Succs.empty() &&
          (B.Succs.size() == 2 ||
           Last.Control == LowInstructionControl::ConditionalReturn ||
           !hasLowInstructionControlFlag(
               Last.ControlFlags, LowInstructionControlFlag::Conditional))) {
        const size_t Ahead = newNodes();
        for (unsigned S = 0; S < States; ++S) {
          Next[S] = Ahead + S;
          for (int Succ : B.Succs) {
            const auto It = Ids.find(Succ);
            require(Next[S], It == Ids.end() ? Unknown : It->second + S);
          }
        }
      }
      for (const auto &Insn : llvm::reverse(B.InstructionBoundaries)) {
        const auto Ops = checkedInstructionOperations(B, Insn);
        if (!Ops || Insn.Control == LowInstructionControl::Terminator) {
          SetBoth(Unknown);
          continue;
        }
        // A condition guards what stands behind its branch. A delay slot in
        // front of that is always run.
        const bool Conditional = hasLowInstructionControlFlag(
            Insn.ControlFlags, LowInstructionControlFlag::Conditional);
        size_t Guard = 0;
        for (size_t I = 0; I < Ops->size(); ++I)
          if ((*Ops)[I].Opcode == NdOp::COND_BR) {
            Guard = I;
            break;
          }
        for (size_t OI = Ops->size(); OI-- > 0;) {
          const LowOp &Op = (*Ops)[OI];
          const bool Guarded = Conditional && OI >= Guard;
          const bool Call =
              Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL;
          if (Call) {
            if (Next[0] != Unknown &&
                Insn.Control != LowInstructionControl::TailCall)
              Record(Op.Addr, Next[0]);
            for (unsigned S = 0; S < States; ++S)
              if (IsArgument)
                Next[S] = Guarded ? Unknown : Callee(Op, !S);
              else if (!Guarded)
                Next[S] = Written;
          } else if (Op.Opcode == NdOp::RETURN) {
            if (ReturnTakes)
              Next[0] = Unknown;
            for (unsigned S = ReturnTakes; S < States && !Guarded; ++S)
              Next[S] = Written;
          } else if (Op.Opcode == NdOp::INDIR_BR ||
                     (Op.Opcode == NdOp::INTRINSIC &&
                      !isDefaultAddressAlignmentGuard(Op))) {
            // Where no unaligned access exists, each load and store checks its
            // address. That reads no register but the address's own.
            SetBoth(Unknown);
            continue;
          }
          if (!Call && !Guarded && Op.Output.isReg() &&
              Op.Output.Size == Bytes) {
            if (Op.Output.Offset == Reg)
              SetBoth(Written);
            else if (Op.Output.Offset == Other)
              Next[0] = Next[1];
          }
          for (unsigned I = 0; I < Op.NumInputs; ++I) {
            const auto &V = Op.Inputs[I];
            if (V.isReg() && V.Size && V.Offset < Reg + Bytes &&
                (V.Offset >= Reg || Reg - V.Offset < V.Size))
              SetBoth(Unknown);
          }
        }
      }
      for (unsigned S = 0; S < States; ++S)
        require(Ids.lookup(B.Id) + S, Next[S]);
    }
    return true;
  }

  /// Find every place with a way to a read. Each one is visited once.
  void solve() {
    std::vector<size_t> Work;
    const auto MayRead = [&](size_t Id) {
      if (!std::exchange(Nodes[Id].Read, true))
        Work.push_back(Id);
    };
    for (size_t Id = 0; Id < Nodes.size(); ++Id)
      if (Id != Written && !Nodes[Id].Continues)
        MayRead(Id);
    while (!Work.empty()) {
      const size_t Id = Work.back();
      Work.pop_back();
      for (size_t User : Nodes[Id].Users)
        MayRead(User);
    }
  }

  bool proved(size_t Id) const { return !Nodes[Id].Read; }

  static size_t known(bool Overwritten) {
    return Overwritten ? Written : Unknown;
  }
};

} // namespace

void addARMHighWordOverwrites(llvm::ArrayRef<LowFunc> Functions,
                              std::map<va_t, GPRFamilyMask> &Unread,
                              llvm::function_ref<LowFunc(va_t)> ReadOmitted) {
  ResultWordFlow Flow(Arch::ARM, getTargetRegInfo(Arch::ARM).IntReturnReg2);
  if (!Flow.admit(Functions.size()))
    return;
  llvm::DenseMap<va_t, size_t> Entries;
  for (const LowFunc &F : Functions) {
    const bool Complete =
        !F.AnalysisOnly && lowBlocksShowEveryEntry(CallRegisterBodyView(F));
    if (!Entries.try_emplace(F.Entry, Complete ? Flow.entry() : 0).second)
      return;
  }
  // The operation budget also bounds the number of distinct direct targets.
  // Never replace a known incomplete body or follow an omitted call
  // recursively.
  std::vector<va_t> Omitted;
  const auto Target = [&](const LowOp &Op, bool) -> size_t {
    if (Op.Opcode != NdOp::CALL || Op.NumInputs != 1 || !Op.Inputs[0].isConst())
      return ResultWordFlow::known(false);
    const va_t Entry = Op.Inputs[0].Offset;
    if (!ReadOmitted)
      return Entries.lookup(Entry);
    auto [It, Added] = Entries.try_emplace(Entry, 0);
    if (Added) {
      It->second = Flow.entry();
      Omitted.push_back(Entry);
    }
    return It->second;
  };
  for (const LowFunc &F : Functions)
    if (const auto Id = Entries.lookup(F.Entry))
      if (!Flow.add(F, Id, Target, [](va_t, size_t) {}))
        return;
  const auto Known = [&](const LowOp &Op, bool) {
    return Entries.lookup(Op.Inputs[0].Offset);
  };
  for (va_t Entry : Omitted) {
    const LowFunc F = ReadOmitted(Entry);
    if (F.Entry == Entry && !F.Blocks.empty() && !F.AnalysisOnly &&
        lowBlocksShowEveryEntry(CallRegisterBodyView(F)) &&
        !Flow.add(F, Entries.lookup(Entry), Known, [](va_t, size_t) {}))
      return;
  }
  Flow.solve();
  for (auto [Entry, Id] : Entries)
    if (Flow.proved(Id))
      Unread[Entry] |= kARMHighWordArgument;
}

std::set<va_t> unreadPairResultSites(
    Arch A, const LowFunc &F,
    llvm::function_ref<std::optional<bool>(const LowOp &)> TakesHigh) {
  const auto &TRI = getTargetRegInfo(A);
  const uint64_t Low = TRI.IntReturnReg, High = TRI.IntReturnReg2;
  const bool IsArgument = llvm::is_contained(TRI.IntParamRegs, High);
  std::set<va_t> Unread;
  const auto Prove = [&](ResultWordFlow Flow, bool MayTakeBoth) {
    std::vector<std::pair<va_t, size_t>> Sites;
    const auto Callee = [&](const LowOp &Call, bool Both) {
      const auto Takes = TakesHigh ? TakesHigh(Call) : std::nullopt;
      return ResultWordFlow::known(!Takes.value_or(MayTakeBoth && Both));
    };
    if (!Flow.add(F, Flow.entry(), Callee,
                  [&](va_t At, size_t Id) { Sites.emplace_back(At, Id); }))
      return;
    Flow.solve();
    for (auto [At, Id] : Sites)
      if (Flow.proved(Id))
        Unread.insert(At);
  };
  // In the end nothing takes the pair, before one of its words is gone.
  Prove(ResultWordFlow(A, High, Low), /*MayTakeBoth=*/false);
  // No further call can take it.
  Prove(ResultWordFlow(A, High, Low, /*ReturnTakes=*/false), IsArgument);
  // Nothing reads the low word at all.
  Prove(ResultWordFlow(A, Low), /*MayTakeBoth=*/false);
  return Unread;
}

std::set<va_t> callsHandedHighWord(Arch A, const LowFunc &F) {
  const auto &TRI = getTargetRegInfo(A);
  const uint64_t High = TRI.IntReturnReg2;
  const unsigned Bytes = TRI.integerReturnWordBytes();
  std::set<va_t> Calls;
  if (F.Blocks.empty() || F.Blocks.front().StartAddr != F.Entry)
    return Calls;
  llvm::DenseMap<int, const LowBlock *> Blocks;
  for (const LowBlock &B : F.Blocks)
    Blocks.try_emplace(B.Id, &B);
  llvm::DenseSet<int> Seen;
  std::vector<const LowBlock *> Work{&F.Blocks.front()};
  while (!Work.empty()) {
    const LowBlock &B = *Work.back();
    Work.pop_back();
    if (!Seen.insert(B.Id).second)
      continue;
    const bool Ends = llvm::any_of(B.Ops, [&](const LowOp &Op) {
      if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
        Calls.insert(Op.Inputs[0].Offset);
      return Op.Opcode == NdOp::CALL || Op.Opcode == NdOp::INDIR_CALL ||
             (Op.Output.isReg() && Op.Output.Offset == High &&
              Op.Output.Size == Bytes);
    });
    if (!Ends)
      for (int Succ : B.Succs)
        if (const LowBlock *Next = Blocks.lookup(Succ))
          Work.push_back(Next);
  }
  return Calls;
}

static std::optional<LocalRegisterEffect>
aarch64ArgumentEffect(const BinaryImage &Image, const LowFunc &Body) {
  if (!Body.hasCompleteLiftCoverage() ||
      !Body.UnsafeIndirectBranchAddresses.empty() || Body.Blocks.empty() ||
      Body.Blocks.front().StartAddr != Body.Entry ||
      !Body.Blocks.front().Preds.empty())
    return std::nullopt;
  auto Effect = localRegisterEffect(Image, Body);
  // An unknown callee makes the function's *write* summary unknown.
  // For this isolated entry-read proof the corresponding UnknownCall
  // step observes every surviving input at its own position, not before
  // earlier writes. Incomplete bodies and opaque observers still refuse.
  Effect.Unknown = false;
  return Effect;
}

const LocalRegisterEffect *
AArch64VoidArgumentProof::add(const BinaryImage &Image, const LowFunc &Body) {
  if (Body.AnalysisOnly)
    return nullptr;
  auto Effect = aarch64ArgumentEffect(Image, Body);
  if (!Effect)
    return nullptr;
  return &Effects.try_emplace(Body.Entry, std::move(*Effect)).first->second;
}

std::map<va_t, GPRFamilyMask> AArch64VoidArgumentProof::unread(
    const std::map<va_t, GPRFamilyMask> &FixedInputs) const {
  LocalRegisterEffectRefs Bodies;
  for (const auto &[Entry, Effect] : Effects)
    Bodies.emplace_hint(Bodies.end(), Entry, &Effect);
  return proveUnreadInputs(
      Bodies, 0xff, [](va_t) { return GPRFamilyMask{0}; },
      limits::ir::kCallRegisterUnreadWork, &FixedInputs);
}

static GPRFamilyMask
proveAArch64Arguments(const BinaryImage &Image, const LowFunc &Body,
                      GPRFamilyMask ImplicitResults,
                      const std::map<va_t, GPRFamilyMask> *FixedInputs,
                      LocalRegisterEffectRefs Callees = {}) {
  auto Effect = aarch64ArgumentEffect(Image, Body);
  if (!Effect || !Callees.try_emplace(Body.Entry, &*Effect).second)
    return 0;
  const auto Proof = proveUnreadInputs(
      Callees, 0xff, [](va_t) { return GPRFamilyMask{0}; },
      limits::ir::kCallRegisterUnreadWork, FixedInputs, ImplicitResults);
  const auto It = Proof.find(Body.Entry);
  return It == Proof.end() ? 0 : It->second;
}

GPRFamilyMask
unreadAArch64VoidArguments(const BinaryImage &Image, const LowFunc &Body,
                           const std::map<va_t, GPRFamilyMask> *FixedInputs,
                           LocalRegisterEffectRefs Callees) {
  // The caller has established there is no implicit result.
  return proveAArch64Arguments(Image, Body, 0, FixedInputs, std::move(Callees));
}

GPRFamilyMask
unreadAArch64Arguments(const BinaryImage &Image, const LowFunc &Body,
                       const std::map<va_t, GPRFamilyMask> &FixedInputs) {
  // RET carries no explicit X0/X1 operands. Both are observable at exits.
  return proveAArch64Arguments(Image, Body, 0x3, &FixedInputs);
}

std::map<va_t, GPRFamilyMask>
proveUnreadCallRegisters(const LocalRegisterEffectRefs &Funcs,
                         const std::map<va_t, StatedCallRegisters> &Stated) {
  // The register-flow body deliberately omits implicit return transport and
  // ordinary SP accesses. Never publish their absence as an observation proof.
  const auto &TRI = getTargetRegInfo(Arch::X64);
  GPRFamilyMask Candidates = AllInputs;
  // A result of vectors takes up to four registers (`__vectorcall`).
  constexpr unsigned VectorResults = 4;
  GPRFamilyMask ReturnRegisters =
      inputsOf(vectorArgumentFamilies(VectorResults));
  for (unsigned Family = 0; Family < kX64VectorFamilyBase; ++Family) {
    const uint64_t Register = Family * sizeof(uint64_t);
    if (TRI.isStackPointer(Register) || TRI.isReturnControlReg(Register))
      Candidates &= ~(GPRFamilyMask{1} << Family);
    else if (TRI.isReturnReg(Register) ||
             llvm::is_contained(TRI.IntReturnRegs, Register))
      ReturnRegisters |= GPRFamilyMask{1} << Family;
  }
  return proveUnreadInputs(
      Funcs, Candidates,
      [&](va_t Entry) {
        const auto Known = Stated.find(Entry);
        return Known == Stated.end() ? ReturnRegisters
                                     : inputsOf(Known->second.Results);
      },
      limits::ir::kCallRegisterUnreadWork);
}

std::map<va_t, GPRFamilyMask>
armUnreadTailArguments(llvm::ArrayRef<LowFunc> Functions,
                       llvm::function_ref<LowFunc(va_t)> ReadOmitted) {
  // The argument PHI proof only runs on functions containing a selection.
  // Check for a tail first, before looking through any operations.
  std::map<va_t, const LowFunc *> Targets;
  for (const LowFunc &F : Functions) {
    bool HasSelect = false;
    for (const LowBlock &Block : F.Blocks) {
      if (!Block.hasInstructionBoundaries())
        continue;
      const auto &Last = Block.InstructionBoundaries.back();
      if (Last.Control != LowInstructionControl::TailCall)
        continue;
      if (!HasSelect) {
        HasSelect = llvm::any_of(F.Blocks, [](const LowBlock &B) {
          return llvm::any_of(
              B.Ops, [](const LowOp &Op) { return Op.Opcode == NdOp::SELECT; });
        });
        if (!HasSelect)
          break;
      }
      if (const auto Ops = checkedInstructionOperations(Block, Last))
        for (const LowOp &Op : *Ops)
          if (Op.Opcode == NdOp::CALL && Op.NumInputs && Op.Inputs[0].isConst())
            Targets.try_emplace(Op.Inputs[0].Offset, nullptr);
    }
  }
  if (Targets.empty())
    return {};
  for (const LowFunc &F : Functions)
    if (auto Found = Targets.find(F.Entry); Found != Targets.end())
      Found->second = &F;
  size_t Budget = limits::ir::kCallRegisterUnreadWork;
  if (!charge(Budget, Targets.size()))
    return {};
  std::vector<LocalRegisterEffect> Effects;
  Effects.reserve(Targets.size());
  LocalRegisterEffectRefs Refs;
  for (const auto &[Entry, Body] : Targets) {
    LowFunc Omitted;
    if (!Body)
      Omitted = ReadOmitted(Entry);
    const LowFunc &F = Body ? *Body : Omitted;
    if (F.Entry != Entry || F.Blocks.empty())
      continue;
    auto &Effect = Effects.emplace_back();
    if (armArgumentEffect(F, Effect, Budget))
      Refs.emplace_hint(Refs.end(), Entry, &Effect);
    else
      Effects.pop_back();
    if (!Budget)
      return {};
  }
  const auto &TRI = getTargetRegInfo(Arch::ARM);
  GPRFamilyMask Candidates = 0, Returns = 0;
  for (const auto &[K, Reg] : llvm::enumerate(TRI.IntParamRegs)) {
    Candidates |= GPRFamilyMask{1} << K;
    if (TRI.isReturnReg(Reg))
      Returns |= GPRFamilyMask{1} << K;
  }
  return proveUnreadInputs(
      Refs, Candidates, [&](va_t) { return Returns; }, Budget);
}

StackWordMask stackArgumentWords(const IntegerArgumentLayout &Layout,
                                 int64_t First, int64_t Last) {
  if (Last < Layout.EntryStackBase || Last < First || !Layout.SlotBytes)
    return 0;
  constexpr int64_t LastBit = std::numeric_limits<StackWordMask>::digits - 1;
  const auto BitOf = [&](int64_t Offset) {
    return static_cast<unsigned>(
        std::min((Offset - Layout.EntryStackBase) / Layout.SlotBytes, LastBit));
  };
  return llvm::maskTrailingOnes<StackWordMask>(BitOf(Last) + 1) &
         llvm::maskTrailingZeros<StackWordMask>(
             BitOf(std::max(First, Layout.EntryStackBase)));
}

StackWordMask
unreadStackWords(const LocalRegisterEffectRefs &Funcs, va_t Entry,
                 llvm::function_ref<StackWordMask(va_t)> HandlerReads) {
  StackWordMask Read = 0;
  std::set<va_t> Seen{Entry};
  llvm::SmallVector<va_t, 4> Work{Entry};
  while (!Work.empty()) {
    const va_t Function = Work.pop_back_val();
    const auto Found = Funcs.find(Function);
    if (Found == Funcs.end() || Found->second->UnknownStackReads)
      return 0;
    Read |= Found->second->StackWordsRead | HandlerReads(Function);
    // A tail call at the entry stack pointer hands its target these words.
    for (va_t Callee : Found->second->StackTailCallees)
      if (Seen.insert(Callee).second)
        Work.push_back(Callee);
  }
  return ~Read;
}

} // namespace neverd
