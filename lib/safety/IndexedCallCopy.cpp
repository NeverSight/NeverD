//===- IndexedCallCopy.cpp - Prove byte transport through local calls
//--------===//
//
// NeverD Decompiler
//
//===----------------------------------------------------------------------===//
/// \file
/// Specialize local LowIR calls on bounded source offsets. Pointer high
/// bits, register inputs and individual source bytes remain symbolic.
//===----------------------------------------------------------------------===//

#include "IndexedCallCopy.h"

#include "neverd/ir/TargetRegInfo.h"
#include "neverd/ir/low/LowAlignmentGuard.h"
#include "neverd/ir/low/MIPS/MIPSIntrinsicShapes.h"
#include "neverd/lift/IntegerRegisters.h"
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

std::optional<std::array<MedVar, 3>>
neverd::safety::detail::indexedCallArguments(const MedBlock &Block, int At,
                                             Arch Target) {
  const auto &TRI = getTargetRegInfo(Target);
  const auto Regs = TRI.integerParamRegs(BinaryFormat::ELF);
  std::array<MedVar, 3> Args;
  if (Regs.size() < Args.size())
    return std::nullopt;
  std::array<bool, 3> Found{};
  unsigned Remaining = Args.size();
  for (const MedOp &O :
       llvm::reverse(llvm::ArrayRef(Block.Ops).take_front(At))) {
    // Memory stores do not define a physical argument register.
    if (O.Opcode != NdOp::STORE && !preservesIndexedWrite(O, Target))
      break;
    if (O.Output.Kind != MedVar::Reg)
      continue;
    for (unsigned I = 0; I < Args.size(); ++I) {
      if (Found[I] ||
          !detail::stackRangesOverlap(O.Output.RegOff, O.Output.Size, Regs[I],
                                      TRI.FullRegWidth))
        continue;
      if (O.Opcode != NdOp::COPY || O.NumInputs != 1 ||
          O.Output.RegOff != Regs[I] || O.Output.Size != TRI.FullRegWidth ||
          O.Inputs[0].Size != TRI.FullRegWidth)
        return std::nullopt;
      Args[I] = O.Inputs[0];
      Found[I] = true;
      if (--Remaining == 0)
        return Args;
    }
  }
  return std::nullopt;
}

namespace {
const LowInstructionBoundary *directTransfer(const LowBlock &Block,
                                             va_t Address, Arch Target) {
  const auto It = llvm::lower_bound(
      Block.InstructionBoundaries, Address,
      [](const LowInstructionBoundary &U, va_t A) { return U.Address < A; });
  if (It == Block.InstructionBoundaries.end() || It->Address != Address ||
      (It->Mode != InstructionMode::Default &&
       !(isMIPSN32(Target) && It->Mode == InstructionMode::MIPSClassic)) ||
      (It->TargetMode != LowInstructionTargetMode::Preserve &&
       !(isMIPSN32(Target) &&
         It->TargetMode == LowInstructionTargetMode::MIPSClassic)))
    return nullptr;
  for (auto Flag : {LowInstructionControlFlag::Indirect,
                    LowInstructionControlFlag::Conditional,
                    LowInstructionControlFlag::InstructionGuard,
                    LowInstructionControlFlag::NoReturn})
    if (hasLowInstructionControlFlag(It->ControlFlags, Flag))
      return nullptr;
  return &*It;
}
} // namespace

bool neverd::safety::detail::indexedCallHasLocalContinuation(
    const LowBlock &Block, va_t Address, va_t Target, Arch A) {
  const auto *Unit = directTransfer(Block, Address, A);
  if (!Unit || Unit->Control != LowInstructionControl::Call ||
      bool(Unit->DelaySlot) != isMIPSN32(A))
    return false;
  const auto Ops =
      llvm::ArrayRef(Block.Ops).slice(Unit->FirstOp, Unit->OpCount);
  if (Ops.empty() || Ops.back().Opcode != NdOp::CALL ||
      Ops.back().NumInputs != 1 || !Ops.back().Inputs[0].isConst() ||
      Ops.back().Inputs[0].Offset != Target)
    return false;
  const auto &TRI = getTargetRegInfo(A);
  bool Link = false;
  for (const LowOp &O : Ops.drop_back()) {
    const NdVar &V = O.Output;
    if (V.isReg() && detail::stackRangesOverlap(
                         V.Offset, V.Size, TRI.LinkRegister, TRI.FullRegWidth))
      Link = O.Opcode == NdOp::COPY && V.Offset == TRI.LinkRegister &&
             V.Size == TRI.FullRegWidth && O.NumInputs == 1 &&
             O.Inputs[0].isConst() && O.Inputs[0].Size == V.Size &&
             O.Inputs[0].Offset == Address + Unit->Size;
  }
  return Link;
}

