//===- IndexedCallCopy.cpp - Prove a local one-byte copy ------------------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Specialize local LowIR calls on bounded source offsets. Pointer high
/// bits, register inputs and the transported byte remain symbolic.
//===----------------------------------------------------------------------===//

#include "IndexedCallCopy.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/lift/MIPS/MIPSRegs.h"
#include "neverd/solver/BitVectorSolver.h"
#include "neverd/symbolic/SymExec.h"
#include "neverd/symbolic/SymKnownBits.h"

#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/Support/Error.h"

#include <tuple>
#include <utility>

using namespace neverd;
using namespace neverd::safety;
using namespace neverd::symbolic;

bool neverd::safety::detail::indexedCallArgumentsMatch(const MedBlock &Block,
                                                       const MedCallInfo &Call,
                                                       Arch Target) {
  // Argument summaries can describe other banks or a callee-specific order.
  // The specialization below seeds these three physical integer registers.
  constexpr uint64_t Registers[] = {mipsreg::A0, mipsreg::A1, mipsreg::A2};
  if (Call.Args.size() != std::size(Registers))
    return false;
  for (unsigned Arg = 0; Arg != std::size(Registers); ++Arg) {
    const uint64_t Reg = Registers[Arg];
    bool Found = false;
    for (const MedOp &O :
         llvm::reverse(llvm::ArrayRef(Block.Ops).take_front(Call.OpIdx))) {
      if (!preservesIndexedWrite(O, Target))
        break;
      if (O.Output.Kind != MedVar::Reg || O.Output.RegOff >= Reg + 8 ||
          O.Output.RegOff + O.Output.Size <= Reg)
        continue;
      if (O.Opcode == NdOp::COPY && O.NumInputs == 1 &&
          O.Output.RegOff == Reg && O.Output.Size == 8 &&
          O.Inputs[0].Size == 8) {
        const MedVar &V = O.Inputs[0];
        const auto Literal = unsignedConstant(V);
        Found = sameReadValue(V, Call.Args[Arg]) ||
                (Literal && Literal == unsignedConstant(Call.Args[Arg]));
      }
      break;
    }
    if (!Found)
      return false;
  }
  return true;
}

bool neverd::safety::detail::indexedCallHasLocalContinuation(
    const LowBlock &Block, va_t Address, va_t Target) {
  const auto It = llvm::lower_bound(
      Block.InstructionBoundaries, Address,
      [](const LowInstructionBoundary &U, va_t A) { return U.Address < A; });
  if (It == Block.InstructionBoundaries.end() || It->Address != Address ||
      It->Control != LowInstructionControl::Call || !It->DelaySlot ||
      (It->Mode != InstructionMode::Default &&
       It->Mode != InstructionMode::MIPSClassic) ||
      (It->TargetMode != LowInstructionTargetMode::Preserve &&
       It->TargetMode != LowInstructionTargetMode::MIPSClassic) ||
      hasLowInstructionControlFlag(It->ControlFlags,
                                   LowInstructionControlFlag::NoReturn))
    return false;
  const auto Ops = llvm::ArrayRef(Block.Ops).slice(It->FirstOp, It->OpCount);
  if (Ops.empty() || Ops.back().Opcode != NdOp::CALL ||
      Ops.back().NumInputs != 1 || !Ops.back().Inputs[0].isConst() ||
      Ops.back().Inputs[0].Offset != Target)
    return false;
  bool Link = false;
  for (const LowOp &O : Ops.drop_back()) {
    const NdVar &V = O.Output;
    if (V.isReg() && V.Offset < mipsreg::RA + 8 &&
        V.Offset + V.Size > mipsreg::RA)
      Link = O.Opcode == NdOp::COPY && V.Offset == mipsreg::RA && V.Size == 8 &&
             O.NumInputs == 1 && O.Inputs[0].isConst() &&
             O.Inputs[0].Size == 8 && O.Inputs[0].Offset == Address + It->Size;
  }
  return Link;
}