bool neverd::safety::detail::indexedCallHasTailReturn(const LowFunc &Caller,
                                                      const LowBlock &B,
                                                      va_t Address, va_t Target,
                                                      Arch A) {
  if (!hasRISCVDoubleABI(A) || B.StartAddr != Caller.Entry ||
      !B.Preds.empty() || !B.Succs.empty() || !B.ExceptionalSuccs.empty())
    return false;
  const auto *Unit = directTransfer(B, Address, A);
  if (!Unit || Unit != &B.InstructionBoundaries.back() ||
      Unit->Control != LowInstructionControl::TailCall || Unit->DelaySlot ||
      Unit->OpCount != 2 || Unit->FirstOp + 2 != B.Ops.size())
    return false;
  const auto &TRI = getTargetRegInfo(A);
  const LowOp &Call = B.Ops[Unit->FirstOp], &Ret = B.Ops.back();
  if (Call.Opcode != NdOp::CALL || Call.NumInputs != 1 ||
      !Call.Inputs[0].isConst() || Call.Inputs[0].Offset != Target ||
      !Call.Output.isReg() || Call.Output.Offset != TRI.IntReturnReg ||
      Call.Output.Size != TRI.FullRegWidth || Ret.Opcode != NdOp::RETURN ||
      Ret.NumInputs != 1 || Ret.Inputs[0] != Call.Output)
    return false;
  for (const auto &U : llvm::ArrayRef(B.InstructionBoundaries).drop_back())
    if (U.Control != LowInstructionControl::None)
      return false;
  for (const LowOp &O : llvm::ArrayRef(B.Ops).take_front(Unit->FirstOp))
    if (O.Output.isReg() &&
        (detail::stackRangesOverlap(O.Output.Offset, O.Output.Size,
                                    TRI.LinkRegister, TRI.FullRegWidth) ||
         detail::stackRangesOverlap(O.Output.Offset, O.Output.Size,
                                    TRI.StackPointer, TRI.FullRegWidth)))
      return false;
  return true;
}

namespace {
bool scalarOperand(const NdVar &V, Arch Target, unsigned RegBytes) {
  if (!V.Size || V.Size > 8)
    return false;
  if (V.isConst() || V.isTemp())
    return true;
  if (!V.isReg())
    return false;
  if (isMIPSN32(Target))
    return V.Offset < mipsreg::r(32) && V.Size <= mipsreg::r(32) - V.Offset;
  using integerreg::gpr;
  namespace ppc = integerreg::ppc;
  if (V.Offset >= gpr(isRISCV(Target) ? 1 : 0) && V.Offset < gpr(32))
    return V.Size + (V.Offset - gpr(0)) % 8 <= RegBytes;
  if (Target != Arch::PPC32)
    return false;
  if (V.Offset == ppc::LR || V.Offset == ppc::CTR || V.Offset == ppc::XER)
    return V.Size == RegBytes;
  return V.Size == 1 && V.Offset >= ppc::crBit(0) && V.Offset < ppc::crBit(32);
}

using LoadOrigin = std::pair<va_t, int>;
struct LoadVisits {
  unsigned SourceCases = 0, LastCase = 0;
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
  const TargetRegInfo &TRI;
  unsigned Bytes, Case;
  unsigned &Remaining;
  CallLoads &Visits;
  unsigned MaxDepth;
  solver::SolverOptions Options;
  SymContext &Ctx;
  SymKnownBits &Known;
  SymState State;
  SymExec Exec;
  SymRef Destination, Source, SourceValue;
  unsigned Read = 0, Stored = 0;

  SymRef reg(uint64_t Offset) {
    return State.read(SymSpace::Register, Offset, TRI.FullRegWidth);
  }
  SymRef pointer(SymRef V) { return Ctx.mkExtract(V, 0, TRI.PointerSize * 8); }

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
    if (const auto D = constant(Ctx.mkSub(pointer(V), pointer(Base))))
      return llvm::SignExtend64(*D, TRI.PointerSize * 8);
    return std::nullopt;
  }

  struct Slot {
    int64_t Offset;
    unsigned Bytes;
    SymRef Value;
  };

  bool memory(const LowFunc &F, const LowBlock &B, size_t Index, SymRef EntrySP,
              SymRef Link, bool CallerLinkSlot,
              llvm::SmallVectorImpl<Slot> &Slots) {
    const LowOp &Op = B.Ops[Index];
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
    for (unsigned I = 0; I + M.AccessSize <= Bytes; ++I) {
      SymRef Expected = Load ? Source : Destination;
      if (I)
        Expected = Ctx.mkAdd(Expected, Ctx.mkConst(TRI.PointerSize * 8, I));
      if (!equal(pointer(Addr), Expected))
        continue;
      const unsigned Mask = ((1U << M.AccessSize) - 1) << I;
      const unsigned Lane =
          archLittleEndian(Target) ? I : Bytes - I - M.AccessSize;
      const SymRef Value =
          Ctx.mkExtract(SourceValue, 8 * Lane, 8 * M.AccessSize);
      if (Load) {
        if (Read & Mask)
          return false;
        Read |= Mask;
        if (const auto Origin = nativeLoadOrigin(Op)) {
          auto &Visit = Visits[&F][*Origin];
          if (Visit.LastCase != Case) {
            ++Visit.SourceCases;
            Visit.LastCase = Case;
          }
        }
        writeResult(Value);
      } else {
        if ((Read & Mask) != Mask || (Stored & Mask) ||
            !equal(Exec.operandValue(*M.StoredValue), Value))
          return false;
        Stored |= Mask;
      }
      return true;
    }
    const auto At = offset(Addr, EntrySP);
    const auto SP = offset(reg(TRI.StackPointer), EntrySP);
    if (!At || !SP)
      return false;
    bool Private = *At >= *SP && *At <= -int64_t(M.AccessSize);
    if (!Private && Target == Arch::PPC32 && M.AccessSize == TRI.FullRegWidth) {
      // stwu stores the old SP at the new frame base before updating r1
      // within the very same native instruction.
      if (!Load && *At < *SP && *At <= -int64_t(M.AccessSize) &&
          Index + 1 < B.Ops.size()) {
        const LowOp &Update = B.Ops[Index + 1];
        const NdVar Stack = NdVar::reg(TRI.StackPointer, TRI.FullRegWidth);
        Private = *M.StoredValue == Stack && Update.Addr == Op.Addr &&
                  Update.Opcode == NdOp::COPY && Update.Output == Stack &&
                  Update.NumInputs == 1 && Update.Inputs[0] == *M.Address;
      }
      // The 32-bit ELF caller supplies the linkage word at entry SP + 4.
      // Only the actual incoming link may be saved there.
      if (CallerLinkSlot && *At == 4)
        Private = Load || equal(Exec.operandValue(*M.StoredValue), Link);
    }
    if (!Private)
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

  bool walk(const LowFunc &F, unsigned Depth, bool CallerLinkSlot) {
    if (Depth > MaxDepth || !F.hasCompleteLiftCoverage() || F.Blocks.empty() ||
        F.Blocks.front().StartAddr != F.Entry)
      return false;
    Visits.try_emplace(&F);
    const SymRef EntrySP = reg(TRI.StackPointer), Link = reg(TRI.LinkRegister);
    llvm::SmallVector<Slot, 4> Slots;
    const LowBlock *B = &F.Blocks.front();
    while (B) {
      if (B->Ops.empty() || !B->ExceptionalSuccs.empty() ||
          B->InstructionBoundaries.empty() || Remaining < B->Ops.size())
        return false;
      Remaining -= B->Ops.size();
      std::optional<va_t> Next;
      const LowOp *ReturnGuard = nullptr;
      for (const auto &Unit : B->InstructionBoundaries) {
        if ((Unit.Mode != InstructionMode::Default &&
             Unit.Mode != InstructionMode::MIPSClassic) ||
            hasLowInstructionControlFlag(Unit.ControlFlags,
                                         LowInstructionControlFlag::NoReturn) ||
            (Unit.Control == LowInstructionControl::Branch &&
             Unit.TargetMode != LowInstructionTargetMode::Preserve &&
             Unit.TargetMode != LowInstructionTargetMode::MIPSClassic) ||
            Unit.Control == LowInstructionControl::TailCall)
          return false;
        if (hasLowInstructionControlFlag(
                Unit.ControlFlags,
                LowInstructionControlFlag::InstructionGuard)) {
          // A conditional blr skips the final RETURN when the guard is true.
          if (Target != Arch::PPC32 ||
              Unit.Control != LowInstructionControl::ConditionalReturn ||
              &Unit != &B->InstructionBoundaries.back() || Unit.OpCount < 2 ||
              Unit.FirstOp + Unit.OpCount != B->Ops.size() ||
              B->Ops.back().Opcode != NdOp::RETURN || B->Succs.size() != 1)
            return false;
          ReturnGuard = &B->Ops[B->Ops.size() - 2];
          if (ReturnGuard->Opcode != NdOp::COND_BR ||
              ReturnGuard->NumInputs != 2 ||
              !ReturnGuard->Inputs[0].isConst() ||
              ReturnGuard->Inputs[0].Offset != B->EndAddr)
            return false;
        }
      }
      for (const auto &Op : B->Ops) {
        if (Next ||
            (Op.Output.Size &&
             (!scalarOperand(Op.Output, Target, TRI.FullRegWidth) ||
              Op.Output.isConst())) ||
            !llvm::all_of(llvm::ArrayRef(Op.Inputs, Op.NumInputs),
                          [&](const NdVar &V) {
                            return scalarOperand(V, Target, TRI.FullRegWidth);
                          }) ||
            Op.MemoryOrdering != NdMemoryOrdering::None ||
            Op.MemoryAddressSpace != NdMemoryAddressSpace::Default)
          return false;
        if (&Op == ReturnGuard) {
          const auto Skip = constant(Exec.operandValue(Op.Inputs[1]));
          if (!Skip)
            return false;
          if (!*Skip)
            continue;
          Next = B->EndAddr;
          break;
        }
        switch (Op.Opcode) {
        case NdOp::LOAD:
        case NdOp::STORE:
          if (!memory(F, *B, &Op - B->Ops.data(), EntrySP, Link, CallerLinkSlot,
                      Slots))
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
          if (!Body || !detail::indexedCallHasLocalContinuation(
                           *B, Op.Addr, Body->Entry, Target))
            return false;
          const auto SP = offset(reg(TRI.StackPointer), EntrySP);
          if (!SP || *SP > 0)
            return false;
          const bool LinkSlot = Target == Arch::PPC32 && *SP <= -8;
          llvm::erase_if(Slots, [&](const Slot &S) {
            return S.Offset < *SP ||
                   (LinkSlot &&
                    detail::stackRangesOverlap(S.Offset, S.Bytes, *SP + 4, 4));
          });
          if (!walk(*Body, Depth + 1, LinkSlot))
            return false;
          break;
        }
        case NdOp::RETURN:
          return &Op == &B->Ops.back() && (B->Succs.empty() || ReturnGuard) &&
                 Op.NumInputs == 1 &&
                 equal(Exec.operandValue(Op.Inputs[0]), Link) &&
                 equal(reg(TRI.StackPointer), EntrySP);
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
        case NdOp::INT_LESSEQUAL:
        case NdOp::BOOL_OR:
        case NdOp::BOOL_XOR:
        case NdOp::BOOL_NOT:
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
           unsigned Alignment, int64_t Distance, unsigned Bytes, unsigned Case,
           CallLoads &Visits, SymContext &Ctx, SymKnownBits &Known)
      : Bodies(Bodies), Target(Target), TRI(getTargetRegInfo(Target)),
        Bytes(Bytes), Case(Case), Remaining(Remaining), Visits(Visits),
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
    const unsigned P = TRI.PointerSize * 8, W = TRI.FullRegWidth * 8;
    Destination = Ctx.mkConcat(Ctx.mkVar("buffer.high", P - 2),
                               Ctx.mkConst(2, Alignment));
    Source = Ctx.mkAdd(Destination, Ctx.mkConst(P, Distance));
    SourceValue = Ctx.mkVar("source.bytes", Bytes * 8);
    auto init = [&](uint64_t R, SymRef V) {
      State.write(SymSpace::Register, R, Ctx.mkSExt(V, W));
    };
    const auto Args = TRI.integerParamRegs(BinaryFormat::ELF);
    init(Args[0], Destination);
    init(Args[1], Source);
    init(Args[2], Ctx.mkConst(W, Bytes));
    init(TRI.StackPointer, Ctx.mkVar("entry.sp", P));
    if (!isMIPSN32(Target)) {
      const unsigned Bits = Target == Arch::PPC32 ? 2 : 1;
      init(TRI.LinkRegister,
           Ctx.mkConcat(Ctx.mkVar("return.high", W - Bits), Ctx.mkZero(Bits)));
    }
  }

  bool proves(const LowFunc &F, bool CallerLinkSlot,
              llvm::ArrayRef<TargetRegisterRange> Preserved) {
    llvm::SmallVector<SymRef, 32> Before;
    for (const auto &R : Preserved)
      Before.push_back(State.read(SymSpace::Register, R.Offset, R.Bytes));
    if (!walk(F, 1, CallerLinkSlot) || Stored != (1U << Bytes) - 1)
      return false;
    for (const auto &[R, V] : llvm::zip(Preserved, Before))
      if (!equal(State.read(SymSpace::Register, R.Offset, R.Bytes), V))
        return false;
    return true;
  }

  bool returnsDestination() {
    return equal(reg(TRI.IntReturnReg),
                 Ctx.mkSExt(Destination, TRI.FullRegWidth * 8));
  }
};
} // namespace

std::optional<IndexedCallContext> neverd::safety::detail::proveIndexedCallCopy(
    const llvm::DenseMap<va_t, const LowFunc *> &Bodies, const LowFunc &Callee,
    Arch Target, IndexedReadBlock::Range Distance, const SafetyBudgets &Budgets,
    IndexedCallLoadCounts &Counts, unsigned Bytes, bool CallerLinkSlot,
    bool *ReturnsDestination) {
  if ((!isMIPSN32(Target) && !hasRISCVDoubleABI(Target) &&
       Target != Arch::PPC32) ||
      !Bytes || Bytes > limits::safety::kIndexedCallMaxBytes ||
      Distance.Min > Distance.Max || Distance.Max > -int64_t(Bytes) ||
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
  bool ReturnsDest = true;
  const auto &TRI = getTargetRegInfo(Target);
  auto Preserved = TRI.callPreservedRanges(BinaryFormat::ELF);
  llvm::erase_if(Preserved, [&](const TargetRegisterRange &R) {
    return R.Offset == TRI.StackPointer ||
           !scalarOperand(NdVar::reg(R.Offset, R.Bytes), Target,
                          TRI.FullRegWidth);
  });
  for (int64_t Delta = Distance.Min; Delta <= Distance.Max; ++Delta) {
    for (unsigned Alignment = 0; Alignment < sizeof(uint32_t); ++Alignment) {
      CopyPath Path(Bodies, Target, Budgets, Remaining, Alignment, Delta, Bytes,
                    Context.Cases + 1, Visits, Ctx, Known);
      if (!Path.proves(Callee, CallerLinkSlot, Preserved))
        return std::nullopt;
      if (ReturnsDestination && ReturnsDest)
        ReturnsDest = Path.returnsDestination();
      ++Context.Cases;
    }
  }

  if (ReturnsDestination)
    *ReturnsDestination = ReturnsDest;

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