namespace {

bool scalarOperand(const NdVar &V) {
  return V.Size && V.Size <= 8 &&
         (V.isConst() || V.isTemp() ||
          (V.isReg() && V.Offset < mipsreg::r(32) &&
           V.Size <= mipsreg::r(32) - V.Offset));
}

using LoadOrigin = std::pair<va_t, int>;
struct LoadVisits {
  unsigned SourceCases = 0;
  bool Stack = false;
};
using BodyLoads = llvm::SmallDenseMap<LoadOrigin, LoadVisits, 4>;
using CallLoads = llvm::SmallDenseMap<const LowFunc *, BodyLoads, 2>;

std::optional<LoadOrigin> nativeLoadOrigin(const LowOp &Op) {
  if (Op.Addr == InvalidVA || Op.Seq < 0)
    return std::nullopt;
  return LoadOrigin{Op.Addr, Op.Seq};
}

std::optional<size_t> nativeLoadCount(const LowFunc &F) {
  if (llvm::Error E = validateLowInstructionBoundaries(
          F, LowInstructionBoundaryRequirement::Required)) {
    llvm::consumeError(std::move(E));
    return std::nullopt;
  }
  llvm::SmallDenseSet<LoadOrigin, 8> Origins;
  for (const LowBlock &B : F.Blocks)
    for (const LowOp &Op : B.Ops)
      if (Op.Opcode == NdOp::LOAD) {
        const auto Origin = nativeLoadOrigin(Op);
        if (!Origin)
          return std::nullopt;
        Origins.insert(*Origin);
      }
  return Origins.size();
}

class CopyPath {
  const llvm::DenseMap<va_t, const LowFunc *> &Bodies;
  Arch Target;
  unsigned &Remaining;
  CallLoads &Visits;
  unsigned MaxDepth;
  solver::SolverOptions Options;
  SymContext &Ctx;
  SymKnownBits &Known;
  SymState State;
  SymExec Exec;
  SymRef Destination, Source, Byte;
  bool Read = false, Stored = false;

  SymRef reg(uint64_t Offset) {
    return State.read(SymSpace::Register, Offset, 8);
  }
  SymRef word(SymRef V) { return Ctx.mkExtract(V, 0, 32); }

  // An evaluation can suggest a displacement or a branch direction. Only
  // equality of the bitvectors for every assignment can establish it.
  bool equal(SymRef A, SymRef B) {
    if (A == B)
      return true;
    if (Ctx.width(A) != Ctx.width(B) ||
        Ctx.evalU64(A, {}) != Ctx.evalU64(B, {}))
      return false;
    return solver::proveEqual(Ctx, A, B, Options);
  }

  std::optional<uint64_t> constant(SymRef V) {
    if (Ctx.isConst(V))
      return Ctx.constValue(V).getZExtValue();
    // The low alignment bits of a bounded address often decide the branch.
    unsigned Work = SymKnownBits::MaxQueryWork;
    if (const auto Bits = Known.query(V, Work); Bits && Bits->isConstant())
      return Bits->getConstant().getZExtValue();
    const uint64_t Value = Ctx.evalU64(V, {});
    if (equal(V, Ctx.mkConst(Ctx.width(V), Value)))
      return Value;
    return std::nullopt;
  }

  std::optional<int64_t> offset(SymRef V, SymRef Base) {
    if (const auto D = constant(Ctx.mkSub(word(V), word(Base))))
      return int32_t(*D);
    return std::nullopt;
  }

  struct Slot {
    int64_t Offset;
    unsigned Bytes;
    SymRef Value;
  };

  bool memory(const LowFunc &F, const LowOp &Op, SymRef EntrySP,
              llvm::SmallVectorImpl<Slot> &Slots) {
    const auto M = lowMemoryOperands(Op);
    if (!M.Complete || !M.Address || !M.AccessSize || M.AccessSize > 8)
      return false;
    const bool Load = Op.Opcode == NdOp::LOAD;
    if (Load && (!Op.Output.isReg() && !Op.Output.isTemp()))
      return false;
    const auto writeResult = [&](SymRef V) {
      State.write(Op.Output.isReg() ? SymSpace::Register : SymSpace::Temporary,
                  Op.Output.Offset, V);
    };
    const SymRef Addr = Exec.operandValue(*M.Address);
    if (M.AccessSize == 1 &&
        equal(word(Addr), word(Load ? Source : Destination))) {
      if (Load) {
        if (Read || Stored)
          return false;
        Read = true;
        if (const auto Origin = nativeLoadOrigin(Op))
          ++Visits[&F][*Origin].SourceCases;
        writeResult(Byte);
      } else {
        if (!Read || Stored || !equal(Exec.operandValue(*M.StoredValue), Byte))
          return false;
        Stored = true;
      }
      return true;
    }
    // The source and destination belong to the calling object. Apart from
    // those two accesses only a callee's own allocated ABI frame is private.
    const auto At = offset(Addr, EntrySP);
    const auto SP = offset(reg(mipsreg::SP), EntrySP);
    if (!At || !SP || *At < *SP || *At > -int64_t(M.AccessSize))
      return false;
    if (Load) {
      for (const Slot &S : Slots)
        if (S.Offset == *At && S.Bytes == M.AccessSize) {
          if (const auto Origin = nativeLoadOrigin(Op))
            Visits[&F][*Origin].Stack = true;
          writeResult(S.Value);
          return true;
        }
      return false;
    }
    llvm::erase_if(Slots, [&](const Slot &S) {
      return detail::stackRangesOverlap(*At, M.AccessSize, S.Offset, S.Bytes);
    });
    Slots.push_back({*At, M.AccessSize, Exec.operandValue(*M.StoredValue)});
    return true;
  }

  bool walk(const LowFunc &F, unsigned Depth) {
    if (Depth > MaxDepth || !F.hasCompleteLiftCoverage() || F.Blocks.empty() ||
        F.Blocks.front().StartAddr != F.Entry)
      return false;
    Visits.try_emplace(&F);
    const SymRef EntrySP = reg(mipsreg::SP), Link = reg(mipsreg::RA);
    llvm::SmallVector<Slot, 4> Slots;
    const LowBlock *B = &F.Blocks.front();
    while (B) {
      if (B->Ops.empty() || !B->ExceptionalSuccs.empty() ||
          B->InstructionBoundaries.empty() || Remaining < B->Ops.size())
        return false;
      Remaining -= B->Ops.size();
      std::optional<va_t> Next;
      for (const auto &Unit : B->InstructionBoundaries)
        if ((Unit.Mode != InstructionMode::Default &&
             Unit.Mode != InstructionMode::MIPSClassic) ||
            hasLowInstructionControlFlag(
                Unit.ControlFlags,
                LowInstructionControlFlag::InstructionGuard) ||
            hasLowInstructionControlFlag(Unit.ControlFlags,
                                         LowInstructionControlFlag::NoReturn) ||
            (Unit.Control == LowInstructionControl::Branch &&
             Unit.TargetMode != LowInstructionTargetMode::Preserve &&
             Unit.TargetMode != LowInstructionTargetMode::MIPSClassic) ||
            Unit.Control == LowInstructionControl::TailCall)
          return false;
      for (const auto &Op : B->Ops) {
        if (Next ||
            (Op.Output.Size &&
             (!scalarOperand(Op.Output) || Op.Output.isConst())) ||
            !llvm::all_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                          scalarOperand) ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        switch (Op.Opcode) {
        case NdOp::LOAD:
        case NdOp::STORE:
          if (!memory(F, Op, EntrySP, Slots))
            return false;
          break;
        case NdOp::INTRINSIC:
          // A qualified guard cannot change memory on its normal continuation.
          if (!isDefaultAddressAlignmentGuard(Op) &&
              !(mipsScalarLowShapeIsValid(Op, Target) &&
                Op.Inputs[0].Offset == uint64_t(Intrinsic::MIPSRequireWord)))
            return false;
          break;
        case NdOp::CALL: {
          if (Op.NumInputs != 1 || !Op.Inputs[0].isConst())
            return false;
          const LowFunc *Body = Bodies.lookup(Op.Inputs[0].Offset);
          if (!Body ||
              !detail::indexedCallHasLocalContinuation(*B, Op.Addr,
                                                       Body->Entry) ||
              !walk(*Body, Depth + 1))
            return false;
          break;
        }
        case NdOp::RETURN:
          return &Op == &B->Ops.back() && B->Succs.empty() &&
                 Op.NumInputs == 1 &&
                 equal(Exec.operandValue(Op.Inputs[0]), Link) &&
                 equal(reg(mipsreg::SP), EntrySP);
        case NdOp::BRANCH:
        case NdOp::COND_BR: {
          if (!Op.NumInputs || !Op.Inputs[0].isConst())
            return false;
          Next = Op.Inputs[0].Offset;
          if (Op.Opcode == NdOp::COND_BR) {
            if (Op.NumInputs != 2)
              return false;
            const auto Taken = constant(Exec.operandValue(Op.Inputs[1]));
            if (!Taken)
              return false;
            if (!*Taken)
              Next = B->EndAddr;
          }
          break;
        }
        case NdOp::NOP:
        case NdOp::COPY:
        case NdOp::SUBBYTES:
        case NdOp::INT_ZEXT:
        case NdOp::INT_SEXT:
        case NdOp::INT_ADD:
        case NdOp::INT_SUB:
        case NdOp::INT_AND:
        case NdOp::INT_OR:
        case NdOp::INT_XOR:
        case NdOp::INT_NOT:
        case NdOp::INT_LEFT:
        case NdOp::INT_RIGHT:
        case NdOp::INT_EQUAL:
        case NdOp::INT_NOTEQUAL:
        case NdOp::INT_LESS:
        case NdOp::INT_SLESS:
          if (Exec.step(Op) != StepResult::Continue)
            return false;
          break;
        default:
          return false;
        }
      }
      const LowBlock *Selected = nullptr;
      for (int Id : B->Succs) {
        if (Id < 0 || size_t(Id) >= F.Blocks.size() || F.Blocks[Id].Id != Id)
          return false;
        const LowBlock &Succ = F.Blocks[Id];
        if (Succ.StartAddr == Next.value_or(B->EndAddr)) {
          if (Selected)
            return false;
          Selected = &Succ;
        }
      }
      B = Selected;
    }
    return false;
  }

public:
  CopyPath(const llvm::DenseMap<va_t, const LowFunc *> &Bodies, Arch Target,
           const SafetyBudgets &Budgets, unsigned &Remaining,
           unsigned Alignment, int64_t Distance, CallLoads &Visits,
           SymContext &Ctx, SymKnownBits &Known)
      : Bodies(Bodies), Target(Target), Remaining(Remaining), Visits(Visits),
        MaxDepth(limits::safety::kIndexedCallMaxDepth), Ctx(Ctx), Known(Known),
        State(Ctx, archLittleEndian(Target) ? llvm::endianness::little
                                            : llvm::endianness::big),
        Exec(Ctx, State) {
    if (Budgets.MaxCallDepth)
      MaxDepth = std::min(MaxDepth, Budgets.MaxCallDepth);
    Options.BuildModel = false;
    Options.Sat.MaxConflicts = Budgets.SolverConflicts
                                   ? Budgets.SolverConflicts
                                   : kDefaultSafetySolverConflicts;
    Destination =
        Ctx.mkConcat(Ctx.mkVar("buffer.word", 30), Ctx.mkConst(2, Alignment));
    Source = Ctx.mkAdd(Destination, Ctx.mkConst(32, Distance));
    Byte = Ctx.mkVar("source.byte", 8);
    State.write(SymSpace::Register, mipsreg::A0, Ctx.mkSExt(Destination, 64));
    State.write(SymSpace::Register, mipsreg::A1, Ctx.mkSExt(Source, 64));
    State.write(SymSpace::Register, mipsreg::A2, Ctx.mkOne(64));
    State.write(SymSpace::Register, mipsreg::SP,
                Ctx.mkSExt(Ctx.mkVar("entry.sp", 32), 64));
  }

  bool proves(const LowFunc &F) {
    const auto &TRI = getTargetRegInfo(Target);
    llvm::SmallVector<std::pair<uint64_t, SymRef>, 12> Preserved;
    for (unsigned I = 0; I < 32; ++I)
      if (TRI.isCalleeSaveReg(mipsreg::r(I)))
        Preserved.emplace_back(mipsreg::r(I), reg(mipsreg::r(I)));
    if (!walk(F, 1) || !Read || !Stored)
      return false;
    return llvm::all_of(Preserved, [&](const auto &P) {
      return equal(reg(P.first), P.second);
    });
  }
};
} // namespace

std::optional<IndexedCallContext> neverd::safety::detail::proveIndexedCallCopy(
    const llvm::DenseMap<va_t, const LowFunc *> &Bodies, const LowFunc &Callee,
    Arch Target, IndexedReadBlock::Range Distance, const SafetyBudgets &Budgets,
    IndexedCallLoadCounts &Counts) {
  if (!isMIPSN32(Target) || Distance.Min > Distance.Max || Distance.Max >= 0 ||
      Distance.Min < -int64_t(limits::safety::kIndexedCallMaxDistances))
    return std::nullopt;
  unsigned Remaining = limits::safety::kIndexedCallMaxSteps;
  if (Budgets.MaxSteps)
    Remaining = std::min(Remaining, Budgets.MaxSteps);
  // Cases share immutable expressions and their unconditional bit facts. Each
  // starts with fresh registers, frame slots and byte-transport observations.
  SymContext Ctx;
  SymKnownBits Known(Ctx);
  CallLoads Visits;
  IndexedCallContext Context;
  for (int64_t Delta = Distance.Min; Delta <= Distance.Max; ++Delta) {
    for (unsigned Alignment = 0; Alignment < sizeof(uint32_t); ++Alignment) {
      if (!CopyPath(Bodies, Target, Budgets, Remaining, Alignment, Delta,
                    Visits, Ctx, Known)
               .proves(Callee))
        return std::nullopt;
      ++Context.Cases;
    }
  }

  for (const auto &[F, Reached] : Visits) {
    auto [It, New] = Counts.try_emplace(F);
    if (New)
      It->second = nativeLoadCount(*F);
    // Transport can be proved without publishing incomplete native identities.
    if (!It->second)
      return IndexedCallContext{};
    IndexedCallBody &Body = Context.Bodies.emplace_back();
    Body.Function = F->Entry;
    Body.UnreachedLoads = *It->second - Reached.size();
    for (const auto &[Origin, Visit] : Reached) {
      if (Visit.SourceCases)
        Body.SourceReads.push_back(
            {Origin.first, Origin.second, Visit.SourceCases, Visit.Stack});
      else
        ++Body.StackOnlyLoads;
    }
    llvm::sort(Body.SourceReads, [](const auto &A, const auto &B) {
      return std::tie(A.Address, A.Seq) < std::tie(B.Address, B.Seq);
    });
  }
  llvm::sort(Context.Bodies, [](const auto &A, const auto &B) {
    return A.Function < B.Function;
  });
  return Context;
}
